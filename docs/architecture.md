# Architecture

Yucca provides a Sway/i3-like tiling workflow on Windows without becoming a
compositor or replacing the shell.

## Core rule

One runtime controller owns all mutable WM state. Everything else posts typed
events.

```text
Win32 callbacks, hotkeys, IPC, config watcher, timers
        │
        ▼
Typed event queue
        │
        ▼
Runtime controller       (single-owner; only mutates here)
        │
        ▼
Core state + layout engine
        │
        ▼
Effects
        │
        ▼
Win32 backend
```

The controller is intentionally single-owner. Win32 callbacks, hotkeys, and
IPC handlers enqueue events; they never mutate layout state directly.

Normal window discovery is incremental: Win32 captures a platform-neutral
snapshot for one top-level `WindowId`, and the controller classifies only that
window. Native workspace membership is resolved by the controller after the
callback returns, never through a message-pumping COM call inside the callback.
Full top-level enumeration is reserved for startup, explicit reconciliation,
and a coalesced one-second recovery audit that catches lost or racy native
notifications. Recovery reconciliation is deferred until all other events in a
drained batch have run, so hotkeys, IPC, focus, and exit cannot sit behind an
`EnumWindows` pass.

## Module boundaries

| Module             | Responsibility                                                    |
| ------------------ | ----------------------------------------------------------------- |
| `modules/core`     | IDs, geometry, commands, classification, layout, events, effects. No Win32. |
| `modules/config`   | Sway/i3-subset config parser. Produces core `Command`s, `WindowRule`s, bindings, variables. |
| `modules/ipc`      | Header-only IPC constants (pipe name, response prefixes, byte limits). |
| `modules/platform` | The `BackendLike` concept — the only seam between core and backend. Template dispatch, no virtual base. |
| `modules/runtime`  | Config loading, incremental lifecycle handling, recovery reconciler, controller actor, effect dispatch. |
| `modules/win32`    | Windows backend. Raw `HWND` stays behind concrete RAII wrappers (message windows, hotkey registry, event subscriptions, window catalog). |
| `apps/yucca`      | Daemon entrypoint that runs the controller on Windows.           |
| `apps/yuccactl`     | CLI client. Windows builds send commands to the daemon over a named pipe; non-Windows builds validate command parsing. |

## Effects before side effects

Command execution mutates core state first and returns effects (`ApplyLayout`,
`FocusWindow`, `RunProcess`, `RequestReconcile`). Applying effects is backend
work. Backend failures become structured errors or events; they do not mutate
layout state directly.

Focus commands that change the focused window emit the updated placement
snapshot before the native focus effect. This ordering is required for
tabbed/stacked containers: the target child must become the visible placement
and the active title metadata must reach the backend before Windows is asked to
move foreground focus.

## Layout model

Workspaces keep an i3-like container tree for tiled placement. The public
workspace `windows` vector remains the stable focus/order view; placement
snapshots are computed from nested split containers.

- `split h|v` affects only the focused subtree where the next tile is
  inserted.
- Directional focus walks the tree instead of choosing by geometry: it
  climbs from the focused scope until an ancestor's split axis matches
  the requested direction, then descends into the adjacent visible
  subtree.
- `focus parent` and `focus child` adjust that scope through a
  `WindowId` anchor resolved against the current tree on every command,
  so normalization and removals cannot leave stale tree paths.
- Directional moves mutate the tree (not a flat list) and create
  implicit split containers when a move crosses the current parent
  orientation, matching i3.
- Keyboard resize mutates split-child weights in the nearest ancestor
  whose orientation matches the requested dimension; the placement step
  converts weights back to pixel-tight rectangles.

## IPC

The first Windows transport is a local named pipe. `yuccactl` sends one
UTF-8 command per message and receives one UTF-8 response line. The daemon
reparses the command before queuing it as a typed runtime event; `ok` means
the command was accepted into the actor queue, not that every backend side
effect succeeded.

This is **not** i3 IPC wire compatibility yet. The command language is
Sway/i3-like; the transport is Windows-native.

## Strict tiling

The Windows daemon runs in strict-tiling mode. Floating commands parse
(for compatibility and tests) but the daemon ignores them at apply time.

Strict tiling treats native move/size attempts as Windows drift unless the
native operation has clear WM semantics:

- Native mouse resize updates split weights.
- No-op movement reapplies the current layout.
- Native minimize records a persistent minimized state and reflows the
  workspace until Windows reports restore.
- Native maximize is treated as drift: the backend restores the native
  maximized window and the runtime force-reapplies tiling instead of
  mutating core fullscreen state.

Yucca fullscreen is an explicit layout command. Ordinary focus changes and
new-window insertion clear stale workspace fullscreen before tiling
resumes. Real mouse drags become typed drop events that move the dragged
window relative to the target tile in the tree, or snap back when there is
no nearby target.

`move container to workspace` follows the moved window to its target
workspace. Only the active binding mode's hotkeys are registered, so
mode-local bare keys (`Return`, `Escape`) are not captured while the
default mode is active.

## Virtual Desktops

Named workspaces from config bindings and `assign` rules are materialized
before window reconciliation; the first numbered workspace binding becomes
the initial active workspace. The runtime reports logical workspace
membership to the backend when the active workspace or window membership
changes, not on every focus-only snapshot.

The Win32 backend maps logical workspaces to Windows Virtual Desktops when
the OS desktop COM service is available. If native desktop sync is
unavailable or fails, Yucca leaves inactive workspace windows visible
rather than hiding them under daemon ownership.

## What the current slice proves

- Linux can build and test the core without Windows.
- Linux can test the runtime controller through a fake backend.
- Win32 code is isolated behind `WIN32`.
- Backend dispatch is template-based and checked at compile time.
- Sway/i3-like command parsing fails unsupported input explicitly.
- Layout placements are pure snapshots.
- Splits are represented as a nested tree, not a single workspace axis.
- Directional moves and mouse drops update the tree instead of preserving
  arbitrary native rectangles.
- Classification policy can be tested from synthetic facts.
- Backend failures are diagnostics or structured errors, not silent
  fallbacks.
- Create, show, name-change, uncloak, and shell-created notifications carry
  targeted discovery snapshots instead of requesting a global window scan.
- Adjacent duplicate discoveries for one `WindowId` collapse to the newest
  snapshot. Intervening events remain FIFO barriers so metadata stabilization
  never crosses focus, workspace, reload, or another window's discovery.
- Global hotkeys sync logical focus from the foreground `HWND` before
  command dispatch, so commands target the clicked foreground window.
- Initialization applies the startup layout and then focuses the active
  workspace window when one exists. Reconciliation never forces native
  focus afterward, so discovery and reload bursts do not steal input.
- Placement snapshots mark the focused window so the backend can draw a
  thin red focus border independently of layout policy.
- Keyboard and IPC focus changes apply their updated focus/visibility snapshot
  before pushing native focus, so split focus chrome and tab/stack active titles
  cannot wait for a later foreground or reconciliation event.
- The runtime caches the latest snapshot for navigation and diffs
  model-driven applies against the last successful backend apply.
- Native drift reapply events stay forceful so tiled windows snap back
  even when the WM model did not change.
- Native workspace activations enter the actor as typed events, letting
  the runtime follow mouse-driven Virtual Desktop changes. The Win32
  backend uses a dedicated desktop-switch hook as the wake signal and
  keeps COM desktop polling on the backend message-pump path.
- `tests/benchmarks/interaction_benchmarks` measures focus, resize,
  workspace, and drag hot paths without third-party benchmark deps.
