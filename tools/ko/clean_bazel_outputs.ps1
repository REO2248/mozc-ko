#Requires -Version 7.0
[CmdletBinding(SupportsShouldProcess)]
param(
    [switch]$Delete,
    [string]$OutputUserRoot
)

$ErrorActionPreference = 'Stop'
if (-not $IsWindows) { throw 'This cleanup script requires Windows.' }
if (-not $OutputUserRoot) {
    $profileRoot = if ($env:HOME) { $env:HOME } else { $env:USERPROFILE }
    $OutputUserRoot = Join-Path $profileRoot "_bazel_$env:USERNAME"
}

$root = Get-Item -LiteralPath $OutputUserRoot -Force
$isSharedOutputRoot = $root.FullName -in 'C:\bz\mk\out', 'D:\bz\mk\out'
if (-not $root.PSIsContainer -or ($root.Name -notlike '_bazel_*' -and !$isSharedOutputRoot) -or
    ($root.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
    throw "Expected a real _bazel_* or shared mozc-ko output directory: $OutputUserRoot"
}
$rootPath = (Resolve-Path -LiteralPath $root.FullName).ProviderPath

function Get-RecordedWorkspace([string]$BasePath) {
    # Bazel writes the absolute workspace path to this file in the output base.
    $marker = Get-Item -LiteralPath (Join-Path $BasePath 'DO_NOT_BUILD_HERE') -Force -ErrorAction SilentlyContinue
    if (-not $marker -or $marker.PSIsContainer -or $marker.Length -gt 32768 -or
        ($marker.Attributes -band [IO.FileAttributes]::ReparsePoint)) { return }
    $value = [IO.File]::ReadAllText($marker.FullName).TrimEnd("`r", "`n")
    if ($value -notmatch '^[A-Za-z]:[\\/][^:*?"<>|\x00-\x1f]+$') { return }
    $absolute = [IO.Path]::GetFullPath($value)
    if ($absolute -ine $value.Replace('/', '\')) { return }
    return $absolute
}

function Test-WorkspaceMissing([string]$Workspace) {
    $drivePath = [IO.Path]::GetPathRoot($Workspace)
    $drive = [IO.DriveInfo]::new($drivePath)
    if (-not $drive.IsReady -or $drive.DriveType -ne [IO.DriveType]::Fixed) { return $false }
    # An unavailable drive or junction target does not establish that a workspace was removed.
    $path = $drivePath
    foreach ($component in $Workspace.Substring($drivePath.Length).Split('\')) {
        $path = Join-Path $path $component
        try {
            $attributes = [IO.File]::GetAttributes($path)
            if ($attributes -band [IO.FileAttributes]::ReparsePoint) { return $false }
        } catch [IO.FileNotFoundException], [IO.DirectoryNotFoundException] {
            return $true
        }
    }
    return $false
}

function Get-OutputBytes([IO.DirectoryInfo]$Directory) {
    $options = [IO.EnumerationOptions]::new()
    $options.RecurseSubdirectories = $true
    $options.IgnoreInaccessible = $false
    $options.AttributesToSkip = [IO.FileAttributes]::ReparsePoint
    [long]$bytes = 0
    foreach ($file in $Directory.EnumerateFiles('*', $options)) { $bytes += $file.Length }
    return $bytes
}

[long]$removedBytes = 0
$found = 0
$failures = 0
foreach ($base in Get-ChildItem -LiteralPath $rootPath -Directory -Force) {
    if ($base.Attributes -band [IO.FileAttributes]::ReparsePoint) { continue }
    if ($base.Name -notmatch '^([a-z0-9]{8}|[a-f0-9]{32})$') { continue }
    $basePath = (Resolve-Path -LiteralPath $base.FullName).ProviderPath
    if ((Split-Path -Parent $basePath) -ine $rootPath) { continue }

    try {
        $workspace = Get-RecordedWorkspace $basePath
        if (-not $workspace -or -not (Test-WorkspaceMissing $workspace)) { continue }
        $bytes = Get-OutputBytes $base
        $found++
        Write-Host ('{0:N0} bytes ({1:N2} GiB) | {2} | missing: {3}' -f $bytes, ($bytes / 1GB), $basePath, $workspace)

        if ($Delete -and $PSCmdlet.ShouldProcess($basePath, 'Delete orphaned Bazel output base')) {
            $current = Get-Item -LiteralPath $basePath -Force
            if (-not $current.PSIsContainer -or ($current.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
                (Get-RecordedWorkspace $basePath) -ine $workspace -or -not (Test-WorkspaceMissing $workspace)) {
                Write-Warning "Output base or workspace changed during cleanup: $basePath"
                continue
            }
            # Keep the marker until all other entries are removed so a locked file can be retried.
            foreach ($child in Get-ChildItem -LiteralPath $basePath -Force) {
                if ($child.Name -eq 'DO_NOT_BUILD_HERE') { continue }
                if ((Split-Path -Parent $child.FullName) -ine $basePath) {
                    throw "Unexpected output entry: $($child.FullName)"
                }
                Remove-Item -LiteralPath $child.FullName -Recurse -Force
            }
            Remove-Item -LiteralPath $basePath -Recurse -Force
            $removedBytes += $bytes
        }
    } catch {
        $failures++
        Write-Warning "Could not process ${basePath}: $_"
    }
}
Write-Host ('Orphaned bases found: {0}; removed: {1:N0} bytes ({2:N2} GiB).' -f $found, $removedBytes, ($removedBytes / 1GB))
if ($failures) { throw "Failed to process $failures output base(s)." }
