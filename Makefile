# Diatom.
#
# Port selection is COMPILE-TIME: one binary per device, the port linked in.
# No plugin mechanism -- nobody swaps a device backend at runtime on a handheld,
# and an abstraction with no consumer is a tax (register §0).
#
#   make                 desktop build (SDL2), the development target
#   make PORT=gkd        device build for the GKD 350H Ultra (tools/fetch-gkd-sysroot.sh)
#   make PORT=brick      device build for the TrimUI Brick (TG3040); needs the
#                        cross toolchain, so run it as  tools/brick-make.sh
#   make PORT=rotate     device build for the Anbernic RG Rotate on Armbian
#                        (tools/fetch-rotate-sysroot.sh); PORT=rotate tools/brick-make.sh
#   make PORT=h700       device build for Anbernic H700 on BaseOS (tools/fetch-h700-sysroot.sh);
#                        same toolchain:  PORT=h700 tools/brick-make.sh

PORT ?= desktop

CC      ?= cc
CFLAGS  += -std=gnu11 -Wall -Wextra -Wno-unused-parameter -O2
CFLAGS  += -Iinclude -Isrc -Ivendor/rcheevos/include -Ivendor/lz4 -Ivendor/stb
# Header dependency tracking. Without it, changing a struct in diatom.h leaves
# stale objects calling through old member offsets - which on 2026-08-26 turned
# serialize_size() into a call to a different function entirely and made state
# saving report "no state" while every freshly built file was correct.
CFLAGS  += -MMD -MP
LDFLAGS +=

# Objects live under build/$(PORT)/ so host and cross builds cannot collide:
# a leftover x86 main.o in a device link fails late and confusingly.
BUILD := build/$(PORT)
# A port's own second file: the GL present path (plorpos-gkd.72), which the
# Brick uses too while a shader is set (plorpos-reo.4).
PORT_EXTRA_gkd   := port/gkd_gl.c
PORT_EXTRA_brick := port/gkd_gl.c
# The MagicX Zero 40 on oakMOSS (TortOS plorpos-auv): the Brick's port file, DIATOM_PORT_ZERO40.
PORT_SRC_zero40  := port/brick.c
PORT_EXTRA_zero40 := port/gkd_gl.c
# The MagicX Zero 28 on oakMOSS (TortOS plorpos-08c): the same, DIATOM_PORT_ZERO28.
PORT_SRC_zero28  := port/brick.c
PORT_EXTRA_zero28 := port/gkd_gl.c
# The GL window while a shader is set, as the Brick (port/h700.c).
PORT_EXTRA_h700  := port/gkd_gl.c
# The Rotate is the GKD's session (sway, PipeWire): the same port file.
PORT_SRC_rotate  := port/gkd.c
PORT_EXTRA_rotate := port/gkd_gl.c
# The RG DS runs ROCKNIX as the GKD does: the same port file.
PORT_SRC_rgds    := port/gkd.c
PORT_EXTRA_rgds  := port/gkd_gl.c
SRC   := src/main.c src/cheats.c src/pokes.c src/cheevos.c src/core.c src/env.c src/scale.c src/audio.c src/save.c src/proto.c src/options.c src/zip.c src/rewind.c src/hotkeys.c src/stylus.c src/dpadstick.c src/shot.c src/bezel.c $(or $(PORT_SRC_$(PORT)),port/$(PORT).c) $(PORT_EXTRA_$(PORT))
OBJ   := $(SRC:%.c=$(BUILD)/%.o)
BIN   := $(BUILD)/diatom
CONFORM := $(BUILD)/diatom-conform

# rcheevos, vendored under ADR-0025. Listed rather than wildcarded: a file
# appearing in vendor/ should be a decision recorded in its README, not
# something the build picks up because it happens to be on disk.
RC_DIR := vendor/rcheevos
RC_SRC := \
  $(RC_DIR)/src/rc_compat.c $(RC_DIR)/src/rc_util.c $(RC_DIR)/src/rc_version.c \
  $(RC_DIR)/src/rhash/md5.c \
  $(RC_DIR)/src/rcheevos/alloc.c $(RC_DIR)/src/rcheevos/condition.c \
  $(RC_DIR)/src/rcheevos/condset.c $(RC_DIR)/src/rcheevos/consoleinfo.c \
  $(RC_DIR)/src/rcheevos/format.c $(RC_DIR)/src/rcheevos/lboard.c \
  $(RC_DIR)/src/rcheevos/memref.c $(RC_DIR)/src/rcheevos/operand.c \
  $(RC_DIR)/src/rcheevos/rc_validate.c $(RC_DIR)/src/rcheevos/richpresence.c \
  $(RC_DIR)/src/rcheevos/runtime.c $(RC_DIR)/src/rcheevos/runtime_progress.c \
  $(RC_DIR)/src/rcheevos/trigger.c $(RC_DIR)/src/rcheevos/value.c
RC_OBJ := $(RC_SRC:%.c=$(BUILD)/%.o)

# Someone else's code, compiled on its own terms. -Wall -Wextra is a rule this
# project holds itself to; applying it to a dependency only produces noise that
# cannot be fixed here, because vendor/rcheevos/README.md forbids patching -
# a local fix there goes invisible at the next update.
#
# -DRC_DISABLE_LUA is not a preference: rich presence is the only thing that
# wants Lua, Diatom has no Lua, and upstream's own package sets the same define.
RC_CFLAGS := -std=gnu11 -O2 -MMD -MP -DRC_DISABLE_LUA \
             -I$(RC_DIR)/include -I$(RC_DIR)/src
$(RC_OBJ): CFLAGS := $(RC_CFLAGS)

# lz4 (vendor/lz4/README.md): the rewind ring's and the state files' compressor. Same terms as
# rcheevos above - compiled on its own flags, never patched.
LZ4_DIR := vendor/lz4
LZ4_OBJ := $(BUILD)/$(LZ4_DIR)/lz4.o
$(LZ4_OBJ): CFLAGS := -std=gnu11 -O2 -MMD -MP

# stb_image_write (vendor/stb/README.md): the screenshot hotkey's PNG encoder.
# Same terms - its own flags, the header never patched.
STB_DIR := vendor/stb
STB_OBJ := $(BUILD)/$(STB_DIR)/stb_image_write.o
$(STB_OBJ): CFLAGS := -std=gnu11 -O2 -MMD -MP -I$(STB_DIR)

ifeq ($(PORT),desktop)
  # sdl2-config ships with SDL2 itself; pkg-config is a separate install and is
  # not always present. Prefer the one that comes with the dependency.
  SDL_CFLAGS := $(shell sdl2-config --cflags 2>/dev/null || pkg-config --cflags sdl2 2>/dev/null)
  SDL_LIBS   := $(shell sdl2-config --libs   2>/dev/null || pkg-config --libs   sdl2 2>/dev/null)
  ifeq ($(strip $(SDL_LIBS)),)
    $(error SDL2 not found: install it, or put sdl2-config/pkg-config on PATH)
  endif
  CFLAGS  += $(SDL_CFLAGS)
  LDFLAGS += $(SDL_LIBS) -lm
  # dlopen lives in libc on macOS and on modern glibc; -ldl is harmless where
  # it exists and absent where it does not.
  ifeq ($(shell uname -s),Linux)
    LDFLAGS += -ldl -lpthread
  endif
endif

ifeq ($(PORT),h700)
  # The SDL2 TortOS ships on the card, built from source with its mali
  # driver and gamepad patch: TortOS mk/fetch-h700-sysroot.sh, which
  # tools/fetch-h700-sysroot.sh runs into sysroot/h700.
  CROSS   ?= aarch64-linux-gnu-
  CC       = $(CROSS)gcc
  SYSROOT ?= sysroot/h700
  ifeq ($(wildcard $(SYSROOT)/usr/lib/libSDL2.so),)
    $(error h700 sysroot missing: run tools/fetch-h700-sysroot.sh)
  endif
  CFLAGS  += -I$(SYSROOT)/usr/include/SDL2 -D_REENTRANT
  # TortOS plorpos-0spp.2: a fresh resident after a game that leaves more than
  # 96 MB anon - a GLES core (the Mali driver's own ~35 MB), armN64, PPSSPP,
  # Flycast (whose retro_init alone keeps 35 MB). Measured 2026-11-29 on the
  # RG SP: fresh 39 MB, after PS1 or GBA 68 MB, after a GL game 104 MB.
  CFLAGS  += -DDIATOM_RECYCLE_ANON_KB=98304
  # Resident cores: 32 on every premapping port (TortOS plorpos-881.6). The
  # cards reached 17 (gambatte + armgba defaults, PokeDaisy GBA/GBC/DS): the
  # 17th was refused, and its games fell back to a one-shot diatom - no
  # hotkeys, no autostop. An entry is a dlopen handle and a path; the mapped
  # pages are page cache.
  CFLAGS  += -DDIATOM_MAX_RESIDENT=32
  CFLAGS  += -DDIATOM_REWIND_BUDGET_BYTES='(128u * 1024 * 1024)' \
             -DDIATOM_REWIND_CAPTURE_EVERY=0 -DDIATOM_REWIND_MAX_DEPTH=1800
  # The SP's panel runs at ~59.6 Hz, below most cores: play is paced by the
  # panel (every frame shown, ~0.8% slow) - diatom_port_pace.
  CFLAGS  += -DDIATOM_PORT_PACED
  # A heavy scene (DS 3D) can need core + 6 ms blit > the panel's 16.8 ms: skip
  # the blit then (main.c, TortOS plorpos-reo.21.7).
  CFLAGS  += -DDIATOM_PORT_FRAMESKIP
  LDFLAGS += -L$(SYSROOT)/usr/lib -Wl,-rpath-link,$(SYSROOT)/usr/lib
  LDFLAGS += -lSDL2 -lm -ldl -lpthread
endif
ifeq ($(PORT),miyoo)
  # Miyoo Mini Flip (TortOS plorpos-f1p): 32-bit ARM, glibc 2.28, 128 MB, no
  # GPU. Built in TortOS's miyoo-toolchain image (Debian buster armhf). No SDL:
  # fb0 and MI_AO directly (port/miyoo.c). Resident cores and rewind are cut to
  # what 101 MB shared with the launcher and Muse allows - G2 measures it.
  CROSS   ?= arm-linux-gnueabihf-
  CC       = $(CROSS)gcc
  CFLAGS  += -marm -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard
  CFLAGS  += -DDIATOM_MAX_RESIDENT=16 -DDIATOM_NO_PREMAP
  # plorpos-f1p.96: a locked frame with no new picture waits for a vsync in the port, not in a sleep.
  CFLAGS  += -DDIATOM_PORT_DUPE_VSYNC
  # plorpos-f1p.45: re-exec the resident between games when it retains more
  # than this much anon (core .bss that malloc_trim cannot return).
  CFLAGS  += -DDIATOM_RECYCLE_ANON_KB=4096
  # plorpos-f1p.45: no rewind for a core whose state is bigger than this (PS1).
  CFLAGS  += -DDIATOM_REWIND_MAX_STATE_BYTES='(2u * 1024 * 1024)'
  CFLAGS  += -DDIATOM_REWIND_BUDGET_BYTES='(8u * 1024 * 1024)'
  # Rewind starts OFF, as on every other port: the launcher's rewindspeed
  # defaults to 0 but its SETREWINDSPEED follows RUN and did not always win, so
  # PS1 ran with a 15-frame capture, +27 MB, and was OOM-killed after a big
  # shelf browse (plorpos-f1p.40).
  CFLAGS  += -DDIATOM_REWIND_CAPTURE_EVERY=0
  # Tell a core its frame is late (and skip the blit) when the loop is more
  # than 14 ms behind: snes9x2010's frameskip=auto reads that signal, so Star
  # Fox's Super FX scenes drop draws without touching emulation timing
  # (plorpos-f1p.28). Measured on the Flip: 8 ms skipped 6% of Donkey Kong
  # Country's draws although it held speed; 14 ms skips none there and still
  # holds Star Fox at 60.09 fps (4% of draws skipped).
  CFLAGS  += -DDIATOM_PORT_FRAMESKIP -DDIATOM_FRAMESKIP_DEFAULT_MS=14.0
  # Vertical arcade games: turn the frame when the core asks (SET_ROTATION), plorpos-f1p.33.
  CFLAGS  += -DDIATOM_PORT_SOFTROTATE
  LDFLAGS += -lm -ldl -lpthread
endif
ifneq ($(filter brick zero40 zero28,$(PORT)),)
  # The MagicX boards on oakMOSS: same A133P, GE8300, disp2 fbdev and TrimUI
  # SDL2 (oakMOSS ships it in /usr/magicx/lib); the pad, the sticks and the
  # panel differ (port/brick.c).
  ifeq ($(PORT),zero40)
    CFLAGS += -DDIATOM_PORT_OAKMOSS -DDIATOM_PORT_ZERO40
  endif
  ifeq ($(PORT),zero28)
    CFLAGS += -DDIATOM_PORT_OAKMOSS -DDIATOM_PORT_ZERO28
  endif
  # TrimUI Brick (TG3040) - ADR-0012. Stock Debian cross-compiler; SDL2 is the
  # device's own library plus version-matched upstream headers, assembled into
  # sysroot/brick by tools/fetch-brick-sysroot.sh and never committed.
  # Its GL swap waits for vsync and its blit is ~2 ms: in FF only frames the
  # panel can show are drawn and presented (main.c DIATOM_FF_SHOW_US).
  CFLAGS  += -DDIATOM_PORT_FF_SKIP
  # A busy frame can miss its deadline by the 5 ms blit; skip the blit then
  # (main.c, TortOS plorpos-reo.21). Only measured on this port.
  CFLAGS  += -DDIATOM_PORT_FRAMESKIP
  CROSS   ?= aarch64-linux-gnu-
  CC       = $(CROSS)gcc
  SYSROOT ?= sysroot/brick
  ifeq ($(wildcard $(SYSROOT)/usr/trimui/lib/libSDL2.so),)
    $(error brick sysroot missing: run tools/fetch-brick-sysroot.sh)
  endif
  CFLAGS  += -I$(SYSROOT)/usr/include/SDL2 -D_REENTRANT
  # Resident cores: 16, as on the GKD. Since plorpos-reo the Brick ships all
  # nine cores, and the ninth was refused at 8 (plorpos-gkd.83.12).
  CFLAGS  += -DDIATOM_MAX_RESIDENT=32
  # Rewind as on the GKD - a snapshot every 5 frames, 1800 entries, ~30 s of
  # hold - on half its budget (plorpos-gkd.38). 128 MiB against ~600 MB free
  # in a game; only PlayStation (~110 KB a delta) reaches it, at ~1160
  # entries, ~19 s. The ring is freed at the end of every game.
  CFLAGS  += -DDIATOM_REWIND_BUDGET_BYTES='(128u * 1024 * 1024)' \
             -DDIATOM_REWIND_CAPTURE_EVERY=0 -DDIATOM_REWIND_MAX_DEPTH=1800
  LDFLAGS += -L$(SYSROOT)/usr/trimui/lib -Wl,-rpath-link,$(SYSROOT)/usr/trimui/lib
  # Explicit -ldl/-lpthread: the toolchain's glibc 2.31 predates their merge
  # into libc proper (2.34).
  LDFLAGS += -lSDL2 -lm -ldl -lpthread
endif

ifeq ($(PORT),gkd)
  # GKD 350H Ultra on vendor ROCKNIX. Same toolchain as the Brick (its glibc
  # 2.31 is the floor; the device runs 2.40); SDL2 2.32.6 from the device via
  # tools/fetch-gkd-sysroot.sh. Built with tools/brick-make.sh, PORT=gkd.
  CROSS   ?= aarch64-linux-gnu-
  CC       = $(CROSS)gcc
  SYSROOT ?= sysroot/gkd
  ifeq ($(wildcard $(SYSROOT)/usr/lib/libSDL2.so),)
    $(error gkd sysroot missing: run tools/fetch-gkd-sysroot.sh)
  endif
  CFLAGS  += -I$(SYSROOT)/usr/include/SDL2 -D_REENTRANT
  # Rewind (ADR-0034, revisited): 256 MiB of compressed history against
  # ~1.5 GB free in a game (plorpos-gkd.38), a snapshot every 5 frames so
  # rewind plays at 5x. Since LZ4 (plorpos-gkd.59) the 1800-entry cap binds
  # first for every system: ~30 s of hold, ~150 s of play. PlayStation comes
  # closest to the budget (~180 MB at the cap, measured in flight). The build
  # default is off (plorpos-3yv.93): the launcher's SETREWINDSPEED turns it on
  # per run (5 = 5x), and a one-shot run (a PortMaster port) has no rewind.
  CFLAGS  += -DDIATOM_REWIND_BUDGET_BYTES='(256u * 1024 * 1024)' \
             -DDIATOM_REWIND_CAPTURE_EVERY=0 -DDIATOM_REWIND_MAX_DEPTH=1800
  # Resident cores: 16, not the Brick's 8. The GKD has nine cores today and
  # PICO-8's fake08 was the one refused at 8 (plorpos-gkd.50.2). Each stays
  # mapped once played; FBNeo, the largest, is ~38 MB against ~1.5 GB free.
  CFLAGS  += -DDIATOM_MAX_RESIDENT=32
  LDFLAGS += -L$(SYSROOT)/usr/lib -Wl,-rpath-link,$(SYSROOT)/usr/lib
  # The device's libSDL2 was built against glibc 2.40 and references 2.34+
  # symbols (dlerror@GLIBC_2.34) that this toolchain's 2.31 cannot resolve.
  # Those are SDL's own needs, met by the device at runtime; diatom's own
  # references are still checked against 2.31.
  LDFLAGS += -Wl,--allow-shlib-undefined
  LDFLAGS += -lSDL2 -lm -ldl -lpthread
endif

ifeq ($(PORT),rgds)
  # Anbernic RG DS (RK3566-class, 4x A55, 3 GB) on ROCKNIX (TortOS
  # plorpos-rgds): port/gkd.c built with DIATOM_PORT_RGDS, against the RG DS's
  # own SDL2 (TortOS mk/fetch-rgds-sysroot.sh, copied to sysroot/rgds). The
  # GKD's budgets: ~2.5 GB free idle.
  CROSS   ?= aarch64-linux-gnu-
  CC       = $(CROSS)gcc
  SYSROOT ?= sysroot/rgds
  ifeq ($(wildcard $(SYSROOT)/usr/lib/libSDL2.so),)
    $(error rgds sysroot missing: copy TortOS's sysroot-rgds/usr to sysroot/rgds/usr)
  endif
  CFLAGS  += -I$(SYSROOT)/usr/include/SDL2 -D_REENTRANT -DDIATOM_PORT_RGDS
  CFLAGS  += -DDIATOM_REWIND_BUDGET_BYTES='(256u * 1024 * 1024)' \
             -DDIATOM_REWIND_CAPTURE_EVERY=0 -DDIATOM_REWIND_MAX_DEPTH=1800
  CFLAGS  += -DDIATOM_MAX_RESIDENT=32
  LDFLAGS += -L$(SYSROOT)/usr/lib -Wl,-rpath-link,$(SYSROOT)/usr/lib
  LDFLAGS += -Wl,--allow-shlib-undefined
  LDFLAGS += -lSDL2 -lm -ldl -lpthread
endif

ifeq ($(PORT),rotate)
  # Anbernic RG Rotate (Unisoc T618, 2x A75 + 6x A55, 2.3 GB) on Armbian
  # trixie: port/gkd.c built with DIATOM_PORT_ROTATE, against trixie's own
  # SDL2 (tools/fetch-rotate-sysroot.sh). Same toolchain as the Brick.
  CROSS   ?= aarch64-linux-gnu-
  CC       = $(CROSS)gcc
  SYSROOT ?= sysroot/rotate
  ifeq ($(wildcard $(SYSROOT)/usr/lib/libSDL2.so),)
    $(error rotate sysroot missing: run tools/fetch-rotate-sysroot.sh)
  endif
  CFLAGS  += -I$(SYSROOT)/usr/include/SDL2 -idirafter $(SYSROOT)/usr/include -D_REENTRANT
  CFLAGS  += -DDIATOM_PORT_ROTATE
  # The GKD's budgets: ~2 GB free idle (sway and PipeWire included).
  CFLAGS  += -DDIATOM_REWIND_BUDGET_BYTES='(256u * 1024 * 1024)' \
             -DDIATOM_REWIND_CAPTURE_EVERY=0 -DDIATOM_REWIND_MAX_DEPTH=1800
  CFLAGS  += -DDIATOM_MAX_RESIDENT=32
  LDFLAGS += -L$(SYSROOT)/usr/lib -Wl,-rpath-link,$(SYSROOT)/usr/lib
  LDFLAGS += -Wl,--allow-shlib-undefined
  LDFLAGS += -lSDL2 -lm -ldl -lpthread
  LDFLAGS += -lasound   # the mic thread, through PipeWire's ALSA plugin
endif

# Sanitizers for the host tests, where the host has their runtimes: a machine
# without libasan/libubsan/libtsan (Fedora ships them as separate packages)
# links nothing at all, and `make check` stopped at the first test. There the
# tests build and run unsanitized, and `make check` says so.
SAN_AU := $(shell echo 'int main(void){return 0;}' | cc -x c -fsanitize=address,undefined -o /dev/null - 2>/dev/null && echo -fsanitize=address,undefined)
SAN_T  := $(shell echo 'int main(void){return 0;}' | cc -x c -fsanitize=thread -o /dev/null - 2>/dev/null && echo -fsanitize=thread)
$(if $(findstring check,$(MAKECMDGOALS)),$(if $(and $(SAN_AU),$(SAN_T)),,$(info note: host lacks sanitizer runtime(s); tests that use them run unsanitized)))

.PHONY: all clean check check-seam check-proto check-port check-register check-register-diff \
        check-corefacts check-cheevos stub run-stub tools probes hooks

all: $(BIN)

# BELOW `all`, not above it: the first target in a makefile is the default
# goal, and putting this at the top quietly made `make` mean `make hooks`.
# It runs git, which the build container has no copy of, so the device build
# failed with "git: No such file or directory" and nothing pointed at why.
#
# A worktree is a checkout of TRACKED files of TRACKED files, so CLAUDE.md stays behind in the
# main tree and a worktree session starts without the working agreement at all.
# git runs post-checkout after `git worktree add`, and hooks come from the
# shared common dir, so this is a one-time install per clone.
hooks:
	git config core.hooksPath tools/hooks
	@echo "hooks: post-checkout will copy CLAUDE.md into new worktrees"


# Measurement instruments (tools/). Not part of the frontend, never linked into
# it, and deliberately not built by `all`. Cores and ROMs are supplied locally;
# see tools/README.md.
TOOLS_DIR := $(BUILD)/tools
TOOLS     := $(TOOLS_DIR)/envlog $(TOOLS_DIR)/rssprobe $(TOOLS_DIR)/resampleprobe
TOOL_CFLAGS := -std=gnu11 -Wall -Wextra -Wno-unused-parameter -O1 -Isrc -I$(TOOLS_DIR)

tools: $(TOOLS)

$(TOOLS_DIR)/env_names.h: src/libretro.h tools/gen_env_names.py
	@mkdir -p $(TOOLS_DIR)
	python3 tools/gen_env_names.py src/libretro.h > $@

$(TOOLS_DIR)/envlog: tools/envlog.c $(TOOLS_DIR)/env_names.h
	@mkdir -p $(TOOLS_DIR)
	$(CC) $(TOOL_CFLAGS) -o $@ $< $(TOOL_LDFLAGS)

$(TOOLS_DIR)/resampleprobe: tools/resampleprobe.c src/audio.c
	@mkdir -p $(TOOLS_DIR)
	$(CC) $(TOOL_CFLAGS) -Iinclude -o $@ $^ -lm $(TOOL_LDFLAGS)

$(TOOLS_DIR)/rssprobe: tools/rssprobe.c
	@mkdir -p $(TOOLS_DIR)
	$(CC) $(TOOL_CFLAGS) -o $@ $< $(TOOL_LDFLAGS)

ifeq ($(shell uname -s),Linux)
  TOOL_LDFLAGS += -ldl
endif

# Device probes. Every number they produce is cited by an ADR, which is exactly
# why they are versioned rather than left in a temp directory: an unverifiable
# measurement is the drift this project exists to avoid (practice 7).
#
# They only build for PORT=brick - they use linux/fb.h, the device's SDL2, or
# both, and their results only mean anything on the hardware they measure.
#
#   tools/brick-make.sh probes
PROBE_SRC := savprobe wprobe sigprobe pantest holdfb warmprobe protodrive blitprobe
PROBES    := $(addprefix $(TOOLS_DIR)/,$(PROBE_SRC)) $(TOOLS_DIR)/eglpresent \
             $(TOOLS_DIR)/btaudio $(TOOLS_DIR)/coreprobe

probes: $(PROBES)

# What each shader costs on the GPU (plorpos-gkd.72.1). Desktop or GKD:
#   tools/brick-make.sh PORT=gkd shaderbench
.PHONY: shaderbench
shaderbench: $(TOOLS_DIR)/shaderbench

$(TOOLS_DIR)/shaderbench: tools/shaderbench.c port/gkd_gl.c port/gkd_gl.h
	@mkdir -p $(TOOLS_DIR)
	$(CC) $(TOOL_CFLAGS) -Iinclude -Iport $(filter -I% -D_%,$(CFLAGS)) -o $@ \
		tools/shaderbench.c port/gkd_gl.c $(LDFLAGS)

# fbdev <-> EGL window, in one process, back and forth (plorpos-reo.4.1):
#   tools/brick-make.sh glswitch
.PHONY: glswitch
glswitch: $(TOOLS_DIR)/glswitch

$(TOOLS_DIR)/glswitch: tools/glswitch.c port/gkd_gl.c port/gkd_gl.h
	@mkdir -p $(TOOLS_DIR)
	$(CC) $(TOOL_CFLAGS) -Iinclude -Iport $(filter -I% -D_%,$(CFLAGS)) -o $@ \
		tools/glswitch.c port/gkd_gl.c $(LDFLAGS)

$(TOOLS_DIR)/savprobe: tools/savprobe.c
	@mkdir -p $(TOOLS_DIR)
	$(CC) $(TOOL_CFLAGS) -o $@ $< $(TOOL_LDFLAGS)

# Needs libdl: the whole point is dlopen.
$(TOOLS_DIR)/coreprobe: tools/coreprobe.c
	@mkdir -p $(TOOLS_DIR)
	$(CC) $(TOOL_CFLAGS) -o $@ $< -ldl

$(TOOLS_DIR)/%: tools/%.c
	@mkdir -p $(TOOLS_DIR)
	$(CC) $(TOOL_CFLAGS) -o $@ $<

$(TOOLS_DIR)/eglpresent: tools/eglpresent.c
	@mkdir -p $(TOOLS_DIR)
	$(CC) $(TOOL_CFLAGS) $(CFLAGS) -o $@ $< $(LDFLAGS)

# Does SDL's audio path drive a named ALSA sink on this device? The frontend
# opens a bluealsa PCM cleanly and it then carries nothing, while aplay to the
# same device works - so this is the smallest thing that separates SDL from the
# sink. It also times the close, which is where the frame loop hung.
$(TOOLS_DIR)/btaudio: tools/btaudio.c
	@mkdir -p $(TOOLS_DIR)
	$(CC) $(TOOL_CFLAGS) $(CFLAGS) -o $@ $< $(LDFLAGS)

# A libretro core that is not an emulator, so Diatom can be exercised end to end
# with no third-party binary present. See test/stubcore.c.
STUB := $(BUILD)/stubcore.so

stub: $(STUB)

$(STUB): test/stubcore.c
	@mkdir -p $(BUILD)
	$(CC) -std=gnu11 -Wall -Wextra -Wno-unused-parameter -O2 -Isrc \
	      -shared -fPIC -o $@ $< -lm

run-stub: $(BIN) $(STUB)
	./$(BIN) --core $(STUB)

$(BIN): $(OBJ) $(RC_OBJ) $(LZ4_OBJ) $(STB_OBJ)
	@mkdir -p $(BUILD)
	$(CC) -o $@ $(OBJ) $(RC_OBJ) $(LZ4_OBJ) $(STB_OBJ) $(LDFLAGS)

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

# The seam test from ADR-0007, mechanized. A port that includes libretro.h can
# no longer be built without a core, which destroys the reason the desktop
# backend exists. Cheap to check, so check it.
# Two mechanical checks, both guarding a rule that decays the moment nothing
# fails when it is broken. check-seam has held since day one for exactly that
# reason; the register drifted 418 -> 992 lines in three days because nothing
# ever complained.
check: check-seam check-register check-corefacts check-rates check-cheevos check-proto check-port check-stateplane check-cheats check-bezel check-rewind check-stylus check-finger check-dpadstick check-dslayout check-replace check-pacedebt check-audiopace check-lateframes check-recycle check-appleft check-options check-statecompat check-rtc check-mbc2 check-padfold check-savefail check-outgate check-jacktop check-gkdvol

# Does a RetroAchievements address reach the byte it names? Offline, needs no
# core and no ROM, and links only cheevos.c plus the vendored runtime - so it
# belongs in `check` rather than beside the conformance suite. It is also the
# only thing that fails if the vendored library is updated and the mapping
# stops agreeing with it.
CHEEVOS_TEST := $(BUILD)/cheevos-test

check-cheevos: $(CHEEVOS_TEST)
	@./$(CHEEVOS_TEST)

$(CHEEVOS_TEST): test/cheevos_test.c src/cheevos.c $(RC_OBJ)
	@mkdir -p $(BUILD)
	$(CC) -std=gnu11 -Wall -Wextra -Wno-unused-parameter -O2 \
	      -Iinclude -Isrc -I$(RC_DIR)/include -DRC_DISABLE_LUA \
	      -o $@ test/cheevos_test.c src/cheevos.c $(RC_OBJ) -lm

# The rewind ring against a fake core (plorpos-gkd.59): every restore checked
# byte for byte. Built twice - the worker thread is half of what is tested, so
# TSan, plus ASan/UBSan for the ring arithmetic. A small ring, so the budget
# and the entry cap are both reachable in a few hundred 4 KiB captures. Uses
# the host compiler whatever PORT is: it is a desktop check, like the others.
REWIND_TEST_FLAGS := -std=gnu11 -Wall -Wextra -Wno-unused-parameter -O1 -g \
  -Iinclude -Isrc -I$(LZ4_DIR) -DDIATOM_REWIND_BUDGET_BYTES='(64u * 1024)' \
  -DDIATOM_REWIND_MAX_DEPTH=40 -DDIATOM_REWIND_TEST_HOOK=rewind_test_hook
REWIND_TEST_SRC := test/rewind_test.c src/rewind.c $(LZ4_DIR)/lz4.c

check-rewind: $(BUILD)/rewind-test-asan $(BUILD)/rewind-test-tsan
	@./$(BUILD)/rewind-test-asan
	@TSAN_OPTIONS=halt_on_error=1 ./$(BUILD)/rewind-test-tsan

$(BUILD)/rewind-test-asan: $(REWIND_TEST_SRC) src/rewind.h
	@mkdir -p $(BUILD)
	cc $(REWIND_TEST_FLAGS) $(SAN_AU) -fno-sanitize-recover=all \
	   -o $@ $(REWIND_TEST_SRC) -lpthread

$(BUILD)/rewind-test-tsan: $(REWIND_TEST_SRC) src/rewind.h
	@mkdir -p $(BUILD)
	cc $(REWIND_TEST_FLAGS) $(SAN_T) -o $@ $(REWIND_TEST_SRC) -lpthread
.PHONY: check-rewind

# One option table per core the registry can hold, at the ports' 16
# (plorpos-a1r). Host compiler.
# Cross-version state loading: save.c's allowlist, rollback, toast and the
# `.loading` marker, against a fake core. Host compiler.
# The second build is Android's: its saving lock, a crash during a write, another core's state.
check-statecompat: $(BUILD)/statecompat-test $(BUILD)/statecompat-test-android
	@./$(BUILD)/statecompat-test
	@./$(BUILD)/statecompat-test-android

$(BUILD)/statecompat-test: test/statecompat_test.c src/save.c src/diatom.h $(LZ4_DIR)/lz4.c
	@mkdir -p $(BUILD)
	cc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -O1 -g -Iinclude -Isrc -I$(LZ4_DIR) $(SAN_AU) \
	   -fno-sanitize-recover=all -o $@ test/statecompat_test.c src/save.c $(LZ4_DIR)/lz4.c -lpthread

$(BUILD)/statecompat-test-android: test/statecompat_test.c src/save.c src/diatom.h $(LZ4_DIR)/lz4.c
	@mkdir -p $(BUILD)
	cc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -O1 -g -DPLATFORM_ANDROID -Iinclude -Isrc -I$(LZ4_DIR) $(SAN_AU) \
	   -fno-sanitize-recover=all -o $@ test/statecompat_test.c src/save.c $(LZ4_DIR)/lz4.c -lpthread
.PHONY: check-statecompat

# No USB DAC or headset is opened before it has its level (TortOS plorpos-lxzb.48).
check-outgate: $(BUILD)/outgate-test-brick $(BUILD)/outgate-test-h700
	@./$(BUILD)/outgate-test-brick
	@./$(BUILD)/outgate-test-h700

OUTGATE_brick = /^\#define CODEC_PCM/p; /^static bool audio_open(/,/^}/p; /^bool diatom_port_audio_set/,/^}/p; /^void diatom_port_audio_get/,/^}/p
OUTGATE_h700  = /^static SDL_AudioDeviceID audio_open_id/,/^}/p; /^static bool audio_open(/,/^}/p
$(BUILD)/outgate-test-brick $(BUILD)/outgate-test-h700: $(BUILD)/outgate-test-%: test/outgate_test.c port/%.c port/outgate.h
	@mkdir -p $(BUILD)/outgate-$*
	sed -n '$(OUTGATE_$*)' port/$*.c > $(BUILD)/outgate-$*/outgate_port.inc
	cc -std=gnu11 -Wall -Wextra -O1 -g -DTEST_$(if $(filter brick,$*),BRICK,H700) -I$(BUILD)/outgate-$* \
	   -DOUTGATE_FILE='"$(BUILD)/outgate-$*/ok"' -o $@ test/outgate_test.c
.PHONY: check-outgate

# A cable into the headphone jack during a game: its limit at once, and when a DAC is pulled with one
# in (TortOS plorpos-lxzb.56 .61).
check-jacktop: $(BUILD)/jacktop-test-brick $(BUILD)/jacktop-test-h700
	@./$(BUILD)/jacktop-test-brick
	@./$(BUILD)/jacktop-test-h700

$(BUILD)/jacktop-test-brick $(BUILD)/jacktop-test-h700: $(BUILD)/jacktop-test-%: test/jacktop_test.c port/%.c src/main.c
	@mkdir -p $(BUILD)/jacktop-$*
	sed -n '/^static int g_vol_max /,/^int diatom_volume_top_jack/p' src/main.c > $(BUILD)/jacktop-$*/jacktop.inc
	sed -n '/^\#define [A-Z_]*\(GAIN\|HP\|SPK\|SPEAKER\)_[A-Z_]* /p; /^static int gain_\(top\|bot\)(void)/p; /^static int level_to_raw(/,/^}/p; /^static int g_jack_was/,/^static void osd_show/p' port/$*.c \
	      | sed '/^\#define GAIN_LEVELS/d; /^static void osd_show/d' >> $(BUILD)/jacktop-$*/jacktop.inc
	cc -std=gnu11 -Wall -Wextra -O1 -g $(if $(filter brick,$*),-DTEST_BRICK) -I$(BUILD)/jacktop-$* -o $@ test/jacktop_test.c
.PHONY: check-jacktop

# A .rtc in another Game Boy core's layout is converted (TortOS plorpos-dntd), and one dated after the
# console's clock is stood in for (plorpos-lxzb.35). Host compiler.
check-rtc: $(BUILD)/rtc-test
	@./$(BUILD)/rtc-test

$(BUILD)/rtc-test: test/rtc_test.c src/rtcfile.h src/save.c src/diatom.h $(LZ4_DIR)/lz4.c
	@mkdir -p $(BUILD)
	cc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -O1 -g -Iinclude -Isrc -I$(LZ4_DIR) $(SAN_AU) \
	   -fno-sanitize-recover=all -o $@ test/rtc_test.c src/save.c $(LZ4_DIR)/lz4.c -lpthread
.PHONY: check-rtc

# An MBC2 cartridge's save in the other cores' layout is converted, every other save is not (TortOS
# plorpos-8ans). With core.c, for a zipped ROM's header. Host compiler.
check-mbc2: $(BUILD)/mbc2-test
	@./$(BUILD)/mbc2-test

$(BUILD)/mbc2-test: test/mbc2_test.c src/save.c src/core.c src/zip.c src/diatom.h $(LZ4_DIR)/lz4.c
	@mkdir -p $(BUILD)
	cc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -O1 -g -Iinclude -Isrc -I$(LZ4_DIR) $(SAN_AU) \
	   -fno-sanitize-recover=all -o $@ test/mbc2_test.c src/save.c src/core.c src/zip.c $(LZ4_DIR)/lz4.c -lpthread -ldl -lm
.PHONY: check-mbc2

# A write the card refuses leaves the old save there and is tried again, and a state the core refuses
# leaves the battery save alone (TortOS plorpos-b94k.60). Host compiler.
check-savefail: $(BUILD)/savefail-test
	@./$(BUILD)/savefail-test

$(BUILD)/savefail-test: test/savefail_test.c src/save.c src/replace.h src/diatom.h $(LZ4_DIR)/lz4.c
	@mkdir -p $(BUILD)
	cc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -O1 -g -Iinclude -Isrc -I$(LZ4_DIR) $(SAN_AU) \
	   -fno-sanitize-recover=all -DNOTSAVED_FILE='"$(BUILD)/notsaved"' -o $@ test/savefail_test.c src/save.c $(LZ4_DIR)/lz4.c -lpthread
.PHONY: check-savefail

# port/gkd.c's volume worker, its own lines, on a made-up wpctl
# (test/gkdvol_test.c; TortOS plorpos-lxzb.49).
check-gkdvol: $(BUILD)/gkdvol-test
	@$(BUILD)/gkdvol-test

$(BUILD)/gkdvol-test: test/gkdvol_test.c port/gkd.c
	@mkdir -p $(BUILD)/gkdvol
	sed -n '/^static pthread_t  *g_vol_thread/,/^static int bright_nearest/p; /^static void gain_nudge(int dir)$$/,/^}/p' port/gkd.c \
	      | sed '/^static int bright_nearest/d' > $(BUILD)/gkdvol/gkdvol.inc
	cc -std=gnu11 -Wall -Wextra -D_GNU_SOURCE -O1 -g -pthread -I$(BUILD)/gkdvol -o $@ test/gkdvol_test.c
.PHONY: check-gkdvol

check-options: $(BUILD)/options-test
	@./$(BUILD)/options-test

$(BUILD)/options-test: test/options_test.c src/options.c src/diatom.h
	@mkdir -p $(BUILD)
	cc -std=gnu11 -Wall -Wextra -O1 -g -Iinclude -Isrc $(SAN_AU) \
	   -fno-sanitize-recover=all -DDIATOM_MAX_RESIDENT=16 -o $@ test/options_test.c src/options.c
.PHONY: check-options

# Turbo Assign's decisions (ADR-0045), on a fake clock. Host compiler.

# Stylus Mode's cursor (TortOS plorpos-reo.21), on a fake clock. Host compiler.
check-stylus: $(BUILD)/stylus-test
	@./$(BUILD)/stylus-test

$(BUILD)/stylus-test: test/stylus_test.c src/stylus.c src/stylus.h
	@mkdir -p $(BUILD)
	cc -std=gnu11 -Wall -Wextra -O1 -g -Isrc $(SAN_AU) \
	   -fno-sanitize-recover=all -o $@ test/stylus_test.c src/stylus.c
.PHONY: check-stylus

# A finger on a game's panel (TortOS plorpos-vnkw), on a fake clock. Host compiler.
check-finger: $(BUILD)/finger-test
	@./$(BUILD)/finger-test

$(BUILD)/finger-test: test/finger_test.c src/finger.h
	@mkdir -p $(BUILD)
	cc -std=gnu11 -Wall -Wextra -O1 -g -Iinclude -Isrc $(SAN_AU) \
	   -fno-sanitize-recover=all -o $@ test/finger_test.c
.PHONY: check-finger

# D-pad as Stick (TortOS plorpos-0spp.21). Host compiler.
check-dpadstick: $(BUILD)/dpadstick-test
	@./$(BUILD)/dpadstick-test

$(BUILD)/dpadstick-test: test/dpadstick_test.c src/dpadstick.c src/dpadstick.h
	@mkdir -p $(BUILD)
	cc -std=gnu11 -Wall -Wextra -O1 -g -Isrc $(SAN_AU) \
	   -fno-sanitize-recover=all -o $@ test/dpadstick_test.c src/dpadstick.c
.PHONY: check-dpadstick

# The left stick as the d-pad, and not with a DualShock (ADR-0050). Host compiler.
check-padfold: $(BUILD)/padfold-test
	@./$(BUILD)/padfold-test

$(BUILD)/padfold-test: test/padfold_test.c src/env.c src/dpadstick.c src/diatom.h
	@mkdir -p $(BUILD)
	cc -std=gnu11 -Wall -Wextra -O1 -g -Iinclude -Isrc $(SAN_AU) \
	   -fno-sanitize-recover=all -o $@ test/padfold_test.c src/env.c src/dpadstick.c src/options.c src/stylus.c
.PHONY: check-padfold

# The DS Focus layouts' rectangles (TortOS plorpos-reo.21). Host compiler.
check-dslayout: $(BUILD)/dslayout-test
	@./$(BUILD)/dslayout-test

$(BUILD)/dslayout-test: test/dslayout_test.c src/scale.c src/diatom.h
	@mkdir -p $(BUILD)
	cc -std=gnu11 -Wall -Wextra -O1 -g -Iinclude -Isrc $(SAN_AU) \
	   -fno-sanitize-recover=all -o $@ test/dslayout_test.c src/scale.c
.PHONY: check-dslayout

# Replacing a file on the old vendor exFAT driver, stopped after each step (TortOS plorpos-7ny.48). Host compiler.
check-replace: $(BUILD)/replace-test
	@./$(BUILD)/replace-test

$(BUILD)/replace-test: test/replace_test.c src/replace.h
	@mkdir -p $(BUILD)
	cc -std=gnu11 -Wall -Wextra -O1 -g -Isrc $(SAN_AU) \
	   -fno-sanitize-recover=all -o $@ test/replace_test.c -lpthread
.PHONY: check-replace

# The paced port's frame-skip rule on a simulated panel (TortOS plorpos-lti4). Host compiler.
check-pacedebt: $(BUILD)/pacedebt-test
	@./$(BUILD)/pacedebt-test

$(BUILD)/pacedebt-test: test/pacedebt_test.c src/pacedebt.h
	@mkdir -p $(BUILD)
	cc -std=gnu11 -Wall -Wextra -O1 -g -Isrc $(SAN_AU) \
	   -fno-sanitize-recover=all -o $@ test/pacedebt_test.c -lm
.PHONY: check-pacedebt

# Rate control once PPSSPP's frame skip is turned off (TortOS plorpos-5usn), on simulated time. Host compiler.
check-audiopace: $(BUILD)/audiopace-test
	@./$(BUILD)/audiopace-test

$(BUILD)/audiopace-test: test/audiopace_test.c src/audio.c src/diatom.h
	@mkdir -p $(BUILD)
	cc -std=gnu11 -Wall -Wextra -O1 -g -Iinclude -Isrc $(SAN_AU) \
	   -fno-sanitize-recover=all -o $@ test/audiopace_test.c -lm
.PHONY: check-audiopace

# Which cores have pictures left out when the loop is late, and the pace of a call that covers several frames (TortOS
# plorpos-0spp.63): the stub core, slowed down, in Diatom built with the frame-skip rule - as an unpaced port, and as a
# paced one whose present does not wait (the H700's GL window). Then a port locked to its panel that has no such rule
# (Android's): the core is told it is late for the catch-up run alone (pdroid-e3k.41). Silent and headless, about 30 s.
LATE_BIN  := build/late/diatom
LATEP_BIN := build/latepaced/diatom
LOCK_BIN  := build/locked/diatom
check-lateframes: $(STUB)
	@env -u MAKEFLAGS CFLAGS=-DDIATOM_PORT_FRAMESKIP $(MAKE) -s PORT=desktop BUILD=build/late $(LATE_BIN)
	@env -u MAKEFLAGS CFLAGS="-DDIATOM_PORT_FRAMESKIP -DDIATOM_PORT_PACED" $(MAKE) -s PORT=desktop BUILD=build/latepaced \
	   PORT_EXTRA_desktop=test/pacedport.c $(LATEP_BIN)
	@env -u MAKEFLAGS $(MAKE) -s PORT=desktop BUILD=build/locked PORT_EXTRA_desktop=test/lockport.c $(LOCK_BIN)
	@python3 test/lateframes.py $(STUB) $(LATE_BIN) $(LATEP_BIN) --locked $(LOCK_BIN)
.PHONY: check-lateframes

# The lock that tells the launcher a state is on its way, over the exit of a Diatom that starts itself again
# (TortOS plorpos-0spp.60): one built to do so after every game, on a slowed card. A few seconds.
RECYCLE_BIN := build/recycle/diatom
check-recycle: $(STUB)
	@env -u MAKEFLAGS CFLAGS=-DDIATOM_RECYCLE_ANON_KB=1 $(MAKE) -s PORT=desktop BUILD=build/recycle $(RECYCLE_BIN)
	@cc -shared -fPIC -O1 -o build/recycle/slowexit.so test/slowexit.c
	@python3 test/recycle.py $(RECYCLE_BIN) $(STUB) build/recycle/slowexit.so
.PHONY: check-recycle

# What Android's Diatom saves when the app is left, for a core with states and one without (pdroid-0v3.4): the stub core
# in the desktop port built as Android's, silent and headless.
APP_BIN := build/androidlike/diatom
check-appleft: $(STUB)
	@env -u MAKEFLAGS CFLAGS="-DPLATFORM_ANDROID -Iport" $(MAKE) -s PORT=desktop BUILD=build/androidlike \
	   PORT_EXTRA_desktop=test/androidport.c $(APP_BIN)
	@python3 test/appleft.py $(STUB) $(APP_BIN)
	@python3 test/cutoff.py $(APP_BIN)
.PHONY: check-appleft

# Deliberately NOT part of `check`. It needs a build and it runs in real time -
# Diatom paces to the core's frame rate, so 300 frames costs five seconds of
# wall clock and the suite costs about twenty. `check` is what runs before every
# commit and it stays instant and offline; this is what runs before a release or
# after touching the frame loop, and it is named in README so it does not
# quietly stop being run.
conform-check: $(BIN)
	@python3 test/conform.py
.PHONY: conform-check check-stateplane check-cheats

# The state plane is a promise to a launcher in ANOTHER repository, and no
# compiler here can see it: a verb can be in the enum, parsed and dispatched and
# still never reach a socket. So this one speaks the protocol.
#
# It is in `check` despite starting a process, because it costs about a second
# and needs no core, no ROM and no network - and it SKIPS rather than builds
# when build/desktop/diatom is absent, so `check` keeps its promise of being
# instant and offline for someone who has not built yet. A binary that IS
# there is brought up to date first: one left over from another branch failed
# this check for code the branch never had (plorpos-gkd.60).
check-proto: $(wildcard $(BIN))
	@python3 test/proto.py

# ADR-0020's state plane, end to end against the stub core. On the same terms
# as check-proto: a second of wall time, no core, no ROM, no network.
#
# IT WAS NOT IN `check` UNTIL 2026-09-17, and the cost of that showed the day it
# was added: it had been asserting `proto=3` since the audio state bumped the
# number to 4, and nothing noticed because nothing ran it. A test outside the
# suite is a test that rots while looking like coverage. It drives the stub
# core, so it builds it: nothing else in `check` does.
check-stateplane: $(BIN) $(STUB)
	@python3 test/stateplane.py
	@python3 test/progress.py
	@python3 test/nostates.py
	@python3 test/cutoff.py

# Cheat codes: what reaches the core, when, and that nothing does with none on.
check-cheats: $(BIN) $(STUB) $(BUILD)/pokes-test
	@./$(BUILD)/pokes-test
	@python3 test/cheats.py

$(BUILD)/pokes-test: test/pokes_test.c src/pokes.c src/pokes.h
	@mkdir -p $(BUILD)
	$(CC) -std=gnu11 -Wall -Wextra -O1 -g $(SAN_AU) -fno-sanitize-recover=all \
	      -Iinclude -Isrc -o $@ test/pokes_test.c src/pokes.c

# Bezels: the files refused, the one picked per mode, and what is drawn (ADR-0055).
check-bezel: $(BIN) $(STUB)
	@cc -shared -fPIC -O1 $$(sdl2-config --cflags) -o $(BUILD)/glass.so test/glass.c
	@python3 test/bezel.py
.PHONY: check-bezel

# The port's audio contract: falls back, is idempotent, and ALWAYS returns.
# The last one is the reason this exists - a close that joins a stuck audio
# thread is a hang, not a wrong answer, so the test arms an alarm and lets the
# timeout be the failure. Driven against port/desktop.c with SDL's dummy
# drivers: no device, no display, no sound. Also the clock arithmetic both
# ports share, which is the one piece of the Brick's port this can reach.
PORT_TEST := $(BUILD)/port-test

check-port: $(PORT_TEST)
	@./$(PORT_TEST)

$(PORT_TEST): test/port_test.c port/desktop.c port/port_clock.h include/diatom_port.h
	@mkdir -p $(BUILD)
	$(CC) -std=gnu11 -Wall -Wextra -Wno-unused-parameter -O1 -g \
	      -Iinclude -Isrc -Iport -o $@ test/port_test.c port/desktop.c \
	      $(SDL_CFLAGS) $(SDL_LIBS)

check-register:
	@python3 tools/check-register.py

# The offline half: does core-facts.md still describe the cores we ship? The
# real proof re-measures on hardware - tools/corefacts.sh --check - but that
# needs the device and the user's ROMs, so it cannot run on every build.
check-corefacts:
	@python3 tools/check-corefacts.py

# core-facts.md is generated so rates are not recalled from memory. This is what
# makes that true of the rest of the tree: a spike table once had Game Boy at
# 32768 Hz, a rate no pinned core produces, and the hardest ratio in the matrix
# went untested because of it.
check-rates:
	@python3 tools/check-rates.py

# Use in a commit hook or by hand before committing: enforces that a resolution
# REPLACES the question it answers rather than being appended below it, which
# is the habit that broke the register.
check-register-diff:
	@python3 tools/check-register.py --diff

check-seam:
	@if grep -nE '^[[:space:]]*#[[:space:]]*include.*libretro\.h' \
	        port/*.c include/*.h 2>/dev/null; then \
		echo "FAIL: a port or the port header includes libretro.h (ADR-0007)"; \
		exit 1; \
	else \
		echo "ok: no port includes libretro.h"; \
	fi
	@# ADR-0025 made rcheevos a second thing on the frontend's side of the
	@# seam, and named this as the check to look at. A port reaching for it
	@# would be reaching past the frontend for the core's memory.
	@if grep -nE '^[[:space:]]*#[[:space:]]*include.*(rc_|rcheevos|rhash)' \
	        port/*.c include/*.h 2>/dev/null; then \
		echo "FAIL: a port or the port header includes rcheevos (ADR-0025)"; \
		exit 1; \
	else \
		echo "ok: no port includes rcheevos"; \
	fi

clean:
	rm -rf build

# The conformance build: identical to $(BIN) but with its own allocations
# counted. Separate target rather than a flag, so nothing test-shaped is linked
# into what ships. --wrap is a GNU ld feature; Apple's ld64 has no equivalent,
# which makes this a Linux and device check. That is the platform the memory
# thesis is actually about.
$(TOOLS_DIR)/allocwatch.o: tools/allocwatch.c
	@mkdir -p $(TOOLS_DIR)
	$(CC) $(CFLAGS) -c -o $@ $<

$(CONFORM): $(OBJ) $(RC_OBJ) $(LZ4_OBJ) $(STB_OBJ) $(TOOLS_DIR)/allocwatch.o
	$(CC) -o $@ $^ $(LDFLAGS) \
	  -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free

conform: $(CONFORM)
.PHONY: conform

# The device half of the same suite: allocation counts and the RSS budget, on
# the hardware §11's thesis is actually about. Needs a Brick over adb.
conform-device:
	@tools/conform-device.sh
.PHONY: conform-device

# At the END, after `all:` is established: an included .d file's first rule
# would otherwise become the default goal, and `make` would silently build one
# object and stop - which it did, on 2026-08-26, and looked exactly like the
# docker mtime staleness it was added to prevent.
-include $(OBJ:.o=.d) $(RC_OBJ:.o=.d) $(LZ4_OBJ:.o=.d) $(STB_OBJ:.o=.d)
