#!/usr/bin/env python3
"""PC tests: the Games app's discovery and launch commands (nzeus-emulators
--list, built for the PC) and the release packing (tools/make_release.py).

  python3 tests/test_emulators.py
"""
import hashlib
import os
import subprocess
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
BUILD = Path(tempfile.mkdtemp(prefix="nzeus-emulators-test-"))
HUB = BUILD / "nzeus-emulators"


def setUpModule():
    sources = [str(p) for p in sorted((REPO / "hub").glob("*.c")) + sorted((REPO / "common").glob("*.c"))]
    subprocess.run(["cc", "-O1", "-Wall", "-I" + str(REPO / "common"), *sources, "-o", str(HUB), "-ldl"], check=True)


def write(path, text=""):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)


class Hub(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="nzeus-emulators-"))
        self.games = self.tmp / "data" / "nzeus" / "games"           # the Deck's games folder
        self.cores = self.games / "cores"
        self.saves = self.games / "saves"
        self.roms = self.tmp / "sdcard" / "roms"
        self.app = self.games / "nzeus-emulators" / "nzeus-emulators"
        self.app.parent.mkdir(parents=True)
        self.app.write_bytes(HUB.read_bytes())
        self.app.chmod(0o755)
        write(self.app.parent / "nzeus-app.txt", (REPO / "hub" / "nzeus-app.txt").read_text())

    def player(self, name, system, files, run, manifest_name=None):
        write(self.games / name / "nzeus-app.txt",
              f"name={manifest_name or name}\nversion=1.0\ntitle={name}\ntype=player\nrun={run}\n"
              f"files={files}\nsystem={system}\nlicense=gpl.txt\n")

    def core(self, name, system, files, lib=None):
        write(self.cores / name / "nzeus-app.txt",
              f"name={name}\nversion=1.0\ntitle={name}\ntype=core\nfiles={files}\nsystem={system}\nlicense=LICENSE.txt\n")
        if lib:
            write(self.cores / name / lib, "x")

    def rom(self, rel):
        write(self.roms / rel, "x")

    def listing(self, home=None):
        env = dict(os.environ, NZ_GAMES_ROMS=str(self.roms), NZ_GAMES_SAVES=str(self.saves),
                   NZ_GAMES_CORES=str(self.cores), NZ_GAMES_BIOS=str(self.tmp / "sdcard" / "bios"),
                   HOME=str(home or self.saves))
        out = subprocess.run([str(self.app), "--list"], env=env, capture_output=True, text=True, check=True).stdout
        return out.splitlines()

    def test_discovery_uses_the_manifests_and_skips_bad_ones(self):
        self.player("nzeus-ps1", "psx", ".cue .iso .pbp", "nzeus-ps1 -iso {file}")
        self.player("wrong-name", "psx", ".cue", "x", manifest_name="other")        # name != folder
        self.player("escape", "psx", ".cue", "/bin/sh {file}")                      # program outside its folder
        self.core("retro-fceumm", "nes", ".nes", "fceumm_libretro.so")
        self.core("retro-nolib", "snes", ".sfc")                                    # no *_libretro.so
        write(self.cores / "no-manifest" / "x_libretro.so", "x")
        emus = [l for l in self.listing() if l.startswith("EMU ")]
        self.assertEqual(emus, ["EMU nzeus-ps1 player psx .cue .iso .pbp", "EMU retro-fceumm core nes .nes"])

    def test_games_and_launch_commands(self):
        self.player("nzeus-ps1", "psx", ".cue .iso .pbp", "nzeus-ps1 -iso {file}")
        self.core("retro-fceumm", "nes", ".nes .unf", "fceumm_libretro.so")
        self.rom("psx/Crash Bandicoot (USA).cue")
        self.rom("psx/Crash Bandicoot (USA).bin")                  # (opened through the .cue)
        self.rom("psx/Disc set/Two.ISO")                           # one folder down, any case
        self.rom("psx/a/b/too-deep.cue")
        self.rom("psx/PUT-YOUR-GAMES-HERE.txt")
        self.rom("nes/Super Game.nes")
        self.rom("snes/Game.sfc")                                  # no SNES emulator installed
        lines = self.listing()
        games = [l for l in lines if l.startswith("GAME ")]
        self.assertEqual(len(games), 3, lines)
        crash, nes, two = games                                    # (A to Z by file name)
        self.assertEqual(crash, f"GAME nzeus-ps1 | {self.roms}/psx/Crash Bandicoot (USA).cue | HOME={self.saves}/psx | "
                                f"[{self.games}/nzeus-ps1/nzeus-ps1] [-iso] [{self.roms}/psx/Crash Bandicoot (USA).cue]")
        self.assertEqual(nes, f"GAME retro-fceumm | {self.roms}/nes/Super Game.nes | HOME={self.saves}/nes | "
                              f"[{self.app}] [--play] [{self.cores}/retro-fceumm/fceumm_libretro.so] "
                              f"[{self.roms}/nes/Super Game.nes] [{self.saves}/nes]")
        self.assertIn("Disc set/Two.ISO", two)
        self.assertIn("MISSING SNES", lines)

    def test_the_emulator_for_a_system(self):
        self.core("retro-genesis-plus-gx", "megadrive", ".md .gen .sms", "genesis_plus_gx_libretro.so")
        self.core("retro-gwenesis", "megadrive", ".md .gen", "gwenesis_libretro.so")
        self.rom("megadrive/Sonic.md")
        self.rom("megadrive/Alex Kidd.sms")
        games = {l.split(" | ")[1].rsplit("/", 1)[1]: l.split()[1] for l in self.listing() if l.startswith("GAME ")}
        self.assertEqual(games, {"Sonic.md": "retro-gwenesis", "Alex Kidd.sms": "retro-genesis-plus-gx"},
                         "Gwenesis first for the Mega Drive; a file only one opens goes to that one")
        write(self.saves / "nzeus-emulators.cfg", "ge 1\nfps_emu 0\nemu.megadrive retro-genesis-plus-gx\n")
        games = {l.split(" | ")[1].rsplit("/", 1)[1]: l.split()[1] for l in self.listing() if l.startswith("GAME ")}
        self.assertEqual(games["Sonic.md"], "retro-genesis-plus-gx", "the choice in the settings wins")

    def test_platform_metadata_and_legacy_folders(self):
        self.core("retro-genesis-plus-gx", "megadrive", ".md .sms .gg", "gx_libretro.so")
        self.core("retro-gwenesis", "megadrive", ".md", "gwenesis_libretro.so")
        self.core("retro-gambatte", "gb", ".gb .gbc", "gambatte_libretro.so")
        for name in ("retro-genesis-plus-gx", "retro-gwenesis", "retro-gambatte"):
            path = self.cores / name / "nzeus-app.txt"
            path.write_text(path.read_text() + (REPO / "cores" / "platforms" / f"{name}.txt").read_text())
        for rom in ("megadrive/Sonic.md", "megadrive/Alex.sms", "megadrive/Columns.gg",
                    "gb/Tetris.gb", "gb/Pokemon.gbc", "gbc/Crystal.gbc"):
            self.rom(rom)
        games = [line for line in self.listing() if line.startswith("GAME ")]
        self.assertEqual(len(games), 6, games)
        self.assertTrue(any("retro-gwenesis" in line and "Sonic.md" in line for line in games))
        self.assertTrue(any("retro-genesis-plus-gx" in line and "Alex.sms" in line and
                            f"HOME={self.saves}/megadrive" in line for line in games))
        self.assertTrue(any("retro-gambatte" in line and "Pokemon.gbc" in line and
                            f"HOME={self.saves}/gb" in line for line in games))
        write(self.saves / "nzeus-emulators.cfg", "emu.megadrive retro-genesis-plus-gx\n")
        self.assertTrue(any("retro-genesis-plus-gx" in line and "Sonic.md" in line for line in self.listing()))
        self.core("retro-alt-gbc", "gbc", ".gbc", "alt_libretro.so")
        write(self.saves / "nzeus-emulators.cfg", "emu.megadrive retro-genesis-plus-gx\nemu.gbc retro-alt-gbc\n")
        games = [line for line in self.listing() if line.startswith("GAME ")]
        self.assertTrue(any("retro-alt-gbc" in line and "Pokemon.gbc" in line for line in games))
        self.assertTrue(any("retro-gambatte" in line and "Tetris.gb" in line for line in games))

    def test_nothing_installed(self):
        self.rom("psx/Game.cue")
        self.assertEqual(self.listing(), ["MISSING PlayStation"])

    def test_ui_screens(self):
        ui = BUILD / "test_ui"
        sources = [str(p) for p in sorted((REPO / "common").glob("*.c"))]
        subprocess.run(["cc", "-O1", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-variable",
                        "-I" + str(REPO / "common"), str(REPO / "tests" / "test_ui.c"), *sources,
                        "-o", str(ui), "-ldl"], check=True)
        r = subprocess.run([str(ui)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


def release(src, out, *extra):
    return subprocess.run([sys.executable, str(REPO / "tools" / "make_release.py"), str(src), str(out),
                           "https://github.com/hedgeg0d/nzeus-emulators/releases/download/v1.0",
                           "GPL-3.0", "A test app", *extra], capture_output=True, text=True)


class Release(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="nzeus-release-"))
        self.src = self.tmp / "src"
        write(self.src / "nzeus-app.txt", "name=nzeus-thing\nversion=1.0\ntype=player\nrun=bin/thing -iso {file}\n"
                                          "files=.cue\nsystem=psx\nlicense=gpl.txt\n")
        write(self.src / "bin" / "thing", "#!/bin/sh\n")
        write(self.src / "gpl.txt", "GPL\n")

    def test_a_good_release(self):
        r = release(self.src, self.tmp / "a", "nzeus-other retro-x")
        self.assertEqual(r.returncode, 0, r.stderr)
        r2 = release(self.src, self.tmp / "b")
        data = (self.tmp / "a" / "nzeus-thing-1.0.tar.gz").read_bytes()
        self.assertEqual(data, (self.tmp / "b" / "nzeus-thing-1.0.tar.gz").read_bytes(), "the same bytes every time")
        with tarfile.open(self.tmp / "a" / "nzeus-thing-1.0.tar.gz") as tar:
            members = {m.name: m for m in tar.getmembers()}
        self.assertEqual(sorted(members), ["bin/thing", "gpl.txt", "nzeus-app.txt"], "no folder around the files")
        self.assertEqual(members["bin/thing"].mode, 0o755)
        self.assertEqual(members["gpl.txt"].mode, 0o644)
        row = (self.tmp / "a" / "nzeus-apps.rows").read_text().rstrip("\n").split("\t")
        self.assertEqual(len(row), 10)
        self.assertEqual(row[0:3], ["nzeus-thing", "games", "1.0"])
        self.assertEqual(row[4], "https://github.com/hedgeg0d/nzeus-emulators/releases/download/v1.0/nzeus-thing-1.0.tar.gz")
        self.assertEqual(row[5], hashlib.sha256(data).hexdigest())
        self.assertEqual(row[9], "nzeus-other retro-x")
        self.assertEqual(len((self.tmp / "b" / "nzeus-apps.rows").read_text().rstrip("\n").split("\t")), 9)

    def test_refused(self):
        cases = {
            "a link": lambda: os.symlink("/etc/passwd", self.src / "evil"),
            "a game file": lambda: write(self.src / "Game.bin", "x"),
            "a BIOS file": lambda: write(self.src / "SCPH1001.BIN", "x"),
            "no program": lambda: (self.src / "bin" / "thing").unlink(),
            "no license": lambda: (self.src / "gpl.txt").unlink(),
            "a bad name": lambda: write(self.src / "nzeus-app.txt", "name=Bad_Name\nversion=1.0\nrun=bin/thing\nlicense=gpl.txt\n"),
            "a reserved name": lambda: write(self.src / "nzeus-app.txt", "name=saves\nversion=1.0\nrun=bin/thing\nlicense=gpl.txt\n"),
        }
        for what, spoil in cases.items():
            with self.subTest(what=what):
                self.setUp()
                spoil()
                r = release(self.src, self.tmp / "out")
                self.assertNotEqual(r.returncode, 0, what)
                self.assertFalse((self.tmp / "out" / "nzeus-thing-1.0.tar.gz").exists())


if __name__ == "__main__":
    unittest.main()
