---
name: agent-collaboration
description: Operate as a Yucca agent with an evidence-based, architecture-aware posture.
---

# Agent Collaboration

- Start from `AGENTS.md`.
- Keep claims tied to source files, command output, or tests.
- Use the rubber-duck agent before broad architecture changes or after a
  stubborn failure.
- Track multi-phase work in the session plan, not in repository notes.
- End substantial tasks with `docs/development/agent_handoff.md`.

Bias checks:

- The core must remain Win32-free.
- Backend failures must not mutate layout state directly.
- A green build is not proof that command semantics are correct; add focused
  tests for changed behavior.

