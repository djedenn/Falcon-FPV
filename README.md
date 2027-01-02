<p align="center">
  <img src="studio/assets/falcon_logo.png" alt="Falcon FPV" width="520">
</p>

# Falcon FPV

> [!WARNING]
> **NOT FLYABLE — SUPER EARLY BETA — READ FIRST**
>
> - **Falcon FPV is currently NOT FLYABLE.** Do not fly a quad you care about on this build yet.
> - **Honest current state:** Live-verified on **DJI Goggles 3** (`zv902`, firmware
>   `01.00.1600`): custom RX-only CEVA-XC DSP receiver (4-antenna coherent MRC + soft-LLR `FBL2` +
>   native zero-resample `10/20 MS/s`) + ARM64 NEON IEEE 802.11n QC-LDPC on `10 MHz MCS2 LDPC`
>   (`g3_sdr_1080`: `1920x1080@60`, `4,800 kbps`, `RS(48,58)`, `txp=35`) — `99.995%` FCS,
>   0 display errors, 0 `au_gap` steady state, `~2.5 ms` p95, clean stock O4 restore.
>   Bench/walk-around work is on OpenIPC **Mario AIO** (`SSC338Q` + `RTL8812AU`) with Goggles 3
>   and/or **Falcon Studio** (Windows). Nothing else is validated.
> - **Next steps:** (1) outdoor flight and range testing, (2) live Mario AIO PA `txp`
>   calibration for `10 MHz MCS3/MCS4` `1080p@100` (fused OP35 16-QAM is implemented and
>   CevaSim-verified, pending hardware PA sweep), (3) future `20 MHz` out-of-ring/sliced DSP
>   research.
> - **Untested stock migration:** first-time flashing from a **stock OpenIPC** image to Falcon
>   is **not yet end-to-end verified** on a fresh board (existing OTA tests are
>   Falcon-to-Falcon). Do not flash a quad you rely on without a recovery plan.
> - **Contributors welcome:** opened early so the community can help expand hardware support,
>   optimize performance and refine it together — see [CONTRIBUTING.md](CONTRIBUTING.md) and
>   [docs/ADDING_HARDWARE.md](docs/ADDING_HARDWARE.md).

Open HD digital FPV link for OpenIPC Mario AIO air units (`SSC338Q` / Star6E + `RTL8812AU`), the
native **Falcon Studio** desktop ground station, and **Falcon for Tinkerglass** on DJI Goggles 3.

## Goal

Build a **simple, non-tinkery open digital FPV video system** with **wide VTX hardware
compatibility** (OpenIPC / OpenHD / RubyFPV ecosystem, plus long-term Artosyn R&D) and
**native DJI Goggles 3 compatibility with NO external module or adapter** — using the goggles'
own onboard hardware.

## Live Demo (VTX → DJI Goggles 3)

<p align="center">
  <a href="docs/media/falcon_goggles3_demo.mp4">
    <img src="docs/media/falcon_goggles3_demo.webp" alt="Falcon FPV 1080p@60 live on DJI Goggles 3 from an OpenIPC Mario AIO VTX" width="520">
  </a>
</p>

Through-the-lens capture on DJI Goggles 3 (`01.00.1600`, RAM-only) receiving live `1080p@60`
(`g3_sdr_1080`, 10 MHz MCS2 LDPC, ch 149) from an OpenIPC Mario AIO VTX with no external
receiver module. Click the preview to open the full 30 fps MP4
([docs/media/falcon_goggles3_demo.mp4](docs/media/falcon_goggles3_demo.mp4)).

## How It Works

- **Air unit:** the Mario AIO runs Waybeam (CBR H.265, 1–4 slices, 10/20 MHz 802.11n OFDM) and
  `falcon-air`, a supervisor that wraps video in 256-byte sub-blocks with Reed-Solomon FEC and
  drives the RTL8812AU with CCA disabled.
- **Falcon Link:** `falcon-link` v2. Every 256-byte sub-block has a 12-byte header (magic
  `0xFA1C`), 242-byte payload and CRC16-CCITT, so receivers salvage intact sub-blocks from
  corrupted frames before H.265 decode.
- **Receivers:** **Falcon Studio** (Windows, C++20 / SDL3 / Dear ImGui / FFmpeg) with an
  RTL8812AU adapter, or **Falcon for Tinkerglass** — a standalone Schema 3 mod on DJI Goggles 3
  that boots strictly RX-only RAM images (custom CEVA-XC DSP receiver + NEON IEEE 802.11n QC-LDPC,
  with automatic fallback to the unmodified `analog` `radio_hook.bin`), with a **Reset
  Optimal** menu action and no stock-UI hooks.
- **Anti-brick:** 5 layers — USB Safe Mode, pending-config health commit with 15 s watchdog
  rollback, 3-strike Safe Mode, microSD rescue (including a rootfs-only `falcon-update.tar.gz`),
  and a hard U-Boot lock. `mtd0`/`mtd1` (`0x00000–0x50000`) are never written.

## Verified Facts

| Item | Value |
|---|---|
| `g3_sdr_1080` (recommended default; live-verified) | `1920x1080@60` native fullscreen, 1 slice, `4,800 kbps` CBR, 10 MHz MCS2 LDPC, `RS(48,58)` interleaved, `txp=35` |
| `g3_sdr_1080` params | clean-CBR defaults: `gopSize=1.0`, `qpDelta=0`, ROI disabled (`roiQp=0`), driver QP bounds (`minQp=0`/`maxQp=0`), `noiseLevel=0`; `FALCON_FEC_MAX_K=56`, `FALCON_FEC_MAX_N=64` |
| Live-verified link | `99.995%` FCS pass, 0 display errors, 0 `au_gap` steady state, `~2.5 ms` p95 decode latency, clean stock O4 restore |
| Config schema | `FALCON_CONFIG_SCHEMA_VER=5` (one-time boot reconcile upgrades schema 0–4 named G3 SDR presets to 10 MHz + LDPC=1 and stamps `schema_ver=5`; Studio serializes `schema_ver`; the `/api/config` handler stamps legacy omitted values to 5) |
| Stripped images | approximately `~7.4 MB` rootfs (cap 8 MiB) and `~2.0 MB` kernel (cap 2 MiB) |
| Packed `falcon_rx` | approximately `~330 KB`, AArch64 PIE, `0 TEXTREL` |
| Racing bench profile | 20 MHz MCS2 LDPC: `146.1 ms` cold video lock, `117.6 fps`, `0.88 ms` decode, 0 H.265 errors, 0.00% loss, 32% CPU, 44 °C |
| Hot-apply profile switch | `1.0–1.3 s`, zero reboot |

## Compatibility and Roadmap

**Working today:** OpenIPC Mario AIO (`falcon-air` + Waybeam, 10 MHz 802.11n OFDM) → DJI
Goggles 3 (`tinkerglass-mod-falcon`) and Falcon Studio (Windows). This is the only tested
hardware today.

### Next Steps (current priorities)

1. **Outdoor flight and range testing:** validate the link outside the bench and measure range,
   wall penetration and latency.
2. **Live PA `txp` calibration for `10 MHz MCS3/MCS4` `1080p@100`:** fused OP35 16-QAM is
   already implemented and CevaSim-verified; Mario AIO PA `txp` calibration is pending a
   hardware sweep.
3. **Future `20 MHz` research:** out-of-ring / sliced DSP work, only if RAM-only safety holds.

### Other Longer-Term R&D (some ideas may be discarded if unsafe or impractical)

- **Tested stock-OpenIPC → Falcon one-click migration + verified microSD recovery** on fresh
  boards.
- **Broader Wi-Fi VTX and protocol support:** more OpenIPC boards (`SSC338Q`, `SSC30KQ`,
  `GK7205V300`, `RTL8812EU`/`BU`) and receiver-side adapters for **OpenHD / WFB-NG / RubyFPV**
  (shared 802.11n radio layer).
- **Cleaner presets and zero-tinker UX:** **Studio one-click GitHub Releases firmware
  auto-fetch** (per-board via `falcon-release.json`), VTX↔Goggles sync, Linux/macOS Studio
  builds, full MSP DisplayPort HD OSD, on-goggles DVR.
- **Bidirectional link** (`alink` adaptive bitrate + on-demand IDR): the preferred I12 RX-only
  path is **ELRS Backpack**; an experimental DSP uplink only if proven safe.
- **Artosyn (`AR8030`) VTX support** (BetaFPV P1, Caddx Ascent, SinYine F1): experimental
  OpenIPC ports already use Waybeam, so VTX control and Studio UI are reusable, but AR8030 has
  no Wi-Fi chip — native Goggles 3 reception requires a separate AR8030 TDD/LDPC radio/DSP
  path or an external VRX.
- **Flight-grade stability** across every condition.

## Presets

All presets use CBR H.265, `resilience: "off"`, `stbc: 0`, default channel `149` and hot-apply
without reboot. All seven `g3_sdr*` presets use `bw_mhz=10`, `ldpc=1`, `stbc=0`, 1 slice,
`noiseLevel=0` and `schema_ver=5`. `g3_sdr_1080` uses clean-CBR encoder defaults
(`gopSize=1.0`, `qpDelta=0`, ROI disabled, `minQp=0`/`maxQp=0`); the other six use
`minQp=20`/`maxQp=42`.

| Preset | Output / FPS (IMX415) | Bitrate | RF mode | FEC | Status |
|---|---|---|---|---|---|
| `g3_sdr_1080` | `1920x1080@60` native fullscreen | 4800 kbps | 10 MHz MCS2 LDPC (`txp=35`) | RS(48,58) intlv | **Recommended default; live-verified** |
| `g3_sdr` | `1280x720@100` (`1728x816@100`) | 5200 kbps | 10 MHz MCS2 LDPC (`txp=35`) | RS(30,35) intlv | Working |
| `g3_sdr_race` | `1280x720@100` | 5200 kbps | 10 MHz MCS2 LDPC (`txp=35`) | RS(30,35) intlv | Working |
| `g3_sdr_lr` | `1280x720@60` | 3200 kbps | 10 MHz MCS1 LDPC (`txp=40`) | RS(30,36) intlv | Long range |
| `g3_sdr_1080p90` | `1920x1080@90`, 1 slice | 6200 kbps | 10 MHz MCS3 LDPC (`txp=18`) | RS(40,46) intlv | PA-sweep pending |
| `g3_sdr_1080p100` | `1920x1080@100`, 1 slice | 6400 kbps | 10 MHz MCS3 LDPC (`txp=18`) | RS(40,46) intlv | PA-sweep pending |
| `g3_sdr_1080p100_hq` | `1920x1080@100`, 1 slice | 7500 kbps | 10 MHz MCS4 LDPC (`txp=15`) | RS(40,46) intlv | PA-sweep pending |
| `racing` | `1280x720@120` (`1728x816@120`) | 8192 kbps | 20 MHz MCS2 LDPC | RS(8,10) | Legacy 20 MHz |
| `balanced` | `1920x1080@90` | 10240 kbps | 20 MHz MCS2 LDPC | RS(8,10) | Legacy 20 MHz |
| `detail` | `2560x1440@60` (`2816x1584@60`) | 16384 kbps | 20 MHz MCS3 LDPC | RS(8,10) | Legacy 20 MHz |
| `long_range` | `1280x720@60` (`1728x816@60`) | 2200 kbps | 10 MHz MCS1 LDPC | RS(8,12) | Legacy |

Flight TX power defaults to 25 and is hard-clamped to 45 (1T1R) / 20 (2T2R). The full
`falcon-link` v2 and `g3_sdr` contract is in [docs/GOGGLES3_CONTRACT.md](docs/GOGGLES3_CONTRACT.md).

## Falcon Studio

C++20 / SDL3 / Dear ImGui / FFmpeg desktop ground station for Windows (a `linux-ninja` CMake
preset exists; Linux/macOS builds are roadmap). Live monitor, DVR, spectrum sweep, RF
diagnostics, MSP DisplayPort OSD, guarded OTA flashing and SD-card recovery. Today Studio
flashes local or downloaded firmware images with SHA-256 verification and 5-step progress;
one-click GitHub Releases auto-fetch (per-board via `falcon-release.json`) is planned once
public releases are live. Verified flags:
`--sim`, `--sim-headless <N>`, `--replay-flc <path.flc>`, `--g3-bridge <usb|host:port>`,
`--rf-diag <seconds>`, `--capture-rf <path.flc> <seconds>`, `--screenshot-tour <dir>`.

![Falcon Studio Home](studio/screenshots/01_home.png)
![Falcon Studio Air Unit](studio/screenshots/02_air_unit.png)
![Falcon Studio Live Monitor](studio/screenshots/03_live_monitor.png)

## Hardware

- **Air unit:** OpenIPC Mario AIO (SigmaStar SSC338Q / Star6E, 16 MB SPI NOR, RTL8812AU USB
  `0bda:881a`, SR9900 USB-C Ethernet, microSD, dual 5 GHz antennas, IMX415 or IMX335, LiPo).
- **Ground:** Windows x64 PC with an RTL8812AU adapter for Falcon Studio, and/or DJI Goggles 3 on
  firmware `01.00.1600` with Tinkerglass `analog >=0.3.0 <1.0.0` and
  [tinkerglass-mod-falcon](https://github.com/djedenn/tinkerglass-mod-falcon).

## Build, Test and Flash

Exact prerequisites and commands: [docs/BUILDING.md](docs/BUILDING.md).

```bash
make -C libs/falcon-link test
make -C air/falcon-air test
make -C air/falcon-air all
bash firmware/tests/test_vtx_rescue_sandbox.sh
bash firmware/build_falcon_image.sh
```

Windows Studio: `.\studio\scripts\fetch_win_deps.ps1`, then CMake preset `windows-msvc-ninja`,
build and `ctest` (see [docs/BUILDING.md](docs/BUILDING.md)). The portable build lives in
`FalconStudio-Portable\`.

> **Flashing safety:** connect a LiPo flight battery alongside USB-C and attach both antennas.
> U-Boot (`mtd0`/`mtd1`, `0x00000–0x50000`) is never written. Stock-OpenIPC → Falcon migration
> is untested; keep a recovery plan. Test new builds in RAM first with
> `bash scripts/bench_run_tmp.sh 192.168.1.10`. Read [docs/SAFETY.md](docs/SAFETY.md).

```powershell
.\firmware\flash_falcon.ps1 -VtxHost 192.168.1.10 -ConfirmLiPo -DryRun
.\firmware\flash_falcon.ps1 -VtxHost 192.168.1.10 -ConfirmLiPo
```

Zero-Serial recovery: `firmware/build_falcon_image.sh` writes a rootfs-only
`firmware/out/falcon-update.tar.gz` + `.sha256` for the microSD root; boot scripts honor
`FALCON_RESET.txt`/`FALCON_RESET`, `FALCON_SAFE_MODE` and `falcon.json` and log to
`FALCON_RESCUE.log`. Offline sandbox check: `bash firmware/tests/test_vtx_rescue_sandbox.sh`.
Corrupted U-Boot/env or dead hardware still needs a UART/SPI programmer.

## Goggles 3 Side: Falcon for Tinkerglass

Separate repo: [tinkerglass-mod-falcon](https://github.com/djedenn/tinkerglass-mod-falcon).
Schema 3 mod (`id: falcon`, version `0.1.0`, maturity `alpha`), platform `zv902` firmware
`>=1.0.1600 <2.0.0`, SDK `^1.5.0`, requires `core.display ^1.1.0` and `analog >=0.3.0 <1.0.0`.
It ships 11 settings (defaults: channel `149`, `bw_mhz=10`, `sdr_agc=1`, `sdr_gain_db=-5`,
`sdr_ant=-1`, `sdr_engine=auto`, `ant_sides=foldout`, `preset=g3_sdr_1080`,
`osd_enabled=true`, `osd_diag=1`, `rx_source=sparrow2_sdr`), a **Reset Optimal** menu action
(`--reset-defaults`), strictly RX-only RAM images (custom CEVA-XC DSP receiver + NEON QC-LDPC) with
automatic fallback to the unmodified `analog` `radio_hook.bin` (never bundled), and zero
`dji_glasses` hooks. From a Tinkerglass checkout (there is no `./tg` script; `pnpm tg` runs
`bin/tg.js`):

```bash
pnpm tg dev push falcon analog --preview
pnpm tg dev pack --dir="/path/to/tinkerglass-mod-falcon"
```

## Repository Layout

| Path | Purpose |
|---|---|
| `air/falcon-air/` | Mario AIO supervisor, Waybeam lifecycle, TX worker, MSP UART, host tests |
| `air/configs/` | Default `falcon.default.json` and `waybeam.mario-aio.json` |
| `libs/falcon-link/` | `falcon-link` v2 wire library: SBI framing, CRC16-CCITT, RS FEC, FLC2 capture, TLM2 |
| `firmware/` | Stripped SquashFS image builder, Zero-Serial rescue scripts/package, guarded flash scripts |
| `studio/` | Falcon Studio desktop app, assets, screenshots, portable inputs, tests |
| `scripts/` | RAM-only bench runner, USB-C Ethernet helper, portable packager |
| `site/` | Static project website (GitHub Pages) |
| `docs/` | Architecture, safety, Goggles 3 contract, build instructions |
| `third_party/` | Vendored upstream sources: `waybeam`, `devourer`, `libsalvage` (pinned, read-only) |

Generated/local paths (`out/`, `firmware/out/`, `firmware/work/`, `studio/build/`,
`studio/.deps/`, `FalconStudio-Portable/`) are gitignored.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) for where help is needed most (stock-OpenIPC migration
testers, ARM64 NEON/DSP optimizers, OpenIPC/OpenHD/WFB-NG/Ruby/Artosyn developers, Studio
Linux/macOS devs, safety/docs reviewers), exact build/test commands and the I12 / anti-brick
safety rules.

A large portion of Falcon FPV was developed with AI assistance by design. AI-generated code,
docs and tests are welcome under the same bar as human work: it must compile, pass tests,
preserve the safety invariants and state what was verified on hardware.

## Documentation

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): system diagram, data flow, wire protocol, hot-apply state machine
- [docs/ADDING_HARDWARE.md](docs/ADDING_HARDWARE.md): adding new VTX boards, radio backends, and the multi-board `falcon-release.json` contract
- [docs/SAFETY.md](docs/SAFETY.md): 5 anti-brick layers, U-Boot protection, microSD recovery, LiPo flashing
- [docs/GOGGLES3_CONTRACT.md](docs/GOGGLES3_CONTRACT.md): frozen `falcon-link` v2, TLM2, MSP and `g3_sdr` contract
- [docs/BUILDING.md](docs/BUILDING.md): Windows Studio, WSL2/Linux tests, ARMv7 build, SquashFS firmware, portable packaging
- [CHANGELOG.md](CHANGELOG.md), [CONTRIBUTING.md](CONTRIBUTING.md), [SECURITY.md](SECURITY.md), [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)

## License and Credits

Falcon FPV is distributed under the GNU General Public License v2.0; see [LICENSE](LICENSE).
Vendored and linked components retain their licenses: waybeam (MIT), devourer (GPL-2.0),
libsalvage (MIT), SDL3 (zlib), Dear ImGui (MIT), FFmpeg (GPL/LGPL), nlohmann/json (MIT), libusb
(LGPL-2.1), fonts under SIL OFL 1.1 (`studio/assets/fonts/OFL.txt`). Full attributions, pins and
an honest inventory of the vendor binary artifacts shipped under `third_party/waybeam/` are in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
