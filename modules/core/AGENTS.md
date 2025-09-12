# Core Module Guide

`modules/core` is platform-neutral. It must not include Win32 headers, expose
raw handles, or perform OS side effects.

Core responsibilities:

- strong IDs and geometry
- typed commands and parser
- synthetic window classification policy
- layout/workspace model
- typed events and effects

The Sway/i3-like config subset parser now lives in `modules/config`; the IPC
constants used by the daemon and client live in `modules/ipc`.

Performance rules:

- keep layout state in contiguous containers
- compute placement snapshots in one pass
- keep hot-path APIs allocation-aware and explicit
- prefer values, spans, and string views over pointer-based interfaces

