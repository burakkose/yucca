#pragma once

// Implementation partial for `yucca::runtime::WindowManagerController`.
// Do NOT include this header directly: it is parsed in the context of
// `yucca/runtime/controller.inl`, which has already included the
// standard-library headers, the `controller.hpp` class declaration, and
// the `yucca::runtime::detail` free-helper block this file depends on.

namespace yucca::runtime
{
template<platform::BackendLike Backend>
std::vector<platform::WorkspaceDesktopSnapshot> WindowManagerController<
    Backend>::workspace_desktop_snapshot() const
{
    std::vector<platform::WorkspaceDesktopSnapshot> workspace_desktops;
    const auto active_workspace = m_layout.active_workspace();
    for(const auto& workspace : m_layout.workspaces())
    {
        std::vector<core::WindowId> windows;
        windows.reserve(workspace.windows.size());
        std::ranges::transform(
            workspace.windows,
            std::back_inserter(windows),
            [](const core::ManagedWindow& window)
            {
                return window.id;
            }
        );
        workspace_desktops.push_back(
            platform::WorkspaceDesktopSnapshot{
                .name = workspace.name,
                .windows = std::move(windows),
                .active = workspace.name == active_workspace,
            }
        );
    }
    return workspace_desktops;
}

template<platform::BackendLike Backend>
bool WindowManagerController<Backend>::workspace_desktop_snapshot_changed(
    std::span<const platform::WorkspaceDesktopSnapshot> snapshot
) const
{
    if(snapshot.size() != m_synced_workspace_snapshot.size())
    {
        return true;
    }
    return !std::ranges::equal(
        snapshot,
        m_synced_workspace_snapshot,
        [](const platform::WorkspaceDesktopSnapshot& left,
           const platform::WorkspaceDesktopSnapshot& right)
        {
            return left.name == right.name && left.active == right.active
                && left.windows == right.windows;
        }
    );
}

template<platform::BackendLike Backend>
auto WindowManagerController<Backend>::window_workspace_assignments(
    std::span<const platform::WorkspaceDesktopSnapshot> snapshot
) const -> WindowIdMap<std::string>
{
    WindowIdMap<std::string> assignments;
    for(const auto& workspace : snapshot)
    {
        for(const auto window : workspace.windows)
        {
            assignments.insert_or_assign(window, workspace.name);
        }
    }
    return assignments;
}

template<platform::BackendLike Backend>
bool WindowManagerController<Backend>::revert_failed_workspace_moves(
    std::span<const core::WindowId> failed_window_moves,
    const WindowIdMap<std::string>& previous_assignments
)
{
    bool reverted = false;
    for(const auto window : failed_window_moves)
    {
        const auto entry = previous_assignments.find(window);
        if(entry == previous_assignments.end())
        {
            note(
                "Virtual Desktop refused to move window " + std::to_string(window.value())
                + " and no prior workspace assignment is known; "
                + "leaving engine model in current state"
            );
            continue;
        }
        if(m_layout.move_window_to_workspace(window, entry->second))
        {
            reverted = true;
            note(
                "reverted workspace move for window " + std::to_string(window.value())
                + " back to '" + entry->second + "' after Virtual Desktop refusal"
            );
        }
    }
    return reverted;
}

template<platform::BackendLike Backend>
std::optional<std::string_view> WindowManagerController<Backend>::workspace_name_for_window(
    core::WindowId window
) const noexcept
{
    for(const auto& workspace : m_layout.workspaces())
    {
        const auto found = std::ranges::find_if(
            workspace.windows,
            [window](const core::ManagedWindow& managed)
            {
                return managed.id == window;
            }
        );
        if(found != workspace.windows.end())
        {
            return workspace.name;
        }
    }
    return std::nullopt;
}

template<platform::BackendLike Backend>
bool WindowManagerController<Backend>::window_is_in_active_workspace(
    core::WindowId window
) const noexcept
{
    const auto workspace = workspace_name_for_window(window);
    return workspace && *workspace == m_layout.active_workspace();
}

template<platform::BackendLike Backend>
void WindowManagerController<Backend>::adopt_current_native_workspace()
{
    const auto workspaces = workspace_desktop_snapshot();
    auto hint = m_backend.current_native_workspace(workspaces);
    if(!hint)
    {
        note("native workspace probe failed: " + hint.error().message);
        return;
    }
    const auto& maybe_name = *hint;
    if(!maybe_name.has_value() || maybe_name->empty())
    {
        return;
    }
    const auto name = std::string_view{*maybe_name};
    if(m_layout.active_workspace() == name)
    {
        return;
    }
    const bool known = std::ranges::any_of(
        m_layout.workspaces(),
        [&](const core::Workspace& workspace)
        {
            return workspace.name == name;
        }
    );
    if(!known)
    {
        return;
    }
    auto effects = m_layout.apply_command(
        core::WorkspaceCommand{
            .selector = core::WorkspaceSelector::named,
            .name = std::string{name},
        }
    );
    if(!effects)
    {
        note(
            "failed to adopt native workspace '" + std::string{name}
            + "': " + effects.error().message
        );
        return;
    }
    note("adopted native workspace '" + std::string{name} + "' on startup");
}
} // namespace yucca::runtime
