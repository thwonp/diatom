/* SPDX-License-Identifier: MIT */
/* Exercise the Rotate's shared renderer on an offscreen host GLES context. */
#include <SDL.h>
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include "gkd_gl.h"

static void pixel(const uint8_t *rgb, int x, int y, int r, int g, int b)
{
	const uint8_t *p = rgb + ((size_t)y * 720 + x) * 4;
	if (p[0] != r || p[1] != g || p[2] != b) {
		fprintf(stderr, "pixel %d,%d: %d,%d,%d expected %d,%d,%d\n",
		        x, y, p[0], p[1], p[2], r, g, b);
		exit(1);
	}
}
int main(void)
{
	assert(SDL_Init(SDL_INIT_VIDEO) == 0);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
	SDL_Window *window = SDL_CreateWindow("bezel test", 0, 0, 720, 720, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
	if (!window) { fprintf(stderr, "%s\n", SDL_GetError()); return 1; }
	SDL_GLContext context = SDL_GL_CreateContext(window);
	if (!context) { fprintf(stderr, "%s\n", SDL_GetError()); return 1; }
	assert(gkdgl_init());
	uint8_t *image = calloc(720 * 720, 4), *rgb = malloc(720 * 720 * 4);
	uint32_t frame[240 * 160];
	assert(image && rgb);
	for (int i = 0; i < 240 * 160; i++) frame[i] = 0x0028b43c;
	for (int y = 0; y < 720; y++) for (int x = 0; x < 720; x++) {
		size_t p = ((size_t)y * 720 + x) * 4;
		if (y < 120) { image[p+2] = 220; image[p+3] = 255; }
		if (y >= 600) { image[p] = 220; image[p+3] = 255; }
	}
	assert(gkdgl_backdrop_set(image, 720, 720));
	gkdgl_upload(frame, 240, 160, 240 * 4, DIATOM_PIX_XRGB8888);
	gkdgl_draw(720, 720, (diatom_rect){0, 120, 720, 480}, false);
	gkdgl_backdrop_draw(720, 720);
	assert(gkdgl_read(720, 720, rgb));
	pixel(rgb, 360, 50, 220, 0, 0);
	pixel(rgb, 360, 360, 40, 180, 60);
	pixel(rgb, 360, 670, 0, 0, 220);
	/* A conspicuous shader proves that artwork bypasses the game chain. */
	char shader[] = "/tmp/diatom-bezel-shader-XXXXXX", err[512];
	int fd = mkstemp(shader);
	assert(fd >= 0);
	FILE *file = fdopen(fd, "w");
	assert(file);
	fputs("#if defined(VERTEX)\nin vec4 VertexCoord; uniform mat4 MVPMatrix;\n"
	      "void main(){gl_Position=MVPMatrix*VertexCoord;}\n"
	      "#elif defined(FRAGMENT)\nout vec4 FragColor;\n"
	      "void main(){FragColor=vec4(1.0,1.0,0.0,1.0);}\n#endif\n", file);
	assert(fclose(file) == 0);
	gkdgl_pass pass = {.path = shader, .scale = 0, .linear = false};
	if (!gkdgl_set_chain(&pass, 1, false, err, sizeof err)) {
		fprintf(stderr, "shader: %s\n", err); return 1;
	}
	unlink(shader);
	gkdgl_draw(720, 720, (diatom_rect){0, 120, 720, 480}, false);
	gkdgl_backdrop_draw(720, 720);
	assert(gkdgl_read(720, 720, rgb));
	pixel(rgb, 360, 360, 255, 255, 0);
	pixel(rgb, 360, 50, 220, 0, 0);
	pixel(rgb, 360, 670, 0, 0, 220);
	assert(gkdgl_set_chain(NULL, 0, false, err, sizeof err));
	uint32_t notice[40 * 20];
	for (int i = 0; i < 40 * 20; i++) notice[i] = 0xff00ff00;
	gkdgl_overlay_set((const uint8_t *)notice, 40, 20);
	gkdgl_overlay_draw(720, 720, (diatom_rect){340, 660, 40, 20});
	assert(gkdgl_read(720, 720, rgb));
	pixel(rgb, 360, 670, 0, 255, 0);
	assert(gkdgl_backdrop_set(NULL, 0, 0));
	gkdgl_draw(720, 720, (diatom_rect){0, 0, 720, 720}, false);
	gkdgl_backdrop_draw(720, 720);
	assert(gkdgl_read(720, 720, rgb));
	pixel(rgb, 360, 50, 40, 180, 60);
	gkdgl_shutdown();
	free(image); free(rgb);
	SDL_GL_DeleteContext(context); SDL_DestroyWindow(window); SDL_Quit();
	puts("bezel GL: transparency, aperture, BGRA, shader isolation, notice layering and clear passed");
	return 0;
}
