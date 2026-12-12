# R16.3 installer-only migration. Driver stays 20.16.2.0.
param([ValidateSet('Install','Rollback')][string]$Mode='Install',[string]$Dir=$PSScriptRoot)
$ErrorActionPreference='Stop'
$store=Join-Path $env:SystemRoot 'System32\DriverStore\FileRepository'
$pnputil=Join-Path $env:SystemRoot 'System32\pnputil.exe'
$oldState=Join-Path $env:ProgramFiles 'DroidVM-GPU-R151\registration.json'
$journal=Join-Path $Dir 'upgrade.json'
$backup=Join-Path $Dir 'upgrade-backup'
$inf=Join-Path $Dir 'driver\virtio_wddm_rs.inf'
$cat=Join-Path $Dir 'driver\virtio_wddm_rs.cat'
$cer=Join-Path $Dir 'DroidVM-GPU-Test.cer'
$log=Join-Path $env:ProgramData 'DroidVM-GPU\R163-upgrade.log'
function Hash($p){(Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash}
function Assert($ok,$msg){if(!$ok){throw $msg}}
function Get-Packages($hash){
    @(Get-ChildItem "$env:SystemRoot\INF\oem*.inf" -File | Where-Object {(Hash $_.FullName) -eq $hash} | ForEach-Object {$_.Name})
}
function Get-Roots{
    @(Get-ChildItem $store -Directory -Filter 'virtio_wddm_rs.inf_*')
}
function Get-Old {
    $o=Get-Content -LiteralPath $oldState -Raw | ConvertFrom-Json
    Assert ($o.owner -eq 'DroidVM-R151-unified') 'Unsupported prior owner'
    Assert (!$o.oldIcd -and !$o.oldVersion) 'Only standalone R15.3 supported'
    Assert ($o.driverRoot -match ('^'+[regex]::Escape($store)+'\\virtio_wddm_rs\.inf_arm64_[0-9a-f]+$')) 'Invalid old root'
    Assert ($o.icd -ieq (Join-Path $o.driverRoot 'viogpucl.dll')) 'Invalid old native ICD'
    Assert ($o.wowIcd -ieq (Join-Path $o.driverRoot 'viogpucl_x86.dll')) 'Invalid old WOW ICD'
    $oi=Join-Path $o.driverRoot 'virtio_wddm_rs.inf'
    $oc=Join-Path $o.driverRoot 'virtio_wddm_rs.cat'
    Assert ((Hash $oi) -eq $o.infHash -and (Hash $oc) -eq $o.catHash) 'Prior INF/catalog identity mismatch'
    Assert ((Get-Content -LiteralPath $oi -Raw) -match '(?im)^\s*DriverVer\s*=\s*[^,\r\n]+,\s*20\.15\.5\.0\s*$') 'Prior version not R15.3'
    Assert (@($o.packages).Count -eq 1) 'Expected one prior package'
    foreach($n in @($o.packages)){
        Assert ($n -match '^oem[0-9]+\.inf$') 'Invalid prior OEM name'
        Assert ((Hash (Join-Path "$env:SystemRoot\INF" $n)) -eq $o.infHash) 'Prior OEM hash mismatch'
    }
    Assert ((Test-Path -LiteralPath $o.icd) -and (Test-Path -LiteralPath $o.wowIcd)) 'Prior ICD missing'
    $o
}
function Vendor($view,$name,$operation='Read'){
    $b=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine,[Microsoft.Win32.RegistryView]$view)
    try{
        $k=$b.OpenSubKey('SOFTWARE\Khronos\OpenCL\Vendors',($operation -ne 'Read'))
        if(!$k){throw "OpenCL registry missing: $view"}
        try{
            $exists=$k.GetValueNames() -contains $name
            if($exists){
                Assert ($k.GetValueKind($name) -eq [Microsoft.Win32.RegistryValueKind]::DWord -and $k.GetValue($name) -eq 0) "Unexpected vendor value: $name"
            }
            switch($operation){
                Read {return $exists}
                Add {$k.SetValue($name,0,[Microsoft.Win32.RegistryValueKind]::DWord)}
                Remove {if($exists){$k.DeleteValue($name,$false)}}
            }
        }finally{$k.Dispose()}
    }finally{$b.Dispose()}
}
function Check-Vendors($o,$j=$null){
    foreach($view in 'Registry64','Registry32'){
        $expected=if($view -eq 'Registry64'){$o.icd}else{$o.wowIcd}
        $next=if($j){if($view -eq 'Registry64'){$j.icd}else{$j.wowIcd}}else{''}
        $b=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine,[Microsoft.Win32.RegistryView]$view)
        try{
            $k=$b.OpenSubKey('SOFTWARE\Khronos\OpenCL\Vendors')
            Assert ($null -ne $k) "Missing vendor key $view"
            try{
                foreach($n in $k.GetValueNames()){
                    if($n -match 'viogpucl|DroidVM-OpenCL'){
                        Assert ($n -ieq $expected -or ($next -and $n -ieq $next)) "Unowned vendor: $n"
                        Assert ($k.GetValueKind($n) -eq [Microsoft.Win32.RegistryValueKind]::DWord -and $k.GetValue($n) -eq 0) "Unexpected vendor value: $n"
                    }
                }
            }finally{$k.Dispose()}
        }finally{$b.Dispose()}
    }
}
function Save-Journal($j){
    $tmp="$journal.tmp"
    $j|ConvertTo-Json -Depth 8|Set-Content -LiteralPath $tmp -Encoding UTF8
    if(Test-Path -LiteralPath $journal){[IO.File]::Replace($tmp,$journal,$null)}else{[IO.File]::Move($tmp,$journal)}
}
function Find-New($j){
    $roots=@(Get-Roots | Where-Object {
        $i=Join-Path $_.FullName 'virtio_wddm_rs.inf';$c=Join-Path $_.FullName 'virtio_wddm_rs.cat'
        (Test-Path -LiteralPath $i) -and (Test-Path -LiteralPath $c) -and (Hash $i) -eq $j.infHash -and (Hash $c) -eq $j.catHash
    })
    Assert ($roots.Count -le 1) 'Ambiguous new package'
    $roots
}
function Restore-Prior($o,$j){
    Assert ($j.owner -eq 'DroidVM-R163-upgrade' -and $j.oldStateHash -eq (Hash $oldState)) 'Journal ownership mismatch'
    Assert ($j.infHash -eq (Hash $inf) -and $j.catHash -eq (Hash $cat)) 'New package identity mismatch'
    $roots=@(Find-New $j)
    $pkgs=@(Get-Packages $j.infHash)
    Assert ($pkgs.Count -le 1) 'Ambiguous new OEM package'
    if($roots.Count){
        $root=$roots[0].FullName
        $new64=Join-Path $root 'viogpucl.dll'
        $new32=Join-Path $root 'viogpucl_x86.dll'
        if($j.icd){Assert ($j.icd -ieq $new64 -and $j.wowIcd -ieq $new32) 'Journal ICD mismatch'}
        $j.icd=$new64;$j.wowIcd=$new32
    }else{
        Assert (!$pkgs.Count) 'OEM package without verified catalog'
        if($j.icd){
            $parent=Split-Path $j.icd
            Assert ($parent -match ('^'+[regex]::Escape($store)+'\\virtio_wddm_rs\.inf_arm64_[0-9a-f]+$') -and $parent -ine $o.driverRoot -and $j.icd -ieq (Join-Path $parent 'viogpucl.dll') -and $j.wowIcd -ieq (Join-Path $parent 'viogpucl_x86.dll')) 'Invalid saved new ICD paths'
        }
    }
    Check-Vendors $o $j
    Vendor Registry64 $o.icd Add
    Vendor Registry32 $o.wowIcd Add
    if($j.icd){Vendor Registry64 $j.icd Remove;Vendor Registry32 $j.wowIcd Remove}
    foreach($n in $pkgs){
        Assert ($n -notin @($o.packages)) 'Refusing prior OEM removal'
        & $pnputil /delete-driver $n /uninstall | Write-Host
        Assert ($LASTEXITCODE -in 0,3010) 'New package removal failed; keep SimpleFB and retry rollback'
    }
    Assert (@(Get-Packages $j.infHash).Count -eq 0) 'New package still staged; keep SimpleFB'
    [void](Get-Old)
    Remove-Item -LiteralPath $journal
    Write-Host 'ROLLBACK_PASS: prior package retained, both prior OpenCL ICDs restored.'
}
New-Item -ItemType Directory -Force (Split-Path $log)|Out-Null
Start-Transcript -Path $log -Append|Out-Null
$rc=1
try{
    $p=New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    Assert ($p.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) 'Administrator required'
    Assert ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') 'Native ARM64 PowerShell required'
    Assert (@(Get-PnpDevice -PresentOnly -Class Display | Where-Object InstanceId -like 'PCI\VEN_1AF4&DEV_1050*').Count -eq 0) 'Switch to SimpleFB and boot before install or rollback'
    $o=Get-Old
    if($Mode -eq 'Rollback'){
        $j=Get-Content -LiteralPath $journal -Raw|ConvertFrom-Json
        Restore-Prior $o $j
    }else{
        Assert (!(Test-Path -LiteralPath $journal)) 'Upgrade journal exists; rollback before retry'
        Assert (@(Get-Roots).Count -eq 1) 'Unexpected additional VirtIO package; clean up only after diagnosis'
        Check-Vendors $o
        Assert ((Vendor Registry64 $o.icd) -and (Vendor Registry32 $o.wowIcd)) 'Prior OpenCL registration missing'
        $ih=Hash $inf;$ch=Hash $cat
        Assert (@(Get-Packages $ih).Count -eq 0) 'New INF already staged'
        $certificate=New-Object System.Security.Cryptography.X509Certificates.X509Certificate2($cer)
        $sig=Get-AuthenticodeSignature -FilePath $cat
        Assert ($sig.SignerCertificate -and $sig.SignerCertificate.Thumbprint -eq $certificate.Thumbprint -and $sig.Status -ne 'HashMismatch') 'Catalog signer mismatch'
        $bcd=(& "$env:SystemRoot\System32\bcdedit.exe" /enum '{current}') -join [Environment]::NewLine
        Assert ($LASTEXITCODE -eq 0 -and $bcd -match '(?im)^\s*testsigning\s+(Yes|Sim|Ja|Oui|Si)\s*$') 'Existing test signing required; no boot policy changed'
        New-Item -ItemType Directory -Force $backup|Out-Null
        Copy-Item -LiteralPath $oldState -Destination (Join-Path $backup 'R151-registration.json') -Force
        $export=Join-Path $backup 'driver'
        New-Item -ItemType Directory -Force $export|Out-Null
        & $pnputil /export-driver $o.packages[0] $export | Write-Host
        Assert ($LASTEXITCODE -eq 0) 'Prior package export failed'
        $j=[pscustomobject]@{owner='DroidVM-R163-upgrade';oldStateHash=(Hash $oldState);infHash=$ih;catHash=$ch;icd='';wowIcd='';phase='prepared'}
        Save-Journal $j
        try{
            Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\Root|Out-Null
            Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\TrustedPublisher|Out-Null
            & $pnputil /add-driver $inf | Write-Host
            Assert ($LASTEXITCODE -in 0,3010,259) 'PnP staging failed'
            $roots=@(Find-New $j)
            Assert ($roots.Count -eq 1 -and @(Get-Packages $ih).Count -eq 1) 'Exact new package not staged'
            $root=$roots[0].FullName
            foreach($f in Get-ChildItem (Join-Path $Dir 'driver') -File){
                Assert ((Hash (Join-Path $root $f.Name)) -eq (Hash $f.FullName)) "New staged file mismatch: $($f.Name)"
            }
            $j.icd=Join-Path $root 'viogpucl.dll';$j.wowIcd=Join-Path $root 'viogpucl_x86.dll';$j.phase='staged';Save-Journal $j
            Check-Vendors $o $j
            Vendor Registry64 $j.icd Add;Vendor Registry32 $j.wowIcd Add
            Vendor Registry64 $o.icd Remove;Vendor Registry32 $o.wowIcd Remove
            $j.phase='committed';Save-Journal $j
            Write-Host 'UPGRADE_STAGED: shut down fully, enable VirtIO GPU, boot and verify 20.16.2.0.'
        }catch{
            $failure=$_
            try{Restore-Prior $o $j}catch{Write-Warning "Automatic recovery incomplete: $_. Keep SimpleFB; run rollback."}
            throw $failure
        }
    }
    $rc=0
}catch{Write-Host "R163_FAILED: $_";Write-Host "LOG=$log"}
finally{Stop-Transcript|Out-Null}
exit $rc
