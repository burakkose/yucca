#pragma once

/// @file
/// Window-level abstractions for the win32 backend. Hides the lifecycle
/// dance around `HWND`: every native window we manage is wrapped in a
/// `NativeWindow` value that validates with a `WindowFingerprint` before
/// acting (so a stale `HWND` whose process exited and the OS recycled
/// the handle can't accidentally drive a tile move on an unrelated app),
/// and the `WindowCatalog` brokers `HWND` <-> `core::WindowId` so the
/// rest of the backend stays in core's id space and never sees raw
/// `HWND`s.
///
/// All placement gestures (`apply_hidden`, `prepare_visible_placement`,
/// `apply_prepared_visible_placement`, `show_after_visible_placement`)
/// return a `PlacementAttempt` so partial failures (window vanished
/// mid-apply, SetWindowPos refused, ...) surface to the runtime layer.
/// `DeferredPlacement` is a small bundle used by the layout-apply
/// `BeginDeferWindowPos`/`EndDeferWindowPos` batching path.

#include "yucca/core/classification.hpp"
#include "yucca/core/error.hpp"
#include "yucca/core/types.hpp"
#include "yucca/platform/backend.hpp"
#include "yucca/platform/logging.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "error.hpp"
#include "geometry.hpp"
#include "kernel_handle.hpp"
#include "string_utils.hpp"
#include <dwmapi.h>
#include <windows.h>

namespace yucca::win32::detail
{

/// Position flags shared between the per-window SetWindowPos path inside
/// `NativeWindow` and the batched DeferWindowPos path inside
/// `Win32Backend::apply_layout`. Live in the header so both call sites
/// stay in lockstep.
///
/// `SWP_ASYNCWINDOWPOS` is load-bearing for daemon stability. Without
/// it, `SetWindowPos` (and `EndDeferWindowPos`, which fans out one
/// `SetWindowPos`-equivalent per batched entry) synchronously sends
/// `WM_WINDOWPOSCHANGED` (and other related messages) to the target
/// window's thread via cross-process `SendMessage`. If ANY targeted
/// window's message proc is hung -- a frozen background tab, an
/// app waiting on a child process, a modal dialog mid-paint -- our
/// pump thread blocks until the system's `SendMessage` timeout fires.
/// During that block, no enqueued runtime event, no LL keyboard
/// hook callback, and no `WM_NULL` we post to wake ourselves can be
/// observed. The user
/// experiences "yucca froze, then woke up 30 seconds later and
/// processed a flood of stale events". With `SWP_ASYNCWINDOWPOS`,
/// Windows POSTs the position change to the target thread and
/// returns immediately, so a hung target cannot stall our pump.
/// The trade-off: callers that read the window rect immediately
/// after `SetWindowPos` may observe the OLD rect (the post hasn't
/// completed yet). The focus-border overlay is the only such caller
/// in this codebase; a one-frame border lag is preferable to a
/// 30-second daemon lock-up.
inline constexpr UINT layout_window_position_flags =
    SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER | SWP_NOSENDCHANGING | SWP_ASYNCWINDOWPOS;

struct WindowFingerprint final
{
    DWORD thread_id{};
    DWORD process_id{};
    std::string class_name;
};

struct PlacementAttempt final
{
    bool applied{false};
    std::string message;
};

struct PreparedPlacement final
{
    bool prepared{false};
    RECT target{};
    std::string message;
};

class ScopedThreadInput final
{
public:
    ScopedThreadInput(DWORD source, DWORD target) : m_source{source}, m_target{target}
    {
        if(m_source != 0 && m_target != 0 && m_source != m_target)
        {
            m_attached = AttachThreadInput(m_source, m_target, TRUE) != FALSE;
        }
    }

    ScopedThreadInput(const ScopedThreadInput&) = delete;
    ScopedThreadInput(ScopedThreadInput&&) = delete;
    ScopedThreadInput& operator=(const ScopedThreadInput&) = delete;
    ScopedThreadInput& operator=(ScopedThreadInput&&) = delete;

    ~ScopedThreadInput()
    {
        if(m_attached)
        {
            static_cast<void>(AttachThreadInput(m_source, m_target, FALSE));
        }
    }

private:
    DWORD m_source{};
    DWORD m_target{};
    bool m_attached{false};
};

class NativeWindow final
{
public:
    explicit NativeWindow(HWND window) noexcept : m_window{window} {}

    NativeWindow(HWND window, WindowFingerprint expected_fingerprint) :
        m_window{window}, m_expected_fingerprint{std::move(expected_fingerprint)}
    {
    }

    [[nodiscard]] HWND native_handle() const noexcept
    {
        return m_window;
    }

    [[nodiscard]] bool exists() const noexcept
    {
        return m_window != nullptr && IsWindow(m_window) != FALSE;
    }

    [[nodiscard]] bool valid_for_action() const
    {
        if(m_expected_fingerprint)
        {
            return matches(*m_expected_fingerprint);
        }
        return exists();
    }

    [[nodiscard]] WindowFingerprint fingerprint() const
    {
        return fingerprint(class_name(m_window));
    }

    [[nodiscard]] WindowFingerprint fingerprint(std::string class_name_text) const
    {
        DWORD process_id = 0;
        const DWORD thread_id = GetWindowThreadProcessId(m_window, &process_id);
        return WindowFingerprint{
            .thread_id = thread_id,
            .process_id = process_id,
            .class_name = std::move(class_name_text),
        };
    }

    [[nodiscard]] bool matches(const WindowFingerprint& expected) const
    {
        if(!exists())
        {
            return false;
        }

        DWORD process_id = 0;
        const DWORD thread_id = GetWindowThreadProcessId(m_window, &process_id);
        return thread_id == expected.thread_id && process_id == expected.process_id
            && class_name(m_window) == expected.class_name;
    }

    [[nodiscard]] std::optional<core::WindowFacts> facts() const
    {
        if(!exists())
        {
            return std::nullopt;
        }

        const LONG_PTR style = GetWindowLongPtrW(m_window, GWL_STYLE);
        const LONG_PTR ex_style = GetWindowLongPtrW(m_window, GWL_EXSTYLE);
        auto* const root_owner = GetAncestor(m_window, GA_ROOTOWNER);
        const bool child_window = GetParent(m_window) != nullptr || (style & WS_CHILD) != 0;
        const bool owned_window = GetWindow(m_window, GW_OWNER) != nullptr
                               || (root_owner != nullptr && root_owner != m_window);
        const bool tool_window = (ex_style & WS_EX_TOOLWINDOW) != 0;
        const bool app_window = (ex_style & WS_EX_APPWINDOW) != 0;
        const bool no_activate = (ex_style & WS_EX_NOACTIVATE) != 0;
        const bool topmost = (ex_style & WS_EX_TOPMOST) != 0;
        const bool caption = (style & WS_CAPTION) == WS_CAPTION;
        const bool resizable = (style & (WS_THICKFRAME | WS_MAXIMIZEBOX)) != 0;
        core::WindowFacts result{
            .visible = IsWindowVisible(m_window) != FALSE,
            .has_parent = child_window,
            .has_owner = owned_window,
            .tool_window = tool_window,
            .app_window = app_window,
            .alt_tab_window =
                app_window || (!child_window && !owned_window && !tool_window && !no_activate),
            .cloaked = is_cloaked(m_window),
            .no_activate = no_activate,
            .minimized = IsIconic(m_window) != FALSE,
            .topmost = topmost,
            .caption = caption,
            .resizable = resizable,
            .process_name = process_name(m_window),
            .class_name = class_name(m_window),
            .title = window_text(m_window),
        };
        if(!exists())
        {
            return std::nullopt;
        }
        return result;
    }

    [[nodiscard]] PlacementAttempt apply_hidden(bool minimized) const
    {
        if(!valid_for_action())
        {
            return PlacementAttempt{
                .applied = false,
                .message = "native window no longer exists",
            };
        }

        if(minimized)
        {
            return PlacementAttempt{.applied = true, .message = {}};
        }
        // Inactive workspaces should live on native Virtual Desktops. If that
        // sync is unavailable, leaving windows visible is safer than hiding
        // them under daemon ownership where a forced stop could strand them.
        return PlacementAttempt{
            .applied = true,
            .message = {},
        };
    }

    /// Returns true when the window currently has `WS_EX_TOPMOST` set.
    [[nodiscard]] bool is_topmost() const noexcept
    {
        if(!valid_for_action())
        {
            return false;
        }
        const auto ex_style = static_cast<ULONG_PTR>(GetWindowLongPtrW(m_window, GWL_EXSTYLE));
        return (ex_style & static_cast<ULONG_PTR>(WS_EX_TOPMOST)) != 0;
    }

    /// Async-demote `WS_EX_TOPMOST` while keeping an active tiled window in
    /// the non-topmost band (below Yucca's topmost tab-bar and focus-border
    /// overlays). No-op when not currently topmost.
    [[nodiscard]] bool demote_topmost_if_set() const noexcept
    {
        if(!is_topmost())
        {
            return false;
        }
        const BOOL ok = SetWindowPos(
            m_window,
            HWND_NOTOPMOST,
            0,
            0,
            0,
            0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING
                | SWP_ASYNCWINDOWPOS
        );
        return ok != FALSE;
    }

    /// Async-sink a hidden tabbed/stacked sibling to the bottom of the
    /// Z-order. Win32 `HWND_BOTTOM` atomically clears `WS_EX_TOPMOST` (when
    /// set) and places the window behind every visible sibling, avoiding the
    /// `HWND_NOTOPMOST` race that promotes a demoted topmost window directly
    /// on top of the newly focused sibling.
    [[nodiscard]] bool lower_to_bottom() const noexcept
    {
        if(!valid_for_action())
        {
            return false;
        }
        const BOOL ok = SetWindowPos(
            m_window,
            HWND_BOTTOM,
            0,
            0,
            0,
            0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING
                | SWP_ASYNCWINDOWPOS
        );
        return ok != FALSE;
    }

    /// Async-raise a visible window to the top of the non-topmost Z-order
    /// without changing OS foreground or triggering `EVENT_SYSTEM_FOREGROUND`.
    [[nodiscard]] bool raise_without_activate() const noexcept
    {
        if(!valid_for_action())
        {
            return false;
        }
        const BOOL ok = SetWindowPos(
            m_window,
            HWND_TOP,
            0,
            0,
            0,
            0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING
                | SWP_ASYNCWINDOWPOS
        );
        return ok != FALSE;
    }

    /// Async-restore `WS_EX_TOPMOST` after a prior demotion so genuine topmost
    /// apps (Teams compact view, video PiP) regain it on leaving the collapsed
    /// group.
    [[nodiscard]] bool restore_topmost() const noexcept
    {
        if(!valid_for_action())
        {
            return false;
        }
        const BOOL ok = SetWindowPos(
            m_window,
            HWND_TOPMOST,
            0,
            0,
            0,
            0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING
                | SWP_ASYNCWINDOWPOS
        );
        return ok != FALSE;
    }

    [[nodiscard]] PreparedPlacement prepare_visible_placement(
        core::Rect rectangle,
        bool placement_is_focused
    ) const
    {
        if(!valid_for_action())
        {
            return PreparedPlacement{
                .prepared = false,
                .target = {},
                .message = "native window no longer exists",
            };
        }
        WINDOWPLACEMENT placement{};
        placement.length = sizeof(WINDOWPLACEMENT);
        const bool placement_read = GetWindowPlacement(m_window, &placement) != FALSE;
        if(placement_read && placement.showCmd == SW_SHOWMAXIMIZED)
        {
            // SetWindowPos against a zoomed (maximized) window only
            // touches the hidden restore rectangle, so the visible
            // frame stays full-screen until ShowWindow(SW_RESTORE)
            // un-zooms it (synchronously). SW_RESTORE also activates
            // the window, which would steal focus from a background
            // force-apply, so we gate on `placement_is_focused`: the
            // controller's WindowMaximizedChangedEvent handler sets
            // engine focus to the affected window before the apply,
            // which is a more reliable signal than OS foreground (OS
            // foreground can drift between the LOCATIONCHANGE that
            // detected the maximize and the eventual apply).
            // Unfocused windows (for example windows that were already
            // maximized when Yucca started) are restored with
            // SW_SHOWNOACTIVATE so they can be tiled without taking focus.
            static_cast<void>(
                ShowWindow(m_window, placement_is_focused ? SW_RESTORE : SW_SHOWNOACTIVATE)
            );
            if(IsZoomed(m_window) != FALSE)
            {
                return PreparedPlacement{
                    .prepared = false,
                    .target = {},
                    .message = "native window remained maximized after restore",
                };
            }
        }
        else if(
            placement_read
            && (placement.showCmd == SW_SHOWMINIMIZED || placement.showCmd == SW_MINIMIZE
                || placement.showCmd == SW_SHOWMINNOACTIVE)
        )
        {
            // Iconic windows must be restored before SetWindowPos can
            // reposition them. Keep the async restore for the minimized
            // branch (`WPF_ASYNCWINDOWPLACEMENT` + `ShowWindowAsync`):
            // minimize is user-initiated and the user would not be in
            // the middle of a layout-driving gesture against the same
            // window when this code path runs. Async also keeps the
            // pump thread from blocking on the target proc's WM_QUERYOPEN
            // / WM_GETMINMAXINFO / WM_WINDOWPOSCHANGED handlers.
            placement.flags |= WPF_ASYNCWINDOWPLACEMENT;
            placement.showCmd = SW_RESTORE;
            static_cast<void>(SetWindowPlacement(m_window, &placement));
            static_cast<void>(ShowWindowAsync(m_window, SW_SHOWNOACTIVATE));
        }
        if(!valid_for_action())
        {
            return PreparedPlacement{
                .prepared = false,
                .target = {},
                .message = "native window no longer exists",
            };
        }

        RECT target = rect_to_win32(rectangle);
        RECT window_rect{};
        if(GetWindowRect(m_window, &window_rect) != FALSE)
        {
            if(const auto frame = extended_frame_bounds(m_window))
            {
                target.left -= frame->left - window_rect.left;
                target.top -= frame->top - window_rect.top;
                target.right += window_rect.right - frame->right;
                target.bottom += window_rect.bottom - frame->bottom;
            }
        }

        if(!valid_for_action())
        {
            return PreparedPlacement{
                .prepared = false,
                .target = {},
                .message = "native window no longer exists",
            };
        }
        const int width = static_cast<int>(target.right - target.left);
        const int height = static_cast<int>(target.bottom - target.top);
        if(width <= 0 || height <= 0)
        {
            return PreparedPlacement{
                .prepared = false,
                .target = {},
                .message = "calculated native placement is not positive",
            };
        }
        return PreparedPlacement{
            .prepared = true,
            .target = target,
            .message = {},
        };
    }

    [[nodiscard]] PlacementAttempt show_after_visible_placement() const
    {
        return show_without_activation();
    }

    [[nodiscard]] PlacementAttempt show_without_activation() const
    {
        // ShowWindowAsync (not ShowWindow) so a hung target proc can
        // never block the pump thread. SW_SHOWNOACTIVATE has no
        // post-state we read back here -- the only consumer is the
        // focus-border overlay, which reads via DwmGetWindowAttribute
        // on a best-effort basis.
        static_cast<void>(ShowWindowAsync(m_window, SW_SHOWNOACTIVATE));
        if(!valid_for_action())
        {
            return PlacementAttempt{
                .applied = false,
                .message = "native window no longer exists",
            };
        }
        return PlacementAttempt{.applied = true, .message = {}};
    }

    [[nodiscard]] PlacementAttempt apply_prepared_visible_placement(RECT target) const
    {
        if(!valid_for_action())
        {
            return PlacementAttempt{
                .applied = false,
                .message = "native window no longer exists",
            };
        }
        const int width = static_cast<int>(target.right - target.left);
        const int height = static_cast<int>(target.bottom - target.top);
        if(width <= 0 || height <= 0)
        {
            return PlacementAttempt{
                .applied = false,
                .message = "calculated native placement is not positive",
            };
        }
        if(SetWindowPos(
               m_window,
               nullptr,
               target.left,
               target.top,
               width,
               height,
               layout_window_position_flags
           )
           == FALSE)
        {
            return PlacementAttempt{
                .applied = false,
                .message = last_error_message("SetWindowPos failed"),
            };
        }

        return show_after_visible_placement();
    }

    [[nodiscard]] std::expected<void, platform::BackendError> focus() const
    {
        if(!valid_for_action())
        {
            yucca::logging::log("nw.focus", "skip=invalid_for_action");
            return std::unexpected{
                make_error(core::ErrorCode::unknown_window, "native window no longer exists")
            };
        }

        if(IsIconic(m_window) != FALSE)
        {
            yucca::logging::log("nw.focus", "restore_iconic");
            ShowWindow(m_window, SW_RESTORE);
        }
        if(!valid_for_action())
        {
            yucca::logging::log("nw.focus", "skip=invalid_after_restore");
            return std::unexpected{
                make_error(core::ErrorCode::unknown_window, "native window no longer exists")
            };
        }

        const DWORD current_thread = GetCurrentThreadId();
        const DWORD target_thread = GetWindowThreadProcessId(m_window, nullptr);
        auto* const foreground = GetForegroundWindow();
        const DWORD foreground_thread =
            foreground == nullptr ? 0 : GetWindowThreadProcessId(foreground, nullptr);

        {
            yucca::logging::log(
                "nw.focus.entry",
                "target={} fg={} fg_root={} fg_owner={}",
                static_cast<void*>(m_window),
                static_cast<void*>(foreground),
                static_cast<void*>(
                    foreground == nullptr ? nullptr : GetAncestor(foreground, GA_ROOT)
                ),
                static_cast<void*>(
                    foreground == nullptr ? nullptr : GetAncestor(foreground, GA_ROOTOWNER)
                )
            );
        }

        // Echo suppression: if the OS already considers this window the
        // foreground (which happens whenever focus() runs in response
        // to our own EVENT_SYSTEM_FOREGROUND hook firing after the
        // previous SetForegroundWindow), do nothing. Reissuing the
        // foreground call here would re-trigger the hook, which would
        // re-enqueue WindowFocusedEvent, which would call back into
        // focus(), ad infinitum. This guard is the i3/sway invariant:
        // the WM only asks the OS to do something the OS has not
        // already done.
        //
        // The ancestor check covers the case where the user clicked on
        // a child HWND of our managed window (e.g. clicking a tab
        // inside Edge or a child pane inside Office). EVENT_SYSTEM_
        // FOREGROUND fires for the leaf child; id_for_window walks up
        // to the managed root and enqueues a WindowFocusedEvent for
        // that root. Without this check we would yank focus from the
        // user's actual click target up to the root window, then the
        // OS would bounce focus back to a child, then we would yank
        // again -- producing a focus thrash.
        //
        // Keeping the guard BEFORE any `AttachThreadInput` call below
        // is doubly defensive: AttachThreadInput merges our message
        // thread's input queue with the target/foreground thread's
        // queue, and any side effect of that merge (cursor visibility,
        // pending mouse events, IME state) is something we want to
        // avoid on the hot no-op path. With WH_KEYBOARD_LL the
        // original `WM_HOTKEY` misrouting concern no longer applies,
        // but the input-queue merge is still a real (cheap-to-avoid)
        // perturbation, so the guard stays.
        if(foreground == m_window || GetAncestor(foreground, GA_ROOT) == m_window
           || GetAncestor(foreground, GA_ROOTOWNER) == m_window)
        {
            // Even when the OS already considers this window foreground (for
            // instance after Microsoft Teams activates a shared window while
            // staying visually on top of it), raise it to the top of the
            // non-topmost band. `SWP_NOACTIVATE` avoids re-firing
            // `EVENT_SYSTEM_FOREGROUND` and preserves child-pane focus.
            static_cast<void>(raise_without_activate());
            yucca::logging::log("nw.focus", "skip=ancestor_guard");
            return {};
        }

        const ScopedThreadInput target_attach{current_thread, target_thread};
        const ScopedThreadInput foreground_attach{current_thread, foreground_thread};
        if(!valid_for_action())
        {
            yucca::logging::log("nw.focus", "skip=invalid_after_attach");
            return std::unexpected{
                make_error(core::ErrorCode::unknown_window, "native window no longer exists")
            };
        }

        // SetForegroundWindow respects a foreground-lock timeout that
        // rejects calls from processes not currently owning the
        // foreground. The classic workaround injects an Alt tap via
        // SendInput so Windows treats us as "user is active". We do
        // NOT use that here: synthetic Alt-up events race with the
        // user's physical Alt presses, cancelling held-modifier chord
        // shortcuts (Alt+Tab, Alt+F4, Alt+Left) whenever a focus
        // event happens to land between the user's Alt-down and their
        // next key. Even GetAsyncKeyState() can't prevent it -- the
        // synthetic Alt-up sits in the input queue and collides with
        // the user's NEXT physical Alt press.
        //
        // The `ScopedThreadInput` attachments above attach our message
        // thread to both the target thread and the current foreground
        // thread. While attached, the kernel treats the threads as one
        // input session, so the foreground-lock check passes for free
        // without any synthetic input. The RAII guards detach on scope
        // exit so the shared input state can't leak out.
        BringWindowToTop(m_window);
        SetActiveWindow(m_window);
        SetFocus(m_window);
        const BOOL set_result = SetForegroundWindow(m_window);
        {
            yucca::logging::log(
                "nw.focus.setfg",
                "target={} result={} new_fg={}",
                static_cast<void*>(m_window),
                static_cast<int>(set_result),
                static_cast<void*>(GetForegroundWindow())
            );
        }
        if(set_result == FALSE)
        {
            return std::unexpected{
                make_error(core::ErrorCode::invalid_argument, "SetForegroundWindow failed")
            };
        }
        return {};
    }

    [[nodiscard]] std::expected<void, platform::BackendError> close() const
    {
        if(!valid_for_action())
        {
            return std::unexpected{
                make_error(core::ErrorCode::unknown_window, "native window no longer exists")
            };
        }
        if(PostMessageW(m_window, WM_CLOSE, 0, 0) == FALSE)
        {
            return std::unexpected{
                make_error(core::ErrorCode::invalid_argument, last_error_message("WM_CLOSE failed"))
            };
        }
        return {};
    }

private:
    HWND m_window{};
    std::optional<WindowFingerprint> m_expected_fingerprint;
};

struct DeferredPlacement final
{
    std::size_t index{};
    core::Placement placement;
    NativeWindow window;
    RECT target{};
};

class WindowCatalog final
{
public:
    WindowCatalog() = default;
    ~WindowCatalog() = default;
    WindowCatalog(const WindowCatalog&) = delete;
    WindowCatalog(WindowCatalog&&) = delete;
    WindowCatalog& operator=(const WindowCatalog&) = delete;
    WindowCatalog& operator=(WindowCatalog&&) = delete;

    [[nodiscard]] std::optional<core::WindowId> id_for(
        const NativeWindow& window,
        std::string_view class_name_text
    )
    {
        const std::scoped_lock lock{m_mutex};
        if(!window.exists())
        {
            return std::nullopt;
        }
        if(const auto existing = m_windows.find(window.native_handle());
           existing != m_windows.end())
        {
            if(window.matches(existing->second.fingerprint))
            {
                return existing->second.id;
            }
            erase_locked(existing);
        }
        if(!window.exists())
        {
            return std::nullopt;
        }

        const core::WindowId id{m_next_window_id};
        ++m_next_window_id;
        m_windows.emplace(
            window.native_handle(),
            WindowRecord{
                .id = id,
                .fingerprint = window.fingerprint(std::string{class_name_text}),
            }
        );
        m_handles_by_id.emplace(id.value(), window.native_handle());
        return id;
    }

    [[nodiscard]] std::optional<core::WindowId> forget(HWND window)
    {
        const std::scoped_lock lock{m_mutex};
        const auto existing = m_windows.find(window);
        if(existing == m_windows.end())
        {
            return std::nullopt;
        }
        const auto id = existing->second.id;
        erase_locked(existing);
        return id;
    }

    [[nodiscard]] std::optional<core::WindowId> known_id_for(HWND window)
    {
        const std::scoped_lock lock{m_mutex};
        const auto existing = m_windows.find(window);
        if(existing == m_windows.end())
        {
            return std::nullopt;
        }
        const NativeWindow native{window};
        if(!native.matches(existing->second.fingerprint))
        {
            erase_locked(existing);
            return std::nullopt;
        }
        return existing->second.id;
    }

    [[nodiscard]] std::optional<NativeWindow> resolve(core::WindowId id)
    {
        const std::scoped_lock lock{m_mutex};
        const auto existing = m_handles_by_id.find(id.value());
        if(existing == m_handles_by_id.end())
        {
            return std::nullopt;
        }

        const NativeWindow window{existing->second};
        const auto record = m_windows.find(existing->second);
        if(record == m_windows.end() || !window.matches(record->second.fingerprint))
        {
            if(record != m_windows.end())
            {
                erase_locked(record);
            }
            else
            {
                m_handles_by_id.erase(existing);
            }
            return std::nullopt;
        }
        return NativeWindow{existing->second, record->second.fingerprint};
    }

    void prune_unseen(const std::unordered_set<HWND>& seen)
    {
        const std::scoped_lock lock{m_mutex};
        for(auto iterator = m_windows.begin(); iterator != m_windows.end();)
        {
            const NativeWindow window{iterator->first};
            if(!window.exists() || !seen.contains(iterator->first))
            {
                iterator = erase_locked(iterator);
                continue;
            }
            ++iterator;
        }
    }

private:
    struct WindowRecord final
    {
        core::WindowId id;
        WindowFingerprint fingerprint;
    };

    using WindowMap = std::unordered_map<HWND, WindowRecord>;

    WindowMap::iterator erase_locked(WindowMap::iterator iterator)
    {
        m_handles_by_id.erase(iterator->second.id.value());
        return m_windows.erase(iterator);
    }

    std::mutex m_mutex;
    std::uint64_t m_next_window_id{1};
    WindowMap m_windows;
    std::unordered_map<std::uint64_t, HWND> m_handles_by_id;
};

} // namespace yucca::win32::detail
