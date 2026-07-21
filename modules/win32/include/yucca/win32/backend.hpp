#pragma once

#include "yucca/platform/backend.hpp"

#ifdef _WIN32

    #include <cstdint>
    #include <memory>
    #include <optional>
    #include <string>

namespace yucca::win32
{

/// Snapshot of Windows Virtual Desktop sync counters for latency investigation.
struct Win32VirtualDesktopDiagnostics final
{
    std::uint64_t sync_calls{};
    std::uint64_t desktop_switch_events{};
    std::uint64_t native_workspace_events{};
    std::uint64_t desktop_full_enumerations{};
    std::uint64_t desktop_cache_hits{};
    std::uint64_t desktop_moves_skipped{};
    std::uint64_t desktop_moves_attempted{};
    std::uint64_t desktop_move_failures{};
    std::uint64_t desktop_renames_attempted{};
    std::uint64_t desktop_renames_succeeded{};
    std::uint64_t desktop_renames_failed{};
    std::uint64_t last_sync_microseconds{};
    std::uint64_t last_ensure_microseconds{};
    std::uint64_t last_window_moves_microseconds{};
    std::uint64_t last_desktop_switch_microseconds{};
};

/// Windows desktop device used by the runtime backend contract.
class Win32Backend final
{
public:
    Win32Backend();
    ~Win32Backend();

    Win32Backend(const Win32Backend&) = delete;
    Win32Backend& operator=(const Win32Backend&) = delete;
    Win32Backend(Win32Backend&&) = delete;
    Win32Backend& operator=(Win32Backend&&) = delete;

    [[nodiscard]] std::expected<std::vector<platform::NativeWindowSnapshot>, platform::BackendError>
    enumerate_windows();

    [[nodiscard]] static std::
        expected<std::vector<platform::MonitorSnapshot>, platform::BackendError>
        enumerate_monitors();

    [[nodiscard]] std::
        expected<std::vector<platform::HotkeyRegistrationResult>, platform::BackendError>
        register_hotkeys(std::span<const platform::HotkeyBinding> bindings);

    [[nodiscard]] std::expected<std::vector<core::Event>, platform::BackendError> poll_events();

    [[nodiscard]] std::expected<platform::WorkspaceSyncReport, platform::BackendError>
    sync_workspaces(std::span<const platform::WorkspaceDesktopSnapshot> workspaces);

    [[nodiscard]] std::expected<std::optional<std::string>, platform::BackendError>
    current_native_workspace(std::span<const platform::WorkspaceDesktopSnapshot> workspaces);

    [[nodiscard]] std::expected<std::optional<std::string>, platform::BackendError>
    native_workspace_for_window(core::WindowId window);

    [[nodiscard]] std::expected<std::vector<platform::PlacementResult>, platform::BackendError>
    apply_layout(std::span<const core::Placement> placements, platform::LayoutApplyOptions options);

    [[nodiscard]] std::expected<void, platform::BackendError> focus_window(core::WindowId window);

    [[nodiscard]] std::expected<void, platform::BackendError> kill_window(core::WindowId window);

    [[nodiscard]] static std::expected<void, platform::BackendError> run_process(
        std::string_view command_line
    );

    /// Returns low-overhead counters for native desktop sync investigation.
    [[nodiscard]] Win32VirtualDesktopDiagnostics virtual_desktop_diagnostics() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace yucca::win32

#endif
