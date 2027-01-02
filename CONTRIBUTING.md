# Contributing to Falcon FPV

Thanks for helping improve Falcon FPV. Falcon is **NOT FLYABLE — Super Early Beta** and is
being released early on purpose: the FPV community can move hardware compatibility, tuning and
polish much faster than one project can alone. This project is direct about what works, what is
experimental and what was actually tested; contributions follow the same standard.

Live-verified on DJI Goggles 3: custom RX-only CEVA-XC DSP receiver (4-antenna coherent MRC +
soft-LLR `FBL2` + native zero-resample `10/20 MS/s`) + ARM64 NEON IEEE 802.11n QC-LDPC on
`10 MHz MCS2 LDPC` (`g3_sdr_1080`: `1920x1080@60`, `4,800 kbps`, `RS(48,58)`, `txp=35`) with
`99.995%` FCS, 0 display errors, 0 `au_gap` steady state, `~2.5 ms` p95 and clean stock O4
restore. Next steps: (1) outdoor flight/range testing, (2) live Mario AIO PA `txp` calibration
for `10 MHz MCS3/MCS4` `1080p@100` (fused OP35 16-QAM implemented/CevaSim-verified, pending
hardware PA sweep), (3) future `20 MHz` out-of-ring/sliced DSP research. See
[docs/ADDING_HARDWARE.md](docs/ADDING_HARDWARE.md) for the clean extension seams that keep
Mario AIO isolated and non-regressing.

## Where Help Is Needed Most

You do not need to understand the whole stack to be useful. These are the tracks that move
the project forward right now:

1. **Stock-OpenIPC migration testers.** First-time flashing from a stock OpenIPC image to
   Falcon firmware is **not yet end-to-end verified** on a fresh board (our OTA tests are
   Falcon-to-Falcon). If you have a spare Mario AIO (SSC338Q + RTL8812AU), test the documented
   migration path with a backup/recovery plan (`docs/SAFETY.md`,
   `firmware/tests/test_vtx_rescue_sandbox.sh`), verify microSD recovery, and report exact
   steps, logs and any failure modes. Never test on a production quad.
2. **ARM64 NEON / DSP optimizers.** The Goggles 3 receiver (`tinkerglass-mod-falcon`) pairs a
   strictly RX-only CEVA-XC DSP receiver (4-antenna coherent MRC + soft-LLR `FBL2` + native
   zero-resample `10/20 MS/s`) with an ARM64 NEON IEEE 802.11n QC-LDPC decoder. Help tune
   per-burst 4-antenna diversity, the clip-guarded AGC, VTX H.265 encoder tradeoffs
   (`qpDelta`/`gopSize`/ROI) and RTL8812AU PA `txp` calibration for `10 MHz MCS3/MCS4`
   `1080p@100` (fused OP35 16-QAM implemented and CevaSim-verified, pending hardware sweep).
   `tests/run_ofdm_and_cap_tests.sh` and `falcon_ofdm_bench` exist for exactly this work.
3. **OpenIPC, OpenHD, WFB-NG, RubyFPV and Artosyn developers.** Help add OpenIPC
   boards/radios (`SSC30KQ`, `GK7205V300`, `RTL8812EU`/`BU`, RunCam WiFiLink, etc.),
   pluggable 802.11n RX protocol adapters for OpenHD / WFB-NG / RubyFPV VTXs sharing the same
   radio layer, and the longer-term Artosyn `AR8030` track (Waybeam VTX supervisor/Studio port
   plus the separate AR8030 TDD/LDPC receiver path).
4. **Falcon Studio C++/ImGui, Linux and macOS developers.** Falcon Studio is C++20 + SDL3 +
   Dear ImGui + FFmpeg. Help with Linux/macOS builds, full Betaflight/INAV/ArduPilot MSP
   DisplayPort HD OSD, on-goggles DVR, and UI polish that keeps the app zero-tinker.
5. **Safety and documentation reviewers.** Audit the 5 anti-brick layers, the I12 Sparrow2
   safety invariants, and the claims in README, docs and `site/`. If a number, command or path
   does not match the code or a reproducible test, that is a valid bug report.

Roadmap context for all tracks lives in [README.md](README.md#compatibility-and-roadmap): the
current next steps (outdoor flight/range testing, live PA `txp` calibration
for `10 MHz MCS3/MCS4` `1080p@100`, future `20 MHz` out-of-ring/sliced DSP research) plus
longer-term R&D where some ideas may be discarded if they turn out to be unsafe or
impractical.

## AI-Assisted and AI-Generated Contributions

- AI-generated code, documentation and tests are explicitly allowed and welcome.
- A large portion of Falcon FPV was developed with AI assistance by design, to iterate faster,
  keep the architecture cleaner and build stronger automated test coverage.
- The quality bar applies equally to human and AI work. Every pull request must:
  - actually compile and pass the relevant checks (`ctest`, host unit tests, or the commands in
    [docs/BUILDING.md](docs/BUILDING.md));
  - state clearly what was tested and where (host tests, simulation/replay, RAM-only bench,
    or live hardware) and on which exact hardware/firmware;
  - preserve the safety invariants listed below;
  - contain zero unverified claims, dead code or filler comments. If you did not run a
    hardware test, say so.

You are responsible for understanding and reviewing everything you submit, including code
suggested by an AI tool.

## I12 and Anti-Brick Safety Rules for Pull Requests

Falcon touches live RF hardware and flash partitions. Every pull request must keep these
invariants intact:

- **Never write or unlock U-Boot:** `mtd0` (`boot`, `0x00000-0x3FFFF`) and `mtd1` (`env`,
  `0x40000-0x4FFFF`) occupy `0x00000-0x50000` and are hard-blocked in `ota.c`, the Studio OTA
  validator and both flash scripts. Never weaken these checks.
- **Never auto-flash SPI NOR** in automated sessions or CI. Test in RAM first with
  `bash scripts/bench_run_tmp.sh 192.168.1.10` (stages under `/tmp/falcon`, zero flash
  writes). Flashing always requires explicit LiPo confirmation (`-ConfirmLiPo` /
  `--confirm-lipo`).
- **Keep all 5 anti-brick layers:** USB Safe Mode / carrier-loss guard, pending-config health
  gate + 15 s watchdog rollback + heartbeat boot-guard, 3-strike Safe Mode, microSD markers
  (`FALCON_SAFE_MODE`, `FALCON_RESET`, `falcon.json`) and `falcon-update.tar.gz` rootfs-only
  rescue, and the guarded `prepare_flash` → streaming OTA path.
- **Keep waybeam safe settings:** `video0.resilience` stays `"off"` on Star6E (hot-apply and
  no encoder-restart reboots) and `sensor.mode` stays `-1` with `sensor.index` `-1`.
- **Goggles 3 / Tinkerglass side:** zero `dji_glasses` hooks; `core.display` GUI lease always
  released; strictly RX-only RAM images (`l1c_falcon.bin`, `ap_falcon.bin`,
  `assets/dsp_falcon_s1.bin` custom CEVA-XC DSP receiver) with automatic fallback to the unmodified
  `analog` `radio_hook.bin`, which is never bundled; I12 loader and all `01.00.1600` guards
  intact; never write or remount `/system` or `/vendor`; RAM-only preview before any
  persistent install.
- **No protocol fork:** wire-format changes start in `libs/falcon-link` here, update
  [docs/GOGGLES3_CONTRACT.md](docs/GOGGLES3_CONTRACT.md), and then sync the Goggles 3 repo
  (`tinkerglass-mod-falcon` pins this library via `FALCON_PIN.txt`).
- **No leaked machine data:** never commit local paths, usernames, hostnames, serial numbers,
  personal captures or keys. Repo URLs (`https://github.com/djedenn/...`) are the only
  intentional owner references.

## Before You Start

- Open an issue for larger behavioral or protocol changes before writing code.
- Wire format changes in `libs/falcon-link` are contract changes. Update
  [docs/GOGGLES3_CONTRACT.md](docs/GOGGLES3_CONTRACT.md) and note that the Goggles 3 repo
  (`tinkerglass-mod-falcon`) must sync its `FALCON_PIN.txt`.
- Do not commit build output, `out/`, `firmware/out/`, `studio/build/`, `studio/.deps/`,
  `FalconStudio-Portable/`, firmware images (`.squashfs*`, `uImage*`), `*.flc` captures or
  binaries. `.gitignore` covers these paths.
- Do not include real flight locations, keys or personal device dumps in issues or captures.

## Local Verification

Run the checks that cover your change before opening a pull request. Linux / WSL2 host tests
need `gcc`/`make`; the Studio build needs Visual Studio 2022 C++ tools, CMake >= 3.24 and
Ninja (see [docs/BUILDING.md](docs/BUILDING.md)):

```bash
# Wire library host tests
make -C libs/falcon-link test

# Air supervisor host tests
make -C air/falcon-air test

# Offline Zero-Serial rescue sandbox (no hardware)
bash firmware/tests/test_vtx_rescue_sandbox.sh
```

CI runs the two host test targets with sanitizer flags; the equivalent local command is:

```bash
make -C libs/falcon-link test SAN_FLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer"
make -C air/falcon-air test SAN_FLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer"
```

ARMv7 cross-compile (Mario AIO) and stripped SquashFS firmware (toolchain/sysroot overrides in
[docs/BUILDING.md](docs/BUILDING.md)):

```bash
make -C air/falcon-air arm-devourer arm-afpacket arm-shim
bash firmware/build_falcon_image.sh
```

Goggles 3 receiver (`tinkerglass-mod-falcon`, separate repo; from a Tinkerglass checkout use
`pnpm tg` — the checkout has no `./tg` script):

```bash
scripts/sync_falcon_libs.sh --check "/path/to/falcon-fpv"
tests/run_host_tests.sh "/path/to/falcon-fpv/out/golden_g3_sdr.flc"
tests/run_ofdm_and_cap_tests.sh
scripts/build_arm64_tools.sh
# from the Tinkerglass checkout:
pnpm tg dev pack --dir="/path/to/tinkerglass-mod-falcon"
```

Windows Studio (from an x64 Native Tools Command Prompt for VS 2022):

```powershell
powershell -ExecutionPolicy Bypass -File .\studio\scripts\fetch_win_deps.ps1
cmake -S studio --preset windows-msvc-ninja
cmake --build studio/build --parallel
ctest --test-dir studio/build --output-on-failure
```

Useful non-hardware Studio checks: `--sim-headless 60` and `--replay-flc <path.flc>`. For
RAM-only bench testing on a Mario AIO, see [docs/SAFETY.md](docs/SAFETY.md); do not run
flashing commands in automated contributions or CI.

Documentation and site changes: open `site/index.html` locally (or serve `site/` with
`python -m http.server`) and verify that every relative link, image and anchor resolves, that
`node --check site/app.js` passes, and that every number/command matches the code. Update
README, docs and site together when behavior or limits change.

## Branching and Commits

- Branch from `main`, for example `fix/usb-safe-mode-doc` or `feat/studio-dvr-clip`.
- Keep commits focused and messages imperative: what changed and why, for example
  `supervisor: reject OTA offset below 0x50000` or `docs: correct g3_sdr FEC values`.
- Do not mix formatting-only rewrites with behavior changes.
- Rebase or merge `main` before requesting review; resolve conflicts locally.

## Pull Request Checklist

The pull request template asks for a summary, test commands and results, hardware state
(offline, RAM-only bench or flashed device), safety checks and an AI-assistance disclosure.
Fill it out honestly. A pull request that cannot state what was tested will be sent back for
details before review.

## Reporting Security and Safety Issues

Do not post exploit details or unsafe flashing instructions in a public issue. Follow
[SECURITY.md](SECURITY.md).

## License

By contributing, you agree that your contributions are licensed under the GNU General Public
License v2.0, the same license as this repository ([LICENSE](LICENSE)).
