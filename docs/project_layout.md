# Project Layout

```text
apps/
  yucca/        daemon entrypoint
  yuccactl/       command-line client entrypoint
cmake/           shared build helpers and toolchain files
docs/            contributor, architecture, and compatibility docs
modules/
  core/          pure command, classification, layout, event, effect code
  config/        text-based config parser that produces core command and rule values
  ipc/           header-only constants for the daemon/client named-pipe protocol
  platform/      backend interface expressed in core types
  runtime/       config loading, controller, and backend effect dispatch
  win32/         Windows backend implementation
tests/
  core/          Linux-testable core and runtime unit tests
  benchmarks/    small executable benchmarks for interaction hot paths
```

Generated build trees live under `build/<preset>/`.

## Adding code

- Public headers go under `modules/<name>/include/`.
- Implementation files go under `modules/<name>/src/`.
- Tests go under `tests/<name>/`.
- Executable code stays thin and delegates to modules.
