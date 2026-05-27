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

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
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
inline constexpr UINT layout_window_position_flags =
    SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER | SWP_NOSENDCHANGING;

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
            if(placement_is_focused)
            {
                static_cast<void>(ShowWindow(m_window, SW_RESTORE));
            }
            if(IsZoomed(m_window) != FALSE)
            {
                return PreparedPlacement{
                    .prepared = false,
                    .target = {},
                    .message = "native window remained maximized after restore",
                };
            }
        }
        else if(placement_read
                && (placement.showCmd == SW_SHOWMINIMIZED || placement.showCmd == SW_MINIMIZE
                    || placement.showCmd == SW_SHOWMINNOACTIVE))
        {
            // Iconic windows must be restored before SetWindowPos can
            // reposition them. Keep the original async restore for the
            // minimized branch: minimize is user-initiated and the user
            // would not be in the middle of a layout-driving gesture
            // against the same window when this code path runs.
            placement.flags |= WPF_ASYNCWINDOWPLACEMENT;
            placement.showCmd = SW_RESTORE;
            static_cast<void>(SetWindowPlacement(m_window, &placement));
            static_cast<void>(ShowWindow(m_window, SW_SHOWNOACTIVATE));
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
        static_cast<void>(ShowWindow(m_window, SW_SHOWNOACTIVATE));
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
            return std::unexpected{
                make_error(core::ErrorCode::unknown_window, "native window no longer exists")
            };
        }

        if(IsIconic(m_window) != FALSE)
        {
            ShowWindow(m_window, SW_RESTORE);
        }
        if(!valid_for_action())
        {
            return std::unexpected{
                make_error(core::ErrorCode::unknown_window, "native window no longer exists")
            };
        }

        const DWORD current_thread = GetCurrentThreadId();
        const DWORD target_thread = GetWindowThreadProcessId(m_window, nullptr);
        auto* const foreground = GetForegroundWindow();
        const DWORD foreground_thread =
            foreground == nullptr ? 0 : GetWindowThreadProcessId(foreground, nullptr);

        const ScopedThreadInput target_attach{current_thread, target_thread};
        const ScopedThreadInput foreground_attach{current_thread, foreground_thread};
        if(!valid_for_action())
        {
            return std::unexpected{
                make_error(core::ErrorCode::unknown_window, "native window no longer exists")
            };
        }

        // Echo suppression: if the OS already considers this window the
        // foreground (which happens whenever focus() runs in response
        // to our own EVENT_SYSTEM_FOREGROUND hook firing after the
        // previous SetForegroundWindow), do nothing. Reissuing the
        // foreground call here would re-trigger the hook, which would
        // re-enqueue WindowFocusedEvent, which would call back into
        // focus(), ad infinitum. Each loop iteration also synthesizes
        // an Alt tap (see below), so a runaway echo storm mashes the
        // Alt key into the global input stream -- breaking
        // RegisterHotKey bindings and randomizing focus until the
        // daemon is killed. This guard is the i3/sway invariant: the
        // WM only asks the OS to do something the OS has not already
        // done.
        if(foreground == m_window)
        {
            return {};
        }

        // SetForegroundWindow respects a foreground-lock timeout that
        // rejects calls from processes not currently owning the
        // foreground. The documented workaround is to inject a brief
        // keystroke so Windows treats us as "user is active" and
        // grants foreground rights for ~5 seconds. We inject Alt
        // because it's the historical pick; the press+immediate-up
        // doesn't trigger menu activation. Failures are silent.
        //
        // CRITICAL: skip the injection when the user is physically
        // holding a hotkey modifier. Synthesizing an Alt-UP while
        // the real Alt is down convinces Windows the user released
        // it, breaking held-modifier chord repeat (the next Alt+Left
        // arrives as just "Left" and the user has to re-press Alt
        // for every action).
        const bool user_already_active = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0
                                      || (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0
                                      || (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0
                                      || (GetAsyncKeyState(VK_LWIN) & 0x8000) != 0
                                      || (GetAsyncKeyState(VK_RWIN) & 0x8000) != 0;
        if(!user_already_active)
        {
            std::array<INPUT, 2> inputs = {
                INPUT{
                    .type = INPUT_KEYBOARD,
                    .ki =
                        KEYBDINPUT{
                            .wVk = VK_MENU,
                            .wScan = 0,
                            .dwFlags = 0,
                            .time = 0,
                            .dwExtraInfo = 0,
                        },
                },
                INPUT{
                    .type = INPUT_KEYBOARD,
                    .ki =
                        KEYBDINPUT{
                            .wVk = VK_MENU,
                            .wScan = 0,
                            .dwFlags = KEYEVENTF_KEYUP,
                            .time = 0,
                            .dwExtraInfo = 0,
                        },
                },
            };
            static_cast<void>(
                SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT))
            );
        }

        BringWindowToTop(m_window);
        SetActiveWindow(m_window);
        SetFocus(m_window);
        if(SetForegroundWindow(m_window) == FALSE)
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
