#include "yucca/win32/backend.hpp"

#ifdef _WIN32

    #include "yucca/core/command.hpp"

    #include <algorithm>
    #include <array>
    #include <atomic>
    #include <cassert>
    #include <chrono>
    #include <cstdint>
    #include <cwctype>
    #include <expected>
    #include <mutex>
    #include <optional>
    #include <span>
    #include <stdexcept>
    #include <string>
    #include <string_view>
    #include <thread>
    #include <unordered_map>
    #include <unordered_set>
    #include <utility>
    #include <vector>

    #include "com.hpp"
    #include "command_pipe_server.hpp"
    #include "error.hpp"
    #include "event_queue.hpp"
    #include "focus_overlay.hpp"
    #include "geometry.hpp"
    #include "hotkey.hpp"
    #include "kernel_handle.hpp"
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
    #include "yucca/ipc/ipc.hpp"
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
constexpr UINT hotkey_no_repeat = MOD_NOREPEAT;
/// SetTimer id used by `Impl` to wake the message pump every
/// `flash_pump_interval_ms` while at least one window is being supervised
/// for taskbar-attention suppression. The id is process-local (scoped to
/// the message-only window), so a fixed constant is safe.
constexpr UINT_PTR flash_pump_timer_id = 0x70616e65; // "pane"
constexpr UINT flash_pump_interval_ms = 50;
/// Total time a moved window stays under FLASHW_STOP supervision after a
/// cross-desktop move. Windows' "wants attention" treatment is queued
/// asynchronously by the shell and frequently lands 100-400 ms after the
/// move, well after the immediate one-shot suppression has run. The pump
/// re-fires FLASHW_STOP at `flash_pump_interval_ms` cadence inside the
/// supervision window so a late-queued flash is cancelled within one
/// timer tick.
constexpr int flash_supervision_ms = 750;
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

using SteadyClock = std::chrono::steady_clock;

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
    WinEventSubscription foreground_events;
    WinEventSubscription location_events;
    WinEventSubscription move_size_events;
    WinEventSubscription minimize_events;
    WinEventSubscription desktop_switch_events;
    HotkeyRegistry hotkeys;
    WindowCatalog windows;
    VirtualDesktopCoordinator virtual_desktops;
    UINT shell_message{};
    int next_hotkey_id{1};
    EventQueue event_queue;
    CommandPipeServer command_pipe;
    std::mutex placement_mutex;
    std::unordered_map<std::uint64_t, core::Rect> visible_placements;
    std::unordered_map<std::uint64_t, core::Placement> applied_placements;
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
    std::unordered_map<HWND, core::Rect> active_move_size_windows;
    std::optional<std::string> last_observed_native_workspace;
    std::optional<std::string> pending_native_workspace_confirmation;
    SteadyClock::time_point pending_native_workspace_confirmation_until{};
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
    /// Wall-clock cooldown set every time `apply_layout` observes a
    /// window transitioning from a fullscreen-sized applied placement
    /// to a smaller tile -- i.e., the user explicitly pressed
    /// `$mod+f` (or toggled the engine out of workspace-fullscreen
    /// some other way) for this window. While the cooldown is active
    /// the snap-back path keeps fighting any foreign attempts to re-
    /// enter fullscreen INSTEAD of accepting them. Without this,
    /// browsers whose JS Fullscreen API state is still "requested"
    /// re-assert the OS-level fullscreen the moment focus returns,
    /// the snap-back loses N times in a row, the acceptance threshold
    /// trips, and the engine drops back into workspace-fullscreen --
    /// undoing the user's explicit exit. The cooldown gives the
    /// browser a fixed wall-clock window to recognise the resize and
    /// exit its JS Fullscreen state cleanly.
    ///
    /// The duration is intentionally generous: a real
    /// document.exitFullscreen() round-trip in modern browsers takes
    /// well under a second, but users sometimes click between
    /// applications mid-transition, and we want Yucca to honour the
    /// stated intent ("stay tiled") through any such interleaving.
    std::unordered_map<std::uint64_t, SteadyClock::time_point>
        external_fullscreen_acceptance_blocked_until;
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
    bool enforce_chrome(
        HWND window,
        core::WindowId id,
        core::BorderStyle style,
        bool placement_overridden
    ) noexcept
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
                std::fprintf(
                    stderr,
                    "skipping chrome strip for window W%llu: app paints "
                    "custom non-client area (Chrome/Electron/Office/WinUI "
                    "pattern); use `for_window [class=\"...\"] border "
                    "pixel <N>` to force-strip\n",
                    static_cast<unsigned long long>(id.value())
                );
                return false;
            }
        }

        LONG_PTR desired_style = current_style;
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
        }
        else
        {
            if(!currently_stripped)
            {
                original_chrome_bits.emplace(id.value(), current_style & chrome_strip_mask);
            }
            desired_style = current_style & ~chrome_strip_mask;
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
            return false;
        }
        // SWP_FRAMECHANGED is the documented way to force DWM to
        // recompute the non-client area after a style change. NoMove/
        // NoSize/NoZOrder/NoActivate keep this call from disturbing
        // anything other than the frame.
        static_cast<void>(SetWindowPos(
            window,
            nullptr,
            0,
            0,
            0,
            0,
            SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE
                | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING
        ));
        return true;
    }

    /// Restores every window we previously stripped to its original
    /// chrome bits. Called from the backend destructor so a graceful
    /// shutdown leaves the desktop in the state the user expects.
    void restore_all_chrome() noexcept
    {
        for(const auto& [id, original] : original_chrome_bits)
        {
            const auto native = windows.resolve(core::WindowId{id});
            if(!native)
            {
                continue;
            }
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
    }

    void remember_placement(const core::Placement& placement, bool applied)
    {
        std::scoped_lock lock{placement_mutex};
        if(!applied)
        {
            return;
        }
        // Detect the "user just exited workspace-fullscreen for this
        // window" transition: previous applied placement covered the
        // monitor, new placement doesn't. Setting a wall-clock
        // cooldown here lets `try_snap_back_after_location_change`
        // refuse to re-accept any subsequent external-fullscreen
        // attempts on this window for a short window, so a browser
        // whose JS Fullscreen API state is still "requested" cannot
        // resurrect the fullscreen the moment focus returns. The
        // detection is geometric to stay robust against engine state
        // we'd otherwise need to plumb through.
        if(const auto previous = applied_placements.find(placement.window.value());
           previous != applied_placements.end())
        {
            const RECT previous_rect{
                .left = previous->second.rectangle.x(),
                .top = previous->second.rectangle.y(),
                .right = previous->second.rectangle.right(),
                .bottom = previous->second.rectangle.bottom(),
            };
            if(const HMONITOR monitor = MonitorFromRect(&previous_rect, MONITOR_DEFAULTTONEAREST);
               monitor != nullptr)
            {
                MONITORINFO info{};
                info.cbSize = sizeof(info);
                if(GetMonitorInfoW(monitor, &info) != FALSE)
                {
                    constexpr int slack = 4;
                    const auto covers_monitor = [&](const core::Rect& rectangle) noexcept
                    {
                        return rectangle.x() <= info.rcMonitor.left + slack
                            && rectangle.y() <= info.rcMonitor.top + slack
                            && rectangle.right() >= info.rcMonitor.right - slack
                            && rectangle.bottom() >= info.rcMonitor.bottom - slack;
                    };
                    if(covers_monitor(previous->second.rectangle)
                       && !covers_monitor(placement.rectangle))
                    {
                        external_fullscreen_acceptance_blocked_until[placement.window.value()] =
                            SteadyClock::now() + std::chrono::seconds{30};
                    }
                }
            }
        }
        applied_placements.insert_or_assign(placement.window.value(), placement);
        if(placement.visible)
        {
            visible_placements[placement.window.value()] = placement.rectangle;
            hidden_by_layout.erase(placement.window.value());
            return;
        }
        visible_placements.erase(placement.window.value());
        if(placement.minimized)
        {
            hidden_by_layout.erase(placement.window.value());
            return;
        }
        hidden_by_layout.erase(placement.window.value());
    }

    void remember_virtual_desktop_placement(const core::Placement& placement)
    {
        std::scoped_lock lock{placement_mutex};
        applied_placements.insert_or_assign(placement.window.value(), placement);
        visible_placements.erase(placement.window.value());
        hidden_by_layout.erase(placement.window.value());
    }

    [[nodiscard]] bool already_applied(const core::Placement& placement)
    {
        std::scoped_lock lock{placement_mutex};
        const auto applied = applied_placements.find(placement.window.value());
        return applied != applied_placements.end() && applied->second == placement;
    }

    /// Returns true the FIRST time a window flows through `apply_layout`,
    /// so the backend can hide-then-show it to suppress the visible jump
    /// from the app's default position to its tiled rectangle. Idempotent
    /// per window: the next call returns false because the window was
    /// recorded in `first_placement_attempted` on the first call. Reset
    /// only by `EVENT_OBJECT_DESTROY` cleanup.
    [[nodiscard]] bool note_first_placement(core::WindowId window)
    {
        std::scoped_lock lock{placement_mutex};
        return first_placement_attempted.insert(window.value()).second;
    }

    void prune_applied_placements(std::span<const core::Placement> placements)
    {
        std::scoped_lock lock{placement_mutex};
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
        std::scoped_lock lock{placement_mutex};
        return hidden_by_layout.contains(window.value());
    }

    [[nodiscard]] bool is_hidden_by_virtual_desktop(core::WindowId window)
    {
        std::scoped_lock lock{placement_mutex};
        return hidden_by_virtual_desktop.contains(window.value());
    }

    [[nodiscard]] std::expected<platform::WorkspaceSyncReport, platform::BackendError>
    sync_workspace_desktops(std::span<const platform::WorkspaceDesktopSnapshot> workspaces)
    {
        auto synced = virtual_desktops.sync(workspaces, windows);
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
        std::scoped_lock lock{placement_mutex};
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

    [[nodiscard]] bool should_reapply_after_location_change(HWND window)
    {
        const auto id = windows.known_id_for(window);
        if(!id)
        {
            return false;
        }
        std::scoped_lock lock{placement_mutex};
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
            std::scoped_lock lock{placement_mutex};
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
            // Honor the post-exit cooldown: if the engine recently
            // transitioned this window OUT of a fullscreen-sized
            // placement (the user pressed `$mod+f` to exit a
            // workspace-fullscreen state), refuse to re-accept any
            // external-fullscreen attempts until the cooldown expires.
            // The browser's JS Fullscreen API may still think it owns
            // the screen and re-assert the OS-level resize on every
            // focus return; without the cooldown the acceptance
            // counter would trip and the engine would silently re-
            // enter fullscreen, undoing the user's explicit exit.
            // The snap-back fast path still runs while the cooldown
            // is active -- we just keep fighting the foreign process
            // instead of accepting its state.
            const auto cooldown_until =
                external_fullscreen_acceptance_blocked_until.find(id->value());
            const bool cooldown_active =
                cooldown_until != external_fullscreen_acceptance_blocked_until.end()
                && SteadyClock::now() < cooldown_until->second;
            if(cooldown_until != external_fullscreen_acceptance_blocked_until.end()
               && !cooldown_active)
            {
                external_fullscreen_acceptance_blocked_until.erase(cooldown_until);
            }
            if(!cooldown_active)
            {
                auto& counter = consecutive_external_fullscreen_observations[id->value()];
                ++counter;
                if(counter >= external_fullscreen_acceptance_threshold)
                {
                    // Foreign process has resisted the snap-back too many
                    // times. Sync the engine to workspace-fullscreen so
                    // the next `$mod+f` toggles out cleanly instead of
                    // silently re-arming the fullscreen state.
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
            consecutive_external_fullscreen_observations.erase(id->value());
        }

        // Translate the engine placement rectangle to a Win32
        // SetWindowPos target the same way `prepare_visible_placement`
        // does (compensating for the DWM extended-frame margin so
        // visible bounds land on the tile, not the shadow). We don't
        // call into `prepare_visible_placement` here because that
        // path includes side effects (SW_RESTORE on maximized
        // windows, ASYNCWINDOWPLACEMENT on minimized ones) we don't
        // want for the snap-back fast path.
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
            return result;
        }
        static_cast<void>(SetWindowPos(
            window,
            nullptr,
            target.left,
            target.top,
            width,
            height,
            SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS
        ));
        result.snapped = true;
        return result;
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
        last_observed_native_workspace = *workspace;
        virtual_desktops.note_native_workspace_event();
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
            return std::nullopt;
        }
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
        std::scoped_lock lock{placement_mutex};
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
        return event_queue.try_push(std::move(event));
    }

    void wake_message_loop() noexcept
    {
        const HWND window = message_window.native_handle();
        if(window != nullptr)
        {
            static_cast<void>(PostMessageW(window, WM_NULL, 0, 0));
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
    void schedule_deferred_flash_stop(HWND window) noexcept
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

    static LRESULT CALLBACK
    window_proc(HWND window, UINT message, WPARAM word_param, LPARAM long_param)
    {
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if(message == WM_NCCREATE)
        {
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
            if(message == WM_HOTKEY)
            {
                auto binding = self->hotkeys.key_for(static_cast<int>(word_param));
                if(binding)
                {
                    static_cast<void>(self->enqueue(
                        core::HotkeyPressedEvent{
                            .binding = std::move(*binding),
                            .foreground_window = self->foreground_window_id(),
                        }
                    ));
                }
                return 0;
            }
            if(message == self->shell_message)
            {
                static_cast<void>(self->enqueue(core::ReconcileRequestedEvent{}));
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
            std::scoped_lock callback_lock{win_event_callback_mutex()};
            auto* self = active_instance().load(std::memory_order_acquire);
            if(self == nullptr || self->is_backend_window(window) || object_id != OBJID_WINDOW
               || child_id != CHILDID_SELF)
            {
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
                if(self->should_reapply_after_location_change(window))
                {
                    static_cast<void>(self->enqueue(core::LayoutReapplyRequestedEvent{}));
                }
                return;
            }

            if(event == EVENT_SYSTEM_FOREGROUND)
            {
                if(IsIconic(window) != FALSE)
                {
                    return;
                }
                if(const auto id = self->id_for_window(window))
                {
                    static_cast<void>(self->enqueue(core::WindowFocusedEvent{.window = *id}));
                }
                return;
            }

            if(event == EVENT_SYSTEM_MINIMIZESTART || event == EVENT_SYSTEM_MINIMIZEEND)
            {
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
                    self->external_fullscreen_acceptance_blocked_until.erase(id->value());
                    {
                        std::scoped_lock lock{self->placement_mutex};
                        self->first_placement_attempted.erase(id->value());
                    }
                    // Window is gone, so there's nothing left to
                    // restore. Drop the saved chrome bits silently;
                    // calling SetWindowLongPtrW against a destroyed
                    // HWND would just fail with ERROR_INVALID_WINDOW_HANDLE.
                    self->original_chrome_bits.erase(id->value());
                    self->windows_with_custom_chrome.erase(id->value());
                    self->pending_flash_stops.erase(window);
                    static_cast<void>(self->enqueue(core::WindowDestroyedEvent{.window = *id}));
                }
                return;
            }

            static_cast<void>(self->enqueue(core::ReconcileRequestedEvent{}));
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
            std::scoped_lock callback_lock{win_event_callback_mutex()};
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
        // enqueue + WM_NULL wake is enough -- no locking needed.
        tab_bar.set_focus_callback(
            [this](core::WindowId clicked)
            {
                static_cast<void>(
                    enqueue(core::Event{core::WindowFocusedEvent{.window = clicked}})
                );
                static_cast<void>(PostMessageW(message_window.native_handle(), WM_NULL, 0, 0));
            }
        );
        hotkeys.bind_to(message_window.native_handle());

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
        command_pipe.start(message_window.native_handle(), event_queue);
        active_instance_rollback.release();
    }

    ~Impl()
    {
        // Restore chrome BEFORE detaching from active_instance / shell
        // hooks so the windows we touched return to their native
        // titlebar/sizing frame as part of an orderly shutdown. The
        // commandPipe.stop() teardown below can take a moment; doing
        // chrome restoration first means the user sees windows return
        // to normal even if pipe teardown stalls.
        restore_all_chrome();
        command_pipe.stop();
        affinity.assert_current();
        {
            std::scoped_lock callback_lock{win_event_callback_mutex()};
            active_instance().store(nullptr, std::memory_order_release);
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
    m_impl->hotkeys.reset();
    m_impl->next_hotkey_id = 1;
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

        auto result = m_impl->hotkeys.register_hotkey(
            m_impl->next_hotkey_id,
            binding.key,
            parsed->modifiers | (binding.allow_repeat ? 0U : hotkey_no_repeat),
            parsed->virtual_key
        );
        if(result.registered)
        {
            ++m_impl->next_hotkey_id;
        }
        results.push_back(std::move(result));
    }

    return results;
}

std::expected<std::vector<core::Event>, platform::BackendError> Win32Backend::poll_events()
{
    if(auto events = m_impl->drain_events(); !events.empty())
    {
        return events;
    }

    MSG message{};
    const BOOL result = GetMessageW(&message, nullptr, 0, 0);
    if(result == -1)
    {
        return std::unexpected{
            make_error(core::ErrorCode::invalid_argument, last_error_message("GetMessage failed"))
        };
    }
    if(result == 0)
    {
        return std::vector<core::Event>{core::ExitRequestedEvent{}};
    }

    TranslateMessage(&message);
    DispatchMessageW(&message);
    return m_impl->drain_events();
}

std::expected<platform::WorkspaceSyncReport, platform::BackendError> Win32Backend::sync_workspaces(
    std::span<const platform::WorkspaceDesktopSnapshot> workspaces
)
{
    return m_impl->sync_workspace_desktops(workspaces);
}

std::expected<std::optional<std::string>, platform::BackendError> Win32Backend::
    current_native_workspace(std::span<const platform::WorkspaceDesktopSnapshot> workspaces)
{
    return m_impl->virtual_desktops.ensure_and_resolve_current_workspace(workspaces);
}

std::expected<std::vector<platform::PlacementResult>, platform::BackendError> Win32Backend::
    apply_layout(std::span<const core::Placement> placements, platform::LayoutApplyOptions options)
{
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
            // Enforce chrome BEFORE prepare_visible_placement so the
            // DWM extended-frame compensation that m_prepare*placement
            // performs reads the post-strip geometry. If we stripped
            // after, the SetWindowPos target would be off by the
            // title-bar height (we'd subtract the original chrome
            // insets that no longer exist).
            static_cast<void>(m_impl->enforce_chrome(
                window->native_handle(),
                placement.window,
                placement.border_style,
                placement.border_overridden
            ));
            const auto prepared =
                window->prepare_visible_placement(placement.rectangle, placement.focused);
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
        for(const auto& item : deferred)
        {
            if(m_impl->note_first_placement(item.placement.window))
            {
                static_cast<void>(ShowWindow(item.window.native_handle(), SW_HIDE));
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

    if(deferred_positions != nullptr && EndDeferWindowPos(deferred_positions) == FALSE)
    {
        deferred_error = last_error_message("EndDeferWindowPos failed");
    }

    for(const auto& item : deferred)
    {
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
    const auto native = m_impl->windows.resolve(window);
    if(!native)
    {
        return std::unexpected{
            make_error(core::ErrorCode::unknown_window, "native window no longer exists")
        };
    }

    return native->focus();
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
    [[maybe_unused]] KernelHandle shell_process{shell.hProcess};
    return {};
}

} // namespace yucca::win32

#endif
