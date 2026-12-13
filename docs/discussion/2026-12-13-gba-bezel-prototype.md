# GBA bezel prototype, 2026-12-13

The launcher owns console selection and conversion from KNULLI PNG/.info.
The runtime owns bounded raster loading, aperture geometry and session lifetime;
the port owns compositing. ADR-0050 records this prototype contract.

Local artwork is external to both repositories because the original-source
permission chain remains unverified. No network or artwork dependency is added
to checks. Tests use original synthetic colored rasters instead.

Validation: `make check-bezel` passes on the desktop backend. The optional
`make check-bezel-gl` passes on an offscreen host GLES context, including shader
isolation and notice layering. The Rotate cross-build succeeds. The broader
`make -k check` completes with four existing START/modifier failures in
`check-proto`; a fresh pristine HEAD build reproduces the same four. All other
checks pass. The original environment setup had skipped `check-proto` before
the desktop executable existed; that is not a fully tested protocol baseline.

Hardware behavior, performance, swivel, DS layout support, other ports,
generalized pack selection and public artwork distribution remain open.
No on-device test is inferred from a host screenshot or cross-build.

## Border-only revision

The user retired both LCD-grid variants and kept the 720x480 GBA image, limiting
artwork to the two 120-pixel bands. ADR-0052 records the transparent-aperture
invariant. Both preparer tests and runtime tests pass, including rejection of a
single nonzero-alpha aperture pixel. The shared GLES tests and Rotate build pass.

Local SP Cobalt/Platinum/Graphite styles use cropped/resized shell strips from
Oshanotter's MIT-licensed artwork, with the full notice retained. Savant Symbols
is native square artwork whose README permits compatible-device use; it stays
local pending explicit redistribution clearance. No art bytes enter this repo.

Installed the revision using the original session backup only. Both applications
restarted, the grid files are absent from the style directory, and before/after
aggregate comparisons confirm other stored settings, battery saves and save
states are unchanged. New styles await the user's on-device visual assessment.

## Contribution review

The launcher now uses file-discovered per-tag catalogs and directly tested
settings code; no console table or artwork is required by the frontend.
Review found a mismatch between failure acknowledgement and the active image.
ADR-0053 records transactional replacement. Tests now require bad replacements
to preserve geometry and the previous texture, while session boundaries still
clear everything. The format and consumer protocol are in docs/bezels.md.
This remains a contribution proposal, not evidence of upstream acceptance.

## Cleaned-build Rotate smoke test

The final frontend was installed and exercised with synthetic cores on the
Rotate's actual GLES port. GB/GBC (720x648+0+0) and GBA (720x480+0+120) passed
Off/on, mode gating/return, rejected replacement and session reset. Compositor
screenshots with a yellow game shader preserved every bezel-band pixel.
The decoder fault-injection check also passed as an ARM executable. This is
hardware evidence for the tested Rotate path, not for the other ports or a
claim of validation with every core. No user ROM was used for these checks.
