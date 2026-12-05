# PowerShell launcher for the shared GitHub Actions CI client.
if (Get-Command py -ErrorAction SilentlyContinue) {
    py -3 (Join-Path $PSScriptRoot 'ci_build.py') @args
} else {
    python (Join-Path $PSScriptRoot 'ci_build.py') @args
}
exit $LASTEXITCODE
