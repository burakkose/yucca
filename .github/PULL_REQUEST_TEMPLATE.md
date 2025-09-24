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

- [ ] `make test` passes
- [ ] `make format-check` passes
- [ ] `make analyze` passes (when touching `modules/` or `apps/`)
- [ ] Windows build passes when the change touches `modules/win32` or
      `apps/yucca` / `apps/yuccactl`
- [ ] New behaviour has at least one test in `tests/`
- [ ] `[Unreleased]` in `CHANGELOG.md` updated for user-visible changes
- [ ] Relevant docs in `docs/` updated when invariants, behaviour, or
      public APIs changed

## Notes for reviewers

<!-- Anything worth flagging: tradeoffs, known follow-ups, related issues. -->
