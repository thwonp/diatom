/* SPDX-License-Identifier: MIT */
/* Preloaded by test/recycle.py: a slow card and a slow way out, so that the moments between a game's EXIT, its
 * state on the card and the socket's end are long enough to look at. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

/* A file some library opens at every start and never closes, as the Brick's jack input was. */
__attribute__((constructor)) static void left_open(void)
{
	(void)!open("/dev/full", O_WRONLY);
}

int malloc_trim(size_t pad)
{
	(void)pad;
	usleep(400 * 1000);
	return 0;
}

int fsync(int fd)
{
	char l[64], p[1024];
	ssize_t n;

	/* "slow" in the state's name: the write outlasts the way out. Without, the other way round. */
	snprintf(l, sizeof l, "/proc/self/fd/%d", fd);
	n = readlink(l, p, sizeof p - 1);
	p[n > 0 ? n : 0] = 0;
	usleep(strstr(p, "slow") ? 1000 * 1000 : 100 * 1000);
	return (int)syscall(SYS_fsync, fd);
}
