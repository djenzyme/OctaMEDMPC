/*
 * Akai MPC Live III support for Amiberry-Lite (built with -DMPC=ON).
 *
 * - The standard 640x256 PAL screen fills the MPC's landscape picture (exactly 2x3 pixels), rotated
 *   on the GPU for the portrait panel. With the on-screen keyboard open it is exactly 2x2.
 * - Touch = Amiga mouse (absolute). MPC SHIFT held = right button. Two-finger drag = cursor up/down,
 *   two-finger tap = on-screen Amiga keyboard.
 * - MPC pads play notes, buttons send OctaMED's keyboard shortcuts (ALSA sequencer).
 * - The Amiga's serial port at MIDI speed is connected to the MPC's MIDI ports.
 *
 * Based on the MilkyTracker port (djenzyme/MilkyTrackerMPC). GPLv3 or later.
 */
#pragma once
#include <SDL.h>

namespace mpc
{
	// called instead of the normal picture drawing; surface pixels are already in "amiga"
	void present(SDL_Window* window, SDL_Renderer* renderer, SDL_Texture* amiga, int width, int height);
	// true = event used up
	bool handle_event(const SDL_Event& event);
	void tick();
	void start();
	void stop();
}

// inputdevice.cpp: absolute pointer position in picture-buffer pixels
void mpc_set_pointer(int x, int y, unsigned int buttons);
