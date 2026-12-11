param([string]$Dir=$PSScriptRoot)
$ErrorActionPreference='Stop'
. (Join-Path $Dir 'Vendor.ps1')
try{
    if($env:PROCESSOR_ARCHITECTURE -ne 'ARM64'){throw 'Native ARM64 PowerShell required'}
    $p=New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if(!$p.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)){throw 'Administrator required'}
    $state=Join-Path $Dir 'registration.json'
    $s=Get-Content -LiteralPath $state -Raw|ConvertFrom-Json
    Assert-Record $s 'DroidVM-R162-experimental' 'viogpucl.dll'
    if($s.wowIcd -ine (Join-Path $s.driverRoot 'viogpucl_x86.dll')){throw 'Unexpected WOW ICD'}
    if(@(Get-CimInstance Win32_VideoController|Where-Object DriverVersion -eq '20.16.2.0').Count){throw 'Switch to SimpleFB first'}
    if($s.oldIcd){
        if($s.oldVersion -notin 'R142','R13'){throw 'Unknown previous version'}
        $o=Get-Content -LiteralPath (Join-Path $env:ProgramFiles "DroidVM-GPU-$($s.oldVersion)\registration.json") -Raw|ConvertFrom-Json
        if($s.oldVersion -eq 'R142'){Assert-Record $o 'DroidVM-R142-unified' 'viogpucl.dll'}else{Assert-Record $o 'DroidVM-R13-unified' 'viogpucl_arm64.dll'}
        if($o.icd -ine $s.oldIcd){throw 'Previous ICD mismatch'}
    }
    foreach($n in @($s.packages)){
        if($n -notmatch '^oem[0-9]+\.inf$'){throw 'Invalid package name'}
        $f=Join-Path "$env:SystemRoot\INF" $n
        if((Test-Path -LiteralPath $f) -and (Get-FileHash -LiteralPath $f).Hash -ne $s.infHash){throw 'OEM INF identity mismatch'}
    }
    $a=Get-Vendor Registry64 $s.icd;$b=Get-Vendor Registry32 $s.wowIcd
    try{
        if($s.oldIcd){Set-Vendor Registry64 $s.oldIcd $true}
        Set-Vendor Registry32 $s.wowIcd $false
        Set-Vendor Registry64 $s.icd $false
    }catch{
        Set-Vendor Registry32 $s.wowIcd $b
        Set-Vendor Registry64 $s.icd $a
        throw
    }
    foreach($n in @($s.packages)){
        if(Test-Path -LiteralPath (Join-Path "$env:SystemRoot\INF" $n)){
            & "$env:SystemRoot\System32\pnputil.exe" /delete-driver $n /uninstall | Write-Host
            if($LASTEXITCODE -notin 0,3010){throw "PnP removal failed: $LASTEXITCODE; previous vendor restored, keep SimpleFB"}
        }
    }
    Remove-Item -LiteralPath $state
    Write-Host 'ROLLBACK_PASS: only owned R16.2 package removed; earlier packages and boot policy retained.'
    exit 0
}catch{Write-Host "ROLLBACK_FAILED: $_";exit 1}
