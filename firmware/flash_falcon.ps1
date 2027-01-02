param(
    [string]$VtxHost = "192.168.1.10",
    [string]$SshUser = "root",
    [string]$KernelPath = "firmware\out\uImage.ssc338q",
    [string]$RootfsPath = "firmware\out\rootfs.squashfs.ssc338q",
    [switch]$ConfirmLiPo,
    [switch]$DryRun
)

$ErrorActionPreference = "Stop"

if (-not $ConfirmLiPo) {
    throw "ABORTED: LiPo flight battery must be connected alongside USB-C before flashing. Pass -ConfirmLiPo to proceed."
}

$MaxKernel = 0x200000
$MaxRootfs = 0x800000

foreach ($p in @($KernelPath, $RootfsPath)) {
    if (-not (Test-Path $p)) { throw "Missing image: $p" }
}

$KSize = (Get-Item $KernelPath).Length
$RSize = (Get-Item $RootfsPath).Length
if ($KSize -le 0 -or $KSize -gt $MaxKernel) { throw "ABORTED: Kernel size $KSize exceeds 0x200000 ($MaxKernel)" }
if ($RSize -le 0 -or $RSize -gt $MaxRootfs) { throw "ABORTED: Rootfs size $RSize exceeds 0x800000 ($MaxRootfs)" }

$KSha = (Get-FileHash $KernelPath -Algorithm SHA256).Hash.ToLower()
$RSha = (Get-FileHash $RootfsPath -Algorithm SHA256).Hash.ToLower()

Write-Host "[flash] Kernel: $KSize B ($KSha)"
Write-Host "[flash] Rootfs: $RSize B ($RSha)"
Write-Host "[flash] Zero-Serial SD rescue: firmware\out\falcon-update.tar.gz + .sha256 on the microSD root updates ONLY /dev/mtd3 (rootfs); FALCON_RESET.txt restores /rom configs."
Write-Host "[flash] Hard-brick limits: only /dev/mtd2 and /dev/mtd3 are written; U-Boot (/dev/mtd0) and env (/dev/mtd1) are never touched. Corrupted U-Boot/env or dead hardware needs UART/SPI recovery."
Write-Host "[flash] Step 1/5 — Preparing VTX (stopping RF & camera) via http://${VtxHost}:8080/api/v1/prepare_flash ..."

if ($DryRun) {
    Write-Host "[flash] DRY-RUN passed all local safety checks (no device changes made)."
    exit 0
}

$prep = Invoke-RestMethod -Method Post -Uri "http://${VtxHost}:8080/api/v1/prepare_flash" -Body "{}" -ContentType "application/json" -TimeoutSec 5
if (-not $prep.ok) { throw "prepare_flash failed" }

Write-Host "[flash] Verifying 5s link stability..."
for ($i = 0; $i -lt 5; $i++) {
    Start-Sleep -Seconds 1
    $st = Invoke-RestMethod -Method Get -Uri "http://${VtxHost}:8080/api/status" -TimeoutSec 2
    if (-not $st.ok) { throw "VTX status dropped during stability check" }
}

$mtdOut = (ssh -o StrictHostKeyChecking=accept-new "${SshUser}@${VtxHost}" "cat /proc/mtd") -join "`n"
Write-Host $mtdOut

if ($mtdOut -notmatch '(?m)^mtd0:\s+00040000\s+[0-9a-fA-F]+\s+"boot"\r?$' -or
    $mtdOut -notmatch '(?m)^mtd1:\s+00010000\s+[0-9a-fA-F]+\s+"env"\r?$') {
    throw "ABORTED: Unexpected U-Boot/env MTD layout (0x00000-0x50000 protected); refusing to flash."
}
if ($mtdOut -notmatch '(?m)^mtd2:\s+([0-9a-fA-F]+)\s+[0-9a-fA-F]+\s+"kernel"\r?$') {
    throw "ABORTED: Unexpected mtd2 kernel layout; refusing to flash."
}
$mtd2Max = [Convert]::ToUInt64($Matches[1], 16)
if ($mtdOut -notmatch '(?m)^mtd3:\s+([0-9a-fA-F]+)\s+[0-9a-fA-F]+\s+"rootfs"\r?$') {
    throw "ABORTED: Unexpected mtd3 rootfs layout; refusing to flash."
}
$mtd3Max = [Convert]::ToUInt64($Matches[1], 16)
if ($KSize -gt $mtd2Max -or $RSize -gt $mtd3Max) {
    throw "ABORTED: Image exceeds live /proc/mtd partition size (mtd2=$mtd2Max, mtd3=$mtd3Max)."
}

Write-Host "[flash] Step 2/5 — Uploading & verifying SHA-256..."
scp -O $KernelPath "${SshUser}@${VtxHost}:/tmp/uImage.ssc338q"
scp -O $RootfsPath "${SshUser}@${VtxHost}:/tmp/rootfs.squashfs.ssc338q"

Write-Host "[flash] Step 3/5 — Writing SPI NOR flash (/dev/mtd2 + /dev/mtd3) — typically 20-40 s. Normal to pause here; do NOT unplug power!"
$flashSw = [System.Diagnostics.Stopwatch]::StartNew()
$remoteCmd = @"
set -e
echo '$KSha  /tmp/uImage.ssc338q' | sha256sum -c -
echo '$RSha  /tmp/rootfs.squashfs.ssc338q' | sha256sum -c -
flashcp -v /tmp/uImage.ssc338q /dev/mtd2
flashcp -v /tmp/rootfs.squashfs.ssc338q /dev/mtd3
rm -f /tmp/uImage.ssc338q /tmp/rootfs.squashfs.ssc338q
sync
reboot
"@
ssh "${SshUser}@${VtxHost}" $remoteCmd
$flashSw.Stop()
Write-Host "[flash] Step 4/5 — Rebooting VTX & waiting for Ethernet — typically 20-45 s. 'Reconnecting' is completely normal while Linux & Ethernet boot! [Flash write: $([int]$flashSw.Elapsed.TotalSeconds)s]"
Write-Host "[flash] Step 5/5 — Flash complete (mtd2+mtd3 only). Confirm running commit via http://${VtxHost}:8080/api/v1/status once Ethernet returns. For headless recovery use microSD FALCON_RESET.txt / falcon-update.tar.gz (docs\SAFETY.md)."
