# Win32 Constraints

These constraints shape core types and backend boundaries. Update this file
when Windows behavior forces a new invariant.

## Window handles and lifetime

- `HWND` values are unstable and reusable. Core code uses `WindowId`, never raw
  handles.
- The backend keeps `HWND` reuse behind a window catalog with average O(1)
  `WindowId` lookup and a stored fingerprint for stale-handle detection.
- `IsWindow` is not a guarantee that a later operation will succeed.
- Catalog-resolved windows must revalidate their stored fingerprint immediately
  before focus, close, hide, restore, and placement calls.
- Window enumeration skips candidates that disappear while facts are being
  collected, rather than manufacturing partial metadata.
- Destroy, hide, minimize, title, style, and owner changes can race every
  backend call.
- Cleanup is idempotent and happens through events.

## Threading and callbacks

- Win32 callbacks never mutate WM state.
- Hooks and window events enqueue typed events and return quickly.
- Create, show, name-change, uncloak, and `HSHELL_WINDOWCREATED` notifications
  first reject child HWNDs, then capture one platform-neutral window snapshot.
  They must not request full enumeration. Adjacent duplicate discoveries for
  one `WindowId` coalesce to the newest facts; intervening events preserve FIFO
  ordering.
- WinEvent callbacks must not invoke Virtual Desktop COM or any operation that
  can pump messages while the callback/teardown mutex is held. The controller
  resolves native workspace membership after it receives the discovery event.
- `EnumWindows` is a recovery mechanism, not a lifecycle hot path. It runs at
  startup, on explicit reconciliation, and from a coalesced one-second audit
  timer so missed native notifications eventually repair without allowing
  shell or popup churn to monopolize the actor.
- Hotkey registration, message-window lifetime, and shell hook cleanup are bound
  to the message-pump thread; code that owns them asserts that thread affinity.
- Layout application uses a snapshot so callbacks cannot re-enter and mutate
  the tree mid-pass.
- Recovery reconciliation runs after all non-reconcile events in the same
  drained batch. Relative FIFO ordering among discovery, destroy, focus,
  command, hotkey, and exit events remains intact.
- WinEvent callbacks are serialized with backend teardown before they touch the
  window catalog or event queue, so an in-flight callback cannot race destroyed
  backend storage.

## Coordinates and DPI

- Core `Rect` values are physical pixels in the effective monitor work area.
- DPI conversion and monitor discovery are backend responsibilities.
- The backend must report work areas, not raw monitor rectangles, unless
  configured otherwise.

## Focus and privilege

- `SetForegroundWindow` can be denied by foreground-lock rules.
- Unelevated Yucca cannot reliably control elevated windows because of UIPI.
- Focus and move failures are normal backend outcomes, not fatal errors.
- Global hotkey commands must synchronize with the current foreground window
  before dispatch so mouse focus and logical focus do not diverge.
- Strict tiling restores maximized windows before ordinary tiled placement.
  Native maximize never becomes core fullscreen state; title-bar maximize is
  treated as native drift and force-corrected back into the tiled layout. Native
  minimize is tracked as persistent managed-window state: the window keeps its
  workspace membership, is excluded from tiling placement, and is reinserted
  when Windows reports it restored. Foreground events for still-iconic windows
  are ignored; restore state normally comes from Windows minimize-end events,
  with a deferred cross-workspace foreground activation also clearing the
  minimized flag once the matching native desktop activation arrives.
- Logical workspaces are synchronized to Windows Virtual Desktops when active
  workspace or workspace window membership changes, not for unchanged focus-only
  snapshots. Inactive workspace windows that were moved to their native desktop
  are not also hidden by Yucca. The backend verifies native desktop membership
  and skips redundant COM moves. Native desktop mappings are dirty-tracked so
  ordinary layout applies can reuse known workspace-to-desktop GUIDs instead of
  re-enumerating desktops on every sync.
  It only switches the OS desktop when Yucca's active logical workspace changes,
  so mouse-driven Task View switches are not immediately forced back by ordinary
  layout reapplies. The backend moves windows to their target desktops before
  switching to the active workspace's desktop; failed native switches are
  reported so the runtime keeps desktop sync dirty and retries on the next
  workspace command. A
  dedicated `EVENT_SYSTEM_DESKTOPSWITCH` subscription wakes the backend message
  pump and marks the desktop cache dirty; the normal poll path then observes the
  current desktop and queues a typed workspace activation event when it maps to a
  known Yucca workspace. After Yucca programmatically switches desktops, the
  backend suppresses stale old-desktop observations until Windows confirms the
  target desktop or a short settling window expires, because `SwitchDesktop` can
  return before `GetCurrentDesktop` reports the new desktop. If desktop creation,
  switching, or per-window moves
  fail, inactive workspace windows may remain visible; the backend must not hide
  them under daemon ownership because a forced process stop cannot restore them.
- Per-window virtual-desktop moves go through the internal
  `IVirtualDesktopManagerInternal::MoveViewToDesktop` API rather than the public
  `IVirtualDesktopManager::MoveWindowToDesktop`. The public API documents that
  it only relocates windows the calling process owns; in practice this excludes
  essentially every cross-process user app (Chrome, Teams, VS Code, terminals,
  ...). The internal path is what the Windows task switcher and virtual desktop
  UI themselves use, so it succeeds where the public API refuses. We acquire
  `IApplicationViewCollection` opportunistically alongside the manager
  interfaces: if the immersive shell on this Windows build does not expose it
  (e.g., a future feature update shifts the IID), the backend keeps working
  with the public API for the windows it can move and reports the rest in the
  `WorkspaceSyncReport` so the runtime rolls back the engine assignment.
  Per-window post-move verification via `GetWindowDesktopId` is intentionally
  omitted because the immersive shell's per-window desktop mapping refreshes
  asynchronously and was racey-rejecting legitimate moves; the internal API's
  `HRESULT` is treated as authoritative for the move.
- OS-level virtual desktop names are written best-effort via the same
  undocumented `IVirtualDesktopManagerInternal::SetDesktopName(HSTRING)` slot
  used by Task View. The call is wrapped in SEH so a vtable mismatch on a future
  Windows build cannot crash the daemon; the first SEH catch (or a hard
  `E_NOTIMPL`/`E_NOINTERFACE`) flips a sticky `rename_supported_` flag false for
  the lifetime of the coordinator and the daemon logs once that workspace names
  will not appear in Task View. The naming is cosmetic only -- runtime layout,
  focus, and workspace switching never depend on the OS-level desktop name.
  Each `(workspace name, desktop GUID)` pair is renamed at most once until the
  mapping changes, so per-reconcile cost is a hash lookup, not a COM call.
- Per-window title bar / sizing frame stripping is implemented by clearing
  `WS_CAPTION | WS_THICKFRAME` via `SetWindowLongPtrW` and calling
  `SetWindowPos(SWP_FRAMECHANGED)` to force DWM to recompute the non-client
  area. The strip runs BEFORE `prepare_visible_placement` so the DWM
  extended-frame compensation reads the post-strip geometry and SetWindowPos
  targets the tile rect accurately. Original chrome bits are saved per
  `WindowId` at first-strip time and restored via masked-write on graceful
  shutdown: `new = (current & ~chrome_mask) | (original & chrome_mask)` so
  non-chrome bits an app added since our strip are preserved. Hard-kill
  bypasses restoration and leaves windows borderless until the user logs out
  or the daemon next runs. We intentionally do NOT touch `WS_SYSMENU`,
  `WS_MINIMIZEBOX`, or `WS_MAXIMIZEBOX` so the system menu, Alt+Space, and
  the taskbar's minimize/maximize controls keep working.
- Native move/size events are interpreted conservatively. Native resize updates
  split weights through the core layout model; no-op changes reapply the current
  layout. Real mouse drags use the release cursor to request a nearby tree drop,
  then the resulting layout is applied; arbitrary native rectangles are never
  kept for tiled windows. Reapply events from Win32 remain forceful because they
  also correct external native drift; the runtime only skips unchanged
  model-driven placement snapshots. Native mouse drag and resize retile paths do
  not retry dirty Virtual Desktop sync, because workspace membership is unchanged
  and resize should not block on COM desktop recovery. Runtime reapply requests
  from native drift likewise avoid native workspace sync because workspace
  membership is unchanged.
- Foreground focus events for a window in another Yucca workspace are deferred
  until Windows reports the corresponding native desktop activation. This keeps
  mouse/Task View actions authoritative without letting stale focus events pull
  the logical model back to the previous desktop.
- Model-driven tiling placement uses `SWP_NOSENDCHANGING` so native applies do
  not route through the same minimum tracking-size path as interactive border
  drags. Apps can still reject or later correct their size, so backend placement
  remains fallible.
- The focused tiled window is indicated by backend-owned no-activate border
  overlays. These overlays are ignored by enumeration and must never become
  managed windows.
- Tabbed/stacked title bars are backend-owned no-activate overlays driven by the
  same placement snapshot that exposes the active child. Focus-changing
  commands apply that snapshot before `SetForegroundWindow`, and the overlay
  paints the new active segment synchronously on its owning pump thread so a
  busy WinEvent queue cannot leave the previous title highlighted. The overlay
  keeps `WS_EX_TOPMOST` so managed foreground windows and hidden stacked
  siblings (whose previous rects may still extend into the strip) can never
  paint over it, and `TabBarOverlay::show` inserts it at the bottom of the
  topmost band (after all other `WS_EX_TOPMOST` windows) so genuine topmost
  app overlays at the top of the screen (such as Microsoft Teams' `Sharing
  control bar` or Snipping Tool's capture bar) stay visible and clickable
  above the tab/stack strip. Minimized children keep their tree slot
  for restore, but collapsed containers omit them from `TabBarInfo` and MRU
  active-child selection so minimized windows never render blank ghost rows.
- Clicking a tabbed or stacked title bar for an already-focused window emits
  `WindowFocusedEvent` with `foreground_already_changed == false`. The runtime
  forces a layout reapply and calls `focus_window` so the user can bring back
  a window that another app covered. OS foreground echoes set
  `foreground_already_changed == true` and stay a no-op when logical focus is
  unchanged.
- Hidden siblings in a stacked or tabbed container remain `WS_VISIBLE` so
  Windows Graphics Capture and screen-sharing apps (such as Microsoft Teams)
  continue to capture them. While the active workspace has hidden layout
  siblings, the backend sinks topmost hidden siblings to `HWND_BOTTOM` first,
  keeps visible collapsed-container windows non-topmost so they cannot paint
  over the tab bar or focus border overlays, raises the visible focused window
  to `HWND_TOP` without activating it, and then sinks any remaining non-topmost
  hidden sibling that still sits above the active window. Raising the active
  window before sinking non-topmost siblings avoids flashing a third stacked
  window or the desktop during stack transitions. `EVENT_OBJECT_SHOW`,
  `EVENT_OBJECT_LOCATIONCHANGE`, and the one-second audit timer also lower any
  hidden sibling that rises above the visible focused window. The backend
  restores `WS_EX_TOPMOST` on previously topmost windows once the workspace has
  no hidden layout siblings.
- Win32 callbacks must not throw across the OS callback boundary. Callback code
  catches failures, emits diagnostics through safe channels, and queues typed
  events only through non-throwing enqueue paths.
- The Windows daemon links as a GUI-subsystem binary (`WIN32_EXECUTABLE TRUE`),
  so launches from Explorer or a desktop launcher have no attached console
  (`STD_ERROR_HANDLE` is null). Diagnostic writes to `stderr` must use
  non-throwing paths such as `std::fputs(..., stderr)` or `std::cerr`, never
  throwing C++23 `std::print` or `std::println`.
- Win32 Virtual Desktop diagnostics are backend-owned counters. They may measure
  COM sync latency and cache hit/move counts, but they must not change core
  layout decisions or become part of the platform-neutral backend contract.

## Hotkeys

- `RegisterHotKey` is the first implementation target.
- Some Windows-key combinations are reserved and must be reported clearly.
- Registered hotkeys are owned by a registry that unregisters them before the
  message window is destroyed.
- Only the active binding mode's hotkeys are registered. Bare mode-local keys
  are therefore global only while that mode is active.
- The low-level keyboard hook (`WH_KEYBOARD_LL`) preserves the same
  command/event seam.
- While the foreground window is in native borderless fullscreen (for example,
  a browser fullscreen RDP session or a fullscreen game), the low-level
  keyboard hook passes bound chords through to Windows instead of swallowing
  them. The core policy `should_passthrough_hotkeys_to_fullscreen` decides
  passthrough from platform-neutral facts: the window is not a desktop/shell
  window, has neither `WS_CAPTION` nor `WS_THICKFRAME`, did not have its chrome
  stripped by Yucca, and covers either the full monitor rectangle or (when
  previously observed with a caption or in Yucca fullscreen) the monitor work
  area. The Win32 hook predicate runs inline on the message-pump thread and
  must remain lock-free and allocation-free so re-entrant hook dispatch cannot
  deadlock or hit `LowLevelHooksTimeout`.

## Classification

The backend must collect facts, but policy should be testable without Win32.
Classification considers visibility, alt-tab eligibility, ownership, parent
window, cloaking, tool-window flags, no-activate flags, process identity, class,
title, and minimized state.

The default policy is conservative: failing to manage a weird utility window is
better than tiling the taskbar, desktop, Start menu, popup menu, or secure
desktop.
WinUI content child surfaces such as `Windows.UI.Core.CoreWindow`, Task Manager,
and text/input utility processes are ignored so they cannot reserve a tile that
the backend cannot actually place.
