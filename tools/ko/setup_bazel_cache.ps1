#Requires -Version 7.0
[CmdletBinding()]
param([string]$CacheDistro)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$stateRoot = Join-Path $env:LOCALAPPDATA 'mozc-ko'
$placement = Join-Path $stateRoot 'cache-v2.location'
$rc = Join-Path $stateRoot 'remote.bazelrc'
$endpoint = 'http://127.0.0.1:17691'
$release = '2.6.4'
$releaseCommit = '7586516bfab045373eeece55048e441976fc8a27'
$targetGiB = 11
$hardLimitGiB = 12
$digests = @{
    x86_64  = @('amd64', '6a6b64666c2238ec6b49b7b29f5e41e4149de09417a0028897c9bffe40376876')
    aarch64 = @('arm64', '295e54fd58841211b00fb204cafc13affc6a13d8946a4520c0ecdce22626ef93')
}

function Get-CacheStatus {
    try {
        Invoke-RestMethod "$endpoint/status" -NoProxy -TimeoutSec 2 -ErrorAction Stop
    } catch {
        $null
    }
}

$wsl = (Get-Command wsl.exe -CommandType Application | Select-Object -First 1).Source
$null = New-Item -ItemType Directory -Path $stateRoot -Force
$deadline = [DateTime]::UtcNow.AddMinutes(3)
do {
    try {
        $lock = [IO.File]::Open((Join-Path $stateRoot 'cache-v2.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
    } catch [IO.IOException] {
        if (($_.Exception.GetBaseException().HResult -band 0xffff) -notin 32, 33 -or [DateTime]::UtcNow -ge $deadline) { throw }
        Start-Sleep -Seconds 1
    }
} until ($lock)

try {
    if (Test-Path -LiteralPath $placement) {
        $storage = (Get-Content -LiteralPath $placement -Raw).Trim()
        if ($storage -cnotmatch '^[CD]:/bz/mk$') { throw "Invalid cache location in $placement" }
    } else {
        # C: is shared with Docker and other owner data since 2026-12-04, so
        # prefer D: when it has enough space and fall back to C: only then.
        $drive = 'D', 'C' | ForEach-Object { [IO.DriveInfo]::new($_) } |
            Where-Object { $_.DriveType -eq 'Fixed' -and $_.AvailableFreeSpace -ge (($hardLimitGiB + 20) * 1GB) } |
            Select-Object -First 1
        if (!$drive) { throw "Need $($hardLimitGiB + 20) GiB free on a local D: or C: drive to initialize the Bazel cache." }
        $storage = "$($drive.Name.Substring(0, 2))/bz/mk"
    }
    $null = New-Item -ItemType Directory -Force $storage, "$storage/cas"
    if (!(Test-Path -LiteralPath $placement)) {
        [IO.File]::WriteAllText("$placement.tmp", "$storage`n")
        [IO.File]::Move("$placement.tmp", $placement)
    }

    $processFile = "$storage/cache-process.json"
    $runtime = $null
    if (Test-Path -LiteralPath $processFile) {
        $state = Get-Content -LiteralPath $processFile -Raw | ConvertFrom-Json
        $process = Get-Process -Id $state.Id -ErrorAction SilentlyContinue
        if ($process -and $process.ProcessName -eq 'wsl' -and ($process.StartTime.ToUniversalTime().Ticks -eq [long]$state.StartTicks)) {
            if ($CacheDistro -and $CacheDistro -ne $state.Distro) {
                throw "The cache is already running in WSL distribution $($state.Distro)."
            }
            $runtime = $process
        }
    }
    if (!$runtime) {
        if (Get-CacheStatus) { throw "The cache port $endpoint is already in use." }

        if (!$CacheDistro) {
            $CacheDistro = ((& $wsl --cd / --exec printenv WSL_DISTRO_NAME) -join '').Trim()
            if ($LASTEXITCODE -ne 0 -or !$CacheDistro) { throw 'Install or select a working WSL distribution with -CacheDistro.' }
        }
        if ($CacheDistro -match '["\r\n]') { throw 'Invalid WSL distribution name.' }
        $architecture = ((& $wsl --distribution $CacheDistro --cd / --exec uname -m) -join '').Trim()
        if ($LASTEXITCODE -ne 0 -or !$digests.ContainsKey($architecture)) { throw "Unsupported WSL environment: $CacheDistro ($architecture)" }
        $assetArch, $digest = $digests[$architecture]
        $asset = "bazel-remote-$release-linux-$assetArch"
        $binary = "$storage/$asset"
        if (!(Test-Path -LiteralPath $binary -PathType Leaf)) {
            $temporary = "$binary.download"
            try {
                Invoke-WebRequest "https://github.com/buchgr/bazel-remote/releases/download/v$release/$asset" -OutFile $temporary -TimeoutSec 120
                if ((Get-FileHash -LiteralPath $temporary -Algorithm SHA256).Hash -ine $digest) { throw "SHA-256 mismatch for $asset" }
                [IO.File]::Move($temporary, $binary)
            } finally {
                if (Test-Path -LiteralPath $temporary) { Remove-Item -LiteralPath $temporary }
            }
        }
        if ((Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash -ine $digest) { throw "SHA-256 mismatch for $binary" }

        $linuxRoot = ((& $wsl --distribution $CacheDistro --cd / --exec wslpath -u $storage) -join '').Trim()
        if ($LASTEXITCODE -ne 0 -or $linuxRoot -notmatch '^/[a-zA-Z0-9/_.-]+$') { throw "Cannot map $storage into $CacheDistro." }
        $distributionArg = if ($CacheDistro -match '\s') { '"{0}"' -f $CacheDistro } else { $CacheDistro }
        $shellCommand = "exec '$linuxRoot/$asset' --dir '$linuxRoot/cas' --max_size $targetGiB --max_size_hard_limit $hardLimitGiB --http_address 127.0.0.1:17691 --grpc_address none --access_log_level none >'$linuxRoot/cache.log' 2>'$linuxRoot/cache-errors.log'"
        # Launch via WMI so wsl.exe runs outside the caller's job object and survives shell exit.
        $startup = New-CimInstance -ClassName Win32_ProcessStartup -ClientOnly -Property @{ ShowWindow = [uint16]0 }
        $created = Invoke-CimMethod -ClassName Win32_Process -MethodName Create -Arguments @{
            CommandLine = "`"$wsl`" --distribution $distributionArg --cd / --exec /bin/sh -c `"$shellCommand`""
            ProcessStartupInformation = $startup
        }
        if ($created.ReturnValue -ne 0) {
            throw "Failed to start bazel-remote in $CacheDistro (Win32_Process.Create returned $($created.ReturnValue))."
        }
        $runtime = Get-Process -Id $created.ProcessId -ErrorAction SilentlyContinue
        if ($runtime) {
            $state = @{ Id = $runtime.Id; StartTicks = [string]$runtime.StartTime.ToUniversalTime().Ticks; Distro = $CacheDistro }
            [IO.File]::WriteAllText("$processFile.tmp", ($state | ConvertTo-Json -Compress))
            [IO.File]::Move("$processFile.tmp", $processFile, $true)
        }
    }

    $deadline = [DateTime]::UtcNow.AddSeconds(180)
    do {
        $status = Get-CacheStatus
        if ($status) { break }
        if ($runtime) { $runtime.Refresh() }
        if (-not $runtime -or $runtime.HasExited -or [DateTime]::UtcNow -ge $deadline) {
            throw "bazel-remote did not become available at $endpoint. Check localhost forwarding and $storage/cache-errors.log."
        }
        Start-Sleep -Milliseconds 500
    } while ($true)
    if ($status.MaxSize -ne ($targetGiB * 1GB) -or $status.GitCommit -ne $releaseCommit) {
        throw "Unexpected bazel-remote cache at $endpoint."
    }

    # The user root contains a separate output base for each workspace hash.
    # These settings use the same volume for archived downloads and hardlinks.
    $options = @(
        "startup --output_user_root=$storage/out"
        'startup --max_idle_secs=60'
        'startup --host_jvm_args=-Xmx3g'
        "common --repository_cache=$storage/repository"
        'common --experimental_repository_cache_hardlinks'
        'build --disk_cache='
        "build --remote_cache=$endpoint"
        'build --remote_download_toplevel'
        'build --jobs=4'
        'build --local_resources=memory=4096'
    )
    $contents = ($options -join "`n") + "`n"
    if (!(Test-Path -LiteralPath $rc) -or [IO.File]::ReadAllText($rc) -cne $contents) {
        [IO.File]::WriteAllText("$rc.tmp", $contents)
        [IO.File]::Move("$rc.tmp", $rc, $true)
    }
    $env:MOZC_BAZEL_STORAGE = $storage
    $rc
} finally {
    $lock.Dispose()
}
