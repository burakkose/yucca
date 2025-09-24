---
name: code-review
description: Review Yucca changes for correctness, safety, and architecture drift.
---

# Code Review

Focus on:

- Win32 leakage into core
- mutable state outside the future WM actor
- silent backend failure handling
- unsupported Sway/i3 commands that do not fail explicitly
- missing tests for command, layout, or classification behavior
- stale docs near changed invariants

