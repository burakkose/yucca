---
name: code-build
description: Build, format, analyze, and configure Yucca correctly.
---

# Code Build

Preferred commands (Linux / WSL):

```bash
make build
make test
make format-check
make analyze
make sanitizers
```

Preferred commands (Windows, with LLVM-MinGW UCRT on PATH):

```powershell
.\build.ps1 build
.\build.ps1 test
.\build.ps1 format-check
.\build.ps1 analyze
.\build.ps1 ubsan
```

`build.ps1` mirrors the Makefile target set. Run `.\build.ps1 help` for the
full list.

Use `PRESET=<name>` and `JOBS=<count>` for Makefile targets that honor them.
Use `-Preset <name>` and `-Jobs <n>` for `build.ps1`.

