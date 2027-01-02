## Summary

- What changed and why (one or two concrete sentences).

## Changes

-

## Testing

Commands run and their results (copy exact commands and outcomes):

```text
make -C libs/falcon-link test      -> not run / pass / fail
make -C air/falcon-air test        -> not run / pass / fail
ctest --test-dir studio/build ...  -> not run / pass / fail
```

Verification state (check every level actually exercised):

- [ ] Host unit tests / build
- [ ] Simulation or `.flc` replay (`--sim-headless`, `--replay-flc`)
- [ ] RAM-only bench run (`scripts/bench_run_tmp.sh`)
- [ ] Flashed firmware on hardware
- [ ] Live RF test

Hardware/OS tested (board, sensor, receiver, toolchain):

<!-- Describe what hardware was used, or state "offline only". -->

## Safety Checklist

- [ ] No U-Boot, `mtd0`/`mtd1` or `0x00000-0x50000` write path was added or weakened.
- [ ] LiPo confirmation and the 5 anti-brick layers are preserved.
- [ ] waybeam `resilience` remains `"off"` and `sensor.mode` remains `-1` on Star6E (or the exception is explained above).
- [ ] No build artifacts, firmware images, `.flc` captures, secrets or personal paths are included.
- [ ] For `libs/falcon-link` changes: `docs/GOGGLES3_CONTRACT.md` is updated and the `tinkerglass-mod-falcon` pin sync is noted.

## AI Assistance Disclosure

- [ ] This pull request includes AI-assisted or AI-generated work, and I have reviewed it and verified every claim against code, tests or measured hardware results.
- [ ] This pull request contains no AI-generated work.

## Documentation

- [ ] Docs (`README.md`, `docs/`, `AGENTS.md`, `site/`) updated where behavior or commands changed, with all relative links checked.
