# Sway/i3 Config Grammar Compatibility

Yucca targets **config grammar compatibility** with Sway/i3 / i3 — the same
`bindsym`, `exec`, `for_window`, `assign`, `default_border`,
`client.focused`, etc. directives parse and apply. Yucca does **not** aim
for behavior parity: it runs on Windows, not Wayland or X11, so focus
behavior, virtual-desktop semantics, custom-painted app chrome, and many
other low-level details are platform-appropriate by design.

## Supported first command subset

- `exec <command>`
- `exec_always <command>`
- `reload`
- `exit`
- `kill`
- `focus left|right|up|down|parent|child|next|prev`
- `move left|right|up|down`
- `move container to workspace <name>`
- `move workspace to output <target>`
- `split h|v`
- `layout splith|splitv`
- `workspace <name>|next|prev|back_and_forth`
- `fullscreen toggle`
- `floating toggle|enable|disable`
- `resize grow|shrink|set width|height <amount> px|ppt`
- `mode <name>`

Unsupported commands must fail with an explicit error.

`split h|v` follows i3's tree model for the supported tiling subset: it wraps
the focused window in a split container so the next tiled window is inserted in
that focused subtree instead of rotating the whole workspace. `layout
splith|splitv` changes the focused container's split orientation. Directional
`focus left|right|up|down` is tree-based like i3 for the supported split
layouts; it does not wrap at the workspace edge or pick an arbitrary geometric
neighbor. `focus parent` raises the current focus scope to the parent container,
and `focus child` descends back toward the anchored child. Directional `move
left|right|up|down` mutates the same tree and may create implicit split
containers when needed. Keyboard resize mutates the nearest split ancestor
matching the requested dimension, using pixels or i3 percentage points while
clamping the adjacent tile to remain visible.

## Supported first config subset

- `set $name value`
- `bindsym <key> <command>`
- `exec <command>`
- `exec_always <command>`
- `mode "name" { ... }` with `bindsym` entries inside
- `for_window [criteria] floating toggle|enable|disable`
- `for_window [criteria] move container to workspace <name>`
- `for_window [criteria] border normal|none|pixel [<px>]`
- `assign [criteria] workspace [number] <name>`
- `gaps inner <px>`
- `gaps outer <px>`
- `default_border none|normal|pixel [<px>]` (width defaults to 2 when omitted)
- `client.focused <border> <bg> <text> <indicator> [<child_border>]`
  (Yucca renders only the focus rectangle, so only `child_border` --
  or `border` when the optional fifth color is omitted -- actually
  affects appearance; the other three colors are accepted for grammar
  compatibility and silently ignored. Hex form `#rrggbb` only; the
  shorter `#rgb` shorthand is rejected.)
- `border normal|none|pixel [<px>]` (runtime command; targets the focused
  window. `border toggle` and `border csd` are Sway/i3-only and fail with a
  diagnostic on Windows.)

Criteria support is intentionally explicit: `title`, `class`/`instance`, and
`process`/`exe`/`app_id` are accepted. Values are literal by default, with only
the simple `.*value.*`, `value.*`, `.*value`, and `.*` wildcard shapes supported.
Unsupported regex forms fail during config parsing instead of matching
incorrectly.

This subset is intentionally smaller than Sway/i3. Windows focus, hotkey,
workspace visibility, DPI, and privilege rules make exact compatibility
impossible in places. In strict tiling mode, floating commands are parsed for
compatibility but ignored by the Windows daemon. Native minimize temporarily
hides the managed window and reflows the workspace until the window is restored.
Native maximize is corrected back into the tiled layout instead of becoming
Yucca fullscreen. Yucca fullscreen is cleared by ordinary focus changes and
new-window insertion so stale fullscreen state does not reappear during normal
tiling. Native resize/no-op movement reapplies the layout, while real mouse
drags are converted into tree drops relative to the tile under the release
cursor. Yucca workspaces are logical WM workspaces, not Windows Virtual
Desktops in core, but the Win32 backend maps them to Windows Virtual Desktops
when the OS desktop service is available. If native desktop sync is unavailable
or fails, inactive workspace windows may remain visible; Yucca does not hide
them under daemon ownership. Yucca does not rename Windows Virtual Desktops
because Microsoft does not expose a stable public API for desktop renaming.

`border none` and `border pixel <N>` strip the native Win32 title bar and
sizing frame (`WS_CAPTION | WS_THICKFRAME`) from managed windows so the tile
shows only the app's content area, mirroring `for_window [app_id=".*"] border
pixel <N>` from a typical Sway/i3 config. The original style bits are saved at
strip time and restored on graceful daemon shutdown. Hard-kill (`taskkill
/F`) leaves windows borderless until the daemon next starts and re-strips or
the user logs out. The focused-tile indicator continues to draw at the
requested pixel width via Yucca's existing focus overlay, so
`border pixel 4` produces a thicker focus accent than `border pixel 1`.

Apps that paint their own non-client area via `DwmExtendFrameIntoClientArea`
+ `WM_NCCALCSIZE` (modern Windows desktop apps that draw custom title bars,
tab strips, ribbons, etc.) are auto-detected by a DPI-aware
`rcClient.top - rcWindow.top` heuristic and **skipped** -- stripping
`WS_CAPTION` on them only removes the OS-drawn caption buttons while
leaving the app's own painted top strip (tab bar / menu / branding region)
behind, producing a broken-looking empty bar. The heuristic protects users
from that state by default. Users who want to force-strip a custom-chrome
app despite the broken result can opt in per-class via
`for_window [class="<class>"] border pixel <N>` -- the explicit override
bypasses the heuristic.

There is no general way to remove an app's *own* painted chrome (the bar
inside its client area). The OS sees those pixels as ordinary app
content; the WM has no API to ask the app to stop painting them. Options
that would technically work all require either per-app knowledge (chrome
heights vary across apps -- tab strips, ribbons, custom title bars are all
different) or DLL injection into every app process. Both are outside
Yucca's design rules. Apps that support a chromeless mode themselves
expose it via their own settings -- site-specific browser app modes,
code-editor title-bar-style settings, office-suite ribbon collapse
shortcuts, terminal emulator tab-in-titlebar options, and so on. Use
those when the WM-side strip isn't enough.

### Why Sway/i3 can do more than Yucca here

Users coming from Sway/i3 often note that "almost everything is chromeless"
under their Sway/i3 config and ask why the same config shape doesn't produce
the same result on Windows. The answer is not a missing Yucca feature;
it's a platform-level asymmetry in *who owns window decorations*:

- **Wayland model (Sway/i3's world).** A client doesn't have a "window";
  it has a *surface* -- a rectangle of pixels it produces. The
  compositor draws (or skips drawing) borders, title bars, and buttons
  around that surface. The `xdg-decoration-unstable-v1` protocol lets
  the compositor ask clients to surrender their own chrome (CSD ->
  SSD). Sway/i3 always requests SSD, and well-behaved Wayland clients
  obey -- they drop their own headerbars and let Sway/i3 draw a thin
  border instead. XWayland apps are even simpler: the WM has always
  drawn their chrome.

- **Win32 model (Yucca's world).** A window in Win32 *is* its own
  painter. The app calls `BeginPaint` and draws every pixel of its
  client area, including any chrome. The only OS-drawn chrome is the
  `WS_CAPTION` strip, and modern apps explicitly opt out of that via
  `WM_NCCALCSIZE` + `DwmExtendFrameIntoClientArea` so they can paint
  custom buttons, tab strips, ribbons, and so on. There is no Win32
  equivalent of xdg-decoration -- no protocol the WM can invoke to
  say "stop drawing your headerbar." Windows wasn't designed around
  the compositor-owns-decoration model.

So when you set `default_border pixel 2` on Sway/i3, the compositor takes
over chrome for every surface and apps comply because they have to.
When you set `default_border pixel 2` on Yucca, the WM removes the
OS-drawn caption (which most modern apps weren't using anyway) and
the app's own custom-painted chrome stays exactly where it was. This is a
property of the Windows platform, not a Yucca design choice.

The realistic chromeless ceiling on Win32 is:

- Plain Win32 apps that use the OS-drawn `WS_CAPTION`: chromeless via
  `default_border pixel 2`.
- Terminal emulators with a tab-in-titlebar / focus-mode option:
  chromeless via that option.
- Editors and office apps with a built-in Zen / Focus / Reading mode:
  chromeless via that mode.
- Browsers used as site-specific app windows (`--app=URL` style flags):
  chromeless per-site.
- Browsers used for general browsing, shell windows, full office editing,
  custom-painted modern app frames in general: keep their custom chrome.
  No general fix exists.

The last row is the gap to Sway/i3. Closing it would require either
DLL injection into every app process (rejected: AV/security/stability)
or per-app `SetWindowRgn` clipping with hard-coded chrome heights
(rejected: violates the "no app-specific logic" design rule). Both
trade-offs are worse than accepting the gap.

### HTML5 / browser-driven fullscreen

Browsers expose a JS Fullscreen API (`element.requestFullscreen()`)
that video players, slide decks, and game-style web apps use to take
over the screen. When the user double-clicks a YouTube video, the
browser's renderer process calls `SetWindowPos` to resize the browser
HWND to monitor bounds and commits to a fullscreen-pixel rendering
layout inside that frame.

Yucca's tiling contract says every managed window stays in its tile.
The backend's `EVENT_OBJECT_LOCATIONCHANGE` hook detects when a
managed window's actual rect drifts past its expected placement and
issues a synchronous `SetWindowPos` from inside the hook callback to
snap the window back. In the happy case (which is the majority of
cases) the browser observes the snap-back before its renderer has
committed to a fullscreen layout, so the video element renders at
the tile size and the user sees the video stay nicely inside its
tile.

There are two residual visible artifacts that Yucca cannot fully
suppress without DLL injection:

1. **A brief flicker.** Between the browser's `SetWindowPos` to
   monitor bounds and the hook's synchronous snap-back, Win32
   typically renders one frame of the fullscreen state. The flicker
   is visible as a quick flash of the video at full-screen size
   before it settles into the tile.

2. **The "fast double-click wins" race.** If the user double-clicks
   the fullscreen control rapidly enough, the second `requestFullscreen`
   can land before Yucca has finished snapping the first one back,
   and the browser commits to fullscreen rendering. The HWND is
   still inside its tile (Yucca does eventually snap it back) but
   the video element keeps rendering at fullscreen scale, so the
   user sees a zoomed/cropped image inside the tile until the
   browser re-flows.

Both artifacts are intrinsic to "the browser commits before the WM
reacts." The only general fix is to prevent the browser from sizing
the HWND past the tile in the first place, which requires
intercepting `WM_WINDOWPOSCHANGING` from inside the browser process
-- and that requires DLL injection. Yucca does not inject DLLs by
design.

Workarounds that work today on Yucca:

- **Use the WM's own fullscreen first.** Press `$mod+f` to take the
  tile to workspace-fullscreen, then click the video's fullscreen
  control. The HWND already covers the work area, so there is no
  growth to snap back.
- **Use site-specific browser app windows.** `msedge --app=URL`
  / `chrome --app=URL` style flags create per-site windows that
  typically render the same content without the JS Fullscreen API
  growing past their HWND.
- **Use Picture-in-Picture.** Modern browsers offer PiP for video
  elements; the PiP window is a separate small overlay that Yucca
  treats as transient and does not manage.

## Window manager vs shell: where Yucca stops

Yucca manages *windows* -- the application top-levels that the user
interacts with. It explicitly does not manage the Windows shell --
the taskbar (`Shell_TrayWnd` / `Shell_SecondaryTrayWnd`), the Start
menu, the system tray, the notification/action centre, virtual
desktop ordering, desktop icons, or other Explorer-owned surfaces.
None of those are windows Yucca owns or enumerates as managed; they
are part of a separate component (`explorer.exe`) the OS ships.

This boundary is deliberate, not an oversight. The project posture
(see `AGENTS.md`) is "do not add compositor, shell replacement,
wlroots, or GUI-framework dependencies." Sway/i3's parallel is
similar: sway's `bar` command controls *swaybar* (sway's own
component), not waybar or any other bar a user happens to run --
sway does not reach across the compositor boundary to drive another
process's UI. Yucca's equivalent boundary stops at the windows it
tiles.

So Yucca does not, and will not, ship commands like:
- `taskbar hide/show/toggle`
- `startmenu open/close`
- `tray reload`
- `desktop hide-icons`

Users who want shell-level control should reach for the tools built
for it:

- **Auto-hide the taskbar**: Windows Settings -> Personalization ->
  Taskbar -> Taskbar behaviors -> "Automatically hide the taskbar".
  This is sticky across reboots and (unlike a raw `ShowWindow` hide)
  actually expands `rcWork` so other apps reclaim the freed space.
- **Hotkey-driven shell tweaks**: AutoHotkey is the standard Win32
  power-user answer for "bind a key to a shell action." Three-line
  scripts cover taskbar toggle, Start menu, system tray, etc.
- **One-shot helpers via `exec`**: a tiny user-owned helper binary
  or PowerShell script can do `FindWindow("Shell_TrayWnd") +
  ShowWindow(SW_HIDE/SW_SHOW)` and be bound in Yucca's config as
  `bindsym ... exec my-taskbar-toggle.exe`. Yucca stays a WM; the
  helper is the shell tool.

The same rule applies in reverse: if a feature request is about a
*Yucca-owned* surface (the focus border, the per-window chrome
strip, tab/stack bars), it's on the Yucca roadmap. If it's about
the Windows shell, it isn't.
