# 0016. Saves, save states, and who owns the slot

- **Status:** Accepted
- **Date:** 2026-08-24
- **Supersedes:** -
- **Superseded by:** -

## Context

Diatom binds `retro_serialize` and never calls it, and does not bind
`retro_get_memory_data` at all. **Nothing persists.** Three play sessions
missed it only because Contra has no battery.

**Measured on the device, 2026-08-24**, across six cores and eight ROMs:

| Fact | Number | Why it matters |
|---|---|---|
| SRAM size | 0 to 128 KB, **per game not per system** | Probotector 0, Final Fantasy 8 KB, Golden Sun 128 KB. Query per game; write no file when zero |
| Save state size | 13 KB to 804 KB | SNES is the worst case |
| `retro_serialize` | 10 us to 2.5 ms | Free. The core is never the cost |
| Atomic write (write+fsync+rename) | **8 ms at 2 KB, 21 ms at 128 KB, 68 ms at 528 KB** | There is an ~8 ms floor on this filesystem regardless of size |
| `fsync` | no measurable cost | So it is always on |
| SIGTERM on power-off | **delivered, ~810 ms to 1.0 s before death** | The shutdown path is a real mitigation |

Two findings that constrain the implementation:

**`retro_serialize_size` is not stable and the quirk flags do not warn you.**
mGBA moved 528,448 to 462,912 within 600 frames of Golden Sun while reporting
`quirks 0x0`, having never set `RETRO_SERIALIZATION_QUIRK_CORE_VARIABLE_SIZE`.
Cache the size at load and the day it grows instead of shrinks, saving fails
silently.

**No save write can happen on the frame thread.** The budget is 16.6 ms and
`present` already costs 8.4 ms. Even a 2 KB write at 8 ms average and 14.6 ms
worst case blows it. This was assumed to be affordable and is not.

**`RETRO_MEMORY_RTC` is unused by our cores.** Boktai and Pokemon Emerald both
report `rtc 0` from mGBA. These are the RTC games; the API path is not a gap in
test coverage, it is simply not taken.

## Decision

### What persists

**SRAM is automatic and not optional.** It is the game's own data and losing it
is a defect, not a missing feature. Loaded after `retro_load_game`, written when
it changes, flushed on exit and on SIGTERM.

**Save states are opt-in**, because a state is a frontend convenience the game
knows nothing about.

**RTC is not implemented.** The persistence function takes a memory id and an
extension rather than hardcoding SRAM, so enabling it later is one line. Same
treatment ADR-0007 gave XRGB8888: accepted in shape, not built until something
needs it.

### Slots

**Five manual slots, plus one resume slot that is not one of them.**

The separation is not taste. If exiting wrote to a numbered slot it would
silently destroy a save the user made deliberately. Diatom owns the resume slot;
the user owns the five.

### When

| Event | SRAM | State |
|---|---|---|
| Game load | read | resume slot read, if the launcher asks |
| During play | write when changed, at most every 60 s, on a writer thread | manual only |
| MENU pressed / sleep (PAUSE) | write if changed, through the writer, before PAUSED | user's choice from the launcher menu |
| Clean exit | flush | resume slot written |
| SIGTERM | flush | resume slot written |

**60 s, not 1 s (plorpos-gkd.88).** Games that use battery RAM as work RAM
(NES Final Fantasy, Kirby's Adventure) change it every frame, so 1 s meant a
synced write every second for the whole session - measured on the GKD, ~10
write ios/s and exFAT's boot-sector dirty flag rewritten about twice a second.
The interval now bounds only what a crash or hard power cut can lose; the
moments a player stops (menu, sleep, exit, SIGTERM) write without waiting for it.

**Resume is the default on launch.** A launcher that wants a fresh start says
so; the common case needs no thought.

**"Quit without saving" is answered at launch, not at quit.** Because the resume
slot cannot clobber a manual save, exiting always writes it harmlessly, and the
real choice - resume, start fresh, or load slot 3 - is made when the player next
launches and knows what they want. No modal on the way out.

### Where

`<save_dir>/<rom>.srm`, `<rom>.state.auto`, `<rom>.state1` through `.state5`, as
**defaults for standalone use only**. The launcher passes explicit paths and
those defaults never apply to it.

### Who

**Diatom takes paths and never slot numbers.** It has no concept of a slot, a
game, or a system; the launcher composes the path and owns the menu (ADR-0009).

**The in-game menu is the launcher's, reached by MENU, with the display handed
over while the game is paused.** Diatom owns the input during play, so it detects
the press and reports it; it does not draw anything. Note that "pause" here means
the frontend menu, not the game's own pause, which stays on Start where the
system put it.

### How

- **Atomic writes always**: write `.tmp`, `fsync`, `rename`. A power cut must
  never corrupt an existing save. `fsync` measured free, so there is no reason
  to skip it.
- **A writer thread**, same shape as the port's flip thread. The frame loop
  snapshots and signals; it never blocks on a card.
- **`retro_serialize_size` is called immediately before every serialize**, never
  cached, because mGBA proves it moves without saying so.
- **State files carry a header**: core name, core version, payload size. A state
  written by a core that has since changed is refused with a message rather than
  fed to it.
- **A mismatched `.srm` loads `min(file, sram)` with a warning** rather than
  being refused. A partial load usually still yields a working save; refusing
  guarantees the player loses it.
  An MBC2 cartridge's save in another Game Boy core's layout is converted
  instead. That file, and one longer than the core's save, is kept once as
  `<rom>.srm.kept` before the first write over it.
- **The signal handler sets a flag and does no I/O.** The frame loop notices
  after `retro_run` returns, costing about 10 ms of the ~810 ms budget.

## Consequences

**Easier:** Progress stops being lost. Switching the device off mid-game becomes
a supported way to stop playing, which is how handhelds are actually used.

**Harder:** Diatom grows a thread and a file format. The state header is a
compatibility surface that will need versioning the first time it changes.

**Sequencing this exposes:** SRAM, resume-on-launch and state-on-exit need only
command-line flags and can ship immediately. Manual slots need the launcher menu,
which needs the ADR-0009 protocol *and* display handoff. So the data-loss defect
is fixable now and the slot feature is gated behind the hardest open item.

**Risk carried, stated plainly:** ADR-0013 chose raw fbdev for the Brick because
the mali EGL swap blocked two vblanks. PlayOS drives its own UI through EGL. A
handoff between an fbdev presenter and an EGL presenter is exactly the
combination that wedged the PowerVR firmware in-kernel this morning. PlayOS and
minarch already hand off successfully, but both are EGL, so their success is not
evidence for our case. **This must be spiked before the menu is designed.**

## A save that did not reach the card (2027-01-01, TortOS plorpos-0spp.67)

A full or broken card keeps the older file, and the player is told. Nobody asks
for the free space first: the write itself is the test, and it also finds a
card that fails. But an exit's state is written after `EXIT`, on a thread, and
after a game on the GPU the socket is closed by then. So Diatom leaves
`/tmp/diatom.notsaved`, a line for each: `state` or `save`, `full` or `error`, and the
file's path.
The launcher reads it, removes it and shows a message. An exit's is final once
`/tmp/diatom.saving` is no longer locked. A battery save that fails is said
once, and again at the exit if it is lost for good.

State files carry a sum since then, in the header's spare bytes: a damaged one
counts as absent. Files without it load, and an older Diatom ignores it.

## Revisit if

- the display handoff proves unreliable, which would force manual saving back to
  blind hotkeys or an overlay Diatom draws itself; or
- five slots turns out to be the wrong number, which is a constant; or
- a core appears that uses `RETRO_MEMORY_RTC`, or writes its own save files into
  the save directory while also reporting SRAM, which would double-handle.
