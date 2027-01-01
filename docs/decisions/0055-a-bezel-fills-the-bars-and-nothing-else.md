# 0055. A bezel fills the bars and nothing else

- **Status:** Accepted
- **Date:** 2027-01-01
- **Supersedes:** -
- **Superseded by:** -

## Context

The bars around a boxed picture are painted once per mode change and never in
play. iAbadia's first version drew an image with alpha over every frame and
moved the picture into the image's own opening. That costs a full-screen blend
a frame, which the ports without a GPU path cannot pay, and a second place that
decides where the picture goes.

## Decision

The launcher names a folder, one per system. Diatom picks the art in it, from
where the picture it already has a rect for leaves bars, and fits it:

| Message | Meaning |
|---|---|
| `RUN … bezel=<dir>`, `--bezel <dir>` | on from the start; absent or empty is none |
| `SETBEZEL path=<dir>` | changes it, in the menu or in play; empty is none. Answered with `DISPLAY`, as `SETDISPLAY` is |

| File | Used when |
|---|---|
| `side.bez` | the bars left and right are the bigger ones |
| `under.bez` | those above and below are, or all are alike |
| `art.bez` | the one wanted is missing or bad |

A file is "BEZ2", width and height (up to 2048), the window's x, y, w and h, then
runs of `(length - 1) << 24 | 0xRRGGBB` that fill it exactly, all u32
little-endian.

- `side.bez` and `under.bez` are two strips, what lies on either side of the window:
  logos. Each is scaled in its own shape, as the window would be to fit the picture
  but never thicker than its bar, and put in the middle of it: across the bar, and
  on the picture's middle along it. A strip of no thickness leaves its bar black.
- `art.bez` is a frame, a user's own image. It is scaled, each axis by itself, so
  that the window lands on the picture. With no window (w or h 0) it fills the
  panel behind the picture.

The rest is black. None that is good is black bars and one log line, never an
error. This is done once per picture rect and never in a frame; the decoded art
is kept, so a new rect only fits it again. All of it goes with the game.

The port gets an opaque image of its whole surface or NULL (`diatom_port_bezel`). Where the bars
are painted once it is painted there instead of black, and whatever wipes part
of a bar puts it back. Where GL draws the whole surface each frame it is an
opaque quad under the picture, and no quad when there is none.

A DS layout's picture is the box around the screens it draws, and what is unused
inside it stays black. Where Diatom composes the layout itself (Focus, Overlay),
the port gets only the box's part of that frame while a bezel is up, all of it
otherwise. `rect=` is the same either way. None on the RG DS while each screen has
a panel of its own, and none in a mode without a bar.

## Consequences

- The picture never moves, shrinks or is covered, and a shader never touches
  the art.
- The same files serve every device, system and mode, and a user's own image
  needs only its window found.
- A logo is never cut or stretched, so one file does for thick and thin bars.
  A bar under 12 pixels stays black: a logo in it is a smudge.
- A file per screen and picture size was built first. The sizes depend on the
  core, the game and the mode, so that could not cover every system.
- A change of rect with a bezel on costs the fitting, tens of milliseconds.
- In memory while it shows: the art, 4 bytes a pixel (3.7 MB at 1280x720), and the
  fitted image, 1.2 MB at 640x480 and 9 MB at 1600x1440.
