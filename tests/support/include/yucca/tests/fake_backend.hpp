#pragma once

/// @file
/// Header-only fake backend that satisfies the `yucca::platform::BackendLike`
/// concept for use across `tests/core/`, `tests/e2e/`, and future test
/// binaries.
///
/// The fake backend exposes its mutable `FakeBackendState` so test bodies can
/// inject snapshots, queue events, and assert on call logs without going
/// through any production wiring. It is intentionally inline-defined so it can
/// be included by header-only test sources.

#include "yucca/core/error.hpp"
#include "yucca/core/event.hpp"
#include "yucca/core/types.hpp"
#include "yucca/platform/backend.hpp"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace yucca::tests
{

/// Mutable scenario state used by `FakeBackend`.
///
/// Tests construct a backend, optionally seed `windows` / `monitors`, then
/// either drive the controller and observe the recorded fields or queue
/// `Event`s onto `queued_events` for the controller to consume on the next
/// `run_once` call.
struct FakeBackendState final
{
    std::vector<yucca::platform::NativeWindowSnapshot> windows;
    std::vector<yucca::platform::MonitorSnapshot> monitors;
    std::vector<yucca::platform::HotkeyBinding> registered_hotkeys;
    std::vector<yucca::platform::WorkspaceDesktopSnapshot> synced_workspaces;
    std::vector<std::vector<yucca::platform::WorkspaceDesktopSnapshot>> synced_workspace_batches;
    std::vector<yucca::core::Placement> applied_placements;
    std::vector<std::vector<yucca::core::Placement>> applied_layout_batches;
    std::vector<std::string> call_log;
    std::vector<yucca::core::WindowId> focused_windows;
    std::vector<yucca::core::WindowId> killed_windows;
    std::vector<std::string> launched_processes;
    std::vector<yucca::core::Event> queued_events;
    /// Windows the next `sync_workspaces` call should report as failed-to-move
    /// in its `WorkspaceSyncReport`. Cleared after each call so tests can
    /// simulate transient VD refusals.
    std::vector<yucca::core::WindowId> next_sync_failed_window_moves;
    bool fail_next_registration{false};
    bool fail_hotkey_backend{false};
    bool fail_monitors{false};
    bool fail_windows{false};
    bool fail_workspace_sync{false};
    bool fail_poll{false};
    bool fail_layout{false};
    bool partial_layout_failure{false};
    bool fail_focus{false};
    bool fail_kill{false};
    bool fail_process{false};
    bool last_layout_force{false};
    yucca::core::Color last_focus_border_color{255, 0, 0};
    int apply_layout_count{};
    int enumerate_windows_count{};
    int enumerate_monitors_count{};
};

/// Test double that satisfies `yucca::platform::BackendLike`.
///
/// All operations record into `state()` and return either an empty success
/// or a typed `BackendError` when the matching `m_fail*` flag is set. There is
/// no thread safety: a single test owns a single backend instance and drives
/// it from a single thread.
class FakeBackend final
{
public:
    [[nodiscard]] FakeBackendState& state() noexcept
    {
        return m_state;
    }

    [[nodiscard]] const FakeBackendState& state() const noexcept
    {
        return m_state;
    }

    [[nodiscard]] std::
        expected<std::vector<yucca::platform::NativeWindowSnapshot>, yucca::platform::BackendError>
        enumerate_windows()
    {
        ++m_state.enumerate_windows_count;
        if(m_state.fail_windows)
        {
            return std::unexpected{yucca::platform::BackendError{
                .code = yucca::core::ErrorCode::invalid_argument,
                .message = "window enumeration failed",
            }};
        }
        return m_state.windows;
    }

    [[nodiscard]] std::
        expected<std::vector<yucca::platform::MonitorSnapshot>, yucca::platform::BackendError>
        enumerate_monitors()
    {
        ++m_state.enumerate_monitors_count;
        if(m_state.fail_monitors)
        {
            return std::unexpected{yucca::platform::BackendError{
                .code = yucca::core::ErrorCode::invalid_argument,
                .message = "monitor enumeration failed",
            }};
        }
        return m_state.monitors;
    }

    [[nodiscard]] std::expected<
        std::vector<yucca::platform::HotkeyRegistrationResult>,
        yucca::platform::BackendError>
    register_hotkeys(std::span<const yucca::platform::HotkeyBinding> bindings)
    {
        if(m_state.fail_hotkey_backend)
        {
            return std::unexpected{yucca::platform::BackendError{
                .code = yucca::core::ErrorCode::invalid_argument,
                .message = "hotkey backend failed",
            }};
        }
        m_state.registered_hotkeys.assign(bindings.begin(), bindings.end());
        std::vector<yucca::platform::HotkeyRegistrationResult> results;
        results.reserve(bindings.size());
        for(const auto& binding : bindings)
        {
            results.push_back(
                yucca::platform::HotkeyRegistrationResult{
                    .key = binding.key,
                    .registered = !m_state.fail_next_registration,
                    .message = m_state.fail_next_registration ? "conflict" : "",
                }
            );
        }
        m_state.fail_next_registration = false;
        return results;
    }

    [[nodiscard]] std::expected<std::vector<yucca::core::Event>, yucca::platform::BackendError>
    poll_events()
    {
        if(m_state.fail_poll)
        {
            return std::unexpected{yucca::platform::BackendError{
                .code = yucca::core::ErrorCode::invalid_argument,
                .message = "poll failed",
            }};
        }
        auto events = std::move(m_state.queued_events);
        m_state.queued_events.clear();
        return events;
    }

    [[nodiscard]] std::expected<yucca::platform::WorkspaceSyncReport, yucca::platform::BackendError>
    sync_workspaces(std::span<const yucca::platform::WorkspaceDesktopSnapshot> workspaces)
    {
        m_state.call_log.emplace_back("sync");
        m_state.synced_workspaces.assign(workspaces.begin(), workspaces.end());
        m_state.synced_workspace_batches.emplace_back(workspaces.begin(), workspaces.end());
        if(m_state.fail_workspace_sync)
        {
            return std::unexpected{yucca::platform::BackendError{
                .code = yucca::core::ErrorCode::invalid_argument,
                .message = "workspace sync failed",
            }};
        }
        yucca::platform::WorkspaceSyncReport report{
            .failed_window_moves = std::move(m_state.next_sync_failed_window_moves),
        };
        m_state.next_sync_failed_window_moves.clear();
        return report;
    }

    [[nodiscard]] std::expected<std::optional<std::string>, yucca::platform::BackendError>
    current_native_workspace(
        std::span<const yucca::platform::WorkspaceDesktopSnapshot> /*workspaces*/
    )
    {
        // FakeBackend has no notion of an OS-level current workspace; the
        // runtime falls back to its config-driven initial active.
        return std::optional<std::string>{};
    }

    [[nodiscard]] std::expected<std::optional<std::string>, yucca::platform::BackendError>
    native_workspace_for_window(yucca::core::WindowId /*window*/)
    {
        return std::optional<std::string>{};
    }

    [[nodiscard]] std::
        expected<std::vector<yucca::platform::PlacementResult>, yucca::platform::BackendError>
        apply_layout(
            std::span<const yucca::core::Placement> placements,
            yucca::platform::LayoutApplyOptions options
        )
    {
        m_state.call_log.emplace_back("apply");
        ++m_state.apply_layout_count;
        m_state.last_layout_force = options.force;
        m_state.last_focus_border_color = options.focus_border_color;
        if(m_state.fail_layout)
        {
            return std::unexpected{yucca::platform::BackendError{
                .code = yucca::core::ErrorCode::invalid_argument,
                .message = "layout failed",
            }};
        }
        m_state.applied_placements.assign(placements.begin(), placements.end());
        m_state.applied_layout_batches.emplace_back(placements.begin(), placements.end());
        std::vector<yucca::platform::PlacementResult> results;
        results.reserve(placements.size());
        for(const auto& placement : placements)
        {
            results.push_back(
                yucca::platform::PlacementResult{
                    .window = placement.window,
                    .applied = !m_state.partial_layout_failure,
                    .message = m_state.partial_layout_failure ? "blocked" : "",
                }
            );
        }
        return results;
    }

    [[nodiscard]] std::expected<void, yucca::platform::BackendError> focus_window(
        yucca::core::WindowId window
    )
    {
        if(m_state.fail_focus)
        {
            return std::unexpected{yucca::platform::BackendError{
                .code = yucca::core::ErrorCode::invalid_argument,
                .message = "focus failed",
            }};
        }
        m_state.focused_windows.push_back(window);
        return {};
    }

    [[nodiscard]] std::expected<void, yucca::platform::BackendError> kill_window(
        yucca::core::WindowId window
    )
    {
        if(m_state.fail_kill)
        {
            return std::unexpected{yucca::platform::BackendError{
                .code = yucca::core::ErrorCode::invalid_argument,
                .message = "kill failed",
            }};
        }
        m_state.killed_windows.push_back(window);
        return {};
    }

    [[nodiscard]] std::expected<void, yucca::platform::BackendError> run_process(
        std::string_view command_line
    )
    {
        if(m_state.fail_process)
        {
            return std::unexpected{yucca::platform::BackendError{
                .code = yucca::core::ErrorCode::invalid_argument,
                .message = "process failed",
            }};
        }
        m_state.launched_processes.emplace_back(command_line);
        return {};
    }

private:
    FakeBackendState m_state;
};

static_assert(yucca::platform::BackendLike<FakeBackend>, "FakeBackend must satisfy BackendLike");

} // namespace yucca::tests
