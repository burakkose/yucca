#pragma once

// Implementation partial for `yucca::runtime::WindowManagerController`.
// Do NOT include this header directly: it is parsed in the context of
// `yucca/runtime/controller.inl`, which has already included the
// standard-library headers, the `controller.hpp` class declaration, and
// the `yucca::runtime::detail` free-helper block this file depends on.

namespace yucca::runtime
{
template<platform::BackendLike Backend>
std::expected<void, RuntimeError> WindowManagerController<Backend>::apply_current_layout(
    bool force,
    bool sync_workspaces
)
{
    m_layout.compute_placements_into(m_cached_placements);
    return apply_layout_snapshot_inplace(force, sync_workspaces);
}

template<platform::BackendLike Backend>
std::expected<void, RuntimeError> WindowManagerController<Backend>::apply_layout_snapshot(
    std::vector<core::Placement> placements,
    bool force,
    bool sync_workspaces
)
{
    m_cached_placements = std::move(placements);
    return apply_layout_snapshot_inplace(force, sync_workspaces);
}

template<platform::BackendLike Backend>
std::expected<void, RuntimeError> WindowManagerController<Backend>::apply_layout_snapshot_inplace(
    bool force,
    bool sync_workspaces
)
{
    yucca::logging::log("ctrl.apply.start", "sync_ws={}", sync_workspaces ? 1 : 0);
    struct ApplyExitTrace
    {
        ApplyExitTrace() = default;
        ApplyExitTrace(const ApplyExitTrace&) = delete;
        ApplyExitTrace(ApplyExitTrace&&) = delete;
        ApplyExitTrace& operator=(const ApplyExitTrace&) = delete;
        ApplyExitTrace& operator=(ApplyExitTrace&&) = delete;
        ~ApplyExitTrace()
        {
            yucca::logging::log("ctrl.apply.end");
        }
    };
    const ApplyExitTrace apply_exit_trace;

    bool workspace_snapshot_changed = false;
    bool reverted_failed_moves = false;
    if(sync_workspaces)
    {
        const auto workspace_desktops = workspace_desktop_snapshot();
        workspace_snapshot_changed = workspace_desktop_snapshot_changed(workspace_desktops);
        if(m_workspace_sync_dirty || workspace_snapshot_changed)
        {
            // Capture the prior synced assignments BEFORE calling the
            // backend so we can roll back any failed-to-move windows to
            // the workspace they physically still belong to. Doing this
            // after the backend call would lose the only reliable record
            // of where the window was before the engine attempted to
            // relocate it.
            const auto previous_assignments =
                window_workspace_assignments(m_synced_workspace_snapshot);
            yucca::logging::log("ctrl.apply.sync_ws.call");
            if(auto synced = m_backend.sync_workspaces(workspace_desktops); !synced)
            {
                m_workspace_sync_dirty = true;
                note("workspace desktop sync failed: " + synced.error().message);
            }
            else
            {
                if(!synced->failed_window_moves.empty())
                {
                    reverted_failed_moves = revert_failed_workspace_moves(
                        synced->failed_window_moves,
                        previous_assignments
                    );
                }
                if(reverted_failed_moves)
                {
                    // Keep `m_synced_workspace_snapshot` at the pre-sync
                    // value (i.e., do NOT bless the snapshot the backend
                    // partially failed to apply). Mark dirty so the next
                    // apply pass re-syncs against the reverted engine
                    // state, which by then will request no further VD
                    // moves (windows are back on the desktops they
                    // already occupy).
                    m_workspace_sync_dirty = true;
                    m_layout.compute_placements_into(m_cached_placements);
                }
                else if(!synced->failed_window_moves.empty())
                {
                    // Some windows refused to move and we could NOT roll
                    // the engine back to their physical desktop (e.g. a
                    // newly-managed window with no prior synced
                    // assignment, so `revert_failed_workspace_moves` had
                    // nothing to restore). Do not bless a snapshot we
                    // failed to fully apply: keep sync dirty so the next
                    // pass retries. Blessing here would leave the engine
                    // permanently believing the window is on a
                    // workspace/desktop it is not, and a later focus push
                    // to that window would drag the OS desktop to where
                    // the window actually is -- the feedback that sustains
                    // a workspace/focus ping-pong.
                    m_workspace_sync_dirty = true;
                }
                else
                {
                    m_synced_workspace_snapshot = workspace_desktops;
                    m_workspace_sync_dirty = false;
                }
            }
        }
    }

    const bool force_layout = force || workspace_snapshot_changed || reverted_failed_moves;
    const bool snapshot_changed = force_layout || !changed_placements(m_cached_placements).empty();
    if(!snapshot_changed)
    {
        prune_applied_placements(m_cached_placements);
        m_layout_reapply_pending = false;
        m_layout_reapply_force = false;
        return {};
    }

    yucca::logging::log(
        "ctrl.apply.layout_call",
        "n={} force={}",
        m_cached_placements.size(),
        force_layout ? 1 : 0
    );
    auto results = m_backend.apply_layout(
        m_cached_placements,
        platform::LayoutApplyOptions{
            .force = force_layout,
            .focus_border_color = m_layout.options().focused_border_color,
        }
    );
    yucca::logging::log("ctrl.apply.layout_returned");
    if(!results)
    {
        return std::unexpected{detail::make_error(
            results.error().code,
            "failed to apply layout: " + results.error().message
        )};
    }

    prune_applied_placements(m_cached_placements);
    for(const auto& result : *results)
    {
        if(!result.applied)
        {
            note("layout skipped window: " + result.message);
            continue;
        }
        if(const auto* placement = detail::find_placement(m_cached_placements, result.window))
        {
            remember_applied_placement(*placement);
        }
    }
    m_layout_reapply_pending = false;
    m_layout_reapply_force = false;
    return {};
}

template<platform::BackendLike Backend>
std::span<const core::Placement> WindowManagerController<
    Backend>::current_placements_for_navigation()
{
    if(m_cached_placements.empty())
    {
        m_layout.compute_placements_into(m_cached_placements);
    }
    return m_cached_placements;
}

template<platform::BackendLike Backend>
std::vector<core::Placement> WindowManagerController<Backend>::changed_placements(
    std::span<const core::Placement> placements
) const
{
    std::vector<core::Placement> changes;
    changes.reserve(placements.size());
    for(const auto& placement : placements)
    {
        const auto* applied = detail::find_placement(m_applied_placements, placement.window);
        if(applied == nullptr || *applied != placement)
        {
            changes.push_back(placement);
        }
    }
    return changes;
}

template<platform::BackendLike Backend>
void WindowManagerController<Backend>::prune_applied_placements(
    std::span<const core::Placement> placements
)
{
    std::erase_if(
        m_applied_placements,
        [placements](const core::Placement& applied)
        {
            return !detail::contains_window(placements, applied.window);
        }
    );
}

template<platform::BackendLike Backend>
void WindowManagerController<Backend>::remember_applied_placement(const core::Placement& placement)
{
    const auto existing = std::ranges::find_if(
        m_applied_placements,
        [placement](const core::Placement& applied)
        {
            return applied.window == placement.window;
        }
    );
    if(existing != m_applied_placements.end())
    {
        *existing = placement;
        return;
    }
    m_applied_placements.push_back(placement);
}
} // namespace yucca::runtime
