#Requires -Version 7.0
# Usage: pwsh -File D:/bz/with-slot.ps1 <command> [args...]
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
if (!$args) { throw 'Usage: with-slot.ps1 <command> [args...]' }
$command = $args[0]
$commandArgs = @(
    for ($i = 1; $i -lt $args.Count; $i++) {
        # pwsh -File can split a Windows path at the drive colon in --key=C:/path.
        if ($args[$i] -match '^--[^=]+=([A-Za-z])$' -and $i + 1 -lt $args.Count -and $args[$i + 1] -match '^[/\\]') {
            '{0}:{1}' -f $args[$i], $args[++$i]
        } else {
            $args[$i]
        }
    }
)
$slotCount = if ($env:MOZC_BAZEL_MAX_SLOTS -match '^\d+$') {
    [Math]::Min([Math]::Max([int]$env:MOZC_BAZEL_MAX_SLOTS, 1), 4)
} else {
    3
}
$slots = Join-Path $PSScriptRoot 'slots'
$legacyQueue = Join-Path $PSScriptRoot 'queue'

# The setup shell supplies the cache volume. Explicit overrides may put output
# on another volume, which must also have headroom.
$sharedLocation = Join-Path $env:LOCALAPPDATA 'mozc-ko/cache-v2.location'
$remoteRc = Join-Path $env:LOCALAPPDATA 'mozc-ko/remote.bazelrc'
$usesRemoteRc = $false
$storagePaths = @($env:MOZC_BAZEL_STORAGE)
$hasOutputOverride = [bool]$env:MOZC_BAZEL_STORAGE
foreach ($argument in $commandArgs) {
    if ($argument -match '^--(output_user_root|output_base|repository_cache|disk_cache)=(.+)$') {
        $storagePaths += $Matches[2].Trim('"')
        if ($Matches[1] -in 'output_user_root', 'output_base') { $hasOutputOverride = $true }
    } elseif ($argument -match '^--bazelrc=(.+)$' -and $Matches[1].Trim('"').Replace('/', '\') -ieq $remoteRc) {
        $usesRemoteRc = $true
        if (Test-Path -LiteralPath $sharedLocation) {
            $storagePaths += (Get-Content -LiteralPath $sharedLocation -Raw).Trim()
            $hasOutputOverride = $true
        } else {
            # The setup default moved from C: to D: on 2026-12-04.
            $storagePaths += 'D:/bz/mk'
            $hasOutputOverride = $true
        }
    }
}
if ($usesRemoteRc) {
    $cacheReady = $false
    try {
        $null = Invoke-RestMethod 'http://127.0.0.1:17691/status' -NoProxy -TimeoutSec 2 -ErrorAction Stop
        $cacheReady = $true
    } catch {
        $cacheSetup = @('tools/ko/setup_bazel_cache.ps1', '../tools/ko/setup_bazel_cache.ps1') |
            ForEach-Object { Join-Path $PWD $_ } |
            Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } |
            Select-Object -First 1
        if ($cacheSetup) {
            try {
                $null = & $cacheSetup
                $cacheReady = $true
            } catch {
                [Console]::Error.WriteLine("WARNING: Failed to restart shared bazel-remote cache: $_")
            }
        }
        if (-not $cacheReady) {
            [Console]::Error.WriteLine('WARNING: Shared bazel-remote cache at http://127.0.0.1:17691 is not reachable. Run tools/ko/setup_worktree.ps1.')
        }
    }
}
if (!$hasOutputOverride -and [IO.Path]::GetFileNameWithoutExtension($command) -in 'bazel', 'bazelisk') {
    $storagePaths += if ($env:TEST_TMPDIR) { $env:TEST_TMPDIR } elseif ($env:HOME) { $env:HOME } else { $env:USERPROFILE }
}
if (!($storagePaths | Where-Object { $_ })) {
    $storagePaths = @($PWD.ProviderPath)
}
$volumes = @($storagePaths | Where-Object { $_ } | ForEach-Object {
    $path = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($_)
    [IO.Path]::GetPathRoot($path)
} | Sort-Object -Unique | ForEach-Object {
    $drive = [IO.DriveInfo]::new($_)
    if ($drive.DriveType -ne [IO.DriveType]::Fixed) { throw "Build storage must be on a local fixed drive: $_" }
    $drive
})
# A queue on a low-space drive must not block a build using a healthy drive.
$volumeKey = ($volumes | ForEach-Object { $_.Name.Substring(0, 1).ToUpperInvariant() }) -join '-'
$queue = Join-Path $PSScriptRoot "queue-v3-$volumeKey"
$null = New-Item -ItemType Directory -Force $slots, $queue, $legacyQueue

function Open-SlotFile([string]$Path, [IO.FileMode]$Mode) {
    try {
        [IO.File]::Open($Path, $Mode, 'ReadWrite', 'None')
    } catch [IO.IOException] {
        if (($_.Exception.GetBaseException().HResult -band 0xffff) -notin 32, 33) { throw }
    }
}

function Get-LiveTickets([string]$Directory) {
    foreach ($item in Get-ChildItem -LiteralPath $Directory -File) {
        if ($item.Name -eq $name) { $item; continue }
        try {
            [IO.File]::Delete($item.FullName)
        } catch [IO.IOException] {
            if (($_.Exception.GetBaseException().HResult -band 0xffff) -notin 32, 33) { throw }
            $item
        }
    }
}

$name = '{0:D20}-{1}' -f [DateTime]::UtcNow.Ticks, $PID
$ticketPath = Join-Path $queue $name
$ticket = Open-SlotFile $ticketPath CreateNew
$slot = $null
$lastNotice = [DateTime]::MinValue
try {
    while (!$slot) {
        # Serialize admission so simultaneous arrivals cannot all use the same
        # RAM/disk snapshot. File handles release even when a wrapper crashes.
        $gate = Open-SlotFile (Join-Path $slots 'admission.lock') OpenOrCreate
        if ($gate) {
            try {
                $first = Get-LiveTickets $queue | Sort-Object Name | Select-Object -First 1
                if ($first.Name -eq $name) {
                    $legacyPending = @(Get-LiveTickets $legacyQueue).Count -gt 0
                    $available = foreach ($index in 1..$slotCount) {
                        $path = Join-Path $slots "slot$index.lock"
                        $probe = Open-SlotFile $path OpenOrCreate
                        if ($probe) {
                            $probe.Dispose()
                            if ($index -ne 1 -or !$legacyPending) { $path }
                        }
                    }
                    $active = $slotCount - @($available).Count
                    $freeRam = (Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory * 1KB
                    # Free RAM already excludes running builds. One new build uses
                    # at most --local_resources=memory=4096, so 8 GiB leaves room
                    # for the next build plus the rest of the desktop.
                    $ramNeeded = 8GB
                    # With --remote_download_toplevel a warm //:package base stays
                    # near 1-2 GiB. Keep the 20 GiB floor and 4 GiB for each build
                    # that is already running (linkers and runfiles trees peak).
                    $diskNeeded = 20GB + $active * 4GB
                    $lowDisk = @($volumes | Where-Object { $_.AvailableFreeSpace -lt $diskNeeded })
                    if ($freeRam -ge $ramNeeded -and !$lowDisk) {
                        foreach ($path in $available) {
                            $slot = Open-SlotFile $path OpenOrCreate
                            if ($slot) { break }
                        }
                    }
                    if (!$slot -and ([DateTime]::UtcNow - $lastNotice).TotalSeconds -ge 30) {
                        $disk = ($volumes | ForEach-Object { '{0} {1:N1} GiB' -f $_.Name, ($_.AvailableFreeSpace / 1GB) }) -join ', '
                        [Console]::Error.WriteLine(('Waiting for Bazel slot ({0}/{1} reserved). Free RAM {2:N1}/{3:N0} GiB. Disk {4} (need {5:N0} GiB per drive).' -f $active, $slotCount, ($freeRam / 1GB), ($ramNeeded / 1GB), $disk, ($diskNeeded / 1GB)))
                        $lastNotice = [DateTime]::UtcNow
                    }
                }
                if ($slot) {
                    $ticket.Dispose()
                    $ticket = $null
                    [IO.File]::Delete($ticketPath)
                }
            } finally {
                $gate.Dispose()
            }
        }
        if (!$slot) { Start-Sleep -Seconds 2 }
    }

    & $command @commandArgs
    $code = $LASTEXITCODE
} finally {
    if ($slot) { $slot.Dispose() }
    if ($ticket) {
        $ticket.Dispose()
        [IO.File]::Delete($ticketPath)
    }
}
exit $code
