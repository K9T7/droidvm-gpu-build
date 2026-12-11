$ErrorActionPreference='Stop'
$out=(New-Item -ItemType Directory -Force proxies).FullName
$src=(Resolve-Path r162/proxy.cpp).Path
$vswhere=Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs=& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if(!$vs){throw 'MSVC not found'}
$dev=Join-Path $vs 'Common7\Tools\VsDevCmd.bat'
foreach($family in 'dx11','dx12'){
    $symbol=if($family -eq 'dx11'){'OpenAdapter10_2'}else{'OpenAdapter12'}
    $define=if($family -eq 'dx12'){'/DD3D12_PROXY'}else{''}
    $dir=(New-Item -ItemType Directory -Force (Join-Path $out $family)).FullName
    $def=Join-Path $dir 'proxy.def'
    @('EXPORTS',$symbol)|Set-Content $def -Encoding ascii
    $cmd=Join-Path $dir 'build.cmd'
    $rsp=Join-Path $dir 'native-inputs.rsp'
    @('@echo off',"call `"$dev`" -no_logo -host_arch=x64 -arch=arm64",'if errorlevel 1 exit /b 1',
      "cl /nologo /W3 /EHsc /MT /LD $define `"$src`" /Fo`"$dir/native.obj`" /link /DEF:`"$def`" /OUT:`"$dir/native.dll`" /LINKREPROFULLPATHRSP:`"$rsp`"",
      'if errorlevel 1 exit /b 1')|Set-Content $cmd -Encoding ascii
    & cmd.exe /d /c $cmd
    if($LASTEXITCODE){throw "$family native compile failed"}
    $inputs=@(Get-Content $rsp|Where-Object {$_ -match '(?i)\.(obj|lib)"$'})
    if(!$inputs.Count){throw 'No native link inputs'}
    $merge=Join-Path $dir 'merge.rsp'
    $inputs|Set-Content $merge -Encoding ascii
    $dll=Join-Path $out ("$family"+"um_hybrid.dll")
    @('@echo off',"call `"$dev`" -no_logo -host_arch=x64 -arch=arm64",'if errorlevel 1 exit /b 1',
      "cl /nologo /W3 /EHsc /MT /c /arm64EC $define `"$src`" /Fo`"$dir/ec.obj`"",'if errorlevel 1 exit /b 1',
      "link /DLL /MACHINE:ARM64X `"$dir/ec.obj`" @`"$merge`" /DEFARM64NATIVE:`"$def`" /DEF:`"$def`" /OUT:`"$dll`"",'if errorlevel 1 exit /b 1',
      "dumpbin /headers /exports `"$dll`" > `"$dir/inspection.txt`"",'if errorlevel 1 exit /b 1')|Set-Content $cmd -Encoding ascii
    & cmd.exe /d /c $cmd
    if($LASTEXITCODE){throw "$family ARM64X link failed"}
    $inspection=Get-Content "$dir/inspection.txt" -Raw
    if($inspection -notmatch [regex]::Escape($symbol)){throw 'Missing UMD export'}
    if($inspection -notmatch '(?i)ARM64X|ARM64.*\(ARM64X\)'){throw 'ARM64X header not confirmed'}
}
