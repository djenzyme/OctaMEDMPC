#!/bin/bash
# Starts the packaged launcher with a pretend SD card, no screen and no Amiga files: once without a ROM (message
# screen), then the emulator itself with its built-in free AROS ROM, 20 times.   usage: ci/smoke-test.sh <package dir> <folder with aros-*.bin>
set -uo pipefail
PKG=$(realpath "$1")
AROS=$(realpath "$2")
W=$(mktemp -d)
mkdir "$W/fake" "$W/shots" "$W/home" "$W/disk"
printf '#!/bin/sh\necho "systemctl $*" >> %s/systemctl.log\n' "$W" > "$W/fake/systemctl"; chmod +x "$W/fake/systemctl"
cp -r "$PKG" "$W/card"
mkdir -p "$W/home/Amiberry-Lite/roms"; cp "$AROS"/aros-*.bin "$W/home/Amiberry-Lite/roms/"
L="$W/card/Launchers/OctaMED"
grep -q '^LOGS=0' "$L/run.sh" || { echo "FAIL: log files should be off in a release"; exit 1; }
sed -i 's/^LOGS=0/LOGS=1/' "$L/run.sh"   # only in this copy: the test reads them
export PATH="$W/fake:$PATH" SDL_VIDEODRIVER=offscreen SDL_RENDER_DRIVER=software SDL_AUDIODRIVER=dummy
AZ0X_SCRIPT_SRCDIR="$L" timeout -k 2 40 sh "$L/run.sh"
cat "$L/logs/launch.txt"
grep -q "PROBLEM: Kickstart ROM needed" "$L/logs/launch.txt" || { echo "FAIL: no message"; exit 1; }
[ "$(cat "$W/systemctl.log")" = "$(printf 'systemctl stop acvs\nsystemctl start acvs')" ] || { echo "FAIL: MPC software not restarted"; exit 1; }
[ -e /tmp/octamed.lock ] && { echo "FAIL: lock left behind"; exit 1; }

printf '4000 shot aros\n4300 quit\n' > "$W/steps"
cat > "$W/t.uae" <<EOF
kickstart_rom_file=:AROS
chipset=aga
chipset_compatible=A1200
cpu_model=68020
cpu_speed=max
chipmem_size=4
fastmem_size=8
nr_floppies=0
sound_output=exact
sound_frequency=44100
gfx_resolution=hires
gfx_linemode=none
gfx_fullscreen_amiga=fullwindow
absolute_mouse=mousehack
use_gui=no
filesystem2=rw,DH0:T:$W/disk,10
EOF
export LD_LIBRARY_PATH="$L/lib" HOME="$W/home" AMIBERRY_DATA_DIR="$L/data/" MPC_FONT="$L/data/AmigaTopaz.ttf" MPC_TEST="$W/steps" MPC_SHOTS="$W/shots" MPC_ROTATION=270
for i in $(seq 20); do
	rm -f "$W/shots/"*
	timeout -k 2 40 "$L/bin/amiberry-lite" --log -G -f "$W/t.uae" > "$W/log" 2>&1
	r=$?
	echo "run $i: status $r, picture $(ls "$W/shots" | tr '\n' ' ')"
	if [ $r != 0 ] || [ ! -s "$W/shots/aros.bmp" ]; then tail -40 "$W/log"; exit 1; fi
done
grep 'MPC:' "$W/log"
[ -n "${SMOKE_KEEP:-}" ] && cp "$W/shots/aros.bmp" "$SMOKE_KEEP"
echo "smoke test passed"
