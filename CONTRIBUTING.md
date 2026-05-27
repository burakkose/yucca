# Contributing to Yucca

Thanks for considering a contribution. Yucca is a Windows-native tiling
window manager with a Linux-testable core; bug reports, Sway/i3-grammar edge
cases, Win32 quirks, and core engine improvements all move it forward.

## Quick start

```bash
# 1. clone
git clone https://github.com/burakkose/yucca.git
cd yucca

# 2. build + test the platform-neutral core (fast path, Linux / WSL)
make test

# 3. check formatting
make format-check
```

On Windows, with LLVM-MinGW UCRT on PATH:

```powershell
.\build.ps1 test
.\build.ps1 format-check
```

`build.ps1` is the Windows-native mirror of the Makefile; run
`.\build.ps1 help` to see every target.

## Required tools

- CMake 3.28+ and Ninja.
- Linux / WSL: GCC and `clang-format-19` or newer. Ubuntu 24.04's default
  `clang-format` package (`clang-format-18`) does not understand keys used
  in `.clang-format` such as `BreakAfterReturnType: ExceptShortType`; install
  `clang-format-19` instead (`sudo apt-get install clang-format-19`).
- Windows: LLVM-MinGW UCRT (ships a recent `clang`, `clang-tidy`, and
  `clang-format` in one bundle, so no extra version pinning is needed).

## Where things live

```text
apps/             daemon (yucca) and CLI client (yuccactl)
modules/core/     platform-neutral engine: commands, layout, classification
modules/config/   Sway/i3-subset config parser
modules/ipc/      pipe protocol constants (header-only)
modules/platform/ BackendLike concept — the only core ↔ backend seam
modules/runtime/  controller actor, reconcile loop, effect dispatch
modules/win32/    Windows backend implementation
tests/core/       Linux-testable behavior tests; uses a fake backend
docs/             architecture, style, config grammar, examples
```

The detailed map is in [`docs/project_layout.md`](docs/project_layout.md);
architecture invariants are in [`docs/architecture.md`](docs/architecture.md).

## Workflow

1. Read [`AGENTS.md`](AGENTS.md), [`docs/cpp_style.md`](docs/cpp_style.md),
   [`docs/architecture.md`](docs/architecture.md),
   [`docs/win32_constraints.md`](docs/win32_constraints.md), and the
   nearest local `AGENTS.md` to the directory you're editing.
2. Keep reusable logic in `modules/`, executables thin in `apps/`, and
   tests in `tests/`.
3. Make the smallest coherent change that fully solves the task.
4. Update docs in the same change when behavior, invariants, public APIs,
   build commands, or developer workflows change.
5. Add or extend the narrowest relevant test first.

## Verification

Linux / WSL:

```bash
make test            # core + runtime unit suite
make format-check    # clang-format
make analyze         # clang-tidy with WarningsAsErrors: '*'
make sanitizers      # ASan/UBSan/TSan
```

Windows:

```powershell
.\build.ps1 test          # core + runtime unit suite
.\build.ps1 format-check  # clang-format
.\build.ps1 analyze       # clang-tidy with WarningsAsErrors: '*'
.\build.ps1 ubsan         # UBSan (ASan/TSan unavailable on Windows ARM64)
```

## C++ rules

The full rules live in [`docs/cpp_style.md`](docs/cpp_style.md). Short
version:

- RAII; no `new`/`delete`/`malloc`/`free`.
- `std::expected` for recoverable failures, not `bool` + out params.
- `std::string_view` and `std::span` for read-only inputs.
- No owning raw pointers, no `void*` in public APIs.
- Concepts/templates over virtual dispatch unless runtime polymorphism is
  required.
- No `HWND` or Win32 includes in `modules/core`.
- Public headers self-contained, with a short purpose-first doc comment.

## Filing issues

- **Bugs:** include `yucca --version`, your Windows build, the minimal
  config that reproduces, and the steps to reproduce.
- **Sway/i3 grammar gaps:** point at the directive you expected, the Sway/i3
  docs that define it, and what Yucca actually did (parse error, silent
  ignore, wrong behavior). Behavioral differences vs Sway/i3 are not
  bugs on their own — Yucca targets grammar compatibility, not
  behavior parity.
- **Security:** please use GitHub's
  [private vulnerability reporting](https://github.com/burakkose/yucca/security/advisories/new)
  rather than a public issue.

## Code of conduct

Yucca follows the [Contributor Covenant v2.1](CODE_OF_CONDUCT.md).
Please read it before participating.
