/*
 * Akai MPC Live III support for Amiberry-Lite. See mpc_platform.h.
 *
 * Settings (environment, set by the launcher's run.sh):
 *   MPC_ROTATION    0, 90 or 270 (default 270 when the screen is taller than wide, else 0)
 *   MPC_CROP        x,y,w,h of the Amiga screen in the picture buffer (default 72,17,640,256)
 *   MPC_PAD_MIDI    1 = pads go to OctaMED as MIDI notes (with velocity) while its MIDI is on
 *   MPC_DISKS       folder with floppy disk images; MPC_DISKS2: another one
 *   MPC_FONT        TTF font for the on-screen keyboard
 *   MPC_SHOTS       debug: directory for BMP files of what the user sees
 *   MPC_TEST        debug: file with timed test steps (see runTest)
 */
#include "sysconfig.h"
#include "sysdeps.h"
#ifdef MPC
#include "options.h"
#include "inputdevice.h"
#include "keyboard.h"
#include "uae.h"
#include "disk.h"
#include "gui.h"
#include "../midi.h"
#include "mpc_platform.h"

#include <SDL_ttf.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#ifdef MPC_HAVE_ALSA
#include <alsa/asoundlib.h>
#include <poll.h>
#include <thread>
#endif

namespace mpc
{

static int envInt(const char* name, int def)
{
	const char* v = getenv(name);
	return v && *v ? atoi(v) : def;
}

// ------------------------------------------------------------------------------------------------
// Amiga keys and mouse, sent in order with a little time between steps where the Amiga needs it:
// the pointer position is picked up once per frame, a button at once.
// ------------------------------------------------------------------------------------------------

struct Step { enum Kind { KEY, POINTER, BUTTON } kind; int a, b; int wait; };	// wait = ms after the step before
static std::deque<Step> steps;
static Uint32 lastStep = 0;
static unsigned int buttonBits = 0;
static int pointerX = 0, pointerY = 0;

static void runSteps()
{
	const Uint32 now = SDL_GetTicks();
	while (!steps.empty() && now - lastStep >= static_cast<Uint32>(steps.front().wait))
	{
		const Step s = steps.front();
		steps.pop_front();
		switch (s.kind)
		{
		case Step::KEY:
			inputdevice_do_keyboard(s.a, s.b);
			break;
		case Step::POINTER:
			pointerX = s.a;
			pointerY = s.b;
			mpc_set_pointer(pointerX, pointerY, buttonBits);
			break;
		case Step::BUTTON:
			buttonBits = s.b ? buttonBits | (1u << s.a) : buttonBits & ~(1u << s.a);
			send_input_event(s.a ? INPUTEVENT_JOY1_2ND_BUTTON : INPUTEVENT_JOY1_FIRE_BUTTON, s.b, 1, 0);
			mpc_set_pointer(pointerX, pointerY, buttonBits);
			break;
		}
		lastStep = now;
	}
}

static void key(int code, bool down) { steps.push_back({ Step::KEY, code, down, 0 }); }

enum Mods { SHIFT = 1, CTRL = 2, ALT = 4, AMIGA = 8 };

static void modKeys(int mods, bool down)
{
	if (mods & SHIFT) key(AK_LSH, down);
	if (mods & CTRL) key(AK_CTRL, down);
	if (mods & ALT) key(AK_LALT, down);
	if (mods & AMIGA) key(AK_RAMI, down);
}

static void tapKey(int code, int mods = 0)
{
	modKeys(mods, true);
	key(code, true);
	key(code, false);
	modKeys(mods, false);
}

static void movePointer(int x, int y)
{
	if (!steps.empty() && steps.back().kind == Step::POINTER)
	{
		steps.back().a = x;
		steps.back().b = y;
	}
	else
		steps.push_back({ Step::POINTER, x, y, 0 });
}

static const int BUTTON_GAP = 50;	// ms: more than two PAL frames
static void button(int b, bool down) { steps.push_back({ Step::BUTTON, b, down, BUTTON_GAP }); }

// ------------------------------------------------------------------------------------------------
// Picture
// ------------------------------------------------------------------------------------------------

static SDL_Renderer* renderer = nullptr;
static SDL_Texture* landscape = nullptr;
static int PW = 0, PH = 0, LW = 0, LH = 0, rotation = 0;
static SDL_Rect crop = { 72, 17, 640, 256 };
static SDL_Rect screenRect = { 0, 0, 0, 0 };	// where the Amiga screen is, landscape pixels
static int KH = 0;								// keyboard height
static bool keyboardVisible = false, keyboardDirty = true;
static SDL_Texture* keyboardTexture = nullptr;
static bool quitDialog = false;
static std::string message;
static Uint32 messageUntil = 0;
static SDL_Rect quitYes, quitNo;

static std::map<int, TTF_Font*> fonts;
static void drawText(const std::string& text, int cx, int cy, int size, SDL_Color c)
{
	if (text.empty())
		return;
	if (!TTF_WasInit())
		TTF_Init();
	if (!fonts.count(size))
	{
		const char* f = getenv("MPC_FONT");
		fonts[size] = TTF_OpenFont(f ? f : "data/AmigaTopaz.ttf", size);
		if (!fonts[size])
			fprintf(stderr, "MPC: no font: %s\n", TTF_GetError());
	}
	if (!fonts[size])
		return;
	SDL_Surface* s = TTF_RenderUTF8_Blended(fonts[size], text.c_str(), c);
	if (!s)
		return;
	SDL_Texture* t = SDL_CreateTextureFromSurface(renderer, s);
	const SDL_Rect r = { cx - s->w / 2, cy - s->h / 2, s->w, s->h };
	SDL_FreeSurface(s);
	SDL_RenderCopy(renderer, t, nullptr, &r);
	SDL_DestroyTexture(t);
}

static void fill(const SDL_Rect& r, int R, int G, int B, int A = 255)
{
	SDL_SetRenderDrawColor(renderer, R, G, B, A);
	SDL_RenderFillRect(renderer, &r);
}

static void drawKeyboard();

// ------------------------------------------------------------------------------------------------
// Disk menu: what is in the Amiga's floppy drive DF0:
// ------------------------------------------------------------------------------------------------

struct Disk { std::string name, path; };
static std::vector<Disk> disks;
static bool diskMenu = false;
static size_t diskPage = 0;
static const size_t DISK_ROWS = 8;
static SDL_Rect diskBox, diskRow[DISK_ROWS], diskButton[4];	// Eject, Previous, Next, Close

static void openDiskMenu()
{
	disks.clear();
	for (const char* var : { "MPC_DISKS", "MPC_DISKS2" })
	{
		const char* folder = getenv(var);
		DIR* d = folder ? opendir(folder) : nullptr;
		while (const dirent* e = d ? readdir(d) : nullptr)
		{
			const std::string n = e->d_name;
			const char* ext = strrchr(e->d_name, '.');
			if (n[0] != '.' && ext && (!strcasecmp(ext, ".adf") || !strcasecmp(ext, ".adz") || !strcasecmp(ext, ".dms")))
				disks.push_back({ n.substr(0, n.size() - 4), std::string(folder) + "/" + n });
		}
		if (d)
			closedir(d);
	}
	std::sort(disks.begin(), disks.end(), [](const Disk& a, const Disk& b) { return strcasecmp(a.name.c_str(), b.name.c_str()) < 0; });
	const std::string in = currprefs.floppyslots[0].df;
	diskPage = 0;
	for (size_t i = 0; i < disks.size(); i++)
		if (disks[i].path == in)
			diskPage = i / DISK_ROWS;
	diskMenu = true;
}

static void drawDiskMenu()
{
	const SDL_Color white = { 255, 255, 255, 255 }, black = { 16, 16, 16, 255 };
	const std::string in = currprefs.floppyslots[0].df;
	diskBox = { LW / 2 - 480, LH / 2 - 350, 960, 700 };
	fill({ 0, 0, LW, LH }, 0, 0, 0, 150);
	fill({ diskBox.x - 4, diskBox.y - 4, diskBox.w + 8, diskBox.h + 8 }, 0xF0, 0xB0, 0x40);
	fill(diskBox, 0x20, 0x28, 0x38);
	drawText("Disk in DF0:", LW / 2, diskBox.y + 40, 32, white);
	if (disks.empty())
	{
		drawText("No disks found.", LW / 2, diskBox.y + 280, 32, white);
		drawText("Copy .adf files to OctaMED/Disks on the SD card.", LW / 2, diskBox.y + 330, 24, white);
	}
	for (size_t i = 0; i < DISK_ROWS; i++)
	{
		diskRow[i] = {};
		const size_t n = diskPage * DISK_ROWS + i;
		if (n >= disks.size())
			continue;
		diskRow[i] = { diskBox.x + 30, diskBox.y + 80 + static_cast<int>(i) * 64, diskBox.w - 60, 58 };
		const bool on = disks[n].path == in;
		on ? fill(diskRow[i], 0xF0, 0xB0, 0x40) : fill(diskRow[i], 0x34, 0x40, 0x58);
		std::string t = disks[n].name;
		if (t.size() > 68)	// cut whole UTF-8 characters
		{
			size_t cut = 66;
			while (cut && (t[cut] & 0xC0) == 0x80)
				cut--;
			t = t.substr(0, cut) + "..";
		}
		drawText(t, LW / 2, diskRow[i].y + 29, 24, on ? black : white);
	}
	static const char* labels[4] = { "Eject", "Previous", "Next", "Close" };
	for (int i = 0; i < 4; i++)
	{
		const bool use = i == 0 ? !in.empty() : i == 1 ? diskPage > 0 : i == 2 ? (diskPage + 1) * DISK_ROWS < disks.size() : true;
		diskButton[i] = {};
		if (!use)
			continue;
		diskButton[i] = { diskBox.x + 30 + i * 228, diskBox.y + 610, 216, 70 };
		fill(diskButton[i], 0x4C, 0x5C, 0x7C);
		drawText(labels[i], diskButton[i].x + 108, diskButton[i].y + 35, 24, white);
	}
}

static void setup(SDL_Window* window, SDL_Renderer* r)
{
	renderer = r;
	SDL_RenderSetLogicalSize(r, 0, 0);
	if (SDL_GetRendererOutputSize(r, &PW, &PH) != 0 || PW <= 0)
		SDL_GetWindowSize(window, &PW, &PH);
	rotation = envInt("MPC_ROTATION", PH > PW ? 270 : 0);
	if (rotation != 90 && rotation != 270)
		rotation = 0;
	LW = rotation ? PH : PW;
	LH = rotation ? PW : PH;
	if (const char* c = getenv("MPC_CROP"))
	{
		SDL_Rect n;
		if (sscanf(c, "%d,%d,%d,%d", &n.x, &n.y, &n.w, &n.h) == 4 && n.w > 0 && n.h > 0)
			crop = n;
	}
	KH = LH - LW * 2 / 5;	// leaves room for the screen at 2x2 (512 of 800 lines)
	if (landscape)
		SDL_DestroyTexture(landscape);
	if (keyboardTexture)
		SDL_DestroyTexture(keyboardTexture);
	keyboardTexture = nullptr;
	keyboardDirty = true;
	landscape = SDL_CreateTexture(r, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_TARGET, LW, LH);
	SDL_SetTextureBlendMode(landscape, SDL_BLENDMODE_NONE);
	SDL_ShowCursor(SDL_DISABLE);
	fprintf(stderr, "MPC: screen %dx%d, rotation %d, landscape %dx%d\n", PW, PH, rotation, LW, LH);
}

static void layout()
{
	const int areaH = LH - (keyboardVisible ? KH : 0);
	// whole multiples of the Amiga's pixels, separately across and down (Amiga hires pixels are tall)
	int kx = LW / crop.w, ky = areaH / crop.h;
	const int w = kx > 0 ? crop.w * kx : LW, h = ky > 0 ? crop.h * ky : areaH;
	screenRect = { (LW - w) / 2, (areaH - h) / 2, w, h };
}

static void screenshot(const char* name)
{
	const char* dir = getenv("MPC_SHOTS");
	SDL_Surface* s = dir ? SDL_CreateRGBSurfaceWithFormat(0, LW, LH, 32, SDL_PIXELFORMAT_XRGB8888) : nullptr;
	if (s && SDL_RenderReadPixels(renderer, nullptr, SDL_PIXELFORMAT_XRGB8888, s->pixels, s->pitch) == 0)
		SDL_SaveBMP(s, (std::string(dir) + "/" + name + ".bmp").c_str());
	SDL_FreeSurface(s);
}
static std::string wantShot;

void present(SDL_Window* window, SDL_Renderer* r, SDL_Texture* amiga, int width, int height)
{
	int w = 0, h = 0, lw = 0, lh = 0;
	SDL_RenderGetLogicalSize(r, &lw, &lh);
	if (lw || lh)
		SDL_RenderSetLogicalSize(r, 0, 0);
	SDL_GetRendererOutputSize(r, &w, &h);
	if (r != renderer || w != PW || h != PH)
		setup(window, r);
	layout();

	// what the user sees, unrotated
	if (keyboardVisible)
		drawKeyboard();
	SDL_SetRenderTarget(r, landscape);
	SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
	fill({ 0, 0, LW, LH }, 0, 0, 0);
	SDL_SetTextureScaleMode(amiga, SDL_ScaleModeNearest);
	SDL_SetTextureBlendMode(amiga, SDL_BLENDMODE_NONE);
	const SDL_Rect whole = { 0, 0, width, height };
	SDL_Rect src;
	if (SDL_IntersectRect(&crop, &whole, &src))
		SDL_RenderCopy(r, amiga, &src, &screenRect);
	if (keyboardVisible && keyboardTexture)
	{
		const SDL_Rect kr = { 0, LH - KH, LW, KH };
		SDL_RenderCopy(r, keyboardTexture, nullptr, &kr);
	}
	const SDL_Color white = { 255, 255, 255, 255 }, black = { 16, 16, 16, 255 };
	if (quitDialog)
	{
		const SDL_Rect box = { LW / 2 - 380, LH / 2 - 150, 760, 300 };
		fill({ 0, 0, LW, LH }, 0, 0, 0, 150);
		fill({ box.x - 4, box.y - 4, box.w + 8, box.h + 8 }, 0xF0, 0xB0, 0x40);
		fill(box, 0x20, 0x28, 0x38);
		drawText("Quit OctaMED?", LW / 2, box.y + 50, 40, white);
		drawText("Changes you have not saved are lost.", LW / 2, box.y + 105, 24, white);
		quitYes = { box.x + 40, box.y + 160, 320, 100 };
		quitNo = { box.x + box.w - 360, box.y + 160, 320, 100 };
		fill(quitYes, 0xC0, 0x50, 0x40);
		fill(quitNo, 0x4C, 0x5C, 0x7C);
		drawText("Quit", quitYes.x + 160, quitYes.y + 50, 32, white);
		drawText("Go back", quitNo.x + 160, quitNo.y + 50, 32, white);
	}
	else if (diskMenu)
		drawDiskMenu();
	else if (!message.empty() && static_cast<Sint32>(messageUntil - SDL_GetTicks()) > 0)
	{
		const int tw = static_cast<int>(message.size()) * 24 + 60;
		const SDL_Rect b = { (LW - tw) / 2, screenRect.y + screenRect.h - 80, tw, 56 };
		fill(b, 0xF0, 0xB0, 0x40);
		drawText(message, LW / 2, b.y + 28, 32, black);
	}
	if (!wantShot.empty())
	{
		screenshot(wantShot.c_str());
		wantShot.clear();
	}

	SDL_SetRenderTarget(r, nullptr);
	SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
	SDL_RenderClear(r);
	const SDL_Rect dst = { (PW - LW) / 2, (PH - LH) / 2, LW, LH };
	SDL_RenderCopyEx(r, landscape, nullptr, &dst, rotation, nullptr, SDL_FLIP_NONE);
}

static void say(const std::string& text)
{
	message = text;
	messageUntil = SDL_GetTicks() + 1200;
}

static void panelToLandscape(float px, float py, float& X, float& Y)
{
	switch (rotation)
	{
	case 270: X = PH - 1 - py; Y = px; break;
	case 90:  X = py; Y = PW - 1 - px; break;
	default:  X = px; Y = py; break;
	}
}

static void pointAt(float X, float Y)
{
	if (screenRect.w <= 0)
		return;
	const int x = static_cast<int>(floorf((X - screenRect.x) * crop.w / screenRect.w));
	const int y = static_cast<int>(floorf((Y - screenRect.y) * crop.h / screenRect.h));
	movePointer(crop.x + SDL_clamp(x, 0, crop.w - 1), crop.y + SDL_clamp(y, 0, crop.h - 1));
}

static bool inside(const SDL_Rect& r, float X, float Y)
{
	return X >= r.x && Y >= r.y && X < r.x + r.w && Y < r.y + r.h;
}

// Taking a disk out while the Amiga uses it upsets AmigaDOS ("You MUST replace volume ..."): wait until the drive
// has been still for a second. It then takes the Amiga about two seconds to see the new disk.
static std::string nextDisk;
static int diskStep = 0;		// 1 = waiting for the drive, 2 = waiting for the Amiga
static Uint32 driveBusy = 0;

static void changeDisk(const std::string& path)
{
	nextDisk = path;
	diskStep = 1;
}

static void tickDisk()
{
	const Uint32 now = SDL_GetTicks();
	if (gui_data.drives[0].drive_motor || gui_data.drives[0].drive_writing)
		driveBusy = now;
	if (!diskStep)
		return;
	say(diskStep == 1 ? "Drive busy ..." : "Changing disk ...");
	static Uint32 inserted = 0;
	if (diskStep == 1 && now - driveBusy > 1000)
	{
		if (nextDisk.empty())
			disk_eject(0);
		else
			disk_insert(0, nextDisk.c_str());
		inserted = now;
		diskStep = 2;
	}
	else if (diskStep == 2 && (nextDisk.empty() || (now - inserted > 2500 && now - driveBusy > 1000)))
	{
		diskStep = 0;
		say(nextDisk.empty() ? "Disk ejected" : "Disk ready in DF0:");
	}
}

static void touchDiskMenu(float X, float Y)
{
	for (size_t i = 0; i < DISK_ROWS; i++)
		if (inside(diskRow[i], X, Y) && diskPage * DISK_ROWS + i < disks.size())
		{
			changeDisk(disks[diskPage * DISK_ROWS + i].path);
			diskMenu = false;
			return;
		}
	if (inside(diskButton[0], X, Y))
	{
		changeDisk("");
		diskMenu = false;
	}
	else if (inside(diskButton[1], X, Y))
		diskPage--;
	else if (inside(diskButton[2], X, Y))
		diskPage++;
	else if (inside(diskButton[3], X, Y) || !inside(diskBox, X, Y))
		diskMenu = false;
}

// ------------------------------------------------------------------------------------------------
// On-screen Amiga keyboard. Shift, Ctrl, Alt and Amiga stay down for the next key or touch.
// Fn: F1-F10 and the numeric keypad. AmigaOS repeats a held key by itself.
// ------------------------------------------------------------------------------------------------

struct Key
{
	const char* label; const char* shifted; int code; float units;
	const char* fnLabel; int fnCode;
	int mod;		// Mods, or one of the below
	SDL_Rect rect;
};
enum { FN = 256, HIDE = 512, DISK = 1024 };
#define C1(l, s, c) { l, s, c, 1.0f, nullptr, 0, 0, {} }
#define CF(l, s, c, fl, fc) { l, s, c, 1.0f, fl, fc, 0, {} }
#define K(l, c, u) { l, nullptr, c, u, nullptr, 0, 0, {} }
#define M(l, m, u) { l, nullptr, 0, u, nullptr, 0, m, {} }
static std::vector<std::vector<Key>> rows = {
	{ K("Esc", AK_ESC, 1.0f), CF("1", "!", AK_1, "F1", AK_F1), CF("2", "@", AK_2, "F2", AK_F2), CF("3", "#", AK_3, "F3", AK_F3),
	  CF("4", "$", AK_4, "F4", AK_F4), CF("5", "%", AK_5, "F5", AK_F5), CF("6", "^", AK_6, "F6", AK_F6), CF("7", "&", AK_7, "F7", AK_F7),
	  CF("8", "*", AK_8, "F8", AK_F8), CF("9", "(", AK_9, "F9", AK_F9), CF("0", ")", AK_0, "F10", AK_F10), C1("-", "_", AK_MINUS),
	  CF("=", "+", AK_EQUAL, "Help", AK_HELP), K("Bksp", AK_BS, 2.0f) },
	{ K("Tab", AK_TAB, 1.5f), C1("q", "Q", AK_Q), C1("w", "W", AK_W), C1("e", "E", AK_E), C1("r", "R", AK_R), C1("t", "T", AK_T),
	  CF("y", "Y", AK_Y, "KP(", AK_NPLPAREN), CF("u", "U", AK_U, "KP7", AK_NP7), CF("i", "I", AK_I, "KP8", AK_NP8), CF("o", "O", AK_O, "KP9", AK_NP9),
	  CF("p", "P", AK_P, "KP/", AK_NPDIV), CF("[", "{", AK_LBRACKET, "KP*", AK_NPMUL), CF("]", "}", AK_RBRACKET, "KP)", AK_NPRPAREN),
	  { "\\", "|", AK_BACKSLASH, 1.5f, nullptr, 0, 0, {} } },
	{ M("Ctrl", CTRL, 1.75f), C1("a", "A", AK_A), C1("s", "S", AK_S), C1("d", "D", AK_D), C1("f", "F", AK_F), C1("g", "G", AK_G),
	  C1("h", "H", AK_H), CF("j", "J", AK_J, "KP4", AK_NP4), CF("k", "K", AK_K, "KP5", AK_NP5), CF("l", "L", AK_L, "KP6", AK_NP6),
	  CF(";", ":", AK_SEMICOLON, "KP-", AK_NPSUB), CF("'", "\"", AK_QUOTE, "KP+", AK_NPADD),
	  { "Return", nullptr, AK_RET, 2.25f, "KP Ent", AK_ENT, 0, {} } },
	{ M("Shift", SHIFT, 2.25f), C1("z", "Z", AK_Z), C1("x", "X", AK_X), C1("c", "C", AK_C), C1("v", "V", AK_V), C1("b", "B", AK_B),
	  C1("n", "N", AK_N), CF("m", "M", AK_M, "KP1", AK_NP1), CF(",", "<", AK_COMMA, "KP2", AK_NP2), CF(".", ">", AK_PERIOD, "KP3", AK_NP3),
	  CF("/", "?", AK_SLASH, "KP.", AK_NPDEL), K("Up", AK_UP, 1.0f), K("Del", AK_DEL, 1.75f) },
	{ M("Fn", FN, 1.25f), M("Alt", ALT, 1.25f), M("Amiga", AMIGA, 1.5f), C1("`", "~", AK_BACKQUOTE),
	  { "Space", nullptr, AK_SPC, 5.0f, "KP0", AK_NP0, 0, {} },
	  K("Left", AK_LF, 1.0f), K("Down", AK_DN, 1.0f), K("Right", AK_RT, 1.0f), M("Disk", DISK, 1.0f), M("Hide", HIDE, 1.0f) } };

static int latched = 0;			// Mods | FN
static Key* pressed = nullptr;
static int pressedCode = -1, pressedMods = 0;

static void layoutKeyboard()
{
	const float unit = LW / 15.0f;
	const int rowH = KH / static_cast<int>(rows.size());
	for (size_t r = 0; r < rows.size(); r++)
	{
		float x = 0;
		for (Key& k : rows[r])
		{
			const int x1 = static_cast<int>(x + 0.5f), x2 = static_cast<int>(x + k.units * unit + 0.5f);
			k.rect = { x1, static_cast<int>(r) * rowH, x2 - x1, rowH };
			x += k.units * unit;
		}
	}
}

static void drawKeyboard()
{
	if (keyboardTexture && !keyboardDirty)
		return;
	if (!keyboardTexture)
	{
		layoutKeyboard();
		keyboardTexture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, LW, KH);
	}
	keyboardDirty = false;
	SDL_SetRenderTarget(renderer, keyboardTexture);
	fill({ 0, 0, LW, KH }, 0x10, 0x14, 0x1C);
	for (auto& row : rows)
		for (Key& k : row)
		{
			const SDL_Rect r = { k.rect.x + 2, k.rect.y + 2, k.rect.w - 4, k.rect.h - 4 };
			const bool lit = &k == pressed || (k.mod && (latched & k.mod));
			if (lit)
				fill(r, 0xF0, 0xB0, 0x40);
			else if (k.shifted)
				fill(r, 0x4C, 0x5C, 0x7C);
			else
				fill(r, 0x34, 0x40, 0x58);
			const bool fn = (latched & FN) && k.fnLabel;
			const char* label = fn ? k.fnLabel : (latched & SHIFT) && k.shifted ? k.shifted : k.label;
			const SDL_Color ink = lit ? SDL_Color{ 16, 16, 16, 255 } : fn ? SDL_Color{ 255, 208, 96, 255 } : SDL_Color{ 240, 240, 240, 255 };
			const int size = strlen(label) <= 1 ? 32 : 24;
			drawText(label, r.x + r.w / 2, r.y + r.h / 2, size, ink);
		}
	SDL_SetRenderTarget(renderer, nullptr);
}

static void dropLatches()
{
	if (latched & ~FN)
	{
		latched &= FN;
		keyboardDirty = true;
	}
}

static void showKeyboard(bool on)
{
	keyboardVisible = on;
	keyboardDirty = true;
	latched = 0;
}

static void keyboardDown(float X, float Y)
{
	const int x = static_cast<int>(X), y = static_cast<int>(Y) - (LH - KH);
	Key* hit = nullptr;
	for (auto& row : rows)
		for (Key& k : row)
			if (inside(k.rect, static_cast<float>(x), static_cast<float>(y)))
				hit = &k;
	if (!hit)
		return;
	keyboardDirty = true;
	if (hit->mod == DISK)
	{
		openDiskMenu();
		return;
	}
	if (hit->mod == HIDE)
	{
		showKeyboard(false);
		return;
	}
	if (hit->mod)
	{
		latched ^= hit->mod;
		return;
	}
	pressed = hit;
	pressedCode = (latched & FN) && hit->fnLabel ? hit->fnCode : hit->code;
	pressedMods = latched & ~FN;
	modKeys(pressedMods, true);
	key(pressedCode, true);
	dropLatches();
}

static void keyboardUp()
{
	if (!pressed)
		return;
	key(pressedCode, false);
	modKeys(pressedMods, false);
	pressed = nullptr;
	keyboardDirty = true;
}

// ------------------------------------------------------------------------------------------------
// Touch
// ------------------------------------------------------------------------------------------------

static std::atomic<bool> shiftHeld(false);	// MPC SHIFT

enum TouchState { T_IDLE, T_PENDING, T_PRESSED, T_KEY, T_GESTURE, T_WAIT };
struct Finger { SDL_FingerID id; float x, y; };
static std::vector<Finger> fingers;
static SDL_TouchID touchId = 0;
static TouchState touchState = T_IDLE;
static SDL_FingerID primary = 0;
static float startX, startY, curX, curY, gestureY, gestureTravel, scroll;
static Uint32 downTime = 0, lastTap = 0;
static float lastTapX = -1000, lastTapY = -1000;
static int touchButton = 0, touchMods = 0;
static size_t gestureFingers = 0;

static const Uint32 PRESS_DELAY = 80;		// lets a second finger turn a touch into a gesture
static const float MOVE = 10.0f, SCROLL_STEP = 24.0f;

static void sendPress()
{
	touchButton = shiftHeld ? 1 : 0;
	touchMods = latched & ~FN;
	modKeys(touchMods, true);
	button(touchButton, true);
	if (curX != startX || curY != startY)
	{
		steps.push_back({ Step::POINTER, pointerX, pointerY, BUTTON_GAP });	// grab a slider where it was touched
		pointAt(curX, curY);
	}
	touchState = T_PRESSED;
}

static void sendRelease()
{
	button(touchButton, false);
	modKeys(touchMods, false);
	if (touchMods)
		dropLatches();
}

static float centreY()
{
	float y = 0;
	for (const Finger& f : fingers)
		y += f.y;
	return fingers.empty() ? 0 : y / fingers.size();
}

static void quitNow()
{
	uae_quit();
}

static void fingerDown(SDL_FingerID id, float X, float Y)
{
	fingers.push_back({ id, X, Y });
	if (quitDialog)
	{
		if (inside(quitYes, X, Y))
			quitNow();
		else if (inside(quitNo, X, Y))
			quitDialog = false;
		touchState = T_WAIT;
		return;
	}
	if (diskMenu)
	{
		touchDiskMenu(X, Y);
		touchState = T_WAIT;
		return;
	}
	if (fingers.size() == 1)
	{
		primary = id;
		startX = curX = X;
		startY = curY = Y;
		downTime = SDL_GetTicks();
		if (keyboardVisible && Y >= LH - KH)
		{
			touchState = T_KEY;
			keyboardDown(X, Y);
			return;
		}
		// a second tap close to the first is moved onto it, so double clicks work with fingers
		if (downTime - lastTap < 500 && fabsf(X - lastTapX) < 24 && fabsf(Y - lastTapY) < 24)
		{
			startX = curX = lastTapX;
			startY = curY = lastTapY;
		}
		lastTap = downTime;
		lastTapX = startX;
		lastTapY = startY;
		touchState = T_PENDING;
		pointAt(startX, startY);	// moving first gives the Amiga time to see the position
		return;
	}
	if (touchState == T_PENDING)
	{
		touchState = T_GESTURE;
		gestureY = centreY();
		gestureTravel = scroll = 0;
		gestureFingers = 0;
	}
	if (touchState == T_GESTURE)
		gestureFingers = SDL_max(gestureFingers, fingers.size());
}

static void fingerMove(SDL_FingerID id, float X, float Y)
{
	for (Finger& f : fingers)
		if (f.id == id)
		{
			f.x = X;
			f.y = Y;
		}
	if (id == primary && (touchState == T_PENDING || touchState == T_PRESSED))
	{
		if (touchState == T_PENDING && fabsf(X - startX) <= MOVE && fabsf(Y - startY) <= MOVE)
			return;
		curX = X;
		curY = Y;
		if (touchState == T_PENDING)
			sendPress();
		else
			pointAt(X, Y);
	}
	else if (touchState == T_GESTURE && fingers.size() >= 2)
	{
		const float y = centreY(), d = y - gestureY;
		gestureY = y;
		gestureTravel += fabsf(d);
		if (gestureTravel < 2 * MOVE)
			return;
		scroll += d;
		while (fabsf(scroll) >= SCROLL_STEP)
		{
			tapKey(scroll > 0 ? AK_UP : AK_DN);
			scroll -= scroll > 0 ? SCROLL_STEP : -SCROLL_STEP;
		}
	}
}

static void fingerUp(SDL_FingerID id)
{
	bool known = false;
	for (size_t i = 0; i < fingers.size(); i++)
		if (fingers[i].id == id)
		{
			fingers.erase(fingers.begin() + static_cast<long>(i));
			known = true;
			break;
		}
	if (!known)
		return;
	if (id == primary)
	{
		if (touchState == T_PENDING)
			sendPress();
		if (touchState == T_PRESSED)
		{
			sendRelease();
			touchState = T_WAIT;
		}
		else if (touchState == T_KEY)
		{
			keyboardUp();
			touchState = T_WAIT;
		}
	}
	if (fingers.empty())
	{
		if (touchState == T_GESTURE && gestureFingers == 2 && gestureTravel < 2 * MOVE && SDL_GetTicks() - downTime < 500)
			showKeyboard(!keyboardVisible);
		touchState = T_IDLE;
	}
}

// Two fingers lifted together sometimes arrive as one "up" on the MPC: forget fingers SDL no longer has.
static void resyncFingers()
{
	static Uint32 since = 0;
	if (fingers.empty() || !touchId || SDL_GetTouchDeviceType(touchId) == SDL_TOUCH_DEVICE_INVALID || SDL_GetNumTouchFingers(touchId) > 0)
	{
		since = 0;
		return;
	}
	const Uint32 now = SDL_GetTicks();
	if (!since)
		since = now ? now : 1;
	else if (now - since >= 300)
	{
		fprintf(stderr, "MPC: lost finger up\n");
		while (!fingers.empty())
			fingerUp(fingers.back().id);
		since = 0;
	}
}

// ------------------------------------------------------------------------------------------------
// Notes and MPC buttons
// ------------------------------------------------------------------------------------------------

// OctaMED's two octaves on the Amiga keyboard, from C
static const int noteKeys[] = {
	AK_Z, AK_S, AK_X, AK_D, AK_C, AK_V, AK_G, AK_B, AK_H, AK_N, AK_J, AK_M,
	AK_Q, AK_2, AK_W, AK_3, AK_E, AK_R, AK_5, AK_T, AK_6, AK_Y, AK_7, AK_U,
	AK_I, AK_9, AK_O, AK_0, AK_P };
static int octave = 1;		// F1-F5 = octaves 1+2 ... 5+6; OctaMED starts with 1+2

static void noteKey(int semitone, bool on)
{
	if (semitone >= 0 && semitone < static_cast<int>(sizeof noteKeys / sizeof *noteKeys))
		key(noteKeys[semitone], on);
}

static void changeOctave(int by)
{
	octave = SDL_clamp(octave + by, 1, 5);
	tapKey(AK_F1 + octave - 1);
	say("Octave " + std::to_string(octave) + "+" + std::to_string(octave + 1));
}

static void mpcButton(int note, bool on)
{
	if (note == 0x31)
	{
		shiftHeld = on;
		return;
	}
	if (!on)
		return;
	const bool shift = shiftHeld;
	if (note >= 0x5C && note <= 0x65)	// step 1-10: OctaMED's panels, Ctrl-F1 to Ctrl-F10
	{
		static const char* names[] = { "FILES", "PLAY", "INSTR", "BLOCK", "EDIT", "MISC", "VOL", "MIDI", "TRANS", "RANGE" };
		tapKey(AK_F1 + note - 0x5C, CTRL);
		say(names[note - 0x5C]);
		return;
	}
	if (note >= 0x66 && note <= 0x6A)	// step 11-15: first line, 1/4, 1/2, 3/4, last line (F6-F10)
	{
		tapKey(AK_F6 + note - 0x66);
		return;
	}
	switch (note)
	{
	case 0x53: shift ? tapKey(AK_SPC, AMIGA) : tapKey(AK_P, AMIGA); break;	// PLAY START: song (SHIFT: block)
	case 0x52: shift ? tapKey(AK_SPC, SHIFT) : tapKey(AK_SPC, AMIGA); break;	// PLAY: block (SHIFT: continue song)
	case 0x51: tapKey(AK_SPC); break;								// STOP
	case 0x49: tapKey(AK_ESC); break;								// REC: editing on/off
	case 0x44: tapKey(AK_LF); break;
	case 0x45: tapKey(AK_RT); break;
	case 0x47: shift ? tapKey(AK_UP, SHIFT) : tapKey(AK_LF, ALT); break;	// << track (SHIFT: previous block)
	case 0x48: shift ? tapKey(AK_DN, SHIFT) : tapKey(AK_RT, ALT); break;	// >> track (SHIFT: next block)
	case 0x38: tapKey(AK_UP); break;
	case 0x39: tapKey(AK_DN); break;
	case 0x42: tapKey(AK_RT); break;
	case 0x3A: tapKey(AK_RET); break;								// wheel press: hold symbol / OK
	case 0x29: if (shift) { diskMenu ? void(diskMenu = false) : openDiskMenu(); break; }	// LOAD (SHIFT: disk menu)
		// fall through
	case 0x32: tapKey(AK_F1, CTRL); say("FILES"); break;	// LOAD, SAVE: files panel
	case 0x7A: tapKey(AK_C, AMIGA); break;							// COPY: copy track
	case 0x09: case 0x7C: tapKey(AK_DEL); break;					// ERASE, DELETE
	case 0x6B: tapKey(AK_TAB); break;								// step 16: highlight line
	case 0x72: case 0x7F: showKeyboard(!keyboardVisible); break;	// NOTES
	case 0x36: changeOctave(1); break;
	case 0x37: changeOctave(-1); break;
	default:
		fprintf(stderr, "MPC: button note 0x%02x (unassigned)\n", note);
		break;
	}
}

static void wheel(int delta)
{
	const int n = SDL_min(abs(delta), 8);
	for (int i = 0; i < n; i++)
		if (shiftHeld)
			tapKey(delta > 0 ? AK_RT : AK_LF, SHIFT);	// instrument
		else
			tapKey(delta > 0 ? AK_DN : AK_UP);
}

// ------------------------------------------------------------------------------------------------
// MIDI: one ALSA sequencer client. The MIDI thread only queues; the emulator thread does the rest.
// ------------------------------------------------------------------------------------------------

enum { EV_BUTTON = 0x4D00, EV_NOTE, EV_WHEEL };

static void post(int code, int a, int b)
{
	SDL_Event e = {};
	e.type = SDL_USEREVENT;
	e.user.code = code;
	e.user.data1 = reinterpret_cast<void*>(static_cast<intptr_t>(a));
	e.user.data2 = reinterpret_cast<void*>(static_cast<intptr_t>(b));
	SDL_PushEvent(&e);
}

static std::mutex serialLock;
static std::deque<uint8_t> serialIn;
static std::atomic<bool> serialMidi(false);		// OctaMED has the serial port open at MIDI speed

static void toAmiga(const uint8_t* data, size_t n)
{
	std::lock_guard<std::mutex> g(serialLock);
	if (serialIn.size() + n < 16384)
		serialIn.insert(serialIn.end(), data, data + n);
}

#ifdef MPC_HAVE_ALSA
static snd_seq_t* seq = nullptr;
static int inPort = -1, outPort = -1;
static bool mpcClient[256];
static std::atomic<bool> running(false);
static std::thread midiThread;
static snd_midi_event_t* decoder = nullptr;		// ALSA event -> bytes
static snd_midi_event_t* encoder = nullptr;		// bytes -> ALSA event
static std::mutex seqLock;

static int padIndex(int note)
{
	static const int notes[16] = { 0x25, 0x24, 0x2A, 0x52, 0x28, 0x26, 0x2E, 0x2C, 0x30, 0x2F, 0x2D, 0x2B, 0x31, 0x37, 0x33, 0x35 };
	for (int i = 0; i < 16; i++)
		if (notes[i] == note)
			return i;
	return -1;
}

static void connectPort(int client, int port)
{
	if (client == snd_seq_client_id(seq) || client == SND_SEQ_CLIENT_SYSTEM || client < 0 || client > 255)
		return;
	snd_seq_client_info_t* ci;
	snd_seq_port_info_t* pi;
	snd_seq_client_info_alloca(&ci);
	snd_seq_port_info_alloca(&pi);
	if (snd_seq_get_any_client_info(seq, client, ci) < 0 || snd_seq_get_any_port_info(seq, client, port, pi) < 0)
		return;
	const std::string name = snd_seq_client_info_get_name(ci), portName = snd_seq_port_info_get_name(pi);
	if (name.find("Midi Through") != std::string::npos || name.find("mpc-exit-button") != std::string::npos)
		return;
	const unsigned caps = snd_seq_port_info_get_capability(pi);
	if (caps & SND_SEQ_PORT_CAP_NO_EXPORT)
		return;
	const bool own = name.find("MPC") != std::string::npos;
	const bool din = portName.find("DIN") != std::string::npos;
	mpcClient[client] = own;
	const unsigned rd = SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ, wr = SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE;
	if ((caps & rd) == rd && snd_seq_connect_from(seq, inPort, client, port) == 0)
		fprintf(stderr, "MPC: MIDI in from %d:%d %s / %s\n", client, port, name.c_str(), portName.c_str());
	// never send to the MPC's own control ports: they drive its lights
	if ((caps & wr) == wr && (!own || din) && snd_seq_connect_to(seq, outPort, client, port) == 0)
		fprintf(stderr, "MPC: MIDI out to %d:%d %s / %s\n", client, port, name.c_str(), portName.c_str());
}

static bool isDin(int client, int port)
{
	snd_seq_port_info_t* pi;
	snd_seq_port_info_alloca(&pi);
	return snd_seq_get_any_port_info(seq, client, port, pi) == 0 && strstr(snd_seq_port_info_get_name(pi), "DIN");
}

static void midiEvent(snd_seq_event_t* ev, bool padMidi)
{
	const int client = ev->source.client;
	if (ev->type == SND_SEQ_EVENT_PORT_START)
	{
		connectPort(ev->data.addr.client, ev->data.addr.port);
		return;
	}
	const bool note = ev->type == SND_SEQ_EVENT_NOTEON || ev->type == SND_SEQ_EVENT_NOTEOFF;
	const bool on = ev->type == SND_SEQ_EVENT_NOTEON && ev->data.note.velocity > 0;
	if (mpcClient[client] && !isDin(client, ev->source.port))
	{
		if (note && ev->data.note.channel == 0)
			post(EV_BUTTON, ev->data.note.note, on);
		else if (note && ev->data.note.channel == 9)
		{
			const int pad = padIndex(ev->data.note.note);
			if (pad < 0)
				return;
			if (padMidi && serialMidi)
			{
				const uint8_t m[3] = { 0x90, static_cast<uint8_t>(60 + pad), static_cast<uint8_t>(on ? ev->data.note.velocity : 0) };
				toAmiga(m, 3);
			}
			else
				post(EV_NOTE, pad, on);
		}
		else if (ev->type == SND_SEQ_EVENT_CONTROLLER && ev->data.control.channel == 0 && ev->data.control.param == 0x64)
		{
			const int v = ev->data.control.value & 0x7F;
			post(EV_WHEEL, v <= 0x40 ? v : v - 0x80, 0);
		}
		return;
	}
	// other MIDI gear: as real MIDI while OctaMED's MIDI is on, else as keys
	if (serialMidi)
	{
		uint8_t buf[1024];
		const long n = snd_midi_event_decode(decoder, buf, sizeof buf, ev);
		if (n > 0)
			toAmiga(buf, static_cast<size_t>(n));
	}
	else if (note)
		post(EV_NOTE, ev->data.note.note - 48, on);
}

static void midiMain()
{
	const bool padMidi = envInt("MPC_PAD_MIDI", 0) != 0;
	std::vector<pollfd> pfd(static_cast<size_t>(snd_seq_poll_descriptors_count(seq, POLLIN)));
	snd_seq_poll_descriptors(seq, pfd.data(), static_cast<unsigned>(pfd.size()), POLLIN);
	while (running)
	{
		if (poll(pfd.data(), pfd.size(), 200) <= 0)
			continue;
		std::lock_guard<std::mutex> g(seqLock);
		snd_seq_event_t* ev = nullptr;
		while (snd_seq_event_input(seq, &ev) >= 0 && ev)
			midiEvent(ev, padMidi);
	}
}

static void startMidi()
{
	if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK) < 0)
	{
		fprintf(stderr, "MPC: cannot open the ALSA sequencer: no pads, buttons or MIDI\n");
		seq = nullptr;
		return;
	}
	snd_seq_set_client_name(seq, "OctaMED");
	inPort = snd_seq_create_simple_port(seq, "MIDI in", SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE, SND_SEQ_PORT_TYPE_APPLICATION | SND_SEQ_PORT_TYPE_MIDI_GENERIC);
	outPort = snd_seq_create_simple_port(seq, "MIDI out", SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ, SND_SEQ_PORT_TYPE_APPLICATION | SND_SEQ_PORT_TYPE_MIDI_GENERIC);
	snd_midi_event_new(1024, &decoder);
	snd_midi_event_no_status(decoder, 1);
	snd_midi_event_new(65536, &encoder);
	snd_seq_connect_from(seq, inPort, SND_SEQ_CLIENT_SYSTEM, SND_SEQ_PORT_SYSTEM_ANNOUNCE);
	snd_seq_client_info_t* ci;
	snd_seq_port_info_t* pi;
	snd_seq_client_info_alloca(&ci);
	snd_seq_port_info_alloca(&pi);
	snd_seq_client_info_set_client(ci, -1);
	while (snd_seq_query_next_client(seq, ci) >= 0)
	{
		snd_seq_port_info_set_client(pi, snd_seq_client_info_get_client(ci));
		snd_seq_port_info_set_port(pi, -1);
		while (snd_seq_query_next_port(seq, pi) >= 0)
			connectPort(snd_seq_client_info_get_client(ci), snd_seq_port_info_get_port(pi));
	}
	running = true;
	midiThread = std::thread(midiMain);
}

static void stopMidi()
{
	if (running.exchange(false))
		midiThread.join();
	if (seq)
	{
		snd_seq_close(seq);
		seq = nullptr;
	}
}

static void sendMidiByte(uint8_t b)
{
	std::lock_guard<std::mutex> g(seqLock);
	if (!seq)
		return;
	snd_seq_event_t ev;
	snd_seq_ev_clear(&ev);
	if (snd_midi_event_encode_byte(encoder, b, &ev) == 1 && ev.type != SND_SEQ_EVENT_NONE)
	{
		snd_seq_ev_set_source(&ev, static_cast<unsigned char>(outPort));
		snd_seq_ev_set_subs(&ev);
		snd_seq_ev_set_direct(&ev);
		snd_seq_event_output_direct(seq, &ev);
	}
}
#else
static void startMidi() { fprintf(stderr, "MPC: built without ALSA: no pads, buttons or MIDI\n"); }
static void stopMidi() {}
static void sendMidiByte(uint8_t) {}
#endif

// ------------------------------------------------------------------------------------------------
// Test steps: "<ms> tap X Y | down X Y | move X Y | up | two | button N | hold N | release N | pad N 0/1 | midi 90 3c 7f | shot NAME | quit"
// ------------------------------------------------------------------------------------------------

static void runTest()
{
	static FILE* f = nullptr;
	static bool opened = false;
	static int at = -1;
	static char line[256];
	if (!opened)
	{
		opened = true;
		if (const char* n = getenv("MPC_TEST"))
			f = fopen(n, "r");
	}
	while (f)
	{
		if (at < 0)
		{
			if (!fgets(line, sizeof line, f))
			{
				fclose(f);
				f = nullptr;
				return;
			}
			at = atoi(line);
		}
		if (SDL_GetTicks() < static_cast<Uint32>(at))
			return;
		at = -1;
		char cmd[32] = "", arg[128] = "";
		float x = 0, y = 0;
		sscanf(line, "%*d %31s %127s", cmd, arg);
		sscanf(line, "%*d %*s %f %f", &x, &y);
		const std::string c = cmd;
		if (c == "tap") { fingerDown(1, x, y); fingerUp(1); }
		else if (c == "down") fingerDown(1, x, y);
		else if (c == "move") fingerMove(1, x, y);
		else if (c == "up") fingerUp(1);
		else if (c == "two") { fingerDown(1, 300, 300); fingerDown(2, 500, 300); fingerUp(1); fingerUp(2); }
		else if (c == "button") { mpcButton(static_cast<int>(strtol(arg, nullptr, 0)), true); mpcButton(static_cast<int>(strtol(arg, nullptr, 0)), false); }
		else if (c == "hold") mpcButton(static_cast<int>(strtol(arg, nullptr, 0)), true);
		else if (c == "release") mpcButton(static_cast<int>(strtol(arg, nullptr, 0)), false);
		else if (c == "pad") noteKey(static_cast<int>(x), y != 0);
		else if (c == "midi")	// three hex bytes, as if from a keyboard
		{
			unsigned m[3] = {};
			sscanf(line, "%*d %*s %x %x %x", &m[0], &m[1], &m[2]);
			const uint8_t bytes[3] = { static_cast<uint8_t>(m[0]), static_cast<uint8_t>(m[1]), static_cast<uint8_t>(m[2]) };
			if (serialMidi)
				toAmiga(bytes, 3);
			fprintf(stderr, "MPC: test MIDI %02x %02x %02x, Amiga MIDI %s\n", m[0], m[1], m[2], serialMidi ? "on" : "off");
		}
		else if (c == "wheel") wheel(static_cast<int>(x));
		else if (c == "shot") wantShot = arg;
		else if (c == "quit") quitNow();
	}
}

// ------------------------------------------------------------------------------------------------
// Hooks
// ------------------------------------------------------------------------------------------------

bool handle_event(const SDL_Event& e)
{
	static bool mouseSeen = false;
	static float mouseX = 0, mouseY = 0;
	switch (e.type)
	{
	case SDL_QUIT:
		if (quitDialog)
			quitNow();
		quitDialog = true;
		return true;
	case SDL_FINGERDOWN:
	case SDL_FINGERMOTION:
	case SDL_FINGERUP:
	{
		float X, Y;
		touchId = e.tfinger.touchId;
		panelToLandscape(e.tfinger.x * PW, e.tfinger.y * PH, X, Y);
		if (e.type == SDL_FINGERDOWN)
			fingerDown(e.tfinger.fingerId, X, Y);
		else if (e.type == SDL_FINGERMOTION)
			fingerMove(e.tfinger.fingerId, X, Y);
		else
			fingerUp(e.tfinger.fingerId);
		return true;
	}
	case SDL_MOUSEMOTION:	// USB mouse: the Amiga's own pointer follows it
		if (e.motion.which == SDL_TOUCH_MOUSEID || !screenRect.w)
			return true;
		if (!mouseSeen)
		{
			mouseSeen = true;
			SDL_SetRelativeMouseMode(SDL_TRUE);
			mouseX = LW / 2.0f;
			mouseY = LH / 2.0f;
		}
		mouseX = SDL_clamp(mouseX + static_cast<float>(e.motion.xrel), 0.0f, static_cast<float>(LW - 1));
		mouseY = SDL_clamp(mouseY + static_cast<float>(e.motion.yrel), 0.0f, static_cast<float>(LH - 1));
		pointAt(mouseX, mouseY);
		return true;
	case SDL_MOUSEBUTTONDOWN:
	case SDL_MOUSEBUTTONUP:
		if (e.button.which == SDL_TOUCH_MOUSEID)
			return true;
		if (quitDialog || diskMenu || (keyboardVisible && mouseY >= LH - KH))
		{
			if (e.type == SDL_MOUSEBUTTONDOWN)
				fingerDown(-1, mouseX, mouseY);
			else
				fingerUp(-1);
			return true;
		}
		if (e.button.button == SDL_BUTTON_LEFT || e.button.button == SDL_BUTTON_RIGHT)
			button(e.button.button == SDL_BUTTON_RIGHT, e.type == SDL_MOUSEBUTTONDOWN);
		return true;
	case SDL_MOUSEWHEEL:
		if (e.wheel.which != SDL_TOUCH_MOUSEID)
			wheel(-e.wheel.y);
		return true;
	case SDL_USEREVENT:
	{
		const int a = static_cast<int>(reinterpret_cast<intptr_t>(e.user.data1)), b = static_cast<int>(reinterpret_cast<intptr_t>(e.user.data2));
		if (e.user.code == EV_BUTTON)
			mpcButton(a, b != 0);
		else if (e.user.code == EV_NOTE)
			noteKey(a, b != 0);
		else if (e.user.code == EV_WHEEL)
			wheel(a);
		else
			return false;
		return true;
	}
	default:
		return false;
	}
}

void tick()
{
	runTest();
	tickDisk();
	const Uint32 now = SDL_GetTicks();
	if (touchState == T_PENDING && now - downTime >= PRESS_DELAY)
		sendPress();
	resyncFingers();
	runSteps();
}

void start()
{
	static bool started = false;
	if (started)
		return;
	started = true;
	SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
	SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
	startMidi();
}

void stop() { stopMidi(); }

} // namespace mpc

// ------------------------------------------------------------------------------------------------
// The Amiga's serial port at MIDI speed (called from amiberry_serial.cpp; replaces midi.cpp/PortMidi)
// ------------------------------------------------------------------------------------------------

int midi_open()
{
	mpc::serialMidi = true;
	fprintf(stderr, "MPC: Amiga MIDI open\n");
	return 1;
}

void midi_close()
{
	mpc::serialMidi = false;
	std::lock_guard<std::mutex> g(mpc::serialLock);
	mpc::serialIn.clear();
}

void midi_send_byte(uint8_t b)
{
	static const bool show = getenv("MPC_TEST") != nullptr;
	if (show)
		fprintf(stderr, "MPC: test MIDI out %02x\n", b);
	mpc::sendMidiByte(b);
}

int midi_has_byte()
{
	std::lock_guard<std::mutex> g(mpc::serialLock);
	return !mpc::serialIn.empty();
}

int midi_recv_byte(uint8_t* b)
{
	std::lock_guard<std::mutex> g(mpc::serialLock);
	if (mpc::serialIn.empty())
		return 0;
	*b = mpc::serialIn.front();
	mpc::serialIn.pop_front();
	return 1;
}
void Midi_Reopen() {}	// the connection to the MPC's ports is always there

int Midi_Parse(midi_direction_e direction, uint8_t* c)
{
	if (direction == midi_input)
		return midi_recv_byte(c);
	midi_send_byte(*c);
	return 1;
}
#endif // MPC
