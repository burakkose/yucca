# Yucca Agent Guide

This repository is intended to be built by humans and AI agents. This file is
the cross-tool entrypoint; it points to canonical docs instead of restating
every rule.

- canonical policy: `CONTRIBUTING.md` and `docs/`
- architecture: `docs/architecture.md`
- Win32 constraints: `docs/win32_constraints.md`
- C++ rules: `docs/cpp_style.md`
- layout map: `docs/project_layout.md`
- workflow playbooks: `.github/skills/<name>/SKILL.md`
- subtree invariants: nearest local `AGENTS.md`

## Operating posture

- Keep the core independent from Win32. Raw `HWND` and Win32 callbacks must not
  enter `modules/core`.
- The WM actor is the only future owner of mutable WM state. Backends, hotkeys,
  IPC, file watchers, and timers enqueue typed events.
- Treat Windows as eventually consistent. Every backend operation is fallible,
  and failures become events or structured errors.
- Do not add compositor, shell replacement, wlroots, or GUI-framework
  dependencies.
- Add tests for core behavior on Linux before depending on Windows integration.
- Update the nearest docs when changing behavior, invariants, public APIs,
  build commands, or agent workflow.

## Build quick start

Linux / WSL:

```bash
make test
make format-check
```

Windows (native, with LLVM-MinGW UCRT on PATH):

```powershell
.\build.ps1 test
.\build.ps1 format-check
```

`build.ps1` mirrors the Makefile targets — `build`, `test`, `format`,
`format-check`, `analyze`, `release`, `ubsan`, `clean`, `help`. Run
`.\build.ps1 help` for the full list.

## Local `AGENTS.md` files

Read the nearest local file before editing:

- `modules/core/AGENTS.md`
- `modules/config/AGENTS.md`
- `modules/ipc/AGENTS.md`
- `modules/platform/AGENTS.md`
- `modules/runtime/AGENTS.md`
- `modules/win32/AGENTS.md`
- `tests/core/AGENTS.md`

## Hard rules worth restating

- public headers are self-contained and documented
- no owning raw pointers in public APIs
- prefer concepts/templates over virtual dispatch unless runtime polymorphism is
  necessary
- no broad catch-and-ignore error handling
- no silent fallbacks on unsupported Sway/i3 commands
- no Win32 calls from layout or command code
- one coherent concern per change
