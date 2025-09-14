# Config Module Guide

`modules/config` parses the Sway/i3-like config subset. It depends on
`yucca::core` for command and rule value types but stays platform-neutral.

- No Win32, no filesystem I/O. Reading config from disk lives in
  `modules/runtime`; this module only turns text into typed values.
- Parser failures are returned as `core::ConfigParseError`, never thrown.
- Keep the grammar conservative: unsupported directives fail explicitly so the
  daemon never silently ignores user intent.
- All public types live in `namespace yucca::config`. Re-export core types by
  qualification (`core::Command`, `core::WindowRule`, ...) instead of pulling
  them into the config namespace.

