param([ValidateSet('Vulkan','OpenCL','OpenGL','GLES1','GLES2','All')][string]$Test='All')
$ErrorActionPreference='Stop'
if ([Runtime.InteropServices.RuntimeInformation]::ProcessArchitecture -ne 'Arm64') {throw 'Use native ARM64 PowerShell 7'}
$p=New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if ($p.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {throw 'Run normal PowerShell, not elevated'}
$gpu=@(Get-CimInstance Win32_VideoController|Where-Object {$_.Name -like '*Adreno 830*' -and $_.DriverVersion -eq '20.15.5.0' -and $_.Status -eq 'OK'})
if ($gpu.Count -ne 1) {throw 'Expected R15.1 active adapter'}
$d=@(Get-PnpDevice -PresentOnly -Class Display|Where-Object InstanceId -like 'PCI\VEN_1AF4&DEV_1050*')
if($d.Count -ne 1){throw 'Expected one VirtIO GPU'}
$k=(Get-PnpDeviceProperty -InstanceId $d[0].InstanceId -KeyName DEVPKEY_Device_Driver).Data
$reg=Get-ItemProperty -LiteralPath "HKLM:\SYSTEM\CurrentControlSet\Control\Class\$k"
$root=Split-Path $reg.VulkanDriverName
if([IO.Path]::GetFileName($reg.VulkanDriverName) -ne 'turnip-hybrid.json' -or @($reg.OpenGLDriverName)[0] -ine (Join-Path $root 'viogpuopengl.dll')){throw 'Hybrid device registration mismatch'}
$vendor=Join-Path $root 'viogpucl.dll'
$v=Get-Item 'HKLM:\SOFTWARE\Khronos\OpenCL\Vendors'
if($v.GetValueKind($vendor).ToString() -ne 'DWord' -or $v.GetValue($vendor) -ne 0){throw 'Hybrid OpenCL not registered'}
if([IO.Path]::GetFileName($reg.VulkanDriverNameWow) -ne 'turnip-wow.json' -or @($reg.OpenGLDriverNameWow)[0] -ine (Join-Path $root 'viogpuopengl_x86.dll')){throw 'WOW device registration mismatch'}
$b=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine,[Microsoft.Win32.RegistryView]::Registry32)
try{$w=$b.OpenSubKey('SOFTWARE\Khronos\OpenCL\Vendors');if(!$w){throw 'WOW OpenCL key missing'};try{$n=Join-Path $root 'viogpucl_x86.dll';if($w.GetValueKind($n).ToString() -ne 'DWord' -or $w.GetValue($n) -ne 0){throw 'WOW OpenCL entry missing'}}finally{$w.Dispose()}}finally{$b.Dispose()}
$names=@('VK_DRIVER_FILES','VK_ICD_FILENAMES','VK_ADD_DRIVER_FILES','VK_LOADER_DRIVERS_SELECT','VK_LOADER_DRIVERS_DISABLE','VK_LOADER_DEBUG','GALLIUM_DRIVER','MESA_LOADER_DRIVER_OVERRIDE','OCL_ICD_FILENAMES','OCL_ICD_VENDORS','VK_INSTANCE_LAYERS','VK_LAYER_PATH','VK_ADD_LAYER_PATH')
$saved=@{};foreach($n in $names){$saved[$n]=[Environment]::GetEnvironmentVariable($n,'Process')}
$log=Join-Path $env:TEMP 'DroidVM-R151.txt'
$gpu|Format-List Name,DriverVersion,Status|Out-String|Set-Content $log
$tests=if($Test -eq 'All'){@('Vulkan','OpenCL','OpenGL','GLES1','GLES2')}else{@($Test)}
$bad=0
try {
    foreach($n in $names){Remove-Item -LiteralPath "Env:$n" -ErrorAction SilentlyContinue}
    $env:VK_LOADER_DEBUG='error,warn,driver'
    foreach($t in $tests){
        foreach($arch in @('arm64','x64','x86')){
            Add-Content $log "=== $arch $t ==="
            if($arch -eq 'arm64' -and $t -eq 'OpenCL'){
                $exe=(Get-Command pwsh).Source
                $argsList=@('-NoProfile','-File',('"' + (Join-Path $PSScriptRoot 'Test-NativeCL.ps1') + '"'),('"' + $root + '"'))
                $marker='SYSTEM_NATIVE_OPENCL_PASS'
            } elseif($t -in 'Vulkan','OpenCL'){
                $exe=Join-Path $PSScriptRoot $(if($arch -eq 'x64'){'r142-system-x64.exe'}else{"r151-system-$arch.exe"})
                $argsList=@($(if($t -eq 'Vulkan'){'--vulkan'}else{'--opencl'}),('"' + $root + '"'))
                $marker=if($t -eq 'Vulkan'){"VULKAN_QUEUE_FILL_PASS 256/256 architecture=$arch"}else{"OPENCL_GPU_COMPUTE_PASS 256/256 architecture=$arch"}
            } elseif($t -eq 'OpenGL'){
                $exe=Join-Path $PSScriptRoot "system-probe-$arch.exe"
                $argsList=@('--system',('"' + $root + '"'))
                $marker="PASS --system architecture=$arch"
            } else {
                $exe=Join-Path $PSScriptRoot "gles-probe-$arch.exe"
                $mode=if($t -eq 'GLES1'){'--gles1'}else{'--gles2'}
                $argsList=@($mode,('"' + $root + '"'))
                $marker="PASS $mode architecture=$arch"
            }
            $o=Join-Path $env:TEMP ("r142-"+[guid]::NewGuid()+".out");$e="$o.err";$proc=$null
            try{
                $proc=Start-Process -FilePath $exe -ArgumentList $argsList -WorkingDirectory $PSScriptRoot -RedirectStandardOutput $o -RedirectStandardError $e -PassThru
                if(!$proc.WaitForExit(180000)){$proc.Kill();$proc.WaitForExit();throw 'Timeout'}
                $rc=$proc.ExitCode
                $out=[string](Get-Content -LiteralPath $o -Raw -ErrorAction SilentlyContinue)
                $err=[string](Get-Content -LiteralPath $e -Raw -ErrorAction SilentlyContinue)
                Add-Content $log ($out+" "+$err)
                $pass=$rc -eq 0 -and $out.Contains($marker)
                if($t -like 'GLES*' -or $t -eq 'OpenGL'){$pass=$pass -and $out.Contains('Adreno (TM) 830') -and $out.Contains('MESA_TURNIP')}
                if(!$pass){$bad++}
                $line="RESULT $arch $t "+$(if($pass){'PASS'}else{'FAIL'})+" EXIT_CODE=$rc"
            }catch{$bad++;$line="RESULT $arch $t FAIL $_";foreach($path in @($o,$e)){if(Test-Path $path){Add-Content $log (Get-Content $path -Raw)}}}
            finally{if($proc){$proc.Dispose()};Remove-Item $o,$e -Force -ErrorAction SilentlyContinue}
            Write-Host $line;Add-Content $log $line
        }
    }
}finally{foreach($n in $names){if($null -eq $saved[$n]){Remove-Item -LiteralPath "Env:$n" -ErrorAction SilentlyContinue}else{[Environment]::SetEnvironmentVariable($n,$saved[$n],'Process')}}}
try{Get-Content $log -Raw|Set-Clipboard}catch{}
Write-Host "LOG=$log"
if($bad){exit 1};exit 0
