#Requires -Version 7.0
# Run release probes with two inherited logical CPUs and below-normal priority.
# Run this in a dedicated pwsh process, after building the targets in docs/perf-ko.md.
[CmdletBinding()]
param(
    [string]$Bin = (Join-Path $PSScriptRoot '../../src/bazel-bin'),
    [ValidateRange(1, 100)][int]$Runs = 5
)

$ErrorActionPreference = 'Stop'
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
    param([string]$Path, [string[]]$Arguments)

    & $Path @Arguments
    if ($LASTEXITCODE -ne 0) {
        $script:failed = $true
        Write-Warning "$Path exited with code $LASTEXITCODE"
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
            if ($owned) {
                $env:MOZC_KO_PERF_OWNED_PREDICTOR = '1'
            } else {
                Remove-Item Env:MOZC_KO_PERF_OWNED_PREDICTOR -ErrorAction SilentlyContinue
            }
            Write-Output "KoreanModelsPerf.FirstUse run $run/$Runs owned=$owned"
            Invoke-Probe $test @('--gtest_filter=KoreanModelsPerf.FirstUse')
        }
    }

    $server = Start-Process -FilePath $serverPath -PassThru -WindowStyle Hidden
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
