# 0053. A core says its text box is open, and the launcher types

- **Status:** Accepted
- **Date:** 2026-12-30
- **Supersedes:** -
- **Superseded by:** -

## Context

Splore, in native PICO-8, has a search box and wants a keyboard. The launcher
has one on the screen (TortOS plorpos-prsg.8). libretro has a keyboard callback
from frontend to core, but no way for a core to say that it wants text.

## Decision

- A core may export `unsigned retro_text_box(void)`, not libretro's, as
  `retro_cheat_failed` is not (ADR-0050): 0 it cannot say, 1 closed, 2 open.
- When it changes to open, Diatom pauses as for the menu and sends
  `PAUSED for=text`. Once for each time it opens: a box that is still open
  after the RESUME does not pause again.
- `TYPE text=<text> end=return|escape` types it. It works in any pause and in
  play, for any core with a keyboard callback. Printable ASCII, 127 characters;
  no answer. Escape is dropped unless the box is open.
- `TEXTBOX on=0` goes before a `PAUSED` when the core answers 0, so the
  launcher can offer typing in its menu instead.

## Consequences

- A launcher that predates this reads `PAUSED for=text` as a plain `PAUSED`
  and opens its menu.
- Asked once a frame, only of a core that has the function.
- A PC keyboard is still not passed on: nothing asked for it.
- 0052 is left free for a record of another branch.
