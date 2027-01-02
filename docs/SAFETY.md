# Falcon FPV Safety

Falcon FPV is designed around a zero-brick flash and recovery policy. Five independent
software layers keep a bad profile, a crashed encoder or an interrupted update from turning
the Mario AIO into a brick. None of these layers writes to U-Boot.

## U-Boot Protection Range (`0x00000-0x50000`)

The SPI NOR layout on the Mario AIO (`SSC338Q` / Star6E) is checked against live `/proc/mtd`:

| MTD | Name | Size | Flash range | Handling |
|---|---|---|---|---|
| `mtd0` | `boot` | `0x00040000` (256 KiB) | `0x00000-0x3FFFF` | Hard-blocked. U-Boot is never read-modify-written by Falcon. |
| `mtd1` | `env` | `0x00010000` (64 KiB) | `0x40000-0x4FFFF` | Hard-blocked. Boot environment is never modified by Falcon. |
| `mtd2` | `kernel` | live partition size, max `0x200000` (2 MiB) | starts `0x50000` | Writable only through the guarded OTA/flash paths. |
| `mtd3` | `rootfs` | live partition size, max `0x800000` (8 MiB) | after kernel | Writable only through the guarded OTA/flash paths. |

Guards enforced in code:

- `air/falcon-air/src/ota.c` rejects any target string containing `mtd0` or `mtd1` and any
  target or offset below `0x50000` (`FALCON_OTA_UBOOT_END_OFFSET`). It validates that `/proc/mtd`
  reports `mtd0 = 0x00040000 "boot"` and `mtd1 = 0x00010000 "env"`, that `mtd2` does not exceed
  `0x200000` and `mtd3` does not exceed `0x800000`, and that any explicit offset matches the
  canonical layout (`kernel` at `0x50000`, `rootfs` at `0x50000 + mtd2 size`).
- Studio's OTA validator (`studio/src/vtx/ota_flasher.cpp`, covered by
  `test_ota_uboot_and_sha256_guards`) applies the same U-Boot and size limits before upload.
- `firmware/flash_falcon.ps1` and `firmware/flash_falcon.sh` verify locally that the kernel is
  `<= 0x200000` and the rootfs is `<= 0x800000`, require live `/proc/mtd` to show
  `mtd0: 00040000 "boot"`, `mtd1: 00010000 "env"`, `mtd2 "kernel"` and `mtd3 "rootfs"`, check
  images against the live `mtd2`/`mtd3` sizes, verify SHA-256 on the device, and only then run
  `flashcp` against `/dev/mtd2` and `/dev/mtd3`.
- Neither flash script ever opens `/dev/mtd0` or `/dev/mtd1`.

## Layer 1: USB Safe Mode (`USB_SAFE_OFF` + `udhcpd` on `eth0`)

The Corechip SR9900 USB-C Ethernet controller wakes when USB-C is attached. The init script
`/etc/init.d/S90falcon` brings up `eth0` at `192.168.1.10/24` and starts `udhcpd` with
`/etc/udhcpd-eth0.conf` (pool `192.168.1.50-192.168.1.100`, lease 86400 s). Dropbear listens
on port 22 and the Falcon HTTP API on port 8080.

- When `eth0` carrier is up (USB-C attached), `falcon_sup_logic_resolve` selects
  `USB_SAFE_OFF`: the encoder may run for local diagnostics, but the RF TX worker is not
  started. There is no automatic RF transmission while the board is powered from a PC USB port.
- Bench RF is opt-in and volatile: `POST /api/v1/bench_rf` with
  `{"enable": true, "lipo_confirmed": true}` sets `USB_BENCH_ON` in RAM only, clamped to
  `txp <= 12`. An optional `"bench_high_power": true` (also RAM-only, resets on reboot,
  requires `lipo_confirmed=true`, antennas + cooling fan) unlocks up to `flight_tx_power`
  (`<= 45` 1T1R / `<= 20` STBC) with a hard thermal auto-clamp: SoC `>= 75.0 C` immediately
  clamps TX back to `<= 12` (releasing below `70.0 C`) and reports `thermal_tx_clamped=true`.
- If MSP battery telemetry reports `vbat > 6000 mV` while on USB, the supervisor automatically
  enters `USB_BENCH_ON` with the default `<= 12` cap.
- When `eth0` carrier is down (standalone LiPo flight, including `vbat=0` when no FC MSP wire
  is attached — **intentional design**: GND+LiPo without FC UART must always enter `FLIGHT`),
  the state becomes `FLIGHT`: HTTP is turned off, RF and encoder run at full
  `flight_tx_power` (`35` on `g3_sdr_1080`/`g3_sdr`, `40` on `g3_sdr_lr`), hard-clamped to 45
  for 1T1R (`stbc=0`) and 20 for 2T2R (`stbc=1`) in `falcon_clamp_flight_tx_power`.
- During the first 4 seconds after boot (`FALCON_BOOT_SETTLE_SEC`), the supervisor waits for
  USB-C negotiation to settle before trusting the `eth0` carrier state.
- USB-only brownout guard: once `eth0` carrier has been seen since boot (`usb_seen`), a later
  carrier loss without a LiPo (`vbat <= 6000 mV` or no MSP telemetry) stays in `USB_SAFE_OFF`
  with RF TX and the encoder stopped instead of falling back to `FLIGHT` and firing the PA on
  PC USB power. A confirmed LiPo (`vbat > 6000 mV`) still transitions to `FLIGHT` normally.
  Every power/eth0/RF-state transition is logged as `[sup] power=... eth0=... rf_state=...`.

## Layer 2: 15-Second Watchdog Rollback + `config_revision`

- Every config change is staged to `/etc/falcon/pending_config.json`; `config.json` and
  `last_good.json` are untouched until the commit.
- The supervisor arms `/dev/watchdog` with a 10-second timeout (`WATCHDOG_TIMEOUT_SEC`) and pets
  it from its main loop. `--no-watchdog` is only for the RAM-only bench runner.
- A pending config uses `FALCON_HEALTH_COMMIT_SEC = 15` seconds as the **maximum** safety
  timeout, with safe **early commit** (`~2–4 s` total after apply) once health is already
  proven:
  - In `USB_SAFE_OFF`: commits after `2 s` once config is validated, waybeam is patched,
    HTTP is up, and 0 strikes occurred.
  - In `USB_BENCH_ON` / `FLIGHT`: commits after `3 s` once `waybeam` has been up `>= 3 s`
    with 0 strikes, frames are flowing (`fps > 5` or `tx_frames` advancing), and
    `tx_worker` reports `radio_ready && !radio_failed`.
  On commit, `falcon_config_commit_pending` atomically writes `config.json` and
  `last_good.json` and removes `pending_config.json`.
- **Heartbeat boot-guard:** `falcon-air` atomically writes `/tmp/falcon-air.heartbeat` every
  ~1 s across **all** RF states (including `FLIGHT`, where HTTP `:8080` is intentionally off).
  `falcon-boot-guard.sh` checks PID liveness + heartbeat age (`<= 15 s`), eliminating false
  rollbacks in `FLIGHT` and fixing the old `wget`-absent fail-open path.
- Direct C MicroSD `FALCON_RESET` parity: `falcon_sd_recovery_check()` also restores
  `/rom/etc/waybeam.json` (or removes stale `/etc/waybeam.json`), matching `falcon-sd-rescue.sh`.
- If health fails past the verify timeout, or if a crash/reboot leaves
  `pending_config.json` on disk, `falcon_config_load_with_rollback` deletes the pending file
  and loads `last_good.json` (then `config.json`, then compiled-in defaults).
- Corrupt config files are quarantined as `config.json.corrupt` / `last_good.json.corrupt`;
  when `last_good.json` is valid it repairs `config.json` atomically. A corrupt file therefore
  counts as one rollback event instead of incrementing `rollback_cnt` on every reboot.
- `config_revision` increments on every apply and rollback; `rollback_cnt` is persisted in
  `/etc/falcon/rollback_cnt` and reported in telemetry and status responses.
- While a rollback/fallback state is active, `/etc/falcon/rollback_active` is written and the
  status JSON exposes `"rollback_active": true`. It is cleared by a successful health commit
  (fast early commit or the 15 s maximum) or a successful OTA commit, and the state is also
  mirrored into `falcon-air`'s supervisor state for the TX worker.
- One-time `FALCON_CONFIG_SCHEMA_VER = 5` reconcile on boot upgrades stale named G3 SDR
  configs (all seven `g3_sdr*`, including earlier pre-LDPC BCC schema 0–4 overlays) to the
  current 10 MHz + LDPC=1 preset values, stamps `schema_ver=5` to flash, and then
  preserves later user edits (`txp`, `gop`, `roi`, `noise`, etc.); `custom` configs and
  `SAFE_MODE` boots are untouched.
- Normal boot with valid configs performs zero flash writes.

## Layer 3: 3-Strike Safe Mode

- Crash or fatal-fault events (waybeam encoder crash loop, RTL8812AU radio failure) call
  `falcon_sup_logic_record_strike`.
- Three strikes within `FALCON_STRIKE_WINDOW_SEC = 30` seconds (`FALCON_STRIKE_LIMIT = 3`) latch
  `SAFE_MODE` (`rf_state = 3`, `safe_mode = 1`): RF transmission and encoder are stopped cold
  until the latch is cleared.
- Clear the latch with `POST /api/v1/safe_mode/clear` (for example from Falcon Studio or curl)
  after fixing the cause. The fault string is exposed as `safe_mode_fault` in status.

## Layer 4: MicroSD Rescue, Rootfs Update & Boot Guard (Zero-Serial)

The early boot script `/etc/init.d/S39falcon-rescue` runs `/usr/bin/falcon-sd-rescue.sh`
before `waybeam`, `falcon-air` and RF start (S90). It probes `/mnt/mmcblk0p1` then
`/mnt/mmcblk0` (plus any already-mounted path) with a short 3-second mount timeout, so a
microSD formatted as a superfloppy (`mmcblk0`) or partitioned (`mmcblk0p1`) both work.
`falcon-air` independently probes its configured `--sd-dir` plus `/mnt/mmcblk0` and
`/mnt/mmcblk0p1` for compatibility markers. No UART adapter or network is required.

| File on MicroSD root | Effect |
|---|---|
| `FALCON_SAFE_MODE` | Boots `falcon-air` into `SAFE_MODE` with RF TX and encoder off; fault reads `MicroSD FALCON_SAFE_MODE marker detected`. Remove the file to return to normal operation. |
| `FALCON_RESET.txt` (or legacy `FALCON_RESET`) | `falcon-sd-rescue.sh` backs up current configs to `FALCON_BACKUP/`, restores factory `config.json`, `last_good.json` and `waybeam.json` from the read-only `/rom` lower rootfs, removes `pending_config.json`/`rollback_*`/`ota_status.json`, consumes both markers, writes `FALCON_RESET.done` and appends to `FALCON_RESCUE.log`. If `/rom` has no config copy, overlay configs are removed so compiled-in defaults load. `falcon-air` also accepts either marker directly if the shell step did not run. |
| `falcon-update.tar.gz` + `falcon-update.tar.gz.sha256` | Rootfs-only update package (contains `falcon-update.manifest`, `rootfs.squashfs`, `falcon-release.json`). Verified before any write: outer SHA-256, no path/symlink tar members, `format=falcon-update-v1`, `partition=rootfs`, `dev=/dev/mtd3` only, inner size and SHA-256, and SquashFS magic `hsqs`. On success only `/dev/mtd3` is written, the package is renamed `falcon-update.applied`, `FALCON_RESCUE.log` records the commit/size/hash, and the VTX reboots. Any failure renames it `falcon-update.failed` and performs **zero** flash writes. |
| `falcon.json` | Parsed and bounds-validated (TX clamped), then imported as `config.json` and `last_good.json`; pending config is removed. Invalid JSON or out-of-range fields are rejected. |

### Ethernet-first boot guard (`S05falcon-net`)

- `/etc/init.d/S05falcon-net` starts before the rest of userland and runs
  `/usr/bin/falcon-netguard.sh`: writes static `/etc/network/interfaces.d/eth0`
  (`192.168.1.10/24`), raises `eth0` with `ifconfig`, starts `udhcpd` on
  `/etc/udhcpd-eth0.conf`, and stays resident (5 s loop) so USB-C hotplug/enumeration and
  late network scripts cannot drop the service address.
- The stock DHCP `S40network` watcher is removed from the image (it ran `ifup eth0`/`udhcpc`
  and could overwrite the static address). The stock `S30customizer`/`customizer.sh` are also
  removed so first boot cannot call `fw_setenv` (U-Boot env write) or unrelated vendor setup.

### Boot guard & known-good fallback (`S90falcon` + `falcon-boot-guard.sh`)

- `S00falcon-sync-overlay` runs `/usr/bin/falcon-sync-overlay.sh` before `S05`/`S39`/`S90`:
  if the OpenIPC overlay upper directory still holds stale copies of firmware-owned files
  (`falcon-air`, `waybeam`, manifests, Falcon init scripts/helpers) from an earlier
  direct-copy deployment, they are refreshed from the newly flashed `/rom` lower rootfs.
  User configuration under `/etc/falcon` is left untouched.
- `S90falcon` copies `/etc/falcon/known_good/falcon-air` to `/tmp/falcon-air.fallback`, then
  runs a respawn loop for `/usr/bin/falcon-air` (or the fallback binary when
  `/tmp/falcon-air.use_fallback` exists or the primary is missing). Three quick exits select
  the fallback; the loop keeps the supervisor HTTP/logs recoverable without a reboot.
- `/usr/bin/falcon-boot-guard.sh daemon` health-probes the air unit (PID plus HTTP
  `/api/status`, or `FALCON_HEALTH_CMD` in sandbox tests). State lives in
  `/tmp/falcon-boot-guard.state`: `probing` -> `healthy` after healthy ticks, or
  `rollback` (sets `use_fallback`, kills the unhealthy primary so the respawn loop starts the
  known-good binary) -> `failed` if the fallback is also unhealthy. Logs go to
  `/tmp/falcon-boot-guard.log`.

### Cooling fan and `vbat` reality

- **Fan:** there is no software fan/PWM control in Falcon `falcon-air`, in the donor kernel
  drivers/DTS or in the donor rootfs init scripts; `USB_BENCH_ON` only gates RF TX and
  `waybeam`. Do not guess PWM channels or GPIOs: use an externally powered fan on the bench.
- **`vbat`:** the donor kernel has no ADC/IIO/hwmon battery driver. The only battery reading
  comes from the flight controller's MSP UART (`/dev/ttyS2`, 115200 8N1; MSP `110` ANALOG and
  `130` BATTERY_STATE). `falcon_msp_uart_vbat_mv` returns `0` when no FC telemetry arrives or
  the reading is stale (>3 s), and `/api/status` reports it as `lipo_vbat_mv`. Falcon Studio's
  `format_vbat` renders `0` as `N/A (no FC)` and valid readings as e.g. `15.4 V` in the
  Advanced diagnostics, Live telemetry drawer and Flash view. TLM2 keeps the existing
  `rollback_cnt` field on `falcon-link` v2 with no wire change.

## Layer 5: Synchronous `prepare_flash` + Streaming `/api/v1/ota`

Falcon-owned OTA endpoints run before any waybeam proxy:

- `POST /api/v1/prepare_flash` synchronously stops RF TX and waybeam (waiting for confirmed
  stop, up to 3 seconds) before returning `200` with the `/proc/mtd` layout, then enters
  `FLASH_PREP` (`rf_state = 4`). While in `FLASH_PREP`, apply, bench RF and clear-safe-mode
  requests are rejected.
- `POST /api/v1/ota?partition=rootfs|kernel&sha256=<64hex>[&offset=...][&reboot=0|1]`:
  - Requires `FLASH_PREP` to be active.
  - Streams the request body (`Content-Length` or chunked) to `/tmp/falcon_ota.bin`; the image is
    never buffered in heap.
  - Validates partition name, canonical offset, live `/proc/mtd` layout and maximum size before
    and after the upload.
  - Validates the image container header before writing (SquashFS `hsqs`/`sqsh` for rootfs,
    uImage `0x27051956` or FIT `0xd00dfeed` for kernel).
  - Computes SHA-256 on the device and refuses to write on mismatch.
  - Records `/etc/falcon/ota_status.json` (`writing` -> `failed` or `flashed_pending_reboot`),
    writes via `mtd write` (the rootfs helper wraps `flashcp`) with `flashcp` fallback, calls
    `sync()`, removes the temp file, and reboots only when `reboot=1` (default) was requested.
    Failures return HTTP 500, never HTTP 200. On success it also clears any previous
    `rollback_active` marker/fallback state. At the next boot the supervisor compares the
    flashed `image_commit` with its compiled-in commit and updates `last_ota_status` to
    `applied_verified` or `flash_not_applied_rolled_back`.
  - Falcon Studio does not report success after upload: it shows `Uploading` ->
    `Writing/Flashing on VTX` -> `Waiting for Reboot` -> `Reconnecting` ->
    `Verifying Running Commit`, and requires the reconnected VTX's live `fw_commit` (and
    `fw_build_time`) to match the image manifest; mismatch is shown as red
    `Flash Not Applied / Rolled Back`.
- Host-side flash scripts perform their own local size/hash checks, call `prepare_flash`, wait
  through a 5-second status stability check, verify live `/proc/mtd`, copy images to `/tmp`,
  verify remote SHA-256 with `sha256sum -c`, flash `mtd2` then `mtd3`, `sync`, and reboot.

## RAM-Only Bench Testing

Before flashing a new build, test it in RAM with `scripts/bench_run_tmp.sh`:

```bash
bash scripts/bench_run_tmp.sh 192.168.1.10
```

The script copies binaries and configs into `/tmp/falcon` on the target over SSH, temporarily
stops stock `majestic`/`wfb_tx`/`wfb_rx` processes in RAM, starts `falcon-air` with
`--no-watchdog`, and cleans up on exit. Nothing is written to flash; rebooting the Mario AIO
restores the stock firmware. Bench RF stays off under `USB_SAFE_OFF` unless explicitly enabled
with `lipo_confirmed`.

## Safe LiPo Flashing Procedure

Physical requirements:

1. Connect a charged LiPo flight battery. USB-C alone is not sufficient: the flash scripts
   refuse to run without explicit LiPo confirmation (`-ConfirmLiPo` or `--confirm-lipo`), and a
   brownout during `mtd2`/`mtd3` writes can corrupt the image.
2. Attach both 5 GHz antennas before powering the VTX. Never transmit without antennas attached.
3. Keep the VTX ventilated during bench operation; the SoC and PAs heat up even at bench power.

Steps:

```powershell
# 1. Local checks only (no device writes), from the repository root
.\firmware\flash_falcon.ps1 -VtxHost 192.168.1.10 -ConfirmLiPo -DryRun

# 2. Real flash: LiPo connected alongside USB-C, antennas attached
.\firmware\flash_falcon.ps1 -VtxHost 192.168.1.10 -ConfirmLiPo
```

```bash
# WSL2 / Linux equivalent
DRY_RUN=1 bash firmware/flash_falcon.sh 192.168.1.10 --confirm-lipo
bash firmware/flash_falcon.sh 192.168.1.10 --confirm-lipo
```

The scripts expect `firmware/out/uImage.ssc338q` and
`firmware/out/rootfs.squashfs.ssc338q` (or `KERNEL_PATH`/`ROOTFS_PATH` overrides), reach the VTX
at `192.168.1.10`, and reboot the unit when complete. Do not disconnect USB-C or LiPo during
the write. If a unit becomes unreachable after an interrupted apply, use the MicroSD
`FALCON_SAFE_MODE`, `FALCON_RESET.txt` (or legacy `FALCON_RESET`) or rootfs-only update package
`falcon-update.tar.gz` + `.sha256`; U-Boot and env are never touched by Falcon tooling.

## Hard-Brick Limits (What SD/OTA Rescue Cannot Fix)

Falcon tooling writes only `mtd2` (kernel, via SSH/OTA flash scripts) and `mtd3` (rootfs, via
SSH/OTA/SD update). It never writes `mtd0` (U-Boot) or `mtd1` (env), and the microSD rescue
path is strictly rootfs/config-only. Recovery therefore assumes that U-Boot, the kernel and
enough of Linux still boot to run `S39falcon-rescue`/`falcon-air` and read the microSD card.

The following cannot be repaired by microSD rescue, OTA or SSH and need a UART/SPI NOR
programmer (or board repair): erased/corrupted U-Boot or env (`mtd0`/`mtd1`), a corrupt/damaged
kernel (`mtd2`) with no working boot slot, physical flash failure, dead SoC/PMIC/RF hardware,
or a damaged microSD slot/card. A brownout during `mtd2`/`mtd3` writes is the main software
risk, which is why LiPo power is mandatory and `prepare_flash` stops RF/encoder first. The SD
update package is rootfs-only; kernel changes require the serial/USB flash script or the OTA
kernel endpoint with a verified `uImage`.
