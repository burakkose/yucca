# Yucca

A keyboard-driven tiling window manager for Windows, with a Sway/i3 config grammar.

[![CI](https://github.com/burakkose/Yucca/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/burakkose/Yucca/actions/workflows/ci.yml)
[![License](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![C++23](https://img.shields.io/badge/C%2B%2B-23-00599C.svg)](https://en.cppreference.com/w/cpp/23)
[![Version](https://img.shields.io/badge/version-0.1.0-blue.svg)](CHANGELOG.md)

Yucca tiles your Windows desktop the way Sway and i3 tile Linux. It reads a
Sway/i3-style config, registers your hotkeys, and arranges windows into a tree of
splits. It does not replace the shell, does not require Administrator, and
leaves Explorer, the taskbar, and your existing apps alone.

Yucca aims for **config-grammar compatibility** with Sway/i3, not behavior
parity. Windows differs from a Wayland compositor in fundamental ways (focus
rules, virtual desktops, custom-painted chrome), so Yucca makes Windows-native
decisions while reusing the config language you already know.

[Quick start](#quick-start) · [Configuration](#configuration) · [Build](#build-from-source) · [Architecture](#architecture) · [Sway/i3 compatibility](docs/sway_compatibility.md)

---

## Status

**0.1.0 — first public slice.** Usable for a daily tiling workflow. The IPC
protocol and config grammar may still change between 0.x releases. See
[`CHANGELOG.md`](CHANGELOG.md) for what landed.

There is no installer yet. You build from source. Pre-built signed releases
are on the roadmap once the surface stabilizes.

## Features

- **Sway/i3 config grammar.** `bindsym`, `exec`, `exec_always`, `mode`,
  `set`, `assign`, `for_window`, `gaps`, `default_border`, `client.focused`,
  and the directional/move/workspace commands.
- **Container tree.** Real nested splits with `split h|v`, `focus parent`,
  `focus child`, directional focus/move, and keyboard resize.
- **Multi-monitor with Virtual Desktop sync.** Each workspace maps to a
  Windows Virtual Desktop when the COM API is available. Survives sleep
  and resume.
- **Native chrome handling.** Strips system chrome and detects apps that
  paint their own non-client area so they keep looking right.
- **Self-correcting layout.** HWNDs that ignore `WM_CLOSE` or get stuck
  cloaked are auto-forgotten with a debounce so the tree doesn't stall.
- **`yuccactl` CLI.** Sends commands to the daemon over a named pipe. Use
  it for scripts, hotkeys, or `yuccactl tree` to dump engine state.
- **Linux-testable core.** The engine, parser, classifier, and runtime
  controller live behind a `BackendLike` concept and ship with a fake
  backend; 160+ tests run on Linux CI without a Windows VM.

## Quick start

```powershell
# 1. drop a config in a search path
mkdir $env:APPDATA\yucca
copy docs\examples\config.example $env:APPDATA\yucca\config

# 2. start the daemon
.\build\windows-clang-release\bin\yucca.exe

# 3. talk to it
.\build\windows-clang-release\bin\yuccactl.exe tree
```

Yucca searches for its config in this order:

1. `--config <path>`
2. `%APPDATA%\yucca\config`
3. `%USERPROFILE%\.config\yucca\config`
4. `%XDG_CONFIG_HOME%\yucca\config`
5. `~/.config/yucca/config`

If none of those exist, a built-in Sway/i3-style default loads so you can try
it before writing your own config.

## Configuration

The full list of supported directives, criteria, and partial-support corners
is in [`docs/sway_compatibility.md`](docs/sway_compatibility.md). A working
example:

```text
set $mod Mod1

bindsym $mod+Return exec wt
bindsym $mod+Shift+q kill
bindsym $mod+1 workspace 1:Main
bindsym $mod+h focus left
bindsym $mod+l focus right
bindsym $mod+Shift+h move left
bindsym $mod+Ctrl+Shift+c reload

default_border pixel 2
client.focused #f9e2af #1e1e2e #11111b #f9e2af #f9e2af

gaps inner 8
gaps outer 4

for_window [class="^YourBrowserClass$"] border normal
assign     [class="^YourMusicAppClass$"] workspace 6:Other

exec_always wt
```

Directives Yucca refuses (loudly, with a parse error):

- `output …`, transparency, damage tracking — Wayland-compositor concerns.
- `bar { … }` — Yucca ships no status bar. Pair it with any Windows bar.
- Floating-window resize/move commands — the daemon runs strict-tiling.

## CLI

```text
yucca --help                       # daemon help
yucca --version                    # 0.1.0
yucca --config PATH                # load PATH instead of default search

yuccactl --help                      # client help
yuccactl <command> [args...]         # send a Sway/i3-style command
yuccactl tree                        # dump engine state to daemon stderr
yuccactl reload                      # re-read config from disk
```

`yuccactl` parses the command locally as an early diagnostic, then forwards
the raw text to the daemon over the named pipe so the daemon's parser is
the source of truth.

## Build from source

Yucca is a C++23 CMake project. The Windows daemon builds with
[LLVM-MinGW UCRT](https://github.com/mstorsjo/llvm-mingw); the
platform-neutral core also builds and tests on Linux clang for CI.

### Windows

Prerequisites: LLVM-MinGW UCRT, CMake 3.28+.

```powershell
winget install MartinStorsjo.LLVM-MinGW.UCRT

git clone https://github.com/burakkose/Yucca.git
cd Yucca

# Release build (recommended for daily use)
cmake --preset windows-clang-release
cmake --build --preset windows-clang-release --parallel

# Debug build with tests (for development)
cmake --preset windows-clang
cmake --build --preset windows-clang --parallel
```

Binaries land in `build\<preset>\bin\` (`yucca.exe`, `yuccactl.exe`).
Release is about 10× smaller and noticeably faster than debug.

Static analysis (clang-tidy with `WarningsAsErrors: '*'`):

```powershell
cmake --preset windows-analyze
cmake --build --preset windows-analyze --parallel
```

UBSan: `windows-ubsan` preset. ASan/TSan: not supported on Windows ARM64
because compiler-rt doesn't ship those runtimes for
`aarch64-w64-windows-gnu`; run them under WSL via the Linux `sanitizers`
preset.

### Linux (core + runtime only)

```bash
git clone https://github.com/burakkose/Yucca.git
cd Yucca
make test
make format-check
```

This builds the core, config, IPC, platform, and runtime modules with the
fake backend and runs the unit suite. The Win32 backend is skipped on
Linux. `make windows-configure` runs a smoke configure with MinGW to catch
accidental POSIX dependencies in shared code.

## Architecture

```text
Win32 callbacks / hotkeys / IPC / timers
                 │
                 ▼  typed events
Runtime controller  (modules/runtime)
                 │  reconcile · focus · effect dispatch
                 ▼
Core engine         (modules/core)
                 │  layout tree · commands · classification
                 ▼  effects
Win32 backend       (modules/win32)
                    placement · focus · hotkeys · VD sync
```

The core has no `HWND`s and no Win32 includes; it talks to the backend
through the `BackendLike` concept in `modules/platform`. The full
invariants are in [`docs/architecture.md`](docs/architecture.md); the
module map is in [`docs/project_layout.md`](docs/project_layout.md).

## Roadmap

0.2 focuses on:

- A signed installer.
- A first-run config generator.
- A small, stable `yuccactl` query subset for external status bars.
- Tiling primitives surfaced as gaps during Sway/i3-parity work.

Detailed open work lives on the GitHub issue tracker.

## Contributing

Bug reports, Sway/i3-grammar edge cases, Win32 quirks, and core engine
improvements are all welcome. Start with [`CONTRIBUTING.md`](CONTRIBUTING.md),
then read [`AGENTS.md`](AGENTS.md) for the cross-tool documentation
entrypoint. Please follow [`CODE_OF_CONDUCT.md`](CODE_OF_CONDUCT.md), and
file security issues through the private process in [`SECURITY.md`](SECURITY.md).

## Acknowledgements

Yucca owes the obvious debt to [Sway/i3](https://swaywm.org/) and
[i3](https://i3wm.org/) for the command grammar and the keyboard-driven
workflow it brings to Windows.

## License

[MIT](LICENSE).
