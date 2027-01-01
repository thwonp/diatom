/* SPDX-License-Identifier: MIT */
/* What the desktop port has on the glass, for test/bezel.py: preloaded into Diatom. While $GLASS.want is there, the next
 * present's picture goes to $GLASS, R, G, B from the top, and $GLASS.want away. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <SDL.h>

void SDL_RenderPresent(SDL_Renderer *r)
{
	static void (*present)(SDL_Renderer *);
	char want[512];
	int w, h;
	FILE *f;

	if (!present) present = (void (*)(SDL_Renderer *))dlsym(RTLD_NEXT, "SDL_RenderPresent");
	snprintf(want, sizeof want, "%s.want", getenv("GLASS"));
	if (!access(want, F_OK) && SDL_GetRendererOutputSize(r, &w, &h) == 0 && (f = fopen(getenv("GLASS"), "wb"))) {
		unsigned char *px = malloc((size_t)w * h * 3);

		if (px && SDL_RenderReadPixels(r, NULL, SDL_PIXELFORMAT_RGB24, px, w * 3) == 0) fwrite(px, 3, (size_t)w * h, f);
		free(px);
		fclose(f);
		unlink(want);
	}
	present(r);
}
