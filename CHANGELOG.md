# Changelog

All notable changes to Falcon FPV are documented in this file. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/). Version numbers are recorded here,
in release tags and in the Goggles 3 `mod.json`; product branding uses the project name only.

## [Unreleased]

Entries below the first item describe earlier iterations during this unreleased cycle; preset
values, schema versions and image/binary sizes cited there may be superseded by the top entry.

### Changed

- **Clean-CBR encoder defaults for `g3_sdr_1080`:** set `gopSize=1.0`, `qpDelta=0`, ROI
  disabled (`roiEnabled=false`, `roiQp=0`), driver QP bounds (`minQp=0`, `maxQp=0`),
  `noiseLevel=0` while keeping `1920x1080@60`, 1 slice, `4800 kbps` CBR, 10 MHz MCS2 LDPC,
  `RS(48,58)` interleaved, `txp=35` and `schema_ver=5`; synced in VTX and Studio presets,
  tests and docs.

- **Pre-publish truth sync and Studio `schema_ver` fix:**
  - README, AGENTS, CHANGELOG, GOGGLES3_CONTRACT, ARCHITECTURE, SAFETY, BUILDING,
    ADDING_HARDWARE and `site/index.html` now match the live-verified configuration: custom
    RX-only CEVA-XC DSP receiver (4-antenna coherent MRC + soft-LLR `FBL2` + native zero-resample
    `10/20 MS/s`) + ARM64 NEON IEEE 802.11n QC-LDPC on `10 MHz MCS2 LDPC` (`g3_sdr_1080`:
    `1920x1080@60`, `4,800 kbps`, `RS(48,58)`, `txp=35`; `99.995%` FCS, 0 display errors, 0
    `au_gap` steady state, `~2.5 ms` p95, clean stock O4 restore).
  - Preset/contract tables list all seven `g3_sdr*` profiles with `bw_mhz=10`, `ldpc=1`,
    `stbc=0`, 1 slice, `noiseLevel=0`, `schema_ver=5` and the current bitrates/RS parameters
    (`g3_sdr_1080` uses clean-CBR defaults `gopSize=1.0`, `qpDelta=0`, ROI disabled,
    `minQp=0`/`maxQp=0`; the other six use `minQp=20`/`maxQp=42`); roadmap lists the current
    next steps (outdoor flight/range testing, live PA `txp` calibration for `10 MHz MCS3/MCS4`
    `1080p@100`, future `20 MHz` out-of-ring/sliced DSP research); image sizes are quoted
    approximately (`~7.4 MB` rootfs, `~2.0 MB` kernel, `~330 KB` packed `falcon_rx`).
  - `FALCON_CONFIG_SCHEMA_VER=5` one-time boot reconcile upgrades schema 0–4 pre-LDPC BCC
    overlays to 10 MHz + LDPC=1 and preserves later user edits. Studio `FalconAirConfig` now
    carries, parses and serializes `schema_ver` (default 5), `studio/tests/test_studio_core.cpp`
    asserts the current presets and `schema_ver` round-trip, and the `/api/config` handler in
    `air/falcon-air/src/main.c` stamps legacy omitted `schema_ver` (`0`) to the current schema.
  - Studio's `g3_sdr_race` tag now reads `G3 720p100`; supervisor tests label the legacy
    4500 kbps simulation case explicitly.
  - Added `THIRD_PARTY_NOTICES.md` with an honest inventory of the vendored waybeam binary
    artifacts (26 `.so`, 6 `.ko`, 5 IQ `.bin`, HAL archive, simulator clip and libsalvage test
    capture; none are DJI files) and their license/provenance status.

- **Site declutter and `1080p60` priority clarification:**
  - Rebuilt `site/` as a six-section page: nav trimmed to Overview / Studio / Safety / Roadmap /
    Get Started + GitHub, amber Super Early Beta card (tested Mario AIO + Goggles 3 only,
    active priority `1080p60`, untested stock-OpenIPC migration), three How It Works cards with
    collapsed technical specs, Studio showcase with a `1080p60` priority card and collapsed
    all-presets table (`1080p100` marked future), five one-line safety cards, two-column
    status/roadmap and a three-step Get Started plus contributor CTA.
  - README, AGENTS, CONTRIBUTING and GOGGLES3_CONTRACT now state the same priority rules:
    `g3_sdr_1080` (`1080p60`) is the active priority, other presets are secondary,
    `1080p100` is strictly future. Verified values unchanged: `4500 kbps`, exact 10-packet/frame
    `RS(48,58)`, `schema_ver=4`, rootfs `7,409,664 B`, uImage `2,038,632 B`.

- **Public launch docs, roadmap, CONTRIBUTING and site (Super Early Beta):**
  - Added the Super Early Beta banner (tested hardware only, stock-OpenIPC migration caveat,
    open call for contributors), the project goal/vision, the honest compatibility split
    (working today / near-term Wi-Fi ecosystem / Artosyn AR8030 track) and the two-tier
    roadmap (near-term accessible vs hard/experimental R&D) to `README.md` and `site/`.
  - Rewrote `CONTRIBUTING.md` around where help is needed most, exact build/test commands and
    the I12 / anti-brick safety rules; the site links `CONTRIBUTING.md`.
  - Final Goggles 3 TX profile values: `g3_sdr_1080` is `4500 kbps` CBR (exact 10-packet/frame
    `RS(48,58)` sweet spot, 592.4 bursts/s, 68.8% airtime, `gopSize=1.0`, ROI disabled,
    `qpDelta=0`, `minQp=0`/`maxQp=0`, `noiseLevel=0`, `txp=35`) and
    `FALCON_CONFIG_SCHEMA_VER = 4` stamps `schema_ver=4`. The Goggles 3 mod adds per-burst
    4-antenna non-clipping selection diversity, unconditional raw-ADC two-look clip-guarded
    AGC, a 12-slot elevated-priority AU worker, the VIDEO0 `-1001` fix and the **Reset
    Optimal** menu action (`--reset-defaults`); packed `falcon_rx` is 327,352 bytes,
    AArch64 PIE, `0 TEXTREL`.

- **Goggles 3 SDR presets, schema v4 migration and wire-airtime TX pacing:**
  - `g3_sdr_1080`: `1920x1080@60` native fullscreen (60-on-100 Hz OLED), `4500 kbps` CBR
    (exact 10-packet/frame `RS(48,58)` sweet spot), 1 slice, `gopSize=1.0`, interleaved
    `RS(48,58)` (10 parity shards; `FALCON_FEC_MAX_K=56`,
    `FALCON_FEC_MAX_N=64`), ROI disabled (`roiQp=0`), `qpDelta=0`, `minQp=0`/`maxQp=0`,
    `noiseLevel=0`, `txp=35`.
  - `g3_sdr`: `1280x720@90`, `4500 kbps` CBR, 1 slice, `gopSize=0.5`, interleaved `RS(30,35)`,
    `roiQp=-5`, `qpDelta=-5`, `minQp=20`/`maxQp=42`, `noiseLevel=0`, `txp=35`.
  - `g3_sdr_lr`: `1280x720@60`, `2800 kbps` CBR, 1 slice, `gopSize=0.5`, interleaved
    `RS(24,30)`, `roiQp=-5`, `qpDelta=-6`, `minQp=20`/`maxQp=42`, `noiseLevel=0`, `txp=40`.
  - The restored `minQp=20`/`maxQp=42` Star6E CBR clamp and `noiseLevel=0` (3DNR off) stop the
    schema-2 QP-12 / 6.8 Mbps CBR runaway and oversized IDRs.
  - `tx_worker.c` gains `falcon_tx_airtime_us()` and `falcon_tx_pacer_step()`: air-packet
    submissions are paced to 10/20 MHz HT-MF wire airtime with a 2-packet in-flight lead. An
    80 KB multi-wave `RS(48,58)` IDR (82 bursts) keeps maximum RTL8812AU TXDMA residence at
    `2.35 ms` against the `15 ms` silicon packet-lifetime cap.
  - Bumped `FALCON_CONFIG_SCHEMA_VER` to `4` (CRC format unchanged): one-time boot reconcile
    upgrades stale schema-0/2/3 named G3 SDR configs, stamps `schema_ver=4` to flash and
    then preserves later user edits (`txp`, `gop`, `roi`, `noise`, etc.); `custom` and other
    presets are untouched and SAFE_MODE skips migration.
  - Added failing-first `[LIVE-REG]` continuous 60 fps `g3_sdr_1080` and 90 fps `g3_sdr` host
    tests with mixed full/short P-frames, dynamic `fec_k`, multi-wave IDRs and the 15 ms TXDMA
    model: unpaced reproduces the dropped-IDR failure, paced proves `dropped=0`, 100% IDR
    recovery, 0 false resets and `59.8 fps @ 3.9%` loss (60 fps) / `10/10` IDR at 90 fps.

- **Supervisor, flashing and RF hardening:**
  - **Heartbeat boot-guard:** `falcon-air` writes `/tmp/falcon-air.heartbeat` every ~1 s in all
    RF states (including `FLIGHT` with HTTP off); `falcon-boot-guard.sh` checks PID liveness +
    heartbeat age (`<= 15 s`) and no longer fails open when `wget` is absent.
  - **Fast early health commit:** healthy applies commit in `~2–4 s` (`2 s` in `USB_SAFE_OFF`,
    `3 s` in active RF streaming after waybeam has been up `>= 3 s`, frames flowing and
    `radio_ready && !radio_failed`), keeping the `15 s` maximum timeout and automatic
    hot-rollback on failure.
  - **RAM-only `bench_high_power` + thermal clamp:** `/api/v1/bench_rf` and Studio accept
    `bench_high_power` (requires `lipo_confirmed=true`, resets on reboot) to unlock
    `flight_tx_power` on the bench; default bench TX stays clamped `<= 12` and SoC `>= 75.0 C`
    immediately clamps back to `<= 12` (`70.0 C` release). Standalone LiPo `FLIGHT` (`eth0`
    down, even `vbat=0`) runs full `flight_tx_power`.
  - **TX worker and HTTP hardening:** bounded close-and-reopen on `>= 50` consecutive TX errors
    or missing radio with `500 ms -> 2 s` backoff; live `osd_enabled` propagation; config
    snapshotting under mutex; `wave_scratch` OOM marks `radio_failed`; `ifname` restricted to
    `^[A-Za-z0-9_.-]{1,15}$`; cJSON `/api/v1/config` with `video0.qpDelta`, `isp`,
    `roiSteps`/`roiCenter`; cached `falcon_fw_get_info()`; skip redundant `waybeam.json` fsync
    when unchanged; `2 s` aggregate HTTP deadline with watchdog petting; atomic
    `falcon-sync-overlay.sh`.
  - **Devourer Jaguar1 CCA off:** `cfg.tuning.disable_cca = true` and `SetCcaMode(true)` after
    `InitWrite` / `SetMonitorChannel` eliminate co-channel MAC CCA/EDCCA deferral; one-shot
    `GetThermalStatus()` logged at open.
  - **Falcon Studio and 5-step flashing UX:** dirty-only encoder/ISP apply with decimal
    `GOP interval (s)` (`0.1..5.0 s`); joinable `VtxClient` async tasks; `250 ms` fast-apply
    polling; explicit 5-step reassuring flash messages with live `[Elapsed: XXs]` in Studio
    and `firmware/flash_falcon.ps1`; `custom` preset preserved; strict `uint8`/`uint16` JSON
    bounds; keyframe gate after hardware-to-software decode fallback. Goggles 3 mod RAM
    preview uses `pnpm tg dev push falcon analog --preview` from a Tinkerglass checkout (no
    directory path; the checkout has no `./tg` script — `pnpm tg` runs `bin/tg.js`).

- **Goggles 3 receiver (`tinkerglass-mod-falcon`) sync:** 9 manifest settings (`channel`
  Band-4 `94..165`, `bw_mhz` `10/20`, `sdr_agc`, `sdr_gain_db -20..31`, `sdr_ant`, `preset`,
  `osd_enabled`, `osd_diag`, `rx_source`), `requires` `analog >=0.3.0 <1.0.0` and
  `core.display ^1.1.0`; unmodified AP-only `radio_hook.bin` is resolved from the analog mod
  at runtime, never bundled, I12 compliant with all 10 `01.00.1600` firmware guards and zero
  TX; 48-slot burst queue with `SP2_RETRY_GUARD_DEPTH=14`, `FALCON_CORE_REORDER_SLOTS=16`,
  per-burst 4-antenna non-clipping selection diversity + MRC backup, unconditional raw-ADC
  two-look clip-guarded AGC (`-20..+31 dB`), 12-slot elevated-priority AU worker, unified
  non-looping watchdog, 32-bit `block_id` wrap fix, **Reset Optimal** menu action
  (`--reset-defaults`); single damaged picture resume with 4 consecutive damaged pictures or
  a block gap `>= 8` forcing an IDR re-lock; 10 MHz HT-MF MCS1-MCS4 16-QAM decode, PA
  post-distortion, DD-CPE, exact max-log LLRs, CPU-guarded retry-only coherent MRC, live
  `osd_diag` HUD and `falcon.last.log` archiving. Packed `falcon_rx` is 327,352 bytes
  (`~320 KiB`), AArch64 PIE, `0 TEXTREL`, `NEEDED` subset of `{libc.so, libdl.so, libm.so,
  liblog.so}`.

### Added

- Native Goggles 3 1080p100 16-QAM presets: `g3_sdr_1080p100` (10 MHz MCS3 16-QAM 1/2 BCC,
  `6000 kbps` CBR, 1 slice, GOP 0.5 s, `qpDelta=-6`, `txp=10`), `g3_sdr_1080p100_hq` (MCS4
  16-QAM 3/4, `8400 kbps` CBR, 2 slices, `qpDelta=-6`, `txp=8`) and `g3_sdr_1080p90` (MCS3
  fallback, `6200 kbps` CBR, 2 slices, `qpDelta=-7`, `txp=10`).
- `falcon_core` artifact guard: a single damaged picture resumes at the next clean picture,
  while 4 consecutive damaged pictures or a block gap `>= 8` force an IDR re-lock
  (`video_damage_idr_relocks`).
- Zero-Serial anti-brick VTX recovery: Ethernet-first `S05falcon-net`/`falcon-netguard.sh`
  with static `/etc/network/interfaces.d/eth0` (`192.168.1.10/24`) and resident `udhcpd`;
  early `S39falcon-rescue`/`falcon-sd-rescue.sh` for `FALCON_RESET.txt`/`FALCON_RESET`
  (backup + `/rom` restore + `.done` + `FALCON_RESCUE.log`) and verified rootfs-only
  `falcon-update.tar.gz` + `.sha256` (outer/inner SHA, manifest, SquashFS magic; writes only
  `/dev/mtd3`; `.applied`/`.failed`); `S90falcon` respawn loop with known-good fallback plus
  `falcon-boot-guard.sh` health state machine. Removed stock `S40network` DHCP watcher and
  `S30customizer`/`customizer.sh` (no U-Boot env `fw_setenv` writes at boot).
- Corrupt config quarantine (`*.corrupt` + `config.json` repair from `last_good.json`) so
  rollback count increments once, persistent `/etc/falcon/rollback_active` marker and
  `rollback_active` status field, cleared on successful commit or OTA commit.
- Studio `format_vbat` (`0 -> N/A (no FC)`, else `15.4 V`) in Advanced, Live telemetry drawer
  and Flash view; `FALCON_RESET.txt` written alongside legacy `FALCON_RESET`.
- Host/sandbox tests: corrupt-config quarantine, `FALCON_RESET.txt`, status `rollback_active`
  + `lipo_vbat_mv`, and `firmware/tests/test_vtx_rescue_sandbox.sh`.

### Changed

- Tuned 16-QAM 1080p100/90 presets from real Mario AIO RF captures (`live_mcs3.iq` / `live_mcs4.iq`
  showed FEM PA saturation at `txp=15/14`, interior kurtosis `1.22–1.26`):
  - `g3_sdr_1080p100`: `6200 kbps` CBR, 1 slice, `txp=10`.
  - `g3_sdr_1080p100_hq`: `8400 kbps` CBR, 2 slices, `txp=8`.
  - `g3_sdr_1080p90`: `6200 kbps` CBR, 2 slices, `txp=10`.
  - Synced `air/falcon-air/src/config.c`, `studio/src/util/falcon_cfg.cpp`, preset tests, and docs.
- Consolidated documentation into `docs/ARCHITECTURE.md`, `docs/SAFETY.md`,
  `docs/GOGGLES3_CONTRACT.md` and `docs/BUILDING.md`; moved third-party notices and pins to the
  repository root; added `AGENTS.md`, contributor/security guides and GitHub issue/PR templates.
- Added the static `site/` website and GitHub Pages deployment workflow.
- Current `rootfs.squashfs.ssc338q` in `firmware/out/falcon-release.json` is `7,409,664 B`
  (`~7.41 MB`).

## [0.2.0] - 2026-12-17

### Added

- `g3_sdr` preset: 10 MHz, MCS 2 QPSK 3/4, BCC (`ldpc=0`), `stbc=0`, RS(8,10), 4-slice
  1280x720@90 CBR (`1728x816@90` on IMX415), 4500 kbps, GOP 0.5 s, qpDelta -10, hot-applicable.
- `g3_sdr_1080` preset: native 1920x1080@60 fullscreen on Goggles 3 VIDEO0 (`+0+0`), same
  10 MHz MCS2 BCC + RS(8,10) 4500 kbps CBR / GOP 0.5 s profile.
- TX/Studio latency pass: bounded TX queues, drain-to-latest ring with IDR preservation,
  Studio single-slot latest-wins low-delay decode, dynamic 720p/1080p texture resize,
  live resolution/pipeline telemetry, and auto-migration of legacy saved g3_sdr configs.
- `balanced` preset at 1920x1080@90, 10240 kbps, 20 MHz MCS 2, RS(8,10).
- Frozen Goggles 3 contract: big-endian `falcon-link` v2 SBI, 256-byte sub-blocks,
  `PACKET_MAX_SUBBLOCKS=5`, 36-byte `TLM2` telemetry on stream 1, MSP DisplayPort OSD on
  stream 2, and the FLC2 big-endian `.flc` capture format with writer and replay.
- SDR entry point `falcon_rx_feed_raw_payload` for direct payload salvage without an 802.11 MAC
  FCS pass.
- `falcon-air` HTTP API on `:8080`: `/api/v1/status`, `/api/v1/config`, `/api/v1/apply`,
  `/api/v1/bench_rf`, `/api/v1/prepare_flash`, streaming `/api/v1/ota`,
  `/api/v1/safe_mode/clear`, `/api/logs`, plus `/api/status` and `/api/config` compatibility
  routes.
- 5-layer anti-brick supervisor: `USB_SAFE_OFF` with `udhcpd` on `eth0`, 15-second
  health-gated rollback with `config_revision`, 3-strike Safe Mode, MicroSD markers
  (`FALCON_SAFE_MODE`, `FALCON_RESET`, `falcon.json`), and synchronous `prepare_flash` with a
  streaming OTA endpoint that hard-blocks U-Boot (`0x00000-0x50000`, `mtd0`/`mtd1`).
- Falcon Studio portable packager (`scripts/pack_studio_portable.ps1`), screenshot tour,
  `--replay-flc` offline replay, and Studio CLI flags for sim and RF diagnostics.
- GitHub Actions CI: `linux-core` host tests (`falcon-link`, `falcon-air`) and `windows-studio`
  dependency fetch, MSVC + Ninja build and CTest run.

### Changed

- `rootfs.squashfs.ssc338q` stripped image measured 7.41 MB (`7,409,664 B`) in the current
  `firmware/out/falcon-release.json`, within the 8 MiB (`0x800000`) `mtd3` limit.
- `air/falcon-air/Makefile` builds `falcon-air` (devourer backend), `falcon-air-afpacket`
  (AF_PACKET fallback) and `libfalcon_tmpcfg.so` bench shim for ARMv7.

## [0.1.0] - 2026-12-17

### Added

- Initial Falcon FPV release: `falcon-link` v2 wire library (SBI, CRC16-CCITT, systematic
  Vandermonde RS over GF(2^8), TLM2), `falcon-air` supervisor for Mario AIO, stripped SquashFS
  image builder, guarded flash scripts, RAM-only bench runner and Falcon Studio desktop app
  (live monitor, spectrum sweep, DVR, MSP OSD, OTA flashing, SD recovery).
