# 0050. Keep persistent art separate from notices

- **Status:** Display-mode policy superseded by 0051; replacement policy superseded by 0053
- **Date:** 2026-12-13
- **Supersedes:** -
- **Superseded by:** [0051](0051-enable-decorations-only-in-aspect-mode.md) for display-mode policy; [0053](0053-replace-bezels-transactionally.md) for replacement failure

## Context

A GBA bezel prototype needs a persistent image and an aperture before its first
frame. OVERLAY is a timed notice with one slot. Reusing it would replace notices.
The launcher owns pack formats and console selection; the port owns pixels.

## Options considered

Extend the timed notice: small change, but conflates independently visible layers.
Parse KNULLI PNG/JSON in the host: convenient, but gives a minimal runtime pack
policy and another decoder. A prepared raster keeps those concerns with consumers.

## Decision

For the prototype, accept a bounded DTBZ raster via RUN bezel= or --bezel.
SETBEZEL path= replaces or clears it at runtime. Port backdrop functions accept
pixels without console or pack knowledge. Desktop and the shared GKD/Rotate port
support it; other ports explicitly decline it. Invalid files clear the image and
leave the ordinary viewport. Exact canvas size is required in this first version.

The image is composited after the shaded frame and before notices/OSD. The host
fits ordinary display modes inside the aperture; integer-over uses integer fit
while a bezel is active, preventing unintentional cropping. DS layouts decline
the bezel. Session boundaries clear the layer, including unsuccessful launches.

## Consequences

No artwork decoding or uploads in the frame loop. A converter is needed during
pack preparation. This is a local prototype contract, not full KNULLI support.
Revisit when native PNG loading, arbitrary surfaces or more ports are needed.
