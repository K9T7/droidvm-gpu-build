# Change only explicitly owned vendor values; never recreate or clear an existing key.
function Get-Vendor([string]$View,[string]$Name){
    $b=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine,[Microsoft.Win32.RegistryView]$View)
    $k=$null
    try{
        $k=$b.OpenSubKey('SOFTWARE\Khronos\OpenCL\Vendors')
        if($k -and ($k.GetValueNames() -contains $Name)){
            if($k.GetValueKind($Name) -ne [Microsoft.Win32.RegistryValueKind]::DWord -or $k.GetValue($Name) -ne 0){throw "Unexpected vendor value: $Name"}
            return $true
        }
        return $false
    }finally{if($k){$k.Dispose()};$b.Dispose()}
}
function Set-Vendor([string]$View,[string]$Name,[bool]$Present){
    if(!$Name){return}
    [void](Get-Vendor $View $Name)
    $b=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine,[Microsoft.Win32.RegistryView]$View)
    $k=$null
    try{
        if($Present){
            $k=$b.CreateSubKey('SOFTWARE\Khronos\OpenCL\Vendors')
            $k.SetValue($Name,0,[Microsoft.Win32.RegistryValueKind]::DWord)
        }else{
            $k=$b.OpenSubKey('SOFTWARE\Khronos\OpenCL\Vendors',$true)
            if($k){$k.DeleteValue($Name,$false)}
        }
        if($k){$k.Flush()}
    }finally{if($k){$k.Dispose()};$b.Dispose()}
    if((Get-Vendor $View $Name) -ne $Present){throw "Vendor readback failed: $Name"}
}
function Assert-Record($s,[string]$Owner,[string]$Dll){
    $prefix=Join-Path $env:SystemRoot 'System32\DriverStore\FileRepository\virtio_wddm_rs.inf_'
    if($s.owner -ne $Owner -or !$s.driverRoot.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase) -or $s.icd -ine (Join-Path $s.driverRoot $Dll)){throw 'Unexpected ownership record'}
    if((Get-FileHash -LiteralPath (Join-Path $s.driverRoot 'virtio_wddm_rs.inf')).Hash -ne $s.infHash -or (Get-FileHash -LiteralPath (Join-Path $s.driverRoot 'virtio_wddm_rs.cat')).Hash -ne $s.catHash){throw 'DriverStore identity mismatch'}
    if(!(Test-Path -LiteralPath $s.icd -PathType Leaf)){throw 'Missing ICD'}
}
