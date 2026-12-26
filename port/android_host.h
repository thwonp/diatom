/* SPDX-License-Identifier: MIT */
/* What src/main.c asks of the Android port beyond diatom_port.h: a process
 * that is a service of an app rather than a program (plorp,
 * native/include/pd_diatom.h). Only main.c, only with PLATFORM_ANDROID. */
#ifndef DIATOM_ANDROID_HOST_H
#define DIATOM_ANDROID_HOST_H

#include <stdbool.h>

/* The write end of main's wake pipe, so that a call from the app reaches a
 * main loop blocked in poll. */
void diatom_android_wake_fd(int fd);
/* True once each time the app goes to the background: pause and save. */
bool diatom_android_take_background(void);
/* True once each time the app's window loses the focus, unless it has it back: save. */
bool diatom_android_take_unfocused(void);
/* True once when the surface's size changed; the caps hold the new one. */
bool diatom_android_take_resize(void);
/* A HW core's last frame (w x h) is black; false with no such frame. */
bool diatom_android_hw_black(int w, int h);
/* The picture is the DS's bottom screen alone: a finger on it is the stylus. */
void diatom_android_ds_bottom(bool on);
bool diatom_android_fresh_after(void);   /* the game that ended wants a new process after it */

#endif
