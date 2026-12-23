/*
 * mpc-message <font.ttf> <rotation> <line>...   show lines of text full screen for 20 s or until a touch
 * Part of OctaMEDMPC, GPLv3 or later.
 */
#include <SDL.h>
#include <SDL_ttf.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
	if (argc < 4 || SDL_Init(SDL_INIT_VIDEO) || TTF_Init()) {
		fprintf(stderr, "mpc-message: %s\n", SDL_GetError());
		return 1;
	}
	SDL_DisplayMode m = { 0 };
	SDL_GetDesktopDisplayMode(0, &m);
	SDL_Window *w = SDL_CreateWindow("OctaMED", 0, 0, m.w, m.h, SDL_WINDOW_FULLSCREEN_DESKTOP);
	SDL_Renderer *r = w ? SDL_CreateRenderer(w, -1, 0) : NULL;
	TTF_Font *big = TTF_OpenFont(argv[1], 40), *small = TTF_OpenFont(argv[1], 24);
	if (!r || !big || !small) {
		fprintf(stderr, "mpc-message: %s\n", SDL_GetError());
		return 1;
	}
	int pw, ph, rot = atoi(argv[2]), done = 0;
	SDL_GetRendererOutputSize(r, &pw, &ph);
	int lw = rot ? ph : pw, lh = rot ? pw : ph;
	SDL_ShowCursor(SDL_DISABLE);
	SDL_Texture *t = SDL_CreateTexture(r, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_TARGET, lw, lh);
	SDL_SetRenderTarget(r, t);
	SDL_SetRenderDrawColor(r, 0x20, 0x28, 0x38, 255);
	SDL_RenderClear(r);
	int y = lh / 2 - (argc - 3) * 25;
	for (int i = 3; i < argc; i++, y += i == 4 ? 80 : 44) {
		SDL_Color c = { 255, 255, 255, 255 }, h = { 0xF0, 0xB0, 0x40, 255 };
		SDL_Surface *s = argv[i][0] ? TTF_RenderUTF8_Blended(i == 3 ? big : small, argv[i], i == 3 ? h : c) : NULL;
		if (!s)
			continue;
		SDL_Texture *x = SDL_CreateTextureFromSurface(r, s);
		SDL_Rect d = { (lw - s->w) / 2, y, s->w, s->h };
		SDL_RenderCopy(r, x, NULL, &d);
		SDL_FreeSurface(s);
		SDL_DestroyTexture(x);
	}
	SDL_SetRenderTarget(r, NULL);
	Uint32 start = SDL_GetTicks();
	while (!done && SDL_GetTicks() - start < 20000) {
		SDL_Event e;
		while (SDL_PollEvent(&e))
			if (e.type == SDL_QUIT || (SDL_GetTicks() - start > 1000 && (e.type == SDL_FINGERDOWN || e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_KEYDOWN)))
				done = 1;
		SDL_Rect d = { (pw - lw) / 2, (ph - lh) / 2, lw, lh };
		SDL_RenderClear(r);
		SDL_RenderCopyEx(r, t, NULL, &d, rot, NULL, SDL_FLIP_NONE);
		SDL_RenderPresent(r);
		SDL_Delay(50);
	}
	SDL_Quit();
	return 0;
}
