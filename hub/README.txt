Retro Games (nzeus-emulators) for NZEUS Deck

The home of your own console games: one list of the games on the SD card,
started with the right emulator, full screen.

  A          play the game
  X          toggle favorite (favorites appear first)
  L1 / R1    switch platform tab
  SELECT     help
  START      settings (GE scaling, Show FPS, FPS counter, which emulator for a system)
  B          back to the Deck
  In a game: hold SELECT 2 s for its menu (save states, FPS, GE, volume),
             SELECT + START leaves it.

The emulators are App Store packages of their own (this app's parts):
nzeus-pcsx (PlayStation) and the retro-* cores. Install the ones you need.

Games go to the SD card, nzeus/games/roms/SYSTEM (psx, megadrive, nes, snes,
gb, gbc, gba, mastersystem, gamegear, sg1000). Existing Game Boy Color files
in gb and Master System / Game Gear / SG-1000 files in megadrive remain usable;
their saves stay in their original folders. One folder level down is fine.
Optional BIOS files go to nzeus/games/bios. Saves are kept on the console in
nzeus/games/saves/SYSTEM; removing or updating an app never touches them.
Save state slots are separate for each emulator. Existing unlabelled states
are kept in place and are not loaded automatically. Battery saves (.srm) are
shared; compatibility depends on the emulators.
Game and BIOS files are not included; the App Store never downloads them.

Source: https://github.com/hedgeg0d/nzeus-emulators
License: GPL-3.0 (LICENSE.txt). The menu font is Montserrat (SIL Open Font
License 1.1, Montserrat-OFL-1.1.txt); libretro.h is MIT (libretro-h-MIT.txt).
The emulator cores are separate packages with their own licences.

Additional permission under GNU GPL version 3 section 7: if you modify this
Program, or any covered work, by linking or combining it with a libretro core
(a library that implements the libretro API, loaded at run time) or a modified
version of such a core, containing parts covered by the terms of a licence
other than the GNU GPL, the licensors of this Program grant you additional
permission to convey the resulting work. Corresponding Source for a non-source
form of such a combination shall not include the source code for the parts of
the libretro core.
