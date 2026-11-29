#!/usr/bin/env python3
"""Pack one staged app folder into an App Store release file (NZEUS Deck's
docs/GAMES-APPS.md) and print its row for nzeus-apps.tsv.

  make_release.py DIR OUT URL_BASE LICENSE SUMMARY [PARTS]

DIR holds the files exactly as they go into the archive (nzeus-app.txt first).
The file is NAME-VERSION.tar.gz in OUT, with no folder around the files, and
the same byte for byte every time (fixed dates and owners). URL_BASE is the
GitHub release it will be attached to
(https://github.com/OWNER/REPO/releases/download/TAG). The row goes to
OUT/nzeus-apps.rows (appended); PARTS (names split by spaces) is the optional
10th field: the packages the app's store page offers with it.

It refuses what the store would refuse, and what must never be shipped:
links or other special files, a missing program or license, a description
that is wrong, game or BIOS files, too big (64 MB packed, 256 MB unpacked).
"""
import gzip
import hashlib
import io
import os
import re
import sys
import tarfile

MAX_PACKED = 64 * 1024 * 1024
MAX_UNPACKED = 256 * 1024 * 1024
# game and BIOS files: never in a release
FORBIDDEN = re.compile(r"\.(bin|cue|iso|img|pbp|chd|ccd|mdf|nes|unf|unif|fds|sfc|smc|md|gen|smd|sms|gg|sg|gb|gbc|gba|zip|7z)$"
                       r"|(^|/)(scph|bios)[^/]*$", re.I)
NAME = re.compile(r"^[a-z0-9][a-z0-9+.-]*$")


def fail(msg):
    sys.exit(f"make_release: {msg}")


def manifest(path):
    keys = {}
    for line in open(path, encoding="utf-8"):
        line = line.rstrip("\r\n")
        if "=" in line:
            k, v = line.split("=", 1)
            keys.setdefault(k, v)
    return keys


def main():
    if len(sys.argv) not in (6, 7):
        sys.exit(__doc__)
    src, out, url_base, license_name, summary = sys.argv[1:6]
    parts = sys.argv[6] if len(sys.argv) == 7 else ""
    m = manifest(os.path.join(src, "nzeus-app.txt"))
    name, version, kind = m.get("name", ""), m.get("version", ""), m.get("type", "app")
    if not NAME.match(name) or name in ("cores", "saves", "roms", "bios"):
        fail(f"bad name {name!r}")
    if not re.match(r"^[A-Za-z0-9.+~-]+$", version):
        fail(f"bad version {version!r}")
    if kind not in ("hub", "player", "core", "app"):
        fail(f"bad type {kind!r}")
    if m.get("system") and not re.match(r"^[a-z0-9]+$", m["system"]):
        fail(f"bad system {m['system']!r}")
    prog = m.get("run", "").split(" ")[0]
    if kind != "core" and (not prog or not os.path.isfile(os.path.join(src, prog))):
        fail(f"{name}: the program {prog!r} is missing")
    if not m.get("license") or not os.path.isfile(os.path.join(src, m["license"])):
        fail(f"{name}: the license file is missing")
    if kind == "core" and not any(f.endswith("_libretro.so") for f in os.listdir(src)):
        fail(f"{name}: no *_libretro.so")

    files, total = [], 0
    for root, dirs, names in os.walk(src):
        dirs.sort()
        for n in sorted(names):
            path = os.path.join(root, n)
            rel = os.path.relpath(path, src)
            if os.path.islink(path) or not os.path.isfile(path):
                fail(f"{name}: {rel} is not a plain file")
            if FORBIDDEN.search(rel):
                fail(f"{name}: {rel} looks like a game or BIOS file")
            total += os.path.getsize(path)
            files.append(rel)
    if total > MAX_UNPACKED:
        fail(f"{name}: {total} bytes unpacked (more than 256 MB)")
    files.sort(key=lambda f: (f != "nzeus-app.txt", f))

    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.GNU_FORMAT) as tar:
        for rel in files:
            data = open(os.path.join(src, rel), "rb").read()
            info = tarfile.TarInfo(rel)
            info.size, info.mtime = len(data), 1795942800
            info.mode = 0o755 if rel == prog else 0o644   # (the store makes only the program runnable)
            info.uid = info.gid = 0
            info.uname = info.gname = "root"
            tar.addfile(info, io.BytesIO(data))
    packed = io.BytesIO()
    with gzip.GzipFile(fileobj=packed, mode="wb", mtime=0, compresslevel=9) as gz:
        gz.write(raw.getvalue())
    data = packed.getvalue()
    if len(data) > MAX_PACKED:
        fail(f"{name}: {len(data)} bytes packed (more than 64 MB)")
    os.makedirs(out, exist_ok=True)
    file = f"{name}-{version}.tar.gz"
    open(os.path.join(out, file), "wb").write(data)
    sha = hashlib.sha256(data).hexdigest()
    fields = [name, "games", version, str(len(data) // 1024 + 1), f"{url_base}/{file}", sha,
              "hedgeg0d", license_name, summary]
    if parts:
        fields.append(parts)
    with open(os.path.join(out, "nzeus-apps.rows"), "a", encoding="utf-8") as rows:
        rows.write("\t".join(fields) + "\n")
    with open(os.path.join(out, "SHA256SUMS"), "a", encoding="utf-8") as sums:
        sums.write(f"{sha}  {file}\n")
    print(f"{file}: {len(data)} bytes ({total} unpacked), sha256 {sha}")


if __name__ == "__main__":
    main()
