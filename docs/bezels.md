# Persistent bezels

A consumer may select a prepared bezel. Diatom knows its raster and aperture,
not its console, artwork source, menu, filesystem catalog or user preferences.
No PNG decoder, pack downloader or artwork is included.

## Protocol

`RUN` accepts optional `bezel=<path>`; standalone invocation accepts
`--bezel <path>`. Missing/empty means no bezel. An invalid initial image logs a
warning and uses the ordinary viewport. Every session clears its path and
texture on entry and exit, including failed loads.

While a session is paused, `SETBEZEL\tpath=<path>` replaces the selection.
An empty path clears it. On success the frontend sends the ordinary DISPLAY
geometry report followed by `BEZEL\ton=1` or `BEZEL\ton=0`. On failure it sends
`ERROR\tcode=bad_bezel`; the current path, texture and viewport remain intact.
Consumers should persist choices only after acknowledgement.

Only Aspect mode displays a bezel. Other modes leave the selection dormant;
returning to Aspect reloads it. A nonempty SETBEZEL outside Aspect is refused.
Aspect fits the core-reported shape inside the aperture without stretching it.
An aperture that exactly matches 10:9 at (0,0,720,648), for example, puts a
GB-sized picture at the top of a 720x720 surface and leaves 72px below.

## DTBZ version 1

The first 28 bytes contain:

| Offset | Value |
| --- | --- |
| 0 | Four bytes `DTBZ` |
| 4, 8 | Canvas width, height |
| 12, 16 | Aperture x, y |
| 20, 24 | Aperture width, height |

All six integers are unsigned 32-bit little-endian. Exactly width*height*4 bytes
follow, row-major BGRA8 with straight alpha. There is no padding, compression,
trailing payload or executable metadata. A format change needs a new magic.

Both canvas dimensions must be 1..1024 and match the port's output surface.
The nonempty aperture must be in bounds. Every aperture alpha byte must be zero.
These bounds limit decode memory to 4 MiB and avoid overflow in geometry/payload
arithmetic. The decoder validates before asking the port to replace a texture.

## Port contract

`diatom_port_backdrop` copies/uploads pixels at selection time; NULL clears.
A failed replacement preserves the current texture. Unsupported ports refuse
non-NULL pixels. Desktop and the shared GKD/Rotate GLES port implement it.
Composition order is shaded game, persistent bezel, cursor/notices/OSD.
Screenshots include the persistent bezel. Shaders never process its pixels.

`make check-bezel` uses synthetic rasters and cores. Optional
`make check-bezel-gl` uses a host GLES3 context. These exercise software and GL
paths; they do not establish behavior on every hardware port.
