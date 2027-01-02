# Falcon Goggles 3 / Sparrow2 SDR Contract

This contract freezes the air protocol and endpoint surface for `tinkerglass-mod-falcon` and
Goggles 3 (`Sparrow2`, native zero-resample 10/20 MS/s SDR with custom CEVA-XC DSP receiver
plus ARM64 NEON IEEE 802.11n QC-LDPC). Wire version `0x2`, big-endian fields, `0xFA1C` magic,
256B SBI layout, and 36B `TLM2` format are frozen.

## 1. `falcon-link` v2 SBI (256 bytes, big-endian)

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0 | 2 | `magic` | `0xFA1C` |
| 2 | 1 | `ver_flags` | high nibble `0x2`; low: `0x01` TELEM, `0x02` IDR, `0x04` SOF, `0x08` EOF |
| 3 | 1 | `stream_id` | `0` H.265 video, `1` telemetry, `2` MSP DisplayPort |
| 4 | 4 | `block_id` | monotonic per-stream `u32` |
| 8 | 1 | `sub_idx` | `0..fec_n-1` (`< fec_k` data, `>= fec_k` RS parity) |
| 9 | 1 | `fec_k` | effective data shards `1..56` |
| 10 | 1 | `fec_n` | total shards `fec_k..64` |
| 11 | 1 | `valid_len` | `0..242` payload bytes in last data shard; mirrored in parity headers |
| 12 | 242 | `payload` | data or GF(2^8) systematic Vandermonde RS parity (`poly 0x11D`) |
| 254 | 2 | `crc16` | CRC16-CCITT (`poly 0x1021`, init `0xFFFF`) over bytes `[0..253]` |

RX MUST walk packets strictly at `256 * i` offsets and MUST NOT trust length/header fields to
step offsets. Each sub-block is independently CRC16-validated. Raw SDR payload bytes may be
fed directly (`falcon_rx_feed_raw_payload`) without a prior 802.11 MAC FCS pass; clean
sub-blocks are salvaged and the RS decoder emits a block immediately once any `fec_k` valid
shards arrive (no reorder queue).

## 2. Telemetry `TLM2` (stream 1, 36 bytes big-endian)

Offsets: `0` magic `0x544C4D32` ("TLM2"), `4` frame_type=1, `5` power_mode
(`0=FLIGHT,1=USB_BENCH`), `6` tx_power, `7` mcs, `8` bw_mhz, `9` channel, `10` stbc,
`11` fec_k, `12` fec_n, `13` health_committed, `14` soc_temp_c_x10 (`i16`), `16` fps_x10
(`u16`), `18` rf_state, `19` vbat_dv, `20` bitrate_kbps (`u32`), `24` waybeam_drop_cnt
(`u32`), `28` uptime_s (`u32`), `32` rollback_cnt (`u32`). Sent at 10 Hz over RS(1,2).

## 3. MSP DisplayPort OSD (stream 2)

FC UART (`/dev/ttyS2`, 115200 8N1) frames `MSP_CMD_DISPLAYPORT (182)` have `$M<`/`$M>` header
and CRC stripped; the `<= 240 B` payload is carried verbatim in `FALCON_STREAM_MSP` with
`SOF|EOF` flags over RS(1,2). Ground feeds bytes to the 53x20 HD OSD canvas.

## 4. `g3_sdr*` Profiles (10 MHz LDPC, native Goggles 3 SDR PHY)

`g3_sdr_1080` (`1080p@60`) is the recommended default and the live-verified profile on
Goggles 3 (`99.995%` FCS, 0 display errors, 0 `au_gap` steady state, `~2.5 ms` p95 decode
latency, clean stock O4 restore). The 1080p90/1080p100 profiles use fused OP35 16-QAM for
MCS3/MCS4 (implemented and CevaSim-verified; live Mario AIO PA `txp` calibration pending).

- Video:
  - All seven `g3_sdr*` profiles use `bw_mhz=10`, `ldpc=1`, `stbc=0`, **1 slice**,
    `noiseLevel=0`, `schema_ver=5`, `resilience="off"`, `roiSteps=2`, `roiCenter=0.4`,
    `frameGateCloseSlots=3`, `frameGateMaxClosedMs=200`, `rcMode="cbr"`, hot-applicable with
    zero reboot. `g3_sdr_1080` uses clean-CBR encoder defaults (ROI disabled with `roiQp=0`,
    `minQp=0`, `maxQp=0`, `qpDelta=0`, `gopSize=1.0`); the other six use `roiEnabled=true`,
    `minQp=20`, `maxQp=42`.
  - `g3_sdr_1080` `1920x1080@60` (native 1:1 fullscreen on VIDEO0, `+0+0`, zero software
    upscaling), `4800 kbps` CBR, GOP 1.0 s (60 frames), `RS(48,58)` intlv
    (`FALCON_FEC_MAX_K=56`, 10 parity shards), ROI disabled (`roiEnabled=false`, `roiQp=0`),
    `qpDelta=0`, `minQp=0`, `maxQp=0`, `txp=35`.
  - `g3_sdr` `1280x720@100` (`1728x816@100` IMX415), `5200 kbps` CBR, GOP 0.5 s (50 frames),
    `RS(30,35)` intlv, `roiQp=-5`, `qpDelta=-5`, `txp=35`.
  - `g3_sdr_race` `1280x720@100`, `5200 kbps` CBR, GOP 0.5 s, `RS(30,35)` intlv, `roiQp=-5`,
    `qpDelta=-5`, `txp=35`.
  - `g3_sdr_lr` `1280x720@60`, `3200 kbps` CBR, 10 MHz MCS1 LDPC, GOP 0.5 s, `RS(30,36)`
    intlv, `roiQp=-5`, `qpDelta=-6`, `txp=40`.
  - `g3_sdr_1080p90` `1920x1080@90`, 10 MHz MCS3 LDPC, `6200 kbps` CBR, GOP 0.5 s,
    `RS(40,46)` intlv, `roiQp=-5`, `qpDelta=-6`, `txp=18`.
  - `g3_sdr_1080p100` `1920x1080@100`, 10 MHz MCS3 LDPC, `6400 kbps` CBR, GOP 0.5 s,
    `RS(40,46)` intlv, `roiQp=-5`, `qpDelta=-6`, `txp=18`.
  - `g3_sdr_1080p100_hq` `1920x1080@100`, 10 MHz MCS4 LDPC, `7500 kbps` CBR, GOP 0.5 s,
    `RS(40,46)` intlv, `roiQp=-5`, `qpDelta=-6`, `txp=15`.
  Legacy/balanced profiles keep 4 slices and `qpDelta=-10`. `simulate_failure`/health rollback
  unchanged. (`video0.lowLatency` is a CV610-only waybeam knob with no Star6E reader, so
  Falcon omits it and strips stale copies.) Saved legacy pre-LDPC BCC overlays (schema 0–4,
  including earlier 4500 kbps `g3_sdr_1080` and 90 fps `g3_sdr`) are migrated once on boot via
  schema `v5` (`FALCON_CONFIG_SCHEMA_VER=5`) to the current 10 MHz LDPC preset values without
  touching custom configs; later user edits survive.
  `qpDelta` is proven by waybeam's
  Star6E sweep: IRAP size 65 KB at 0, 7.7 KB at -8, 3.6 KB at -12 (negative = smaller IDRs).
  `g3_sdr_1080` keeps `qpDelta=0` with driver-default QP bounds and ROI disabled for
  pulse-free clean CBR; the milder -6 on 16-QAM presets
  keeps keyframes crisp instead of starved while staying bounded; `resilience` accepts the real
  waybeam presets (`off|rescue|quality|sprint|racing|sweep|endurance|patrol|rally|range|fpv|ltr[:N]`)
  as a restart-only opt-in via `encoder.resilience`; defaults stay `off` (SVC-T presets are
  OSD-unsafe and resilience changes are not hot-applied on Star6E). Capped VBR/AVBR was
  withdrawn upstream because per-frame size caps were measured non-binding on SSC338Q, so
  `rcMode="cbr"` stays the only bounded mode; Star6E waybeam exposes no deblock/SAO keys.
- PHY: `bw_mhz=10`, **`mcs=1..4`** with **`ldpc=1`** (ARM64 NEON IEEE 802.11n QC-LDPC):
  MCS1 QPSK 1/2 (52 info bits/8 us symbol, 6.5 Mbps raw), MCS2 QPSK 3/4 (78 bits,
  9.75 Mbps), MCS3 16-QAM 1/2 (104 bits, 13.0 Mbps), MCS4 16-QAM 3/4 (156 bits,
  19.5 Mbps); `stbc=0`, long GI, No-Ack broadcast `DA=FF:FF:FF:FF:FF:FF`,
  `SA=BSSID=57:42:46:41:4C:02`, channel `149` (`5000 + 5*ch` MHz).
  Goggles 3 decodes with the custom RX-only CEVA-XC DSP receiver (4-antenna coherent MRC +
  soft-LLR `FBL2`, native zero-resample 10/20 MS/s) feeding the NEON QC-LDPC decoder;
  legacy BCC/11a fallback remains available. The 16-QAM `1080p90`/`1080p100*` presets use
  fused OP35 16-QAM (implemented and CevaSim-verified, pending live Mario AIO PA `txp` sweep).
- FEC: per-preset interleaved RS(k,n) with hard bounds `FALCON_FEC_MAX_K=56`,
  `FALCON_FEC_MAX_N=64`: `g3_sdr_1080` uses RS(48,58), `g3_sdr`/`g3_sdr_race` RS(30,35),
  `g3_sdr_lr` RS(30,36), `g3_sdr_1080p100`/`g3_sdr_1080p100_hq`/`g3_sdr_1080p90` RS(40,46),
  legacy profiles RS(8,10), and `long_range` RS(8,12); telemetry and MSP use RS(1,2).
  `falcon-air` encodes a complete RS block, interleaves blocks horizontally across a wave so
  a lost 5-SB packet spreads erasures across blocks, and transmits all subblocks in order;
  the receiver emits a block once any `fec_k` unique valid shards arrive (no reorder queue).
- Packing / TX queue: `PACKET_MAX_SUBBLOCKS=5` (5 x 256B = 1280B SBI + 24B 802.11 header =
  1304B <= 1500B MTU), so RS(8,10) fits in 2 air packets instead of 3 (-33% OFDM preambles).
  `More Fragments=0` enforced on both TX backends. A full air packet is ~0.90 ms at MCS3
  (101 syms) / ~0.64 ms at MCS4 (68 syms); an 8-slot qdisc worst case is 7.2 ms / 5.1 ms
  (MCS2: 10.5 ms), all below the 15 ms devourer TXDMA lifetime cap. `SO_SNDBUF=32768` +
  bounded 10 ms micro-pacing in `radio_af_packet.c` prevents IDR clipping. On the devourer
  path `falcon_tx_pacer_step()` in `tx_worker.c` paces every submission to wire airtime
  (`falcon_tx_airtime_us()`, MCS2 10 MHz = 1176 us per 5-SB air packet) with a 2-packet
  in-flight lead: an 80 KB multi-wave `RS(48,58)` IDR (82 bursts) keeps maximum TXDMA
  residence `~2.35 ms` instead of being dropped past 15 ms in silicon (verified by the
  wire-airtime pacer host tests).
  **Airtime:** budget includes RS parity + 256/242 SBI + MAC header + HT-MF preamble + 24 us
  SIFS/backoff; re-measure per profile after encoder or RF changes.
- Sensor mode selection (Star6E `sensor_select.c`: highest class = fits target size and
  maxFps >= target, tie-break lowest fps excess then closest resolution):
  - IMX335 `1920x1080@100` -> mode idx 3 `2176x1224@100` (VPE crops/scales to 1920x1080);
    `1920x1080@90` -> idx 2 `2560x1440@90`; `1920x1080@60` -> idx 1 `2560x1920@60`; the
    stock idx 4 `1920x1080@120` is only selected when 1080p120 is requested.
  - IMX415 `1920x1080@100` -> mode idx 5 `2304x1296@100` (VPE downscales to 1920x1080;
    idx 6 `1728x972@100` is shorter than 1080 and loses on fit); `1920x1080@90` -> idx 4
    `1920x1080@90`.
- Receiver diversity: Goggles 3 runs the custom RX-only CEVA-XC DSP receiver with 4-antenna
  coherent MRC and soft-LLR `FBL2` output at native zero-resample 10/20 MS/s, with
  clip-guarded AGC and per-burst non-clipping antenna selection; legacy BCC/11a paths retain
  the retry-only 2-antenna coherent MRC fallback.
- H.265 framing: Annex-B; inline VPS/SPS/PPS cached from encoder and injected on slice 0 at
  each IDR or every `<= 200 ms` for `<250 ms` IDR lock. Goggles 3 `falcon_core` learns the
  per-picture slice count (1, 2 or 4) and eagerly flushes each complete AU at its last slice's
  EOF instead of waiting for the next picture's first slice (removes one frame =
  8.3/10/11.1/16.7 ms at 120/100/90/60 fps). Short burst hiccups resume at the next clean
  picture boundary; **four consecutive damaged pictures, or one block gap >= 8 blocks,
  request a clean IDR re-lock** so fast pans cannot inherit motion-vector smearing without
  discarding whole 50-frame GOPs on minor 100 fps glitches. Presets: `racing`,
  `balanced` (`1920x1080@90`), `detail`, `long_range`, `g3_sdr`, `g3_sdr_1080`,
  `g3_sdr_1080p100`, `g3_sdr_1080p100_hq`, `g3_sdr_1080p90`, `g3_sdr_race`, `g3_sdr_lr`,
  `custom`.
- TX power (`flight_tx_power` / TLM2 `tx_power`): on the devourer backend `SetTxPower(n)`
  writes a flat power index (1..45 1T1R, 1..20 STBC) through the vendor TX-power tables; the
  AF_PACKET fallback maps it to `iw set txpower fixed -n*100`. No `driver_txpower_override`
  or `rtw_tx_pwr_by_rate` module option is set by Falcon. Current preset defaults are
  `txp=35` for `g3_sdr_1080`/`g3_sdr`/`g3_sdr_race`, `txp=40` for `g3_sdr_lr`, and
  `txp=18`/`txp=15` for the MCS3/MCS4 `1080p90`/`1080p100`/`1080p100_hq` profiles; a live
  Mario AIO PA `txp` sweep for `10 MHz MCS3/MCS4` `1080p@100` is still pending, and explicit
  `rf.flight_tx_power` overrides are accepted.
- Goggles 3 `VIDEO0` plane (no hardware scaler, `1920x1080` panel max): `tinkerglass-mod-falcon`
  parses exact `(width, height)` from the H.265 SPS lazily before opening VC8000D, computes
  256-aligned NV12 stride, and centers 1:1 (`1728x816` IMX415 -> `+96,+132`, `1280x720` ->
  `+320,+180`, `1920x1080` -> `+0,+0`). Streams `> 1920x1080` (e.g. `detail` `2816x1584`) are
  rejected safely on the idle alert card without opening VC8000D. Mid-session resolution changes
  halt submission cleanly with a prompt to press Back and reopen Falcon (never calling unsafe
  in-process VC8000D teardown on `01.00.1600`).

## 4b. Goggles 3 Host Bridge (Tinkerglass SDK 1.5.0 `links-v1` & TCP)

Both transports carry identical 8-byte big-endian SBI frames:
`u32be payload_len` (multiple of 256 in `1..65536`), `u32be timestamp_ms`, `payload[payload_len]`.

- **USB Direct (`--g3-bridge usb` / `rx_source=usb_bulk`, optional bridge, zero `adb`)**:
  On-goggle default is the live onboard `sparrow2_sdr` transport; `usb_bulk` selects this link-stream bridge.
  Tinkerglass `links-v1` USB layout (VID `0x2CA3`, PID `0x0020`, interface class `0xFF`, subclass
  `0x54`, protocol `0x01`, Bulk OUT ep `0x01`, Bulk IN ep `0x82`). Studio sends `Hello` (Protocol
  v2) and `StreamOpen{service: "falcon"}` on channel `0`, then relays SBI frames on the assigned
  stream channel using the 8-byte link frame header `'T', 1, channel, 0, len_le32` (with ZLP on
  exact `wMaxPacketSize` multiples). On the goggles, `core.link` relays bytes to
  `$TG_RUN_ROOT/falcon/stream.sock` (`device/sdk/tg_stream.h`). Studio's USB sender strictly
  filters `0x2CA3:0x0020` and never touches any `0x0BDA:*` RTL8812AU adapter.
- **TCP Bridge (`--g3-bridge 127.0.0.1:47800` / `rx_source=tcp_bridge`)**:
  Raw 8-byte BE SBI frames over TCP loopback (host tests and optional `adb forward tcp:47800 tcp:47800`).

## 5. Golden Capture `.flc` (big-endian)

16B header: `"FLC2"`, `version u16=1`, `reserved u16=0`, `record_count u32`, `reserved u32=0`.
Records: `payload_len u32`, `timestamp_ms u32`, `payload[payload_len]` (one raw received
falcon-link SBI packet, length multiple of 256). Replay via `falcon_flc_replay_file`.

## 6. falcon-air HTTP API (`:8080`)

- `GET /api/v1/status` (`/api/status` alias): exposes `active_preset`, `rf_state`,
  `power_mode`, `ldpc`, `stbc`, `bw_mhz`, `mcs`, `fec_k`, `fec_n`, `tx_power`, encoder block,
  and backward-compatible firmware identity/capability fields: `fw_version`, `fw_commit`,
  `fw_build_time`, `fw_dirty`, `manifest_commit`, `manifest_build_time`, `manifest_version`,
  `manifest_found`, `supported_presets` (preset IDs compiled into the running binary) and
  `last_ota_status` (persistent state reconciled at boot from `/etc/falcon/ota_status.json`).
- `GET /api/v1/config`: exposes `active_preset`, `config_revision`, `apply_state`, `rf`
  (`channel,bw_mhz,mcs,ldpc,stbc,fec_k,fec_n,flight_tx_power,osd_enabled,preset`) and encoder.
  `GET /api/config` returns the full `falcon_config_t` JSON including `schema_ver` (current
  `5`). Studio serializes `schema_ver`; a legacy Studio POST JSON that omits it is parsed as
  `0` and stamped to `5` by the `/api/config` handler before it can trigger a boot migration.
- `POST /api/v1/apply`: `{ "preset": "g3_sdr", "rf": { "channel": 149,
  "flight_tx_power": 25, "osd_enabled": true } }`; hot-applies with 15s health gate/rollback.
- `POST /api/v1/bench_rf`: `{ "enable": true, "lipo_confirmed": true, "bench_high_power": false }`;
  volatile USB-bench TX (clamped `<=12` by default; `bench_high_power` unlocks up to
  `flight_tx_power` with a hard `>=75 C` thermal auto-clamp back to `<=12`, 70 C release).
  Standalone LiPo `FLIGHT` (`eth0` down, even `vbat=0`) runs full `flight_tx_power`.
- `POST /api/v1/prepare_flash`: synchronously stops RF + waybeam (confirmed, up to 3s)
  before returning `200` with `/proc/mtd` layout; enters `FLASH_PREP`.
- `POST /api/v1/ota?partition=rootfs|kernel&sha256=<64hex>[&offset=...][&reboot=0|1][&commit=...][&build_time=...]`:
  chunked/Content-Length streaming upload to `/tmp/falcon_ota.bin` (never buffered in heap),
  live `/proc/mtd` name/size check (`kernel <= 0x200000`, `rootfs <= 0x800000`), hard-rejects
  `mtd0`/`mtd1`/`boot`/`env` and offsets `< 0x50000`, image container header validation
  (SquashFS `hsqs`/`sqsh` for rootfs, uImage `0x27051956` or FIT `0xd00dfeed` for kernel),
  on-device SHA-256 verify, requires `FLASH_PREP`, writes via `mtd write` (fallback `flashcp`),
  `sync()`, records `/etc/falcon/ota_status.json` before reboot, and returns HTTP 500 on any
  validation/write failure. Smoke tests on the VTX must use the matching image manifest commit;
  see `docs/BUILDING.md`.
- `POST /api/v1/apply`: `{ "preset": "g3_sdr_lr", ... }` rejects unknown names with HTTP 400 and
  an error string listing the presets compiled into that binary.
- `POST /api/v1/safe_mode/clear`: clears 3-strike Safe Mode. `GET /api/logs`: supervisor ring log.
