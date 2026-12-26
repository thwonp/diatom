# 0051. Cheats that write memory are lines in the same file

- **Status:** Accepted
- **Date:** 2026-12-25
- **Supersedes:** -
- **Superseded by:** -

## Context

Flycast, both Neo Geo Pocket cores and others take no codes. RetroArch's files
have a second kind of cheat for them ("handler 1"): an address, a size and a
value that the frontend writes itself. Some cores also cannot read plain RAM
codes that amount to the same (TortOS plorpos-4k08.1).

## Decision

A line of the cheats file (ADR-0050) that starts with `@poke ` is not given to
the core. `pokes.c` writes it into the game's memory after every frame:

    @poke <type> <size> <big endian> <address> <value> <count> <address step> <value step> <mask>

The nine numbers mean what RetroArch's do, and an address counts as its does:
through the memory map's regions marked system RAM, in their order, or else
through `RETRO_MEMORY_SYSTEM_RAM`. An item lies in one region whole or is not
written. A condition (types 4 to 7) that fails leaves out the next line.

The launcher turns other notations into these lines, and decides which cores
get them: arqN64's system RAM, for one, is a copy.

## Consequences

- Nothing has to be taken back or given again around a state load, a reset or a
  rewind: the next frame writes.
- Only bytes that differ are written. Flycast protects pages with translated
  code, and handles the fault a write there raises.
- Where RetroArch reads a value with the byte order of its search menu, this
  uses the entry's own, and its bit-sized repeats step their mask as meant.
- With no such line, no memory is asked for or touched.
