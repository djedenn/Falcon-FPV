param(
    [switch]$Force
)

$ErrorActionPreference = 'Stop'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$StudioDir = Split-Path -Parent $PSScriptRoot
$DepsDir   = Join-Path $StudioDir ".deps"
$FontsDir  = Join-Path $StudioDir "assets\fonts"
$AssetsDir = Join-Path $StudioDir "assets"

New-Item -ItemType Directory -Force -Path $DepsDir, $FontsDir, $AssetsDir | Out-Null

function Get-FileCached {
    param([string]$Url, [string]$OutFile)
    if (-not $Force -and (Test-Path $OutFile) -and ((Get-Item $OutFile).Length -gt 1024)) {
        Write-Host "[cached] $OutFile"
        return
    }
    Write-Host "[download] $Url -> $OutFile"
    $wc = New-Object System.Net.WebClient
    $wc.Headers.Add("User-Agent", "FalconStudio-DepFetcher/1.0")
    $wc.DownloadFile($Url, $OutFile)
}

# 1. SDL3 MSVC x64 devel package
$SdlRoot = Join-Path $DepsDir "sdl3"
if ($Force -or -not (Test-Path (Join-Path $SdlRoot "include\SDL3\SDL.h"))) {
    Write-Host "[sdl3] Querying latest SDL3 release..."
    $headers = @{ "User-Agent" = "FalconStudio-DepFetcher/1.0" }
    $rel = Invoke-RestMethod -Uri "https://api.github.com/repos/libsdl-org/SDL/releases/latest" -Headers $headers
    $asset = $rel.assets | Where-Object { $_.name -match '^SDL3-devel-.*-VC\.zip$' } | Select-Object -First 1
    if (-not $asset) {
        throw "Could not find SDL3-devel-*-VC.zip asset in latest SDL3 release"
    }
    $zip = Join-Path $DepsDir $asset.name
    Get-FileCached $asset.browser_download_url $zip
    $tmp = Join-Path $DepsDir "_sdl_tmp"
    if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
    Expand-Archive -Path $zip -DestinationPath $tmp -Force
    $inner = Get-ChildItem -Directory $tmp | Select-Object -First 1
    if (Test-Path $SdlRoot) { Remove-Item -Recurse -Force $SdlRoot }
    Move-Item -Path $inner.FullName -Destination $SdlRoot
    Remove-Item -Recurse -Force $tmp
    Write-Host "[sdl3] Installed to $SdlRoot"
} else {
    Write-Host "[sdl3] Already present at $SdlRoot"
}

# 2. FFmpeg Win64 GPL shared SDK (includes headers, .lib import libs, and .dll runtime)
$FfmpegRoot = Join-Path $DepsDir "ffmpeg"
if ($Force -or -not (Test-Path (Join-Path $FfmpegRoot "include\libavcodec\avcodec.h"))) {
    $ffUrl = "https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/ffmpeg-n7.1-latest-win64-gpl-shared-7.1.zip"
    $ffZip = Join-Path $DepsDir "ffmpeg-n7.1-win64-gpl-shared.zip"
    try {
        Get-FileCached $ffUrl $ffZip
    } catch {
        Write-Host "[ffmpeg] Exact 7.1 URL failed, querying BtbN latest release..."
        $headers = @{ "User-Agent" = "FalconStudio-DepFetcher/1.0" }
        $rel = Invoke-RestMethod -Uri "https://api.github.com/repos/BtbN/FFmpeg-Builds/releases/tags/latest" -Headers $headers
        $asset = $rel.assets | Where-Object { $_.name -match 'win64-gpl-shared.*\.zip$' -and $_.name -match 'n7\.1|master' } | Select-Object -First 1
        if (-not $asset) {
            $asset = $rel.assets | Where-Object { $_.name -match 'win64-gpl-shared.*\.zip$' } | Select-Object -First 1
        }
        if (-not $asset) { throw "Could not find FFmpeg win64-gpl-shared zip" }
        Get-FileCached $asset.browser_download_url $ffZip
    }
    $tmp = Join-Path $DepsDir "_ff_tmp"
    if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
    Expand-Archive -Path $ffZip -DestinationPath $tmp -Force
    $inner = Get-ChildItem -Directory $tmp | Select-Object -First 1
    if (Test-Path $FfmpegRoot) { Remove-Item -Recurse -Force $FfmpegRoot }
    Move-Item -Path $inner.FullName -Destination $FfmpegRoot
    Remove-Item -Recurse -Force $tmp
    Write-Host "[ffmpeg] Installed to $FfmpegRoot"
} else {
    Write-Host "[ffmpeg] Already present at $FfmpegRoot"
}

# 3. libusb 1.0.27 source tarball (compiled cleanly as static lib with MSVC in CMakeLists)
$LibusbRoot = Join-Path $DepsDir "libusb"
if ($Force -or -not (Test-Path (Join-Path $LibusbRoot "libusb\libusb.h"))) {
    $url = "https://github.com/libusb/libusb/archive/refs/tags/v1.0.27.zip"
    $zip = Join-Path $DepsDir "libusb-1.0.27.zip"
    Get-FileCached $url $zip
    $tmp = Join-Path $DepsDir "_libusb_tmp"
    if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
    Expand-Archive -Path $zip -DestinationPath $tmp -Force
    $inner = Get-ChildItem -Directory $tmp | Select-Object -First 1
    if (Test-Path $LibusbRoot) { Remove-Item -Recurse -Force $LibusbRoot }
    Move-Item -Path $inner.FullName -Destination $LibusbRoot
    Remove-Item -Recurse -Force $tmp
    Write-Host "[libusb] Extracted to $LibusbRoot"
} else {
    Write-Host "[libusb] Already present at $LibusbRoot"
}

# 4. Fonts: Inter & JetBrains Mono
$fontMap = @{
    "Inter-Regular.ttf"         = "https://github.com/google/fonts/raw/main/ofl/inter/Inter%5Bopsz%2Cwght%5D.ttf"
    "JetBrainsMono-Regular.ttf" = "https://github.com/JetBrains/JetBrainsMono/raw/master/fonts/ttf/JetBrainsMono-Regular.ttf"
}
foreach ($kv in $fontMap.GetEnumerator()) {
    $dest = Join-Path $FontsDir $kv.Key
    try {
        Get-FileCached $kv.Value $dest
    } catch {
        Write-Warning "Optional font download failed ($($kv.Key)): $_"
    }
}

# 5. Synthetic 4-slice/frame H.265 stream for --sim loopback
$SimAsset = Join-Path $AssetsDir "sim_multislice.h265"
if ($Force -or -not (Test-Path $SimAsset) -or ((Get-Item $SimAsset).Length -lt 4096)) {
    $ffmpegCmd = Get-Command ffmpeg -ErrorAction SilentlyContinue
    if (-not $ffmpegCmd) {
        $ffmpegCmd = Get-Item (Join-Path $FfmpegRoot "bin\ffmpeg.exe") -ErrorAction SilentlyContinue
    }
    if ($ffmpegCmd) {
        $ffExe = if ($ffmpegCmd.Source) { $ffmpegCmd.Source } else { $ffmpegCmd.FullName }
        Write-Host "[sim] Generating 4-slice/frame 1280x720@60fps H.265 test bitstream via $ffExe..."
        & $ffExe -y -hide_banner -loglevel error `
            -f lavfi -i "testsrc2=size=1280x720:rate=60:duration=4" `
            -vf "drawbox=x=0:y=0:w=1280:h=44:color=0x09090B@0.85:t=fill,drawtext=text='FALCON v2 SIM LOOPBACK  |  1280x720p60  4-SLICE HEVC  |  FRAME %{n}':x=24:y=14:fontsize=20:fontcolor=0xF4F4F5" `
            -c:v libx265 -preset ultrafast -tune zerolatency -b:v 4500k -maxrate 4500k -bufsize 1500k `
            -x265-params "slices=4:bframes=0:keyint=30:min-keyint=30:repeat-headers=1:scenecut=0:rc-lookahead=0:info=0" `
            -f hevc $SimAsset
        if ($LASTEXITCODE -ne 0) {
            Write-Warning "ffmpeg drawtext failed (fontconfig?), retrying without drawtext..."
            & $ffExe -y -hide_banner -loglevel error `
                -f lavfi -i "testsrc2=size=1280x720:rate=60:duration=4" `
                -c:v libx265 -preset ultrafast -tune zerolatency -b:v 4500k -maxrate 4500k -bufsize 1500k `
                -x265-params "slices=4:bframes=0:keyint=30:min-keyint=30:repeat-headers=1:scenecut=0:rc-lookahead=0:info=0" `
                -f hevc $SimAsset
        }
        Write-Host "[sim] Generated $SimAsset ($((Get-Item $SimAsset).Length) bytes)"
    } else {
        Write-Warning "ffmpeg CLI not found to generate sim_multislice.h265"
    }
}
