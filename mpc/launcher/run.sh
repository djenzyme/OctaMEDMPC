#!/bin/sh
# OctaMED launcher for the MPC Live III (MPC 3.11+, Launchers enhancement on).
# Stops the MPC software, starts an emulated Amiga 1200 with OctaMED, and brings the MPC software back
# when it closes. SAVE YOUR MPC PROJECT FIRST: stopping the MPC software discards unsaved changes.
#
# Quit: hold STOP for 1 s and press "Quit" (hold 6 s to force it).
#
# On the SD card:
#   Launchers/OctaMED/   this folder
#   OctaMED/             the Amiga's drive. Put your Kickstart 3.1 (A1200) ROM and your OctaMED v4 disk
#                        image (.adf) here; the disk is unpacked on the first start. Songs/, Samples/ and
#                        Disks/ (floppy disk images, see SHIFT + LOAD) too.

# ---- settings -----------------------------------------------------------------------------------
ROTATION=270        # 270 = landscape the right way up on the MPC Live III
PAD_MIDI=0          # 1 = with MIDI on in OctaMED, pads send MIDI notes with velocity; 0 = always the
                    # Amiga keyboard's note keys
SOUND_BUFFER=4096   # smaller = quicker response, larger = safer (1024 to 16384)
SEPARATION=7        # stereo: 10 = hard left/right like a real Amiga, 0 = mono
EXIT_NOTE=0x51      # STOP button
EXIT_HOLD_MS=1000
LOGS=0              # 1 = write logs/ in this folder (troubleshooting); 0 = no logs, to spare the SD card
# -------------------------------------------------------------------------------------------------

D="${AZ0X_SCRIPT_SRCDIR:-$(cd "$(dirname "$0")" && pwd)}"
CARD="$(dirname "$(dirname "$D")")"
A="$CARD/OctaMED"
T=/tmp/octamed
LOCK=/tmp/octamed.lock

mkdir "$LOCK" 2>/dev/null || exit 0
if [ "$LOGS" = 1 ] && mkdir -p "$D/logs" 2>/dev/null; then
	LOG="$D/logs/launch.txt"; APPLOG="$D/logs/amiga.txt"
	: > "$LOG"
else
	LOG=/dev/null; APPLOG=/dev/null
fi
exec >> "$LOG" 2>&1
echo "OctaMED launch $(date)"

STOPPED=0
PID=
finish() {
	trap - EXIT
	[ -n "$PID" ] && kill -9 "$PID" 2>/dev/null   # only when this script is stopped early
	cd /
	rm -rf "$T"
	sync
	if [ "$STOPPED" = 1 ]; then echo "restarting MPC software"; systemctl start acvs; fi
	rmdir "$LOCK"
}
trap finish EXIT
trap 'exit 1' INT TERM HUP

# the card is mounted noexec: run from RAM
rm -rf "$T"
mkdir -p "$T/home" "$T/boot/s" "$T/conf" "$A/Songs" "$A/Samples" "$A/Disks"
cp -r "$D/bin" "$D/lib" "$D/data" "$T/" || { echo "copy to /tmp failed"; exit 1; }
chmod 755 "$T/bin/"*

export LD_LIBRARY_PATH="$T/lib" HOME="$T/home"
export SDL_VIDEODRIVER="${SDL_VIDEODRIVER:-kmsdrm}" SDL_AUDIODRIVER="${SDL_AUDIODRIVER:-alsa}" AUDIODEV=plughw:0,0

stop_mpc() {
	sync
	STOPPED=1
	systemctl stop acvs
	sleep 1
}
problem() {
	echo "PROBLEM: $*"
	stop_mpc
	"$T/bin/mpc-message" "$T/data/AmigaTopaz.ttf" "$ROTATION" "$@" "" "Touch the screen to go back to the MPC."
	exit 1
}

ROM=$("$T/bin/amiga-files" rom "$A")
echo "ROM: $ROM"
[ -n "$ROM" ] || problem "Kickstart ROM needed" \
	"Copy your Kickstart 3.1 ROM for the A1200 (512 KB, name ending in .rom)" \
	"to the OctaMED folder at the top of the SD card."

if [ ! -f "$A/OctaMED" ]; then
	ADF=$("$T/bin/amiga-files" disk "$A")
	echo "first start, disk: $ADF"
	[ -n "$ADF" ] || problem "OctaMED disk needed" \
		"Copy your OctaMED v4 disk image (name ending in .adf)" \
		"to the OctaMED folder at the top of the SD card."
	"$T/bin/amiga-files" extract "$ADF" "$A" || problem "Could not unpack OctaMED" \
		"The disk image may be damaged, or the SD card full or write protected."
fi

# The Amiga starts from a small drive in RAM; OctaMED's libraries go there because the disk has no Assign command.
for d in c libs devs s Devs Libs S; do
	if [ -d "$A/$d" ]; then
		l=$(echo "$d" | tr 'A-Z' 'a-z'); mkdir -p "$T/boot/$l"; cp -r "$A/$d/." "$T/boot/$l/"
	fi
done
rm -f "$T/boot/s/"[Ss]tartup-[Ss]equence
# "run" matters: started directly, OctaMED fails without a message about every third time
cat > "$T/boot/s/Startup-Sequence" <<'EOF'
stack 32000
cd OctaMED:
run >NIL: OctaMED
echo "*NOctaMED has closed.*N*NHold STOP on the MPC to go back, or type:  run OctaMED*N"
EOF

cat > "$T/conf/octamed.uae" <<EOF
config_description=OctaMED on the MPC
kickstart_rom_file=$ROM
chipset=aga
chipset_compatible=A1200
cpu_model=68020
cpu_speed=max
cpu_compatible=false
cycle_exact=false
chipmem_size=4
fastmem_size=8
nr_floppies=1
floppy0type=0
floppy_speed=0
floppy1type=-1
ntsc=false
sound_output=exact
sound_channels=stereo
sound_frequency=44100
sound_max_buff=$SOUND_BUFFER
sound_stereo_separation=$SEPARATION
gfx_resolution=hires
gfx_linemode=none
gfx_center_horizontal=none
gfx_center_vertical=none
gfx_fullscreen_amiga=fullwindow
gfx_fullscreen_picasso=fullwindow
show_leds=false
absolute_mouse=mousehack
amiberry.midiout_device_name=MPC
amiberry.midiin_device_name=MPC
use_gui=no
filesys_max_size=1000000
filesystem2=rw,DH0:MPC:$T/boot,10
filesystem2=rw,DH1:OctaMED:$A,-128
EOF

export AMIBERRY_DATA_DIR="$T/data/" MPC_FONT="$T/data/AmigaTopaz.ttf"
export MPC_ROTATION="$ROTATION" MPC_PAD_MIDI="$PAD_MIDI" MPC_DISKS="$A/Disks" MPC_DISKS2="$A"
stop_mpc
cd "$T"
if [ "$LOGS" = 1 ]; then L=--log; else L=; fi
"$T/bin/amiberry-lite" $L -G -f "$T/conf/octamed.uae" > "$APPLOG" 2>&1 &
PID=$!
echo "pid $PID"
"$T/bin/mpc-exit-button" "$PID" "$EXIT_NOTE" "$EXIT_HOLD_MS" "$LOG" /dev/input/event2 &
wait "$PID"
echo "OctaMED ended, status $?"
PID=
