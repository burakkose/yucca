#include "yucca/win32/backend.hpp"

#ifdef _WIN32

    #include "yucca/core/classification.hpp"
    #include "yucca/core/error.hpp"
    #include "yucca/core/event.hpp"
    #include "yucca/core/types.hpp"
    #include "yucca/platform/backend.hpp"
    #include "yucca/platform/logging.hpp"

    #include <algorithm>
    #include <array>
    #include <atomic>
    #include <cassert>
    #include <cctype>
    #include <chrono>
    #include <cstddef>
    #include <cstdint>
    #include <cstdio>
    #include <cwctype>
    #include <exception>
    #include <expected>
    #include <format>
    #include <memory>
    #include <mutex>
    #include <optional>
    #include <span>
    #include <stdexcept>
    #include <string>
    #include <string_view>
    #include <type_traits>
    #include <unordered_map>
    #include <unordered_set>
    #include <utility>
    #include <variant>
    #include <vector>

    #include "command_pipe_server.hpp"
    #include "error.hpp"
    #include "event_queue.hpp"
    #include "focus_overlay.hpp"
    #include "geometry.hpp"
    #include "hotkey.hpp"
    #include "kernel_handle.hpp"
    #include "keyboard_hook.hpp"
    #include "message_window.hpp"
    #include "native_window.hpp"
    #include "shell_hook_registration.hpp"
    #include "single_instance_lock.hpp"
    #include "spawned_process.hpp"
    #include "string_utils.hpp"
    #include "suspend_resume_registration.hpp"
    #include "tab_bar_overlay.hpp"
    #include "thread_affinity.hpp"
    #include "virtual_desktop.hpp"
    #include "win_event_subscription.hpp"
    #include <dwmapi.h>
    #include <objbase.h>
    #include <oleacc.h>
    #include <servprov.h>
    #include <shellapi.h>
    #include <shobjidl.h>
    #include <windows.h>

namespace yucca::win32
{
// Internal types and helpers extracted from this file live in
// `yucca::win32::detail`. Pulled into scope here so the remaining glue
// code (anonymous namespace + `Win32Backend::Impl`) keeps using
// unqualified names.
using namespace detail;

namespace
{

constexpr auto message_window_class = L"yucca.message.window";
constexpr auto instance_mutex_name = L"Local\\yucca.instance";
/// SetTimer id used by `Impl` to wake the message pump every
/// `flash_pump_interval_ms` while at least one window is being supervised
/// for taskbar-attention suppression. The id is process-local (scoped to
/// the message-only window), so a fixed constant is safe.
constexpr UINT_PTR flash_pump_timer_id = 0x70616e65; // "pane"
constexpr UINT flash_pump_interval_ms = 50;
/// Upper bound on messages `pump_ready_messages` dispatches per
/// `poll_events` tick. The pump exists to keep the `WH_KEYBOARD_LL` hook
/// serviced (low-level hooks are delivered only while the installing
/// thread retrieves messages); the bound guarantees the actor still gets
/// to drain backend events promptly even when a noisy source such as
/// `EVENT_OBJECT_LOCATIONCHANGE` floods the queue. Leftover messages are
/// picked up on the next tick.
constexpr int max_messages_per_pump = 96;
/// SetTimer id used by `Impl` to drive `pump_fullscreen_defense` while at
/// least one window is in `external_fullscreen_acceptance_blocked`. The id
/// is process-local (scoped to the message-only window) so a fixed
/// constant is safe.
constexpr UINT_PTR fullscreen_defense_timer_id = 0x70616e6F; // "pano"
/// Polling cadence for the fullscreen defense timer, in milliseconds.
/// Picked at half of a 60 Hz compositor frame so a drift observation
/// turns into a committed snap within the same DWM composition window
/// the foreign process (Chromium) used to paint its expansion. WM_TIMER
/// effective resolution is bounded by the system timer interrupt (~15
/// ms by default), so the user-visible cadence will land between 8 and
/// 16 ms; we still pass 8 so the timer fires as quickly as Windows can
/// deliver it. Most ticks are cheap (a `GetWindowRect` + compare); only
/// an observed drift triggers `snap_window_to_tile`.
constexpr UINT fullscreen_defense_interval_ms = 8;
/// SetTimer id for the Chromium foreground-only compositor pump.
/// Armed when foreground transitions onto a Chromium browser top-level
/// that is BOTH `chromium_external_fullscreen_observed` AND in
/// `external_fullscreen_acceptance_blocked` -- i.e., the user has
/// exited engine-fullscreen via `$mod+f` while the browser still
/// holds a JS Fullscreen API request. Each tick force-resyncs the
/// renderer-side compositor surface to the engine's tile bounds via
/// `force_chromium_compositor_resync`. Two effects:
///
///   - Click hit-tests against the in-renderer layout: clicks land at
///     the geometric position the user expected because the
///     compositor has been continuously rebased to tile bounds. Without
///     the pump, Chromium's `background_fullscreen_hack_` would arm
///     between focus shifts and click hit-tests, mis-routing the click.
///
///   - Renderer keepalive: the periodic `WM_WINDOWPOSCHANGING` +
///     `SetWindowPos` pair keeps Chromium's compositor warm, which
///     reduces the chance of the renderer going dark / stale during
///     long HTML5 video playback (a Chromium-side compositor failure
///     mode triggered by accumulated state churn).
///
/// Self-disarms on foreground change off the target, on window
/// destroy of the target, on block erase (engine re-fullscreens the
/// window), and on system resume. Cost: ~10 Hz with ~1-2 ms per tick
/// for a responsive browser, 0 ms when Chromium's thread is hung
/// (`force_chromium_compositor_resync` skips hung threads).
constexpr UINT_PTR chromium_foreground_pump_timer_id = 0x70616E50; // "panP"
constexpr UINT chromium_foreground_pump_interval_ms = 100;
/// Recovery-only full-window audit. Normal create/show/name/uncloak lifecycle
/// notifications carry one window snapshot through `WindowDiscoveredEvent`;
/// this timer catches notifications lost to native races without putting
/// `EnumWindows` on the interactive event path.
constexpr UINT_PTR window_audit_timer_id = 0x70616E52; // "panR"
constexpr UINT window_audit_interval_ms = 1000;

/// Returns true when `candidate` sits higher in the OS Z-order than `target`.
/// Walks `GW_HWNDNEXT` downward from `candidate` with a hard step cap so a
/// mutating top-level window list can never loop unboundedly.
[[nodiscard]] bool is_above_in_z_order(HWND candidate, HWND target) noexcept
{
    if(candidate == nullptr || target == nullptr || candidate == target)
    {
        return false;
    }
    auto* cursor = GetWindow(candidate, GW_HWNDNEXT);
    constexpr int max_steps = 512;
    for(int step = 0; cursor != nullptr && step < max_steps; ++step)
    {
        if(cursor == target)
        {
            return true;
        }
        cursor = GetWindow(cursor, GW_HWNDNEXT);
    }
    return false;
}
/// Total time a moved window stays under FLASHW_STOP supervision after a
/// cross-desktop move. Windows' "wants attention" treatment is queued
/// asynchronously by the shell and frequently lands 100-400 ms after the
/// move, well after the immediate one-shot suppression has run. The pump
/// re-fires FLASHW_STOP at `flash_pump_interval_ms` cadence inside the
/// supervision window so a late-queued flash is cancelled within one
/// timer tick.
constexpr int flash_supervision_ms = 750;
/// Drift-correction rate limit (see `drift_correction_budget`). A window
/// that genuinely needs tiling converges in one to three corrections, so a
/// cap of 20 inside a rolling 2 s window only ever trips on a runaway
/// SetWindowPos -> LOCATIONCHANGE feedback loop (which runs far faster than
/// the 10 Hz this implies). After the cap is hit we stop correcting the
/// window for 5 s, which lets it settle where it insists on sitting and
/// ends the event storm; the budget is also cleared outright whenever a new
/// tile rect is applied, so legitimate later drift is corrected again.
constexpr int max_drift_corrections_per_window = 20;
constexpr std::chrono::milliseconds drift_correction_window{2000};
constexpr std::chrono::milliseconds drift_correction_cooldown{5000};
/// Service ID and interface ID for `IApplicationViewCollection`. Both are
/// historically the same well-known GUID, queried via `IServiceProvider` on
/// the immersive shell COM apartment. The view collection is the
/// undocumented bridge between an HWND and the `IApplicationView` pointer
/// that `IVirtualDesktopManagerInternal::MoveViewToDesktop` requires. The
/// public `IVirtualDesktopManager::MoveWindowToDesktop` API restricts moves
/// to windows the calling process owns, which excludes essentially every
/// user app Yucca cares about; going through the internal API via this
/// view collection is what enables cross-process workspace moves.

/// Undocumented immersive-shell COM interface that lets non-owning processes
/// look up the `IApplicationView` pointer for an arbitrary top-level HWND.
/// Only `GetViewForHwnd` is called from Yucca; the preceding three slots
/// must still be declared so the vtable layout matches the runtime ABI.
/// Unused slots take `IUnknown**` parameters because we never invoke them
/// and the COM ABI is pointer-size-equivalent regardless of the formal
/// pointer type. Adding more slots beyond `GetViewForHwnd` is unnecessary;
/// later methods (CreateView, RefreshCollection, etc.) are never called.

[[nodiscard]] std::mutex& win_event_callback_mutex()
{
    static std::mutex mutex;
    return mutex;
}

[[nodiscard]] std::string_view event_type_name(const core::Event& event) noexcept
{
    try
    {
        return std::visit(
            []<typename T>(const T&) -> std::string_view
            {
                using Bare = std::remove_cvref_t<T>;
                if constexpr(std::is_same_v<Bare, core::WindowDiscoveredEvent>)
                {
                    return "WindowDiscovered";
                }
                else if constexpr(std::is_same_v<Bare, core::WindowDestroyedEvent>)
                {
                    return "WindowDestroyed";
                }
                else if constexpr(std::is_same_v<Bare, core::HotkeyPressedEvent>)
                {
                    return "HotkeyPressed";
                }
                else if constexpr(std::is_same_v<Bare, core::WindowFocusedEvent>)
                {
                    return "WindowFocused";
                }
                else if constexpr(std::is_same_v<Bare, core::WindowDragCompletedEvent>)
                {
                    return "WindowDragCompleted";
                }
                else if constexpr(std::is_same_v<Bare, core::WindowResizeCompletedEvent>)
                {
                    return "WindowResizeCompleted";
                }
                else if constexpr(std::is_same_v<Bare, core::WindowMinimizedChangedEvent>)
                {
                    return "WindowMinimizedChanged";
                }
                else if constexpr(std::is_same_v<Bare, core::WindowMaximizedChangedEvent>)
                {
                    return "WindowMaximizedChanged";
                }
                else if constexpr(std::is_same_v<Bare, core::WorkspaceActivatedEvent>)
                {
                    return "WorkspaceActivated";
                }
                else if constexpr(std::is_same_v<Bare, core::CommandReceivedEvent>)
                {
                    return "CommandReceived";
                }
                else if constexpr(std::is_same_v<Bare, core::ReconcileRequestedEvent>)
                {
                    return "ReconcileRequested";
                }
                else if constexpr(std::is_same_v<Bare, core::LayoutReapplyRequestedEvent>)
                {
                    return "LayoutReapplyRequested";
                }
                else if constexpr(std::is_same_v<Bare, core::ExitRequestedEvent>)
                {
                    return "ExitRequested";
                }
                else
                {
                    return "Unknown";
                }
            },
            event
        );
    }
    catch(...)
    {
        return "Unknown";
    }
}

using SteadyClock = std::chrono::steady_clock;

/// Pings the thread that owns `window` with `SendMessageTimeoutW`
/// (zero-byte `WM_NULL`, 50 ms budget, `SMTO_ABORTIFHUNG`) to
/// distinguish a responsive UI thread from a wedged one. The
/// snap-back / drift-monitor paths use this gate to decide whether
/// to issue a *synchronous* `SetWindowPos` (which blocks until the
/// target thread has processed `WM_WINDOWPOSCHANGING` /
/// `WM_WINDOWPOSCHANGED`, beating any reassertion that the target
/// has queued behind ours) or a fire-and-forget
/// `SWP_ASYNCWINDOWPOS` fallback (which never blocks but queues
/// behind whatever the target already has pending). The
/// synchronous path is what lets Yucca win the race against
/// Chromium's renderer-driven reassertion loop without ever
/// stalling the WinEvent worker thread on a hung browser.
[[nodiscard]] bool window_thread_is_responsive(HWND window) noexcept
{
    if(window == nullptr)
    {
        return false;
    }
    DWORD_PTR result = 0;
    constexpr UINT timeout_ms = 50;
    return SendMessageTimeoutW(
               window,
               WM_NULL,
               0,
               0,
               SMTO_ABORTIFHUNG | SMTO_BLOCK,
               timeout_ms,
               &result
           )
        != 0;
}

/// Returns `true` when `window` is a Chromium-derived browser top-
/// level window (Chrome, Edge, Brave, Vivaldi). We use the
/// `Chrome_WidgetWin_*` class as the broad signal, then narrow on
/// `GetAncestor(GA_ROOT)` (exclude transient child/popup surfaces
/// such as devtools and tooltip windows that share the class) and
/// on the executable basename (exclude Electron / CEF apps that
/// happen to reuse the class but have different fullscreen
/// behavior). Chromium-only because the renderer-prime workaround
/// below targets a specific gate inside Chromium's
/// `HWNDMessageHandler`; applying it elsewhere would synthesize a
/// fake `WM_WINDOWPOSCHANGING` to windows that don't need it.
[[nodiscard]] bool is_chromium_browser_top_level(HWND window) noexcept
{
    if(window == nullptr || GetAncestor(window, GA_ROOT) != window)
    {
        return false;
    }
    const auto class_text = class_name(window);
    constexpr std::string_view chromium_class_prefix{"Chrome_WidgetWin"};
    if(!std::string_view{class_text}.starts_with(chromium_class_prefix))
    {
        return false;
    }
    auto process = process_name(window);
    std::ranges::transform(
        process,
        process.begin(),
        [](unsigned char c)
        {
            return static_cast<char>(std::tolower(c));
        }
    );
    constexpr std::array<std::string_view, 4> browsers{
        "msedge.exe",
        "chrome.exe",
        "brave.exe",
        "vivaldi.exe",
    };
    return std::ranges::any_of(
        browsers,
        [&](std::string_view name)
        {
            return process == name;
        }
    );
}

/// Pre-injects `WM_WINDOWPOSCHANGING` into a Chromium browser top-
/// level window immediately before our `SetWindowPos` snap so
/// Chromium's renderer learns about the upcoming size change and
/// propagates it to the video element / viewport.
///
/// The reason this is needed: Chromium's `HWNDMessageHandler` gates
/// its `ClientAreaSizeChanged()` propagation on
/// `background_fullscreen_hack_ && !sent_window_size_changing_`.
/// Our snap uses `SWP_NOSENDCHANGING` to win the geometry race
/// against Chromium's WM_WINDOWPOSCHANGING-time rewrite, but
/// suppressing that message also skips the path that sets
/// `sent_window_size_changing_ = true`. When the HTML5 video player
/// is in JS fullscreen mode and the browser window is unfocused,
/// Chromium's `background_fullscreen_hack_` is active, so the gate
/// triggers, the renderer never recomputes the viewport, and the
/// video element keeps painting at the cached monitor-bounds size
/// while the HWND is at tile bounds -- visible as a distorted /
/// off-size video.
///
/// We pre-send WM_WINDOWPOSCHANGING with our tile bounds via
/// `SendMessageTimeoutW` so Chromium has a chance to set its
/// internal flag (and rewrite our local `WINDOWPOS`, which we
/// discard); the subsequent `SetWindowPos` then commits the snap
/// with `SWP_NOSENDCHANGING`, and the WM_WINDOWPOSCHANGED that
/// Windows still delivers passes through the gate because
/// `sent_window_size_changing_` is now true.
///
/// Uses `SendMessageTimeoutW` (not `PostMessageW`) to guarantee the
/// flag is set before our SetWindowPos returns; falls through
/// silently on a hung browser via `SMTO_ABORTIFHUNG`.
void prime_chromium_size_propagation(HWND window, const RECT& target) noexcept
{
    WINDOWPOS wp{};
    wp.hwnd = window;
    wp.hwndInsertAfter = nullptr;
    wp.x = target.left;
    wp.y = target.top;
    wp.cx = target.right - target.left;
    wp.cy = target.bottom - target.top;
    wp.flags = SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER;
    DWORD_PTR result = 0;
    constexpr UINT timeout_ms = 50;
    static_cast<void>(SendMessageTimeoutW(
        window,
        WM_WINDOWPOSCHANGING,
        0,
        reinterpret_cast<LPARAM>(&wp),
        SMTO_ABORTIFHUNG | SMTO_NORMAL,
        timeout_ms,
        &result
    ));
}

/// Dispatches any messages already waiting in the calling thread's queue
/// without blocking. The load-bearing side effect is the message
/// *retrieval*, not the dispatch: `WH_KEYBOARD_LL` (and every other
/// low-level hook) is delivered by the OS only while the installing
/// thread calls a message-retrieval function. `poll_events` returns
/// early whenever `drain_events` already has events, and the
/// native-workspace watcher can produce one every tick without ever
/// touching the pump -- so during a workspace/focus churn the hook goes
/// unserviced, Windows hits `LowLevelHooksTimeout`, and the user sees a
/// total keyboard/hotkey freeze. Draining here on every tick keeps the
/// hook alive regardless of backend event volume, and lets queued
/// WinEvents/timers (reconcile, drift snap-back) flow so the churn can
/// actually settle. Bounded by `max_messages_per_pump` so a flooding
/// source cannot starve the backend event handler. Operates only on the
/// caller thread's message queue, so it needs no backend state.
void pump_ready_messages() noexcept
{
    try
    {
        MSG message{};
        for(int processed = 0; processed < max_messages_per_pump; ++processed)
        {
            if(PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) == FALSE)
            {
                break;
            }
            if(message.message == WM_QUIT)
            {
                // Preserve the exit signal for the blocking `GetMessageW`
                // path in `poll_events`, which maps WM_QUIT (GetMessage
                // returns 0) to ExitRequestedEvent.
                PostQuitMessage(static_cast<int>(message.wParam));
                break;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    catch(...) // NOLINT(bugprone-empty-catch)
    {
        // DispatchMessageW re-enters our own WndProc and the WinEvent
        // callbacks; a C++ exception must not escape across that Win32
        // boundary. Any failure is non-fatal -- the next tick retries.
    }
}

// The named-pipe command server (the `CommandPipeServer` class plus
// the `m_create*` / `m_connect*` / `m_read*` / `m_write*` pipe helpers
// it used to share via the anonymous namespace) now lives in
// `command_pipe_server.{hpp,cpp}`. The backend only needs the owning
// `CommandPipeServer` instance and its `start` / `stop` methods,
// which are exposed by the header above.

// `SingleInstanceLock`, `MessageWindow`, `ShellHookRegistration`,
// `SuspendResumeRegistration`, `WinEventSubscription`, and
// `SpawnedProcess` used to live inline here. Each is a self-contained
// RAII wrapper around a single Win32 resource (named mutex, message-
// only window, shell-hook registration, suspend / resume notification,
// WinEvent hook, process information). Moving them into their own
// headers (one wrapper per file) shrinks this translation unit and
// matches the existing per-resource split already established by
// `focus_overlay`, `hotkey`, `tab_bar_overlay`, etc.

} // namespace

struct Win32Backend::Impl final
{
    ThreadAffinity affinity;
    SingleInstanceLock instance_lock;
    MessageWindow message_window;
    FocusBorderOverlay focus_border;
    TabBarOverlay tab_bar;
    ShellHookRegistration shell_hook;
    SuspendResumeRegistration suspend_resume;
    WinEventSubscription object_events;
    WinEventSubscription show_events;
    WinEventSubscription name_events;
    WinEventSubscription uncloak_events;
    WinEventSubscription foreground_events;
    WinEventSubscription location_events;
    WinEventSubscription move_size_events;
    WinEventSubscription minimize_events;
    WinEventSubscription desktop_switch_events;
    KeyboardHookTable hotkey_table;
    std::optional<LowLevelKeyboardHook> keyboard_hook;
    WindowCatalog windows;
    VirtualDesktopCoordinator virtual_desktops;
    UINT shell_message{};
    EventQueue event_queue;
    CommandPipeServer command_pipe;
    std::mutex placement_mutex;
    std::unordered_map<std::uint64_t, core::Rect> visible_placements;
    std::unordered_map<std::uint64_t, core::Placement> applied_placements;
    /// Per-window rate limiter for drift correction (the
    /// EVENT_OBJECT_LOCATIONCHANGE -> snap / reapply path). A managed
    /// window that cannot settle at its tile rect -- a minimum-size
    /// window wider than its tile, or an app that re-centers or re-sizes
    /// itself on every external move -- otherwise drives an unbounded
    /// feedback loop: we SetWindowPos it to the tile, it bounces back, the
    /// resulting LOCATIONCHANGE makes us correct it again, forever. That is
    /// the "reconciliation loop" that burns CPU and re-fights the window
    /// until the daemon is killed. The limiter counts corrections per
    /// rolling `drift_correction_window`; once a window exceeds
    /// `max_drift_corrections_per_window` it is left alone for
    /// `drift_correction_cooldown` so it settles and stops emitting
    /// LOCATIONCHANGE, breaking the loop. It is a pure safety valve:
    /// well-behaved windows converge in a few corrections and never
    /// approach the cap, and a changed tile rect clears the budget (see
    /// `remember_placement`). Protected by `placement_mutex`; erased on
    /// EVENT_OBJECT_DESTROY.
    struct DriftCorrectionBudget final
    {
        SteadyClock::time_point window_start;
        int corrections{0};
        SteadyClock::time_point cooldown_until;
    };
    std::unordered_map<std::uint64_t, DriftCorrectionBudget> drift_correction_budget;
    /// Tracks windows we have already executed the hide-then-show
    /// first-placement smoothing pass for. The first time a managed
    /// window enters `apply_layout` we briefly hide it so its tile
    /// position is the very first frame the user sees, instead of the
    /// "appear at app-chosen center, jump to tile" sequence. The set
    /// guards against repeating that hide on subsequent placement
    /// retries (which would create unnecessary additional flicker).
    /// Cleared when the window is forgotten on `EVENT_OBJECT_DESTROY`
    /// so a future window with a recycled `WindowId` value still gets
    /// the smooth first apply.
    std::unordered_set<std::uint64_t> first_placement_attempted;
    std::unordered_set<std::uint64_t> hidden_by_layout;
    std::unordered_set<std::uint64_t> hidden_by_virtual_desktop;
    /// WindowIds whose `WS_EX_TOPMOST` was demoted while hidden in a
    /// tabbed/stacked container; restored when the window becomes visible again.
    /// Protected by `placement_mutex` and erased on `EVENT_OBJECT_DESTROY`.
    std::unordered_set<std::uint64_t> demoted_topmost;
    std::unordered_map<HWND, core::Rect> active_move_size_windows;
    std::optional<std::string> last_observed_native_workspace;
    std::optional<std::string> pending_native_workspace_confirmation;
    SteadyClock::time_point pending_native_workspace_confirmation_until;
    /// Per-managed-window last observed IsZoomed result. Used by
    /// `native_maximize_event` to dedupe the spam of LOCATIONCHANGE events
    /// the system sends while a window is maximized; only the
    /// false-to-true transition should drive a `WindowMaximizedChangedEvent`.
    std::unordered_map<std::uint64_t, bool> last_zoomed_state;
    /// Snapshot of the focus-border's last drawn target. Updated on
    /// every `apply_layout` pass that found a focused placement, and
    /// consulted by the synchronous `LOCATIONCHANGE` handler when the
    /// focused window's actual on-screen rect changes outside of an
    /// `apply_layout` (canonical case: a browser entering HTML5
    /// fullscreen and beating Yucca's snap-back race). Without this
    /// the focus-overlay strips would stay pinned at the previous tile
    /// rect while the window grew, leaving Catppuccin-Yellow rectangles
    /// floating in the middle of the now-fullscreen content -- exactly
    /// the artifact users see in that race.
    struct FocusBorderState final
    {
        std::optional<core::WindowId> window;
        int width{};
    };
    FocusBorderState focus_border_state;
    /// Most recent managed `WindowId` observed by the
    /// `EVENT_SYSTEM_FOREGROUND` hook callback. Tracked so the hook
    /// can compute "previous foreground" on each transition and feed
    /// it to `maybe_resync_chromium_compositor` -- a Chromium browser
    /// top-level losing focus while JS-fullscreen is active needs an
    /// explicit compositor resync because Chromium's
    /// `background_fullscreen_hack_` arms on `WM_KILLFOCUS` and the
    /// renderer otherwise commits to a monitor-sized surface that
    /// the tile-bound HWND clips. Touched only on the WinEvent worker
    /// thread (all WinEvent hooks share that thread), so plain
    /// `std::optional` without a mutex is sufficient. The empty
    /// state means "no managed foreground observed yet" -- e.g.,
    /// daemon just started or last foreground was an unmanaged
    /// HWND (taskbar, desktop, splash).
    std::optional<core::WindowId> last_observed_foreground_id;
    /// Per-managed-window count of consecutive `LOCATIONCHANGE` events
    /// in which the synchronous snap-back fast path attempted to
    /// reduce the window back to its tile and the window was STILL
    /// observed at monitor bounds on the next event. After
    /// `external_fullscreen_acceptance_threshold` such observations
    /// Yucca accepts that the foreign process (typically a browser
    /// committed to HTML5 video fullscreen) is going to keep winning
    /// the race and synchronises the engine state via a synthetic
    /// `WindowMaximizedChangedEvent{maximized=true}`. The user can
    /// then toggle the fullscreen off with the normal `$mod+f`
    /// binding, restoring tile-bound rendering once the foreign
    /// process gives up its fullscreen commitment.
    ///
    /// Counter resets when the window is observed below monitor
    /// bounds, when the engine itself transitions the window into
    /// fullscreen (chrome maximize button, `IsZoomed` flips true),
    /// or on `EVENT_OBJECT_DESTROY`.
    std::unordered_map<std::uint64_t, int> consecutive_external_fullscreen_observations;
    /// Sticky "do not re-accept external fullscreen for this window"
    /// flag, set every time `apply_layout` observes a window
    /// transitioning from a fullscreen-sized applied placement to a
    /// smaller tile -- i.e., the user explicitly pressed `$mod+f` (or
    /// toggled the engine out of workspace-fullscreen some other way)
    /// for this window. While the window is in the set the snap-back
    /// path keeps fighting any foreign attempts to re-enter fullscreen
    /// INSTEAD of accepting them.
    ///
    /// Lifetime is window-scoped (NOT wall-clock):
    ///
    ///   - INSERTED when the engine resizes the window from monitor-
    ///     covering bounds back to a smaller tile (the "$mod+f exit"
    ///     transition).
    ///   - REMOVED when the engine itself re-fullscreens the window
    ///     (`$mod+f` toggles back on, drag-to-fullscreen, etc.) -- the
    ///     user explicitly opted IN again, so future external attempts
    ///     are legitimate.
    ///   - REMOVED on `EVENT_OBJECT_DESTROY` so a future window that
    ///     happens to reuse the same id starts unblocked.
    ///
    /// A wall-clock cooldown was insufficient: browsers whose JS
    /// Fullscreen API state is still "requested" re-assert the OS-
    /// level fullscreen the moment focus returns, no matter how long
    /// after the `$mod+f` exit. Users hit this with the classic
    /// "watch a video → exit fullscreen → switch apps for a few
    /// minutes → come back → Edge silently re-fullscreens in the
    /// background tile" sequence, because the wall-clock cooldown had
    /// already expired by the time focus returned. Sticking the block
    /// to the window's lifetime honors the user's stated intent
    /// indefinitely.
    std::unordered_set<std::uint64_t> external_fullscreen_acceptance_blocked;
    /// Set of managed Chromium browser top-level windows that have
    /// been observed covering their monitor at least once. Membership
    /// is sticky for the window's lifetime -- once a Chromium top-
    /// level has demonstrated the HTML5-fullscreen / `background_
    /// fullscreen_hack_` expand pattern, it tends to keep doing it
    /// on every focus change for as long as the page holds the JS
    /// Fullscreen API request. The compositor-resync paths
    /// (`maybe_resync_chromium_compositor`, the focus and apply
    /// callsites) consult this set so we only pay the
    /// `SendMessageTimeoutW` round-trip for windows actually
    /// susceptible to the renderer-surface-stuck-at-monitor
    /// artifact. Cleared on `EVENT_OBJECT_DESTROY`. Touched under
    /// `placement_mutex`.
    std::unordered_set<std::uint64_t> chromium_external_fullscreen_observed;
    /// Per-window timestamp of the most recent
    /// `force_chromium_compositor_resync` call. Used by
    /// `maybe_resync_chromium_compositor` to suppress duplicate
    /// resyncs when both `Win32Backend::focus_window` and the
    /// `EVENT_SYSTEM_FOREGROUND` hook observe the same focus
    /// transition. A short dedupe window (~100 ms) is enough to
    /// merge the hook event that lands a few ms after our own
    /// `SetForegroundWindow` returns, without missing an
    /// independent focus change made by the user a heartbeat later.
    /// Entries are erased on `EVENT_OBJECT_DESTROY`. Touched under
    /// `placement_mutex`.
    std::unordered_map<std::uint64_t, SteadyClock::time_point> chromium_compositor_resync_dedupe;
    /// Windows we recently moved across virtual desktops, mapped to the
    /// time at which their FLASHW_STOP supervision expires. While the
    /// map is non-empty a `WM_TIMER` fires every `flash_pump_interval_ms`
    /// so the pump re-issues FLASHW_STOP and catches any taskbar
    /// attention flash the shell queued asynchronously after the move
    /// returned. Touched only on the message-pump thread (sync(),
    /// pump_pending_flash_stops(), and WM_TIMER all run there), so no
    /// mutex is needed.
    std::unordered_map<HWND, SteadyClock::time_point> pending_flash_stops;
    bool flash_pump_timer_active{false};
    /// True while a `WM_TIMER` with `fullscreen_defense_timer_id` is
    /// registered against `message_window`. Mirrors the cross-thread
    /// access pattern of `flash_pump_timer_active`: `SetTimer` /
    /// `KillTimer` may be issued from either the actor thread (via
    /// `remember_placement` → `arm_fullscreen_defense_timer`) or the
    /// message-pump thread (`pump_fullscreen_defense`'s self-stop),
    /// but the bool itself is non-atomic and benignly racy -- worst
    /// case is a redundant `SetTimer` (idempotent) or a one-tick
    /// delayed `KillTimer` (recovered on the next tick).
    bool fullscreen_defense_timer_active{false};
    /// Serializes mutation of `chromium_foreground_pump_active` and
    /// its paired `SetTimer`/`KillTimer` registration against
    /// `message_window`. Without this, `arm` and `disarm` racing
    /// across the actor thread (`remember_placement` → reevaluate)
    /// and the message-pump thread (foreground hook, destroy hook,
    /// WM_TIMER self-disarm) is a data race on the plain `bool` and
    /// can leave the flag inconsistent with the actual Win32 timer
    /// state (e.g., `active=false` after a successful `SetTimer`,
    /// or `active=true` with no live timer). Held only briefly and
    /// never nested with `placement_mutex` -- callers acquire and
    /// release `placement_mutex` before reaching arm/disarm so lock
    /// ordering is "placement_mutex < chromium_foreground_pump_mutex"
    /// with no enforcement currently needed because the second is
    /// never held while the first is taken.
    std::mutex chromium_foreground_pump_mutex;
    /// True while a `WM_TIMER` with `chromium_foreground_pump_timer_id`
    /// is registered against `message_window`. ALWAYS accessed under
    /// `chromium_foreground_pump_mutex`. Paired with
    /// `chromium_foreground_pump_target` so the message-pump thread's
    /// tick can read the target lock-free while arm/disarm serialise
    /// state transitions.
    bool chromium_foreground_pump_active{false};
    /// Managed WindowId currently targeted by the foreground compositor
    /// pump, or `0` when idle. `std::atomic` because the pump tick
    /// (message-pump thread) reads it concurrently with arms/disarms
    /// from the foreground hook (also message-pump thread) and
    /// `remember_placement` (actor thread).
    std::atomic<std::uint64_t> chromium_foreground_pump_target{0};
    /// True for the duration of a `Win32Backend::apply_layout` call.
    /// Read by `pump_chromium_foreground` to skip ticks that would
    /// otherwise race against the engine's in-flight SetWindowPos
    /// transitions: if the engine is re-fullscreening a window the
    /// pump previously chased to tile bounds, the pump's tick could
    /// observe the still-stale `visible_placements` rect (apply-layout
    /// updates it window-by-window via `remember_placement`) and
    /// push the HWND back to that stale rect, undoing the engine's
    /// just-issued SetWindowPos. Skipping pump work during apply is
    /// safe: `remember_placement` calls `reevaluate_chromium_foreground
    /// _pump_for_id` at the end of every block-state change, so the
    /// pump is correctly armed/disarmed by the time apply_layout
    /// returns. Set/cleared via RAII at apply_layout entry/exit.
    std::atomic<bool> apply_layout_in_progress{false};
    /// Original `WS_CAPTION | WS_THICKFRAME` bits saved at the moment
    /// we first stripped chrome from a window. Restored on graceful
    /// shutdown via `restore_all_chrome` so apps regain their native
    /// title bar / sizing frame; hard-kill leaves windows borderless
    /// until the user logs out (documented Win32 limitation -- there
    /// is no out-of-process style restoration without the daemon's
    /// shutdown hook running). Keyed by WindowId so reused HWNDs
    /// don't accidentally restore the wrong bits. Touched only on the
    /// message-pump thread.
    static constexpr LONG_PTR chrome_strip_mask = WS_CAPTION | WS_THICKFRAME;
    std::unordered_map<std::uint64_t, LONG_PTR> original_chrome_bits;
    /// Windows we observed -- on the first attempted strip -- to have
    /// their client area extending into the would-be caption region.
    /// Such apps (Chrome/Edge/VS Code/Electron/Office/WinUI/Windows
    /// Terminal) call `DwmExtendFrameIntoClientArea` and handle
    /// `WM_NCCALCSIZE` to paint their own custom chrome; stripping
    /// `WS_CAPTION` on them only removes the OS-drawn caption buttons
    /// while leaving the app's painted strip behind, producing the
    /// broken-looking state the user reported. Once a window is in
    /// this set, the heuristic-driven strip is skipped for the
    /// window's lifetime; explicit per-window overrides
    /// (`Placement::border_overridden == true`) bypass the set so a
    /// user can still force-strip a custom-chrome app via
    /// `for_window [class="..."] border pixel N`. Cleared on
    /// `EVENT_OBJECT_DESTROY` alongside the other per-window state.
    std::unordered_set<std::uint64_t> windows_with_custom_chrome;
    /// Pump-thread-only HWND mirror of `original_chrome_bits` entries where
    /// Yucca actually removed at least one `WS_CAPTION` / `WS_THICKFRAME` bit.
    /// Queried lock-free from `WH_KEYBOARD_LL` so chrome-stripped normal apps
    /// are never mistaken for native fullscreen windows.
    std::unordered_set<HWND> chrome_stripped_handles;
    /// Pump-thread-only set of managed HWNDs previously observed with
    /// `WS_CAPTION` in normal tiled mode. Used lock-free by `WH_KEYBOARD_LL`
    /// to recognize apps (browsers, Electron, terminals) that stripped their
    /// own caption/frame to enter native fullscreen even when constrained to
    /// the work area by a visible taskbar.
    std::unordered_set<HWND> observed_with_caption_handles;
    /// HWND of the currently active visible `Placement::fullscreen` window,
    /// or `nullptr` when none is active. Atomic so `WH_KEYBOARD_LL` reads it
    /// without touching `placement_mutex`.
    std::atomic<HWND> fullscreen_placement_handle{nullptr};

    static std::atomic<Impl*>& active_instance() noexcept
    {
        static std::atomic<Impl*> instance{};
        return instance;
    }

    [[nodiscard]] bool is_backend_window(HWND window) const noexcept
    {
        return window == nullptr || message_window.is(window) || focus_border.is(window)
            || tab_bar.is(window);
    }

    /// Lock-free, allocation-free check queried from `WH_KEYBOARD_LL` only
    /// after a bound chord matches. Returns `true` when the foreground window
    /// is in an application-native fullscreen state (e.g. browser HTML5 / F11
    /// fullscreen running DevBox RDP, or native fullscreen RDP) so host
    /// hotkeys pass straight through to the remote/fullscreen session.
    [[nodiscard]] bool is_foreground_native_fullscreen() const noexcept
    {
        auto* const foreground = GetForegroundWindow();
        if(foreground == nullptr)
        {
            return false;
        }
        auto* root = GetAncestor(foreground, GA_ROOT);
        if(root == nullptr)
        {
            root = foreground;
        }
        if(is_backend_window(root) || IsWindowVisible(root) == FALSE || IsIconic(root) != FALSE)
        {
            return false;
        }

        const auto style = static_cast<ULONG_PTR>(GetWindowLongPtrW(root, GWL_STYLE));
        const bool has_caption =
            (style & static_cast<ULONG_PTR>(WS_CAPTION)) == static_cast<ULONG_PTR>(WS_CAPTION);
        const bool has_thickframe = (style & static_cast<ULONG_PTR>(WS_THICKFRAME)) != 0;
        if(has_caption || has_thickframe)
        {
            return false;
        }

        std::array<wchar_t, 64> wide_class{};
        const int wide_len =
            GetClassNameW(root, wide_class.data(), static_cast<int>(wide_class.size()));
        std::array<char, 64> ascii_class{};
        std::size_t ascii_len = 0;
        if(wide_len > 0)
        {
            constexpr wchar_t max_ascii = 0x7f;
            const auto count =
                std::min<std::size_t>(static_cast<std::size_t>(wide_len), ascii_class.size());
            for(std::size_t index = 0; index < count; ++index)
            {
                const wchar_t ch = wide_class[index];
                ascii_class[index] = ch <= max_ascii ? static_cast<char>(ch) : '?';
            }
            ascii_len = count;
        }

        RECT window_rect{};
        core::Rect actual_rect{};
        if(GetWindowRect(root, &window_rect) != FALSE)
        {
            actual_rect = rect_from_win32(window_rect);
        }

        core::Rect monitor_rect{};
        core::Rect work_area_rect{};
        if(auto* const monitor = MonitorFromWindow(root, MONITOR_DEFAULTTONEAREST);
           monitor != nullptr)
        {
            MONITORINFO info{};
            info.cbSize = sizeof(MONITORINFO);
            if(GetMonitorInfoW(monitor, &info) != FALSE)
            {
                monitor_rect = rect_from_win32(info.rcMonitor);
                work_area_rect = rect_from_win32(info.rcWork);
            }
        }

        return core::should_passthrough_hotkeys_to_fullscreen(
            core::NativeFullscreenFacts{
                .has_caption = has_caption,
                .has_thickframe = has_thickframe,
                .chrome_stripped_by_wm = chrome_stripped_handles.contains(root),
                .observed_with_caption = observed_with_caption_handles.contains(root),
                .engine_fullscreen =
                    fullscreen_placement_handle.load(std::memory_order_acquire) == root,
                .class_name = std::string_view{ascii_class.data(), ascii_len},
                .window_rect = actual_rect,
                .monitor_rect = monitor_rect,
                .work_area_rect = work_area_rect,
            }
        );
    }

    /// Heuristic: does `window` paint its own chrome via the
    /// "extended frame into client area" pattern? Returns true when
    /// `rcClient.top - rcWindow.top` is at most one resize-frame +
    /// padded-border + a small slack, meaning the app has already
    /// taken over the title-bar region. Standard Win32 apps have a
    /// ~30 px difference at 100% DPI (caption + frame); custom-chrome
    /// apps have only the resize-frame border (~5-8 px at 100% DPI).
    ///
    /// DPI-aware: thresholds are computed via `GetSystemMetricsForDpi`
    /// so high-DPI monitors don't get false negatives.
    ///
    /// Guards against unstable / transient states:
    ///   - Returns false if the window isn't currently visible.
    ///   - Returns false if the window is maximized (geometry shifts
    ///     during maximize and can mislead the heuristic).
    ///   - Returns false if WS_CAPTION isn't set (nothing to strip;
    ///     not "custom chrome" -- just a borderless app already).
    [[nodiscard]] static bool has_custom_chrome(HWND window) noexcept
    {
        if(window == nullptr || IsWindow(window) == FALSE)
        {
            return false;
        }
        if(IsWindowVisible(window) == FALSE)
        {
            return false;
        }
        if(IsZoomed(window) != FALSE)
        {
            // Maximized windows have shifted frame metrics; sticky
            // classification from the maximized state could be wrong
            // for the restored window. Skip detection here -- the
            // window will be re-classified on the first non-maximized
            // enforce_chrome attempt.
            return false;
        }
        SetLastError(0);
        const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
        if(style == 0 && GetLastError() != 0)
        {
            return false;
        }
        if((style & WS_CAPTION) == 0)
        {
            // No caption to strip -- this is already a borderless or
            // tool window. Classifying it as "custom chrome" would
            // wrongly suppress a future caption-add by the app.
            return false;
        }
        WINDOWINFO info{};
        info.cbSize = sizeof(info);
        if(GetWindowInfo(window, &info) == FALSE)
        {
            return false;
        }
        const UINT dpi = GetDpiForWindow(window);
        const int resize_border = GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi)
                                + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
        // 4 px of slack absorbs sub-pixel rounding and apps that use
        // slightly-larger-than-standard resize gutters. Standard apps
        // add caption height (~32 px at 100% DPI) on top of the
        // resize border, which dwarfs the slack.
        constexpr int custom_chrome_slack = 4;
        const int threshold = resize_border + custom_chrome_slack;
        const int client_inset = info.rcClient.top - info.rcWindow.top;
        return client_inset <= threshold;
    }

    /// Brings `window`'s `WS_CAPTION | WS_THICKFRAME` bits into agreement
    /// with `style`. Stripping for `none` or `pixel`; restoring for
    /// `normal`. Idempotent and SetLastError-aware. Returns true iff
    /// the style actually changed (so the caller knows to re-read
    /// post-strip geometry).
    ///
    /// IMPORTANT: this MUST run before `prepare_visible_placement` in
    /// the apply path so DWM frame-bounds compensation reads
    /// post-strip geometry. Running it after would compute the target
    /// against the pre-strip frame and SetWindowPos to a tile rect
    /// off by the title-bar height.
    ///
    /// `placement_overridden` carries `Placement::border_overridden`:
    /// when true, the user explicitly opted into the requested style
    /// for this window via `for_window [...] border ...` or a runtime
    /// `border` command, so the custom-chrome heuristic gate is
    /// bypassed -- explicit user intent always wins. When false (the
    /// engine-wide default applies), the heuristic protects apps that
    /// paint their own chrome from a broken-looking strip.
    ///
    /// Not marked `noexcept`: the bookkeeping maps allocate, and we do
    /// not attempt to recover from `std::bad_alloc` anywhere in the
    /// backend. A throw escaping here would `std::terminate` the
    /// daemon, which is the same outcome as crashing on the allocation
    /// site itself.
    bool enforce_chrome(
        HWND window,
        core::WindowId id,
        core::BorderStyle style,
        bool placement_overridden
    )
    {
        if(window == nullptr || IsWindow(window) == FALSE)
        {
            return false;
        }
        SetLastError(0);
        const LONG_PTR current_style = GetWindowLongPtrW(window, GWL_STYLE);
        if(current_style == 0 && GetLastError() != 0)
        {
            // GetWindowLongPtrW failed (window died between IsWindow
            // and the call, or we lack permission). No-op.
            return false;
        }

        const auto stored = original_chrome_bits.find(id.value());
        const bool currently_stripped = stored != original_chrome_bits.end();
        const auto current_style_bits = static_cast<ULONG_PTR>(current_style);
        if(!currently_stripped
           && (current_style_bits & static_cast<ULONG_PTR>(WS_CAPTION))
                  == static_cast<ULONG_PTR>(WS_CAPTION))
        {
            observed_with_caption_handles.insert(window);
        }

        // Restoration ALWAYS runs (even for known custom-chrome
        // windows we previously skipped). If the user toggles from
        // `border pixel 2` back to `border normal`, we want the
        // chrome to come back regardless of how it left.
        // Heuristic + sticky skip only gates the STRIP path, and only
        // when the placement isn't explicitly overridden by the user.
        if(style != core::BorderStyle::normal && !placement_overridden)
        {
            if(windows_with_custom_chrome.contains(id.value()))
            {
                return false;
            }
            // First-time strip attempt against a window we haven't
            // already stripped. Probe the geometry: if the app has
            // already extended its client area into the would-be
            // caption region, leave it alone and remember the
            // decision for future reapplies.
            if(!currently_stripped && has_custom_chrome(window))
            {
                windows_with_custom_chrome.insert(id.value());
                const auto message = std::format(
                    "skipping chrome strip for window W{}: app paints "
                    "custom non-client area (Chrome/Electron/Office/WinUI "
                    "pattern); use `for_window [class=\"...\"] border "
                    "pixel <N>` to force-strip\n",
                    static_cast<unsigned long long>(id.value())
                );
                static_cast<void>(std::fputs(message.c_str(), stderr));
                return false;
            }
        }

        LONG_PTR desired_style{};
        bool inserted_strip_handle = false;
        if(style == core::BorderStyle::normal)
        {
            if(!currently_stripped)
            {
                return false;
            }
            // Restore via mask: bring back only the chrome bits we
            // originally observed, leaving any non-chrome style bits
            // the app has set since our strip alone. This avoids
            // resurrecting bits the app never had AND avoids clobbering
            // bits the app added between strip and restore.
            desired_style =
                (current_style & ~chrome_strip_mask) | (stored->second & chrome_strip_mask);
            original_chrome_bits.erase(stored);
            chrome_stripped_handles.erase(window);
        }
        else
        {
            const auto observed_chrome_bits = static_cast<LONG_PTR>(
                current_style_bits & static_cast<ULONG_PTR>(chrome_strip_mask)
            );
            if(!currently_stripped)
            {
                original_chrome_bits.emplace(id.value(), observed_chrome_bits);
            }
            desired_style = static_cast<LONG_PTR>(
                current_style_bits & ~static_cast<ULONG_PTR>(chrome_strip_mask)
            );
            if(observed_chrome_bits != 0 && desired_style != current_style)
            {
                inserted_strip_handle = chrome_stripped_handles.insert(window).second;
            }
        }

        if(desired_style == current_style)
        {
            return false;
        }
        SetLastError(0);
        const auto prev = SetWindowLongPtrW(window, GWL_STYLE, desired_style);
        if(prev == 0 && GetLastError() != 0)
        {
            // SetWindowLongPtr failed. Undo the bookkeeping so a
            // subsequent enforce() retries instead of believing the
            // strip succeeded.
            if(style != core::BorderStyle::normal && !currently_stripped)
            {
                original_chrome_bits.erase(id.value());
            }
            if(inserted_strip_handle)
            {
                chrome_stripped_handles.erase(window);
            }
            return false;
        }
        // SWP_FRAMECHANGED is the documented way to force DWM to
        // recompute the non-client area after a style change. NoMove/
        // NoSize/NoZOrder/NoActivate keep this call from disturbing
        // anything other than the frame. `SWP_ASYNCWINDOWPOS` is
        // critical: enforce_chrome runs from the pump thread inside
        // `apply_layout`, and without async the chrome update would
        // synchronously SendMessage WM_NCCALCSIZE / WM_STYLECHANGED
        // to the target's thread -- a hung target wedges the daemon.
        static_cast<void>(SetWindowPos(
            window,
            nullptr,
            0,
            0,
            0,
            0,
            SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE
                | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING | SWP_ASYNCWINDOWPOS
        ));
        return true;
    }

    /// Restores every window we previously stripped to its original
    /// chrome bits. Called from the backend destructor so a graceful
    /// shutdown leaves the desktop in the state the user expects.
    ///
    /// Not marked `noexcept`: iterating the bookkeeping map and reading
    /// per-window Win32 state can throw `std::bad_alloc` from the map
    /// operations; the destructor caller handles `std::terminate` as
    /// the acceptable shutdown outcome under that condition.
    void restore_all_chrome()
    {
        for(const auto& [id, original] : original_chrome_bits)
        {
            const auto native = windows.resolve(core::WindowId{id});
            if(!native)
            {
                continue;
            }
            // NOLINTNEXTLINE(misc-misplaced-const) -- top-level const on opaque HWND pointer
            const HWND handle = native->native_handle();
            if(handle == nullptr || IsWindow(handle) == FALSE)
            {
                continue;
            }
            SetLastError(0);
            const LONG_PTR current = GetWindowLongPtrW(handle, GWL_STYLE);
            if(current == 0 && GetLastError() != 0)
            {
                continue;
            }
            const LONG_PTR restored =
                (current & ~chrome_strip_mask) | (original & chrome_strip_mask);
            if(restored == current)
            {
                continue;
            }
            SetLastError(0);
            static_cast<void>(SetWindowLongPtrW(handle, GWL_STYLE, restored));
            static_cast<void>(SetWindowPos(
                handle,
                nullptr,
                0,
                0,
                0,
                0,
                SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE
                    | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING
            ));
        }
        original_chrome_bits.clear();
        chrome_stripped_handles.clear();
    }

    void remember_placement(const core::Placement& placement, bool applied)
    {
        // Tracks an `external_fullscreen_acceptance_blocked` change made
        // under the lock so we can re-evaluate the Chromium foreground
        // compositor pump AFTER the lock releases. Re-evaluation
        // re-acquires `placement_mutex` internally; calling it under
        // the existing lock would deadlock (std::scoped_lock /
        // std::mutex are non-recursive).
        std::optional<std::uint64_t> reevaluate_pump_for_id;
        {
            const std::scoped_lock lock{placement_mutex};
            if(!applied)
            {
                return;
            }
            // Detect the "user just exited engine-fullscreen for this
            // window" transition by comparing the engine-authoritative
            // `Placement.fullscreen` field across consecutive applied
            // placements. Setting a sticky acceptance block here lets
            // `try_snap_back_after_location_change` refuse to re-accept
            // any subsequent external-fullscreen attempts on this window
            // until either the engine itself re-fullscreens (block
            // erased) or the window is destroyed (block erased).
            //
            // Geometry alone CANNOT disambiguate this transition: on a
            // single-tile workspace the ordinary tile rect equals the
            // workspace-fullscreen rect (both cover the monitor), so a
            // geometric "shrunk from fullscreen" test never fires for the
            // most common reproduction scenario (Edge alone on its
            // workspace, video into HTML5 fullscreen, $mod+f to exit).
            // The engine, in contrast, knows exactly which mode it is in
            // and sets `Placement.fullscreen` accordingly.
            if(const auto previous = applied_placements.find(placement.window.value());
               previous != applied_placements.end())
            {
                const bool was_fullscreen = previous->second.fullscreen;
                const bool is_fullscreen = placement.fullscreen;
                if(was_fullscreen && !is_fullscreen)
                {
                    // User just exited engine-fullscreen for this window.
                    // Lock acceptance off so a background JS Fullscreen
                    // "request" cannot resurrect workspace-fullscreen the
                    // next time focus returns. The sticky block survives
                    // until the engine itself re-fullscreens the window
                    // (user opts in via `$mod+f`) or the window is
                    // destroyed. The browser may keep rendering its
                    // in-flight JS Fullscreen API content inside the tile
                    // rect; the per-LOCATIONCHANGE snap-back below
                    // restores the OUTER HWND geometry once when the
                    // browser asserts monitor cover, and the
                    // `pump_fullscreen_defense` timer (armed here) polls
                    // for any expansions that arrive between LOCATIONCHANGE
                    // events. Each defense tick is cheap (one
                    // `GetWindowRect` + compare); only an observed drift
                    // calls `snap_window_to_tile`, which already includes
                    // the Chromium renderer-prime so the renderer keeps
                    // pace with the HWND geometry.
                    external_fullscreen_acceptance_blocked.insert(placement.window.value());
                    yucca::logging::log("fs.block.insert", "id={}", placement.window.value());
                    arm_fullscreen_defense_timer();
                    reevaluate_pump_for_id = placement.window.value();
                }
                else if(!was_fullscreen && is_fullscreen)
                {
                    // Engine itself is putting the window back into
                    // fullscreen (the user pressed `$mod+f` again, or
                    // some other engine-driven path). Clear the sticky
                    // block so future external attempts on this window
                    // are evaluated on their merits.
                    external_fullscreen_acceptance_blocked.erase(placement.window.value());
                    yucca::logging::log(
                        "fs.block.erase_engine_refullscreen",
                        "id={}",
                        placement.window.value()
                    );
                    reevaluate_pump_for_id = placement.window.value();
                }
            }
            applied_placements.insert_or_assign(placement.window.value(), placement);
            if(placement.visible)
            {
                const auto existing = visible_placements.find(placement.window.value());
                if(existing == visible_placements.end() || existing->second != placement.rectangle)
                {
                    // A new tile target (first placement or a changed rect)
                    // resets the drift-correction budget, so a window that
                    // was backed off at its previous rect is corrected
                    // toward the new one instead of staying stuck.
                    drift_correction_budget.erase(placement.window.value());
                }
                visible_placements[placement.window.value()] = placement.rectangle;
                hidden_by_layout.erase(placement.window.value());
            }
            else
            {
                visible_placements.erase(placement.window.value());
                hidden_by_layout.erase(placement.window.value());
            }
        }
        if(reevaluate_pump_for_id)
        {
            reevaluate_chromium_foreground_pump_for_id(*reevaluate_pump_for_id);
        }
    }

    void remember_virtual_desktop_placement(const core::Placement& placement)
    {
        const std::scoped_lock lock{placement_mutex};
        applied_placements.insert_or_assign(placement.window.value(), placement);
        visible_placements.erase(placement.window.value());
        hidden_by_layout.erase(placement.window.value());
    }

    /// Resolves the currently active visible focused HWND (or the first visible
    /// active-workspace HWND if none is marked focused) from
    /// `applied_placements`.
    [[nodiscard]] HWND active_visible_focused_handle()
    {
        std::optional<core::WindowId> candidate_id;
        {
            const std::scoped_lock lock{placement_mutex};
            for(const auto& [_, placement] : applied_placements)
            {
                if(!placement.visible || placement.minimized)
                {
                    continue;
                }
                if(placement.focused)
                {
                    candidate_id = placement.window;
                    break;
                }
                if(!candidate_id)
                {
                    candidate_id = placement.window;
                }
            }
        }
        if(!candidate_id)
        {
            return nullptr;
        }
        const auto native = windows.resolve(*candidate_id);
        return native ? native->native_handle() : nullptr;
    }

    enum class HiddenSiblingLowering : std::uint8_t
    {
        topmost_only,
        topmost_and_occluding,
    };

    struct CollapsedZOrderContext final
    {
        HWND active_visible_window{nullptr};
        bool workspace_has_hidden_siblings{false};
        bool was_hidden_before{false};
    };

    [[nodiscard]] bool was_applied_hidden_sibling(core::WindowId window)
    {
        const std::scoped_lock lock{placement_mutex};
        const auto it = applied_placements.find(window.value());
        if(it == applied_placements.end())
        {
            return false;
        }
        return !it->second.visible && !it->second.minimized
            && !hidden_by_virtual_desktop.contains(window.value());
    }

    /// Keeps collapsed (tabbed/stacked/behind-fullscreen) sibling Z-order sane.
    ///
    /// Hidden siblings stay `WS_VISIBLE` so WGC/Teams screen sharing continues
    /// to capture them and a daemon crash never strands invisible windows.
    /// Sending topmost hidden siblings to `HWND_BOTTOM` atomically clears
    /// `WS_EX_TOPMOST` and places them behind every visible sibling without
    /// racing ahead of the newly focused window (unlike `HWND_NOTOPMOST`,
    /// which promotes a topmost window to the top of the non-topmost band).
    ///
    /// Non-topmost outgoing siblings are NOT sent to `HWND_BOTTOM` before the
    /// incoming active window is raised; raising the active window first avoids
    /// flashing a third stacked sibling or the desktop mid-transition. Already-
    /// hidden siblings that intruded above the active window are queued into
    /// `post_raise_occluding` and lowered only after the active window rises.
    ///
    /// Restoration of `WS_EX_TOPMOST` is deferred while the active workspace
    /// still has hidden layout siblings, and an active tiled window inside a
    /// collapsed container (`placement.tab_bar` set) is kept non-topmost so it
    /// cannot paint over `TabBarOverlay`/`FocusBorderOverlay` or race ahead of
    /// siblings on the next focus switch.
    bool maintain_collapsed_z_order(
        const core::Placement& placement,
        const NativeWindow& window,
        const CollapsedZOrderContext& context,
        std::vector<NativeWindow>& post_raise_occluding
    )
    {
        if(is_hidden_by_virtual_desktop(placement.window) || placement.minimized)
        {
            return false;
        }
        if(placement.visible)
        {
            if(placement.tab_bar.has_value())
            {
                if(window.demote_topmost_if_set())
                {
                    const std::scoped_lock lock{placement_mutex};
                    demoted_topmost.insert(placement.window.value());
                }
                return false;
            }
            if(context.workspace_has_hidden_siblings)
            {
                return false;
            }
            bool needs_restore = false;
            {
                const std::scoped_lock lock{placement_mutex};
                needs_restore = demoted_topmost.erase(placement.window.value()) > 0;
            }
            if(needs_restore)
            {
                static_cast<void>(window.restore_topmost());
            }
            return false;
        }

        const bool was_topmost = window.is_topmost();
        if(was_topmost)
        {
            const bool lowered = window.lower_to_bottom();
            if(lowered)
            {
                const std::scoped_lock lock{placement_mutex};
                demoted_topmost.insert(placement.window.value());
            }
            return lowered;
        }

        if(context.was_hidden_before && context.active_visible_window != nullptr
           && is_above_in_z_order(window.native_handle(), context.active_visible_window))
        {
            post_raise_occluding.push_back(window);
        }
        return false;
    }

    /// Checks every active-workspace hidden-by-layout sibling and sinks any
    /// sibling that re-asserted `WS_EX_TOPMOST`, and (when `mode` is
    /// `topmost_and_occluding`) any non-topmost sibling still above
    /// `target_window`.
    void enforce_hidden_siblings_behind(HWND target_window, HiddenSiblingLowering mode)
    {
        std::vector<core::WindowId> hidden_ids;
        {
            const std::scoped_lock lock{placement_mutex};
            for(const auto& [_, placement] : applied_placements)
            {
                if(placement.visible || placement.minimized
                   || hidden_by_virtual_desktop.contains(placement.window.value()))
                {
                    continue;
                }
                hidden_ids.push_back(placement.window);
            }
        }
        if(hidden_ids.empty())
        {
            return;
        }
        if(target_window == nullptr)
        {
            target_window = active_visible_focused_handle();
        }
        for(const auto id : hidden_ids)
        {
            const auto native = windows.resolve(id);
            if(!native || native->native_handle() == target_window)
            {
                continue;
            }
            const bool was_topmost = native->is_topmost();
            const bool occludes = mode == HiddenSiblingLowering::topmost_and_occluding
                               && target_window != nullptr
                               && is_above_in_z_order(native->native_handle(), target_window);
            if(!was_topmost && !occludes)
            {
                continue;
            }
            if(native->lower_to_bottom() && was_topmost)
            {
                const std::scoped_lock lock{placement_mutex};
                demoted_topmost.insert(id.value());
            }
        }
    }

    /// Fast single-window Z-order repair for `EVENT_OBJECT_SHOW` and
    /// `EVENT_OBJECT_LOCATIONCHANGE`: if `window` is a hidden active-workspace
    /// sibling that gained `WS_EX_TOPMOST` or rose above the focused visible
    /// window, sink it immediately to `HWND_BOTTOM`.
    void lower_if_hidden_sibling_occluding(HWND window)
    {
        const auto id = windows.known_id_for(window);
        if(!id)
        {
            return;
        }
        bool is_hidden_sibling = false;
        {
            const std::scoped_lock lock{placement_mutex};
            if(const auto it = applied_placements.find(id->value()); it != applied_placements.end())
            {
                const auto& placement = it->second;
                is_hidden_sibling = !placement.visible && !placement.minimized
                                 && !hidden_by_virtual_desktop.contains(id->value());
            }
        }
        if(!is_hidden_sibling)
        {
            return;
        }
        const NativeWindow native{window};
        // NOLINTNEXTLINE(misc-misplaced-const) -- opaque HWND
        const HWND active_target = active_visible_focused_handle();
        const bool was_topmost = native.is_topmost();
        const bool occludes = active_target != nullptr && active_target != window
                           && is_above_in_z_order(window, active_target);
        if(!was_topmost && !occludes)
        {
            return;
        }
        if(native.lower_to_bottom() && was_topmost)
        {
            const std::scoped_lock lock{placement_mutex};
            demoted_topmost.insert(id->value());
        }
    }

    [[nodiscard]] bool already_applied(const core::Placement& placement)
    {
        const std::scoped_lock lock{placement_mutex};
        const auto applied = applied_placements.find(placement.window.value());
        if(applied == applied_placements.end() || applied->second != placement)
        {
            return false;
        }
        // The cache says "we already issued this placement for this
        // window", but the cache is NOT proof that the window is
        // currently AT that placement. External processes (most
        // notably Chromium with HTML5 fullscreen) can resize a
        // managed window in the background; on the next reconcile
        // pass the cache equality above would incorrectly let us
        // skip the SetWindowPos that would repair the drift, and
        // the window would remain visually mis-positioned until
        // the user does something that forces `options.force=true`
        // (a focus event, an explicit layout command). Validate
        // that actual screen geometry still matches the cached
        // intent for visible placements; if not, force the caller
        // through the full SetWindowPos path. Skip the rect compare
        // when the user is actively moving / sizing this window
        // (`active_move_size_windows` is populated for the lifetime
        // of a SYSTEM_MOVESIZESTART / END window-event pair) so we
        // never fight a user-driven drag with an unrelated reconcile
        // arriving mid-gesture.
        if(placement.visible)
        {
            const auto native = windows.resolve(placement.window);
            if(native && !active_move_size_windows.contains(native->native_handle()))
            {
                if(const auto actual = visible_frame_rect(native->native_handle());
                   actual && *actual != placement.rectangle)
                {
                    return false;
                }
            }
        }
        return true;
    }

    /// Returns true the FIRST time a window flows through `apply_layout`,
    /// so the backend can hide-then-show it to suppress the visible jump
    /// from the app's default position to its tiled rectangle. Idempotent
    /// per window: the next call returns false because the window was
    /// recorded in `first_placement_attempted` on the first call. Reset
    /// only by `EVENT_OBJECT_DESTROY` cleanup.
    [[nodiscard]] bool note_first_placement(core::WindowId window)
    {
        const std::scoped_lock lock{placement_mutex};
        return first_placement_attempted.insert(window.value()).second;
    }

    void prune_applied_placements(std::span<const core::Placement> placements)
    {
        const std::scoped_lock lock{placement_mutex};
        std::erase_if(
            applied_placements,
            [placements](const auto& item)
            {
                return std::ranges::none_of(
                    placements,
                    [&item](const core::Placement& placement)
                    {
                        return placement.window.value() == item.first;
                    }
                );
            }
        );
    }

    [[nodiscard]] bool is_hidden_by_layout(core::WindowId window)
    {
        const std::scoped_lock lock{placement_mutex};
        return hidden_by_layout.contains(window.value());
    }

    [[nodiscard]] bool is_hidden_by_virtual_desktop(core::WindowId window)
    {
        const std::scoped_lock lock{placement_mutex};
        return hidden_by_virtual_desktop.contains(window.value());
    }

    [[nodiscard]] std::expected<platform::WorkspaceSyncReport, platform::BackendError>
    sync_workspace_desktops(std::span<const platform::WorkspaceDesktopSnapshot> workspaces)
    {
        auto synced = virtual_desktops.sync(workspaces, windows);
        // NOLINTNEXTLINE(misc-misplaced-const) -- top-level const on opaque HWND pointer
        for(const HWND moved : synced.moved_window_handles)
        {
            schedule_deferred_flash_stop(moved);
        }
        const auto active_workspace = std::ranges::find_if(
            workspaces,
            [](const platform::WorkspaceDesktopSnapshot& workspace)
            {
                return workspace.active;
            }
        );
        if(synced.active && active_workspace != workspaces.end())
        {
            if(synced.pending_workspace_confirmation)
            {
                pending_native_workspace_confirmation = *synced.pending_workspace_confirmation;
                pending_native_workspace_confirmation_until =
                    SteadyClock::now() + std::chrono::milliseconds{750};
            }
            else if(!pending_native_workspace_confirmation)
            {
                last_observed_native_workspace = active_workspace->name;
            }
        }
        const std::scoped_lock lock{placement_mutex};
        hidden_by_virtual_desktop = synced.active ? std::move(synced.inactive_windows)
                                                  : std::unordered_set<std::uint64_t>{};
        if(!synced.succeeded)
        {
            return std::unexpected{make_error(
                core::ErrorCode::invalid_argument,
                synced.message.empty() ? "native workspace sync failed" : synced.message
            )};
        }
        return platform::WorkspaceSyncReport{
            .failed_window_moves = std::move(synced.failed_window_moves),
        };
    }

    /// Returns true if a drift correction (snap-back or layout reapply)
    /// should be issued for `id` right now, false if the per-window budget
    /// is exhausted and the window is in its settle cooldown. See
    /// `drift_correction_budget`. Locks `placement_mutex` internally, so
    /// callers must NOT already hold it.
    [[nodiscard]] bool allow_drift_correction(std::uint64_t id)
    {
        const auto now = SteadyClock::now();
        const std::scoped_lock lock{placement_mutex};
        auto& budget = drift_correction_budget[id];
        if(now < budget.cooldown_until)
        {
            return false;
        }
        if(budget.corrections == 0 || now - budget.window_start > drift_correction_window)
        {
            budget.window_start = now;
            budget.corrections = 1;
            return true;
        }
        ++budget.corrections;
        if(budget.corrections > max_drift_corrections_per_window)
        {
            budget.cooldown_until = now + drift_correction_cooldown;
            budget.corrections = 0;
            return false;
        }
        return true;
    }

    /// HWND convenience wrapper around `allow_drift_correction`. Unmanaged
    /// windows are never rate limited (they never reach the drift paths).
    [[nodiscard]] bool allow_drift_correction(HWND window)
    {
        const auto id = windows.known_id_for(window);
        return !id || allow_drift_correction(id->value());
    }

    [[nodiscard]] bool should_reapply_after_location_change(HWND window)
    {
        const auto id = windows.known_id_for(window);
        if(!id)
        {
            return false;
        }
        const std::scoped_lock lock{placement_mutex};
        if(active_move_size_windows.contains(window))
        {
            return false;
        }
        const auto expected = visible_placements.find(id->value());
        if(expected == visible_placements.end())
        {
            return false;
        }
        const auto current = visible_frame_rect(window);
        return current && *current != expected->second;
    }

    /// Synchronous snap-back from the WinEvent hook for a managed
    /// window that just resized itself past its expected placement.
    /// Returns `{snapped, accept_event}`: `snapped` means SetWindowPos
    /// was issued (caller suppresses the queued
    /// `LayoutReapplyRequestedEvent` to avoid double-applying);
    /// `accept_event` is set when the foreign process resisted the
    /// snap-back for `external_fullscreen_acceptance_threshold`
    /// consecutive ticks, so the engine should accept the external
    /// fullscreen state. Issued synchronously from the hook callback
    /// (same thread the backend pumps on) because a queued reapply
    /// arrives 10-50 ms later — long enough for browsers to commit to
    /// a fullscreen-pixel layout that survives a later snap-back.
    struct SnapBackResult final
    {
        bool snapped{false};
        std::optional<core::Event> accept_event;
    };
    [[nodiscard]] SnapBackResult try_snap_back_after_location_change(HWND window)
    {
        // External-fullscreen acceptance threshold: after this many
        // consecutive snap-back attempts that all observed the window
        // STILL at monitor bounds, Yucca gives up trying to win the
        // race and accepts the foreign process's fullscreen state.
        // Three is a deliberate compromise: large enough to absorb a
        // single transient resize (e.g., a browser briefly extending
        // and immediately retracting), small enough that the user
        // feels the engine sync happen within ~30-100 ms of the
        // foreign process winning.
        constexpr int external_fullscreen_acceptance_threshold = 3;

        const auto id = windows.known_id_for(window);
        if(!id)
        {
            return SnapBackResult{};
        }
        core::Rect expected_rect;
        {
            const std::scoped_lock lock{placement_mutex};
            if(active_move_size_windows.contains(window))
            {
                return SnapBackResult{};
            }
            const auto expected = visible_placements.find(id->value());
            if(expected == visible_placements.end())
            {
                return SnapBackResult{};
            }
            expected_rect = expected->second;
        }
        const auto current = visible_frame_rect(window);
        if(!current || *current == expected_rect)
        {
            // Window converged to (or never strayed from) its tile;
            // any pending external-fullscreen counter belongs to a
            // prior fullscreen attempt and must be reset so a future
            // attempt starts from zero.
            consecutive_external_fullscreen_observations.erase(id->value());
            return SnapBackResult{};
        }
        // Only fast-path when the window has GROWN past the expected
        // placement (the external-fullscreen pattern). Shrinks and
        // pure moves go through the normal LayoutReapplyRequested
        // queue path so the runtime's diff logic, focus tracking, and
        // drag-detection heuristics all still apply unchanged.
        if(current->width() <= expected_rect.width() && current->height() <= expected_rect.height())
        {
            consecutive_external_fullscreen_observations.erase(id->value());
            return SnapBackResult{};
        }

        SnapBackResult result;

        // Geometric check: does the window's actual rect cover the
        // monitor's full bounds (the "external fullscreen" signal)?
        // We use this to drive the acceptance counter; ordinary grow-
        // by-a-bit drift increments nothing.
        bool covers_monitor = false;
        // NOLINTNEXTLINE(misc-misplaced-const) -- top-level const on opaque HMONITOR pointer
        if(const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
           monitor != nullptr)
        {
            MONITORINFO info{};
            info.cbSize = sizeof(info);
            if(GetMonitorInfoW(monitor, &info) != FALSE)
            {
                constexpr int slack = 4;
                covers_monitor = current->x() <= info.rcMonitor.left + slack
                              && current->y() <= info.rcMonitor.top + slack
                              && current->right() >= info.rcMonitor.right - slack
                              && current->bottom() >= info.rcMonitor.bottom - slack;
            }
        }
        if(covers_monitor)
        {
            const bool blocked = external_fullscreen_acceptance_blocked.contains(id->value());
            // Honor the sticky acceptance block: if the engine
            // recently transitioned this window OUT of a fullscreen-
            // sized placement (the user pressed `$mod+f` to exit a
            // workspace-fullscreen state), refuse to re-accept any
            // external-fullscreen attempts until the user explicitly
            // opts back in (engine-driven re-fullscreen) or the
            // window is destroyed. The browser's JS Fullscreen API
            // may still think it owns the screen and re-assert the
            // OS-level resize on every focus return; without the
            // block the acceptance counter would trip and the engine
            // would silently re-enter fullscreen, undoing the user's
            // explicit exit. The snap-back fast path still runs while
            // the block is active -- we just keep fighting the
            // foreign process instead of accepting its state.
            if(!blocked)
            {
                // First confirmed monitor-cover observation for a
                // Chromium browser top-level: remember so future
                // focus changes can re-prime its compositor surface
                // (see `maybe_resync_chromium_compositor` and the
                // `apply_layout` post-commit hook). Membership is
                // sticky for the window's lifetime -- a single
                // observation is enough to assume the JS Fullscreen
                // API request will persist across focus toggles.
                // Other top-levels (non-Chromium covers, custom
                // shells doing their own fullscreen) are skipped:
                // they don't exhibit Chromium's
                // `background_fullscreen_hack_` surface-stuck-at-
                // monitor-bounds behaviour the resync path is built
                // to repair.
                if(is_chromium_browser_top_level(window))
                {
                    const std::scoped_lock lock{placement_mutex};
                    const bool inserted =
                        chromium_external_fullscreen_observed.insert(id->value()).second;
                    if(inserted)
                    {
                        // This window now has a defendable cover and
                        // is by construction in visible_placements
                        // (checked above). Arm the defense timer so
                        // background re-asserts get snapped back
                        // within ~15 ms even if the LOCATIONCHANGE
                        // event-driven path is delayed; the timer
                        // self-stops once no defendable visible
                        // targets remain.
                        arm_fullscreen_defense_timer();
                    }
                }
                auto& counter = consecutive_external_fullscreen_observations[id->value()];
                ++counter;
                yucca::logging::log("fs.snapback.covers", "id={} counter={}", id->value(), counter);
                if(counter >= external_fullscreen_acceptance_threshold)
                {
                    // Foreground gating: only accept the foreign
                    // process's monitor-cover state into the engine
                    // when the window is currently foreground. A
                    // background cover sequence is either (a) the
                    // user returning to a workspace whose Chromium
                    // browser keeps re-asserting JS fullscreen at
                    // ~1 Hz, or (b) Edge's `background_fullscreen_
                    // hack_` re-expanding during a focus change to
                    // a neighbour -- neither expresses user intent
                    // to fullscreen, so accepting would silently
                    // engine-fullscreen a window the user wants
                    // tiled and force them to re-focus the window
                    // to trigger Chromium's `OnActivateApp(WA_
                    // ACTIVE)` cleanup. Keep snapping back instead;
                    // the defense timer absorbs the cadence.
                    if(!is_foreground_managed_id(id->value()))
                    {
                        yucca::logging::log(
                            "fs.snapback.accept_gated_background",
                            "id={} counter={}",
                            id->value(),
                            counter
                        );
                        counter = 0;
                        // Fall through to snap_window_to_tile below.
                    }
                    else
                    {
                        yucca::logging::log("fs.snapback.accept", "id={}", id->value());
                        // Foreign process has resisted the snap-back too many
                        // times AND the window is foreground -- the user is
                        // actively driving the fullscreen state. Sync the
                        // engine to workspace-fullscreen so the next
                        // `$mod+f` toggles out cleanly instead of silently
                        // re-arming the fullscreen state.
                        result.accept_event = core::Event{core::WindowMaximizedChangedEvent{
                            .window = *id,
                            .maximized = true,
                        }};
                        counter = 0;
                        // Don't issue another snap-back this round: we have
                        // given up on the race, and a redundant SetWindowPos
                        // would just add to the flicker the user already
                        // sees.
                        return result;
                    }
                }
            }
            else
            {
                // The sticky block is active and the browser is
                // asserting monitor cover. Trace the observation and
                // fall through to the single snap-back below; do not
                // increment the acceptance counter (the user has
                // explicitly opted out of external fullscreen for
                // this window).
                yucca::logging::log("fs.snapback.covers_blocked", "id={}", id->value());
            }
        }
        else
        {
            consecutive_external_fullscreen_observations.erase(id->value());
        }

        if(allow_drift_correction(id->value()) && snap_window_to_tile(window, expected_rect))
        {
            result.snapped = true;
        }
        return result;
    }

    /// Issues a `SetWindowPos` that re-places `window` at
    /// `expected_rect` in screen coordinates, compensating for the
    /// DWM extended-frame margin the same way
    /// `prepare_visible_placement` does (so visible bounds land on
    /// the tile, not the drop-shadow). Decides between synchronous
    /// and asynchronous SetWindowPos based on whether the target
    /// thread responds to a 50 ms `SendMessageTimeout` ping:
    ///
    ///   - Responsive: synchronous `SetWindowPos` (no
    ///     `SWP_ASYNCWINDOWPOS`). The call blocks until the target
    ///     thread has dispatched WM_WINDOWPOSCHANGING /
    ///     WM_WINDOWPOSCHANGED, which means our move is committed
    ///     BEFORE any reassertion the target had queued behind
    ///     ours. This is what lets Yucca win the SetWindowPos race
    ///     against Chromium's renderer-driven fullscreen
    ///     reassertion loop.
    ///   - Hung: asynchronous fallback so the WinEvent worker
    ///     thread is never stuck on a wedged browser.
    ///
    /// Returns `true` iff `SetWindowPos` was issued (false on
    /// degenerate width / height — usually a transient window-
    /// destruction race).
    [[nodiscard]] static bool snap_window_to_tile(HWND window, const core::Rect& expected_rect)
    {
        RECT target = rect_to_win32(expected_rect);
        RECT raw_window{};
        if(GetWindowRect(window, &raw_window) != FALSE)
        {
            if(const auto frame = extended_frame_bounds(window))
            {
                target.left -= frame->left - raw_window.left;
                target.top -= frame->top - raw_window.top;
                target.right += raw_window.right - frame->right;
                target.bottom += raw_window.bottom - frame->bottom;
            }
        }
        const int width = target.right - target.left;
        const int height = target.bottom - target.top;
        if(width <= 0 || height <= 0)
        {
            return false;
        }
        // SWP_NOSENDCHANGING suppresses delivery of WM_WINDOWPOSCHANGING
        // to the target. Chromium's top-level fullscreen window proc
        // intercepts that message and rewrites the WINDOWPOS rect back
        // to monitor bounds while its FullscreenController state is
        // active; without this flag our snap is silently overwritten
        // by the target itself before the commit. The regular layout
        // path (`layout_window_position_flags`) already uses
        // SWP_NOSENDCHANGING for the same reason -- this defense path
        // must not be strictly weaker than the normal apply path.
        //
        // For Chromium browser top-levels specifically, suppressing
        // WM_WINDOWPOSCHANGING also skips Chromium's internal
        // `sent_window_size_changing_` bookkeeping, which gates the
        // renderer's viewport recompute against the
        // `background_fullscreen_hack_` branch. When the page is in
        // JS fullscreen and Chromium is unfocused, that gate triggers
        // and the video element keeps painting at the cached monitor-
        // bounds size while the HWND is at tile bounds (visible as a
        // distorted / off-size video). We pre-inject
        // WM_WINDOWPOSCHANGING via `prime_chromium_size_propagation`
        // so Chromium sets the flag before our suppressed snap, and
        // the WM_WINDOWPOSCHANGED that Windows still delivers passes
        // through the gate cleanly.
        UINT flags = SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING;
        const bool responsive = window_thread_is_responsive(window);
        if(!responsive)
        {
            flags |= SWP_ASYNCWINDOWPOS;
        }
        const bool chromium = responsive && is_chromium_browser_top_level(window);
        if(chromium)
        {
            prime_chromium_size_propagation(window, target);
        }
        const BOOL swp_ok =
            SetWindowPos(window, nullptr, target.left, target.top, width, height, flags);
        {
            // Diagnostic: log expected vs actual-before-snap, IsZoomed,
            // and whether we took the sync or async path. Lets the next
            // reproduction classify the failure mode (placement primitive
            // race vs cache stale vs wrong target rect vs visual-only).
            RECT after{};
            const BOOL got_after = GetWindowRect(window, &after);
            yucca::logging::log(
                "fs.snap.swp",
                "expected=[{},{} {}x{}] actual_pre=[{},{} {}x{}] "
                "actual_post=[{},{} {}x{}] zoomed={} responsive={} "
                "chromium={} swp_ok={}",
                target.left,
                target.top,
                width,
                height,
                raw_window.left,
                raw_window.top,
                raw_window.right - raw_window.left,
                raw_window.bottom - raw_window.top,
                got_after != FALSE ? after.left : -1L,
                got_after != FALSE ? after.top : -1L,
                got_after != FALSE ? after.right - after.left : -1L,
                got_after != FALSE ? after.bottom - after.top : -1L,
                IsZoomed(window) != FALSE ? 1 : 0,
                responsive ? 1 : 0,
                chromium ? 1 : 0,
                swp_ok != FALSE ? 1 : 0
            );
        }
        return true;
    }

    /// Re-positions the focus-border overlay strips around the
    /// supplied window's actual on-screen rect, IF it is the window
    /// the overlay was last drawn around. Called from the
    /// `LOCATIONCHANGE` hook after every location event for a managed
    /// window so the strips track the window through any drift the
    /// snap-back path could not prevent. Canonical scenario:
    ///
    /// 1. Yucca tiles Edge at a half-screen rect; `apply_layout`
    ///    draws the focus overlay strips around that tile.
    /// 2. User double-clicks YouTube; Edge's renderer wins the race
    ///    against the synchronous snap-back and successfully resizes
    ///    its HWND to monitor bounds while committing to a
    ///    fullscreen-pixel video layout.
    /// 3. Without this hook, the overlay strips stay pinned at the
    ///    old tile rect inside Edge's now-fullscreen window, painting
    ///    Catppuccin-Yellow rectangles in the middle of the video.
    /// 4. This method observes the LOCATIONCHANGE and moves the
    ///    strips to the actual rect so they outline the fullscreen
    ///    window's true extent instead.
    ///
    /// When the window eventually shrinks back to its tile (next user-
    /// driven layout apply, or the user exits HTML5 fullscreen),
    /// `apply_layout` repaints the overlay at the tile rect via its
    /// normal path and the focus indicator is fully restored.
    void refresh_focus_border_if_focused(HWND native)
    {
        if(!focus_border_state.window)
        {
            return;
        }
        const auto id = windows.known_id_for(native);
        if(!id || *id != *focus_border_state.window)
        {
            return;
        }
        const auto actual = visible_frame_rect(native);
        if(!actual)
        {
            return;
        }
        focus_border.show(*actual, focus_border_state.width);
    }

    [[nodiscard]] std::optional<core::Event> native_workspace_event()
    {
        const auto workspace = virtual_desktops.workspace_for_current_desktop();
        if(!workspace || workspace->empty())
        {
            return std::nullopt;
        }
        if(pending_native_workspace_confirmation)
        {
            if(*workspace == *pending_native_workspace_confirmation)
            {
                last_observed_native_workspace = *workspace;
                pending_native_workspace_confirmation.reset();
                yucca::logging::log("bk.native_ws.pending_confirm_match", "ws={}", *workspace);
                return std::nullopt;
            }
            if(SteadyClock::now() < pending_native_workspace_confirmation_until)
            {
                return std::nullopt;
            }
            last_observed_native_workspace = *pending_native_workspace_confirmation;
            pending_native_workspace_confirmation.reset();
        }
        if(last_observed_native_workspace && *last_observed_native_workspace == *workspace)
        {
            return std::nullopt;
        }
        const std::string previous = last_observed_native_workspace.value_or("<none>");
        last_observed_native_workspace = *workspace;
        virtual_desktops.note_native_workspace_event();
        yucca::logging::log("bk.native_ws.emit", "from={} to={}", previous, *workspace);
        return core::Event{core::WorkspaceActivatedEvent{.name = *workspace}};
    }

    [[nodiscard]] std::optional<core::Event> native_maximize_event(HWND window)
    {
        const auto id = windows.known_id_for(window);
        if(!id)
        {
            return std::nullopt;
        }
        const bool zoomed = IsZoomed(window) != FALSE;
        const auto entry = last_zoomed_state.find(id->value());
        const bool previously_zoomed = entry != last_zoomed_state.end() && entry->second;
        if(zoomed == previously_zoomed)
        {
            return std::nullopt;
        }
        last_zoomed_state[id->value()] = zoomed;
        if(!zoomed)
        {
            // Restore transition: no event needed because layout already
            // reflects the tiled state. The runtime would just re-apply
            // the same placements.
            yucca::logging::log("fs.native_maximize.restore", "id={}", id->value());
            return std::nullopt;
        }
        yucca::logging::log("fs.native_maximize.zoom", "id={}", id->value());
        return core::Event{core::WindowMaximizedChangedEvent{
            .window = *id,
            .maximized = true,
        }};
    }

    [[nodiscard]] std::optional<core::Event> note_move_size_event(HWND window, DWORD event)
    {
        const auto id = windows.known_id_for(window);
        if(!id)
        {
            return std::nullopt;
        }
        const std::scoped_lock lock{placement_mutex};
        if(event == EVENT_SYSTEM_MOVESIZESTART)
        {
            active_move_size_windows.insert_or_assign(
                window,
                visible_frame_rect(window).value_or(core::Rect{})
            );
            return std::nullopt;
        }

        const auto start = active_move_size_windows.find(window);
        const auto start_rectangle = start == active_move_size_windows.end()
                                       ? std::optional<core::Rect>{}
                                       : std::optional{start->second};
        active_move_size_windows.erase(window);
        const auto forget_native_drift = [&]()
        {
            applied_placements.erase(id->value());
            visible_placements.erase(id->value());
        };
        if(IsZoomed(window) != FALSE)
        {
            forget_native_drift();
            return core::Event{core::WindowMaximizedChangedEvent{
                .window = *id,
                .maximized = true,
            }};
        }
        const auto final_rectangle = visible_frame_rect(window);
        if(!start_rectangle || !start_rectangle->is_valid() || !final_rectangle
           || !final_rectangle->is_valid())
        {
            forget_native_drift();
            return core::Event{core::LayoutReapplyRequestedEvent{}};
        }

        constexpr std::int64_t drag_threshold = 24;
        const auto center_delta =
            absolute_difference(rect_center_x(*start_rectangle), rect_center_x(*final_rectangle))
            + absolute_difference(rect_center_y(*start_rectangle), rect_center_y(*final_rectangle));
        const auto size_delta =
            absolute_difference(start_rectangle->width(), final_rectangle->width())
            + absolute_difference(start_rectangle->height(), final_rectangle->height());
        if(size_delta > 0 && size_delta >= center_delta)
        {
            forget_native_drift();
            return core::Event{core::WindowResizeCompletedEvent{
                .window = *id,
                .rectangle = *final_rectangle,
            }};
        }
        if(center_delta >= drag_threshold && center_delta >= size_delta)
        {
            forget_native_drift();
            return core::Event{core::WindowDragCompletedEvent{
                .window = *id,
                .rectangle = *final_rectangle,
                .cursor = cursor_position(),
            }};
        }
        forget_native_drift();
        return core::Event{core::LayoutReapplyRequestedEvent{}};
    }

    [[nodiscard]] std::optional<core::WindowId> id_for_window(HWND window)
    {
        if(is_backend_window(window))
        {
            return std::nullopt;
        }

        const std::array<HWND, 3> candidates{
            window,
            GetAncestor(window, GA_ROOT),
            GetAncestor(window, GA_ROOTOWNER),
        };
        // NOLINTNEXTLINE(misc-misplaced-const) -- top-level const on opaque HWND pointer
        for(const HWND candidate : candidates)
        {
            if(candidate == nullptr || is_backend_window(candidate))
            {
                continue;
            }
            if(const auto id = windows.known_id_for(candidate))
            {
                return id;
            }
        }

        // NOLINTNEXTLINE(misc-misplaced-const) -- top-level const on opaque HWND pointer
        for(const HWND candidate : candidates)
        {
            if(candidate == nullptr || is_backend_window(candidate))
            {
                continue;
            }
            const NativeWindow native{candidate};
            auto facts = native.facts();
            if(!facts || !native.exists())
            {
                continue;
            }
            const auto decision = core::classify_window(*facts);
            if(decision.disposition == core::WindowDisposition::managed_tiled
               || decision.disposition == core::WindowDisposition::managed_floating)
            {
                return windows.id_for(native, facts->class_name);
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] std::optional<core::WindowId> foreground_window_id()
    {
        return id_for_window(GetForegroundWindow());
    }

    bool enqueue(core::Event event) noexcept
    {
        try
        {
            const bool is_reconcile = std::holds_alternative<core::ReconcileRequestedEvent>(event);
            const std::string_view event_name = event_type_name(event);
            const bool pushed = event_queue.try_push(std::move(event));
            if(pushed)
            {
                // Wake the message pump so `poll_events` returns promptly
                // with the freshly-pushed event. WinEvent callbacks
                // (`EVENT_SYSTEM_FOREGROUND`, minimize/destroy) run inside
                // `GetMessage` but do NOT cause it to return on their own;
                // without an explicit wake, enqueued events sit in the
                // queue until the OS happens to post a real window message
                // (hotkey, timer, mouse, ...) to unblock the pump. That
                // shows up as the daemon "queueing events and processing
                // them in random bursts". Posting WM_NULL turns every
                // enqueue into a self-contained wake.
                yucca::logging::log("pump.enqueue", "type={}", event_name);
                wake_message_loop();
            }
            else if(is_reconcile)
            {
                // Coalesced — a reconcile is already in flight, no wake needed.
                // EVENT_OBJECT_CREATE alone can fire >10 Hz on a busy desktop;
                // this branch is the hot path while a browser, IDE, or chat
                // client churns popups, so the trace is deliberately omitted
                // to avoid drowning the focus log.
            }
            else
            {
                yucca::logging::log("pump.enqueue", "queue_full=1 type={}", event_name);
            }
            return pushed;
        }
        catch(...)
        {
            // Allocation failure in the trace string or queue must not
            // unwind across the Win32 callback that ultimately calls
            // enqueue(). Drop the event so the WM stays alive; the next
            // reconcile will rediscover any windows we missed.
            yucca::logging::log("pump.enqueue", "enqueue_failed_throw");
            return false;
        }
    }

    void wake_message_loop() const noexcept
    {
        try
        {
            // NOLINTNEXTLINE(misc-misplaced-const) -- top-level const on opaque HWND pointer
            const HWND window = message_window.native_handle();
            if(window != nullptr)
            {
                const BOOL posted = PostMessageW(window, WM_NULL, 0, 0);
                if(posted == FALSE)
                {
                    yucca::logging::log("pump.wake", "PostMessageW_failed={}", GetLastError());
                }
            }
        }
        catch(...) // NOLINT(bugprone-empty-catch)
        {
            // wake_message_loop must never throw across the Win32
            // callback boundary; allocation failure in the diagnostic
            // string is the only realistic source and is non-fatal.
        }
    }

    void enqueue_discovered_window(HWND window) noexcept
    {
        try
        {
            if(window == nullptr || is_backend_window(window)
               || GetAncestor(window, GA_ROOT) != window)
            {
                return;
            }
            const NativeWindow native{window};
            auto facts = native.facts();
            if(!facts || !native.exists())
            {
                return;
            }
            auto id = windows.known_id_for(window);
            const auto decision = core::classify_window(*facts);
            if(!id && decision.disposition == core::WindowDisposition::ignored)
            {
                return;
            }
            if(!id)
            {
                id = windows.id_for(native, facts->class_name);
            }
            if(!id)
            {
                return;
            }
            static_cast<void>(enqueue(
                core::WindowDiscoveredEvent{
                    .window = *id,
                    .facts = std::move(*facts),
                    .workspace_hint = std::nullopt,
                }
            ));
        }
        catch(const std::exception& exception)
        {
            yucca::logging::log(
                "hook.discover",
                "failed hwnd={} reason={}",
                static_cast<const void*>(window),
                exception.what()
            );
        }
        catch(...)
        {
            yucca::logging::log(
                "hook.discover",
                "failed hwnd={}",
                static_cast<const void*>(window)
            );
        }
    }

    /// Schedules a brief follow-up campaign of `FlashWindowEx(STOP)`
    /// calls for `window`. Called immediately after a successful
    /// cross-desktop move so the asynchronous "wants attention" flash
    /// the Windows shell queues for relocated windows is cancelled
    /// even when the immediate one-shot suppression inside
    /// `move_window_to_desktop` lost the race against the shell.
    ///
    /// The deadline is refreshed on each call so a window that gets
    /// re-moved (e.g., user toggles workspaces rapidly) keeps full
    /// supervision rather than expiring mid-burst. The timer is
    /// started lazily and torn down by `pump_pending_flash_stops` when
    /// the map drains, so the cost is zero when no cross-desktop
    /// activity is happening.
    ///
    /// Not marked `noexcept`: the deferred-stop map inserts allocate;
    /// `std::bad_alloc` is treated as a fatal condition consistent
    /// with the rest of the backend.
    void schedule_deferred_flash_stop(HWND window)
    {
        if(window == nullptr)
        {
            return;
        }
        const auto deadline = SteadyClock::now() + std::chrono::milliseconds(flash_supervision_ms);
        pending_flash_stops[window] = deadline;
        if(!flash_pump_timer_active && message_window.native_handle() != nullptr)
        {
            if(SetTimer(
                   message_window.native_handle(),
                   flash_pump_timer_id,
                   flash_pump_interval_ms,
                   nullptr
               )
               != 0)
            {
                flash_pump_timer_active = true;
            }
        }
    }

    /// Invoked by `WM_TIMER` once per `flash_pump_interval_ms` while
    /// at least one supervised window remains. Issues `FLASHW_STOP` to
    /// every entry, drops entries whose handle no longer refers to a
    /// valid window (e.g., the user closed the window while it was
    /// under supervision), drops entries past their deadline, and
    /// stops the timer when the map empties.
    void pump_pending_flash_stops() noexcept
    {
        const auto now = SteadyClock::now();
        for(auto it = pending_flash_stops.begin(); it != pending_flash_stops.end();)
        {
            if(IsWindow(it->first) == FALSE)
            {
                it = pending_flash_stops.erase(it);
                continue;
            }
            FLASHWINFO flash{};
            flash.cbSize = sizeof(flash);
            flash.hwnd = it->first;
            flash.dwFlags = FLASHW_STOP;
            flash.uCount = 0;
            flash.dwTimeout = 0;
            static_cast<void>(FlashWindowEx(&flash));
            if(it->second <= now)
            {
                it = pending_flash_stops.erase(it);
            }
            else
            {
                ++it;
            }
        }
        if(pending_flash_stops.empty() && flash_pump_timer_active
           && message_window.native_handle() != nullptr)
        {
            static_cast<void>(KillTimer(message_window.native_handle(), flash_pump_timer_id));
            flash_pump_timer_active = false;
        }
    }

    /// Registers the `WM_TIMER` that drives `pump_fullscreen_defense`,
    /// if it isn't already armed. Called from `remember_placement`
    /// (actor thread) the moment a window is added to
    /// `external_fullscreen_acceptance_blocked`, so the defense loop
    /// starts as soon as the sticky block is in force. Idempotent --
    /// a redundant call short-circuits via `fullscreen_defense_timer_active`.
    void arm_fullscreen_defense_timer()
    {
        if(fullscreen_defense_timer_active || message_window.native_handle() == nullptr)
        {
            return;
        }
        if(SetTimer(
               message_window.native_handle(),
               fullscreen_defense_timer_id,
               fullscreen_defense_interval_ms,
               nullptr
           )
           != 0)
        {
            fullscreen_defense_timer_active = true;
        }
    }

    /// Arms (or retargets) the Chromium foreground compositor pump on
    /// `target_id`. Idempotent for an already-armed pump on the same
    /// id; if the pump is armed on a different id, the target is
    /// retargeted without a `KillTimer`/`SetTimer` round-trip. Callers
    /// are responsible for verifying that `target_id` is currently
    /// foreground AND in both `chromium_external_fullscreen_observed`
    /// and `external_fullscreen_acceptance_blocked` -- the pump tick
    /// re-validates each tick, but arming for a non-qualifying id
    /// wastes a single tick before self-disarm.
    ///
    /// Acquires `chromium_foreground_pump_mutex` to serialise the
    /// flag flip with concurrent disarms; the `target` atomic is
    /// stored OUTSIDE the lock so the pump tick can read it lock-free.
    void arm_chromium_foreground_pump(std::uint64_t target_id) noexcept
    {
        try
        {
            chromium_foreground_pump_target.store(target_id, std::memory_order_release);
            const std::scoped_lock lock{chromium_foreground_pump_mutex};
            if(chromium_foreground_pump_active || message_window.native_handle() == nullptr)
            {
                return;
            }
            if(SetTimer(
                   message_window.native_handle(),
                   chromium_foreground_pump_timer_id,
                   chromium_foreground_pump_interval_ms,
                   nullptr
               )
               != 0)
            {
                chromium_foreground_pump_active = true;
                yucca::logging::log("fs.fgpump.arm", "id={}", target_id);
            }
        }
        catch(...) // NOLINT(bugprone-empty-catch)
        {
            // Allocation failure in the trace string is non-fatal.
        }
    }

    /// Stops the Chromium foreground compositor pump. Idempotent; a
    /// no-op when the pump isn't armed. Clears the target id so any
    /// in-flight tick that races past the `KillTimer` self-disarms on
    /// its next validation check.
    void disarm_chromium_foreground_pump() noexcept
    {
        try
        {
            const auto previous =
                chromium_foreground_pump_target.exchange(0, std::memory_order_acq_rel);
            const std::scoped_lock lock{chromium_foreground_pump_mutex};
            if(!chromium_foreground_pump_active || message_window.native_handle() == nullptr)
            {
                return;
            }
            static_cast<void>(
                KillTimer(message_window.native_handle(), chromium_foreground_pump_timer_id)
            );
            chromium_foreground_pump_active = false;
            if(previous != 0)
            {
                yucca::logging::log("fs.fgpump.disarm", "id={}", previous);
            }
        }
        catch(...) // NOLINT(bugprone-empty-catch)
        {
            // Allocation failure in the trace string is non-fatal.
        }
    }

    /// Re-evaluates whether the Chromium foreground compositor pump
    /// should be armed for `id`. Arms when `id` is the current
    /// foreground AND is in both `chromium_external_fullscreen_observed`
    /// AND `external_fullscreen_acceptance_blocked`; disarms when
    /// `id` is the currently pumped target but no longer qualifies.
    /// Foreground transitions across windows are handled by the
    /// `EVENT_SYSTEM_FOREGROUND` hook directly; this helper covers
    /// the in-place transitions caused by `remember_placement`
    /// changing the blocked-set membership of a window that is
    /// already foreground (e.g., engine-fullscreen toggle on the
    /// focused browser).
    void reevaluate_chromium_foreground_pump_for_id(std::uint64_t id) noexcept
    {
        try
        {
            bool qualifies = false;
            {
                const std::scoped_lock lock{placement_mutex};
                qualifies = chromium_external_fullscreen_observed.contains(id)
                         && external_fullscreen_acceptance_blocked.contains(id);
            }
            if(qualifies)
            {
                if(is_foreground_managed_id(id))
                {
                    arm_chromium_foreground_pump(id);
                }
                return;
            }
            if(chromium_foreground_pump_target.load(std::memory_order_acquire) == id)
            {
                disarm_chromium_foreground_pump();
            }
        }
        catch(...) // NOLINT(bugprone-empty-catch)
        {
            // Snapshot failed; skip and let the next foreground event
            // re-trigger evaluation.
        }
    }

    /// Invoked by `WM_TIMER` once per `chromium_foreground_pump_interval_ms`
    /// while the pump is armed. Re-validates the target id (still
    /// foreground, still chromium-observed, still blocked) and force-
    /// resyncs the renderer-side compositor surface to the engine's
    /// tile bounds. Self-disarms when the target no longer qualifies
    /// so a single tick of slop is the worst-case waste after a
    /// foreground change the hook hasn't yet processed.
    ///
    /// Delegates the geometry compensation and the actual resync to
    /// `maybe_resync_chromium_compositor`, which centralises the
    /// extended-frame compensation, the chromium-observed gate, the
    /// `IsWindow`/`IsIconic`/`active_move_size_windows` checks, and
    /// the dedupe map so the pump never double-resyncs against a
    /// recent foreground-hook or focus-window-driven resync. The
    /// dedupe window is set to half the pump interval so back-to-back
    /// ticks always resync (otherwise the pump would never see its
    /// own work land) but a fresh tick within ~50 ms of an external
    /// resync is collapsed.
    ///
    /// Skips work entirely while `apply_layout` is in progress on the
    /// actor thread: pushing to the stale `visible_placements` rect
    /// would race against the engine's in-flight SetWindowPos
    /// transitions and could undo an engine-fullscreen pivot.
    void pump_chromium_foreground() noexcept
    {
        try
        {
            if(apply_layout_in_progress.load(std::memory_order_acquire))
            {
                return;
            }
            const auto id = chromium_foreground_pump_target.load(std::memory_order_acquire);
            if(id == 0)
            {
                disarm_chromium_foreground_pump();
                return;
            }
            if(!is_foreground_managed_id(id))
            {
                disarm_chromium_foreground_pump();
                return;
            }
            bool still_blocked = false;
            {
                const std::scoped_lock lock{placement_mutex};
                still_blocked = chromium_external_fullscreen_observed.contains(id)
                             && external_fullscreen_acceptance_blocked.contains(id);
            }
            if(!still_blocked)
            {
                disarm_chromium_foreground_pump();
                return;
            }
            static_cast<void>(maybe_resync_chromium_compositor(
                id,
                std::chrono::milliseconds{chromium_foreground_pump_interval_ms / 2}
            ));
        }
        catch(...) // NOLINT(bugprone-empty-catch)
        {
            // Snapshot or resync failure. Tick is best-effort; the
            // next WM_TIMER will retry.
        }
    }

    /// Reports whether the current foreground HWND, walked up
    /// `GA_ROOT` / `GA_ROOTOWNER` the way `id_for_window` does (so
    /// Edge child HWNDs map to the managed root), resolves to a
    /// managed window with id `expected_id`. Used by both the
    /// snap-back acceptance gate and the defense-timer background
    /// filter so they agree about what "foreground" means for a
    /// browser top-level.
    [[nodiscard]] bool is_foreground_managed_id(std::uint64_t expected_id)
    {
        if(const auto id = foreground_window_id())
        {
            return id->value() == expected_id;
        }
        return false;
    }

    /// Invoked by `WM_TIMER` once per `fullscreen_defense_interval_ms`
    /// while the timer is armed. For each window in
    /// `external_fullscreen_acceptance_blocked` -- and each Chromium
    /// browser top-level in `chromium_external_fullscreen_observed`
    /// that is NOT currently foreground -- compares the actual HWND
    /// rect against the engine's expected placement and force-snaps
    /// any window that has GROWN past expected (the external-
    /// fullscreen pattern Chromium re-asserts at ~1 Hz while the
    /// browser is unfocused). Shrinks and pure moves are left alone
    /// so the normal layout queue handles them with full diff logic.
    ///
    /// The blocked set always participates ("the user explicitly
    /// opted out of external fullscreen for this window"). The
    /// Chromium-observed set participates ONLY when the window is
    /// not foreground: a foreground browser that just expanded is
    /// a legitimate fullscreen attempt (F11, page request) which
    /// must be left alone so the `LOCATIONCHANGE` acceptance counter
    /// in `try_snap_back_after_location_change` can recognise it.
    /// Snapping foreground fullscreen attempts would silently undo
    /// the user's intent.
    ///
    /// The poll is intentionally fast: a `LOCATIONCHANGE` reaches
    /// the hook thread ~4 ms after Chromium's expand, so a foreign-
    /// process reassert that lands BETWEEN two `LOCATIONCHANGE`
    /// events (Chromium suppressed the event, the WinEvent worker
    /// thread was briefly blocked, etc.) would otherwise paint
    /// until the next event arrived. Polling at ~8 ms cadence
    /// (`WM_TIMER`'s effective resolution caps around 15 ms)
    /// guarantees we observe any drift within roughly one compositor
    /// frame and commit our snap-back before DWM composites the
    /// next.
    ///
    /// Most ticks observe no drift and cost only one `GetWindowRect`
    /// per defendable window. Only an observed drift triggers
    /// `snap_window_to_tile`, which in turn does the
    /// `prime_chromium_size_propagation` round-trip; so the
    /// `SendMessageTimeout` amortizes to roughly the foreign-process
    /// reassert cadence (~1 Hz) rather than the polling cadence.
    ///
    /// Self-stop is keyed on whether the snapshot produced any
    /// defendable visible targets (not raw set non-emptiness): the
    /// Chromium-observed set is sticky for window lifetime, so
    /// without that gate the timer would run forever for any
    /// Chromium browser that ever HTML5-fullscreened, even after
    /// the window's workspace was hidden.
    void pump_fullscreen_defense() noexcept
    {
        try
        {
            struct DefenseTarget final
            {
                HWND hwnd;
                std::uint64_t id;
                core::Rect expected;
            };
            std::vector<DefenseTarget> targets;
            try
            {
                const std::scoped_lock lock{placement_mutex};
                const auto consider = [&](std::uint64_t id,
                                          bool require_background) -> std::optional<DefenseTarget>
                {
                    const auto expected_it = visible_placements.find(id);
                    if(expected_it == visible_placements.end())
                    {
                        return std::nullopt;
                    }
                    const auto native = windows.resolve(core::WindowId{id});
                    if(!native)
                    {
                        return std::nullopt;
                    }
                    // NOLINTNEXTLINE(misc-misplaced-const) -- opaque HWND
                    const HWND hwnd = native->native_handle();
                    if(hwnd == nullptr || active_move_size_windows.contains(hwnd))
                    {
                        return std::nullopt;
                    }
                    if(require_background && is_foreground_managed_id(id))
                    {
                        return std::nullopt;
                    }
                    return DefenseTarget{.hwnd = hwnd, .id = id, .expected = expected_it->second};
                };
                targets.reserve(
                    external_fullscreen_acceptance_blocked.size()
                    + chromium_external_fullscreen_observed.size()
                );
                for(const auto id : external_fullscreen_acceptance_blocked)
                {
                    if(auto target = consider(id, false))
                    {
                        targets.push_back(*std::move(target));
                    }
                }
                for(const auto id : chromium_external_fullscreen_observed)
                {
                    // Skip ids already covered by the blocked sweep so a
                    // single window in both sets isn't snapped twice per
                    // tick.
                    if(external_fullscreen_acceptance_blocked.contains(id))
                    {
                        continue;
                    }
                    if(auto target = consider(id, true))
                    {
                        targets.push_back(*std::move(target));
                    }
                }
            }
            catch(...)
            {
                // Snapshot failed (allocation, mutex). Skip this tick;
                // next tick will retry. Cheaper than letting the
                // exception propagate out of a WM_TIMER handler.
                return;
            }
            for(const auto& target : targets)
            {
                if(IsWindow(target.hwnd) == FALSE)
                {
                    continue;
                }
                const auto current = visible_frame_rect(target.hwnd);
                if(!current || *current == target.expected)
                {
                    continue;
                }
                // Only force-snap on GROW (the external-fullscreen
                // signature). Match the gating used by
                // try_snap_back_after_location_change so the defense
                // path never disagrees with the event-driven path about
                // when a drift is actionable.
                if(current->width() <= target.expected.width()
                   && current->height() <= target.expected.height())
                {
                    continue;
                }
                yucca::logging::log(
                    "fs.defense.drift",
                    "id={} current=[{},{} {}x{}] expected=[{},{} {}x{}]",
                    target.id,
                    current->x(),
                    current->y(),
                    current->width(),
                    current->height(),
                    target.expected.x(),
                    target.expected.y(),
                    target.expected.width(),
                    target.expected.height()
                );
                static_cast<void>(snap_window_to_tile(target.hwnd, target.expected));
            }
            // Self-stop when the snapshot found zero defendable visible
            // targets. Re-arm happens in `arm_fullscreen_defense_timer`
            // (called from `remember_placement` for blocked-set inserts
            // and from `try_snap_back_after_location_change` for new
            // chromium-observed inserts) so a workspace that re-tiles a
            // previously-observed window restarts the timer.
            if(targets.empty() && fullscreen_defense_timer_active
               && message_window.native_handle() != nullptr)
            {
                static_cast<void>(
                    KillTimer(message_window.native_handle(), fullscreen_defense_timer_id)
                );
                fullscreen_defense_timer_active = false;
            }
        }
        catch(...) // NOLINT(bugprone-empty-catch)
        {
            // Allocation in the diagnostic strings must not unwind out
            // of WM_TIMER. Next tick will retry.
        }
    }

    /// The DWM-cloak workaround that previously lived here (cloaking
    /// the outgoing Chromium browser before `SetForegroundWindow`,
    /// safety pump, suspend/resume sweep) failed on Edge top-levels
    /// running in AppContainer: `DwmSetWindowAttribute(...DWMWA_CLOAK)`
    /// returned `E_ACCESSDENIED` (`hr=0x80070005`) for those windows,
    /// so the cloak never armed and the path only added DWM round
    /// trips while never hiding any flicker. The path was removed in
    /// favour of `force_chromium_compositor_resync` below, which
    /// attacks the root cause (a renderer compositor surface stuck at
    /// monitor bounds when Chromium's `background_fullscreen_hack_`
    /// arms on `WM_KILLFOCUS` while a JS-fullscreen video element is
    /// held) instead of trying to win the DWM frame race against
    /// Chromium's expansion.

    /// Forces Chromium to re-sync its renderer compositor surface to
    /// `target` for `window`. Used to repair the
    /// "video renders for monitor-sized surface, HWND clips to tile,
    /// user sees only a slice" artifact that arises when Chromium's
    /// `background_fullscreen_hack_` arms (on `WM_KILLFOCUS` while
    /// the page holds a JS Fullscreen API request) and the HWND
    /// stays at tile bounds while the renderer commits to a monitor-
    /// sized output surface.
    ///
    /// Mechanism mirrors the snap-back path inside
    /// `snap_window_to_tile`: pre-send `WM_WINDOWPOSCHANGING` so
    /// Chromium's `HWNDMessageHandler` sets its
    /// `sent_window_size_changing_` flag (which gates the
    /// `ClientAreaSizeChanged` path the renderer reads its viewport
    /// from while the hack is active), then issue a synchronous
    /// `SetWindowPos` with `SWP_NOSENDCHANGING` so Chromium can't
    /// rewrite our tile bounds back to monitor bounds and the
    /// `WM_WINDOWPOSCHANGED` Windows still delivers carries the
    /// tile size into the renderer.
    ///
    /// Refuses on non-Chromium top-levels, hung threads, and
    /// degenerate target rects (transient destruction race). The
    /// caller is responsible for membership in
    /// `chromium_external_fullscreen_observed`, dedupe, and
    /// `IsWindow` / `IsIconic` / `active_move_size_windows` gates --
    /// see `maybe_resync_chromium_compositor` for the canonical
    /// orchestration.
    static bool force_chromium_compositor_resync(HWND window, const RECT& target) noexcept
    {
        try
        {
            if(window == nullptr)
            {
                return false;
            }
            const int width = target.right - target.left;
            const int height = target.bottom - target.top;
            if(width <= 0 || height <= 0)
            {
                return false;
            }
            if(!window_thread_is_responsive(window))
            {
                yucca::logging::log(
                    "fs.reprime.skip",
                    "reason=hung hwnd={}",
                    static_cast<const void*>(window)
                );
                return false;
            }
            if(!is_chromium_browser_top_level(window))
            {
                return false;
            }
            prime_chromium_size_propagation(window, target);
            constexpr UINT flags =
                SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING;
            const BOOL swp_ok =
                SetWindowPos(window, nullptr, target.left, target.top, width, height, flags);
            yucca::logging::log(
                "fs.reprime.swp",
                "hwnd={} target=[{},{} {}x{}] swp_ok={}",
                static_cast<const void*>(window),
                target.left,
                target.top,
                width,
                height,
                swp_ok != FALSE ? 1 : 0
            );
            return swp_ok != FALSE;
        }
        catch(...)
        {
            // Diagnostic string allocation must not unwind across the
            // Win32 boundary.
            return false;
        }
    }

    /// High-level orchestration around `force_chromium_compositor_resync`:
    /// snapshots HWND + visible placement + dedupe state under
    /// `placement_mutex`, releases the lock before any Win32 round
    /// trips (`extended_frame_bounds`, `SendMessageTimeoutW`,
    /// `SetWindowPos`), and resyncs only when the window is
    /// (a) in `chromium_external_fullscreen_observed`, (b) has a
    /// current visible placement, (c) not iconic, (d) not in an
    /// active move/size drag, and (e) has not been resynced within
    /// `dedupe_window`.
    ///
    /// `dedupe_window` lets the two callsites
    /// (`Win32Backend::focus_window` + the
    /// `EVENT_SYSTEM_FOREGROUND` hook) collapse the two events a
    /// single user-initiated focus transition produces into a single
    /// resync; ~100 ms is enough to merge those without dropping an
    /// independent focus change made a heartbeat later.
    bool maybe_resync_chromium_compositor(std::uint64_t id, std::chrono::milliseconds dedupe_window)
    {
        core::Rect visible_rect;
        const auto now = SteadyClock::now();
        try
        {
            const std::scoped_lock lock{placement_mutex};
            if(!chromium_external_fullscreen_observed.contains(id))
            {
                return false;
            }
            const auto placement_it = visible_placements.find(id);
            if(placement_it == visible_placements.end())
            {
                return false;
            }
            if(const auto last_it = chromium_compositor_resync_dedupe.find(id);
               last_it != chromium_compositor_resync_dedupe.end()
               && now - last_it->second < dedupe_window)
            {
                return false;
            }
            visible_rect = placement_it->second;
            chromium_compositor_resync_dedupe[id] = now;
        }
        catch(...)
        {
            return false;
        }
        const auto native = windows.resolve(core::WindowId{id});
        if(!native)
        {
            return false;
        }
        // NOLINTNEXTLINE(misc-misplaced-const) -- opaque HWND
        const HWND hwnd = native->native_handle();
        if(hwnd == nullptr || IsWindow(hwnd) == FALSE || IsIconic(hwnd) != FALSE)
        {
            return false;
        }
        {
            const std::scoped_lock lock{placement_mutex};
            if(active_move_size_windows.contains(hwnd))
            {
                return false;
            }
        }
        // DWM extended-frame compensation runs outside the placement
        // lock for the same deadlock-avoidance reason `snap_window_to_tile`
        // uses: `DwmGetWindowAttribute` is an IPC round trip and must
        // not happen while we hold a backend mutex a hook thread can
        // also take.
        RECT target = rect_to_win32(visible_rect);
        RECT raw_window{};
        if(GetWindowRect(hwnd, &raw_window) != FALSE)
        {
            if(const auto frame = extended_frame_bounds(hwnd))
            {
                target.left -= frame->left - raw_window.left;
                target.top -= frame->top - raw_window.top;
                target.right += raw_window.right - frame->right;
                target.bottom += raw_window.bottom - frame->bottom;
            }
        }
        yucca::logging::log("fs.reprime.start", "id={}", id);
        return force_chromium_compositor_resync(hwnd, target);
    }

    static LRESULT CALLBACK
    window_proc(HWND window, UINT message, WPARAM word_param, LPARAM long_param)
    {
        // Win32 GWLP_USERDATA stores a user-supplied uintptr_t; the
        // cast back to our `Impl*` is mandatory and matches the
        // SetWindowLongPtrW call below.
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if(message == WM_NCCREATE)
        {
            // WM_NCCREATE delivers the CREATESTRUCTW pointer through
            // `long_param` per the Win32 ABI.
            // NOLINTNEXTLINE(performance-no-int-to-ptr)
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(long_param);
            self = static_cast<Impl*>(create->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if(self == nullptr)
        {
            return DefWindowProcW(window, message, word_param, long_param);
        }

        try
        {
            if(message == self->shell_message)
            {
                if(word_param == HSHELL_WINDOWCREATED || word_param == HSHELL_WINDOWREPLACED)
                {
                    // Shell-hook LPARAM carries the affected top-level HWND.
                    // NOLINTNEXTLINE(performance-no-int-to-ptr)
                    self->enqueue_discovered_window(reinterpret_cast<HWND>(long_param));
                }
                return 0;
            }
            if(message == WM_DESTROY)
            {
                static_cast<void>(self->enqueue(core::ExitRequestedEvent{}));
                PostQuitMessage(0);
                return 0;
            }
            if(message == WM_TIMER && word_param == flash_pump_timer_id)
            {
                self->pump_pending_flash_stops();
                return 0;
            }
            if(message == WM_TIMER && word_param == fullscreen_defense_timer_id)
            {
                self->pump_fullscreen_defense();
                return 0;
            }
            if(message == WM_TIMER && word_param == chromium_foreground_pump_timer_id)
            {
                self->pump_chromium_foreground();
                return 0;
            }
            if(message == WM_TIMER && word_param == window_audit_timer_id)
            {
                self->enforce_hidden_siblings_behind(
                    nullptr,
                    HiddenSiblingLowering::topmost_and_occluding
                );
                static_cast<void>(self->enqueue(core::ReconcileRequestedEvent{}));
                return 0;
            }
            if(message == WM_POWERBROADCAST)
            {
                // System resume can invalidate cached immersive-shell
                // COM interfaces (explorer.exe may restart during
                // sleep), can change the monitor configuration (laptop
                // docked/undocked), can change DPI, and can leave the
                // taskbar in a state we no longer mirror. On
                // PBT_APMRESUMEAUTOMATIC (which also covers
                // PBT_APMRESUMESUSPEND on most builds), drop the
                // virtual-desktop COM cache so it re-initializes on
                // next use, clear the deferred flash-stop queue (its
                // SetTimer may have been suspended into a stuck
                // state), and enqueue a reconcile so monitors are
                // re-enumerated and layout reapplied with the fresh
                // work area / DPI. Layout state itself, hotkeys,
                // WinEvent hooks, HWNDs, and chrome-strip bookkeeping
                // all survive sleep automatically -- those are
                // process RAM and kernel state.
                if(word_param == PBT_APMRESUMEAUTOMATIC || word_param == PBT_APMRESUMESUSPEND)
                {
                    self->virtual_desktops.note_system_resumed();
                    if(self->flash_pump_timer_active
                       && self->message_window.native_handle() != nullptr)
                    {
                        static_cast<void>(
                            KillTimer(self->message_window.native_handle(), flash_pump_timer_id)
                        );
                        self->flash_pump_timer_active = false;
                    }
                    self->pending_flash_stops.clear();
                    if(self->fullscreen_defense_timer_active
                       && self->message_window.native_handle() != nullptr)
                    {
                        static_cast<void>(KillTimer(
                            self->message_window.native_handle(),
                            fullscreen_defense_timer_id
                        ));
                        self->fullscreen_defense_timer_active = false;
                    }
                    self->disarm_chromium_foreground_pump();
                    static_cast<void>(self->enqueue(core::ReconcileRequestedEvent{}));
                }
                return TRUE;
            }
        }
        catch(const std::exception& exception)
        {
            OutputDebugStringA("Yucca window procedure failed: ");
            OutputDebugStringA(exception.what());
            OutputDebugStringA("\n");
        }
        catch(...)
        {
            OutputDebugStringA("Yucca window procedure failed\n");
        }
        return DefWindowProcW(window, message, word_param, long_param);
    }

    static void CALLBACK win_event_proc(
        HWINEVENTHOOK,
        DWORD event,
        HWND window,
        LONG object_id,
        LONG child_id,
        DWORD,
        DWORD
    )
    {
        try
        {
            const std::scoped_lock callback_lock{win_event_callback_mutex()};
            auto* self = active_instance().load(std::memory_order_acquire);
            if(self == nullptr || self->is_backend_window(window) || object_id != OBJID_WINDOW
               || child_id != CHILDID_SELF)
            {
                return;
            }

            if(event == EVENT_OBJECT_CREATE || event == EVENT_OBJECT_SHOW
               || event == EVENT_OBJECT_NAMECHANGE || event == EVENT_OBJECT_UNCLOAKED)
            {
                if(event == EVENT_OBJECT_SHOW)
                {
                    self->lower_if_hidden_sibling_occluding(window);
                }
                self->enqueue_discovered_window(window);
                return;
            }

            if(event == EVENT_SYSTEM_MOVESIZESTART || event == EVENT_SYSTEM_MOVESIZEEND)
            {
                if(auto next_event = self->note_move_size_event(window, event))
                {
                    static_cast<void>(self->enqueue(std::move(*next_event)));
                }
                return;
            }

            if(event == EVENT_OBJECT_LOCATIONCHANGE)
            {
                self->lower_if_hidden_sibling_occluding(window);
                // Refresh the focus-border overlay strips to match
                // the window's current on-screen rect BEFORE branching
                // on the maximize / snap-back paths. This is the
                // recovery path for any location event the
                // subsequent branches do not handle synchronously --
                // most importantly the maximize transition itself
                // (chrome maximize button, native zoom, HTML5
                // fullscreen browser races). Without this the
                // overlay would stay pinned at the previous tile and
                // paint Catppuccin-Yellow rectangles in the middle of
                // the now-fullscreen content for the ~10-50 ms
                // before the queued maximize event reaches
                // `apply_layout`.
                self->refresh_focus_border_if_focused(window);
                if(auto maximized = self->native_maximize_event(window))
                {
                    static_cast<void>(self->enqueue(std::move(*maximized)));
                    return;
                }
                // Synchronous snap-back fast path. When a managed
                // window grows past its expected placement (canonical
                // trigger: a browser entering HTML5 video fullscreen
                // via the JS Fullscreen API), issue SetWindowPos
                // synchronously from this hook callback so the foreign
                // process observes the tile-sized resize before its
                // renderer commits to a fullscreen-pixel layout. The
                // event-queue path below is still correct but its
                // ~10-50 ms latency is long enough for the browser
                // to commit, producing the "video stays zoomed inside
                // the tile" artifact even after Yucca later snaps
                // the HWND back.
                //
                // If the foreign process has resisted the snap-back
                // too many times in a row, the snap-back returns an
                // `accept_event` so the engine can sync its
                // fullscreen state and the user can toggle out via
                // `$mod+f` instead of being stuck with two manual
                // toggles.
                auto snap = self->try_snap_back_after_location_change(window);
                if(snap.accept_event)
                {
                    static_cast<void>(self->enqueue(std::move(*snap.accept_event)));
                    return;
                }
                if(snap.snapped)
                {
                    return;
                }
                if(self->should_reapply_after_location_change(window)
                   && self->allow_drift_correction(window))
                {
                    static_cast<void>(self->enqueue(core::LayoutReapplyRequestedEvent{}));
                }
                return;
            }

            if(event == EVENT_SYSTEM_FOREGROUND)
            {
                if(IsIconic(window) != FALSE)
                {
                    yucca::logging::log("hook.fg", "skip=iconic");
                    return;
                }
                const auto new_id = self->id_for_window(window);
                // If the foreground changed off a previously-managed
                // Chromium browser top-level we observed covering
                // its monitor, re-prime its compositor surface so
                // the renderer recommits to tile bounds. Chromium's
                // `background_fullscreen_hack_` arms on the
                // `WM_KILLFOCUS` the OS has already dispatched by
                // the time this hook fires, and without the resync
                // the next paint would land at monitor bounds and
                // be clipped to the tile, leaving the user with a
                // monitor-anchored slice of the video. The dedupe
                // window inside `maybe_resync_chromium_compositor`
                // collapses this resync with the one
                // `Win32Backend::focus_window` already issued for
                // the same transition (we did the actual focus
                // change ourselves) into a single net Win32 round
                // trip. WinEvent hooks all serialize on the same
                // worker thread so the plain `optional` field needs
                // no mutex.
                const auto previous_id = self->last_observed_foreground_id;
                self->last_observed_foreground_id = new_id;
                if(previous_id && (!new_id || previous_id->value() != new_id->value()))
                {
                    static_cast<void>(self->maybe_resync_chromium_compositor(
                        previous_id->value(),
                        std::chrono::milliseconds{100}
                    ));
                }
                // Arm or retarget the Chromium foreground compositor pump
                // for the new foreground when it is a chromium-observed
                // browser still in the `external_fullscreen_acceptance_
                // blocked` set; disarm otherwise. The pump keeps the
                // renderer compositor surface continuously synced to
                // tile bounds so click hit-tests land on the
                // user-visible layout (Bug 2 mitigation) and keeps the
                // Chromium compositor warm against long-playback
                // dark-renderer failures (Bug 3 watchdog). See the
                // `chromium_foreground_pump_timer_id` constant for the
                // full design.
                if(new_id)
                {
                    bool qualifies = false;
                    try
                    {
                        const std::scoped_lock lock{self->placement_mutex};
                        qualifies =
                            self->chromium_external_fullscreen_observed.contains(new_id->value())
                            && self->external_fullscreen_acceptance_blocked.contains(
                                new_id->value()
                            );
                    }
                    catch(...)
                    {
                        qualifies = false;
                    }
                    if(qualifies)
                    {
                        self->arm_chromium_foreground_pump(new_id->value());
                    }
                    else
                    {
                        self->disarm_chromium_foreground_pump();
                    }
                }
                else
                {
                    self->disarm_chromium_foreground_pump();
                }
                if(new_id)
                {
                    yucca::logging::log(
                        "hook.fg.enqueue",
                        "hwnd={} id={}",
                        static_cast<const void*>(window),
                        new_id->value()
                    );
                    static_cast<void>(self->enqueue(
                        core::WindowFocusedEvent{
                            .window = *new_id,
                            // The OS has already moved foreground to this
                            // window by the time this hook fires, so the
                            // controller must NOT call back into
                            // `backend.focus_window`. Doing so would
                            // synthesize another foreground change, fire
                            // this hook again, and replenish a stale event
                            // queue indefinitely -- the focus storm.
                            .foreground_already_changed = true,
                        }
                    ));
                }
                else
                {
                    yucca::logging::log(
                        "hook.fg",
                        "skip=unknown_id hwnd={}",
                        static_cast<const void*>(window)
                    );
                }
                return;
            }

            if(event == EVENT_SYSTEM_MINIMIZESTART || event == EVENT_SYSTEM_MINIMIZEEND)
            {
                if(event == EVENT_SYSTEM_MINIMIZEEND)
                {
                    self->enqueue_discovered_window(window);
                }
                if(const auto id = self->windows.known_id_for(window))
                {
                    static_cast<void>(self->enqueue(
                        core::WindowMinimizedChangedEvent{
                            .window = *id,
                            .minimized = event == EVENT_SYSTEM_MINIMIZESTART,
                        }
                    ));
                }
                return;
            }

            if(event == EVENT_OBJECT_DESTROY)
            {
                if(const auto id = self->windows.forget(window))
                {
                    self->last_zoomed_state.erase(id->value());
                    self->consecutive_external_fullscreen_observations.erase(id->value());
                    self->external_fullscreen_acceptance_blocked.erase(id->value());
                    {
                        const std::scoped_lock lock{self->placement_mutex};
                        self->first_placement_attempted.erase(id->value());
                        self->chromium_external_fullscreen_observed.erase(id->value());
                        self->chromium_compositor_resync_dedupe.erase(id->value());
                        self->demoted_topmost.erase(id->value());
                        self->drift_correction_budget.erase(id->value());
                    }
                    // Window is gone, so there's nothing left to
                    // restore. Drop the saved chrome bits silently;
                    // calling SetWindowLongPtrW against a destroyed
                    // HWND would just fail with ERROR_INVALID_WINDOW_HANDLE.
                    self->original_chrome_bits.erase(id->value());
                    self->windows_with_custom_chrome.erase(id->value());
                    self->chrome_stripped_handles.erase(window);
                    self->observed_with_caption_handles.erase(window);
                    HWND expected_fullscreen = window;
                    self->fullscreen_placement_handle.compare_exchange_strong(
                        expected_fullscreen,
                        nullptr,
                        std::memory_order_acq_rel,
                        std::memory_order_acquire
                    );
                    self->pending_flash_stops.erase(window);
                    // Disarm the foreground compositor pump if it was
                    // tracking this window -- the HWND is gone and any
                    // pump tick would just self-disarm on its next
                    // validation pass; clearing now saves a tick of
                    // slop.
                    if(self->chromium_foreground_pump_target.load(std::memory_order_relaxed)
                       == id->value())
                    {
                        self->disarm_chromium_foreground_pump();
                    }
                    static_cast<void>(self->enqueue(core::WindowDestroyedEvent{.window = *id}));
                }
                return;
            }

            yucca::logging::log("hook.event", "ignored=0x{:08x}", event);
        }
        catch(const std::exception& exception)
        {
            OutputDebugStringA("Yucca WinEvent callback failed: ");
            OutputDebugStringA(exception.what());
            OutputDebugStringA("\n");
        }
        catch(...)
        {
            OutputDebugStringA("Yucca WinEvent callback failed\n");
        }
    }

    static void CALLBACK
    desktop_switch_proc(HWINEVENTHOOK, DWORD event, HWND, LONG, LONG, DWORD, DWORD)
    {
        if(event != EVENT_SYSTEM_DESKTOPSWITCH)
        {
            return;
        }
        try
        {
            const std::scoped_lock callback_lock{win_event_callback_mutex()};
            auto* self = active_instance().load(std::memory_order_acquire);
            if(self == nullptr)
            {
                return;
            }

            self->virtual_desktops.note_desktop_switch_event();
            self->wake_message_loop();
        }
        catch(const std::exception& exception)
        {
            OutputDebugStringA("Yucca desktop switch callback failed: ");
            OutputDebugStringA(exception.what());
            OutputDebugStringA("\n");
        }
        catch(...)
        {
            OutputDebugStringA("Yucca desktop switch callback failed\n");
        }
    }

    Impl() : instance_lock{SingleInstanceLock::create(instance_mutex_name)}
    {
        static_cast<void>(
            SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)
        );
        message_window = MessageWindow::create(message_window_class, &Impl::window_proc, this);
        focus_border = FocusBorderOverlay::create();
        tab_bar = TabBarOverlay::create();
        // Route tab-strip left clicks through the same event path
        // hotkey-driven focus uses. The callback runs on the message
        // pump thread (same thread that drains the queue), so a plain
        // enqueue is enough -- `enqueue` itself wakes the pump.
        //
        // We deliberately leave `foreground_already_changed = false`
        // (the default) on this event. The tab-strip overlay is
        // `WS_EX_NOACTIVATE`, so clicking it does NOT move OS
        // foreground -- the controller must drive
        // `backend.focus_window` itself to surface the now-visible
        // tab.
        tab_bar.set_focus_callback(
            [this](core::WindowId clicked)
            {
                static_cast<void>(
                    enqueue(core::Event{core::WindowFocusedEvent{.window = clicked}})
                );
            }
        );

        // Install the low-level keyboard hook on the pump thread. The
        // hook proc must execute on the thread that called
        // `SetWindowsHookEx`, and that thread MUST be the one that
        // pumps messages -- otherwise WH_KEYBOARD_LL callbacks never
        // fire (Microsoft delivers them inline during
        // `GetMessage`/`PeekMessage`/`MsgWaitForMultipleObjects`).
        //
        // The sink runs synchronously inside the hook proc on this
        // same thread, so it is safe to call `enqueue` directly --
        // `enqueue` then posts a `WM_NULL` wake so the pump returns
        // promptly with the new event.
        keyboard_hook.emplace(
            hotkey_table,
            [this](const ChordMatch& match)
            {
                static_cast<void>(enqueue(
                    core::HotkeyPressedEvent{
                        .binding = match.binding,
                        .foreground_window = foreground_window_id(),
                    }
                ));
            },
            [this] noexcept
            {
                return is_foreground_native_fullscreen();
            }
        );

        // NOLINTNEXTLINE(cppcoreguidelines-prefer-member-initializer) -- paired with throw-on-zero check below
        shell_message = RegisterWindowMessageW(L"SHELLHOOK");
        if(shell_message == 0)
        {
            throw std::runtime_error{last_error_message("failed to register shell hook message")};
        }
        shell_hook = ShellHookRegistration::register_for(message_window.native_handle());
        suspend_resume = SuspendResumeRegistration::register_for(message_window.native_handle());

        struct ActiveInstanceRollback final
        {
            explicit ActiveInstanceRollback(Impl& instance) noexcept
            {
                Impl::active_instance().store(&instance, std::memory_order_release);
            }

            ActiveInstanceRollback(const ActiveInstanceRollback&) = delete;
            ActiveInstanceRollback& operator=(const ActiveInstanceRollback&) = delete;

            ~ActiveInstanceRollback()
            {
                if(armed)
                {
                    Impl::active_instance().store(nullptr, std::memory_order_release);
                }
            }

            void release() noexcept
            {
                armed = false;
            }

            bool armed{true};
        } active_instance_rollback{*this};

        object_events = WinEventSubscription::subscribe(
            EVENT_OBJECT_CREATE,
            EVENT_OBJECT_DESTROY,
            &Impl::win_event_proc
        );
        show_events = WinEventSubscription::subscribe(
            EVENT_OBJECT_SHOW,
            EVENT_OBJECT_SHOW,
            &Impl::win_event_proc
        );
        name_events = WinEventSubscription::subscribe(
            EVENT_OBJECT_NAMECHANGE,
            EVENT_OBJECT_NAMECHANGE,
            &Impl::win_event_proc
        );
        uncloak_events = WinEventSubscription::subscribe(
            EVENT_OBJECT_UNCLOAKED,
            EVENT_OBJECT_UNCLOAKED,
            &Impl::win_event_proc
        );
        foreground_events = WinEventSubscription::subscribe(
            EVENT_SYSTEM_FOREGROUND,
            EVENT_SYSTEM_FOREGROUND,
            &Impl::win_event_proc
        );
        location_events = WinEventSubscription::subscribe(
            EVENT_OBJECT_LOCATIONCHANGE,
            EVENT_OBJECT_LOCATIONCHANGE,
            &Impl::win_event_proc
        );
        move_size_events = WinEventSubscription::subscribe(
            EVENT_SYSTEM_MOVESIZESTART,
            EVENT_SYSTEM_MOVESIZEEND,
            &Impl::win_event_proc
        );
        minimize_events = WinEventSubscription::subscribe(
            EVENT_SYSTEM_MINIMIZESTART,
            EVENT_SYSTEM_MINIMIZEEND,
            &Impl::win_event_proc
        );
        desktop_switch_events = WinEventSubscription::subscribe(
            EVENT_SYSTEM_DESKTOPSWITCH,
            EVENT_SYSTEM_DESKTOPSWITCH,
            &Impl::desktop_switch_proc
        );
        if(SetTimer(
               message_window.native_handle(),
               window_audit_timer_id,
               window_audit_interval_ms,
               nullptr
           )
           == 0)
        {
            throw std::runtime_error{last_error_message("failed to start window audit timer")};
        }
        command_pipe.start(message_window.native_handle(), event_queue);
        active_instance_rollback.release();
    }

    ~Impl()
    {
        try
        {
            // Restore chrome BEFORE detaching from active_instance / shell
            // hooks so the windows we touched return to their native
            // titlebar/sizing frame as part of an orderly shutdown. The
            // commandPipe.stop() teardown below can take a moment; doing
            // chrome restoration first means the user sees windows return
            // to normal even if pipe teardown stalls.
            restore_all_chrome();
            static_cast<void>(KillTimer(message_window.native_handle(), window_audit_timer_id));
            command_pipe.stop();
            affinity.assert_current();
            {
                const std::scoped_lock callback_lock{win_event_callback_mutex()};
                active_instance().store(nullptr, std::memory_order_release);
            }
        }
        catch(...) // NOLINT(bugprone-empty-catch)
        {
            // Destructors are implicitly noexcept; shutdown is
            // best-effort and any failure here is logged downstream
            // via focus_trace through the called helpers.
        }
    }

    [[nodiscard]] std::vector<core::Event> drain_events()
    {
        auto events = event_queue.drain();
        if(auto workspace = native_workspace_event())
        {
            events.push_back(std::move(*workspace));
        }
        return events;
    }
};

Win32Backend::Win32Backend() : m_impl{std::make_unique<Impl>()} {}

Win32Backend::~Win32Backend() = default;

Win32VirtualDesktopDiagnostics Win32Backend::virtual_desktop_diagnostics() const noexcept
{
    return m_impl->virtual_desktops.diagnostics();
}

std::expected<std::vector<platform::NativeWindowSnapshot>, platform::BackendError> Win32Backend::
    enumerate_windows()
{
    struct EnumerationContext final
    {
        Impl* backend{};
        std::vector<platform::NativeWindowSnapshot> windows;
        std::unordered_set<HWND> seen;
    } context;
    context.backend = m_impl.get();

    const auto callback = [](HWND window, LPARAM parameter) -> BOOL
    {
        // EnumWindows passes the user context through `parameter`
        // (LPARAM); recovering the typed pointer is the documented
        // enumerator-callback contract.
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        auto* state = reinterpret_cast<EnumerationContext*>(parameter);
        if(state->backend->is_backend_window(window))
        {
            return TRUE;
        }

        const NativeWindow native{window};
        auto facts = native.facts();
        if(!facts || !native.exists())
        {
            return TRUE;
        }
        auto id = state->backend->windows.id_for(native, facts->class_name);
        if(!id)
        {
            return TRUE;
        }
        if(state->backend->is_hidden_by_layout(*id))
        {
            facts->visible = true;
            facts->minimized = false;
        }
        state->seen.insert(native.native_handle());
        auto workspace_hint =
            state->backend->virtual_desktops.workspace_for_window(native.native_handle());
        state->windows.push_back(
            platform::NativeWindowSnapshot{
                .id = *id,
                .facts = std::move(*facts),
                .workspace_hint = std::move(workspace_hint),
            }
        );
        return TRUE;
    };

    SetLastError(ERROR_SUCCESS);
    if(EnumWindows(callback, reinterpret_cast<LPARAM>(&context)) == FALSE
       && GetLastError() != ERROR_SUCCESS)
    {
        return std::unexpected{
            make_error(core::ErrorCode::invalid_argument, last_error_message("EnumWindows failed"))
        };
    }

    m_impl->windows.prune_unseen(context.seen);

    return std::move(context.windows);
}

std::expected<std::vector<platform::MonitorSnapshot>, platform::BackendError> Win32Backend::
    enumerate_monitors()
{
    // Resolve the primary taskbar's visibility up front. When the
    // taskbar is hidden (e.g., user toggled it via a helper script),
    // Windows does NOT expand `rcWork` to reclaim the strip the
    // taskbar occupied -- only the OS's built-in "auto-hide" setting
    // does that. Without this check, Yucca would keep tiling around
    // the now-empty strip, leaving a band of desktop wallpaper
    // visible at the bottom (or wherever the taskbar is positioned).
    //
    // We treat a hidden Shell_TrayWnd as "the primary monitor's
    // full rect is usable," which is what the user empirically
    // expects: hide the taskbar -> tiles fill the freed strip on
    // the next reconcile pass.
    //
    // FindWindow + IsWindowVisible are sub-microsecond and cached
    // by the kernel, so doing this every reconcile pass is free.
    // We deliberately do NOT enumerate Shell_SecondaryTrayWnd
    // windows here: that would require an extra EnumWindows pass
    // per reconcile, and the per-monitor taskbar visibility on
    // secondary monitors is a much rarer concern. If multi-monitor
    // taskbar toggling becomes a real workflow, we'll add a
    // cached secondary-tray lookup; for now secondary monitors keep
    // using rcWork.
    // NOLINTNEXTLINE(misc-misplaced-const) -- top-level const on opaque HWND pointer
    const HWND primary_tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    const bool primary_tray_hidden =
        primary_tray != nullptr && IsWindowVisible(primary_tray) == FALSE;

    struct MonitorContext final
    {
        std::vector<platform::MonitorSnapshot> monitors;
        bool primary_tray_hidden{false};
    } context;
    context.primary_tray_hidden = primary_tray_hidden;

    const auto callback = [](HMONITOR monitor, HDC, LPRECT, LPARAM parameter) -> BOOL
    {
        // EnumDisplayMonitors passes the user context through
        // `parameter` (LPARAM); recovering the typed pointer is the
        // documented enumerator-callback contract.
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        auto* state = reinterpret_cast<MonitorContext*>(parameter);
        MONITORINFOEXW info{};
        info.cbSize = sizeof(MONITORINFOEXW);
        if(GetMonitorInfoW(monitor, &info) == FALSE)
        {
            return TRUE;
        }

        const bool is_primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
        // The primary monitor reclaims the taskbar's strip when the
        // taskbar is hidden; secondary monitors keep `rcWork`
        // (their own Shell_SecondaryTrayWnd may or may not be
        // hidden -- not handled in MVP).
        const RECT effective_work =
            (is_primary && state->primary_tray_hidden) ? info.rcMonitor : info.rcWork;

        state->monitors.push_back(
            platform::MonitorSnapshot{
                .id = core::MonitorId{reinterpret_cast<std::uintptr_t>(monitor)},
                .work_area = rect_from_win32(effective_work),
                .primary = is_primary,
            }
        );
        return TRUE;
    };

    if(EnumDisplayMonitors(nullptr, nullptr, callback, reinterpret_cast<LPARAM>(&context)) == FALSE)
    {
        return std::unexpected{make_error(
            core::ErrorCode::invalid_argument,
            last_error_message("EnumDisplayMonitors failed")
        )};
    }
    return std::move(context.monitors);
}

std::expected<std::vector<platform::HotkeyRegistrationResult>, platform::BackendError>
Win32Backend::register_hotkeys(std::span<const platform::HotkeyBinding> bindings)
{
    m_impl->hotkey_table.reset();
    std::vector<platform::HotkeyRegistrationResult> results;
    results.reserve(bindings.size());

    for(const auto& binding : bindings)
    {
        const auto parsed = parse_hotkey(binding.key);
        if(!parsed)
        {
            results.push_back(
                platform::HotkeyRegistrationResult{
                    .key = binding.key,
                    .registered = false,
                    .message = "unsupported key syntax",
                }
            );
            continue;
        }

        const bool inserted = m_impl->hotkey_table.register_chord(
            binding.key,
            parsed->modifiers,
            parsed->virtual_key,
            binding.allow_repeat
        );
        if(!inserted)
        {
            results.push_back(
                platform::HotkeyRegistrationResult{
                    .key = binding.key,
                    .registered = false,
                    .message = "chord already bound",
                }
            );
            continue;
        }
        results.push_back(
            platform::HotkeyRegistrationResult{
                .key = binding.key,
                .registered = true,
                .message = {},
            }
        );
    }

    return results;
}

std::expected<std::vector<core::Event>, platform::BackendError> Win32Backend::poll_events()
{
    // Service the OS message queue every tick -- even when backend events
    // are already waiting -- so the low-level keyboard hook stays
    // dispatched. Skipping this while a native-workspace flap keeps
    // `drain_events` non-empty is what lets Windows time the hook out and
    // freeze the user's keyboard/hotkeys mid-churn.
    pump_ready_messages();

    if(auto events = m_impl->drain_events(); !events.empty())
    {
        yucca::logging::log("pump.drain.early", "n={}", events.size());
        return events;
    }

    yucca::logging::log("pump.getmsg.enter");
    MSG message{};
    const BOOL result = GetMessageW(&message, nullptr, 0, 0);
    if(result == -1)
    {
        yucca::logging::log("pump.getmsg.exit", "result=-1");
        return std::unexpected{
            make_error(core::ErrorCode::invalid_argument, last_error_message("GetMessage failed"))
        };
    }
    if(result == 0)
    {
        yucca::logging::log("pump.getmsg.exit", "result=0_exit");
        return std::vector<core::Event>{core::ExitRequestedEvent{}};
    }

    yucca::logging::log("pump.getmsg.exit", "msg=0x{:08x}", message.message);
    TranslateMessage(&message);
    DispatchMessageW(&message);
    yucca::logging::log("pump.dispatch.done");
    auto drained = m_impl->drain_events();
    if(!drained.empty())
    {
        yucca::logging::log("pump.drain.post", "n={}", drained.size());
    }
    return drained;
}

std::expected<platform::WorkspaceSyncReport, platform::BackendError> Win32Backend::sync_workspaces(
    std::span<const platform::WorkspaceDesktopSnapshot> workspaces
)
{
    yucca::logging::log("bk.sync_workspaces.enter");
    auto result = m_impl->sync_workspace_desktops(workspaces);
    yucca::logging::log("bk.sync_workspaces.exit");
    return result;
}

std::expected<std::optional<std::string>, platform::BackendError> Win32Backend::
    current_native_workspace(std::span<const platform::WorkspaceDesktopSnapshot> workspaces)
{
    yucca::logging::log("bk.current_native_workspace.enter");
    auto result = m_impl->virtual_desktops.ensure_and_resolve_current_workspace(workspaces);
    yucca::logging::log("bk.current_native_workspace.exit");
    return result;
}

std::expected<std::optional<std::string>, platform::BackendError> Win32Backend::
    native_workspace_for_window(core::WindowId window)
{
    const auto native = m_impl->windows.resolve(window);
    if(!native)
    {
        return std::optional<std::string>{};
    }
    return m_impl->virtual_desktops.workspace_for_window(native->native_handle());
}

std::expected<std::vector<platform::PlacementResult>, platform::BackendError> Win32Backend::
    apply_layout(std::span<const core::Placement> placements, platform::LayoutApplyOptions options)
{
    yucca::logging::log("bk.apply_layout.enter", "n={}", placements.size());
    struct ApplyExitTrace
    {
        ApplyExitTrace() = default;
        ApplyExitTrace(const ApplyExitTrace&) = delete;
        ApplyExitTrace(ApplyExitTrace&&) = delete;
        ApplyExitTrace& operator=(const ApplyExitTrace&) = delete;
        ApplyExitTrace& operator=(ApplyExitTrace&&) = delete;
        ~ApplyExitTrace()
        {
            yucca::logging::log("bk.apply_layout.exit");
        }
    };
    const ApplyExitTrace apply_exit_trace;

    // RAII guard around `apply_layout_in_progress` so the Chromium
    // foreground compositor pump skips ticks while the engine is
    // applying SetWindowPos transitions window-by-window. Without
    // this gate the pump could observe a stale `visible_placements`
    // entry (apply-layout updates it via `remember_placement` AFTER
    // SetWindowPos returns) and undo an engine-fullscreen pivot by
    // pushing the HWND back to the previous tile rect. The pump is
    // correctly armed/disarmed by `remember_placement` →
    // `reevaluate_chromium_foreground_pump_for_id` for each window
    // touched, so by the time this guard releases the pump state
    // matches the new layout.
    struct ApplyInProgressGuard
    {
        std::atomic<bool>& flag;
        explicit ApplyInProgressGuard(std::atomic<bool>& f) noexcept : flag{f}
        {
            flag.store(true, std::memory_order_release);
        }
        ApplyInProgressGuard(const ApplyInProgressGuard&) = delete;
        ApplyInProgressGuard(ApplyInProgressGuard&&) = delete;
        ApplyInProgressGuard& operator=(const ApplyInProgressGuard&) = delete;
        ApplyInProgressGuard& operator=(ApplyInProgressGuard&&) = delete;
        ~ApplyInProgressGuard()
        {
            flag.store(false, std::memory_order_release);
        }
    };
    const ApplyInProgressGuard apply_in_progress_guard{m_impl->apply_layout_in_progress};

    // Push the requested focus-border color to the overlay BEFORE
    // computing placements so the overlay paints with the right color
    // on the very first apply after a config reload. `set_color` is a
    // cheap no-op when the color hasn't changed, so calling it on every
    // apply is intentional -- it avoids a parallel change-tracking
    // channel between the engine's `LayoutOptions` and the backend.
    try
    {
        m_impl->focus_border.set_color(options.focus_border_color);
    }
    catch(const std::runtime_error& error)
    {
        // A GDI allocation failure for the new brush is non-fatal:
        // the overlay keeps the previous brush internally, so the focus
        // indicator remains visible at its prior color. Surface the
        // failure via the diagnostics channel rather than aborting the
        // apply.
        OutputDebugStringA("Yucca focus border color update failed: ");
        OutputDebugStringA(error.what());
        OutputDebugStringA("\n");
    }

    m_impl->prune_applied_placements(placements);
    std::vector<platform::PlacementResult> results(placements.size());
    std::vector<DeferredPlacement> deferred;
    deferred.reserve(placements.size());
    // Snapshot the previous applied geometry for every chromium-observed
    // id that appears in this placement set. Used by the chromium
    // compositor resync queue below to skip resyncs for placements whose
    // engine-level rectangle is identical to the previous apply (i.e.,
    // a force-reapply that did not actually move the window). Each
    // resync round-trip sends Chromium a `WM_WINDOWPOSCHANGING` +
    // synchronous `SetWindowPos` pair; firing those when nothing
    // changed accumulates churn against Edge's compositor on rapid
    // workspace toggles and has been observed to leave Edge with a
    // blank (post-loss) renderer surface. Captured up front because
    // `remember_placement` (called from the deferred loop below) will
    // overwrite `applied_placements` with the new rectangle before we
    // reach the resync queue.
    std::unordered_map<std::uint64_t, std::optional<core::Rect>> prev_chromium_geom;
    try
    {
        const std::scoped_lock lock{m_impl->placement_mutex};
        for(const auto& placement : placements)
        {
            if(!placement.visible)
            {
                continue;
            }
            const auto id = placement.window.value();
            if(!m_impl->chromium_external_fullscreen_observed.contains(id))
            {
                continue;
            }
            const auto it = m_impl->applied_placements.find(id);
            prev_chromium_geom.emplace(
                id,
                (it != m_impl->applied_placements.end() && it->second.visible)
                    ? std::optional<core::Rect>{it->second.rectangle}
                    : std::nullopt
            );
        }
    }
    catch(...)
    {
        prev_chromium_geom.clear();
    }
    std::optional<core::Rect> focused_rectangle;
    // Carries the requested focus-border thickness alongside the
    // focused rectangle. For `border pixel N` placements we honor N;
    // for `normal` / `none` we fall back to the overlay's default 2 px
    // width so the focus indicator is always present (none means "no
    // border" -- the focus overlay is the focus indicator, not a
    // tile border).
    int focused_border_width = 0;
    // WindowId of the focused placement we ended up drawing the
    // overlay around, recorded so the synchronous LOCATIONCHANGE
    // handler can refresh the overlay's position when the focused
    // window's actual rect drifts (e.g., browser HTML5 fullscreen
    // that beat the snap-back race).
    std::optional<core::WindowId> focused_window;
    bool workspace_has_hidden_siblings = false;
    HWND active_visible_focused_hwnd = nullptr;
    HWND active_fullscreen_hwnd = nullptr;
    for(const auto& placement : placements)
    {
        if(!placement.visible && !placement.minimized
           && !m_impl->is_hidden_by_virtual_desktop(placement.window))
        {
            workspace_has_hidden_siblings = true;
            continue;
        }
        if(placement.visible && !placement.minimized)
        {
            if(const auto resolved = m_impl->windows.resolve(placement.window))
            {
                if(placement.focused || active_visible_focused_hwnd == nullptr)
                {
                    active_visible_focused_hwnd = resolved->native_handle();
                }
                if(placement.fullscreen)
                {
                    active_fullscreen_hwnd = resolved->native_handle();
                }
            }
        }
    }
    m_impl->fullscreen_placement_handle.store(active_fullscreen_hwnd, std::memory_order_release);
    bool any_hidden_lowered = false;
    std::vector<NativeWindow> post_raise_occluding_hidden;

    for(std::size_t index = 0; index < placements.size(); ++index)
    {
        const auto& placement = placements[index];
        const auto window = m_impl->windows.resolve(placement.window);
        if(!window)
        {
            results[index] = platform::PlacementResult{
                .window = placement.window,
                .applied = false,
                .message = "native window no longer exists",
            };
            continue;
        }

        const bool was_hidden_before =
            !placement.visible && m_impl->was_applied_hidden_sibling(placement.window);

        if(!options.force && m_impl->already_applied(placement))
        {
            if(!placement.minimized && m_impl->is_hidden_by_virtual_desktop(placement.window))
            {
                m_impl->remember_virtual_desktop_placement(placement);
            }
            else
            {
                m_impl->remember_placement(placement, true);
            }
            // Topmost and Z-order are not placement-equality state, so apps
            // can re-assert WS_EX_TOPMOST or raise themselves without
            // changing any placement field.
            if(m_impl->maintain_collapsed_z_order(
                   placement,
                   *window,
                   Impl::CollapsedZOrderContext{
                       .active_visible_window = active_visible_focused_hwnd,
                       .workspace_has_hidden_siblings = workspace_has_hidden_siblings,
                       .was_hidden_before = was_hidden_before,
                   },
                   post_raise_occluding_hidden
               ))
            {
                any_hidden_lowered = true;
            }
            if(placement.visible && placement.focused)
            {
                // Same rationale as the deferred-apply path below: use
                // the window's actual frame instead of the cached
                // placement so the focus border still lines up if the
                // window drifted (e.g., RDP self-maximizing) since the
                // last apply.
                const auto actual_rect = visible_frame_rect(window->native_handle());
                focused_rectangle = actual_rect ? *actual_rect : placement.rectangle;
                focused_border_width =
                    placement.border_style == core::BorderStyle::pixel ? placement.border_width : 0;
                focused_window = placement.window;
            }
            results[index] = platform::PlacementResult{
                .window = placement.window,
                .applied = true,
                .message = {},
            };
            continue;
        }

        if(placement.visible)
        {
            // Restore or demote topmost before the deferred batch (which uses
            // SWP_NOZORDER) so the window ends up at its rect AND in the right
            // Z-order band in one apply pass.
            static_cast<void>(m_impl->maintain_collapsed_z_order(
                placement,
                *window,
                Impl::CollapsedZOrderContext{
                    .active_visible_window = active_visible_focused_hwnd,
                    .workspace_has_hidden_siblings = workspace_has_hidden_siblings,
                    .was_hidden_before = false,
                },
                post_raise_occluding_hidden
            ));
            // Enforce chrome BEFORE prepare_visible_placement so the
            // DWM extended-frame compensation that m_prepare*placement
            // performs reads the post-strip geometry. If we stripped
            // after, the SetWindowPos target would be off by the
            // title-bar height (we'd subtract the original chrome
            // insets that no longer exist).
            yucca::logging::log("bk.apply_layout.prepare", "id={}", placement.window.value());
            static_cast<void>(m_impl->enforce_chrome(
                window->native_handle(),
                placement.window,
                placement.border_style,
                placement.border_overridden
            ));
            const auto prepared =
                window->prepare_visible_placement(placement.rectangle, placement.focused);
            yucca::logging::log("bk.apply_layout.prepare_done", "id={}", placement.window.value());
            if(!prepared.prepared)
            {
                results[index] = platform::PlacementResult{
                    .window = placement.window,
                    .applied = false,
                    .message = prepared.message,
                };
                continue;
            }
            deferred.push_back(
                DeferredPlacement{
                    .index = index,
                    .placement = placement,
                    .window = *window,
                    .target = prepared.target,
                }
            );
            continue;
        }

        if(!placement.minimized && m_impl->is_hidden_by_virtual_desktop(placement.window))
        {
            m_impl->remember_virtual_desktop_placement(placement);
            results[index] = platform::PlacementResult{
                .window = placement.window,
                .applied = true,
                .message = {},
            };
            continue;
        }

        const auto attempt = window->apply_hidden(placement.minimized);
        m_impl->remember_placement(placement, attempt.applied);
        if(m_impl->maintain_collapsed_z_order(
               placement,
               *window,
               Impl::CollapsedZOrderContext{
                   .active_visible_window = active_visible_focused_hwnd,
                   .workspace_has_hidden_siblings = workspace_has_hidden_siblings,
                   .was_hidden_before = was_hidden_before,
               },
               post_raise_occluding_hidden
           ))
        {
            any_hidden_lowered = true;
        }
        results[index] = platform::PlacementResult{
            .window = placement.window,
            .applied = attempt.applied,
            .message = attempt.message,
        };
    }

    std::string deferred_error;
    HDWP deferred_positions = nullptr;
    if(!deferred.empty())
    {
        // First-placement smoothing: any window that has never been
        // placed before gets briefly hidden before its tile rectangle
        // is committed. The user otherwise sees the window appear at
        // the app's default position (typically centered, oversized)
        // and then jump to the tile a frame or two later. Hiding before
        // the DeferWindowPos batch means the tile rectangle is the
        // first frame the user sees. `show_after_visible_placement`
        // below re-shows the window with `SW_SHOWNOACTIVATE`, so this
        // does not steal focus from the app the user was using.
        //
        // We use `note_first_placement` to ensure each window is
        // hide-then-shown at most once. Retries of a failed placement
        // do NOT re-hide -- the user has already seen the window by
        // then, and adding more flicker per retry would be worse than
        // letting subsequent attempts SetWindowPos in place.
        //
        // `ShowWindowAsync` (not `ShowWindow`) keeps the pump thread
        // off the target proc's WM_SHOWWINDOW handler -- a hung
        // foreign window would otherwise block this loop while we're
        // mid-batch.
        for(const auto& item : deferred)
        {
            if(m_impl->note_first_placement(item.placement.window))
            {
                static_cast<void>(ShowWindowAsync(item.window.native_handle(), SW_HIDE));
            }
        }

        deferred_positions = BeginDeferWindowPos(static_cast<int>(deferred.size()));
        if(deferred_positions == nullptr)
        {
            deferred_error = last_error_message("BeginDeferWindowPos failed");
        }
    }

    if(deferred_positions != nullptr)
    {
        for(const auto& item : deferred)
        {
            const int width = static_cast<int>(item.target.right - item.target.left);
            const int height = static_cast<int>(item.target.bottom - item.target.top);
            deferred_positions = DeferWindowPos(
                deferred_positions,
                item.window.native_handle(),
                nullptr,
                item.target.left,
                item.target.top,
                width,
                height,
                layout_window_position_flags
            );
            if(deferred_positions == nullptr)
            {
                deferred_error = last_error_message("DeferWindowPos failed");
                break;
            }
        }
    }

    if(deferred_positions != nullptr)
    {
        yucca::logging::log("bk.apply_layout.enddwp_call", "n={}", deferred.size());
    }
    if(deferred_positions != nullptr && EndDeferWindowPos(deferred_positions) == FALSE)
    {
        deferred_error = last_error_message("EndDeferWindowPos failed");
    }
    yucca::logging::log("bk.apply_layout.enddwp_done", "n={}", deferred.size());

    for(const auto& item : deferred)
    {
        yucca::logging::log("bk.apply_layout.show_after", "id={}", item.placement.window.value());
        PlacementAttempt attempt{
            .applied = false,
            .message = deferred_error,
        };
        if(deferred_error.empty())
        {
            attempt = item.window.show_after_visible_placement();
        }
        else
        {
            attempt = item.window.apply_prepared_visible_placement(item.target);
        }
        m_impl->remember_placement(item.placement, attempt.applied);
        if(attempt.applied && item.placement.focused)
        {
            // Use the window's *actual* on-screen frame (post-apply,
            // via DWM extended bounds) for the focus border rectangle
            // rather than the placement we requested. The two differ
            // when a window resists SetWindowPos -- RDP clients
            // self-maximize back to monitor size, some installers do
            // the same, and certain games clamp to a preferred aspect
            // ratio. Drawing the border around the actual frame keeps
            // the chrome lined up with what the user sees instead of
            // outlining empty space. Falls back to the requested rect
            // when DWM can't supply bounds (very rare; mostly cloaked
            // windows that managed to take focus anyway).
            const auto actual_rect = visible_frame_rect(item.window.native_handle());
            focused_rectangle = actual_rect ? *actual_rect : item.placement.rectangle;
            focused_border_width = item.placement.border_style == core::BorderStyle::pixel
                                     ? item.placement.border_width
                                     : 0;
            focused_window = item.placement.window;
        }
        results[item.index] = platform::PlacementResult{
            .window = item.placement.window,
            .applied = attempt.applied,
            .message = attempt.message,
        };
    }

    // Re-prime Chromium browser top-levels previously observed
    // covering their monitor. The DeferWindowPos path above uses
    // SWP_NOSENDCHANGING + SWP_ASYNCWINDOWPOS, which keeps the HWND
    // bounds correct but skips the WM_WINDOWPOSCHANGING that arms
    // Chromium's `sent_window_size_changing_` flag. Without that
    // arming Chromium leaves its renderer compositor surface at
    // whatever size it last computed -- typically monitor bounds,
    // from the most recent `background_fullscreen_hack_` arming on
    // `WM_KILLFOCUS`. The HWND clipping then leaves the user with a
    // monitor-anchored slice of the video on workspace return.
    // Resync forces a synchronous SetWindowPos that delivers the
    // tile size into the renderer surface. Snapshot under the
    // placement lock to read the observed set + record the dedupe
    // timestamp, release the lock before calling Win32, then iterate
    // the captured pairs.
    //
    // Two safety filters keep the resync rate bounded so we do not
    // hammer Chromium's compositor on rapid same-name workspace
    // activations:
    //   1. Skip if the placement geometry is identical to what we
    //      last applied AND the window was already visible. Identical
    //      geometry means the renderer surface is already in sync.
    //   2. Skip if a previous resync for this id landed within the
    //      apply-layout dedupe window. Catches bursty force reapplies
    //      caused by hotkey spam, virtual-desktop bouncing, or any
    //      other path that re-emits the same placement set in quick
    //      succession.
    std::vector<std::pair<HWND, RECT>> chromium_resync_targets;
    constexpr auto apply_layout_resync_dedupe = std::chrono::milliseconds{150};
    try
    {
        const std::scoped_lock lock{m_impl->placement_mutex};
        const auto now = std::chrono::steady_clock::now();
        for(const auto& item : deferred)
        {
            const auto id = item.placement.window.value();
            if(!m_impl->chromium_external_fullscreen_observed.contains(id))
            {
                continue;
            }
            const auto prev_it = prev_chromium_geom.find(id);
            const bool geometry_unchanged = prev_it != prev_chromium_geom.end()
                                         && prev_it->second.has_value()
                                         && *prev_it->second == item.placement.rectangle;
            if(geometry_unchanged)
            {
                if(const auto last_it = m_impl->chromium_compositor_resync_dedupe.find(id);
                   last_it != m_impl->chromium_compositor_resync_dedupe.end()
                   && now - last_it->second < apply_layout_resync_dedupe)
                {
                    yucca::logging::log(
                        "fs.reprime.apply_skip",
                        "id={} reason=unchanged_dedupe",
                        id
                    );
                    continue;
                }
            }
            // Mark dedupe so the EVENT_SYSTEM_FOREGROUND hook that
            // lands a few ms later (when the new focused window
            // pulls foreground) coalesces against the resync we are
            // about to perform.
            m_impl->chromium_compositor_resync_dedupe[id] = now;
            chromium_resync_targets.emplace_back(item.window.native_handle(), item.target);
        }
    }
    catch(...)
    {
        chromium_resync_targets.clear();
    }
    for(const auto& [hwnd, target] : chromium_resync_targets)
    {
        if(hwnd == nullptr || IsWindow(hwnd) == FALSE || IsIconic(hwnd) != FALSE)
        {
            continue;
        }
        static_cast<void>(Impl::force_chromium_compositor_resync(hwnd, target));
    }

    if(workspace_has_hidden_siblings && active_visible_focused_hwnd != nullptr
       && (any_hidden_lowered || !deferred.empty() || options.force
           || !post_raise_occluding_hidden.empty()))
    {
        // Raise the active visible leaf above any collapsed siblings that
        // remain `WS_VISIBLE` at the shared rect. Uses `SWP_NOACTIVATE` so
        // OS-driven focus transitions (`foreground_already_changed == true`)
        // still surface the newly active window without re-firing
        // `EVENT_SYSTEM_FOREGROUND`.
        static_cast<void>(NativeWindow{active_visible_focused_hwnd}.raise_without_activate());
    }
    for(const auto& occluding : post_raise_occluding_hidden)
    {
        static_cast<void>(occluding.lower_to_bottom());
    }

    if(focused_rectangle)
    {
        m_impl->focus_border.show(*focused_rectangle, focused_border_width);
    }
    else
    {
        m_impl->focus_border.hide();
    }
    m_impl->focus_border_state = Impl::FocusBorderState{
        .window = focused_window,
        .width = focused_border_width,
    };

    // Reflect the active collapsed-container indicator. The engine
    // attaches a `TabBarInfo` to whichever placement represents the
    // visible leaf of a tabbed / stacked container; we resolve its
    // per-tab `WindowId`s to live `HWND`s via the backend's window
    // registry so the overlay's WM_PAINT can read each tab's title
    // with `GetWindowTextW` without taking a dependency on the core
    // engine. Missing windows collapse to `nullptr`; the overlay
    // leaves those segments label-less. When no placement carries
    // a tab bar, hide the strip.
    const auto tab_bar_it = std::ranges::find_if(
        placements,
        [](const core::Placement& placement)
        {
            return placement.visible && placement.tab_bar;
        }
    );
    const core::Placement* active_tab_bar_placement =
        tab_bar_it != placements.end() ? &*tab_bar_it : nullptr;
    if(active_tab_bar_placement != nullptr)
    {
        const auto& info = *active_tab_bar_placement->tab_bar;
        std::vector<HWND> tab_handles;
        tab_handles.reserve(info.tab_window_ids.size());
        for(const auto tab_id : info.tab_window_ids)
        {
            HWND handle = nullptr;
            if(tab_id.value() != 0U)
            {
                if(const auto native = m_impl->windows.resolve(tab_id))
                {
                    handle = native->native_handle();
                }
            }
            tab_handles.push_back(handle);
        }
        m_impl->tab_bar.show(info, tab_handles);
    }
    else
    {
        m_impl->tab_bar.hide();
    }

    return results;
}

std::expected<void, platform::BackendError> Win32Backend::focus_window(core::WindowId window)
{
    yucca::logging::log("bk.focus_window.enter", "id={}", window.value());
    const auto native = m_impl->windows.resolve(window);
    if(!native)
    {
        yucca::logging::log("bk.focus_window.exit", "result=unknown_window");
        return std::unexpected{
            make_error(core::ErrorCode::unknown_window, "native window no longer exists")
        };
    }

    // Attribute a focus-induced Virtual Desktop switch to the WM. When the
    // target window lives on a different Virtual Desktop than the one on
    // screen, the `SetForegroundWindow` issued by `native->focus()` below
    // makes Windows switch to that desktop. Without this, the resulting
    // EVENT_SYSTEM_DESKTOPSWITCH re-enters `native_workspace_event` as a
    // fresh WorkspaceActivatedEvent, the controller re-focuses the active
    // workspace, and the desktop flips back and forth -- a ping-pong that
    // also keeps `drain_events` non-empty, starving the message pump and
    // freezing input. Arming the same confirmation latch `sync()` uses lets
    // `native_workspace_event` absorb our own switch instead of reporting
    // it as fresh user intent. No-op when Virtual Desktops are unavailable
    // (both probes return nullopt) or the window is already on screen.
    if(const auto target_workspace =
           m_impl->virtual_desktops.workspace_for_window(native->native_handle()))
    {
        const auto current_workspace = m_impl->virtual_desktops.workspace_for_current_desktop();
        if(!current_workspace || *current_workspace != *target_workspace)
        {
            m_impl->pending_native_workspace_confirmation = *target_workspace;
            m_impl->pending_native_workspace_confirmation_until =
                SteadyClock::now() + std::chrono::milliseconds{750};
            yucca::logging::log("bk.focus_window.arm_ws_confirm", "ws={}", *target_workspace);
        }
    }

    // Capture the currently-foreground managed window id BEFORE
    // `native->focus()` issues `SetForegroundWindow`. The OS
    // synchronously dispatches `WM_KILLFOCUS` to that window, and
    // for a Chromium browser top-level that is HTML5-fullscreen on
    // some page Chromium responds by arming
    // `HWNDMessageHandler::background_fullscreen_hack_` -- which
    // commits the renderer compositor surface to monitor bounds
    // even though we leave the HWND at tile bounds. The HWND clip
    // then lets the user see only a monitor-anchored slice of the
    // video. Re-priming Chromium's `sent_window_size_changing_`
    // gate via `maybe_resync_chromium_compositor` AFTER the focus
    // change re-pushes the tile size into the renderer and the
    // surface re-laid-out at the correct bounds, matching what the
    // user already sees once they focus the window back.
    // NOLINTNEXTLINE(misc-misplaced-const) -- opaque HWND
    const HWND previous_fg = GetForegroundWindow();
    const auto previous_id = m_impl->id_for_window(previous_fg);

    // Demote any topmost hidden sibling first so it cannot sit in a higher
    // Z-order band above the target window during activation, then push focus
    // synchronously, and finally sink any non-topmost hidden sibling that
    // still occludes the target afterward (avoiding a mid-transition flash of
    // another stacked sibling or the desktop).
    m_impl->enforce_hidden_siblings_behind(
        native->native_handle(),
        Impl::HiddenSiblingLowering::topmost_only
    );
    auto result = native->focus();
    m_impl->enforce_hidden_siblings_behind(
        native->native_handle(),
        Impl::HiddenSiblingLowering::topmost_and_occluding
    );
    yucca::logging::log("bk.focus_window.exit", "ok={}", result ? 1 : 0);
    if(result && previous_id && previous_id->value() != window.value())
    {
        static_cast<void>(m_impl->maybe_resync_chromium_compositor(
            previous_id->value(),
            std::chrono::milliseconds{100}
        ));
    }
    return result;
}

std::expected<void, platform::BackendError> Win32Backend::kill_window(core::WindowId window)
{
    const auto native = m_impl->windows.resolve(window);
    if(!native)
    {
        return std::unexpected{
            make_error(core::ErrorCode::unknown_window, "native window no longer exists")
        };
    }
    return native->close();
}

std::expected<void, platform::BackendError> Win32Backend::run_process(std::string_view command_line)
{
    auto command = utf8_to_wide(command_line);
    if(command.empty())
    {
        return std::unexpected{make_error(core::ErrorCode::invalid_argument, "empty command line")};
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(STARTUPINFOW);
    SpawnedProcess process;
    if(CreateProcessW(
           nullptr,
           command.data(),
           nullptr,
           nullptr,
           FALSE,
           CREATE_NEW_PROCESS_GROUP,
           nullptr,
           nullptr,
           &startup,
           process.out()
       )
       != FALSE)
    {
        return {};
    }

    SHELLEXECUTEINFOW shell{};
    shell.cbSize = sizeof(SHELLEXECUTEINFOW);
    shell.fMask = SEE_MASK_NOCLOSEPROCESS;
    shell.hwnd = nullptr;
    shell.lpVerb = L"open";
    shell.lpFile = command.c_str();
    shell.lpParameters = nullptr;
    shell.lpDirectory = nullptr;
    shell.nShow = SW_SHOWNORMAL;
    shell.hInstApp = nullptr;
    if(ShellExecuteExW(&shell) == FALSE)
    {
        return std::unexpected{make_error(
            core::ErrorCode::invalid_argument,
            last_error_message("CreateProcess and ShellExecuteEx failed")
        )};
    }
    [[maybe_unused]] const KernelHandle shell_process{shell.hProcess};
    return {};
}

} // namespace yucca::win32

#endif
