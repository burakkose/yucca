---
name: code-build
description: Build, format, analyze, and configure Yucca correctly.
---

# Code Build

Preferred commands:

```bash
make build
make test
make format-check
make analyze
make sanitizers
make windows-configure
```

Use `PRESET=<name>` and `JOBS=<count>` for Makefile targets that honor them.

Use `make windows-configure` only when a Windows cross toolchain is installed.

