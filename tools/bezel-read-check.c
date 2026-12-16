/* SPDX-License-Identifier: MIT */
/* Fault injection at the port seam: no renderer or third-party art. */
#include "bezel.h"
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool refuse, uploaded;
static unsigned calls;
bool diatom_port_backdrop(const uint8_t *pixels, int w, int h)
{
	calls++;
	if (!pixels) { uploaded = false; return true; }
	assert(w == 8 && h == 8);
	if (refuse) return false;
	uploaded = true;
	return true;
}

static void u32(FILE *file, uint32_t v)
{
	for (int i = 0; i < 4; i++) fputc((v >> (i * 8)) & 255, file);
}
static void fixture(const char *path, unsigned top, bool opaque_hole)
{
	FILE *file = fopen(path, "wb"); assert(file);
	fwrite("DTBZ", 1, 4, file);
	u32(file,8); u32(file,8); u32(file,0); u32(file,top); u32(file,8); u32(file,4);
	for (unsigned y=0;y<8;y++) for (unsigned x=0;x<8;x++) {
		fputc(10,file); fputc(20,file); fputc(30,file);
		fputc(y>=top && y<top+4 && !opaque_hole ? 0 : 255,file);
	}
	assert(!fclose(file));
}
int main(void)
{
	char path[] = "/tmp/diatom-bezel-read-XXXXXX";
	int fd = mkstemp(path); assert(fd >= 0); close(fd);
	diatom_rect area;
	fixture(path,2,false);
	assert(diatom_bezel_load(path,8,8) && uploaded);
	assert(diatom_bezel_aperture(&area) && area.y==2 && area.h==4);
	refuse = true;
	fixture(path,0,false);
	assert(!diatom_bezel_load(path,8,8) && uploaded);
	assert(diatom_bezel_aperture(&area) && area.y==2);
	refuse = false;
	unsigned previous = calls;
	fixture(path,0,true);
	assert(!diatom_bezel_load(path,8,8) && calls==previous);
	assert(diatom_bezel_aperture(&area) && area.y==2);
	assert(!diatom_bezel_load(path,9,8) && uploaded);
	fixture(path,0,false);
	assert(diatom_bezel_load(path,8,8));
	assert(diatom_bezel_aperture(&area) && area.y==0);
	assert(diatom_bezel_load("",8,8) && !uploaded && !diatom_bezel_aperture(&area));
	refuse = true;
	assert(!diatom_bezel_load(path,8,8) && !uploaded && !diatom_bezel_aperture(&area));
	unlink(path);
	puts("bezel reader: transactional decode/upload, rejected aperture/canvas, explicit clear and unsupported port passed");
	return 0;
}
