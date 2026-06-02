# yucca

A keyboard-driven tiling window manager for Windows, with a Sway/i3 config grammar.

[![CI](https://github.com/burakkose/yucca/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/burakkose/yucca/actions/workflows/ci.yml)
[![License](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![C++23](https://img.shields.io/badge/C%2B%2B-23-00599C.svg)](https://en.cppreference.com/w/cpp/23)

yucca tiles your Windows desktop the way Sway and i3 tile Linux. It reads a
Sway/i3-style config, registers your hotkeys, and arranges windows into a tree
of splits. It does not replace the shell, does not require Administrator, and
leaves Explorer, the taskbar, and your existing apps alone.

yucca aims for **config-grammar compatibility** with Sway/i3, not behavior
parity. Windows differs from a Wayland compositor in fundamental ways (focus
rules, virtual desktops, custom-painted chrome), so yucca makes Windows-native
decisions while reusing the config language you already know.

The name comes from Joshua Tree National Park. The Joshua tree itself is a
species of yucca.

[Quick start](#quick-start) · [Configuration](#configuration) · [Build](#build-from-source) · [Architecture](#architecture) · [Sway/i3 compatibility](docs/sway_compatibility.md)

---

## Status

**0.1.0 — first public slice.** Usable for a daily tiling workflow. The IPC
protocol and config grammar may still change between 0.x releases.

There is no installer yet. You build from source.

## Note from the creator

I spent a decade running tiling window managers on Linux, mostly i3 and later
Sway, and my day job is now on Windows. Tiling on its own wasn't what made
that workflow good; the i3 config grammar and the keyboard model around it
were.

There are already good Windows tiling projects worth a look:
[GlazeWM](https://github.com/glzr-io/glazewm),
[komorebi](https://github.com/LGUG2Z/komorebi), and
[Whim](https://github.com/dalyIsaac/Whim). They each take their own direction,
and I happened to want something narrower in shape and license.

yucca is a small native single-binary daemon that does one job today: strict
tiling, with stacked and tabbed containers. It ships no bar; pair it with any
Windows bar you like, though whether yucca grows its own later is a decision
I am leaving open. It is opinionated; the opinion is mostly "match i3 unless
Windows forces a different answer." If that's also what you want, it's for you.

## Features

- Sway/i3 config grammar — `bindsym`, `exec`, `mode`, `assign`, `for_window`,
  `gaps`, `client.focused`, and the focus/move/workspace commands.
- Tiling tree with nested splits, directional focus and move, and keyboard
  resize.
- Workspaces map to Windows Virtual Desktops when the COM API is available.
- Strips native chrome and detects apps that paint their own non-client area.
- `yuccactl` CLI for scripts and hotkeys; `yuccactl tree` dumps engine state.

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

yucca searches for its config in this order:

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

Directives yucca refuses (loudly, with a parse error):

- `output …`, transparency, damage tracking — Wayland-compositor concerns.
- `bar { … }` — yucca ships no status bar. Pair it with any Windows bar.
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

yucca is a C++23 CMake project. The Windows daemon builds with
[LLVM-MinGW UCRT](https://github.com/mstorsjo/llvm-mingw); the
platform-neutral core also builds and tests on Linux clang for CI.

### Windows

Prerequisites: LLVM-MinGW UCRT, CMake 3.28+.

```powershell
winget install MartinStorsjo.LLVM-MinGW.UCRT

git clone https://github.com/burakkose/yucca.git
cd yucca

# Release build (recommended for daily use)
.\build.ps1 release

# Debug build with tests (for development)
.\build.ps1 test
```

`build.ps1` is the Windows mirror of the Makefile; run `.\build.ps1 help`
for every target (`build`, `test`, `format`, `format-check`, `analyze`,
`release`, `ubsan`, `clean`). Binaries land in `build\<preset>\bin\`
(`yucca.exe`, `yuccactl.exe`). Release is about 10× smaller and noticeably
faster than debug.

Static analysis (clang-tidy with `WarningsAsErrors: '*'`):

```powershell
.\build.ps1 analyze
```

UBSan: `.\build.ps1 ubsan`. ASan/TSan: not supported on Windows ARM64
because compiler-rt doesn't ship those runtimes for
`aarch64-w64-windows-gnu`; run them under WSL via the Linux `sanitizers`
preset.

### Linux (core + runtime only)

```bash
git clone https://github.com/burakkose/yucca.git
cd yucca
make test
make format-check
```

This builds the core, config, IPC, platform, and runtime modules with the
fake backend and runs the unit suite. The Win32 backend is skipped on
Linux.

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

## Contributing

Bug reports, Sway/i3-grammar edge cases, Win32 quirks, and core engine
improvements are all welcome. Start with [`CONTRIBUTING.md`](CONTRIBUTING.md),
then read [`AGENTS.md`](AGENTS.md) for the cross-tool documentation
entrypoint. Please follow [`CODE_OF_CONDUCT.md`](CODE_OF_CONDUCT.md). For
security issues, use GitHub's
[private vulnerability reporting](https://github.com/burakkose/yucca/security/advisories/new)
rather than a public issue.

## Acknowledgements

yucca owes the obvious debt to [Sway](https://swaywm.org/) and
[i3](https://i3wm.org/) for the command grammar and the keyboard-driven
workflow it brings to Windows.

## License

[MIT](LICENSE).
