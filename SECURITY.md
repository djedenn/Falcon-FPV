# Security and Safety Policy

Falcon FPV spans a desktop ground station, an embedded air-unit daemon and firmware flashing
tools. Reports about software vulnerabilities and physical hardware safety issues are both
welcome.

## Supported Versions

Security fixes target the `main` branch. Older snapshots and tags may not receive backports.

## Reporting a Vulnerability

- For exploitable software issues, use GitHub private vulnerability reporting on
  `https://github.com/djedenn/falcon-fpv` (Security tab, "Report a vulnerability").
- If private reporting is unavailable, open a minimal issue asking for a private contact
  channel. Do not include exploit code, credentials, keys or personal flight data in a public
  issue.
- Include the affected component (`libs/falcon-link`, `air/falcon-air`, `firmware/`, `studio/`),
  version or commit, impact, reproduction steps and a proposed fix if you have one.
- Do not test against devices you do not own or lack permission to test.

## Software Security Scope

In scope:

- Air-unit HTTP API (`:8080`, `/api/v1/*`, `/api/config`, `/api/logs`) and its waybeam proxy.
- OTA upload, size/offset and SHA-256 verification paths in `air/falcon-air/src/ota.c` and the
  Studio OTA validator.
- `falcon-link` v2 parsing, SBI framing, CRC16 and RS FEC handling, including malformed or
  truncated packets and `.flc` capture replay.
- Falcon Studio parsing of untrusted files (`.flc`, firmware images, config JSON) and
  memory-safety issues in C/C++ components.
- Credential/secret leakage in logs, captures, configs or release artifacts.

Out of scope for this repository: vulnerabilities in vendored upstream projects (`waybeam`,
`devourer`, `libsalvage`) or third-party libraries (`SDL3`, `Dear ImGui`, `FFmpeg`,
`nlohmann/json`, `libusb`) should be reported upstream; if Falcon's integration makes the
issue worse, report it here too.

Note that the RF link is intentionally unencrypted and unauthenticated (no keys, no binding
handshake). Lack of encryption on the air link is a documented design choice, not a
vulnerability.

## Physical Hardware Safety Rules

Treat these as mandatory invariants, not suggestions:

- **Never write to or unlock U-Boot.** `mtd0` (`boot`, `0x00000-0x3FFFF`) and `mtd1` (`env`,
  `0x40000-0x4FFFF`) are protected by `0x00000-0x50000`. Do not weaken, bypass or "temporarily
  disable" the guards in `ota.c`, the Studio validator or the flash scripts.
- **LiPo required for flashing.** Connect a charged LiPo flight battery alongside USB-C and
  pass explicit LiPo confirmation. A USB-only brownout during flash writes can corrupt the
  image.
- **Antennas attached before power.** Never transmit RF from the VTX without both 5 GHz
  antennas attached, and respect thermal limits on the bench.
- **Test in RAM first.** Use `scripts/bench_run_tmp.sh` (stages under `/tmp/falcon`, zero flash
  writes). Report vulnerabilities found via reading code or host tests, not by flashing
  modified firmware or disrupting RF on shared channels.
- **USB Safe Mode is a safety boundary.** RF stays off while USB-C (`eth0`) is attached unless
  volatile bench RF is explicitly enabled with `lipo_confirmed`. Do not change default RF
  behavior in a security or convenience patch without maintainer review.
- **MicroSD recovery markers** (`FALCON_SAFE_MODE`, `FALCON_RESET`, `falcon.json`) must keep
  being checked before RF and the encoder start.

Full details of the 5 anti-brick layers and flashing procedure are in
[docs/SAFETY.md](docs/SAFETY.md).

## Disclosure

We aim to acknowledge reports within a reasonable time, agree on a fix and disclosure window,
and credit the reporter unless anonymity is preferred. Please avoid public disclosure of
exploitable issues until a fix is available or a disclosure date is agreed.
