# Gwenesis core: patches on the pinned upstream

Upstream: `bzhxx/gwenesis` at commit `168e466`. `build.sh` applies the patches below to the
pristine source (in this order) and builds with the PGO profile in `pgo.tar.gz`.

| file | what it does |
|---|---|
| `no-float.patch` | No floating point at run time (the Turbo mode runs with `nofpu`, where each float instruction traps into the kernel). The PSG clock is 8.24 fixed point; the YM2612 tables come from `ym2612_tables.c` instead of `pow`/`sin`/`log`. `SetContext` and `load_state` reset the PSG clock, so old save states stay usable. |
| `speed.patch` | `tl_tab` and `sin_tab` are 16-bit (values fit), so they take half the 32 KB data cache. About +4.5% on the benchmark trace. |
| `ym2612_tables.c` | Generated: `python3 tools/gen-ym2612-tables.py > cores/gwenesis/ym2612_tables.c` (`--check` compares). Same output as running the original `init_tables()` on a PC. |

## PGO profile

The `.gcda` files match a function by its control-flow checksum and line number, so the patches
keep the line count (`#line` after a replaced block) and the block structure. The build uses
`-Werror=coverage-mismatch`; only `ym2612.c` gets `-Wno-error=coverage-mismatch`, because its cold
`init_tables()` has no profile any more. If a patch edit moves lines, the build fails: fix the
patch, do not relax the flags.

## Measuring

`hub/nzeus-retro.c` can record and replay button input, run uncapped, and sample the PC:
`NZ_BENCH_RECORD=FILE`, `NZ_BENCH_REPLAY=FILE`, `NZ_BENCH_FRAMES=N`, `NZ_BENCH_NOLIMIT=1`,
`NZ_BENCH_PROF=FILE`. `tools/prof-report.py` (functions) and `tools/prof-lines.py` (source lines,
needs a `-g` build) read the profile. Run on the console in Turbo, with the volume low.
