#Requires -Version 7.0
[CmdletBinding()]
param(
    [switch]$AcceptQtLicense,
    [string]$SeedWorktree
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
if (-not $IsWindows) { throw 'This setup script requires Windows.' }

# Change the current shell only. A child process inherits this PATH.
$condaRoots = @($env:_CONDA_ROOT, $env:CONDA_PREFIX) | Where-Object { $_ }
$env:Path = ($env:Path -split ';' | Where-Object {
    $entry = $_.Trim().Trim('"').TrimEnd('\', '/')
    $insideConda = $false
    foreach ($root in $condaRoots) {
        $root = $root.TrimEnd('\', '/')
        if ($entry -ieq $root -or $entry.StartsWith("$root\", [StringComparison]::OrdinalIgnoreCase)) {
            $insideConda = $true
        }
    }
    $entry -and -not $insideConda -and $entry -notmatch '[\\/](anaconda|miniconda|miniforge|mambaforge)[^\\/]*([\\/]|$)'
}) -join ';'

$python = (Get-Command python.exe -CommandType Application | Select-Object -First 1).Source
$null = Get-Command bazelisk.exe, dotnet.exe -CommandType Application
$src = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../../src')).Path
$vc = $env:BAZEL_VC
if (-not $vc) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    $installation = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 Microsoft.VisualStudio.Component.VC.ATL -property installationPath
    if ($LASTEXITCODE -ne 0 -or -not $installation) {
        throw 'Could not find Visual Studio with MSVC and C++ ATL. Set BAZEL_VC to its VC directory if using a custom installation.'
    }
    $vc = Join-Path $installation 'VC'
}
$vcVersion = $env:BAZEL_VC_FULL_VERSION
if (-not $vcVersion) {
    $vcVersion = (Get-Content -LiteralPath (Join-Path $vc 'Auxiliary/Build/Microsoft.VCToolsVersion.default.txt') -Raw).Trim()
}
if (-not (Test-Path -LiteralPath (Join-Path $vc "Tools/MSVC/$vcVersion/atlmfc/include/atlbase.h") -PathType Leaf)) {
    throw "Install C++ ATL for the selected MSVC toolset ($vcVersion) in Visual Studio Installer."
}
$env:BAZEL_VC = $vc
$env:BAZEL_VC_FULL_VERSION = $vcVersion

function Get-DependencyKey([string]$SourceDirectory) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $contents = foreach ($name in 'update_deps.py', 'build_qt.py', 'vs_util.py') {
            (Get-Content -LiteralPath (Join-Path $SourceDirectory "build_tools/$name") -Raw).Replace("`r`n", "`n")
        }
        $bytes = [Text.Encoding]::UTF8.GetBytes(($contents -join "`n"))
        $hash = [BitConverter]::ToString($sha.ComputeHash($bytes)).Replace('-', '').Substring(0, 16).ToLowerInvariant()
        $arch = [System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString().ToLowerInvariant()
        return "$arch-$hash"
    } finally {
        $sha.Dispose()
    }
}

function Assert-Dependencies([string]$Directory) {
    foreach ($file in $requiredFiles) {
        if (-not (Test-Path -LiteralPath (Join-Path $Directory $file) -PathType Leaf)) {
            throw "Missing dependency: $Directory/$file"
        }
    }
}

$requiredFiles = @(
    'llvm/bin/clang-cl.exe', 'llvm/bin/lld-link.exe', 'llvm/bin/llvm-lib.exe',
    'msys64/usr/bin/bash.exe', 'ninja/ninja.exe',
    'qt/bin/uic.exe', 'qt/bin/moc.exe', 'qt/bin/rcc.exe', 'qt/bin/Qt6Core.dll',
    'qt/lib/Qt6Core.lib'
)
$names = 'llvm', 'msys64', 'ninja', 'qt'
$sharedRoot = Join-Path $env:LOCALAPPDATA 'mozc-ko'
$key = Get-DependencyKey $src
$bundle = Join-Path $sharedRoot "deps/$key"
$dependencies = Join-Path $bundle 'third_party'
$ready = Join-Path $bundle '.ready'
$lockPath = Join-Path $bundle '.setup.lock'
$null = New-Item -ItemType Directory -Path $bundle -Force

if (-not (Test-Path -LiteralPath $ready -PathType Leaf)) {
    # The lock is released even if the initializing PowerShell process exits.
    $deadline = [DateTime]::UtcNow.AddMinutes(45)
    do {
        try {
            $setupLock = [IO.File]::Open($lockPath, 'OpenOrCreate', 'ReadWrite', 'None')
        } catch [IO.IOException] {
            $win32Error = $_.Exception.GetBaseException().HResult -band 0xffff
            if ($win32Error -notin 32, 33 -or [DateTime]::UtcNow -ge $deadline) { throw }
            Start-Sleep -Seconds 2
        }
    } until ($setupLock)
    try {
        if (-not (Test-Path -LiteralPath $ready -PathType Leaf)) {
            if ($SeedWorktree) {
                $seedSrc = Join-Path (Resolve-Path -LiteralPath $SeedWorktree).Path 'src'
                if ((Get-DependencyKey $seedSrc) -ne $key) {
                    throw 'The seed worktree uses different dependency scripts.'
                }
                $seedDeps = Join-Path $seedSrc 'third_party'
                Assert-Dependencies $seedDeps
                foreach ($name in $names) {
                    & robocopy.exe (Join-Path $seedDeps $name) (Join-Path $dependencies $name) /E /XJ /R:1 /W:1 /NJH /NJS /NFL /NDL /NP
                    if ($LASTEXITCODE -ge 8) { throw "Robocopy failed for $name (exit $LASTEXITCODE)." }
                }
            } elseif ($AcceptQtLicense) {
                $null = Get-Command cmake.exe -CommandType Application
                $buildTools = Join-Path $bundle 'build_tools'
                $null = New-Item -ItemType Directory -Path $buildTools -Force
                foreach ($name in 'update_deps.py', 'build_qt.py', 'vs_util.py', 'progress_printer.py') {
                    Copy-Item -LiteralPath (Join-Path $src "build_tools/$name") -Destination $buildTools
                }
                & $python (Join-Path $buildTools 'update_deps.py') --nowix
                if ($LASTEXITCODE -ne 0) { throw "update_deps.py failed (exit $LASTEXITCODE)." }
                $vcvars = Join-Path $vc 'Auxiliary/Build/vcvarsall.bat'
                & $python (Join-Path $buildTools 'build_qt.py') --release --confirm_license "--vcvarsall_path=$vcvars"
                if ($LASTEXITCODE -ne 0) { throw "build_qt.py failed (exit $LASTEXITCODE)." }
            } else {
                throw 'Shared dependencies are missing. Initialize once with -AcceptQtLicense or -SeedWorktree (see docs/build-windows-ko.md).'
            }
            Assert-Dependencies $dependencies
            $null = New-Item -ItemType File -Path $ready
        }
    } finally {
        $setupLock.Dispose()
    }
}
Assert-Dependencies $dependencies

$worktreeDeps = Join-Path $src 'third_party'
$null = New-Item -ItemType Directory -Path $worktreeDeps -Force
foreach ($name in $names) {
    $junction = Join-Path $worktreeDeps $name
    $target = Join-Path $dependencies $name
    $item = Get-Item -LiteralPath $junction -Force -ErrorAction SilentlyContinue
    if ($item) {
        if ($item.LinkType -ne 'Junction' -or $item.Target -ine $target) {
            throw "$junction already exists. Move it aside or unlink the old junction before setup."
        }
    } else {
        try {
            $null = New-Item -ItemType Junction -Path $junction -Target $target
        } catch {
            # Another setup in this worktree may have created the same junction.
            $item = Get-Item -LiteralPath $junction -Force -ErrorAction SilentlyContinue
            if ($item.LinkType -ne 'Junction' -or $item.Target -ine $target) { throw }
        }
    }
}

$rc = Join-Path $sharedRoot 'shared.bazelrc'
$rcRoot = $sharedRoot.Replace('\', '/')
# The same content may be generated by simultaneous setups. Publish it atomically.
if (-not (Test-Path -LiteralPath $rc -PathType Leaf)) {
    $tempRc = "$rc.$([Guid]::NewGuid().ToString('N')).tmp"
    try {
        @(
            'startup --max_idle_secs=120'
            "build --disk_cache=`"$rcRoot/bazel/disk`""
            "common --repository_cache=`"$rcRoot/bazel/repository`""
            'build --experimental_disk_cache_gc_max_size=12G'
            'build --experimental_disk_cache_gc_idle_delay=30s'
            'build --jobs=4'
        ) | Set-Content -LiteralPath $tempRc -Encoding utf8NoBOM
        try {
            [IO.File]::Move($tempRc, $rc)
        } catch [IO.IOException] {
            if (-not (Test-Path -LiteralPath $rc -PathType Leaf)) { throw }
        }
    } finally {
        if (Test-Path -LiteralPath $tempRc) { Remove-Item -LiteralPath $tempRc }
    }
}

Write-Host "Shared dependencies: $dependencies"
Write-Host "From src: bazelisk `"--bazelrc=$rc`" build //:package --config release_build"
