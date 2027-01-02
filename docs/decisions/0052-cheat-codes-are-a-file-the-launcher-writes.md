# 0052. Cheat codes are a file the launcher writes

- **Status:** Accepted
- **Date:** 2026-12-25
- **Supersedes:** -
- **Superseded by:** -

## Context

TortOS offers a game's RetroArch `.cht` file as a menu (TortOS plorpos-4a6l).
`retro_cheat_set` takes one string per code and libretro gives it no format:
each core reads its own, some misread the rest, and Snes9x 2010 writes past its
150-entry table if given more.

## Decision

The launcher reads the `.cht`, keeps which cheats are on, and knows what each
core reads. It writes the codes that are on to a file, one `retro_cheat_set`
string a line, and names it:

| Message | Meaning |
|---|---|
| `RUN … cheats=<file>` | on from the start |
| `SETCHEATS path=<file>` | replaces the list, in the menu or in play; an empty path is none. Answered `CHEATS count=<n>` or `ERROR code=bad_cheats` |
| `CHEATS` | the same `CHEATS count=<n>`, with `failed=<i>,<j>` if the core turned codes off over an error in them (counted from 0, in the file's order), and `stopped=<j>` for those of them that ran for too long. Sent unasked before `EXIT` if any was stopped, so the launcher can leave it off next time |

A path, as `cheevos=` is (ADR-0026): PSP codes run past 15 KB.

Diatom gives them after the warmup frames. It takes them back before a state
load, a reset, a disc change and the unload, and gives them again after the
first three: PicoDrive and Snes9x put back the bytes a code replaced, which
must land in the old memory, not the new. Rewind steps do not do this; a core's
list is not part of its state.

With no code on, and none given before, the core is never called.

## Consequences

- Only a core with `retro_cheat_failed(index)` can say a code failed. That is no
  libretro call: our fake-08 has it, whose codes are lines of Lua that players
  write (TortOS `mk/patches/fake08-cheats.patch`).
- PPSSPP needs its own `ppsspp_cheats` option on, and boots over many frames;
  `cheats.c` handles both.
- There is no hardcore mode here to protect (achievements are reported as
  softcore by the launcher). One that arrives must refuse codes.
