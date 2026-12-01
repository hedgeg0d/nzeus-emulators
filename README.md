# nzeus-emulators

Retro Games for [NZEUS Deck](https://github.com/nzeuslab/nzeus-deck): your own
console games on the R36S-style NZEUS console (HiChip HC16xx, MIPS 74Kc,
Debian 12 mipsel), installed from the Deck's App Store.

It follows the Deck's contract for Games apps,
[docs/GAMES-APPS.md](https://github.com/nzeuslab/nzeus-deck/blob/main/docs/GAMES-APPS.md):
every part is an App Store package of its own, installed, updated and removed
on its own.

| Package | Type | What |
|---|---|---|
| `nzeus-emulators` | hub | the Games app: the **Retro Games** Home tile, one list of the user's games, its settings (Settings > Games > Games app settings), and the libretro player built in |
| `nzeus-pcsx` | player | PlayStation: [nzeus-pcsx4all](https://github.com/hedgeg0d/nzeus-pcsx4all) (PCSX4ALL with its MIPS recompiler) |
| `retro-gambatte` | core | Game Boy, Game Boy Color |
| `retro-gpsp` | core | Game Boy Advance (gpSP, MIPS32 dynarec) |
| `retro-fceumm` | core | NES |
| `retro-snes9x2005` | core | SNES |
| `retro-gwenesis` | core | Mega Drive (the fast one, NTSC) |
| `retro-genesis-plus-gx` | core | Mega Drive, Master System, Game Gear, SG-1000 |

The hub's row in `nzeus-apps.tsv` names the others as its *parts*, so its
store page offers them. No game or BIOS file is ever shipped.

## Where things are

The Deck sets the folders and passes them in the environment; nothing here
hard-codes them.

| | Folder | Passed as |
|---|---|---|
| the games | `/sdcard/nzeus/games/roms/SYSTEM/` (psx, megadrive, nes, snes, gb, gbc, gba, mastersystem, gamegear, sg1000) | `NZ_GAMES_ROMS` |
| BIOS files | `/sdcard/nzeus/games/bios/` | `NZ_GAMES_BIOS` |
| saves, states, per-game settings | `/data/nzeus/deck/nzeus/games/saves/SYSTEM/` | `NZ_GAMES_SAVES`, `HOME` |
| cores | `/data/nzeus/deck/nzeus/games/cores/NAME/` | `NZ_GAMES_CORES` |
| hub, players | `/data/nzeus/deck/nzeus/games/NAME/` | (next to this app's folder) |

The hub finds the emulators by their `nzeus-app.txt`: players (`type=player`,
`run=` with `{file}`) next to its own folder, cores (`type=core`, one
`*_libretro.so`) in `NZ_GAMES_CORES`. A game is a file in `ROMS/SYSTEM` (or
one folder below) that an emulator for `SYSTEM` opens (`files=`). It starts a
player as the Deck does (`HOME=SAVES/SYSTEM`, the `NZ_GAMES_*` folders), and a
core with its built-in player (`nzeus-emulators --play CORE ROM SAVES/SYSTEM`)
in a process of its own. `nzeus-emulators --list` prints what it found and
each game's command, without the screen.

PlayStation BIOS: `nzeus-pcsx` uses an original BIOS from `NZ_GAMES_BIOS`
when there is one (`scph1001.bin`, `scph5501.bin`, ... any case), otherwise
PCSX4ALL's HLE BIOS.

## Layout

| | |
|---|---|
| `hub/games.c` | the games list, settings, starting games |
| `hub/nzeus-retro.c` | the libretro player (the in-game menu, save states, GE scaling) |
| `common/` | shared with `nzeus-pcsx`: the menu and its fonts (`gameui.c`), the 2D engine (`hw_ge.c`, `hc16xx-ge.h` from the Deck's GE driver), the sound card (`hw_sound.c`, from the Deck's `hw_modern.c`) |
| `cores/cores.txt` | the cores: upstream repository, pinned commit, build arguments, license |
| `cores/gwenesis/` | the libretro wrapper around Gwenesis, and its PGO profile |
| `cores/snes9x2005/` | the Snes9x 2005 PGO profile |
| `players/nzeus-pcsx/` | its description and README for the package |
| `build.sh`, `tools/make_release.py` | build everything and pack the release files |

## Building the release

```
./build.sh OUT v1.0
```

Needs clang + lld, a Debian 12 mipsel sysroot (`SYSROOT`), git and the network
(the cores' pinned sources), python3, GCC 12 for mipsel (`GCC_CROSS`), and the
nzeus-pcsx4all tree (`PCSX4ALL`). The hub and most cores are built with clang
`-O2` for MIPS32r2. Gwenesis and Snes9x 2005 use GCC 12 with `-O3`,
`-march=74kc`, `-mtune=74kc` and profiles collected on the console, in
`cores/gwenesis/pgo.tar.gz` and `cores/snes9x2005/pgo.tar.gz` respectively.
`PS1_MAKE_ARGS` go to nzeus-pcsx's Makefile (for example the GCC build:
`TOOLCHAIN=gcc GCC_SUFFIX=-12`); `PS1_BIN` takes an already built program.

`OUT` gets `NAME-VERSION.tar.gz` for each package (no folder inside, the same
bytes every time), `SHA256SUMS`, and `nzeus-apps.rows`: the rows for the
Deck's `core/deck-modern/appstore/nzeus-apps.tsv`, pointing at
`https://github.com/hedgeg0d/nzeus-emulators/releases/download/TAG/`.
`make_release.py` refuses links, special files, game or BIOS files, a missing
program or license, a wrong description, and files over the store's limits
(64 MB packed, 256 MB unpacked). Only the program in `run=` is executable,
as the store installs it; the libretro player is therefore built into the
hub's program rather than shipped as a second one.

Everything targets MIPS32r2, little-endian, hard float. The hub is linked
dynamically against Debian 12's glibc (it loads the cores with `dlopen`);
`nzeus-pcsx` is static.

PC tests: `python3 tests/test_emulators.py`.

## License

All code in this repository is GPL-3.0 (`LICENSE`), except:

- the menu font, Montserrat: SIL OFL 1.1 (`licenses/Montserrat-OFL-1.1.txt`);
- `common/libretro.h`: MIT (`licenses/libretro-h-MIT.txt`);
- `common/hc16xx-ge.h`: GPL-2.0 WITH Linux-syscall-note;
- the emulator cores. They are not part of this repository: `build.sh` downloads
  each one at a pinned commit and packs it separately, and each keeps its own
  licence, shipped in its package. Snes9x 2005 and Genesis Plus GX are
  non-commercial, Gwenesis is AGPL-3.0, and Gambatte, FCEUmm and gpSP are GPL-2.0. The hub
  loads a core at run time through the libretro API and does not link it in.

### Additional permission under GNU GPL version 3 section 7

If you modify this Program, or any covered work, by linking or combining it
with a libretro core (a library that implements the libretro API, loaded at
run time) or a modified version of such a core, containing parts covered by
the terms of a licence other than the GNU GPL, the licensors of this Program
grant you additional permission to convey the resulting work. Corresponding
Source for a non-source form of such a combination shall not include the
source code for the parts of the libretro core.

### Platform metadata

Each player or core lists its platforms in `platforms=` and the extensions for
each one in `files.PLATFORM=`. The existing `system=` and `files=` fields remain
for compatibility with the Deck and older packages. The hub accepts both the
platform folder and the package's legacy `system` folder. Saves stay under the
folder where the game was found. When multiple installed packages support a
platform, Emulators settings chooses between them for that platform.

| Package | Platforms |
|---|---|
| `nzeus-pcsx` | PlayStation |
| `retro-gambatte` | Game Boy, Game Boy Color |
| `retro-fceumm` | NES |
| `retro-snes9x2005` | SNES |
| `retro-genesis-plus-gx` | Mega Drive, Master System, Game Gear, SG-1000 |
| `retro-gwenesis` | Mega Drive |

### Save states

Each libretro package keeps its four state slots under
`SAVES/SYSTEM/.states/PACKAGE/ROM.st1` through `.st4`. States from different
cores are not interchangeable and never share a slot. Existing unlabelled
states remain in place and are not loaded automatically because their core is
unknown. Battery-backed `.srm` saves remain shared; compatibility depends on
the cores. PCSX4ALL keeps its existing separate state and memory-card folders.
