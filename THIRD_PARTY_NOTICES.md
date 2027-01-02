# Third-Party Notices

Falcon FPV is licensed under the GNU General Public License v2.0 (see [LICENSE](LICENSE)). The
repository vendors or links the third-party components listed below. Each component remains
under its own license.

## Vendored source (`third_party/`)

| Component | Upstream | Commit pin | License | Notes |
|---|---|---|---|---|
| waybeam | https://github.com/OpenIPC/waybeam | `7db199406e1c246b3eaf7b254aa60cd76c3a1d59` | MIT | Star6E (SSC338Q) H.265 encoder, `frame-shm://` ring ABI v2 and sensor support. Large toolchain and build output directories are not tracked. |
| devourer | https://github.com/OpenIPC/devourer | `ae18ffe12653ba88b12427f1c162c457606a4bef` | GPL-2.0 | Userspace RTL8812AU / RTL8814AU / RTL8822B/C/E / RTL8821C driver. `GPL-2.0` is why the combined Falcon work is distributed under GPL-2.0. |
| libsalvage | https://github.com/OpenIPC/libsalvage | `c597b5b6c6203597baff7fb6c8e3cee09fbbd5b2d` | MIT | Pure C RFC 7798 H.265 depacketizer and first-slice synthesis for partial-slice rendering. |

Upstream sources are vendored directly in `third_party/` with nested Git metadata removed, so
the repository tracks them as regular files without submodules or network dependencies. Their
original license files and upstream headers are preserved in place. The devourer pin notes
that USB ID `0bda:881a` (RTL8812AU-VS, Jaguar1) is routed by hardware chip-id and needs no
Falcon-side patch. The vendored trees also contain their own third-party source licenses (for
example waybeam's `LICENSE`, MIT `miniz.c`, `cJSON.c`, and `tools/regscan/NOTICE`); those files
govern their respective components. `waybeam`'s README credits OpenIPC/divinus (MIT) and
OpenIPC/research/venc (MIT) for MI ABI layout references and loader patterns.

## Prebuilt vendor artifacts under `third_party/waybeam/` (honest inventory)

**These are not DJI files.** None of the binaries below are DJI firmware, DJI SDK files, or
extracted from DJI Goggles 3. They are SigmaStar device libraries, kernel sensor modules and
ISP tuning blobs vendored by upstream waybeam, plus project test assets. They are retained
because upstream waybeam ships them for build/deploy compatibility; they are not relicensed by
Falcon FPV's GPL-2.0.

### 26 shared libraries (`.so`)

| Path | Count | What they are and provenance |
|---|---|---|
| `third_party/waybeam/libs/star6e/*.so` | 13 `.so` | SigmaStar Infinity6E MI/ISP/3A libraries `dlopen()`ed by the Star6E backend (sys, isp, venc, sensor, vif, vpe, cam_os_wrapper, cus3a, ispalgo, ai, iqserver, ive, rgn). Stock OpenIPC Infinity6E firmware normally ships them in `/rom/usr/lib/`; this directory is the reference/push set. Upstream README provenance: the original eleven predate the README with exact SDK vintage not recorded; `libmi_ive.so` and `libmi_rgn.so` were pulled 2026-05-23 from a Star6E test device `/rom/usr/lib/`; the set is documented as mixed-vintage (three libs differ from the same device's copies). MD5s are in `libs/star6e/MD5SUMS`. |
| `third_party/waybeam/vendor-libs/maruko/*.so` | 13 `.so` | SigmaStar Infinity6C (Maruko) MI/ISP/3A libraries `dlopen()`ed only by waybeam's Maruko backend. Upstream provenance: original ten pulled 2026-04-22 from the overlay partition of a known-good SSC378QE test device; `libmi_ai.so` and `libmi_ao.so` pulled 2026-05-02 from the SigmaStar Infinity6C BSP SDK source tree (`i6c/ipc/common/uclibc/9.1.0/mi_libs/dynamic/`). The upstream README says "twelve" but 13 `.so` files are present (including `libmi_ive.so`); `MD5SUMS` also lists files not present. |

### 6 kernel modules (`.ko`)

| Path | Count | What they are and provenance |
|---|---|---|
| `third_party/waybeam/sensors/maruko/*.ko` | 2 `.ko` | `sensor_imx335_maruko.ko`, `sensor_imx415_maruko.ko`: built from waybeam's own in-tree driver sources (`third_party/waybeam/drivers/sensor_imx{335,415}_maruko.c`) against the SigmaStar Infinity6C 5.10.61 kernel tree. MD5s in `sensors/maruko/MD5SUMS`; corresponding source is in this repository. |
| `third_party/waybeam/sensors/star6e/*.ko` | 4 `.ko` | `sensor_imx335_star6e.ko`, `sensor_imx415_star6e.ko` correspond to waybeam's in-tree driver sources (`drivers/sensor_imx{335,415}_star6e.c`); `drv_ms_cus_imx335_MIPI.ko`, `drv_ms_cus_imx415_MIPI.ko` are SigmaStar customer sensor driver modules. Upstream `sensors/star6e/` ships no separate README, provenance note or MD5SUMS. |

### 5 ISP tuning/IQ blobs (`.bin`)

| Path | Count | What they are and provenance |
|---|---|---|
| `third_party/waybeam/iq-profiles/maruko-bin/*.bin` | 4 `.bin` | `imx335.bin`, `imx335_tipo3.bin`, `imx415.bin`, `imx415_fpv_api.bin`: SigmaStar Maruko ISP tuning blobs pulled 2026-05-11 from a known-good SSC378QE bench `/etc/sensors/` (stock OpenIPC firmware blobs; `imx415_fpv_api.bin` is the FPV-pipeline derivative). MD5s are in that directory's `MD5SUMS`. |
| `third_party/waybeam/iq-profiles/cv610-bin/imx662.bin` | 1 `.bin` | HiSilicon CV610 PQTools-format blob exported 2026-09-05 from the project's own bench ISP via `/api/v1/iq/export_bin`; upstream README states it is a cold-boot state snapshot, not a vendor tune, and predates the 0.85.8 black-level change. MD5 in that directory's `MD5SUMS`. |

### Other binary artifacts

| Path | What it is and provenance |
|---|---|
| `third_party/waybeam/sdk/ssc338q/hal_lib.tar.gz` | SigmaStar SSC338Q vendor HAL archive shipped under upstream waybeam's SDK placeholder directory (`sdk/ssc338q/README.md`). No license text is included in the archive or directory. |
| `studio/assets/sim_multislice.h265` | Project test H.265 clip used by the Studio simulator (`--sim`). Project-generated test asset, not a third-party vendor blob and not a DJI file. |
| `third_party/libsalvage/tests/camera-fec.pcap` | Packet-capture test vector from the MIT-licensed libsalvage test suite; used by libsalvage tests, not by the Falcon runtime. |

### License status of the vendor artifacts

The SigmaStar `.so` libraries, the `drv_ms_cus_*` prebuilt kernel modules, the IQ `.bin`
tuning blobs and `hal_lib.tar.gz` are device/vendor binaries with **no separate license or
redistribution grant included** in the upstream tree. The MIT license of waybeam covers
waybeam's own source; it does not relicense SigmaStar vendor binaries. The source-built
Maruko/Star6E sensor modules have their corresponding waybeam driver sources in-tree. Before
publishing or redistributing release archives, verify redistribution rights for the vendor
blobs or exclude the vendor binary bundle from the published artifact.

## Linked or bundled dependencies

| Component | Upstream | Version | License | Usage |
|---|---|---|---|---|
| SDL3 | https://github.com/libsdl-org/SDL | latest release fetched by `fetch_win_deps.ps1` | zlib | Falcon Studio windowing, input, renderer and audio. |
| Dear ImGui | https://github.com/ocornut/imgui | `v1.91.9b` | MIT | Falcon Studio immediate-mode UI. |
| FFmpeg | https://ffmpeg.org | 7.1 Win64 GPL shared build (BtbN) on Windows; system packages on Linux | GPL / LGPL | H.265 decoding, scaling and DVR encoding. Distribution must comply with the GPL terms of the build used. |
| nlohmann/json | https://github.com/nlohmann/json | `v3.11.3` | MIT | JSON parsing and serialization in Falcon Studio. |
| libusb | https://github.com/libusb/libusb | `1.0.27` | LGPL-2.1 | USB access for RTL8812AU radio control on the ground station and air unit. |

Windows dependency binaries are fetched into the ignored `studio/.deps/` directory by
`studio/scripts/fetch_win_deps.ps1`; they are not committed to this repository.

## Fonts and assets

| Asset | Source | License |
|---|---|---|
| Barlow, Inter, JetBrains Mono (`studio/assets/fonts/`) | Google Fonts / JetBrains | SIL Open Font License 1.1 (`studio/assets/fonts/OFL.txt`) |
| Falcon logo and UI screenshots (`studio/assets/`, `studio/screenshots/`, `site/assets/`) | Falcon project | Distributed with the project under GPL-2.0 |
| Simulator H.265 clip (`studio/assets/sim_multislice.h265`) | Falcon project test asset | Distributed with the project under GPL-2.0 |

## Platform attribution

OpenIPC Mario AIO (SigmaStar SSC338Q / Star6E) support and the official OpenIPC `ssc338q`
donor release used read-only by `firmware/build_falcon_image.sh` originate from the OpenIPC
project (https://github.com/OpenIPC). The donor archive is downloaded at build time into the
user cache and is not redistributed in this repository.

## Related project

`tinkerglass-mod-falcon` (https://github.com/djedenn/tinkerglass-mod-falcon) copies
`libs/falcon-link` from this repository and is distributed under `AGPL-3.0-or-later`; see that
repository's `NOTICE` and `THIRD_PARTY_NOTICES.md`.
