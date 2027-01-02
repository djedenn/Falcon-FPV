# Adding New VTX Hardware and Radio Backends

This guide maps the extension seams in `falcon-fpv` so contributors can add new OpenIPC boards,
radio chipsets, or firmware targets without regressing the reference **OpenIPC Mario AIO**
(`SSC338Q` / Star6E + `RTL8812AU`) build.

## 1. Mario AIO Non-Regression Contract

`openipc-mario-aio-ssc338q` is the only hardware target tested end-to-end today. Any change that
adds new hardware must keep all of the following intact:

- `air/configs/waybeam.mario-aio.json` (`sensor.index=-1`, `sensor.mode=-1`, `resilience="off"`).
- `air/falcon-air/src/config.c` presets and `FALCON_CONFIG_SCHEMA_VER=5`, especially the
  recommended default live-verified profile `g3_sdr_1080` (`1920x1080@60`, `4,800 kbps` CBR,
  1 slice, 10 MHz MCS2 LDPC, `RS(48,58)` interleaved, `txp=35`, clean-CBR defaults
  `gopSize=1.0`, `qpDelta=0`, ROI disabled, `minQp=0`, `maxQp=0`); all seven `g3_sdr*` presets
  use `bw_mhz=10`, `ldpc=1`, `stbc=0`, 1 slice, `noiseLevel=0` (the other six use
  `minQp=20`, `maxQp=42`).
- All 5 anti-brick layers documented in [SAFETY.md](SAFETY.md), including the hard U-Boot lock
  on `mtd0`/`mtd1` (`0x00000-0x50000`).
- Frozen `falcon-link` v2 wire layout in `libs/falcon-link/` and
  [GOGGLES3_CONTRACT.md](GOGGLES3_CONTRACT.md).
- Existing CI checks in `.github/workflows/ci.yml` (`falcon-link`, `falcon-air`,
  `firmware/tests/test_vtx_rescue_sandbox.sh`, and `windows-studio`).

Keep board-specific defaults, templates, and build scripts isolated in additive files rather
than replacing Mario AIO values.

## 2. Adding a New VTX Board Target

A VTX board profile binds four pieces together:

1. **Encoder template (`air/configs/waybeam.<board>.json`):**
   - `third_party/waybeam` provides the H.265 encoder publishing to `frame-shm://venc_frames`.
   - Start from `air/configs/waybeam.mario-aio.json` and tune only sensor/SoC-specific keys.
   - Keep `rcMode: "cbr"` and `resilience: "off"` unless the target SoC explicitly supports
     hot-applied resilience without encoder restarts.
2. **Board defaults & presets (`air/falcon-air/src/config.c`):**
   - Keep existing Mario AIO preset names and values unchanged.
   - Gate board-specific sensor resolution tables (such as the IMX415 override table
     `k_imx415_sizes[]`) or SoC-specific QP/noise clamps by detected sensor/board rather than
     mutating the default Mario AIO specs.
3. **MTD partition bounds and flash safety (`ota.c`, flash scripts):**
   - Verify the target's real `/proc/mtd` layout before writing any flash code.
   - Keep `mtd0`/`mtd1` (`0x00000-0x50000`) hard-blocked on `mario-aio`; if a new board uses a
     different bootloader/env size, define explicit per-board constants instead of weakening
     existing guards.
   - Preserve the `prepare_flash` -> streaming `/api/v1/ota` -> on-device SHA-256 flow and
     microSD rescue scripts (`falcon-netguard.sh`, `falcon-sd-rescue.sh`,
     `falcon-boot-guard.sh`, `falcon-sync-overlay.sh`).
4. **Image builder (`firmware/build_falcon_image.sh`):**
   - Today the script defaults to `DONOR_URL` / `DONOR_TGZ` for
     `ssc338q_wfbng_openipc-mario-aio-nor.tgz` with `MAX_KERNEL_BYTES=0x200000` (2 MiB) and
     `MAX_ROOTFS_BYTES=0x800000` (8 MiB).
   - Parameterize new boards with their own `target` string, donor release archive + pinned
     SHA-256, SoC vendor libs (`libmi_*.so` or SoC equivalent), kernel/rootfs max sizes, and
     SquashFS settings. Emit the resulting artifacts into a board-specific output directory or
     tagged release asset so Mario AIO images are never overwritten.

## 3. Adding a New Radio / TX Backend

`air/falcon-air/src/tx_worker.c` talks to radios strictly through the 6-function C interface in
`air/falcon-air/src/radio.h`:

```c
falcon_radio_t *falcon_radio_open(const falcon_radio_opts_t *opts);
int             falcon_radio_reconfigure(falcon_radio_t *r, const falcon_radio_opts_t *opts);
int             falcon_radio_set_tx_power(falcon_radio_t *r, uint8_t tx_power);
int             falcon_radio_send(falcon_radio_t *r, const uint8_t *payload, size_t len);
void            falcon_radio_close(falcon_radio_t *r);
const char     *falcon_radio_backend_name(void);
```

`falcon_radio_opts_t` carries `usb_vid`, `usb_pid`, `channel`, `bw_mhz` (`10` or `20`), `mcs`,
`ldpc`, `stbc`, `tx_power`, and `ifname`.

Existing backends:

- `air/falcon-air/src/radio_devourer.cpp` (default userspace USB driver): wraps
  `third_party/devourer`, which already includes code for RTL8812AU, RTL8814AU, RTL8822B/C/E,
  and RTL8821C. Adding **RTL8812EU** or **RTL8812BU** support requires verifying USB VID/PID
  matching, CCA disable behavior (`disable_cca` / `SetCcaMode`), flat TX-power index scaling and
  1T1R/2T2R thermal clamps, and TXDMA residence under load.
- `air/falcon-air/src/radio_af_packet.c` (fallback): kernel monitor-mode `AF_PACKET` backend
  built as `falcon-air-afpacket` (`FALCON_TX_AF_PACKET=1`).

When implementing or extending a backend:

- Preserve `PACKET_MAX_SUBBLOCKS=5` (1304 B total <= 1500 B MTU) and `More Fragments=0`.
- Keep `tx_worker.c` wire-airtime pacing (`falcon_tx_airtime_us()` /
  `falcon_tx_pacer_step()`) intact so bursts do not expire inside the Wi-Fi chip's TXDMA queue.
- Respect `falcon_clamp_flight_tx_power()` (`<= 45` 1T1R / `<= 20` 2T2R) and bench clamping
  (`<= 12` default; `<= 12` at SoC `>= 75.0 C`, `70.0 C` release).

## 4. Multi-Board Release Manifest Contract (`falcon-release.json`)

Today `firmware/build_falcon_image.sh` emits `firmware/out/falcon-release.json` with this exact
structure:

```json
{
  "version": "1.0.0",
  "fw_version": "1.0.0",
  "commit": "<12-char-git-sha>",
  "git_commit": "<12-char-git-sha>",
  "build_timestamp": "YYYY-MM-DDTHH:MM:SSZ",
  "dirty": false,
  "air_binary_sha256": "<64-hex-sha256>",
  "target": "openipc-mario-aio-ssc338q",
  "donor_url": "https://github.com/OpenIPC/builder/releases/download/...",
  "donor_sha256": "<64-hex-sha256>",
  "squashfs_compression": "xz",
  "squashfs_block_size": 131072,
  "kernel": {
    "file": "uImage.ssc338q",
    "bytes": 2038632,
    "max_bytes": 2097152,
    "sha256": "<64-hex-sha256>"
  },
  "rootfs": {
    "file": "rootfs.squashfs.ssc338q",
    "bytes": 7409664,
    "max_bytes": 8388608,
    "stock_bytes": 8343552,
    "saved_bytes": 933888,
    "saved_mb": 0.89,
    "saved_pct": 11.2,
    "sha256": "<64-hex-sha256>"
  }
}
```

### Planned Additive Fields for Multi-Board GitHub Releases

Today **Falcon Studio** flashes local or manually downloaded firmware images with SHA-256
verification, U-Boot bounds checks, and 5-step progress (`[Elapsed: XXs]`). Once public GitHub
Releases are live, adding these optional fields lets Studio auto-fetch the latest matching image
per board while remaining backward-compatible with current manifests:

```json
{
  "board": "mario-aio",
  "soc": "ssc338q",
  "radio": "rtl8812au"
}
```

Keep existing keys (`target`, `fw_version`, `commit`, `build_timestamp`, `kernel.*`, `rootfs.*`)
unchanged so older Studio builds and `falcon-air` `/etc/falcon-release` readers continue to
work.

## 5. Artosyn (`AR8030`) Note

Experimental OpenIPC ports exist for Artosyn `AR8030` boards (BetaFPV P1, Caddx Ascent,
SinYine F1) and already run `waybeam`, which means Falcon's VTX encoder control, HTTP API, and
Falcon Studio air-unit UI are largely reusable.

However, **`AR8030` has no 802.11n Wi-Fi radio** — it uses a proprietary TDD/LDPC baseband.
Native DJI Goggles 3 reception cannot reuse the current 10 MHz 802.11n OFDM demodulator; it
requires either a separate AR8030 TDD/LDPC radio/DSP receiver path or an external VRX bridge.
Treat AR8030 support as long-term R&D, separate from the OpenIPC Wi-Fi board targets above.
