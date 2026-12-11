param(
    [ValidateSet('x86')][string]$Arch='x86',
    [ValidateSet('Vulkan','OpenCL','GLES1','GLES2','All')][string]$Test='All'
)
$ErrorActionPreference='Stop'
if ([Runtime.InteropServices.RuntimeInformation]::ProcessArchitecture -ne 'Arm64') {throw 'Use native ARM64 PowerShell 7.'}
$p=New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if ($p.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {throw 'Run without elevation: Vulkan ignores ICD overrides for elevated processes.'}
$root=$PSScriptRoot
$m=Get-Content "$root\manifest.json" -Raw|ConvertFrom-Json
if ($m.kind -ne 'r15-x86-aligned') {throw 'Wrong disk'}
foreach ($e in $m.files.PSObject.Properties) {
    if ((Get-FileHash -LiteralPath (Join-Path $root $e.Name) -Algorithm SHA256).Hash -ne $e.Value) {throw "Hash mismatch: $($e.Name)"}
}
$gpu=@(Get-CimInstance Win32_VideoController|Where-Object {$_.Name -like '*Adreno 830*' -and $_.DriverVersion -eq '20.15.4.0' -and $_.Status -eq 'OK'})
if($gpu.Count -ne 1){throw 'Expected working R14.2 Unified 20.15.4.0'}
$dir=Join-Path $root $Arch
$log=Join-Path $env:TEMP "DroidVM-R15-$Arch.txt"
$gpu|Format-List Name,DriverVersion,Status|Out-String|Set-Content -LiteralPath $log
$names=@('VK_DRIVER_FILES','VK_ICD_FILENAMES','VK_ADD_DRIVER_FILES','VK_LOADER_DRIVERS_SELECT','VK_LOADER_DRIVERS_DISABLE','VK_LOADER_DEBUG','GALLIUM_DRIVER','MESA_LOADER_DRIVER_OVERRIDE','OCL_ICD_FILENAMES','OCL_ICD_VENDORS','VK_INSTANCE_LAYERS','VK_LAYER_PATH','VK_ADD_LAYER_PATH','VDRM_WDDM_DEBUG')
$saved=@{}
foreach($n in $names){$saved[$n]=[Environment]::GetEnvironmentVariable($n,'Process')}
$tests=if($Test -eq 'All'){@('Vulkan','OpenCL','GLES1','GLES2')}else{@($Test)}
$bad=0
try {
    foreach($n in $names){Remove-Item -LiteralPath "Env:$n" -ErrorAction SilentlyContinue}
    $env:VK_DRIVER_FILES=Join-Path $dir 'private-turnip.json'
    $env:VK_ICD_FILENAMES=$env:VK_DRIVER_FILES
    $env:VK_LOADER_DEBUG='error,warn,driver'
    $env:VDRM_WDDM_DEBUG='1'
    $env:GALLIUM_DRIVER='zink'
    $env:MESA_LOADER_DRIVER_OVERRIDE='zink'
    foreach($t in $tests) {
        $heading="=== $Arch $t ===";Write-Host $heading;Add-Content $log $heading
        $mode=switch($t){'Vulkan'{'--vulkan'} 'OpenCL'{'--opencl'} 'GLES1'{'--gles1'} 'GLES2'{'--gles2'}}
        $exe=if($t -like 'GLES*'){Join-Path $dir "gles-probe-$Arch.exe"}else{Join-Path $dir "r14-probe-$Arch.exe"}
        $o=Join-Path $env:TEMP ("R14-"+[guid]::NewGuid()+".out")
        $err="$o.err"
        $proc=$null
        try {
            $proc=Start-Process -FilePath $exe -ArgumentList @($mode,('"' + $dir + '"')) -WorkingDirectory $dir -RedirectStandardOutput $o -RedirectStandardError $err -PassThru
            if(!$proc.WaitForExit(180000)) {$proc.Kill();$proc.WaitForExit();throw 'Probe timeout (180 seconds)'}
            $rc=$proc.ExitCode
            $out=(Get-Content -LiteralPath $o -Raw -ErrorAction SilentlyContinue)
            $stderr=(Get-Content -LiteralPath $err -Raw -ErrorAction SilentlyContinue)
            Add-Content -LiteralPath $log ($out+" "+$stderr)
            $out|Write-Host
            $marker=switch($t){'Vulkan'{"VULKAN_QUEUE_FILL_PASS 256/256 architecture=$Arch"} 'OpenCL'{"OPENCL_GPU_COMPUTE_PASS 256/256 architecture=$Arch"} 'GLES1'{"PASS --gles1 architecture=$Arch"} 'GLES2'{"PASS --gles2 architecture=$Arch"}}
            $valid=$rc -eq 0 -and $out.Contains($marker)
            if($t -like 'GLES*') {
                $valid=$valid -and $out.Contains('Adreno (TM) 830') -and $out.Contains('MESA_TURNIP') -and $out.Contains('center RGBA=255,0,0,255')
                # Private ICD must appear in loader's actual selected-device path, not merely loaded DLLs.
                $expected=Join-Path $dir 'viogpu_gl_vk_'
                $selected=@(($stderr -split '\r?\n')|Where-Object {$_ -match 'Using.*Adreno.*830.*with driver:' -and $_ -match [regex]::Escape($dir) -and $_ -match ("viogpu_gl_vk_"+$Arch+"\.dll")})
                if(!$selected.Count){$valid=$false}
            }
            $line="RESULT $Arch $t "+$(if($valid){'PASS'}else{'FAIL'})+" EXIT_CODE=$rc"
            if(!$valid){$bad++}
        } catch {
            $bad++
            foreach($path in @($o,$err)){if(Test-Path $path){Add-Content $log (Get-Content $path -Raw)}}
            $line="RESULT $Arch $t FAIL: $_"
        } finally {
            if($proc){$proc.Dispose()}
            Remove-Item $o,$err -Force -ErrorAction SilentlyContinue
        }
        Write-Host $line;Add-Content $log $line
    }
} finally {
    foreach($n in $names){if($null -eq $saved[$n]){Remove-Item -LiteralPath "Env:$n" -ErrorAction SilentlyContinue}else{[Environment]::SetEnvironmentVariable($n,$saved[$n],'Process')}}
}
$summary=Get-Content $log|Select-String '^(RESULT |ARCH=|IMAGE_MACHINE=|GPU=|MODULE=|GL_RENDERER=|GL_VERSION=|VULKAN_QUEUE_FILL_PASS|OPENCL_GPU_COMPUTE_PASS|PASS --gles|FAIL |LOAD_ERROR=|center RGBA=)'
$summary|Out-Host
try{$summary|Out-String -Width 300|Set-Clipboard}catch{}
Write-Host "LOG=$log"
if($bad){exit 1}
exit 0
