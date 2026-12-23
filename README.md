# OctaMED for the Akai MPC Live III

Runs OctaMED v4 full screen on the MPC Live III (MPC 3.11 or later, 64-bit), inside an emulated Amiga 1200, with touch,
an on-screen Amiga keyboard, and the MPC's pads and buttons. Confirmed on an MPC Live III: picture, touch, pads,
buttons, sound, loading, saving and the disk menu. MIDI in OctaMED was repaired in v0.3 and has only been tested on a PC.

You need two files of your own. They are not included, here or in the releases:

- Kickstart 3.1 ROM for the Amiga 1200 (40.68, 512 KB, `.rom`)
- OctaMED v4 disk image (`.adf`)

## Install

1. Unzip the release to the top of the MPC's **SD card** (not a USB stick). It adds `Launchers/OctaMED/` and `OctaMED/`.
2. Copy your two files into the `OctaMED/` folder.
3. On the MPC: Preferences > Enhancements > Enable Enhancements. **Save your MPC project**: the launcher stops the MPC software.
4. Open the mode menu, go to the page after the last one, press OCTAMED.

The first start unpacks the disk into `OctaMED/`. Your songs and samples belong in `OctaMED/Songs` and `OctaMED/Samples`.
Inside OctaMED the folder is called `OctaMED:`.

**Quit:** hold STOP for 1 s, then press Quit. Save first. Holding STOP for 6 s forces it.

## Controls

| Touch | |
| --- | --- |
| Tap, drag | Left mouse button |
| Hold MPC SHIFT and touch | Right mouse button |
| Two-finger tap, or NOTES | On-screen keyboard |
| Two-finger drag | Up and down in the block |

| MPC control | OctaMED | With SHIFT |
| --- | --- | --- |
| Pads 1-16 | Notes from C upwards | |
| - / + | Octave down / up | |
| PLAY START | Play song | Play block |
| PLAY | Play block | Continue song |
| STOP | Stop (space bar) | |
| REC | Editing on / off | |
| Data wheel | Line up / down | Instrument |
| Data wheel press | Return | |
| < > (step) | Left / right | |
| << >> (bar) | Previous / next track | Previous / next block |
| Step 1-10 | FILES, PLAY, INSTR, BLOCK, EDIT, MISC, VOL, MIDI, TRANS, RANGE panel | |
| Step 11-15 | First line, 1/4, 1/2, 3/4, last line | |
| Step 16 | Highlight line | |
| LOAD | FILES panel | Disk menu |
| SAVE | FILES panel | |
| COPY, DELETE / ERASE | Copy track, delete note | |

On the on-screen keyboard Shift, Ctrl, Alt and Amiga stay down for the next key. Fn gives F1-F10, Help and the numeric
keypad (KP). OctaMED's yes/no questions at the top of the screen want Y or N.

**Disks:** put floppy disk images (`.adf`, `.adz`, `.dms`) in `OctaMED/Disks`. SHIFT + LOAD, or Disk on the on-screen keyboard,
lists them; tap one to put it in the drive, wait for "Disk ready", then choose `DF0:` in OctaMED's FILES panel. If the Amiga asks for a
disk by name, insert that one the same way. Saving to `DF0:` changes the image file.

**MIDI:** the Amiga's serial MIDI port is connected to the DIN ports and to USB MIDI devices, in and out. In OctaMED's MIDI panel:

- MIDI ACTIVE and INPUT on: OctaMED reads your keyboard as MIDI. READ: VOLUME records velocity as volume commands (0Cxx); notes you
  only try out are always played at full volume, that is how OctaMED v4 works.
- MIDI CH belongs to the instrument: NO MIDI plays its sample, 1-16 sends its notes to MIDI OUT instead.
- With MIDI ACTIVE off, a MIDI keyboard plays OctaMED's notes like the pads do.

**ProTracker mods with their own tempo play at the wrong speed** in OctaMED v4: it turns ProTracker's tempo command (F20 and higher)
into 09xx, which means something else. To correct a mod: PLAY panel, tap SPD so it reads BPM, set the right-hand number to 04 with the
arrows beside the short slider, and change every 09xx with xx of 20 or more to 0Fxx (for example 09A0 to 0FA0). Set the left-hand number
to the mod's tempo (125 if it doesn't start with a tempo command). Then save it as an OctaMED song.

Settings are at the top of `Launchers/OctaMED/run.sh`. Log files are on in v0.x: `Launchers/OctaMED/logs/`.

## How it works

`ci/build.sh` fetches [Amiberry-Lite](https://github.com/BlitterStudio/amiberry-lite) at a fixed commit, applies
`patches/amiberry-lite-mpc.patch`, and adds `src/mpc_platform.cpp`: picture (640x256 shown exactly 2x3, rotated), touch,
keyboard, pads, buttons and MIDI. `mpc/amiga-files.c` finds the ROM and unpacks the disk; `mpc/mpc-message.c` shows what
is missing; `mpc/mpc-exit-button.c` watches STOP; `ci/smoke-test.sh` starts the result on GitHub's ARM machine.

Two things that make OctaMED fail now and then elsewhere are dealt with:

- Started directly from a start-up script on a fast emulated Amiga, OctaMED often ends without a message. It is started with `run`.
- Amiberry-Lite maps the Amiga's memory over its own heap on some starts (fixed address, no check). It now starts again until the
  heap is out of the way. See `main()` and
  `alloc_AmigaMem()` in the patch.

To release: change `mpc/VERSION` and push to `main`.

## Licences

The emulator, the patch, `src/` and the helpers are GPL-3.0 or later (`COPYING`), because they are built on Amiberry-Lite and
the MilkyTracker port. `LICENSE` (MIT) applies to the build scripts and `mpc/launcher/`. OctaMED is copyright Teijo Kinnunen and
RBF Software; Kickstart is copyright its owners. Neither is distributed here.
