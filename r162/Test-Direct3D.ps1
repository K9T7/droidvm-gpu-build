param([ValidateSet('All','arm64','x64','x86')][string]$Arch='All',[ValidateSet('All','d3d9','d3d10','d3d11','d3d12')][string]$Test='All')
$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot 'Invoke-GpuProbe.ps1')
if($env:PROCESSOR_ARCHITECTURE -ne 'ARM64' -or [IntPtr]::Size -ne 8){throw 'Use native Windows ARM64 PowerShell'}
$gpu=@(Get-CimInstance Win32_VideoController | Where-Object {$_.Name -like '*Adreno 830*' -and $_.DriverVersion -eq '20.16.2.0' -and $_.Status -eq 'OK'})
if($gpu.Count -ne 1){throw 'Expected active R16.2 Adreno 830 driver 20.16.2.0; enable VirtIO GPU'}
$d=@(Get-PnpDevice -PresentOnly -Class Display|Where-Object InstanceId -like 'PCI\VEN_1AF4&DEV_1050*')
if($d.Count -ne 1){throw 'Expected one VirtIO GPU'}
$k=(Get-PnpDeviceProperty -InstanceId $d[0].InstanceId -KeyName DEVPKEY_Device_Driver).Data
$reg=Get-ItemProperty -LiteralPath "HKLM:\SYSTEM\CurrentControlSet\Control\Class\$k"
$root=Split-Path $reg.VulkanDriverName
$native=@($reg.UserModeDriverName)
$wow=@($reg.UserModeDriverNameWow)
foreach($pair in @(@($native,'dx11um_hybrid.dll','dx12um_hybrid.dll'),@($wow,'dx11um_virtio_x86.dll','dx12um_virtio_x86.dll'))){
    if($pair[0].Count -ne 4 -or $pair[0][1] -ine (Join-Path $root $pair[1]) -or $pair[0][2] -ine (Join-Path $root $pair[1]) -or $pair[0][3] -ine (Join-Path $root $pair[2])){throw 'Direct3D registration mismatch'}
}
$log=Join-Path $env:TEMP 'DroidVM-R162-Direct3D.txt'
$gpu|Format-List Name,DriverVersion,Status|Out-String|Set-Content $log
$targets=if($Arch -eq 'All'){@('arm64','x64','x86')}else{@($Arch)}
$tests=if($Test -eq 'All'){@('d3d9','d3d10','d3d11','d3d12')}else{@($Test)}
$summary=@()
foreach($a in $targets){foreach($t in $tests){
  Add-Content $log "=== $a $t ==="
  try{
    $p=Invoke-GpuProbe -Exe (Join-Path $PSScriptRoot "r16-d3d-$a.exe") -Arguments @($t) -Directory $PSScriptRoot -Timeout 90000
    Add-Content $log ($p.Stdout+[Environment]::NewLine+'--- STDERR ---'+[Environment]::NewLine+$p.Stderr)
    $marker="HARDWARE_PASS $t architecture=$a"
    $status=if($p.ExitCode -eq 0 -and $p.Stdout.Contains($marker) -and $p.Stdout.Contains('ADAPTER_IDENTITY_PASS')){'PASS'}elseif($p.ExitCode -eq 2 -and $p.Stdout.Contains('UNAVAILABLE ')){'UNAVAILABLE'}else{'FAIL'}
    $line="RESULT $a $t $status EXIT_CODE=$($p.ExitCode)"
  }catch{$line="RESULT $a $t FAIL DIAGNOSTIC_ERROR=$_"}
  $summary+=$line;Add-Content $log $line;Write-Host $line
}}
Write-Host "LOG=$log"
try{($summary -join [Environment]::NewLine)|Set-Clipboard}catch{}
if(@($summary|Where-Object {$_ -notmatch ' PASS EXIT_CODE=0$'}).Count){exit 1};exit 0
