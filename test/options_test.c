/* SPDX-License-Identifier: MIT */
/* Every core the resident registry can hold gets its own option table
 * (plorpos-a1r): bind one owner per slot, each declares an option, and each
 * must answer with its own value - including after the others have run. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "diatom.h"

static int failures;

#define CHECK(cond, what) do { \
	if (!(cond)) { printf("  FAIL %s\n", what); failures++; } \
} while (0)

void diatom_port_log(diatom_log_level lvl, const char *msg) { (void)lvl; (void)msg; }
/* Counts the OPTION lines a menu would read. */
static int option_lines;
void diatom_proto_send(const char *fmt, ...) { if (!strncmp(fmt, "OPTION\t", 7)) option_lines++; }

/* A core whose definitions die after declaring them, as melonDS DS's do (a
 * stack array, plorpos-3yv.51): built on the heap and freed, so ASan sees any
 * later read of them. */
static void declare_then_free(void)
{
	struct retro_core_option_v2_definition *d = calloc(2, sizeof *d);
	char *key = strdup("ds_opt"), *desc = strdup("Short-lived");
	char *a = strdup("a"), *b = strdup("b");

	d[0].key = key; d[0].desc = desc; d[0].default_value = a;
	d[0].values[0].value = a; d[0].values[1].value = b;
	diatom_options_define_v2(&(struct retro_core_options_v2){ NULL, d });
	free(key); free(desc); free(a); free(b); free(d);
}

int main(void)
{
	static char owners[DIATOM_MAX_RESIDENT];
	char what[64];
	int i;

	for (i = 0; i < DIATOM_MAX_RESIDENT; i++) {
		const struct retro_variable vars[] = {
			{ "core_opt", i % 2 ? "Odd; one|two" : "Even; two|one" },
			{ NULL, NULL },
		};
		const char *v;

		diatom_options_bind(&owners[i]);
		diatom_options_define_vars(vars);
		v = diatom_options_get("core_opt");
		snprintf(what, sizeof what, "core %d of %d has a table", i + 1, DIATOM_MAX_RESIDENT);
		CHECK(v && !strcmp(v, i % 2 ? "one" : "two"), what);
	}
	/* Back to the first: its table is still its own. */
	diatom_options_bind(&owners[0]);
	CHECK(diatom_options_get("core_opt") && !strcmp(diatom_options_get("core_opt"), "two"),
	      "the first core's table survives the others");

	/* Definitions that do not outlive their declaration: the next game's
	 * SETOPTION, and the menu's option list, read only Diatom's copies. */
	diatom_options_bind(&owners[1]);
	declare_then_free();
	CHECK(diatom_options_set("ds_opt", "b"), "an offered value is taken after the core freed its list");
	CHECK(!diatom_options_set("ds_opt", "c"), "an unoffered value is still refused");
	CHECK(!strcmp(diatom_options_get("ds_opt"), "b"), "the value set is the value read");
	diatom_options_emit();
	declare_then_free();             /* a second declaration reuses the slot */
	CHECK(diatom_options_set("ds_opt", "a"), "a redeclared option still offers its values");

	/* v1 definitions, as gpSP declares them: the default stands until a value is set, and only an offered one is taken. */
	{
		static const struct retro_core_option_definition v1[] = {
			{ "v1_opt", "Version one", NULL, { { "enabled", NULL }, { "disabled", NULL } }, "disabled" },
			{ NULL, NULL, NULL, { { NULL, NULL } }, NULL },
		};

		diatom_options_bind(&owners[2]);
		diatom_options_set("v1_opt", "enabled");   /* sent before the core declares, as the launcher does */
		diatom_options_define_v1(v1);
		CHECK(diatom_options_count() == 1, "a v1 declaration is kept");
		CHECK(!strcmp(diatom_options_get("v1_opt"), "enabled"), "a value sent before a v1 declaration applies");
		CHECK(!diatom_options_set("v1_opt", "on"), "a v1 option refuses a value it does not offer");
		diatom_options_clear_pending();
		diatom_options_define_v1(v1);
		CHECK(!strcmp(diatom_options_get("v1_opt"), "disabled"), "a v1 option starts at its default");
	}

	/* More options than any fixed table held: arqGBA declares 97 and a table
	 * of 96 dropped its last one on every launch (plorpos-e44w). Each one is
	 * declared, listed, and takes a value - sent before the declaration, as
	 * the launcher does, and after it, as the menu does. */
	{
		enum { N = 200 };
		static struct retro_core_option_v2_definition d[N + 1];
		static char keys[N][16];
		int k, before = 0, after = 0, applied = 0;

		for (k = 0; k < N; k++) {
			snprintf(keys[k], sizeof keys[k], "big_%03d", k);
			d[k].key = keys[k]; d[k].desc = "Many";
			d[k].values[0].value = "off"; d[k].values[1].value = "on";
			d[k].default_value = "off";
		}
		diatom_options_bind(&owners[3]);
		for (k = 0; k < N; k++) before += diatom_options_set(keys[k], "on");
		diatom_options_define_v2(&(struct retro_core_options_v2){ NULL, d });
		CHECK(before == N, "every value sent before the declaration is kept");
		CHECK(diatom_options_count() == N, "a core with 200 options keeps all of them");
		for (k = 0; k < N; k++) applied += diatom_options_get(keys[k]) && !strcmp(diatom_options_get(keys[k]), "on");
		CHECK(applied == N, "every early value applies");
		for (k = 0; k < N; k++) after += diatom_options_set(keys[k], "off");
		CHECK(after == N, "every option takes a value after the declaration");
		CHECK(diatom_options_get(keys[N - 1]) && !strcmp(diatom_options_get(keys[N - 1]), "off"),
		      "the last option reads back what was set");
		diatom_options_take_update();
		diatom_options_hold(keys[0], "on");
		CHECK(diatom_options_take_update() && !strcmp(diatom_options_get(keys[0]), "on"), "a held value is what the core reads");
		diatom_options_hold(keys[0], "on");
		CHECK(!diatom_options_take_update(), "and it is told once");
		diatom_options_hold(keys[0], NULL);
		CHECK(diatom_options_take_update() && !strcmp(diatom_options_get(keys[0]), "off"), "then what was set again");
		/* Set while another value is held (PSP Frame Skip turned on in the menu, in fast-forward): the core reads the
		 * held one, and is told of the new one when the hold ends. */
		diatom_options_hold(keys[0], "off");
		diatom_options_set(keys[0], "on");
		CHECK(diatom_options_take_update() && !strcmp(diatom_options_get(keys[0]), "off"), "a value set meanwhile stays behind the held one");
		diatom_options_hold(keys[0], NULL);
		CHECK(diatom_options_take_update() && !strcmp(diatom_options_get(keys[0]), "on"), "and is told when the hold ends");
		diatom_options_set(keys[0], "off");
		option_lines = 0;
		diatom_options_emit();
		CHECK(option_lines == N, "OPTIONS lists every one");
		diatom_options_clear_pending();
	}

	/* A change is reported until the core has read it, and not after
	 * (TortOS plorpos-lxzb.18): options sent before a launch are read inside
	 * retro_load_game, and mGBA answers a report by repainting the game. */
	{
		static const struct retro_variable vars[] = {
			{ "read_opt", "Read at load; a|b|c" }, { "late_opt", "Read when told; a|b" }, { NULL, NULL },
		};

		diatom_options_bind(&owners[4]);
		diatom_options_define_vars(vars);
		CHECK(!diatom_options_take_update(), "a first declaration is no change");

		diatom_options_set("read_opt", "b");        /* the next game's, before RUN */
		diatom_options_define_vars(vars);           /* the core declares again for it */
		CHECK(!strcmp(diatom_options_get("read_opt"), "b"), "the load reads the new value");
		diatom_options_define_vars(vars);           /* and some declare once more */
		CHECK(!diatom_options_take_update(), "a change the core read at load is not reported");

		diatom_options_set("read_opt", "c");
		diatom_options_set("late_opt", "b");
		diatom_options_define_vars(vars);
		diatom_options_get("read_opt");
		CHECK(diatom_options_take_update(), "one it did not read is still reported");
		diatom_options_define_vars(vars);
		CHECK(!diatom_options_take_update(), "and once only");
		diatom_options_clear_pending();

		diatom_options_set("read_opt", "a");        /* from the menu, the game running */
		CHECK(diatom_options_take_update(), "a change during play is reported");
		diatom_options_set("read_opt", "a");
		CHECK(!diatom_options_take_update(), "the same value again is no change");
		diatom_options_clear_pending();
	}

	if (failures) { printf("%d check(s) failed\n", failures); return 1; }
	printf("  ok   %d cores, %d tables\n", DIATOM_MAX_RESIDENT, DIATOM_MAX_RESIDENT);
	return 0;
}
