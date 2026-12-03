# Run with 64-bit PowerShell as the same Windows user who removed mozc-ko.
# Use -MsiPath only on a disposable VM to run the real MSI uninstall.
[CmdletBinding(DefaultParameterSetName = 'State')]
param(
    [Parameter(ParameterSetName = 'State')]
    [int]$ExitCode,

    [Parameter(Mandatory, ParameterSetName = 'Uninstall')]
    [string]$MsiPath,

    [Parameter(Mandatory, ParameterSetName = 'Sequence')]
    [switch]$CheckSequence
)

$ErrorActionPreference = 'Stop'
$failures = [System.Collections.Generic.List[string]]::new()

if ($CheckSequence) {
    $source = Join-Path $PSScriptRoot '../../src/win32/installer/installer_oss_64bit.wxs'
    [xml]$wix = Get-Content -LiteralPath $source -Raw
    $package = $wix.Wix.Package
    $sequence = $package.InstallExecuteSequence
    $actions = @{}
    foreach ($action in $sequence.Custom) {
        $actions[$action.Action] = $action
    }
    $restore = $package.CustomAction | Where-Object Id -eq 'RestoreUserIMEEnvironment'
    if ($sequence.ScheduleReboot) {
        $failures.Add('A release uninstall explicitly schedules a reboot.')
    }
    if ($restore.Execute -ne 'deferred' -or
        $actions.RestoreUserIMEEnvironment.Before -ne 'UnregisterTIPRollback64' -or
        $actions.UnregisterTIPRollback64.Before -ne 'UnregisterTIP64') {
        $failures.Add('User TSF cleanup must execute before machine TIP unregister.')
    }
    $cleanup = $package.CustomAction | Where-Object Id -eq 'RemoveUserTIPRegistration'
    if ($cleanup.Execute -ne 'commit' -or $cleanup.Impersonate -ne 'yes') {
        $failures.Add('Residual user registration must be removed at commit in the user context.')
    }
    if ($actions.ShutdownServer.Before -ne 'InstallValidate') {
        $failures.Add('Process shutdown must precede the files-in-use check.')
    }
} else {
    if (-not [Environment]::Is64BitProcess) {
        throw 'Use 64-bit PowerShell.'
    }
    $clsid = '{2FEFDFA6-F167-4B88-8231-C65CE59FE8D4}'
    $profile = '{24DA7BD3-F1C2-42E4-9F3B-EE347446E8FC}'
    $mozc = "0412:${clsid}${profile}"
    $microsoft = '0412:{A028AE76-01B1-46C2-99C4-ACD9858AE02F}{B5FE1F02-D5F2-4445-9C03-C568F23C99A1}'
    if ($MsiPath) {
        $before = @(Get-WinUserLanguageList | ForEach-Object { $_.InputMethodTips })
        if ($mozc -notin $before -or $microsoft -notin $before) {
            throw 'Enable both mozc-ko and Microsoft Korean IME for this user before the test.'
        }
        $msi = (Resolve-Path -LiteralPath $MsiPath).Path
        $log = Join-Path $env:TEMP 'mozc-ko-uninstall.log'
        $uninstall = Start-Process msiexec.exe -ArgumentList "/x `"$msi`" /norestart /l*v `"$log`"" -Wait -PassThru
        $ExitCode = $uninstall.ExitCode
        Write-Output "MSI log at $log"
    }
    $tips = @(Get-WinUserLanguageList | ForEach-Object { $_.InputMethodTips })

    if ($ExitCode -ne 0) {
        $failures.Add("Uninstall returned ${ExitCode}.")
    }
    if ($mozc -in $tips) {
        $failures.Add('mozc-ko remains in Get-WinUserLanguageList.')
    }
    if ($microsoft -notin $tips) {
        $failures.Add('Microsoft Korean IME is missing from Get-WinUserLanguageList.')
    }
    if (Test-Path "HKCU:\Software\Microsoft\CTF\TIP\$clsid") {
        $failures.Add('The mozc-ko TIP remains in HKCU.')
    }
    foreach ($view in 'Registry32', 'Registry64') {
        $hklm = [Microsoft.Win32.RegistryKey]::OpenBaseKey('LocalMachine', $view)
        try {
            foreach ($path in "Software\Microsoft\CTF\TIP\$clsid", "Software\Classes\CLSID\$clsid") {
                $key = $hklm.OpenSubKey($path)
                if ($null -ne $key) {
                    $key.Dispose()
                    $failures.Add("The mozc-ko registration remains in HKLM ($view): $path")
                }
            }
        } finally {
            $hklm.Dispose()
        }
    }
    foreach ($root in $env:ProgramFiles, ${env:ProgramFiles(x86)}) {
        if ($root -and (Test-Path (Join-Path $root 'mozc-ko'))) {
            $failures.Add("The mozc-ko installation directory remains under $root.")
        }
    }
}

if ($failures.Count) {
    throw ($failures -join [Environment]::NewLine)
}
Write-Output 'Uninstall checks passed.'
