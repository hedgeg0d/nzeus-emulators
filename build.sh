#!/bin/bash
# build.sh - builds every App Store package of nzeus-emulators and packs them.
#
#   ./build.sh OUT TAG
#
# OUT gets NAME-VERSION.tar.gz for each package, SHA256SUMS and nzeus-apps.rows
# (the rows for NZEUS Deck's core/deck-modern/appstore/nzeus-apps.tsv). TAG is
# the GitHub release they will be attached to (github.com/hedgeg0d/nzeus-emulators,
# e.g. v1.0).
#
#   nzeus-emulators   the Games app (games list, settings, the libretro player)
#   nzeus-pcsx         PlayStation (PCSX4ALL, the nzeus-pcsx4all tree in PCSX4ALL)
#   retro-*           the libretro cores in cores/cores.txt, from pinned commits
#
# Needs clang + lld, GNU strip for mipsel, a Debian 12 mipsel sysroot (SYSROOT),
# git and the network (the cores' sources), python3, and GCC 12 for mipsel
# (GCC_CROSS, default mipsel-linux-gnu-gcc-12: Gwenesis and Snes9x 2005).
# nzeus-pcsx is built by its own Makefile: PS1_MAKE_ARGS are passed to it
# (default: its own default build), PS1_BIN takes an already built program.
set -euo pipefail
OUT=${1:?usage: build.sh OUT TAG}
TAG=${2:?usage: build.sh OUT TAG}
VERSION=${TAG#v}
HERE=$(cd "$(dirname "$0")" && pwd)
SYSROOT=${SYSROOT:-$HOME/.cache/nzeus-research/sysroot-bookworm-mipsel}
PCSX4ALL=${PCSX4ALL:-$HOME/Projects/nzeus-pcsx4all}
WORK=${WORK:-$HOME/.cache/nzeus-emulators-build}
URL=https://github.com/hedgeg0d/nzeus-emulators/releases/download/$TAG
GCC=$(ls -d "$SYSROOT"/usr/lib/gcc/mipsel-linux-gnu/* | head -n 1)
GCC_CROSS=${GCC_CROSS:-mipsel-linux-gnu-gcc-12}     # (Gwenesis: GCC 12 with its profile)
# MIPS32r2 (the console's 74Kc), little-endian, hard float; Debian 12's own libraries
TARGET="--target=mipsel-linux-gnu --sysroot=$SYSROOT -fuse-ld=lld -B$GCC -L$GCC -I$SYSROOT/usr/include/mipsel-linux-gnu -march=mips32r2 -mfp32"
STAGE=$WORK/stage
rm -rf "$STAGE" "$OUT"
mkdir -p "$STAGE" "$OUT" "$WORK/src"

# Debian's mipsel C library objects have no .note.GNU-stack: lld links them
# with -z execstack, and the flag is cleared again afterwards
finish() { python3 "$HERE/tools/fix-gnu-stack.py" "$1" > /dev/null; llvm-strip --strip-unneeded "$1"; }

# ---- the Games app
H=$STAGE/nzeus-emulators
mkdir -p "$H"
clang $TARGET -mdsp -mdspr2 -O2 -Wall -Wextra -I"$HERE/common" "$HERE"/hub/*.c "$HERE"/common/*.c \
    -o "$H/nzeus-emulators" -ldl -Wl,-z,execstack
finish "$H/nzeus-emulators"
cp "$HERE/hub/nzeus-app.txt" "$HERE/hub/README.txt" "$H/"
sed -i "s/^version=.*/version=$VERSION/" "$H/nzeus-app.txt"
cp "$HERE/LICENSE" "$H/LICENSE.txt"
cp "$HERE/licenses/Montserrat-OFL-1.1.txt" "$HERE/licenses/libretro-h-MIT.txt" "$H/"

# ---- the cores (the compiler wrapper: shared objects need -fPIC; 64-bit
# division comes from libgcc_s, the static libgcc's is not PIC)
CC_WRAP=$WORK/cc; CXX_WRAP=$WORK/cxx
printf '#!/bin/sh\nexec clang %s -O2 -fPIC "$@" -Wl,-z,execstack -lgcc_s\n' "$TARGET" > "$CC_WRAP"
printf '#!/bin/sh\nexec clang++ %s -I%s/usr/include/c++/12 -I%s/usr/include/mipsel-linux-gnu/c++/12 -O2 -fPIC "$@" -Wl,-z,execstack -lgcc_s\n' \
    "$TARGET" "$SYSROOT" "$SYSROOT" > "$CXX_WRAP"
chmod +x "$CC_WRAP" "$CXX_WRAP"
PARTS=nzeus-pcsx
rm -f "$WORK/parts"
grep -v '^#' "$HERE/cores/cores.txt" | while IFS='|' read -r name title system files repo commit args lib lic licname summary; do
    s=$WORK/src/$name
    test -d "$s/.git" || git clone -q "$repo" "$s"
    git -C "$s" cat-file -e "$commit^{commit}" 2>/dev/null || git -C "$s" fetch -q origin "$commit"   # (a commit no branch holds)
    git -C "$s" checkout -q --force "$commit"
    git -C "$s" clean -fdxq
    d=$STAGE/$name
    mkdir -p "$d"
    if test "$args" = gwenesis; then
        # Gwenesis is not a libretro core by itself: cores/gwenesis/ wraps it. Its
        # VDP picks the RGB565 line output with the Game & Watch macro; the two
        # conditions are replaced by "#if 1" in a copy of that file. Built with
        # GCC 12 for the 74Kc, -O3 and the profile in cores/gwenesis/pgo.tar.gz (taken
        # while playing on the console): GCC finds each object's profile under
        # the profile folder + the object's own path.
        g=$s/src; o=$WORK/gwenesis-obj; prof=$WORK/gwenesis-pgo
        # no floating point at run time (Turbo mode runs without the FPU: every float
        # instruction would trap): PSG clock in 16.16, YM2612 tables made on a PC.
        # The edits keep every function's line and block layout, so the profile still fits.
        patch -s -d "$s" -p1 < "$HERE/cores/gwenesis/no-float.patch"
        # the YM2612 tables as 16-bit (they were 32-bit: 26 KB + 4 KB, the data cache is 32 KB): 4-5% faster
        patch -s -d "$s" -p1 < "$HERE/cores/gwenesis/speed.patch"
        rm -rf "$o" "$prof"; mkdir -p "$o" "$prof$o"
        tar -xzf "$HERE/cores/gwenesis/pgo.tar.gz" -C "$prof$o/"
        for n in 1030 1086; do sed -n "${n}p" "$g/vdp/gwenesis_vdp_gfx.c" | grep -q GNW_TARGET_MARIO || { echo "gwenesis changed: line $n"; exit 1; }; done
        sed '1030s/.*/#if 1/;1086s/.*/#if 1/' "$g/vdp/gwenesis_vdp_gfx.c" > "$o/gwenesis_vdp_gfx_rgb565.c"
        for c in "$g"/bus/*.c "$g"/io/*.c "$g"/savestate/*.c "$g"/sound/*.c "$g"/vdp/gwenesis_vdp_mem.c "$g"/cpus/M68K/m68kcpu.c \
                 "$g"/cpus/Z80/Z80.c "$o/gwenesis_vdp_gfx_rgb565.c" "$HERE/cores/gwenesis/gwenesis_libretro.c" \
                 "$HERE/cores/gwenesis/ym2612_tables.c"; do
            # ym2612.c: init_tables() was rewritten (cold, runs once), its profile is dropped
            mismatch=-Werror=coverage-mismatch; test "$(basename "$c")" = ym2612.c && mismatch=-Wno-error=coverage-mismatch
            "$GCC_CROSS" --sysroot="$SYSROOT" -B"$GCC/" -I"$SYSROOT/usr/include/mipsel-linux-gnu" -O3 -march=74kc -mtune=74kc -mno-dsp -mno-dspr2 -mfp32 -fPIC -ffunction-sections -fdata-sections \
                -fprofile-use="$prof" -fprofile-correction -Werror=missing-profile $mismatch -w \
                -I"$HERE/common" -I"$g"/bus -I"$g"/io -I"$g"/savestate -I"$g"/sound -I"$g"/vdp -I"$g"/cpus/M68K -I"$g"/cpus/Z80 \
                -c "$c" -o "$o/$(basename "${c%.c}").o"
        done
        "$GCC_CROSS" --sysroot="$SYSROOT" -B"$GCC/" -shared -Wl,-z,execstack -Wl,--gc-sections "$o"/*.o -lm -o "$d/$lib"
    elif test "$name" = retro-gpsp; then
        # MIPS needs cacheflush after writing JIT code; Debian's libgcc
        # __clear_cache is a no-op. PIC selects the shared-library ABI in
        # gpSP's MIPS assembly and code generator.
        patch -s -d "$s" -p1 < "$HERE/cores/gpsp/mips-cacheflush.patch"
        cc_gpsp=$WORK/cc-gpsp
        printf '#!/bin/sh\nexec %q -DPIC "$@"\n' "$CC_WRAP" > "$cc_gpsp"
        chmod +x "$cc_gpsp"
        # shellcheck disable=SC2086
        make -s -C "$s" -j"$(nproc)" $args CC="$cc_gpsp" CXX="$CXX_WRAP" > "$WORK/$name.log" 2>&1 || { tail -20 "$WORK/$name.log"; exit 1; }
        cp "$s/$lib" "$d/"
    elif test "$name" = retro-snes9x2005; then
        # The profile was collected on the console with Aladdin, Donkey Kong
        # Country 3 and Super Mario RPG. GCC encodes the absolute object path
        # in profile filenames, so reconstruct it for this build's source tree.
        prof=$WORK/snes9x2005-pgo; profile_files=$WORK/snes9x2005-profile-files
        rm -rf "$prof" "$profile_files"; mkdir -p "$prof" "$profile_files"
        tar -xzf "$HERE/cores/snes9x2005/pgo.tar.gz" -C "$profile_files"
        source_dir=$(cd "$s" && pwd -P)
        prefix=$(printf '%s' "$source_dir" | tr / '#')
        while IFS= read -r -d '' profile; do
            rel=${profile#"$profile_files/"}
            encoded=$(printf '%s' "$rel" | tr / '#')
            cp "$profile" "$prof/$prefix#$encoded"
        done < <(find "$profile_files" -name '*.gcda' -print0)
        # Put these flags after the upstream Makefile's -O2.
        cc_snes=$WORK/cc-snes9x2005
        printf '#!/bin/sh\nexec %q --sysroot=%q "$@" -O3 -march=74kc -mtune=74kc -mno-dsp -mno-dspr2 -mfp32 -fPIC -fprofile-use=%q -fprofile-correction -Werror=missing-profile -Werror=coverage-mismatch\n' \
            "$GCC_CROSS" "$SYSROOT" "$prof" > "$cc_snes"
        chmod +x "$cc_snes"
        make -s -C "$s" -j"$(nproc)" $args CC="$cc_snes" > "$WORK/$name.log" 2>&1 || { tail -20 "$WORK/$name.log"; exit 1; }
        cp "$s/$lib" "$d/"
    else
        # shellcheck disable=SC2086
        make -s -C "$s" -j"$(nproc)" $args CC="$CC_WRAP" CXX="$CXX_WRAP" > "$WORK/$name.log" 2>&1 || { tail -20 "$WORK/$name.log"; exit 1; }
        cp "$s/$lib" "$d/"
    fi
    finish "$d/$lib"
    cp "$s/$lic" "$d/LICENSE.txt"
    printf 'name=%s\nversion=%s\ntitle=%s\ntype=core\nfiles=%s\nsystem=%s\nlicense=LICENSE.txt\n' \
        "$name" "$VERSION" "$title" "$files" "$system" > "$d/nzeus-app.txt"
    cat "$HERE/cores/platforms/$name.txt" >> "$d/nzeus-app.txt"
    sed -e "s|@TITLE@|$title|g" -e "s|@SYSTEM@|$system|g" -e "s|@FILES@|$files|g" -e "s|@REPO@|$repo|g" \
        -e "s|@COMMIT@|$(git -C "$s" rev-parse HEAD)|g" -e "s|@LICENSE@|$licname|g" "$HERE/cores/README.txt.in" > "$d/README.txt"
    python3 "$HERE/tools/make_release.py" "$d" "$OUT" "$URL" "$licname" "$summary"
    echo "$name" >> "$WORK/parts"
done

# ---- PlayStation: nzeus-pcsx from the nzeus-pcsx4all tree
P=$STAGE/nzeus-pcsx
mkdir -p "$P"
if test -n "${PS1_BIN:-}"; then
    cp "$PS1_BIN" "$P/nzeus-pcsx"
else
    # shellcheck disable=SC2086
    make -C "$PCSX4ALL/nzeus" -j"$(nproc)" NZEUS_EMULATORS="$HERE" OUT="$WORK/ps1" ${PS1_MAKE_ARGS:-}
    cp "$WORK/ps1/nzeus-ps1" "$P/nzeus-pcsx"
fi
"${CROSS_STRIP:-mipsel-linux-gnu-strip}" --strip-unneeded "$P/nzeus-pcsx"   # (GNU strip: llvm-strip refuses this static GCC program)
cp "$HERE/players/nzeus-pcsx/nzeus-app.txt" "$HERE/players/nzeus-pcsx/README.txt" "$P/"
sed -i "s/^version=.*/version=$VERSION/" "$P/nzeus-app.txt"
cp "$PCSX4ALL/gpl.txt" "$P/gpl.txt"
python3 "$HERE/tools/make_release.py" "$P" "$OUT" "$URL" "GPL-3.0" "PlayStation for Retro Games (PCSX4ALL)"

# ---- the Games app last: its row names the others as its parts
python3 "$HERE/tools/make_release.py" "$H" "$OUT" "$URL" "GPL-3.0" \
    "Retro Games: your own console games, with the emulators below" "$PARTS $(tr '\n' ' ' < "$WORK/parts" | sed 's/ $//')"
rm -f "$WORK/parts"
# (the Games app's row first, then the players: the store lists them in the file's order)
{ grep '^nzeus-emulators	' "$OUT/nzeus-apps.rows"; grep '^nzeus-pcsx	' "$OUT/nzeus-apps.rows"
  grep -v '^nzeus-emulators	\|^nzeus-pcsx	' "$OUT/nzeus-apps.rows"; } > "$OUT/rows.tmp"
mv "$OUT/rows.tmp" "$OUT/nzeus-apps.rows"
echo "done: $OUT"
