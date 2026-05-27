## Summary

<!-- One or two sentences: what does this change do? -->

## Why

<!-- The user-facing problem this solves, or the cleanup it enables. -->

## Type

- [ ] Bug fix
- [ ] New feature / behaviour change
- [ ] Config grammar (added or fixed a Sway/i3 directive)
- [ ] Refactor / internal cleanup
- [ ] Documentation only
- [ ] Build / CI / tooling

## Verification

- [ ] Tests pass (`make test` on Linux / `.\build.ps1 test` on Windows)
- [ ] Format check passes (`make format-check` / `.\build.ps1 format-check`)
- [ ] Static analysis passes when touching `modules/` or `apps/`
      (`make analyze` / `.\build.ps1 analyze`)
- [ ] Windows build passes when the change touches `modules/win32` or
      `apps/yucca` / `apps/yuccactl` (`.\build.ps1 test`)
- [ ] New behaviour has at least one test in `tests/`
- [ ] Relevant docs in `docs/` updated when invariants, behaviour, or
      public APIs changed

## Notes for reviewers

<!-- Anything worth flagging: tradeoffs, known follow-ups, related issues. -->
