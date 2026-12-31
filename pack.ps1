# Builds LiteTaskbar and stages a release zip in dist\.
#
#   powershell -ExecutionPolicy Bypass -File pack.ps1 -Version 2.0.0

param(
    [Parameter(Mandatory = $true)]
    [string]$Version,

    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$out = Join-Path $root 'Setup\x64\Release'
$stage = Join-Path $root "dist\LiteTaskbar-$Version"
$zip = Join-Path $root "dist\LiteTaskbar-$Version.zip"

if (-not $SkipBuild) {
    & (Join-Path $root 'build.bat')
    if ($LASTEXITCODE -ne 0) { throw 'build.bat failed' }

    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) { throw 'vswhere.exe not found' }
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw 'Visual Studio with the C++ toolset not found' }

    & (Join-Path $vs 'MSBuild\Current\Bin\MSBuild.exe') (Join-Path $root 'Setup\LiteTaskbarSetup.vcxproj') `
        -restore -p:Configuration=Release -p:Platform=x64 -v:m -nologo
    if ($LASTEXITCODE -ne 0) { throw 'the setup app build failed' }
}

if (-not (Test-Path $out)) { throw "build output not found: $out" }

if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Path $stage -Force | Out-Null

$skip = '.pdb', '.lib', '.exp', '.obj', '.ilk'
Get-ChildItem $out -File | Where-Object { $_.Extension -notin $skip } |
    Copy-Item -Destination $stage -Force
# Always stage the freshly built engine and TAP (avoids lock if explorer has $out\LiteTaskbarTap.dll loaded).
Copy-Item (Join-Path $root 'LiteTaskbar.exe') $stage -Force
Copy-Item (Join-Path $root 'LiteTaskbarTap.dll') $stage -Force
Get-ChildItem $out -Directory |
    Where-Object { $_.Name -notmatch '^[a-z]{2,3}(-[A-Za-z]{2,4})+$' -or $_.Name -ieq 'en-us' } |
    ForEach-Object { Copy-Item $_.FullName $stage -Recurse -Force }
Copy-Item (Join-Path $root 'README.md') $stage -Force
Copy-Item (Join-Path $root 'Enable startup.bat'), (Join-Path $root 'Disable startup.bat') $stage -Force

if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip -CompressionLevel Optimal

'{0} -> {1:N1} MB' -f $zip, ((Get-Item $zip).Length / 1MB)
