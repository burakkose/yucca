---
name: test-execution
description: Choose and run the right Yucca tests.
---

# Test Execution

Primary commands (Linux / WSL):

```bash
make test
make test-core
make sanitizers
```

Primary commands (Windows):

```powershell
.\build.ps1 test
.\build.ps1 ubsan
```

Add or update tests when command parsing, layout behavior, classification,
events, effects, or public contracts change.

