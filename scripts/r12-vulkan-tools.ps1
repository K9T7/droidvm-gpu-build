$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$sdk = 'C:\Program Files (x86)\Windows Kits\10\bin'
$inf2cat = Get-ChildItem $sdk -Recurse -Filter Inf2Cat.exe -ErrorAction SilentlyContinue | Where-Object FullName -match '\\x64\\' | Sort-Object FullName -Descending | Select-Object -First 1
if (-not $inf2cat) {
    $ver = ((Get-Content versions.env | Where-Object { $_ -match '^NUGET_VER=' }) -split '=',2)[1].Trim()
    Write-Host "Downloading WDK $ver"
    Invoke-WebRequest "https://api.nuget.org/v3-flatcontainer/microsoft.windows.wdk.x64/$ver/microsoft.windows.wdk.x64.$ver.nupkg" -OutFile wdk.zip -TimeoutSec 120
    Expand-Archive wdk.zip wdk-nuget
    $inf2cat = Get-ChildItem wdk-nuget -Recurse -Filter Inf2Cat.exe | Select-Object -First 1
}
$signtool = Get-ChildItem $sdk -Recurse -Filter signtool.exe | Where-Object FullName -match '\\x64\\' | Sort-Object FullName -Descending | Select-Object -First 1
if (-not $inf2cat -or -not $signtool) { throw 'Missing signing tools' }
"INF2CAT=$($inf2cat.FullName)" | Out-File $env:GITHUB_ENV -Append -Encoding utf8
"SIGNTOOL=$($signtool.FullName)" | Out-File $env:GITHUB_ENV -Append -Encoding utf8
Write-Host "Inf2Cat: $($inf2cat.FullName)"
Write-Host "SignTool: $($signtool.FullName)"
