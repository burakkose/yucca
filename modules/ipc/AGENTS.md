# IPC Module Guide

`modules/ipc` is a header-only library that holds the wire-level constants
shared between the Windows daemon, `yuccactl`, and tests:

- named-pipe name
- response prefixes (`ok`, `error: `)
- maximum command byte length

It has no source files and no transport implementation. The Win32 daemon owns
the actual pipe server; `yuccactl` owns the client. Keeping the constants in a
tiny shared module prevents the daemon and client from drifting on the
protocol.

Rules:

- No platform headers, no allocations, no runtime code.
- All names live in `namespace yucca::ipc`.
- If a constant is only needed inside the daemon or the client, keep it
  private to that module instead of leaking it through `ipc`.

