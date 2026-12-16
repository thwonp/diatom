# 0052. Keep screen effects out of decoration rasters

- **Status:** Accepted
- **Date:** 2026-12-13
- **Supersedes:** -
- **Superseded by:** -

## Context

The first selectable KNULLI grids combine borders and an LCD treatment. The user
requests separate Bezel and Shader responsibilities and keeps the GBA picture at
720x480 on the Rotate's 720x720 panel. Only the two 120-pixel bands are decorated.

## Decision

The preparer clears every RGBA pixel inside the declared aperture. The runtime
also refuses a DTBZ file if any aperture pixel has nonzero alpha, so a manually
supplied grid cannot bypass the separation. This validation runs only at load.
Aspect-only visibility and retained selection from ADR-0051 are unchanged.

## Consequences

Grids, glass, tint and inner shadows cannot be applied over the game via a bezel.
Shaders own those effects. Existing mixed overlays must be prepared again to
retain only their outer decoration. The failed-load fallback remains unchanged.
