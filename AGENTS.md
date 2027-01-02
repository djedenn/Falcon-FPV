# AGENTS.md

Fast onboarding for coding agents working in the `falcon-fpv` repository.

## What This Repo Is

Monorepo for Falcon FPV, a custom hardened HD digital FPV system for OpenIPC Mario AIO
(SigmaStar SSC338Q / Star6E + RTL8812AU) with a native desktop ground station:

- `libs/falcon-link/`: pure C11 wire library (`falcon-link` v2) shared by all components.
- `air/falcon-air/`: Mario AIO VTX supervisor daemon (config, presets, HTTP API, TX worker,
  MSP UART, watchdog, rollback, Safe Mode, OTA).
- `firmware/`: stripped SquashFS rootfs image builder plus guarded flash scripts.
- `studio/`: Falcon Studio, a C++20 / SDL3 / Dear ImGui / FFmpeg desktop app.
- `site/`: dependency-free static website deployed to GitHub Pages from `site/`.

## Repository Map

| Path | Responsibility |
|---|---|
| `libs/falcon-link/` | SBI framing, CRC16-CCITT, RS GF(2^8) FEC, FLC2 capture writer/replay, TLM2 codec, RX block ring. |
| `air/falcon-air/src/` | `main.c` supervisor loop; `config.c` CRC32 config and 11 presets; `supervisor_logic.c` mode resolver and apply state machine; `httpd.c` HTTP server and waybeam proxy; `ota.c` streaming OTA and SHA-256; `tx_worker.c` packet batching and telemetry; `msp_uart.c` Betaflight/INAV MSP parser; `radio_devourer.cpp` / `radio_af_packet.c` TX backends. |
| `air/configs/` | `falcon.default.json` (RF/encoder defaults) and `waybeam.mario-aio.json` (sensor `index`/`mode` `-1`, `resilience: "off"`). |
| `firmware/` | `build_falcon_image.sh` stripped image builder; `flash_falcon.ps1` / `flash_falcon.sh` guarded LiPo flash wrappers. |
| `studio/src/` | `main.cpp` CLI and app loop; `ui/` screens and design system; `video/` RX pipeline, salvage bridge, FFmpeg decoder, DVR; `radio/` RTL8812AU RX, spectrum sweep, USB probe; `vtx/` OTA flasher, SD recovery, VTX client; `sim/` loopback sim; `util/` config, HTTP, SHA-256, logs. |
| `studio/tests/` | `falcon_studio_tests` C++ unit tests registered with CTest. |
| `studio/assets/`, `studio/screenshots/` | Logo assets, fonts, sim H.265 asset, UI screenshots. |
| `scripts/` | `bench_run_tmp.sh` RAM-only bench runner, `fix_usb_ethernet.ps1`, `pack_studio_portable.ps1`. |
| `docs/` | `ARCHITECTURE.md`, `ADDING_HARDWARE.md`, `SAFETY.md`, `GOGGLES3_CONTRACT.md`, `BUILDING.md`. |
| `site/` | Static landing page (`index.html`, `styles.css`, `app.js`, `assets/`). |
| `third_party/` | Vendored pinned upstream source (see `THIRD_PARTY_NOTICES.md`). READ ONLY. |

**DO NOT READ / DO NOT EDIT during routine tasks:** `third_party/`, `studio/build/`,
`studio/.deps/`, `out/`, `firmware/out/`, `firmware/work/`, `FalconStudio-Portable/`, and any
lockfiles. These are vendored, generated or local-only trees. Do not edit C/C++ source, wire
protocol or Studio logic when a task is documentation-only.

## Non-Negotiable Safety and Hardware Invariants

1. NEVER write to or unlock U-Boot: `mtd0` (`boot`, `0x00000-0x3FFFF`) and `mtd1` (`env`,
   `0x40000-0x4FFFF`) occupy `0x00000-0x50000` and are hard-blocked in `ota.c`, the Studio OTA
   validator and both flash scripts. Never weaken these checks.
2. NEVER auto-flash SPI NOR during automated sessions. Test in RAM first:
   `bash scripts/bench_run_tmp.sh <vtx-ip>` stages everything under `/tmp/falcon` with zero
   flash writes. Flashing requires explicit LiPo confirmation (`-ConfirmLiPo` / `--confirm-lipo`).
3. Preserve all 5 anti-brick layers:
   - Layer 1: `USB_SAFE_OFF` when `eth0` carrier is up, with `eth0` `192.168.1.10/24` and
     `udhcpd` pool `192.168.1.50-192.168.1.100` from `S90falcon`; bench RF only via volatile
     `POST /api/v1/bench_rf` with `lipo_confirmed` (`<= 12` default; RAM-only
     `bench_high_power` unlock stays `<= 12` at SoC `>= 75 C`, 70 C release); once USB-C was
     seen, carrier loss without a LiPo (`vbat <= 6000 mV`) stays `USB_SAFE_OFF` instead of
     entering `FLIGHT`.
   - Layer 2: 10 s `/dev/watchdog`, pending config staged to `pending_config.json`, health
     gate with fast early commit (`2 s` in `USB_SAFE_OFF`, `3 s` active RF after waybeam up
     `>= 3 s`; `15 s` maximum timeout) before commit to `config.json` + `last_good.json`,
     rollback on interrupted apply, heartbeat boot-guard in all RF states (including
     `FLIGHT`), monotonic `config_revision` and persisted `rollback_cnt`.
   - Layer 3: 3 strikes within 30 s latch `SAFE_MODE` (RF and encoder stopped) until
     `POST /api/v1/safe_mode/clear`.
   - Layer 4: MicroSD markers on `/mnt/mmcblk0p1`: `FALCON_SAFE_MODE`, `FALCON_RESET`,
     `falcon.json`.
   - Layer 5: synchronous `POST /api/v1/prepare_flash` (stops RF + waybeam, enters
     `FLASH_PREP`) and streaming `POST /api/v1/ota` (temp file `/tmp/falcon_ota.bin`, live
     `/proc/mtd` checks, kernel `<= 0x200000`, rootfs `<= 0x800000`, image container header +
     on-device SHA-256, persistent `/etc/falcon/ota_status.json`). Studio only reports success
     after reconnect confirms the running `fw_commit`/`fw_build_time` matches the image
     manifest; `firmware/build_falcon_image.sh` always rebuilds and stamps commit/time/version
     into `falcon-air` and `/etc/falcon-release`.
4. Never change waybeam `video0.resilience` away from `"off"` on Star6E (keeps hot-apply and
   avoids encoder restart/reboot behavior) and always keep `sensor.mode` at `-1` with
   `sensor.index` `-1`. `falcon_waybeam_patch_file` must preserve unrelated keys in
   `/etc/waybeam.json`.

## Frozen Protocol Contract (`falcon-link` v2)

Full details: `docs/GOGGLES3_CONTRACT.md`. Do not change wire layouts without updating the
contract and syncing the Goggles 3 repo (`tinkerglass-mod-falcon` pins this library via
`FALCON_PIN.txt`).

- Magic `0xFA1C`, protocol version `2` (high nibble of `ver_flags`), all multi-byte fields
  big-endian.
- SBI sub-block is exactly 256 bytes: 12-byte header + 242-byte payload + 2-byte CRC16-CCITT
  (poly `0x1021`, init `0xFFFF`) over bytes `[0..253]`.
- Receiver walks packets strictly at `256 * i` offsets; never trust length fields to step.
- Streams: `0` H.265 video, `1` telemetry, `2` MSP DisplayPort. Flags: `0x01` TELEM, `0x02` IDR,
  `0x04` SOF, `0x08` EOF.
- FEC: systematic Vandermonde RS over GF(2^8), poly `0x11D`, `FALCON_FEC_MAX_K=56`,
  `FALCON_FEC_MAX_N=64`; emit a block once any `fec_k` unique shards arrive (no reorder queue).
- `PACKET_MAX_SUBBLOCKS=5` in `air/falcon-air/src/tx_worker.c` (5 x 256 B + 24 B header =
  1304 B <= 1500 B MTU).
- `TLM2` telemetry is 36 bytes big-endian (`0x544C4D32`), stream 1, 10 Hz, RS(1,2). MSP
  DisplayPort payloads (`<= 240 B`, header/CRC stripped from `$M<`/`$M>` frames) are carried
  verbatim on stream 2 with `SOF|EOF` over RS(1,2).
- All seven `g3_sdr*` presets use `bw_mhz=10`, `ldpc=1`, `stbc=0`, 1 slice, `noiseLevel=0`
  and `schema_ver=5`, RS-interleaved; `g3_sdr_1080` uses clean-CBR encoder defaults
  `gopSize=1.0`, `qpDelta=0`, ROI disabled (`roiEnabled=0`, `roiQp=0`), `minQp=0`, `maxQp=0`,
  while the other six use `minQp=20`, `maxQp=42`:
  `g3_sdr_1080` (recommended default; live-verified on Goggles 3: `99.995%` FCS, 0 display
  errors, 0 `au_gap` steady state, `~2.5 ms` p95, clean stock O4 restore): 1920x1080@60 native
  fullscreen (60-on-100 Hz OLED cadence), 4800 kbps CBR, GOP 1.0 s, ROI disabled,
  `qpDelta=0`, `txp=35`, `RS(48,58)` (`FALCON_FEC_MAX_K=56`, 10 parity shards);
  `g3_sdr`: 1280x720@100 (`1728x816@100` IMX415), 5200 kbps CBR, GOP 0.5 s, `roiQp=-5`,
  `qpDelta=-5`, `txp=35`, `RS(30,35)`; `g3_sdr_race`: 1280x720@100, 5200 kbps CBR, GOP 0.5 s,
  `roiQp=-5`, `qpDelta=-5`, `txp=35`, `RS(30,35)`; `g3_sdr_lr`: 1280x720@60, 3200 kbps CBR,
  GOP 0.5 s, `roiQp=-5`, `qpDelta=-6`, `txp=40`, `RS(30,36)`; `g3_sdr_1080p90`: 1920x1080@90,
  MCS3 LDPC, 6200 kbps CBR, GOP 0.5 s, `roiQp=-5`, `qpDelta=-6`, `txp=18`, `RS(40,46)`;
  `g3_sdr_1080p100`: 1920x1080@100, MCS3 LDPC, 6400 kbps CBR, GOP 0.5 s, `roiQp=-5`,
  `qpDelta=-6`, `txp=18`, `RS(40,46)`; `g3_sdr_1080p100_hq`: 1920x1080@100, MCS4 LDPC,
  7500 kbps CBR, GOP 0.5 s, `roiQp=-5`, `qpDelta=-6`, `txp=15`, `RS(40,46)`. The 1080p90/100
  profiles use fused OP35 16-QAM (implemented and CevaSim-verified) and are pending a live
  Mario AIO PA `txp` sweep. `resilience` stays `"off"` (Star6E has no real LTR API).
  Devourer Jaguar1 runs `SetCcaMode(true)` (`disable_cca=true`). `waybeam.json` gets
  `rcMode=cbr`, `minQp`/`maxQp`, `fpv.noiseLevel`, `shutterMaxUs=10000`, `frameGateCloseSlots=3`,
  `frameGateMaxClosedMs=200`.
  `tx_worker.c` paces every air-packet submission to wire airtime
  (`falcon_tx_airtime_us()` / `falcon_tx_pacer_step()`, <=2 packet airtimes queued) so
  RTL8812AU TXDMA residence stays far below the 15 ms hardware packet lifetime,
  and 80 KB multi-wave IDRs are delivered intact. Named G3 SDR presets perform a one-time
  boot migration via `schema_ver=5` (`FALCON_CONFIG_SCHEMA_VER=5`, upgrading schema 0–4
  pre-LDPC BCC overlays once to 10 MHz + LDPC=1; preserving intentional user edits like
  `txp=25`, custom `gop`/`roi`/`noise` on subsequent reboots; skipped in `SAFE_MODE` and on
  `custom`). Star6E waybeam exposes no deblock/SAO keys.
  `falcon-boot-guard.sh` monitors PID + `/tmp/falcon-air.heartbeat` across all RF states
  (including `FLIGHT` with HTTP off). Safe early-commit locks healthy changes in `~2 s`
  (`USB_SAFE_OFF`) or `~3 s` (active streaming) with `15 s` max timeout and automatic
  hot-rollback on failure. `falcon_core` drops a single damaged picture then resumes at the
  next clean picture; 4 consecutive damaged pictures or a block gap >= 8 force an IDR re-lock.
- `falcon_rx_ctx_t` keeps a per-decoder RS matrix cache; keep RS initialization thread-safe
  (no shared mutable global RS tables).

## UI Design Rules (`studio/src/ui/`)

- Palette: Obsidian canvas `#09090B`, rail `#0C0C0F`, cards `#121216`, card hover `#18181E`,
  borders `#22222A`, text `#FAFAFA` / `#A1A1AA` / `#71717A`. Primary accent is Falcon Crimson
  `#E52538` (hover `#F43F52`, pressed `#C81E30`).
- Fonts: Inter (UI) and JetBrains Mono (telemetry, spectrum, logs), loaded from
  `studio/assets/fonts/`.
- Use `ImGuiChildFlags_AlwaysUseWindowPadding` on every card/panel child. Size text and
  controls dynamically from measured text width; do not hardcode button widths.
- Use the real logo assets (`studio/assets/falcon_logo.png`, `studio/assets/falcon_logo_mark.png`);
  never draw placeholder shapes in place of the logo.
- Keep the interface factual: no emojis, no fake telemetry, no decorative filler.

## Exact Build, Test and Verification Commands

Windows Falcon Studio (x64 Native Tools Command Prompt for VS 2022 or after
`VsDevCmd.bat -arch=amd64`; first configure fetches Dear ImGui `v1.91.9b` and nlohmann/json
`v3.11.3`):

```powershell
powershell -ExecutionPolicy Bypass -File .\studio\scripts\fetch_win_deps.ps1
cmake -S studio --preset windows-msvc-ninja
cmake --build studio/build --parallel
ctest --test-dir studio/build --output-on-failure
.\studio\build\falcon-studio.exe --sim-headless 60
.\studio\build\falcon-studio.exe --replay-flc path\to\capture.flc
.\studio\build\falcon-studio.exe --replay-flc path\to\capture.flc --g3-bridge usb
.\studio\build\falcon-studio.exe --replay-flc path\to\capture.flc --g3-bridge 127.0.0.1:47800
.\studio\build\falcon-studio.exe --screenshot-tour studio\screenshots
.\scripts\pack_studio_portable.ps1
```

WSL2 / Linux (host tests, ARMv7 cross-compile, stripped SquashFS; toolchain paths and
overrides in `docs/BUILDING.md`):

```bash
make -C libs/falcon-link test
make -C air/falcon-air test
make -C air/falcon-air all          # arm-devourer + arm-afpacket + arm-shim
bash firmware/build_falcon_image.sh  # needs out/star6e/{waybeam,falcon-air} and donor cache
bash scripts/bench_run_tmp.sh 192.168.1.10
```

CI (`.github/workflows/ci.yml`) runs `linux-core` (`make -C libs/falcon-link test`,
`make -C air/falcon-air test`, `firmware/tests/test_vtx_rescue_sandbox.sh`, and static `site/`
JS/HTML/CSS/anchor/asset checks) and `windows-studio` (fetch deps, configure/build/ctest).
Testing may use `--sim`, `--replay-flc` or `--rf-diag`; live RF and flashing require explicit
bench/LiPo confirmation. Do not run flashing commands in automated sessions.

## Cross-Repo Boundary

The DJI Goggles 3 receiver lives in the separate repository
`https://github.com/djedenn/tinkerglass-mod-falcon` (Windows checkout sibling folder
`tinkerglass-mod-falcon`). It copies `libs/falcon-link` unmodified and pins the upstream
commit and file hashes in `third_party/falcon-link/FALCON_PIN.txt` via
`scripts/sync_falcon_libs.sh`. Changes to `libs/falcon-link` are a contract change: update
`docs/GOGGLES3_CONTRACT.md` and coordinate a pin sync in the mod repo; never fork the protocol
inside the mod. The mod is RAM-previewed from the Tinkerglass checkout with
`pnpm tg dev push falcon analog --preview` (run from the Tinkerglass checkout; the checkout
has no `./tg` script — `pnpm tg` runs `bin/tg.js`; pass mod names, not a directory path). The
mod receiver keeps a 16-slot reorder window
(`FALCON_CORE_REORDER_SLOTS=16`), a 48-slot burst queue, `SP2_RETRY_GUARD_DEPTH=14`, a 12-slot
elevated-priority AU worker and a unified non-looping watchdog, and its packed `falcon_rx` is
approximately `~330 KiB`, AArch64 PIE, `0 TEXTREL` (re-measure after changes).

## Documentation and Branding Rules

- Project name is always "Falcon FPV" (desktop app "Falcon Studio", Goggles 3 mod "Falcon for
  Tinkerglass"). Version numbers belong only in `CHANGELOG.md`, release tags and `mod.json`.
- No emojis, no hype adjectives, no unverified claims. Every command, path, flag and number in
  docs must match code, configs or measured bench output. Keep `README.md` links valid when
  moving files in `docs/`.
- Public status: **NOT FLYABLE — Super Early Beta**. Live-verified on DJI Goggles 3 (`zv902`,
  firmware `01.00.1600`): custom RX-only CEVA-XC DSP receiver (4-antenna coherent MRC + soft-LLR
  `FBL2` + native zero-resample `10/20 MS/s`) + ARM64 NEON IEEE 802.11n QC-LDPC on
  `10 MHz MCS2 LDPC` (`g3_sdr_1080`: `1920x1080@60`, `4,800 kbps`, `RS(48,58)`, `txp=35`) —
  `99.995%` FCS, 0 display errors, 0 `au_gap` steady state, `~2.5 ms` p95, clean stock O4
  restore. Next steps: (1) outdoor flight/range testing, (2) live Mario AIO PA `txp` calibration
  for `10 MHz MCS3/MCS4` `1080p@100` (fused OP35 16-QAM implemented/CevaSim-verified, pending
  hardware PA sweep), (3) future `20 MHz` out-of-ring/sliced DSP research. Stock OpenIPC to
  Falcon flashing is not yet end-to-end verified on a fresh board. Keep `README.md`, `site/`
  and docs aligned on this.
- Landing page rules (`site/`): no wall-of-text engineering dumps, max 5 nav links plus GitHub;
  deep protocol specs stay in collapsed `<details>` or link to `docs/`; every sentence states a
  concrete fact, step or constraint.
