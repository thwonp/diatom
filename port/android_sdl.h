/* SPDX-License-Identifier: MIT */
/* The little of SDL that port/gkd_gl.c uses, for the Android port, which has
 * no SDL: the GLES headers, GL's entry points and a file read whole. */
#ifndef DIATOM_ANDROID_SDL_H
#define DIATOM_ANDROID_SDL_H

#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline void *SDL_GL_GetProcAddress(const char *name) { return (void *)eglGetProcAddress(name); }
static inline const char *SDL_GetError(void) { return strerror(errno); }
static inline void SDL_free(void *p) { free(p); }

static inline char *SDL_LoadFile(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	char *b = NULL;
	long n;

	if (!f) return NULL;
	if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) >= 0 && (b = malloc((size_t)n + 1))) {
		rewind(f);
		*len = fread(b, 1, (size_t)n, f);
		b[*len] = '\0';
	}
	fclose(f);
	return b;
}

#endif
