#!/bin/bash
# Build Amiberry-Lite with the MPC changes and package it as a launcher folder.
# Run from the repository root in debian:bookworm on 64-bit ARM.   usage: ci/build.sh <output dir>
set -euo pipefail
UPSTREAM=https://github.com/BlitterStudio/amiberry-lite
COMMIT=691aa6608c8e5c47f6e3ebf98bd79fa5a3276fef
SDL_TAG=release-2.32.10
IMAGE_TAG=release-2.8.8
TTF_TAG=release-2.24.0
OUT=$(realpath -m "${1:-out}")
ROOT=$(pwd)
WORK=$(mktemp -d)
P="$WORK/prefix"
J=$(nproc)
step() { echo; echo "=== $*"; }
get() { git clone -q --depth 1 --branch "$2" "https://github.com/libsdl-org/$1" "$WORK/$1"; }
lib() {
	local n=$1; shift
	cmake -S "$WORK/$n" -B "$WORK/$n/b" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$P" -DCMAKE_INSTALL_LIBDIR=lib \
		-DCMAKE_PREFIX_PATH="$P" "$@" > "$WORK/$n.log" || { tail -30 "$WORK/$n.log"; exit 1; }
	cmake --build "$WORK/$n/b" -j "$J" > /dev/null
	cmake --install "$WORK/$n/b" > /dev/null
}

step "SDL2: KMSDRM, GLES and ALSA only, using the MPC's own GPU and sound libraries at run time"
get SDL "$SDL_TAG"
lib SDL -DSDL_X11=OFF -DSDL_WAYLAND=OFF -DSDL_VULKAN=OFF -DSDL_OPENGL=OFF -DSDL_OPENGLES=ON \
	-DSDL_KMSDRM=ON -DSDL_KMSDRM_SHARED=ON -DSDL_ALSA=ON -DSDL_ALSA_SHARED=ON -DSDL_LIBUDEV=ON \
	-DSDL_PULSEAUDIO=OFF -DSDL_PIPEWIRE=OFF -DSDL_JACK=OFF -DSDL_SNDIO=OFF -DSDL_DBUS=OFF -DSDL_IBUS=OFF \
	-DSDL_STATIC=OFF -DSDL_TEST=OFF
grep -E "SDL_KMSDRM|SDL_ALSA |OPENGLES" "$WORK/SDL.log" || true
get SDL_image "$IMAGE_TAG"
lib SDL_image -DSDL2IMAGE_SAMPLES=OFF -DSDL2IMAGE_TESTS=OFF -DSDL2IMAGE_BACKEND_STB=ON
get SDL_ttf "$TTF_TAG"
git -C "$WORK/SDL_ttf" submodule update -q --init --recursive --depth 1
lib SDL_ttf -DSDL2TTF_VENDORED=ON -DSDL2TTF_SAMPLES=OFF

step "Amiberry-Lite $COMMIT with the MPC changes"
S="$WORK/amiberry-lite"
git init -q "$S"
git -C "$S" fetch -q --depth 1 "$UPSTREAM" "$COMMIT"
git -C "$S" checkout -q FETCH_HEAD
git -C "$S" apply "$ROOT/patches/amiberry-lite-mpc.patch"
mkdir -p "$S/src/osdep/mpc"
cp "$ROOT"/src/mpc_platform.* "$S/src/osdep/mpc/"
F="-march=armv8.2-a -mtune=cortex-a76"
[ "$(uname -m)" = aarch64 ] || F=
cmake -S "$S" -B "$WORK/am" -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$P" -DMPC=ON \
	-DCMAKE_C_FLAGS="$F" -DCMAKE_CXX_FLAGS="$F" \
	-DUSE_LIBSERIALPORT=OFF -DUSE_LIBENET=OFF -DUSE_PORTMIDI=OFF -DUSE_MPG123=OFF -DUSE_LIBMPEG2=OFF -DUSE_ZSTD=OFF \
	> "$WORK/am.log" || { tail -40 "$WORK/am.log"; exit 1; }
grep -i alsa "$WORK/am.log"
cmake --build "$WORK/am" -j "$J" --target amiberry-lite > "$WORK/am-build.log" 2>&1 || { grep -A5 'error' "$WORK/am-build.log" | head -60; exit 1; }

step "helpers"
cc -O2 -Wall -o "$WORK/mpc-exit-button" mpc/mpc-exit-button.c -lasound
cc -O2 -Wall -o "$WORK/amiga-files" mpc/amiga-files.c
cc -O2 -Wall -I"$P/include/SDL2" -o "$WORK/mpc-message" mpc/mpc-message.c -L"$P/lib" -lSDL2 -lSDL2_ttf

step "package"
L="$OUT/Launchers/OctaMED"
rm -rf "$OUT"; mkdir -p "$L/bin" "$L/lib" "$L/data" "$OUT/OctaMED"
cp mpc/launcher/* "$L/"
cp "$WORK/am/amiberry-lite" "$WORK/mpc-exit-button" "$WORK/amiga-files" "$WORK/mpc-message" "$L/bin/"
strip "$L/bin/"*
chmod 755 "$L/run.sh" "$L/bin/"*
cp -r "$WORK/am/data/." "$L/data/"
rm -rf "$L/data/floppy_sounds"
cp README.md "$L/README.txt"
cp COPYING "$L/COPYING.txt"
cp mpc/PUT-FILES-HERE.txt "$OUT/OctaMED/"
{
	echo "OctaMEDMPC $(tr -d ' \r\n' < mpc/VERSION), commit $(git rev-parse HEAD 2>/dev/null || echo unknown)"
	echo "Source (GPLv3): https://github.com/${GITHUB_REPOSITORY:-djenzyme/OctaMEDMPC}"
	echo "Amiga emulator: Amiberry-Lite (GPLv3) $UPSTREAM commit $COMMIT, changed by patches/ and src/ in that repository"
	echo "SDL $SDL_TAG, SDL_image $IMAGE_TAG, SDL_ttf $TTF_TAG (zlib licence), with FreeType and HarfBuzz"
} > "$L/SOURCE.txt"
SYSTEM_LIBS='^(linux-vdso|ld-linux|libc|libm|libdl|libpthread|librt|libutil|libstdc\+\+|libgcc_s|libasound)\.'
export LD_LIBRARY_PATH="$P/lib"
for b in "$L/bin/"*; do ldd "$b"; done | awk '/not found/{print "MISSING",$1 > "/dev/stderr"; exit 1} /=> \//{print $3}' | sort -u | while read -r lib; do
	name=$(basename "$lib")
	echo "$name" | grep -Eq "$SYSTEM_LIBS" && continue
	cp -L "$lib" "$L/lib/$name"; echo "bundled $name"
done

mkdir -p "$OUT-aros"; cp "$S/roms/"aros-*.bin "$OUT-aros/"   # free ROM, for ci/smoke-test.sh only

step "checks"
[ "$(uname -m)" != aarch64 ] || file "$L/bin/amiberry-lite" | grep aarch64
for v in GLIBC:2.39 GLIBCXX:3.4.32; do
	new=$(for f in "$L/bin/"* "$L/lib/"*; do objdump -T "$f"; done | grep -o "${v%%:*}_[0-9.]*" | sort -uV | tail -1)
	echo "newest needed: $new (MPC has ${v##*:})"
	[ "$(printf '%s\n%s\n' "${new##*_}" "${v##*:}" | sort -V | tail -1)" = "${v##*:}" ] || { echo "too new"; exit 1; }
done
if find "$OUT" -iname '*.rom' -o -iname '*.adf' | grep .; then echo "ROM or disk image in the package"; exit 1; fi
du -sh "$L"
