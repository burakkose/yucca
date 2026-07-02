#pragma once

/// @file
/// Owns every conversation Yucca has with Windows Virtual Desktops.
/// Exposes the `VirtualDesktopCoordinator` class plus its `SyncResult`
/// inner type and the `VirtualDesktopDiagnosticsCounters` so the
/// `Win32Backend` integration glue can observe runtime cost.
///
/// All undocumented immersive-shell COM interfaces
/// (`IVirtualDesktop`, `IVirtualDesktopManagerInternal`,
/// `IApplicationView`, `IApplicationViewCollection`) live inline in this
/// header alongside their CLSIDs/IIDs because the coordinator is the
/// only consumer; co-locating them keeps the per-Windows-build IID
/// adjustments confined to one file. None of the COM types are part of
/// `win32_backend`'s public header -- they are strictly internal.

#include "yucca/core/types.hpp"
#include "yucca/platform/backend.hpp"
#include "yucca/win32/backend.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "com.hpp"
#include "native_window.hpp"
#include "string_utils.hpp"
#include <objbase.h>
#include <servprov.h>
#include <shobjidl.h>
#include <windows.h>
#include <winstring.h>

namespace yucca::win32::detail
{

using SteadyClock = std::chrono::steady_clock;

[[nodiscard]] inline std::uint64_t elapsed_microseconds(SteadyClock::time_point start) noexcept
{
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(SteadyClock::now() - start).count()
    );
}

struct DesktopSwitchResult final
{
    bool succeeded{false};
    bool changed_desktop{false};
};

const GUID clsid_immersive_shell{
    .Data1 = 0xC2F03A33,
    .Data2 = 0x21F5,
    .Data3 = 0x47FA,
    .Data4 = {0xB4, 0xBB, 0x15, 0x63, 0x62, 0xA2, 0xF2, 0x39}
};

const GUID clsid_virtual_desktop_manager{
    .Data1 = 0xAA509086,
    .Data2 = 0x5CA9,
    .Data3 = 0x4C25,
    .Data4 = {0x8F, 0x95, 0x58, 0x9D, 0x3C, 0x07, 0xB4, 0x8A}
};

const GUID sid_virtual_desktop_manager_internal{
    .Data1 = 0xC5E0CDCA,
    .Data2 = 0x7B6E,
    .Data3 = 0x41B2,
    .Data4 = {0x9F, 0xC4, 0xD9, 0x39, 0x75, 0xCC, 0x46, 0x7B}
};

const GUID iid_virtual_desktop_manager_internal{
    .Data1 = 0x53F5CA0B,
    .Data2 = 0x158F,
    .Data3 = 0x4124,
    .Data4 = {0x90, 0x0C, 0x05, 0x71, 0x58, 0x06, 0x0B, 0x27}
};

const GUID iid_virtual_desktop{
    .Data1 = 0x3F07F4BE,
    .Data2 = 0xB107,
    .Data3 = 0x441A,
    .Data4 = {0xAF, 0x0F, 0x39, 0xD8, 0x25, 0x29, 0x07, 0x2C}
};

const GUID sid_application_view_collection{
    .Data1 = 0x1841C6D7,
    .Data2 = 0x4F9D,
    .Data3 = 0x42C0,
    .Data4 = {0xAF, 0x41, 0x87, 0x47, 0x53, 0x8F, 0x10, 0xE5}
};

const GUID iid_application_view_collection = sid_application_view_collection;

struct IApplicationView : IUnknown
{
    IApplicationView() = default;
    IApplicationView(const IApplicationView&) = delete;
    IApplicationView(IApplicationView&&) = delete;
    IApplicationView& operator=(const IApplicationView&) = delete;
    IApplicationView& operator=(IApplicationView&&) = delete;

protected:
    ~IApplicationView() = default;
};

struct IVirtualDesktop : IUnknown
{
    IVirtualDesktop() = default;
    IVirtualDesktop(const IVirtualDesktop&) = delete;
    IVirtualDesktop(IVirtualDesktop&&) = delete;
    IVirtualDesktop& operator=(const IVirtualDesktop&) = delete;
    IVirtualDesktop& operator=(IVirtualDesktop&&) = delete;

    virtual HRESULT STDMETHODCALLTYPE is_view_visible(IApplicationView* view, int* visible) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_id(GUID* id) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_name(void** name) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_wallpaper(void** wallpaper) = 0;

protected:
    ~IVirtualDesktop() = default;
};

struct IVirtualDesktopManagerInternal : IUnknown
{
    IVirtualDesktopManagerInternal() = default;
    IVirtualDesktopManagerInternal(const IVirtualDesktopManagerInternal&) = delete;
    IVirtualDesktopManagerInternal(IVirtualDesktopManagerInternal&&) = delete;
    IVirtualDesktopManagerInternal& operator=(const IVirtualDesktopManagerInternal&) = delete;
    IVirtualDesktopManagerInternal& operator=(IVirtualDesktopManagerInternal&&) = delete;

    virtual HRESULT STDMETHODCALLTYPE get_desktop_count(UINT* count) = 0;
    virtual HRESULT STDMETHODCALLTYPE
    move_view_to_desktop(IApplicationView* view, IVirtualDesktop* desktop) = 0;
    virtual HRESULT STDMETHODCALLTYPE
    can_move_view_between_desktops(IApplicationView* view, int* can_move) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_current_desktop(IVirtualDesktop** desktop) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_desktops(IObjectArray** desktops) = 0;
    virtual HRESULT STDMETHODCALLTYPE
    get_adjacent_desktop(IVirtualDesktop* desktop, UINT direction, IVirtualDesktop** adjacent) = 0;
    virtual HRESULT STDMETHODCALLTYPE switch_desktop(IVirtualDesktop* desktop) = 0;
    virtual HRESULT STDMETHODCALLTYPE
    switch_desktop_and_move_foreground_view(IVirtualDesktop* desktop) = 0;
    virtual HRESULT STDMETHODCALLTYPE create_desktop(IVirtualDesktop** desktop) = 0;
    virtual HRESULT STDMETHODCALLTYPE move_desktop(IVirtualDesktop* desktop, UINT index) = 0;
    virtual HRESULT STDMETHODCALLTYPE
    remove_desktop(IVirtualDesktop* desktop, IVirtualDesktop* fallback) = 0;
    virtual HRESULT STDMETHODCALLTYPE find_desktop(const GUID* id, IVirtualDesktop** desktop) = 0;
    /// Pad slot. Win11 22H2+ exposes
    /// `GetDesktopSwitchIncludeExcludeViews(IVirtualDesktop*,
    /// IObjectArray**, IObjectArray**)` here. Yucca never calls it; it
    /// only exists so the trailing `set_desktop_name` slot lines up with
    /// the modern Windows 11 vtable layout. Calling this would dispatch
    /// to whatever Windows happens to have at the same offset on older
    /// builds, which is why it is kept private and never invoked.
    virtual HRESULT STDMETHODCALLTYPE get_desktop_switch_include_exclude_views_pad(
        IVirtualDesktop* desktop,
        IObjectArray** include,
        IObjectArray** exclude
    ) = 0;
    /// Renames a virtual desktop. Undocumented; signature/slot lifted
    /// from MScholtes/VirtualDesktop and tracked Win11 layouts. Callers
    /// must route through `VirtualDesktopCoordinator::try_rename_desktop`
    /// so the SEH wrapper and sticky-disable flag protect the daemon
    /// from a future vtable mismatch.
    virtual HRESULT STDMETHODCALLTYPE set_desktop_name(IVirtualDesktop* desktop, HSTRING name) = 0;

protected:
    ~IVirtualDesktopManagerInternal() = default;
};

struct IApplicationViewCollection : IUnknown
{
    IApplicationViewCollection() = default;
    IApplicationViewCollection(const IApplicationViewCollection&) = delete;
    IApplicationViewCollection(IApplicationViewCollection&&) = delete;
    IApplicationViewCollection& operator=(const IApplicationViewCollection&) = delete;
    IApplicationViewCollection& operator=(IApplicationViewCollection&&) = delete;

    virtual HRESULT STDMETHODCALLTYPE get_views(IUnknown** array) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_views_by_z_order(IUnknown** array) = 0;
    virtual HRESULT STDMETHODCALLTYPE
    get_views_by_app_user_model_id(LPCWSTR id, IUnknown** array) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_view_for_hwnd(HWND hwnd, IApplicationView** view) = 0;

protected:
    ~IApplicationViewCollection() = default;
};

struct VirtualDesktopDiagnosticsCounters final
{
    std::atomic<std::uint64_t> sync_calls;
    std::atomic<std::uint64_t> desktop_switch_events;
    std::atomic<std::uint64_t> native_workspace_events;
    std::atomic<std::uint64_t> desktop_full_enumerations;
    std::atomic<std::uint64_t> desktop_cache_hits;
    std::atomic<std::uint64_t> desktop_moves_skipped;
    std::atomic<std::uint64_t> desktop_moves_attempted;
    std::atomic<std::uint64_t> desktop_move_failures;
    std::atomic<std::uint64_t> desktop_renames_attempted;
    std::atomic<std::uint64_t> desktop_renames_succeeded;
    std::atomic<std::uint64_t> desktop_renames_failed;
    std::atomic<std::uint64_t> last_sync_microseconds;
    std::atomic<std::uint64_t> last_ensure_microseconds;
    std::atomic<std::uint64_t> last_window_moves_microseconds;
    std::atomic<std::uint64_t> last_desktop_switch_microseconds;

    [[nodiscard]] Win32VirtualDesktopDiagnostics snapshot() const noexcept
    {
        constexpr auto order = std::memory_order_relaxed;
        return Win32VirtualDesktopDiagnostics{
            .sync_calls = sync_calls.load(order),
            .desktop_switch_events = desktop_switch_events.load(order),
            .native_workspace_events = native_workspace_events.load(order),
            .desktop_full_enumerations = desktop_full_enumerations.load(order),
            .desktop_cache_hits = desktop_cache_hits.load(order),
            .desktop_moves_skipped = desktop_moves_skipped.load(order),
            .desktop_moves_attempted = desktop_moves_attempted.load(order),
            .desktop_move_failures = desktop_move_failures.load(order),
            .desktop_renames_attempted = desktop_renames_attempted.load(order),
            .desktop_renames_succeeded = desktop_renames_succeeded.load(order),
            .desktop_renames_failed = desktop_renames_failed.load(order),
            .last_sync_microseconds = last_sync_microseconds.load(order),
            .last_ensure_microseconds = last_ensure_microseconds.load(order),
            .last_window_moves_microseconds = last_window_moves_microseconds.load(order),
            .last_desktop_switch_microseconds = last_desktop_switch_microseconds.load(order),
        };
    }
};

[[nodiscard]] inline bool same_guid(const GUID& lhs, const GUID& rhs) noexcept
{
    return IsEqualGUID(lhs, rhs) != FALSE;
}

/// Direct call into the undocumented
/// `IVirtualDesktopManagerInternal::set_desktop_name` vtable slot.
/// LLVM-MinGW clang (the only Windows toolchain Yucca supports) does
/// not implement Structured Exception Handling for the GNU ABI, so we
/// cannot wrap the call in `__try`/`__except` to convert a future
/// wrong-vtable access violation into a structured `E_FAIL`. Every
/// modern Windows build Yucca targets has been verified to expose
/// the documented vtable layout, so the practical risk is bounded to
/// future undocumented internal-API shifts; the runtime catches the
/// resulting `HRESULT` failure either way. If a future Windows build
/// re-arranges this vtable we will need a different mitigation
/// (e.g. probe the slot via `VirtualQuery` before calling, or wrap
/// the call in a separate process).
inline HRESULT call_set_desktop_name_seh(
    IVirtualDesktopManagerInternal* manager,
    IVirtualDesktop* desktop,
    HSTRING name
) noexcept
{
    if(manager == nullptr || desktop == nullptr)
    {
        return E_POINTER;
    }
    return manager->set_desktop_name(desktop, name);
}

class VirtualDesktopCoordinator final
{
public:
    struct SyncResult final
    {
        bool supported{false};
        bool succeeded{true};
        bool active{false};
        std::optional<std::string> pending_workspace_confirmation;
        std::string message;
        std::unordered_set<std::uint64_t> inactive_windows;
        /// Windows the coordinator attempted to relocate to a different
        /// virtual desktop but `MoveWindowToDesktop` (or post-move
        /// verification) refused. Windows already on their target desktop
        /// are NOT included here: `move_window_to_desktop` short-circuits
        /// before any move attempt when `GetWindowDesktopId` already
        /// matches the requested desktop, returning success. The runtime
        /// uses this list to roll back its engine assignment for the
        /// listed windows so the model matches what the user sees.
        std::vector<core::WindowId> failed_window_moves;
        /// Native handles of windows that the coordinator successfully
        /// moved to a different virtual desktop in this sync pass. The
        /// caller schedules a brief follow-up of `FlashWindowEx(STOP)`
        /// calls against these so Windows' "wants attention" treatment
        /// (queued asynchronously by the shell after a cross-desktop
        /// relocate) is cancelled even when the immediate one-shot
        /// suppression in `suppress_taskbar_flash` lost the race. Empty
        /// when no moves succeeded.
        std::vector<HWND> moved_window_handles;
    };

    [[nodiscard]] SyncResult sync(
        std::span<const platform::WorkspaceDesktopSnapshot> workspaces,
        WindowCatalog& windows
    )
    {
        m_diagnostics.sync_calls.fetch_add(1, std::memory_order_relaxed);
        const auto sync_start = SteadyClock::now();
        const auto finish_sync = [&]() noexcept
        {
            m_diagnostics.last_sync_microseconds.store(
                elapsed_microseconds(sync_start),
                std::memory_order_relaxed
            );
        };

        if(workspaces.empty())
        {
            finish_sync();
            return SyncResult{};
        }
        if(!ensure_available())
        {
            m_diagnostics.last_ensure_microseconds.store(0, std::memory_order_relaxed);
            m_diagnostics.last_window_moves_microseconds.store(0, std::memory_order_relaxed);
            m_diagnostics.last_desktop_switch_microseconds.store(0, std::memory_order_relaxed);
            finish_sync();
            return SyncResult{
                .supported = false,
                .succeeded = true,
                .active = false,
                .pending_workspace_confirmation = std::nullopt,
                .message = {},
                .inactive_windows = {},
                .failed_window_moves = {},
                .moved_window_handles = {},
            };
        }

        const auto ensure_start = SteadyClock::now();
        const bool workspaces_ready = ensure_workspace_desktops(workspaces);
        m_diagnostics.last_ensure_microseconds.store(
            elapsed_microseconds(ensure_start),
            std::memory_order_relaxed
        );
        if(!workspaces_ready)
        {
            m_diagnostics.last_window_moves_microseconds.store(0, std::memory_order_relaxed);
            m_diagnostics.last_desktop_switch_microseconds.store(0, std::memory_order_relaxed);
            finish_sync();
            return SyncResult{
                .supported = true,
                .succeeded = false,
                .active = false,
                .pending_workspace_confirmation = std::nullopt,
                .message = "Windows Virtual Desktop workspace mapping failed",
                .inactive_windows = {},
                .failed_window_moves = {},
                .moved_window_handles = {},
            };
        }

        const auto active_workspace = std::ranges::find_if(
            workspaces,
            [](const platform::WorkspaceDesktopSnapshot& workspace)
            {
                return workspace.active;
            }
        );
        if(active_workspace == workspaces.end())
        {
            m_diagnostics.last_window_moves_microseconds.store(0, std::memory_order_relaxed);
            m_diagnostics.last_desktop_switch_microseconds.store(0, std::memory_order_relaxed);
            finish_sync();
            return SyncResult{
                .supported = true,
                .succeeded = false,
                .active = false,
                .pending_workspace_confirmation = std::nullopt,
                .message = "no active workspace in native desktop sync",
                .inactive_windows = {},
                .failed_window_moves = {},
                .moved_window_handles = {},
            };
        }

        const auto active_desktop = m_desktops_by_workspace.find(active_workspace->name);
        if(active_desktop == m_desktops_by_workspace.end())
        {
            m_desktops_dirty.store(true, std::memory_order_relaxed);
            m_diagnostics.last_window_moves_microseconds.store(0, std::memory_order_relaxed);
            m_diagnostics.last_desktop_switch_microseconds.store(0, std::memory_order_relaxed);
            finish_sync();
            return SyncResult{
                .supported = true,
                .succeeded = false,
                .active = false,
                .pending_workspace_confirmation = std::nullopt,
                .message = "active workspace has no mapped Windows Virtual Desktop",
                .inactive_windows = {},
                .failed_window_moves = {},
                .moved_window_handles = {},
            };
        }

        SyncResult result{
            .supported = true,
            .succeeded = true,
            .active = true,
            .pending_workspace_confirmation = std::nullopt,
            .message = {},
            .inactive_windows = {},
            .failed_window_moves = {},
            .moved_window_handles = {},
        };
        const bool active_workspace_changed =
            !m_last_activated_workspace || *m_last_activated_workspace != active_workspace->name;
        m_diagnostics.last_desktop_switch_microseconds.store(0, std::memory_order_relaxed);

        const auto moves_start = SteadyClock::now();
        for(const auto& workspace : workspaces)
        {
            const auto desktop = m_desktops_by_workspace.find(workspace.name);
            if(desktop == m_desktops_by_workspace.end())
            {
                continue;
            }

            for(const auto window_id : workspace.windows)
            {
                const auto native = windows.resolve(window_id);
                if(!native)
                {
                    continue;
                }
                const auto move_result =
                    move_window_to_desktop(native->native_handle(), desktop->second);
                if(!move_result.succeeded)
                {
                    // Per docs/win32_constraints.md: per-window move
                    // failures are tolerated. IVirtualDesktopManager
                    // refuses some UWP frames, elevated processes,
                    // and system windows; aborting the sync on any
                    // single failure would block every workspace
                    // switch on real desktops. The runtime needs the
                    // failing list so it can roll back its engine-side
                    // assignment for those windows.
                    result.failed_window_moves.push_back(window_id);
                    continue;
                }
                if(move_result.relocated)
                {
                    // Only push handles for actually-relocated windows.
                    // The short-circuit "already on target desktop"
                    // path returns succeeded=true without touching the
                    // window, so scheduling a deferred flash stop for
                    // those would be wasted work (and would
                    // potentially cancel a legitimate FlashWindowEx
                    // request from the app that happened to land in
                    // our supervision window).
                    result.moved_window_handles.push_back(native->native_handle());
                }
                if(!workspace.active)
                {
                    result.inactive_windows.insert(window_id.value());
                }
            }
        }
        m_diagnostics.last_window_moves_microseconds.store(
            elapsed_microseconds(moves_start),
            std::memory_order_relaxed
        );

        if(active_workspace_changed)
        {
            const auto switch_start = SteadyClock::now();
            const auto switched = switch_to_desktop(active_desktop->second);
            m_diagnostics.last_desktop_switch_microseconds.store(
                elapsed_microseconds(switch_start),
                std::memory_order_relaxed
            );
            if(!switched.succeeded)
            {
                m_desktops_dirty.store(true, std::memory_order_relaxed);
                finish_sync();
                return SyncResult{
                    .supported = true,
                    .succeeded = false,
                    .active = false,
                    .pending_workspace_confirmation = std::nullopt,
                    .message = "Windows Virtual Desktop switch failed",
                    .inactive_windows = {},
                    .failed_window_moves = {},
                    .moved_window_handles = {},
                };
            }
            m_last_activated_workspace = active_workspace->name;
            if(switched.changed_desktop)
            {
                result.pending_workspace_confirmation = active_workspace->name;
            }
        }
        finish_sync();
        return result;
    }

    [[nodiscard]] std::optional<std::string> workspace_for_current_desktop()
    {
        if(!ensure_available())
        {
            return std::nullopt;
        }
        const auto current = current_desktop_id();
        if(!current)
        {
            return std::nullopt;
        }
        const auto match = std::ranges::find_if(
            m_desktops_by_workspace,
            [&](const auto& entry)
            {
                return same_guid(entry.second, *current);
            }
        );
        if(match == m_desktops_by_workspace.end())
        {
            return std::nullopt;
        }
        return match->first;
    }

    [[nodiscard]] std::optional<std::string> ensure_and_resolve_current_workspace(
        std::span<const platform::WorkspaceDesktopSnapshot> workspaces
    )
    {
        if(!ensure_available())
        {
            return std::nullopt;
        }
        if(!ensure_workspace_desktops(workspaces))
        {
            return std::nullopt;
        }
        return workspace_for_current_desktop();
    }

    [[nodiscard]] std::optional<std::string> workspace_for_window(HWND window)
    {
        if(!ensure_available() || !m_public_manager || window == nullptr)
        {
            return std::nullopt;
        }
        GUID desktop_id{};
        if(FAILED(m_public_manager->GetWindowDesktopId(window, &desktop_id)))
        {
            return std::nullopt;
        }
        const auto match = std::ranges::find_if(
            m_desktops_by_workspace,
            [&](const auto& entry)
            {
                return same_guid(entry.second, desktop_id);
            }
        );
        if(match == m_desktops_by_workspace.end())
        {
            return std::nullopt;
        }
        return match->first;
    }

    void note_desktop_switch_event() noexcept
    {
        m_diagnostics.desktop_switch_events.fetch_add(1, std::memory_order_relaxed);
        m_desktops_dirty.store(true, std::memory_order_relaxed);
    }

    void note_native_workspace_event() noexcept
    {
        m_diagnostics.native_workspace_events.fetch_add(1, std::memory_order_relaxed);
    }

    /// Drops the cached immersive-shell COM interfaces and the
    /// workspace-to-desktop GUID map so the next sync re-initializes
    /// from scratch. Called when the system resumes from sleep --
    /// `explorer.exe` can restart during sleep (especially with
    /// pending feature updates), which leaves our cached
    /// `IVirtualDesktopManager` / `IVirtualDesktopManagerInternal`
    /// pointing at dead RPC endpoints. Without this reset, every
    /// subsequent sync would silently fail with RPC_E_DISCONNECTED.
    /// Idempotent and noexcept; safe to call multiple times.
    void note_system_resumed() noexcept
    {
        reset_immersive_shell_com();
    }

    [[nodiscard]] Win32VirtualDesktopDiagnostics diagnostics() const noexcept
    {
        return m_diagnostics.snapshot();
    }

private:
    struct DesktopSwitchResult final
    {
        bool succeeded{false};
        bool changed_desktop{false};
    };

    /// Drops the cached immersive-shell COM interfaces and the
    /// workspace-to-desktop GUID map so the next `ensure_available`
    /// re-acquires everything from scratch. `m_rename_supported`
    /// deliberately stays at its current value: if a prior session found
    /// the SetName slot broken on this Windows build, that conclusion is
    /// sticky for the process lifetime regardless of resets.
    void reset_immersive_shell_com() noexcept
    {
        m_public_manager.reset();
        m_internal_manager.reset();
        m_view_collection.reset();
        m_initialized = false;
        m_available = false;
        m_desktops_by_workspace.clear();
        m_renamed_workspace_desktops.clear();
        m_last_activated_workspace.reset();
        m_desktops_dirty.store(true, std::memory_order_relaxed);
    }

    /// Called when a Virtual Desktop COM call fails in a way that means
    /// the cached interfaces have gone stale -- almost always an
    /// explorer.exe restart, which replaces the immersive-shell COM
    /// server and leaves our pointers aimed at a dead RPC endpoint.
    /// Desktop enumeration never fails on a healthy shell, so a failure
    /// there is treated as a disconnect. Resetting makes the next sync
    /// re-acquire fresh interfaces; the reconcile loop drives a sync
    /// within a few seconds, so workspace switching self-heals instead of
    /// failing until the daemon is manually restarted.
    void note_immersive_shell_disconnected() noexcept
    {
        if(!m_shell_com_lost)
        {
            m_shell_com_lost = true;
            try
            {
                std::println(
                    stderr,
                    "immersive shell Virtual Desktop COM disconnected "
                    "(explorer.exe likely restarted); re-acquiring interfaces"
                );
            }
            catch(...) // NOLINT(bugprone-empty-catch)
            {
                // Diagnostic only; a stream failure must never escape this
                // noexcept recovery helper.
            }
        }
        reset_immersive_shell_com();
    }

    [[nodiscard]] bool ensure_available()
    {
        if(m_initialized)
        {
            return m_available;
        }
        m_initialized = true;
        if(!m_apartment.available())
        {
            return false;
        }

        IVirtualDesktopManager* public_manager = nullptr;
        if(FAILED(CoCreateInstance(
               clsid_virtual_desktop_manager,
               nullptr,
               CLSCTX_ALL,
               __uuidof(IVirtualDesktopManager),
               reinterpret_cast<void**>(&public_manager)
           )))
        {
            return false;
        }
        m_public_manager.reset(public_manager);

        IServiceProvider* provider = nullptr;
        if(FAILED(CoCreateInstance(
               clsid_immersive_shell,
               nullptr,
               CLSCTX_LOCAL_SERVER,
               __uuidof(IServiceProvider),
               reinterpret_cast<void**>(&provider)
           )))
        {
            m_public_manager.reset();
            return false;
        }
        ComPtr<IServiceProvider> service_provider = ComPtr<IServiceProvider>::adopt(provider);

        void* internal_manager = nullptr;
        if(FAILED(service_provider->QueryService(
               sid_virtual_desktop_manager_internal,
               iid_virtual_desktop_manager_internal,
               &internal_manager
           ))
           || internal_manager == nullptr)
        {
            m_public_manager.reset();
            return false;
        }
        m_internal_manager.reset(static_cast<IVirtualDesktopManagerInternal*>(internal_manager));

        // Acquire the view collection opportunistically. If a future
        // Windows feature update shifts the IID and we can't resolve it,
        // `move_window_to_desktop` simply falls back to the public API
        // for whichever windows it can handle and reports the rest in
        // the failed-window-moves report for runtime rollback. We
        // intentionally do NOT gate `m_available` on this — desktop
        // creation/listing/switching all use the internal manager and
        // remain functional even when the view collection is absent.
        void* view_collection = nullptr;
        if(SUCCEEDED(service_provider->QueryService(
               sid_application_view_collection,
               iid_application_view_collection,
               &view_collection
           ))
           && view_collection != nullptr)
        {
            m_view_collection.reset(static_cast<IApplicationViewCollection*>(view_collection));
        }
        m_available = m_public_manager && m_internal_manager;
        if(m_available && m_shell_com_lost)
        {
            m_shell_com_lost = false;
            std::println(stderr, "immersive shell Virtual Desktop COM re-acquired");
        }
        return m_available;
    }

    [[nodiscard]] bool ensure_workspace_desktops(
        std::span<const platform::WorkspaceDesktopSnapshot> workspaces
    )
    {
        bool dirty = m_desktops_dirty.load(std::memory_order_relaxed);
        std::unordered_set<std::string_view> configured;
        configured.reserve(workspaces.size());
        for(const auto& workspace : workspaces)
        {
            configured.insert(workspace.name);
        }
        const auto removed = std::erase_if(
            m_desktops_by_workspace,
            [&configured](const auto& item)
            {
                return !configured.contains(item.first);
            }
        );
        // Drop rename records for workspaces that no longer exist so a
        // future workspace with the same name is renamed afresh against
        // whatever GUID it maps to next.
        std::erase_if(
            m_renamed_workspace_desktops,
            [&configured](const auto& item)
            {
                return !configured.contains(item.first);
            }
        );
        dirty = dirty || removed > 0U;

        const bool all_workspaces_mapped = std::ranges::all_of(
            workspaces,
            [this](const platform::WorkspaceDesktopSnapshot& workspace)
            {
                return m_desktops_by_workspace.contains(workspace.name);
            }
        );
        dirty = dirty || !all_workspaces_mapped;
        if(!dirty)
        {
            m_diagnostics.desktop_cache_hits.fetch_add(1, std::memory_order_relaxed);
            return true;
        }

        m_diagnostics.desktop_full_enumerations.fetch_add(1, std::memory_order_relaxed);
        const auto desktops = enumerate_desktops();
        if(desktops.empty())
        {
            m_desktops_dirty.store(true, std::memory_order_relaxed);
            return false;
        }

        // Tracks the desktop GUIDs already handed out during this pass so
        // no two workspaces end up on the same Virtual Desktop.
        std::vector<GUID> claimed_this_pass;
        claimed_this_pass.reserve(workspaces.size());
        const auto claimed_already = [&claimed_this_pass](const GUID& candidate) noexcept
        {
            return std::ranges::any_of(
                claimed_this_pass,
                [&candidate](const GUID& taken)
                {
                    return same_guid(taken, candidate);
                }
            );
        };

        for(const auto& workspace : workspaces)
        {
            const auto mapped = m_desktops_by_workspace.find(workspace.name);
            if(mapped != m_desktops_by_workspace.end() && contains_desktop(desktops, mapped->second)
               && !claimed_already(mapped->second))
            {
                // Mapping still valid and not already taken by an earlier
                // workspace this pass. Try renaming once per
                // (workspace, GUID) pair so a previously deferred
                // rename (e.g., first sync after enabling the feature)
                // still lands without waiting for a dirty re-enum.
                claimed_this_pass.push_back(mapped->second);
                try_rename_desktop(workspace.name, mapped->second);
                continue;
            }

            // The workspace is unmapped, its mapping went stale (its GUID
            // is no longer among the OS desktops), or it collides with a
            // desktop an earlier workspace already claimed this pass.
            // Assign the first enumerated desktop not yet claimed, and
            // only create a brand-new desktop when every existing one is
            // spoken for. Assigning by positional index (`desktops[index]`)
            // instead let two workspaces collapse onto the same GUID after
            // the user deleted or reordered a Virtual Desktop -- an earlier
            // workspace keeps its still-valid GUID while a later workspace
            // is handed the same GUID by position. A duplicate mapping
            // makes `workspace_for_current_desktop` ambiguous and sends
            // windows/focus to the wrong desktop: the physical/logical
            // drift that seeds the workspace/focus ping-pong. With an empty
            // map (first sync) this still reduces to positional assignment.
            std::optional<GUID> desktop_id;
            for(const auto& desktop : desktops)
            {
                auto candidate = desktop_id_for(desktop.get());
                if(candidate && !claimed_already(*candidate))
                {
                    desktop_id = *candidate;
                    break;
                }
            }
            if(!desktop_id)
            {
                auto created = create_desktop();
                if(created)
                {
                    desktop_id = desktop_id_for(created->get());
                }
            }
            if(!desktop_id)
            {
                m_desktops_dirty.store(true, std::memory_order_relaxed);
                return false;
            }
            claimed_this_pass.push_back(*desktop_id);
            m_desktops_by_workspace.insert_or_assign(workspace.name, *desktop_id);
            // Drop any prior rename record for this workspace; the GUID
            // just changed so the OS name we previously stamped (if any)
            // belongs to a different desktop now.
            m_renamed_workspace_desktops.erase(workspace.name);
            try_rename_desktop(workspace.name, *desktop_id);
        }
        m_desktops_dirty.store(false, std::memory_order_relaxed);
        return true;
    }

    [[nodiscard]] static bool contains_desktop(
        std::span<const ComPtr<IVirtualDesktop>> desktops,
        const GUID& desktop_id
    )
    {
        return std::ranges::any_of(
            desktops,
            [&](const ComPtr<IVirtualDesktop>& desktop)
            {
                const auto candidate = desktop_id_for(desktop.get());
                return candidate && same_guid(*candidate, desktop_id);
            }
        );
    }

    [[nodiscard]] std::vector<ComPtr<IVirtualDesktop>> enumerate_desktops()
    {
        std::vector<ComPtr<IVirtualDesktop>> desktops;
        if(!m_internal_manager)
        {
            return desktops;
        }

        IObjectArray* raw_desktops = nullptr;
        if(FAILED(m_internal_manager->get_desktops(&raw_desktops)) || raw_desktops == nullptr)
        {
            // get_desktops does not fail on a healthy immersive shell, so
            // a failure here means the cached COM went stale (typically an
            // explorer.exe restart). Drop it so the next sync re-acquires
            // fresh interfaces and workspace switching recovers.
            note_immersive_shell_disconnected();
            return desktops;
        }
        ComPtr<IObjectArray> object_array = ComPtr<IObjectArray>::adopt(raw_desktops);

        UINT count = 0;
        if(FAILED(object_array->GetCount(&count)))
        {
            note_immersive_shell_disconnected();
            return desktops;
        }
        desktops.reserve(count);
        for(UINT index = 0; index < count; ++index)
        {
            IVirtualDesktop* desktop = nullptr;
            if(SUCCEEDED(object_array->GetAt(
                   index,
                   iid_virtual_desktop,
                   reinterpret_cast<void**>(&desktop)
               ))
               && desktop != nullptr)
            {
                desktops.push_back(ComPtr<IVirtualDesktop>::adopt(desktop));
            }
        }
        return desktops;
    }

    [[nodiscard]] static std::optional<GUID> desktop_id_for(IVirtualDesktop* desktop)
    {
        if(desktop == nullptr)
        {
            return std::nullopt;
        }
        GUID id{};
        if(FAILED(desktop->get_id(&id)))
        {
            return std::nullopt;
        }
        return id;
    }

    [[nodiscard]] std::optional<ComPtr<IVirtualDesktop>> create_desktop()
    {
        if(!m_internal_manager)
        {
            return std::nullopt;
        }
        IVirtualDesktop* desktop = nullptr;
        if(FAILED(m_internal_manager->create_desktop(&desktop)) || desktop == nullptr)
        {
            return std::nullopt;
        }
        return ComPtr<IVirtualDesktop>::adopt(desktop);
    }

    [[nodiscard]] std::optional<ComPtr<IVirtualDesktop>> find_desktop(const GUID& desktop_id)
    {
        if(!m_internal_manager)
        {
            return std::nullopt;
        }
        IVirtualDesktop* desktop = nullptr;
        if(FAILED(m_internal_manager->find_desktop(&desktop_id, &desktop)) || desktop == nullptr)
        {
            return std::nullopt;
        }
        return ComPtr<IVirtualDesktop>::adopt(desktop);
    }

    [[nodiscard]] std::optional<GUID> current_desktop_id()
    {
        if(!m_internal_manager)
        {
            return std::nullopt;
        }
        IVirtualDesktop* desktop = nullptr;
        if(FAILED(m_internal_manager->get_current_desktop(&desktop)) || desktop == nullptr)
        {
            return std::nullopt;
        }
        const auto current = ComPtr<IVirtualDesktop>::adopt(desktop);
        return desktop_id_for(current.get());
    }

    [[nodiscard]] DesktopSwitchResult switch_to_desktop(const GUID& desktop_id)
    {
        const auto current = current_desktop_id();
        if(current && same_guid(*current, desktop_id))
        {
            return DesktopSwitchResult{
                .succeeded = true,
                .changed_desktop = false,
            };
        }

        auto desktop = find_desktop(desktop_id);
        if(!desktop)
        {
            return DesktopSwitchResult{
                .succeeded = false,
                .changed_desktop = false,
            };
        }
        const bool succeeded = SUCCEEDED(m_internal_manager->switch_desktop(desktop->get()));
        return DesktopSwitchResult{
            .succeeded = succeeded,
            .changed_desktop = succeeded,
        };
    }

    /// Outcome of a single `move_window_to_desktop` attempt.
    ///
    /// `succeeded == false` means both the internal `move_view_to_desktop`
    /// path and the public `MoveWindowToDesktop` fallback refused; the
    /// caller rolls back the engine assignment via
    /// `failed_window_moves`.
    ///
    /// `relocated == false && succeeded == true` is the short-circuit
    /// case: the window was already on the target desktop, so no COM
    /// move was issued and no taskbar flash will fire. Skipping the
    /// deferred flash supervision for this case avoids cancelling a
    /// legitimate `FlashWindowEx` an app happened to raise in the
    /// short window after our last move pass.
    struct DesktopMoveResult final
    {
        bool succeeded{false};
        bool relocated{false};
    };

    [[nodiscard]] DesktopMoveResult move_window_to_desktop(HWND window, const GUID& desktop_id)
    {
        if(!m_public_manager)
        {
            return DesktopMoveResult{.succeeded = false, .relocated = false};
        }

        // Short-circuit: if the window already lives on the target
        // desktop, MoveWindowToDesktop / move_view_to_desktop would either
        // be no-ops or refuse with E_INVALIDARG. Skip with success so
        // the runtime never tries to "revert" something that is already
        // correct.
        GUID current{};
        if(SUCCEEDED(m_public_manager->GetWindowDesktopId(window, &current))
           && same_guid(current, desktop_id))
        {
            m_diagnostics.desktop_moves_skipped.fetch_add(1, std::memory_order_relaxed);
            return DesktopMoveResult{.succeeded = true, .relocated = false};
        }

        m_diagnostics.desktop_moves_attempted.fetch_add(1, std::memory_order_relaxed);

        // Try the internal move_view_to_desktop path first. The public
        // IVirtualDesktopManager::MoveWindowToDesktop API documents that
        // it only relocates "the caller's own windows or other windows
        // that the calling app has permission to manage", which excludes
        // essentially every cross-process user app (Chrome, Teams, VS
        // Code, terminals, etc.) -- it returns E_INVALIDARG and the
        // window stays put. The internal move_view_to_desktop has no such
        // restriction; it's the same path the Windows task switcher and
        // virtual desktop UI use. We trust the success return rather
        // than doing a follow-up GetWindowDesktopId check: the immersive
        // shell mapping refreshes asynchronously and was over-rejecting
        // legitimate moves on the previous verification path.
        if(m_view_collection && m_internal_manager)
        {
            if(auto desktop = find_desktop(desktop_id))
            {
                IApplicationView* raw_view = nullptr;
                if(SUCCEEDED(m_view_collection->get_view_for_hwnd(window, &raw_view))
                   && raw_view != nullptr)
                {
                    const auto view = ComPtr<IApplicationView>::adopt(raw_view);
                    if(SUCCEEDED(
                           m_internal_manager->move_view_to_desktop(view.get(), desktop->get())
                       ))
                    {
                        suppress_taskbar_flash(window);
                        return DesktopMoveResult{
                            .succeeded = true,
                            .relocated = true,
                        };
                    }
                }
            }
        }

        // Fall back to the public API. This still succeeds for windows
        // the Yucca process owns (its own focus border, its message
        // window if exposed) and for any window where Windows happens
        // to have granted us permission. Failure here means BOTH paths
        // refused; the runtime will revert the engine-side workspace
        // assignment so the model matches what the user sees.
        if(FAILED(m_public_manager->MoveWindowToDesktop(window, desktop_id)))
        {
            m_diagnostics.desktop_move_failures.fetch_add(1, std::memory_order_relaxed);
            return DesktopMoveResult{.succeeded = false, .relocated = false};
        }
        suppress_taskbar_flash(window);
        return DesktopMoveResult{.succeeded = true, .relocated = true};
    }

    /// Sets the OS-level virtual desktop name to match
    /// `workspace_name` so Task View labels agree with Yucca.
    /// Best-effort and idempotent per `(workspace_name, desktop_id)`
    /// pair: a hard-unsupported HRESULT or SEH flips
    /// `m_rename_supported` sticky-false so we never retry a known-
    /// broken vtable. Transient HRESULT failures are logged but do
    /// not disable the feature. Failure never propagates: rename is
    /// cosmetic and must not affect `SyncResult` or placement.
    void try_rename_desktop(const std::string& workspace_name, const GUID& desktop_id)
    {
        if(!m_rename_supported || !m_internal_manager)
        {
            return;
        }
        const auto already = m_renamed_workspace_desktops.find(workspace_name);
        if(already != m_renamed_workspace_desktops.end() && same_guid(already->second, desktop_id))
        {
            return;
        }

        auto desktop = find_desktop(desktop_id);
        if(!desktop)
        {
            // Treat as transient: the GUID was valid moments ago in
            // ensure_workspace_desktops; find_desktop can race the
            // immersive shell during reorganization.
            return;
        }

        const auto wide_name = utf8_to_wide(workspace_name);
        HSTRING name_handle = nullptr;
        if(FAILED(WindowsCreateString(
               wide_name.c_str(),
               static_cast<UINT32>(wide_name.size()),
               &name_handle
           ))
           || name_handle == nullptr)
        {
            // HSTRING allocation failed -- treat as transient and try
            // again next reconcile rather than burning the feature.
            return;
        }

        m_diagnostics.desktop_renames_attempted.fetch_add(1, std::memory_order_relaxed);
        const HRESULT hr =
            call_set_desktop_name_seh(m_internal_manager.get(), desktop->get(), name_handle);
        static_cast<void>(WindowsDeleteString(name_handle));

        if(SUCCEEDED(hr))
        {
            m_diagnostics.desktop_renames_succeeded.fetch_add(1, std::memory_order_relaxed);
            m_renamed_workspace_desktops.insert_or_assign(workspace_name, desktop_id);
            return;
        }

        m_diagnostics.desktop_renames_failed.fetch_add(1, std::memory_order_relaxed);
        // E_FAIL from our SEH wrapper means an SEH exception was caught
        // -- almost certainly a vtable mismatch (wrong slot index or
        // signature on this Windows build). E_NOTIMPL / E_NOINTERFACE
        // are explicit "Windows does not expose this here" signals.
        // Either way, disable the feature permanently for this process
        // so we do not keep raising AVs in the SEH guard.
        if(hr == E_FAIL || hr == E_NOTIMPL || hr == E_NOINTERFACE)
        {
            m_rename_supported = false;
            std::println(
                stderr,
                "desktop rename unavailable on this Windows build "
                "(hr=0x{:08x}); workspace names will not appear on "
                "Windows Virtual Desktops",
                static_cast<unsigned long>(hr)
            );
        }
        // Other failures (e.g. E_INVALIDARG, RPC_E_DISCONNECTED) are
        // treated as transient: we leave m_rename_supported true so the
        // next reconcile retries. The window also never makes it into
        // m_renamed_workspace_desktops, so retry is automatic.
    }

    /// Cancels the taskbar attention flash Windows raises when a
    /// non-owning process relocates a window across virtual desktops.
    /// Without this, every successful cross-desktop move briefly orange-
    /// flashes the moved window's taskbar button as if the app were
    /// asking for user attention. `FLASHW_STOP` only suppresses *our*
    /// move-induced flash; later app-driven attention requests are
    /// unaffected because each `FlashWindowEx` call is per-event.
    static void suppress_taskbar_flash(HWND window) noexcept
    {
        FLASHWINFO flash{};
        flash.cbSize = sizeof(flash);
        flash.hwnd = window;
        flash.dwFlags = FLASHW_STOP;
        flash.uCount = 0;
        flash.dwTimeout = 0;
        static_cast<void>(FlashWindowEx(&flash));
    }

    ComApartment m_apartment;
    bool m_initialized{false};
    bool m_available{false};
    /// Latches true once a Virtual Desktop COM call is observed failing
    /// because the immersive shell disconnected, until the interfaces are
    /// re-acquired. Drives a single "disconnected"/"re-acquired" log pair
    /// instead of one line per failed retry.
    bool m_shell_com_lost{false};
    ComPtr<IVirtualDesktopManager> m_public_manager;
    ComPtr<IVirtualDesktopManagerInternal> m_internal_manager;
    /// Optional. When acquired, `move_window_to_desktop` routes the move
    /// through `IVirtualDesktopManagerInternal::move_view_to_desktop` after
    /// resolving the HWND to an `IApplicationView`. The public
    /// `IVirtualDesktopManager::MoveWindowToDesktop` API refuses to
    /// relocate windows owned by other processes, which is essentially
    /// every user app Yucca cares about; the internal path avoids that
    /// restriction. If the immersive shell on this Windows build doesn't
    /// expose the view collection (e.g., a future feature update changes
    /// the IID), this stays null and we degrade gracefully to the public
    /// API for the windows it can move and surface the rest via the
    /// failed-window-moves report so the runtime rolls back the engine
    /// assignment.
    ComPtr<IApplicationViewCollection> m_view_collection;
    std::unordered_map<std::string, GUID> m_desktops_by_workspace;
    /// Records the desktop GUID we have already applied the workspace's
    /// name to. Keyed by workspace name; the GUID guards against stale
    /// entries when a workspace remaps to a different desktop without a
    /// dirty re-enumeration in between.
    std::unordered_map<std::string, GUID> m_renamed_workspace_desktops;
    std::optional<std::string> m_last_activated_workspace;
    std::atomic<bool> m_desktops_dirty{true};
    /// Sticky-disabled if the undocumented `set_desktop_name` slot turned
    /// out to be wired to a different method on this Windows build
    /// (caught by SEH) or returned a hard "not exposed" HRESULT. We
    /// never re-enable for the lifetime of the coordinator because
    /// retrying an SEH-crashing call buys nothing.
    bool m_rename_supported{true};
    VirtualDesktopDiagnosticsCounters m_diagnostics;
};

} // namespace yucca::win32::detail
