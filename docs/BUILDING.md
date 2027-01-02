# Building Falcon FPV

Prerequisites and exact build commands for Falcon Studio on Windows and Linux, the air unit
and wire library on WSL2 / Linux, the stripped SquashFS firmware image, and the portable
Studio package. Run commands from the repository root unless noted.

## Windows: Falcon Studio (MSVC + Ninja)

Prerequisites:

- Windows x64 with Visual Studio 2022 C++ x64 build tools (`cl`, `VsDevCmd.bat`).
- CMake 3.24 or newer and Ninja on `PATH`.
- PowerShell 5+ and an internet connection for the first dependency fetch
  (`studio/scripts/fetch_win_deps.ps1` downloads an SDL3 MSVC x64 devel package, the BtbN
  FFmpeg 7.1 Win64 GPL shared SDK, libusb 1.0.27, Inter and JetBrains Mono fonts, and generates
  the synthetic `studio/assets/sim_multislice.h265` stream using the fetched FFmpeg binary).
- First CMake configure also uses `FetchContent` for Dear ImGui `v1.91.9b` and nlohmann/json
  `v3.11.3`.

Run from an x64 Native Tools Command Prompt for VS 2022 (or after
`VsDevCmd.bat -arch=amd64`):

```powershell
# 1. Fetch SDL3, FFmpeg, libusb and assets into studio/.deps
powershell -ExecutionPolicy Bypass -File .\studio\scripts\fetch_win_deps.ps1

# 2. Configure, build and test
cmake -S studio --preset windows-msvc-ninja
cmake --build studio/build --parallel
ctest --test-dir studio/build --output-on-failure
```

Presets in `studio/CMakePresets.json`:

| Preset | Binary dir | Notes |
|---|---|---|
| `windows-msvc-ninja` | `studio/build` | Release, `cl`, Ninja, `FALCON_DEPS_DIR=studio/.deps`. |
| `windows-vcpkg` | `studio/build-vcpkg` | Release, Ninja with `$env{VCPKG_ROOT}` toolchain. |
| `linux-ninja` | `studio/build-linux` | Release, GCC/Clang + Ninja. |

Run and verify modes (all flags are defined in `studio/src/main.cpp`):

```powershell
.\studio\build\falcon-studio.exe --sim
.\studio\build\falcon-studio.exe --sim-headless 60
.\studio\build\falcon-studio.exe --replay-flc path\to\capture.flc
.\studio\build\falcon-studio.exe --replay-flc path\to\capture.flc --g3-bridge usb
.\studio\build\falcon-studio.exe --replay-flc path\to\capture.flc --g3-bridge 127.0.0.1:47800
.\studio\build\falcon-studio.exe --rf-diag 20 --channel 149 --bw 20
.\studio\build\falcon-studio.exe --screenshot-tour studio\screenshots
```

Other supported flags: `--g3-bridge <usb|host:port>` (direct Tinkerglass SDK 1.5.0 `links-v1`
USB bulk sender or TCP bridge), `--enable-bench-rf`, `--sim-drop-pct <pct>`,
`--capture-rf <path.flc> <seconds>`, `--vtx-ip <ip>` (default `192.168.1.10`),
`--vtx-port <port>` (default `8080`), `--channel <ch>` (default `149`), `--bw <10|20>`
(default `20`), `--help`.

## Portable Studio Package (Windows)

```powershell
.\scripts\pack_studio_portable.ps1
```

Defaults: reads `studio\build` and writes `FalconStudio-Portable\`. The script copies
`falcon-studio.exe`, `*.dll`, `studio\build\assets`, `air\configs\*.json`, optional
`out\star6e\{falcon-air, libfalcon_tmpcfg.so, waybeam}` and `firmware\out\{uImage.ssc338q,
rootfs.squashfs.ssc338q, falcon-release.json}`, writes `RUN_SIM.bat`, and verifies the package
contains `falcon-studio.exe`, `SDL3.dll`, the logo and sim assets, and `avcodec-*.dll`. Override
with `-BuildDir` and `-OutDir`.

## Linux Desktop Studio

The `linux-ninja` preset builds `studio/build-linux`. Install SDL3, FFmpeg, libusb and
nlohmann-json development packages plus GCC/Clang, CMake and Ninja, then:

```bash
cmake -S studio --preset linux-ninja
cmake --build studio/build-linux --parallel
ctest --test-dir studio/build-linux --output-on-failure
```

## WSL2 / Linux: Wire Library and Air Unit Host Tests

Prerequisites: `make`, a host C/C++ compiler (`cc`) and `gcc`/`g++`.

```bash
# falcon-link host unit tests (CRC16, RS exhaustive, TLM2, MSP, SBI/FEC simulation,
# multi-thread RS stress, FLC capture replay)
make -C libs/falcon-link test

# falcon-air host unit tests (presets, CRC32, 5 safety layers, apply state machine,
# MSP/DisplayPort parser, OTA guards, corrupt-config quarantine, rollback_active, vbat JSON)
make -C air/falcon-air test

# Offline Zero-Serial rescue sandbox (reset backup/restore, bad/valid SD update, boot guard)
bash firmware/tests/test_vtx_rescue_sandbox.sh
```

CI runs these three checks (with ASan/UBSan on the two host suites) plus a static site sanity check, and the Windows Studio
fetch/configure/build/ctest sequence in the `windows-studio` job.

## WSL2 / Linux: ARMv7 Cross-Compile (Mario AIO, SSC338Q / Star6E)

Default paths, each overridable on the `make` command line:

| Variable | Default | Purpose |
|---|---|---|
| `TC_BIN` | `$HOME/.cache/falcon/toolchain.sigmastar-infinity6e/bin` | OpenIPC ARMv7 hard-float toolchain (`arm-openipc-linux-gnueabihf-*`). |
| `SYSROOT_ARM` | `$HOME/.cache/falcon/arm-sysroot` | Target sysroot containing `include/` and `lib/libusb-1.0.a`. |
| `DEVOURER_BUILD` | `$HOME/.cache/falcon/build-devourer-arm` | Build directory containing the ARM `libdevourer.a`. |

Targets (see `air/falcon-air/Makefile`):

```bash
# Build and test everything: arm-devourer + arm-afpacket + arm-shim (runs host tests first)
make -C air/falcon-air all

# Or individually
make -C air/falcon-air arm-devourer   # out/star6e/falcon-air (stripped, devourer + libusb)
make -C air/falcon-air arm-afpacket   # out/star6e/falcon-air-afpacket (AF_PACKET fallback)
make -C air/falcon-air arm-shim       # out/star6e/libfalcon_tmpcfg.so (bench RAM config shim)

# Override toolchain / sysroot locations
make -C air/falcon-air all \
  TC_BIN=/path/to/toolchain/bin \
  SYSROOT_ARM=/path/to/sysroot \
  DEVOURER_BUILD=/path/to/devourer-build
```

Output files are written to `out/star6e/` (ignored by Git). The air Makefile compiles
`falcon-air` and the shim; it does not build `waybeam`. The firmware builder expects
`out/star6e/waybeam` to exist, built from the pinned upstream `third_party/waybeam` checkout
with the same ARMv7 toolchain.

RAM-only bench test on a Mario AIO over USB-C Ethernet (zero flash writes; requires the built
artifacts above, including `libfalcon_tmpcfg.so`):

```bash
bash scripts/bench_run_tmp.sh 192.168.1.10
```

If the USB-C Ethernet adapter does not come up at `192.168.1.2/24`, run
`scripts/fix_usb_ethernet.ps1` on Windows (defaults: `LocalIp 192.168.1.2`, prefix `24`,
`VtxHost 192.168.1.10`).

## WSL2 / Linux: Stripped SquashFS Firmware

Prerequisites:

- Tools: `curl`, `tar`, `mksquashfs`, `unsquashfs`, `sha256sum`.
- Build artifacts present: `out/star6e/waybeam`, `out/star6e/falcon-air`,
  `air/configs/waybeam.mario-aio.json`, `air/configs/falcon.default.json`.
- SigmaStar MI shared libraries (`libmi_*.so`, `libispalgo.so`, `libcus3a.so`) at
  `SIGMASTAR_SDK_LIB` (default `$HOME/.cache/falcon/toolchain.sigmastar-infinity6e/sdk/lib`).
- An official OpenIPC `ssc338q_wfbng_openipc-mario-aio-nor.tgz` donor archive, downloaded on
  first run into `$HOME/.cache/falcon/openipc-donor` (override with `DONOR_TGZ`, `DONOR_URL`
  or `SIGMASTAR_SDK_LIB`).

```bash
bash firmware/build_falcon_image.sh
```

The script always compiles fresh `falcon-air` binaries (`make -C air/falcon-air arm-devourer
arm-afpacket arm-shim`) with the exact `FALCON_GIT_COMMIT`, `FALCON_GIT_DIRTY`,
`FALCON_BUILD_TIME` and `FALCON_FW_VERSION` stamped into both the binary and the image
manifest. `FALCON_SKIP_AIR_BUILD=1` skips the compile only if both binaries are newer than all
sources; it fails loudly if a binary is missing, stale, or does not embed the commit string.
It then unpacks the donor, removes stock userland and init scripts (majestic, wfb, telemetry,
web UI, crond, ntpd, `S40network` DHCP watcher and `S30customizer`/`customizer.sh` which could
write U-Boot env), installs `waybeam`, `falcon-air`, `/etc/falcon/config.json`,
`/etc/falcon/last_good.json`, `/etc/falcon/known_good/falcon-air`, `/etc/waybeam.json`,
`/etc/falcon-release` (JSON manifest with `fw_version`, `git_commit`, `build_timestamp`,
`dirty`, `air_binary_sha256`), `/etc/falcon/falcon-release.json`, `/etc/falcon/firmware-commit`,
static `/etc/network/interfaces.d/eth0` (`192.168.1.10/24`), the Zero-Serial boot scripts
`/etc/init.d/S00falcon-sync-overlay`, `/etc/init.d/S05falcon-net`, `/etc/init.d/S39falcon-rescue`,
`/etc/init.d/S90falcon` (respawn loop + known-good fallback + boot guard) with `/usr/bin/falcon-netguard.sh`,
`/usr/bin/falcon-sd-rescue.sh`, `/usr/bin/falcon-sync-overlay.sh` and `/usr/bin/falcon-boot-guard.sh`, `udhcpd` on `eth0`, the
`mtd write` recovery helper, Dropbear on port 22, and verifies the final image contents and
absence of bloat/unsafe paths. Limits: kernel `<= 0x200000` (2 MiB, `mtd2`), rootfs
`<= 0x800000` (8 MiB, `mtd3`).

Outputs in `firmware/out/` (ignored by Git):

- `uImage.ssc338q`
- `rootfs.squashfs.ssc338q`
- `falcon-release.json` (`fw_version`, `git_commit`/`commit`, `build_timestamp`, `dirty`,
  `air_binary_sha256`, donor SHA-256, SquashFS settings, sizes and SHA-256 of both images;
  current build is approximately `~7.4 MB` rootfs (max 8 MiB) and `~2.0 MB` kernel (max
  2 MiB); re-measure after changes)
- `falcon-update.tar.gz` + `falcon-update.tar.gz.sha256` — Redundant-safe microSD update
  package containing `falcon-update.manifest` (`format=falcon-update-v1`, `partition=rootfs`,
  `dev=/dev/mtd3`, inner size/SHA-256/max size/commit), `rootfs.squashfs` and
  `falcon-release.json`. Copy both files to the microSD root; `S39falcon-rescue` /
  `falcon-sd-rescue.sh` validates outer SHA-256, tar members, manifest, inner size/SHA-256 and
  SquashFS `hsqs` magic, writes **only** `/dev/mtd3`, renames to `falcon-update.applied`
  (failure: `falcon-update.failed`, zero writes) and logs to `FALCON_RESCUE.log`.

Offline verification of the rescue scripts (no device or mount required; uses a temporary
root and fake `flashcp`/`reboot` helpers):

```bash
make -C air/falcon-air test
bash firmware/tests/test_vtx_rescue_sandbox.sh
```

## Goggles 3 Mod (`tinkerglass-mod-falcon`)

The separate `tinkerglass-mod-falcon` repository pins `libs/falcon-link` via
`third_party/falcon-link/FALCON_PIN.txt`. Run its checks from that checkout:

```bash
scripts/sync_falcon_libs.sh --check "../falcon-fpv"
tests/run_host_tests.sh "../falcon-fpv/out/golden_g3_sdr.flc"
```

From a Tinkerglass checkout, RAM-preview the mod and its `analog` dependency with
`pnpm tg dev push falcon analog --preview` (run from the Tinkerglass checkout; do not pass a
directory path). The checkout has no `./tg` script: `pnpm tg` runs its `bin/tg.js`.

Flashing is guarded and requires a LiPo battery; follow [SAFETY.md](SAFETY.md).
