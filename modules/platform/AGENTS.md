# Platform Module Guide

`modules/platform` defines cold backend seams only. It depends on core types and
must not own layout state.

- Keep interfaces fallible with typed errors.
- Use spans for placement snapshots.
- Do not expose raw Win32 handles here; backend-specific handle maps belong in
  `modules/win32`.

