param([ValidateSet('Install','Rollback','Status')][string]$Action='Install')
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
if ([Runtime.InteropServices.RuntimeInformation]::ProcessArchitecture -ne 'Arm64') { throw 'Use native ARM64 PowerShell 7.' }
$base=Join-Path $env:ProgramFiles 'DroidVM-OpenCL-R13.1'
$icd=Join-Path $base 'opencl\viogpucl_arm64.dll'
$state=Join-Path $base 'registration.json'
$keyPath='SOFTWARE\Khronos\OpenCL\Vendors'
$reg=[Microsoft.Win32.RegistryKey]::OpenBaseKey('LocalMachine','Registry64')
function Read-Registration {
    $key=$reg.OpenSubKey($keyPath)
    try {
        if (!$key -or $key.GetValueNames() -notcontains $icd) { return $null }
        return [pscustomobject]@{Kind=$key.GetValueKind($icd).ToString();Value=$key.GetValue($icd)}
    } finally { if ($key) {$key.Dispose()} }
}
function Remove-OwnedRegistration {
    $current=Read-Registration
    if ($null -eq $current) {return}
    if ($current.Kind -ne 'DWord' -or $current.Value -ne 0) {throw 'Registration changed; refusing to remove it.'}
    $key=$reg.OpenSubKey($keyPath,$true)
    try {$key.DeleteValue($icd,$false);$key.Flush()} finally {$key.Dispose()}
    if ($null -ne (Read-Registration)) {throw 'Registry rollback failed'}
}
function Assert-NoReparse([string]$p) {
    if ((Get-Item -LiteralPath $p -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {throw "Reparse point rejected: $p"}
}
function Verify-Payload([string]$root) {
    Assert-NoReparse $root
    $m=Get-Content -LiteralPath (Join-Path $root 'manifest.json') -Raw | ConvertFrom-Json
    if ($m.kind -ne 'r13.1-native-opencl') {throw 'Wrong manifest'}
    foreach($entry in $m.files.PSObject.Properties) {
        if ($entry.Name -notmatch '^(OpenCLProbe\.cs|Test-OpenCL\.ps1|opencl/[A-Za-z0-9_.-]+)$') {throw 'Unexpected manifest path'}
        $p=Join-Path $root $entry.Name
        Assert-NoReparse $p
        if ((Get-FileHash -LiteralPath $p).Hash -ne $entry.Value) {throw "Hash mismatch: $($entry.Name)"}
    }
    $expected=@($m.files.PSObject.Properties.Name | Sort-Object)
    $actual=@(Get-ChildItem -LiteralPath (Join-Path $root 'opencl') -File -Force | ForEach-Object {"opencl/$($_.Name)"})
    $actual+=@('OpenCLProbe.cs','Test-OpenCL.ps1')
    if (Compare-Object $expected ($actual|Sort-Object)) {throw 'Unexpected runtime inventory'}
    if (@(Get-ChildItem -LiteralPath (Join-Path $root 'opencl') -Directory -Force).Count) {throw 'Unexpected runtime subdirectory'}
    Assert-NoReparse (Join-Path $root 'opencl')
}
try {
    if ($Action -eq 'Status') {
        Write-Host "INSTALL_PATH=$base"
        Read-Registration | Format-List | Out-Host
        if (Test-Path -LiteralPath $state) {Write-Host 'OWNERSHIP_STATE_PRESENT'}
        return
    }
    $principal=[Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
    if (!$principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {throw 'Run as administrator.'}
    if ($Action -eq 'Rollback') {
        if (!(Test-Path -LiteralPath $state -PathType Leaf)) {throw 'No owned registration state found.'}
        Assert-NoReparse $base
        Assert-NoReparse $state
        $saved=Get-Content -LiteralPath $state -Raw | ConvertFrom-Json
        if ($saved.icd -cne $icd -or $saved.owner -ne 'DroidVM-R13.1-native') {throw 'Wrong ownership state.'}
        Remove-OwnedRegistration
        Write-Host 'ROLLBACK_PASS: vendor entry removed; payload retained for recovery. Existing Windows files untouched.'
        return
    }
    $gpu=@(Get-CimInstance Win32_VideoController | Where-Object {$_.Name -like '*Adreno 830*' -and $_.DriverVersion -eq '20.15.2.0' -and $_.Status -eq 'OK'})
    if ($gpu.Count -ne 1) {throw 'Expected healthy active R12.2 Adreno 830.'}
    if (!(Test-Path -LiteralPath "$env:SystemRoot\System32\OpenCL.dll" -PathType Leaf)) {throw 'Existing system OpenCL loader required; no loader replacement.'}
    Verify-Payload $PSScriptRoot
    if (Test-Path -LiteralPath $base) {throw 'Installation folder already exists; use Status or Rollback. Do not overwrite it.'}
    if ($null -ne (Read-Registration)) {throw 'Vendor entry already exists; refusing to overwrite.'}
    Assert-NoReparse $env:ProgramFiles
    New-Item -ItemType Directory -Path $base | Out-Null
    $owned=$false
    try {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'opencl') -Destination $base -Recurse
        foreach ($name in 'OpenCLProbe.cs','Test-OpenCL.ps1','manifest.json') {Copy-Item -LiteralPath (Join-Path $PSScriptRoot $name) -Destination $base}
        Verify-Payload $base
        @{owner='DroidVM-R13.1-native';icd=$icd;previous='absent'} | ConvertTo-Json | Set-Content -LiteralPath $state -Encoding utf8
        $key=$reg.CreateSubKey($keyPath)
        try {
            if ($key.GetValueNames() -contains $icd) {throw 'Vendor entry appeared concurrently.'}
            $key.SetValue($icd,0,[Microsoft.Win32.RegistryValueKind]::DWord)
            $owned=$true
            $key.Flush()
        } finally {$key.Dispose()}
        $current=Read-Registration
        if ($null -eq $current -or $current.Kind -ne 'DWord' -or $current.Value -ne 0) {throw 'Registry readback failed.'}
        Write-Host 'INSTALL_PASS: native OpenCL registered. Run Test-OpenCL.ps1 in a NEW normal ARM64 PowerShell 7.'
        Write-Host "TEST_PATH=$base\Test-OpenCL.ps1"
    } catch {
        if ($owned) {Remove-OwnedRegistration}
        throw
    }
} finally {$reg.Dispose()}
