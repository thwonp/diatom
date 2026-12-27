/* A cable that goes into the headphone jack during a game gets its Volume
 * Limiter limit with the port's first write (TortOS plorpos-lxzb.56): the
 * ports' own gain code and main.c's ceilings, cut out by the Makefile. */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define GAIN_LEVELS 20
static int  g_level = -1;
static bool g_muted, jack;
static long gain = -1, hp = -1;
static int jack_present(void) { return jack; }
__attribute__((unused)) static int ctl_io(const char *name, long *v, int write)
{
	if (write && !strcmp(name, "Headphone Volume")) hp = *v;
	return 0;
}
static int gain_io(long *v, int write) { if (write) gain = *v; return 0; }
#include "jacktop.inc"

static int fails;
static void ck(bool ok, const char *what)
{
	printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok) fails++;
}

int main(void)
{
	(void)hp;
	g_vol_max_count = 21;
	g_vol_max = 20;
	g_vol_max_jack = 6;
	g_level = 17;
	gain_jack_poll();
	ck(g_level == 17 && gain == level_to_raw(17), "the speaker keeps its level");
	jack = true;
#ifdef TEST_BRICK
	hp = HP_CTL_QUIET;                /* the launcher's, on the plug */
#endif
	gain_jack_poll();
	ck(g_level == 6 && gain == level_to_raw(6), "a cable gets its limit with the first write");
#ifdef TEST_BRICK
	ck(hp == 0, "which takes the launcher's quiet off again");
#endif
	g_level = 9;
	gain_apply();
	ck(g_level == 9, "with it in, the launcher's max= is the one that counts");
	jack = false;
	gain_jack_poll();
	g_level = 4;
	gain_apply();
	jack = true;
	gain_apply();
	ck(g_level == 4, "a level under the limit is not raised");
	jack = false;
	gain_jack_poll();
	g_vol_max_jack = -1;
	g_level = 17;
	jack = true;
	gain_jack_poll();
	ck(g_level == 17, "no maxjack=, no limit");
	return fails != 0;
}
