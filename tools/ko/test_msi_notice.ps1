# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause

[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [string]$MsiPath,
    [Parameter(Mandatory)]
    [string]$WixPath,
    [Parameter(Mandatory)]
    [string]$OutputRoot
)

$ErrorActionPreference = 'Stop'
$msi = (Resolve-Path -LiteralPath $MsiPath).Path
$wix = (Resolve-Path -LiteralPath $WixPath).Path
$testDirectory = Join-Path $OutputRoot ('msi-notice-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $testDirectory | Out-Null
$export = Join-Path $testDirectory 'files'

& $wix msi decompile -intermediateFolder $testDirectory -x $export -out (Join-Path $testDirectory 'package.wxs') $msi
if ($LASTEXITCODE -ne 0) {
    throw "WiX could not extract $msi ($LASTEXITCODE)."
}

$expected = Join-Path $PSScriptRoot '../../src/ko_rewriter/data/LICENSE.unicode'
$notices = @(Get-ChildItem -LiteralPath $export -Recurse -File -Filter 'unicode_notice.txt')
if ($notices.Count -ne 1) {
    throw "Expected one unicode_notice.txt in the MSI, found $($notices.Count)."
}
if ((Get-FileHash -LiteralPath $expected).Hash -ne (Get-FileHash -LiteralPath $notices[0].FullName).Hash) {
    throw "The MSI Unicode notice differs from $expected."
}
Write-Output "MSI Unicode notice verified: $($notices[0].FullName)"
