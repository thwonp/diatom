# 0053. Replace bezels transactionally

- **Status:** Accepted for this contribution; pending upstream review
- **Date:** 2026-12-13
- **Supersedes:** ADR-0050's failed-replacement behavior only
- **Superseded by:** -

## Context

The prototype clears a live bezel before validating its replacement. A rejected
SETBEZEL then leaves the consumer's saved/current choice out of sync with the
image. Shader replacement already establishes the useful behavior: failure
leaves the previous selection active.

## Decision

Decode and validate the candidate, then upload a new port texture. Commit the
path and aperture only on success. A failed replacement retains the active
image, viewport and selection and returns ERROR without a success acknowledgement.
Empty paths explicitly clear. Session boundaries still clear unconditionally,
so an invalid initial pack falls back to ordinary display without inheritance.

## Consequences

The consumer saves only acknowledged changes. Replacing an image briefly needs
two textures plus the bounded decode buffer. This cost occurs on selection,
not per frame. Decoder/protocol tests exercise malformed replacement and session
reset; the port seam requires the same transactional behavior from each backend.
