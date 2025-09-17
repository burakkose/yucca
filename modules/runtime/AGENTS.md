# Runtime Module Guide

`modules/runtime` is the orchestration layer that turns the platform-neutral
core engine and a `BackendLike` implementation into a running daemon. It owns
config loading, hotkey registration, the reconcile loop, the typed effect
dispatcher, the focus tracker, and the diagnostics stream.

## Layout

- `include/yucca/runtime/controller.hpp` — class declaration for
  `WindowManagerController<Backend>` and the option / diagnostic structs.
- `include/yucca/runtime/controller.inl` — master template-implementation
  file. Holds only the namespace open, the `detail::` free-helper block
  (drag-target geometry, placement search), and includes for the per-concern
  partials.
- `include/yucca/runtime/detail/controller_*.inl` — one partial per concern:
  - `controller_lifecycle.inl` — ctor, `initialize`, `run_once`, `run`,
    accessors (`exit_requested`, `current_mode`, `diagnostics`, `layout`).
  - `controller_config.inl` — `reload_config`, `register_config_hotkeys`,
    `run_startup_commands`.
  - `controller_reconcile.inl` — `reconcile_windows`, including the
    cloaked-leftover and kill-debounce auto-forget heuristics and the
    persistent-ignore guard.
  - `controller_layout.inl` — `apply_current_layout`, `apply_layout_snapshot`,
    placement-cache management.
  - `controller_workspace_sync.inl` — workspace ↔ native-desktop sync,
    failed-move revert, `workspace_name_for_window`,
    `adopt_current_native_workspace`.
  - `controller_focus.inl` — cross-workspace pending focus,
    `focus_active_window`, `sync_foreground_focus`.
  - `controller_events.inl` — `handle_event` (the giant `std::visit` over
    `core::Event`).
  - `controller_commands.inl` — `apply_command`, `apply_effect`,
    `apply_effects` (the giant `std::visit` over `core::Effect`).
  - `controller_diagnostics.inl` — `note`, `dump_state_to_diagnostics`.
- `src/config_loader.cpp` — text-file loading + default config search paths.
- `src/controller_support.cpp` — non-template helpers used by the controller
  (insertion planning, rule application, hotkey deduplication, etc.).

The partials are intentionally NOT direct-include-safe. They assume
`controller.hpp` has been parsed and the `detail::` helper block is in
scope. Each partial carries a header comment forbidding direct inclusion.

## Invariants

- The controller is the only owner of mutable WM state in the running
  daemon. Backends, hotkeys, IPC, file watchers, and timers enqueue typed
  events that the controller dispatches through `handle_event`.
- Every backend operation is fallible; failures surface either as events or
  as structured `RuntimeError` values.
- `apply_command` only translates a `core::Command` into `core::Effect`s
  via the engine; effects are dispatched by `apply_effect`. Never sneak a
  side effect into `apply_command` — that path needs to stay testable
  against the pure engine.
- The kill-debounce auto-forget and cloaked-leftover auto-forget are
  symmetric in cadence but differ in persistence:
  - Cloaked path: window comes back automatically if the OS un-cloaks it.
  - Kill-ignored path: window is added to `dropped_after_kill_ignored_`
    and stays out until a real `WindowDestroyedEvent` clears the mark.
- When the daemon receives a `RequestReloadConfigEffect`, it re-reads from
  disk, re-applies `LayoutOptions`, re-registers hotkeys, re-runs
  `exec_always` startups, and reconciles. The `ReloadCommand` must map to
  `RequestReloadConfigEffect`, not `RequestReconcileEffect`.

## Adding a new effect

1. Add the variant in `modules/core/include/yucca/core/effect.hpp`.
2. Add a handler branch in `controller_commands.inl::apply_effect`.
3. If the engine emits the new effect, add the engine path in
   `modules/core`. If the effect is purely runtime-side (e.g.,
   `DumpStateEffect`), only the runtime path is needed.
4. Add a runtime unit test in `tests/core/runtime_tests.cpp` driving the
   effect through a `FakeBackend`.

## Adding a new event

1. Add the variant in `modules/core/include/yucca/core/event.hpp`.
2. Add a handler branch in `controller_events.inl::handle_event`.
3. Make sure the variant is exhaustively handled (the `std::visit` over
   `core::Event` does not have a default; missing branches are a compile
   error, which is intentional).
4. Add a regression test that exercises the new event end-to-end.
