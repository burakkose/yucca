# Win32 Module Guide

`modules/win32` is the only module allowed to include Win32 headers.

- Raw `HWND` values stay behind backend-owned registries.
- Win32 callbacks enqueue events; they never mutate core state.
- Treat every Win32 operation as fallible.
- Keep DPI conversion here. Core rectangles are physical pixels in work-area
  coordinates.

