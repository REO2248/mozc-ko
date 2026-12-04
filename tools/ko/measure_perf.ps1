#Requires -Version 7.0
# Run release probes with two inherited logical CPUs and below-normal priority.
# Run this in a dedicated pwsh process, after building the targets in docs/perf-ko.md.
[CmdletBinding()]
param(
    [string]$Bin = (Join-Path $PSScriptRoot '../../src/bazel-bin'),
    [ValidateRange(1, 100)][int]$Runs = 5,
    [string]$HanjaDataDirectory,
    [switch]$ComparisonOnly,
    [ValidateRange(0, 75)][int]$ContentionPercent = 0
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$binDirectory = Get-Item -LiteralPath $Bin
$binDirectory = $binDirectory.ResolveLinkTarget($true) ?? $binDirectory
$Bin = $binDirectory.FullName
$runner = Get-Process -Id $PID
$savedAffinity = $runner.ProcessorAffinity
$savedPriority = $runner.PriorityClass
$mask = $savedAffinity.ToInt64()
$first = $mask -band (-$mask)
$remaining = $mask -bxor $first
if (!$remaining) {
    throw 'Two logical CPUs must be available to the current process.'
}
$second = $remaining -band (-$remaining)
$affinity = [IntPtr]($first -bor $second)

function Invoke-Probe {
    param([string]$Path, [string]$Test, [string[]]$Markers,
          [string]$SkipMarker = '')

    $lines = & $Path "--gtest_filter=$Test" --gtest_color=no 2>&1 |
        ForEach-Object { $_.ToString() }
    $code = $LASTEXITCODE
    $lines | Write-Output
    $started = @($lines -cmatch '^\[ RUN      \] ')
    if ($started.Count -ne 1 -or $started[0] -cne "[ RUN      ] $Test") {
        $script:failed = $true
        Write-Warning "$Test must execute exactly once."
    }
    $skipped = @($lines -cmatch '^\[  SKIPPED \] ').Count -gt 0
    if ($skipped) {
        if (!$SkipMarker -or
            @($lines -cmatch "^$([regex]::Escape($SkipMarker))").Count -eq 0) {
            $script:failed = $true
            Write-Warning "$Test skipped without the expected reason."
        } else {
            Write-Output "SKIPPED $Test : $SkipMarker"
        }
        if ($code -ne 0) {
            $script:failed = $true
            Write-Warning "$Test exited with code $code."
        }
        return
    }
    foreach ($marker in $Markers) {
        if (!($lines -cmatch "^$([regex]::Escape($marker))")) {
            $script:failed = $true
            Write-Warning "$Test did not emit '$marker'."
        }
    }
    if ($code -ne 0) {
        $script:failed = $true
        Write-Warning "$Test exited with code $code."
    }
}

function Resolve-Product {
    param([string]$RelativePath)

    $direct = Join-Path $Bin $RelativePath
    if (Test-Path -LiteralPath $direct) { return $direct }
    # The Windows production rules apply a platform/CRT transition, so
    # their outputs may be siblings of the default configuration directory.
    $configuration = $binDirectory.Parent
    $pattern = Join-Path $configuration.Parent.FullName "$($configuration.Name)-ST-*/bin/$RelativePath"
    $results = @(Get-Item -Path $pattern -ErrorAction SilentlyContinue)
    if ($results.Count -ne 1) {
        throw "Expected one built product at $pattern, found $($results.Count)."
    }
    $results[0].FullName
}

$failed = $false
$loadJobs = @()
$stage = $null
try {
    $runner.ProcessorAffinity = $affinity
    $runner.PriorityClass = 'BelowNormal'
    $test = Join-Path $Bin 'win32/tip/korean_tsf_test.exe'
    $env:RUNFILES_MANIFEST_FILE = Join-Path $Bin 'win32/tip/korean_tsf_test.exe.runfiles_manifest'
    $env:TEST_SRCDIR = Join-Path $Bin 'win32/tip/korean_tsf_test.exe.runfiles'
    $renderer = Get-Item -LiteralPath (Resolve-Product 'renderer/win32/win32_renderer_main.exe')
    $env:MOZC_KO_TSF_TEST_RENDERER_PATH = ($renderer.ResolveLinkTarget($true) ?? $renderer).FullName
    $env:MOZC_KO_PERF_TIP = Resolve-Product 'win32/tip/mozc_tip64.dll'
    $serverPath = Resolve-Product 'server/mozc_server_win.exe'
    $env:MOZC_KO_PERF_AFFINITY = $affinity.ToInt64().ToString()
    if (!$HanjaDataDirectory) { $HanjaDataDirectory = Join-Path $Bin 'hanja' }
    $env:MOZC_KO_PERF_HANJA_DIR = (Resolve-Path -LiteralPath $HanjaDataDirectory).Path
    $hanja = Join-Path $env:MOZC_KO_PERF_HANJA_DIR 'hanja.bin'
    $symbols = Join-Path $env:MOZC_KO_PERF_HANJA_DIR 'symbols.bin'
    foreach ($table in @($hanja, $symbols)) {
        if (!(Test-Path -LiteralPath $table -PathType Leaf)) {
            throw "Missing packaged Hanja table: $table"
        }
    }
    $predictor = Join-Path $PSScriptRoot '../../src/ko_predict/korean_prediction_bundle.bin'
    $morph = Join-Path $Bin 'ko_morph/morph.bin'
    $modelProbe = Join-Path $Bin 'win32/tip/korean_model_probe.exe'
    $revision = git -C (Join-Path $PSScriptRoot '../..') rev-parse HEAD
    Write-Output "Perf revision=$revision runs=$Runs affinity=$($affinity.ToInt64()) priority=BelowNormal contention_percent=$ContentionPercent comparison_only=$ComparisonOnly"
    if ($ContentionPercent) {
        foreach ($cpu in @($first, $second)) {
            $loadJobs += Start-Job -ArgumentList $cpu, $ContentionPercent -ScriptBlock {
                param([long]$CpuMask, [int]$Percent)
                $ErrorActionPreference = 'Stop'
                $p = Get-Process -Id $PID
                $p.ProcessorAffinity = [IntPtr]$CpuMask
                $p.PriorityClass = 'Normal'
                "load_ready affinity=$CpuMask priority=Normal duty_percent=$Percent"
                $busyMs = 20.0 * $Percent / 100
                $clock = [Diagnostics.Stopwatch]::StartNew()
                while ($true) {
                    $clock.Restart()
                    while ($clock.Elapsed.TotalMilliseconds -lt $busyMs) {}
                    Start-Sleep -Milliseconds ([int](20 - $busyMs))
                }
            }
        }
        foreach ($job in $loadJobs) {
            $startup = [Diagnostics.Stopwatch]::StartNew()
            do {
                $ready = Receive-Job $job
                if ($job.State -in @('Failed', 'Stopped', 'Completed') -or
                    $startup.Elapsed.TotalSeconds -gt 30) {
                    throw 'Contention worker did not start.'
                }
                if (!$ready) { Start-Sleep -Milliseconds 100 }
            } until ($ready)
            Write-Output $ready
        }
    }
    $probes = [ordered]@{
        'KoreanTipPerf.ActivateUnregisteredTip' = @('TIP activate_ms=')
        'KoreanTsfTest.ReportsAddedComAndRendererLatency' = @(
            'TSF first key ms', 'TSF sync added ms',
            'TSF refused sync then async through deferred read added ms'
        )
        'KoreanTsfTest.ReportsHanjaColdKeyLatency' = @('Hanja cold_key_ms=', 'Hanja symbol_key=1')
        'KoreanTsfTest.ReportsHanjaKeyLatencyWithSurroundingText' = @('Hanja warm with_context')
        'KoreanTsfTest.ColdRendererShowsNextWordAsATopLevelWindow' = @(
            'renderer first_window_from_first_key_ms=', 'renderer tab_commit=1'
        )
    }
    foreach ($probe in $probes.Keys) {
        for ($run = 1; $run -le $Runs; $run++) {
            Write-Output "$probe run $run/$Runs"
            Invoke-Probe $test $probe $probes[$probe]
        }
    }
    if (!$ComparisonOnly) {
        # Match the installer's layout without installing or registering the TIP.
        $stage = [IO.Directory]::CreateTempSubdirectory('ko-perf-').FullName
        $env:MOZC_KO_PERF_STAGED_TIP = Join-Path $stage 'mozc_tip64.dll'
        Copy-Item -LiteralPath $env:MOZC_KO_PERF_TIP -Destination $env:MOZC_KO_PERF_STAGED_TIP
        Copy-Item -LiteralPath $env:MOZC_KO_TSF_TEST_RENDERER_PATH -Destination (Join-Path $stage 'mozc_renderer.exe')
        Copy-Item -LiteralPath $serverPath -Destination (Join-Path $stage 'mozc_server.exe')
        Copy-Item -LiteralPath $hanja, $symbols -Destination $stage
        Write-Output "KoreanTipPerf.StagedTipModuleResolvesPackagedTables"
        Invoke-Probe $test 'KoreanTipPerf.StagedTipModuleResolvesPackagedTables' @(
            'staged TIP tables dictionary=1 symbols=1'
        )
        for ($run = 1; $run -le $Runs; $run++) {
            Write-Output "KoreanTipPerf.FirstHanjaWithUnregisteredTip run $run/$Runs"
            # ActivateEx can only register its TSF sinks for an installed TIP;
            # an unregistered staged DLL reports this and skips the probe.
            Invoke-Probe $test 'KoreanTipPerf.FirstHanjaWithUnregisteredTip' @(
                'real DLL first_hanja_key_ms=', 'real DLL receipt_ms=', 'real DLL hanja_cancel=1'
            ) 'real DLL activation=unsupported'
            Write-Output "KoreanTipPerf.FirstSymbolWithUnregisteredTip run $run/$Runs"
            Invoke-Probe $test 'KoreanTipPerf.FirstSymbolWithUnregisteredTip' @(
                'real DLL first_hanja_key_ms=', 'real DLL receipt_ms=', 'real DLL symbol_commit=1'
            ) 'real DLL activation=unsupported'
        }
        for ($run = 1; $run -le $Runs; $run++) {
            $modes = if ($run % 2) { 'owned', 'view' } else { 'view', 'owned' }
            foreach ($mode in $modes) {
                Write-Output "korean_model_probe run $run/$Runs mode=$mode"
                & $modelProbe $mode $hanja $symbols $predictor $morph
                if ($LASTEXITCODE) {
                    $failed = $true
                    Write-Warning "korean_model_probe exited with code $LASTEXITCODE."
                }
            }
        }
    }

    for ($run = 1; $run -le $Runs; $run++) {
        $server = Start-Process -FilePath $serverPath -PassThru -WindowStyle Hidden
        try {
            if ($server.WaitForExit(5000)) {
                $code = $server.ExitCode
                if ($code -eq -1073740791) {
                    # RunLevel::GetRunLevel(SERVER) returns DENY unless the
                    # process carries the impersonation token of the sandboxed
                    # client, so a directly started server always aborts.
                    Write-Output "SKIPPED server run=$run/${Runs}: mozc_server_win.exe aborted with RunLevel DENY (0x$((([int64]$code) -band 4294967295).ToString('X8'))); only the sandboxed client can start the server."
                    continue
                }
                throw "Server exited before sampling. Exit code $code."
            }
            $server.Refresh()
            if ($server.ProcessorAffinity -ne $affinity -or $server.PriorityClass -ne 'BelowNormal') {
                throw "Server did not inherit the CPU mask and priority."
            }
            "server run=$run/$Runs working_set_mib=$($server.WorkingSet64 / 1MB) peak_working_set_mib=$($server.PeakWorkingSet64 / 1MB) private_commit_mib=$($server.PrivateMemorySize64 / 1MB)"
        } finally {
            if (!$server.HasExited) { $server.Kill(); $server.WaitForExit() }
            $server.Dispose()
        }
    }
    foreach ($file in @($test, $env:MOZC_KO_TSF_TEST_RENDERER_PATH,
                        $env:MOZC_KO_PERF_TIP, $serverPath, $hanja, $symbols,
                        $predictor, $morph)) {
        if (Test-Path -LiteralPath $file) {
            "SHA256 $((Get-FileHash -LiteralPath $file).Hash) $file"
        }
    }
    if (!$ComparisonOnly) {
        if (Test-Path -LiteralPath $modelProbe) {
            "SHA256 $((Get-FileHash -LiteralPath $modelProbe).Hash) $modelProbe"
        }
    }
} finally {
    if ($loadJobs) { $loadJobs | Remove-Job -Force }
    $runner.ProcessorAffinity = $savedAffinity
    $runner.PriorityClass = $savedPriority
    if ($stage) {
        Remove-Item Env:MOZC_KO_PERF_STAGED_TIP -ErrorAction SilentlyContinue
        $companions = @((Join-Path $stage 'mozc_renderer.exe'), (Join-Path $stage 'mozc_server.exe'))
        Get-Process -Name mozc_renderer, mozc_server -ErrorAction SilentlyContinue |
            Where-Object { $_.Path -in $companions -and !$_.HasExited } |
            ForEach-Object { $_.Kill(); $_.WaitForExit() }
        Get-ChildItem -LiteralPath $stage -File | Remove-Item -Force
        Remove-Item -LiteralPath $stage -Force
    }
}
if ($failed) { exit 1 }
