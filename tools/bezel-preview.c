/* SPDX-License-Identifier: MIT */
/* Original synthetic GBA-sized test picture, not a game or a ROM. */
#include "bezel.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

int main(int argc, char **argv)
{
	diatom_port_caps caps = {0};
	diatom_rect area;
	uint32_t frame[240 * 160];
	uint8_t *rgb;
	int w, h;
	FILE *out;
	if (argc != 3) { fprintf(stderr, "usage: bezel-preview file.dtbz output.ppm\n"); return 1; }
	if (!diatom_port_init(&caps)) return 2;
	if (!diatom_bezel_load(argv[1], caps.surface_w, caps.surface_h) ||
	    !diatom_bezel_aperture(&area)) return 3;
	for (int y = 0; y < 160; y++) for (int x = 0; x < 240; x++) {
		unsigned r = 48 + x * 160 / 240, g = 72 + y * 140 / 160;
		unsigned b = ((x / 16 + y / 16) & 1) ? 160 : 96;
		frame[y * 240 + x] = r << 16 | g << 8 | b;
	}
	diatom_port_present(frame, 240, 160, 240 * 4, DIATOM_PIX_XRGB8888, area, DIATOM_FILTER_NEAREST);
	if (!diatom_port_grab(&rgb, &w, &h)) return 4;
	out = fopen(argv[2], "wb");
	if (!out) return 5;
	fprintf(out, "P6\n%d %d\n255\n", w, h);
	if (fwrite(rgb, 3, (size_t)w * h, out) != (size_t)w * h || fclose(out)) return 6;
	free(rgb);
	/* Notices remain above the persistent art, and clearing one layer does
	 * not clear the other. This uses a synthetic green notice, no fonts. */
	uint32_t notice[40 * 20];
	for (int i = 0; i < 40 * 20; i++) notice[i] = 0xff00ff00u;
	diatom_port_overlay((const uint8_t *)notice, 40, 20, 10000);
	for (int i = 0; i < 2; i++) {
		diatom_port_present(NULL, 240, 160, 240 * 4, DIATOM_PIX_XRGB8888, area, DIATOM_FILTER_NEAREST);
		if (!diatom_port_grab(&rgb, &w, &h)) return 8;
		size_t pos = ((size_t)(h - h / 24 - 10) * w + w / 2) * 3;
		bool green = rgb[pos] == 0 && rgb[pos + 1] == 255 && rgb[pos + 2] == 0;
		free(rgb);
		if (!green) return 9;
		if (i == 0) diatom_bezel_clear();
	}
	/* Reload to verify a rejected replacement preserves a live layer. */
	if (!diatom_bezel_load(argv[1], caps.surface_w, caps.surface_h)) return 10;
	/* Invalid replacement retains the persistent image and aperture. */
	if (diatom_bezel_load("/nonexistent/diatom-bezel-test", w, h) ||
	    !diatom_bezel_aperture(&area)) return 7;
	diatom_bezel_clear();
	diatom_port_shutdown();
	return 0;
}
