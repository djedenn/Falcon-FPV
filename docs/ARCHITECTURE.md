# Falcon FPV Architecture

Falcon FPV is a monorepo for a custom HD digital FPV link on OpenIPC Mario AIO hardware
(SigmaStar SSC338Q / Star6E + RTL8812AU) and the Falcon Studio desktop ground station.
The air-side link uses `falcon-link` v2, a fixed-sub-block wire format with per-sub-block
integrity and Reed-Solomon FEC, so a corrupted 802.11 frame can still yield valid video slices.

## System Diagram

```text
Air unit (Mario AIO, SSC338Q / Star6E, Linux)
+---------------------------+      +--------------------------------------------+
| Camera (IMX415 / IMX335)  |      | falcon-air (C11 / C++20 supervisor)        |
|   MIPI CSI                |      |  - CRC32 config + 11 presets               |
+-------------+-------------+      |  - hot-apply state machine (2–4 s early / 15 s max)|
              |                    |  - MSP UART /dev/ttyS2 -> stream 2 OSD     |
              v                    |  - TLM2 telemetry 10 Hz -> stream 1        |
+---------------------------+      |  - SBI framing + RS(48,58) / RS(30,35) /      |
| waybeam H.265 encoder     |      |    RS(30,36) / RS(40,46) / RS(8,10) /         |
|  - 1/4-slice CBR, low-latency|   |    RS(8,12) / RS(1,2)                         |
|                           |   +----------------------+---------------------+
|  - resilience "off"       |                             |
|  - frame-shm://venc_frames|                             |
+-------------+-------------+                             |
              | shared-memory ring (/dev/shm/venc_frames)  |
              +--------------------> encoder frames --------+
                                                           |
                                                           v
                          +-----------------------------------------------+
                          | RTL8812AU USB radio (devourer, 0bda:881a)      |
                          |  802.11n HT-MF, 10 or 20 MHz, MCS 1-4,         |
                          |  No-Ack broadcast, up to 5 SBI subblocks/pkt   |
                          +-----------------------+-----------------------+
                                                  |
                                             5 GHz RF
                          +-----------------------+-----------------------+
                          |                                           |
                          v                                           v
          +-------------------------------+         +------------------------------------+
          | Falcon Studio (PC)            |         | DJI Goggles 3 (separate repo)      |
          |  RTL8812AU -> devourer RX     |         |  tinkerglass-mod-falcon            |
          |  keep_corrupted=true          |         |  sparrow2_sdr / usb_bulk / replay  |
          |  -> falcon-link SBI + RS      |         |  ARM64 VIDEO0 H.265 submitter      |
          |  -> libsalvage -> FFmpeg      |         |  TLM2 + MSP OSD state              |
          |  -> SDL3 monitor, DVR, OSD    |         |  devourer_usb stub (hardware phase)|
          +-------------------------------+         +------------------------------------+
```

Falcon Studio receives raw 802.11 frames through `devourer` with corrupted-frame retention
enabled (`keep_corrupted`). It walks each payload at strict 256-byte offsets, validates every
sub-block independently, feeds valid shards into the RS decoder, salvages partial H.265 slices
through `libsalvage`, and decodes through FFmpeg (hardware acceleration when available).

## Repository Components

| Path | Responsibility |
|---|---|
| `libs/falcon-link/` | Pure C11 wire library: SBI framing (`falcon_link.c`), CRC16-CCITT (`crc16.c`), systematic Vandermonde RS over GF(2^8) (`rs_gf256.c`), FLC2 capture writer/replay, TLM2 encode/decode. Shared by air, Studio and the Goggles 3 mod. |
| `air/falcon-air/` | Mario AIO supervisor: config + CRC32, 11 presets, HTTP API on `:8080`, waybeam lifecycle and config patching, TX worker (packet batching, telemetry, MSP), MSP UART parser, heartbeat boot-guard, early-commit watchdog, rollback and Safe Mode. |
| `air/configs/` | Default `falcon.default.json` and `waybeam.mario-aio.json` (sensor `index`/`mode` `-1`, `resilience: "off"`). |
| `firmware/` | Stripped SquashFS builder (`build_falcon_image.sh`) plus guarded flash scripts (`flash_falcon.ps1`, `flash_falcon.sh`). |
| `studio/` | C++20 / SDL3 / Dear ImGui / FFmpeg desktop app: live monitor, spectrum sweep, RF diagnostics, DVR, MSP DisplayPort OSD, OTA flashing, SD-card recovery, simulation and `.flc` replay. |
| `scripts/` | RAM-only bench runner, USB-C Ethernet helper, portable Studio packager. |
| `docs/` | Architecture, safety, Goggles 3 contract, build instructions. |

`third_party/waybeam`, `third_party/devourer` and `third_party/libsalvage` are vendored
upstream sources pinned in [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md). `waybeam` is the
air H.265 encoder (the `falcon-air` Makefile compiles selected upstream helpers such as
`cJSON.c`, `venc_frame_ring.c` and `h26x_util.c` into `falcon-air`). `devourer` is the
userspace RTL8812AU driver.

## End-to-End Data Flow

1. The camera feeds waybeam, which encodes CBR H.265 with low-latency settings (1 slice for
   every `g3_sdr*` preset, 4 slices for the legacy presets) and
   publishes frames to the `frame-shm://venc_frames` ring.
2. `falcon-air` reads encoded frames from the ring, requests inline VPS/SPS/PPS injection on
   slice 0 at IDR or every `<= 200 ms`, and wraps H.265 slices into `falcon-link` blocks.
3. Each block is encoded into `fec_k` data sub-blocks plus `fec_n - fec_k` RS parity
   sub-blocks of 256 bytes. `PACKET_MAX_SUBBLOCKS=5` packs up to five sub-blocks per 802.11
   frame (5 x 256 B + 24 B header = 1304 B, within a 1500 B MTU).
4. The TX worker sends blocks through the devourer RTL8812AU backend (`radio_devourer.cpp`)
   or the `AF_PACKET` fallback (`radio_af_packet.c`, `falcon-air-afpacket` build). Every
   air-packet submission is paced to wire airtime (`falcon_tx_airtime_us()` /
   `falcon_tx_pacer_step()`, <=2 packet airtimes queued) so large IDR bursts keep RTL8812AU
   TXDMA residence well below the 15 ms silicon lifetime cap; the devourer
   Jaguar1 backend also runs CCA off (`SetCcaMode(true)`), while `g3_sdr_1080` uses clean-CBR
   encoder defaults (`gopSize=1.0`, `qpDelta=0`, ROI disabled, `minQp=0`/`maxQp=0`) and the
   other `g3_sdr*` presets use `minQp=20`/`maxQp=42`, keeping Star6E CBR/IDR sizes bounded.
5. Telemetry (36-byte `TLM2`, 10 Hz) and MSP DisplayPort payloads from the flight controller
   are carried in parallel on stream 1 and stream 2 over RS(1,2).
6. The ground receiver validates each sub-block by CRC16, recovers a block as soon as any
   `fec_k` unique shards arrive (no reorder queue), and reconstructs missing data shards with
   RS decoding. Falcon Studio then depacketizes H.265, salvages partial slices and decodes.

## Wire Protocol Summary (`falcon-link` v2)

The full frozen contract is in [GOGGLES3_CONTRACT.md](GOGGLES3_CONTRACT.md). Key constants:

- All multi-byte header and telemetry fields are big-endian. Protocol version is `0x2` in the
  high nibble of `ver_flags`. Magic is `0xFA1C`.
- Wire version 2 (`FALCON_PROTO_VER 2`), SBI sub-block size `256` bytes:
  12-byte header (`magic` u16, `ver_flags` u8, `stream_id` u8, `block_id` u32, `sub_idx` u8,
  `fec_k` u8, `fec_n` u8, `valid_len` u8) + 242-byte payload + 2-byte CRC16-CCITT
  (poly `0x1021`, init `0xFFFF`) over bytes `[0..253]`.
- Streams: `0` H.265 video, `1` telemetry, `2` MSP DisplayPort. Flags: `0x01` telemetry,
  `0x02` IDR, `0x04` SOF, `0x08` EOF.
- FEC: systematic Vandermonde Reed-Solomon over GF(2^8), polynomial `0x11D`. Bounds are
  `FALCON_FEC_MAX_K 56`, `FALCON_FEC_MAX_N 64`. Presets use RS(48,58) interleaved
  (`g3_sdr_1080`), RS(30,35) interleaved (`g3_sdr`/`g3_sdr_race`), RS(30,36) interleaved
  (`g3_sdr_lr`), RS(40,46) interleaved (`g3_sdr_1080p90`/`g3_sdr_1080p100`/
  `g3_sdr_1080p100_hq`), RS(8,10) (legacy), or RS(8,12) (Long Range); telemetry and MSP use
  RS(1,2).
- Packet salvage: the receiver walks packets strictly at `256 * i` offsets and never trusts
  header length fields to advance. Raw SDR payloads can be fed with
  `falcon_rx_feed_raw_payload` without a prior 802.11 MAC FCS pass.
- No encryption, no key exchange and no binding handshake. Tuning channel and bandwidth is
  sufficient for video lock.
- Capture format: FLC2 container, 16-byte big-endian file header, records of
  `payload_len u32`, `timestamp_ms u32`, `payload[payload_len]`. Replayed with
  `falcon_flc_replay_file`; Studio exposes `--capture-rf` and `--replay-flc`.

The RS receive context keeps a per-decoder matrix cache rather than shared mutable globals;
`test_mt_rs_stress` exercises concurrent RS use.

## Hot-Apply State Machine

The supervisor in `air/falcon-air/src/main.c` and `supervisor_logic.c` applies profile and RF
changes without reflashing and commits them only after continuous health.

```text
POST /api/v1/apply
        |
        v
  validate request, compute next falcon_config_t (CRC32)
  write pending_config.json (config.json / last_good.json untouched)
        |
        v
  state APPLYING --(restart encoder if needed: patch waybeam.json)--> RESTARTING_ENCODER
        |
        v
  PENDING_VERIFY  (config_revision bumped, health_committed = 0)
        |  every tick: waybeam healthy + falcon-air healthy and not SAFE_MODE/FLASH_PREP
        |  healthy_since_sec tracks continuous healthy time
        +---- early proven health: commit after 2 s (USB_SAFE_OFF) or 3 s --------> commit
        |         (active RF with waybeam up >= 3 s, frames flowing, radio ready)
        +---- not early-proven: continuous healthy for FALCON_HEALTH_COMMIT_SEC (15 s) --> commit
        |         pending_config.json -> config.json + last_good.json, unlink pending
        |         health_committed = 1, state IDLE
        |
        +---- unhealthy past verify timeout ----> ROLLED_BACK
                  restore last_good.json, rollback_cnt++, config_revision++, state ROLLED_BACK
```

The same boot path runs a one-time `FALCON_CONFIG_SCHEMA_VER = 5` reconcile for stale named
G3 SDR presets (all seven `g3_sdr*`), upgrading earlier pre-LDPC BCC overlays (schema 0–4) to
the current 10 MHz + LDPC=1 preset values, stamps `schema_ver=5`, and preserves later user
edits; `custom` and SAFE_MODE are left untouched. `falcon-boot-guard.sh` watches
the `falcon-air` PID and `/tmp/falcon-air.heartbeat` (`<= 15 s` age) in every RF state.

Apply state values: `IDLE 0`, `APPLYING 1`, `RESTARTING_ENCODER 2`, `REBOOTING 3`,
`PENDING_VERIFY 4`, `ROLLED_BACK 5`. `requires_reboot` stays `0` for normal profile applies
and becomes `1` only for flash/reboot flows.

waybeam config patching (`falcon_waybeam_patch_file`) preserves the existing `sensor` block
(`index: -1`, `mode: -1`) and unrelated keys, and skips redundant fsync writes when unchanged.
All 11 presets set `resilience: "off"`, which keeps apply hot; Falcon never writes
`gdr`/`fixslice` to the Star6E encoder. The real waybeam
resilience preset names are accepted as an explicit restart-only opt-in via
`encoder.resilience`; `video0.lowLatency` (CV610-only) is stripped from patched configs.

On boot, `falcon_config_load_with_rollback` treats a leftover `pending_config.json` as an
interrupted apply, deletes it and loads `last_good.json` (then `config.json`, then compiled-in
defaults). Normal boot never writes flash when configs are valid.

## Runtime Modes and HTTP Surface

RF state values reported in `TLM2` and `/api/v1/status`:

| Value | State | Meaning |
|---|---|---|
| `0` | `FLIGHT` | `eth0` carrier down (LiPo flight): RF and encoder active at flight TX power. |
| `1` | `USB_SAFE_OFF` | `eth0` carrier up (USB-C attached): encoder may run, RF TX is off, HTTP and SSH available. |
| `2` | `USB_BENCH_ON` | Volatile bench RF enabled (`lipo_confirmed`) or MSP `vbat > 6000 mV`, TX capped at 12 (optional RAM-only high-power unlock with 75 C thermal clamp). |
| `3` | `SAFE_MODE` | Three strikes in 30 s or MicroSD `FALCON_SAFE_MODE`; RF and encoder stopped. |
| `4` | `FLASH_PREP` | Entered by `/api/v1/prepare_flash`; RF and waybeam stopped and confirmed. |

HTTP API on `:8080` (enabled during USB-C, boot settle, Safe Mode and Flash Prep):

| Method and path | Behavior |
|---|---|
| `GET /api/v1/status` (alias `/api/status`) | Active preset, RF state, power mode, RF parameters, health/rollback state and encoder block. |
| `GET /api/v1/config` | Active preset, `config_revision`, `apply_state`, `rf` block and encoder block. |
| `POST /api/v1/apply` | Stage preset/RF/encoder changes; hot-apply with 15 s health gate and rollback. |
| `POST /api/v1/bench_rf` | `{"enable": true, "lipo_confirmed": true, "bench_high_power": false}` toggles volatile RAM-only bench RF (`<=12` default; `bench_high_power` unlocks `flight_tx_power` with `>=75 C` thermal clamp). |
| `POST /api/v1/prepare_flash` | Synchronously stops RF and waybeam, returns `/proc/mtd` layout, enters `FLASH_PREP`. |
| `POST /api/v1/ota` | Streaming upload to `/tmp/falcon_ota.bin`; validates partition, size, offset and SHA-256 before writing `mtd2`/`mtd3`. |
| `POST /api/v1/safe_mode/clear` | Clears the 3-strike Safe Mode latch. |
| `GET /api/logs` | Supervisor ring log. |
| `GET/POST /api/config` (non-v1 alias) | Config read/write compatibility path handled by the supervisor; GET returns the full `falcon_config_t` JSON including `schema_ver`, and a legacy POST that omits `schema_ver` (parsed as 0) is stamped to the current schema `5` so the next boot does not re-run migration. |

Falcon-owned `/api/v1` routes are handled before the waybeam proxy; any other `/api/v1`
request is proxied to waybeam. waybeam's own HTTP API remains on `:8081` inside the air unit.

## Safety-Critical Design

The anti-brick layers, U-Boot protection range and flashing procedure are specified in
[SAFETY.md](SAFETY.md). In short: U-Boot (`mtd0`) and environment (`mtd1`) occupy
`0x00000-0x50000` and are hard-blocked in the supervisor OTA parser, the Studio validator and
both flash scripts. Kernel (`mtd2`) is capped at `0x200000` (2 MiB) and rootfs (`mtd3`) at
`0x800000` (8 MiB) against live `/proc/mtd` sizes.
