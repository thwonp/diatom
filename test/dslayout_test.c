/* SPDX-License-Identifier: MIT */
/* The DS layouts' rectangles: Focus, stacked Focus, Overlay (aspect, stretch). */
#include <stdio.h>

#include "diatom.h"

static int failures;
#define CHECK(c, w) do { if (c) printf("  ok   %s\n", w); else { printf("  FAIL %s\n", w); failures++; } } while (0)

int main(void)
{
	diatom_rect f, s;

	{
		diatom_rect o = diatom_scale_rect(DIATOM_SCALE_INTEGER_OVER, 256, 224, 0, 720, 720);
		CHECK(o.w == 768 && o.h == 672 && o.x == -24 && o.y == 24, "integer-over SNES on 720x720: 3x, 24 columns cropped a side");
		o = diatom_scale_rect(DIATOM_SCALE_INTEGER_OVER, 256, 224, 0, 1024, 768);
		CHECK(o.w == 768 && o.h == 672, "integer-over SNES on the Brick: 4x would crop 14% rows, stays 3x");
		o = diatom_scale_rect(DIATOM_SCALE_INTEGER_OVER, 240, 160, 0, 720, 720);
		CHECK(o.w == 720 && o.h == 480 && o.x == 0, "integer-over GBA on 720x720: exact 3x, nothing cropped");
		o = diatom_scale_rect(DIATOM_SCALE_INTEGER_OVER, 256, 224, 0, 1600, 1440);
		CHECK(o.w == 1792 && o.h == 1568 && o.x == -96 && o.y == -64, "integer-over SNES on the GKD 1600x1440: 7x (10.7%/8.2% crop) over integer's 6x");
		o = diatom_scale_rect(DIATOM_SCALE_INTEGER_OVER, 256, 240, 0, 1600, 1440);
		CHECK(o.w == 1536 && o.h == 1440, "integer-over NES on the GKD: 7x would crop 14% of the rows, stays 6x");
		o = diatom_scale_rect(DIATOM_SCALE_INTEGER_OVER, 512, 448, 0, 720, 720);
		CHECK(o.w == 512 && o.h == 448, "integer-over hires on 720x720: 1x, 2x crops far too much");
	}
	diatom_ds_focus_rects(1024, 768, true, &f, &s);
	CHECK(f.x == 0 && f.y == 96 && f.w == 768 && f.h == 576, "Brick top focus: 3x at the left, centred");
	CHECK(s.x == 768 && s.w == 256 && s.h == 192 && s.y == 96 + 576 - 192, "small bottom screen at the bottom-right corner");
	diatom_ds_focus_rects(1024, 768, false, &f, &s);
	CHECK(s.x == 768 && s.y == 96, "bottom focus: small top screen at the top-right corner");
	diatom_ds_focus_rects(640, 480, true, &f, &s);
	CHECK(f.w == 512 && f.h == 384 && s.w == 128 && s.h == 96 && f.x + f.w + s.w == 640, "RG35XX H: 2x + the 128 px left over");
	diatom_ds_focus_rects(720, 480, true, &f, &s);
	CHECK(f.w == 512 && f.h == 384 && s.w == 208 && s.h == 156 && f.x + f.w + s.w == 720, "RG SP / RG34xxSP: 2x + 208 px");
	diatom_ds_focus_rects(1600, 720, true, &f, &s);
	CHECK(f.h <= 720 && f.x + f.w + s.w <= 1600 && f.x > 0, "wide panel letterboxed");
	{
		diatom_rect t, bt;

		diatom_ds_rects(DIATOM_SCALE_DS_A, 256, 384, 1600, 1440, DIATOM_FILL_ASPECT, &t, &bt);
		CHECK(t.w == 1536 && t.h == 1152 && bt.w == 384 && bt.h == 288 && bt.y == 1152, "GKD Focus Top: 6x + the height left over");
		diatom_ds_rects(DIATOM_SCALE_DS_A, 256, 384, 720, 720, DIATOM_FILL_ASPECT, &t, &bt);
		CHECK(t.w == 720 && t.h == 540 && bt.w == 240 && bt.h == 180, "Rotate Focus Top: 3x does not fit, unchanged");
		diatom_ds_rects(DIATOM_SCALE_DS_TOP_OVERLAY, 256, 384, 720, 480, DIATOM_FILL_ASPECT, &t, &bt);
		CHECK(t.w == 640 && t.h == 480 && t.x == 40 && bt.w == 256 && bt.h == 192
		      && bt.x + bt.w == 680 && bt.y + bt.h == 480, "Top Overlay aspect: 4:3 fit, bottom 2/5 at the picture's corner");
		diatom_ds_rects(DIATOM_SCALE_DS_TOP_OVERLAY, 256, 384, 720, 480, DIATOM_FILL_STRETCH, &t, &bt);
		CHECK(t.x == 0 && t.y == 0 && t.w == 720 && t.h == 480 && bt.w == 288 && bt.h == 216
		      && bt.x + bt.w == 720 && bt.y + bt.h == 480, "Top Overlay stretch: panel filled, small 4:3 2/5 at its corner");
		diatom_ds_rects(DIATOM_SCALE_DS_BOTTOM_OVERLAY, 256, 384, 1024, 768, DIATOM_FILL_ASPECT, &t, &bt);
		CHECK(bt.w == 1024 && t.w == 409 && t.x + t.w == 1024 && t.y + t.h == 768, "Bottom Overlay: the top screen small");
		diatom_ds_rects(DIATOM_SCALE_DS_TOP_OVERLAY, 256, 384, 720, 720, DIATOM_FILL_ASPECT, &t, &bt);
		CHECK(t.w == 720 && t.h == 540 && t.y == 90 && bt.w == 288 && bt.h == 216
		      && bt.x + bt.w == 720 && bt.y + bt.h == 630, "Rotate Top Overlay aspect: small inside the picture, not below it");
		diatom_ds_rects(DIATOM_SCALE_DS_TOP_OVERLAY, 256, 384, 720, 720, DIATOM_FILL_STRETCH, &t, &bt);
		CHECK(t.w == 720 && t.h == 720 && t.y == 0 && bt.x + bt.w == 720 && bt.y + bt.h == 720, "Rotate Top Overlay stretch");
		diatom_ds_rects(DIATOM_SCALE_DS_TOP_OVERLAY, 256, 384, 1600, 1440, DIATOM_FILL_STRETCH, &t, &bt);
		CHECK(t.w == 1600 && t.h == 1440 && bt.w == 640 && bt.h == 480 && bt.x == 960 && bt.y == 960, "GKD Top Overlay stretch");
		diatom_ds_rects(DIATOM_SCALE_DS_A, 256, 384, 1600, 1440, DIATOM_FILL_STRETCH, &t, &bt);
		CHECK(t.w == 1536 && t.h == 1152, "Focus Top ignores stretch");
		diatom_ds_rects(DIATOM_SCALE_DS_TOP_OVERLAY, 256, 384, 720, 480, DIATOM_FILL_INTEGER, &t, &bt);
		CHECK(t.w == 512 && t.h == 384 && t.x == 104 && t.y == 48 && bt.w == 204 && bt.h == 153
		      && bt.x + bt.w == 616 && bt.y + bt.h == 432, "RG SP Top Overlay integer: 2x centred, small at its corner");
		diatom_ds_rects(DIATOM_SCALE_DS_TOP_OVERLAY, 256, 384, 1600, 1440, DIATOM_FILL_INTEGER, &t, &bt);
		CHECK(t.w == 1536 && t.h == 1152 && t.x == 32 && t.y == 144, "GKD Top Overlay integer: 6x");
	}
	{
		diatom_rect r = diatom_ds_big_rect(1024, 768, DIATOM_FILL_INTEGER);
		CHECK(r.w == 1024 && r.h == 768, "Brick integer: 4x, the whole panel");
		r = diatom_ds_big_rect(720, 720, DIATOM_FILL_INTEGER);
		CHECK(r.w == 512 && r.h == 384 && r.x == 104 && r.y == 168, "Rotate integer: 2x (3x is wider than 720)");
		r = diatom_ds_big_rect(640, 480, DIATOM_FILL_INTEGER);
		CHECK(r.w == 512 && r.h == 384, "RG35XX H integer: 2x");
		r = diatom_ds_big_rect(200, 150, DIATOM_FILL_INTEGER);
		CHECK(r.w == 200 && r.h == 150, "under 1x: falls back to 4:3 fit");
	}
	{       /* the box round the screens, for the bars (ADR-0055) */
		const diatom_rect dst = { 1, 2, 3, 4 };
		diatom_rect b;
#define BOX(mode, sw, sh, fill, split) (b = diatom_ds_box(DIATOM_SCALE_##mode, 256, 384, sw, sh, DIATOM_FILL_##fill, split, dst))
#define IS(X, Y, W, H) (b.x == X && b.y == Y && b.w == W && b.h == H)
		BOX(DS_A, 1600, 1440, ASPECT, true);
		CHECK(IS(32, 0, 1536, 1440), "box, GKD Focus Top: both screens");
		BOX(DS_A_SWAP, 1600, 1440, ASPECT, true);
		CHECK(IS(32, 0, 1536, 1440), "box, GKD Focus Bottom: the same");
		BOX(DS_B, 1600, 1440, ASPECT, true);
		CHECK(IS(320, 0, 960, 1440), "box, GKD Even Split");
		BOX(DS_A, 720, 720, ASPECT, true);
		CHECK(IS(0, 0, 720, 720), "box, Rotate Focus Top: no bar");
		BOX(DS_B, 720, 720, ASPECT, true);
		CHECK(IS(120, 0, 480, 720), "box, Rotate Even Split");
		BOX(DS_B, 480, 800, ASPECT, false);
		CHECK(IS(1, 2, 3, 4), "box, no split: the frame's own rect");
		BOX(DS_TOP, 1600, 1440, INTEGER, true);
		CHECK(IS(1, 2, 3, 4), "box, one screen: its own rect");
		BOX(ASPECT_FIT, 1600, 1440, ASPECT, true);
		CHECK(IS(1, 2, 3, 4), "box, not a DS layout: the frame's own rect");
		BOX(DS_TOP_FOCUS, 1024, 768, ASPECT, false);
		CHECK(IS(0, 96, 1024, 576), "box, Brick top focus");
		BOX(DS_BOTTOM_FOCUS, 1024, 768, ASPECT, false);
		CHECK(IS(0, 96, 1024, 576), "box, Brick bottom focus");
		BOX(DS_TOP_OVERLAY, 720, 480, ASPECT, false);
		CHECK(IS(40, 0, 640, 480), "box, RG SP overlay: the big screen");
		BOX(DS_BOTTOM_OVERLAY, 1600, 1440, INTEGER, true);
		CHECK(IS(32, 144, 1536, 1152), "box, GKD overlay, integer");
	}
	printf(failures ? "FAILED\n" : "all ok\n");
	return failures != 0;
}
