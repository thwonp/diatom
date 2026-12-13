# 0051. Enable decorations only in Aspect mode

- **Status:** Accepted
- **Date:** 2026-12-13
- **Supersedes:** ADR-0050's display-mode policy; its layer and raster contract remains
- **Superseded by:** -

## Context

The first on-device GBA test confirms the persistent image is visible. The user
requests a menu choice beside Display Mode and Shader, restricted to Aspect.
The Rotate reports a 720x720 output. A 240x160 GBA frame fits at 720x480,
leaving 120 pixels above and below. The selected KNULLI packs use that opening.

## Decision

Only Aspect can present a persistent decoration. Keep the selected path dormant
in other modes, which use their ordinary full-panel scaling. Returning to Aspect
reloads it. Selecting a nonempty SETBEZEL path outside Aspect is refused; clearing
is allowed. The launcher keeps the Bezel row visible but disabled outside Aspect,
and stores the GBA style choice by name without changing other settings.

Aspect fits content within the aperture using its reported aspect ratio; it never
stretches a different console geometry to the opening. Existing separation from
shaders/notices, per-session clearing and exact canvas-size checks remain.

## Consequences

No unexpected aperture restriction in Stretch or Integer. A mode transition may
reload one raster, but the frame loop never decodes/uploads images. Artwork is
chosen separately from rendering mode and returns predictably. Additional styles
are local prepared files; licensing is still checked separately from format support.
