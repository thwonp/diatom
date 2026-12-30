/* SPDX-License-Identifier: MIT */
/* What src/main.c asks of Android's port, on top of the desktop one, for test/appleft.py: the window has no focus while
 * the file APP_UNFOCUSED names is there, and the app has just gone to the background when APP_BACKGROUND's appears. */
#include <stdlib.h>
#include <unistd.h>
#include "android_host.h"

static bool there(const char *var) { return getenv(var) && access(getenv(var), F_OK) == 0; }

bool diatom_android_unfocused(void)       { return there("APP_UNFOCUSED"); }
bool diatom_android_take_background(void) { return there("APP_BACKGROUND") && unlink(getenv("APP_BACKGROUND")) == 0; }
void diatom_android_wake_fd(int fd)       { (void)fd; }
bool diatom_android_take_resize(void)     { return false; }
bool diatom_android_hw_black(int w, int h) { (void)w; (void)h; return false; }
void diatom_android_ds_bottom(bool on)    { (void)on; }
bool diatom_android_fresh_after(void)     { return false; }
