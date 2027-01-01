# 0050. Sticks go to the cores that ask, and a DualShock is the launcher's choice

- **Status:** Accepted
- **Date:** 2026-12-28
- **Supersedes:** [ADR-0003](0003-digital-only-input.md)
- **Superseded by:** -

## Context

- ADR-0003 allowed no analog input. That stopped being true when the ports
  gained `diatom_port_sticks` and `cb_input_state` began to answer
  `RETRO_DEVICE_ANALOG`: the N64, PSP, Dreamcast and DS cores read it.
- PlayStation still had no sticks. pcsx_rearmed gives a game the plain digital
  pad unless port 0 is set to its DualShock, and Diatom always set
  `RETRO_DEVICE_JOYPAD`. Ape Escape cannot be played that way.
- The DualShock is a device type, `RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 1)`
  in the shipped source (`frontend/libretro.c` at ff81ed1), not a core option,
  so `SETOPT` cannot carry it.
- Some older games misbehave with a DualShock, so it cannot be the default.

## Options considered

- **A verb of its own, like SETRUMBLE.** It holds across games, so it would
  need a reset, and a launcher that forgot to send it would leave a DualShock
  in the next game.
- **A key on RUN.** It lasts for one game by construction, and an older Diatom
  ignores it.

## Decision

- `RUN` takes `pad=dualshock` (standalone: `--pad dualshock`). Absent, or
  anything else, is the plain pad. The device is set on every RUN. No `proto=`
  bump: without the key a game plays as it always has.
- With a DualShock in the port the left stick is not folded onto the d-pad
  (ADR-0039). For every other game the fold stays.
- Amended 2026-12-31 (TortOS plorpos-6m3j): `pad=analog` is the plain pad for a
  game that reads the left stick itself (N64, Dreamcast, PSP). The stick is not
  folded there either: those cores read the stick and the d-pad, so one push was
  both. D-pad as Stick works only with `analog` or `dualshock`; a real stick
  goes on working beside it.
- The stick clicks reach the game as L3 and R3, with a DualShock only. One that
  is a held hotkey modifier or has a hotkey is hidden like any other button.
  They stay out of the button map, which SETMAP and INPUTS describe. This
  narrows ADR-0044's "never forwarded".
- A state's header says which pad it was made with, in the last byte of the
  core's name, which is zero in every older state. After loading one made with
  the other pad, Diatom empties the port and plugs this game's pad in. The core
  does that itself for a load in a running game, but not for the resume before
  the first frame, where a game that had already found a digital pad would
  never look again.

## Consequences

- The pad starts digital, as the real one does. A game that configures a
  DualShock gets analog mode without a press (the core turns it on). For one
  that waits for the Analog button, the core's `analog_combo` is L1+R1+Select,
  with nothing else held.
- That press does not reach the core if the player's hotkey modifier is Select
  or one of the three is bound without a modifier. The default modifier, MENU,
  is clear of it.
- In digital mode the left stick does nothing. Such a game wants the plain pad.
- A stick direction bound as a hotkey is hidden as a button only; the axis
  still reaches the core, as it already did for the N64 and PSP.
- A device with one stick has a centered right one.

## Revisit if

- Another system needs a device type of its own.
