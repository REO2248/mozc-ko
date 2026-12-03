#Requires -Version 7.0
# Run release probes with two inherited logical CPUs and below-normal priority.
# Run this in a dedicated pwsh process, after building the targets in docs/perf-ko.md.
[CmdletBinding()]
param(
    [string]$Bin = (Join-Path $PSScriptRoot '../../src/bazel-bin'),
    [ValidateRange(1, 100)][int]$Runs = 5
)

$ErrorActionPreference = 'Stop'
$Bin = (Resolve-Path -LiteralPath $Bin).Path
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
    param([string]$Path, [string[]]$Arguments)

    & $Path @Arguments
    if ($LASTEXITCODE -ne 0) {
        $script:failed = $true
        Write-Warning "$Path exited with code $LASTEXITCODE"
    }
}

$failed = $false
try {
    $runner.ProcessorAffinity = $affinity
    $runner.PriorityClass = 'BelowNormal'
    $test = Join-Path $Bin 'win32/tip/korean_tsf_test.exe'
    $env:RUNFILES_MANIFEST_FILE = Join-Path $Bin 'win32/tip/korean_tsf_test.exe.runfiles_manifest'
    $env:TEST_SRCDIR = Join-Path $Bin 'win32/tip/korean_tsf_test.exe.runfiles'
    $env:MOZC_KO_TSF_TEST_RENDERER_PATH = Join-Path $Bin 'renderer/win32/win32_renderer_main.exe'
    $env:MOZC_KO_PERF_TIP = Join-Path $Bin 'win32/tip/mozc_tip64.dll'
    $env:MOZC_KO_PERF_AFFINITY = $affinity.ToInt64().ToString()
    $probes = @(
        'KoreanTipPerf.ActivateUnregisteredTip'
        'KoreanTsfTest.ReportsAddedComAndRendererLatency'
        'KoreanTsfTest.ReportsHanjaColdKeyLatency'
        'KoreanTsfTest.ReportsHanjaKeyLatencyWithSurroundingText'
        'KoreanTsfTest.ColdRendererShowsNextWordAsATopLevelWindow'
    )
    foreach ($probe in $probes) {
        for ($run = 1; $run -le $Runs; $run++) {
            Write-Output "$probe run $run/$Runs"
            Invoke-Probe $test @("--gtest_filter=$probe")
        }
    }
    for ($run = 1; $run -le $Runs; $run++) {
        foreach ($owned in @(($run % 2), (1 - $run % 2))) {
            $env:MOZC_KO_PERF_OWNED_PREDICTOR = if ($owned) { '1' }
            Write-Output "KoreanModelsPerf.FirstUse run $run/$Runs owned=$owned"
            Invoke-Probe $test @('--gtest_filter=KoreanModelsPerf.FirstUse')
        }
    }

    $server = Start-Process -FilePath (Join-Path $Bin 'server/mozc_server_win.exe') -PassThru -WindowStyle Hidden
    try {
        if ($server.WaitForExit(5000)) {
            throw "Server exited before sampling. Exit code $($server.ExitCode)."
        }
        $server.Refresh()
        if ($server.ProcessorAffinity -ne $affinity -or $server.PriorityClass -ne 'BelowNormal') {
            throw "Server did not inherit the CPU mask and priority."
        }
        [pscustomobject]@{
            Process = 'server (idle)'
            WorkingSetMiB = [math]::Round($server.WorkingSet64 / 1MB, 2)
            PeakWorkingSetMiB = [math]::Round($server.PeakWorkingSet64 / 1MB, 2)
            PrivateCommitMiB = [math]::Round($server.PrivateMemorySize64 / 1MB, 2)
        } | Format-List
    } finally {
        if (!$server.HasExited) { $server.Kill() }
        $server.Dispose()
    }
} finally {
    $runner.ProcessorAffinity = $savedAffinity
    $runner.PriorityClass = $savedPriority
}
if ($failed) { exit 1 }
