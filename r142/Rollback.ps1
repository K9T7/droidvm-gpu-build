param([string]$Dir=$PSScriptRoot)
$ErrorActionPreference='Stop'
try {
    if ($env:PROCESSOR_ARCHITECTURE -ne 'ARM64') {throw 'Native ARM64 PowerShell required.'}
    $principal=New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (!$principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {throw 'Administrator required.'}
    $state=Join-Path $Dir 'registration.json'
    if (!(Test-Path -LiteralPath $state)) {throw 'No owned installation state; refusing broad driver removal.'}
    $s=Get-Content -LiteralPath $state -Raw | ConvertFrom-Json
    $prefix=Join-Path $env:SystemRoot 'System32\DriverStore\FileRepository\virtio_wddm_rs.inf_'
    if ($s.owner -ne 'DroidVM-R142-unified' -or !$s.driverRoot.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase) -or $s.icd -ine (Join-Path $s.driverRoot 'viogpucl.dll')) {throw 'Unexpected ownership record.'}
    if (@(Get-CimInstance Win32_VideoController | Where-Object {$_.DriverVersion -eq '20.15.4.0'}).Count) {throw 'Shut down, select SimpleFB, boot, then uninstall.'}
    $key='HKLM:\SOFTWARE\Khronos\OpenCL\Vendors'
    if (Test-Path $key) {
        $k=Get-Item $key
        if ($k.GetValueNames() -contains $s.icd) {
            if ($k.GetValueKind($s.icd).ToString() -ne 'DWord' -or $k.GetValue($s.icd) -ne 0) {throw 'Vendor registration changed; refusing removal.'}
            Remove-ItemProperty -LiteralPath $key -Name $s.icd
        }
    }
    $oldState=Join-Path $env:ProgramFiles 'DroidVM-GPU-R13\registration.json'
    $old=Get-Content -LiteralPath $oldState -Raw | ConvertFrom-Json
    if ($old.owner -ne 'DroidVM-R13-unified' -or $old.icd -ine $s.oldIcd -or !$old.driverRoot.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase) -or $old.icd -ine (Join-Path $old.driverRoot 'viogpucl_arm64.dll') -or !(Test-Path -LiteralPath $old.icd)) {throw 'Cannot verify original R13 registration.'}
    $k=Get-Item -LiteralPath $key
    if ($k.GetValueNames() -contains $old.icd) {
        if ($k.GetValueKind($old.icd).ToString() -ne 'DWord' -or $k.GetValue($old.icd) -ne 0) {throw 'Original R13 vendor value changed.'}
    } else {New-ItemProperty -LiteralPath $key -Name $old.icd -Value 0 -PropertyType DWord | Out-Null}
    foreach($name in @($s.packages)) {
        if ($name -notmatch '^oem[0-9]+\.inf$') {throw 'Invalid OEM package name'}
        $inf=Join-Path "$env:SystemRoot\INF" $name
        if (Test-Path -LiteralPath $inf) {
            if ((Get-FileHash -LiteralPath $inf).Hash -ne $s.infHash) {throw 'OEM INF identity changed; refusing removal.'}
            & "$env:SystemRoot\System32\pnputil.exe" /delete-driver $name /uninstall | Write-Host
            if ($LASTEXITCODE -notin 0,3010) {throw "Removal failed: $LASTEXITCODE"}
        }
    }
    Write-Host 'ROLLBACK_PASS: unified package only; R13 vendor restored; earlier packages, certificates and boot policy retained.'
    exit 0
} catch {Write-Host "ROLLBACK_FAILED: $_";exit 1}
