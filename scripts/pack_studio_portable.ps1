param(
    [string]$BuildDir = "studio\build",
    [string]$OutDir   = "FalconStudio-Portable"
)

$ErrorActionPreference = "Stop"
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$BinDir = Join-Path $Root $BuildDir
$Dest   = Join-Path $Root $OutDir

$ExePath = Join-Path $BinDir "falcon-studio.exe"
if (-not (Test-Path $ExePath)) {
    throw "Missing $ExePath. Build studio first."
}

if (Test-Path $Dest) {
    Remove-Item -Recurse -Force $Dest
}
New-Item -ItemType Directory -Force -Path $Dest | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $Dest "assets") | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $Dest "air\configs") | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $Dest "out\star6e") | Out-Null

Copy-Item $ExePath $Dest -Force
Copy-Item (Join-Path $BinDir "*.dll") $Dest -Force
Copy-Item (Join-Path $BinDir "assets\*") (Join-Path $Dest "assets") -Recurse -Force
Copy-Item (Join-Path $Root "air\configs\falcon.default.json") (Join-Path $Dest "air\configs\") -Force
Copy-Item (Join-Path $Root "air\configs\waybeam.mario-aio.json") (Join-Path $Dest "air\configs\") -Force

foreach ($bin in @("falcon-air", "libfalcon_tmpcfg.so", "waybeam")) {
    $p = Join-Path $Root "out\star6e\$bin"
    if (Test-Path $p) {
        Copy-Item $p (Join-Path $Dest "out\star6e\") -Force
    }
}

$FwOut = Join-Path $Root "firmware\out"
if (Test-Path $FwOut) {
    $FwDest = Join-Path $Dest "firmware\out"
    New-Item -ItemType Directory -Force -Path $FwDest | Out-Null
    foreach ($fwf in @("uImage.ssc338q", "rootfs.squashfs.ssc338q", "falcon-release.json")) {
        $fp = Join-Path $FwOut $fwf
        if (Test-Path $fp) { Copy-Item $fp $FwDest -Force }
    }
}

$RunSimBat = "@echo off`r`ncd /d ""%~dp0""`r`nstart """" ""falcon-studio.exe"" --sim`r`n"
Set-Content -Path (Join-Path $Dest "RUN_SIM.bat") -Value $RunSimBat -Encoding ASCII

$Required = @("falcon-studio.exe", "SDL3.dll", "assets\sim_multislice.h265", "assets\falcon_logo.png", "assets\falcon_logo_mark.png")
foreach ($req in $Required) {
    if (-not (Test-Path (Join-Path $Dest $req))) {
        throw "Portable export verification failed: missing $req"
    }
}
if (-not (Get-ChildItem -Path $Dest -Filter "avcodec-*.dll" -ErrorAction SilentlyContinue)) {
    throw "Portable export verification failed: missing avcodec-*.dll"
}

$TotalBytes = (Get-ChildItem -Recurse -File $Dest | Measure-Object -Property Length -Sum).Sum
Write-Host ("Portable export ready: {0} ({1:N2} MB)" -f $Dest, ($TotalBytes / 1MB))
