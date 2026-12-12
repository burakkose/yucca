# Agent Handoff

## Outcome

Latest bug-fix pass (native fullscreen hotkey passthrough and stacked Teams
window-sharing recovery):

- Added platform-neutral `NativeFullscreenFacts` and
  `should_passthrough_hotkeys_to_fullscreen` in `modules/core` to identify
  native borderless fullscreen windows (such as fullscreen browser DevBox RDP
  sessions or games) without catching Yucca-stripped tiles or shell windows.
- Added an optional passthrough predicate to `LowLevelKeyboardHook`
  (`WH_KEYBOARD_LL`) and wired a lock-free, allocation-free foreground check in
  `Win32Backend` so bound host chords pass through to native fullscreen windows
  instead of swallowing keys or stranding modifier state.
- Replaced collapsed-container `HWND_NOTOPMOST` handling with
  `maintain_collapsed_z_order`: hidden stacked/tabbed siblings stay
  `WS_VISIBLE` (preserving Teams/WGC screen sharing), topmost hidden siblings
  sink to `HWND_BOTTOM` first, visible active collapsed-container leaves stay
  non-topmost below Yucca's overlays, the visible focused window raises to
  `HWND_TOP` (and focuses synchronously), and any still-occluding non-topmost
  hidden sibling sinks afterward so normal stack switches do not flash another
  sibling or the desktop. `EVENT_OBJECT_SHOW`, `EVENT_OBJECT_LOCATIONCHANGE`,
  and the one-second audit timer lower any hidden sibling that rises above the
  focused window.
- Set `WIN32_EXECUTABLE TRUE` on the `yucca` target on Windows so launching the
  daemon from a desktop launcher does not spawn a console window, and replaced
  all `std::println(stderr, ...)` calls in `modules/win32` with non-throwing
  `std::fputs(..., stderr)` so unattached `stderr` cannot throw
  `std::system_error`.
- Updated runtime `WindowFocusedEvent` handling so an explicit tab/stack bar
  click (`foreground_already_changed == false`) on an already-focused window
  forces layout reapply and `focus_window`, while OS foreground echoes
  (`foreground_already_changed == true`) remain a no-op.
- Updated `docs/win32_constraints.md` with the new hotkey passthrough,
  collapsed-container Z-order, bottom-of-topmost tab bar, and GUI-subsystem
  `stderr` invariants.
- Ignored Microsoft Teams' fixed-size `Meeting compact view` Picture-in-Picture
  overlay (by both process+title signature and pre-rename `caption && !resizable`
  style), positioned `TabBarOverlay` at the bottom of the topmost band so
  Teams' `Sharing control bar` stays visible above the strip while managed
  windows and hidden stacked siblings stay strictly below it, and excluded
  minimized children from collapsed-container `TabBarInfo` rows and MRU
  selection so minimized windows (such as Teams' main meeting window during
  screen sharing) do not create blank ghost rows.
- Added focused core and runtime regression tests in
  `tests/core/classification_tests.cpp`, `tests/core/tree_snapshot_tests.cpp`,
  and `tests/core/runtime_tests.cpp`.

Prior stability pass (2026-10-14):

- Fixed keyboard/IPC focus transitions so a changed focus emits and applies the
  new placement snapshot before native focus is pushed. Tabbed and stacked
  containers now expose the target child and update `TabBarInfo::active_index`
  immediately instead of waiting for an unrelated reapply/reconcile event.
- Made the Win32 tab/stack title overlay paint the new active segment in the
  same actor turn after positioning it, rather than leaving the old title
  highlighted until the next bounded message-pump pass.
- Preserved the lightweight path for no-op focus commands: an unchanged focused
  window still emits only the focus effect and does not compute/apply a new
  snapshot.
- Extended focus effect, runtime hotkey, tabbed, and stacked regression coverage.

Prior native-interaction handoff:

Continued and validated the current native-interaction change set.

- Added native resize completion as a typed core event and runtime path that
  updates layout split weights instead of keeping arbitrary native rectangles.
- Preserved minimized tiled windows in the layout tree so restore returns them
  to their previous split context while excluding them from visible placement.
- Added runtime workspace synchronization through the platform backend seam so
  Win32 can map Yucca workspaces to Windows Virtual Desktops before placement.
- Added backend-owned focused-window border overlays and conservative drag
  snap-back behavior for far cursor releases.
- Updated architecture, Sway/i3 compatibility, and Win32 constraint docs for the
  new native resize, minimize, virtual desktop, and focus-border invariants.
- Fixed a release-build portability issue in command parsing by avoiding a
  pointer declaration for a `std::string_view` iterator.
- Built and launched the release daemon from `build\release\bin\yucca.exe`.
- Stopped the release daemon after manual UX testing exposed runtime issues.
- Disabled resize hotkey auto-repeat, changed native maximize to force-retile
  instead of core fullscreen, and reduced Virtual Desktop sync churn by verifying
  desktop membership, skipping redundant moves, limiting no-activate shows to
  active workspace windows, and switching OS desktops only when Yucca's active
  workspace changes.
- Added a typed native workspace activation event and runtime test so Windows
  Virtual Desktop mouse switches can be followed by the WM model.
- Added `yucca_interaction_benchmarks` for repeatable focus, resize, workspace
  switch, and drag snap-back timing.
- Added a dedicated `EVENT_SYSTEM_DESKTOPSWITCH` WinEvent subscription that
  wakes the backend poll path and dirty-marks native desktop mappings without
  doing COM work in the callback.
- Dirty-tracked Windows Virtual Desktop mapping sync and exposed Win32
  Virtual Desktop diagnostics counters/timings for sync latency investigation.
- Aligned core focus traversal with i3's tree model for the supported split
  subset: directional focus walks container ancestry, `focus parent`/`focus
  child` maintain a recoverable container scope, and new-window insertion honors
  that focused parent container.
- Hardened focus/move recovery so stale focus anchors and unexpected tree
  mutation repair to visible tiled windows or reattach the moved node instead of
  relying on stale child-index paths.
- Hardened the reported desktop-focus regressions: move-to-workspace now forces
  placement when workspace membership changes, unchanged focus-only snapshots no
  longer resync Windows Virtual Desktops, passive cross-workspace foreground
  focus is deferred until the matching native workspace activation, and ordinary
  focus/new-window paths clear stale Yucca fullscreen. Deferred
  cross-workspace focus also restores Yucca minimized state on activation so a
  taskbar restore cannot remain logically hidden.

## Evidence

- Current Windows test command:
  `powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1 test`
  passed (`1/1` CTest; the pre-fix run failed only the two new focus regressions).
- Current formatting/static-analysis commands:
  `.\build.ps1 format-check` and `.\build.ps1 analyze` both passed with no
  diagnostics.
- Current sanitizer command: `.\build.ps1 ubsan` passed (`1/1` CTest) with no
  sanitizer diagnostics.
- Current focus regression coverage:
  `focus_command_emits_updated_collapsed_snapshot_before_native_focus` verifies
  both `tabbed` and `stacked` snapshots precede `FocusWindowEffect`;
  `runtime_tabbed_focus_hotkey_applies_active_tab_before_native_focus` verifies
  the runtime applies the target-visible snapshot during the hotkey turn.
- Current focus benchmark:
  `build\windows-clang\bin\yucca_interaction_benchmarks.exe` measured
  `core.directional_focus` at 28,803.4 ns/iteration over 20,000 iterations with
  16 windows, including the new snapshot generation.
- Build command: `cmake --build --preset dev --parallel 2`
- Release build command: `cmake --preset release` and
  `cmake --build --preset release --parallel 2`
- Test command: `ctest --preset dev --output-on-failure`
- Focused test command:
  `ctest --test-dir build\dev --output-on-failure -R yucca.core.tests`
- Added focus coverage for tree-directional traversal, parent/child scope,
  insertion into a focused parent container, stale-scope recovery, and tree
  normalization after removal.
- Added regression coverage for user-visible workspace membership, active
  workspace, focused window, visibility, no extra workspace sync during
  same-workspace focus navigation, immediate focus-only placement apply,
  deferred native workspace focus, and minimized/fullscreen clearing when focus
  changes, deferred activation restores a minimized window, or a new window
  takes focus.
- Formatting command:
  `cmake --build --preset dev --target format-check --parallel 2`
- Benchmark command: `build\dev\bin\yucca_interaction_benchmarks.exe`
- Sanitizer preset command:
  `cmake --preset sanitizers && cmake --build --preset sanitizers --parallel 2 && ctest --preset sanitizers --output-on-failure`
  passed on Linux clang. UBSan is also available on Windows via the
  `windows-ubsan` preset; ASan and TSan are not shipped by the upstream
  LLVM compiler-rt for the Windows ARM64 target, so run those via WSL.
- Diff hygiene: `git --no-pager diff --check`
- Static analysis runs cleanly: `cmake --preset analyze && cmake --build --preset analyze`
  on Linux, and `cmake --preset windows-analyze && cmake --build --preset windows-analyze`
  on Windows -- both with `WarningsAsErrors: '*'` in `.clang-tidy`.
- Daemon state check: no matching `build\release\bin\yucca.exe` process was
  running after the stop request and fixes.

## Reported issue coverage

- Delayed tab/stack title indication: covered by the focus-effect ordering tests,
  runtime hotkey placement assertion, and same-turn Win32 overlay repaint.
- Move-to-workspace/desktop sync: covered by runtime tests that assert moved
  windows land in the target workspace, inactive source windows stay hidden, and
  later same-workspace focus navigation does not resync desktops or restore stale
  source-workspace placement.
- Interaction slowness and desktop-switch slowness: covered by
  `yucca_interaction_benchmarks`; Win32 also now avoids redundant desktop COM
  moves.
- Workspace names: covered by default-config tests for `1:Main`, `2:Internet`,
  and `3:Code`; Windows desktop renaming remains intentionally unsupported
  without a stable API.
- Resize keeps repeating after key release: covered by runtime hotkey tests that
  assert resize bindings do not opt into backend auto-repeat.
- False minimized/fullscreen drift: covered by runtime minimize/focus, native
  maximize, and core fullscreen-reset tests; Win32 restores native
  maximized/minimized state before tiling.
- Task View/native desktop mouse switches: covered by typed
  `WorkspaceActivatedEvent` and deferred-focus runtime tests; Win32 emits
  activation when the current native desktop maps to a Yucca workspace, and the
  runtime does not let earlier cross-workspace foreground events pull the model
  back.
- Mouse drag outside a tile: covered by runtime drag snap-back tests and Win32
  invalidates native placement cache on move/size completion before force
  reapply.
- Unexpected close/kill concern: covered by native maximize runtime test
  asserting no kill request is issued.

## Changed files

- `modules/core/src/layout_commands.cpp`
- `modules/win32/src/tab_bar_overlay.cpp`
- `tests/core/layout_tests.cpp`
- `tests/core/tree_snapshot_tests.cpp`
- `tests/core/runtime_tests.cpp`
- `docs/architecture.md`
- `docs/win32_constraints.md`
- `docs/development/agent_handoff.md`
- `modules/core/include/yucca/core/event.hpp`
- `modules/core/include/yucca/core/layout.hpp`
- `modules/core/src/command.cpp`
- `modules/core/src/layout_*.cpp`
- `modules/platform/include/yucca/platform/backend.hpp`
- `modules/runtime/include/yucca/runtime/controller.inl`
- `modules/runtime/src/controller_support.cpp`
- `modules/win32/include/yucca/win32/backend.hpp`
- `modules/win32/src/backend.cpp`
- `tests/core/layout*_tests.cpp`
- `tests/core/runtime_tests.cpp`
- `tests/benchmarks/interaction_benchmarks.cpp`
- `docs/architecture.md`
- `docs/project_layout.md`
- `docs/sway_compatibility.md`
- `docs/win32_constraints.md`

## Follow-up

- Windows Virtual Desktop renaming is not implemented because Microsoft does not
  expose a stable public API for it; using undocumented COM vtables would need an
  explicit project decision.
- If native desktop switch detection is still too delayed in manual testing,
  investigate `EVENT_SYSTEM_DESKTOPSWITCH` delivery on that Windows build before
  considering a full Virtual Desktop notification COM sink. Yucca's COM
  Virtual Desktop model relies on the undocumented immersive-shell interfaces
  for cross-process moves; the polling fallback should stay in place as a
  resilience net.
- If workspace switches still feel slow, inspect the new Win32 Virtual Desktop
  diagnostics before changing core layout code. Optimized core/runtime
  benchmarks were in the microsecond range; remaining latency is expected to be
  in COM desktop sync, per-window desktop membership checks, or OS-controlled
  desktop switch animation.
