#pragma once

// Implementation partial for `yucca::runtime::WindowManagerController`.
// Do NOT include this header directly: it is parsed in the context of
// `yucca/runtime/controller.inl`, which has already included the
// standard-library headers, the `controller.hpp` class declaration, and
// the `yucca::runtime::detail` free-helper block this file depends on.

namespace yucca::runtime
{
template<platform::BackendLike Backend>
std::expected<void, RuntimeError> WindowManagerController<Backend>::handle_event(
    const core::Event& event
)
{
    using Result = std::expected<void, RuntimeError>;
    return std::visit(
        detail::Visitor{
            [&](const core::ReconcileRequestedEvent&) -> Result
            {
                return reconcile_windows();
            },
            [&](const core::LayoutReapplyRequestedEvent& reapply) -> Result
            {
                return apply_current_layout(reapply.force, false);
            },
            [&](const core::ExitRequestedEvent&) -> Result
            {
                m_exit_requested = true;
                return {};
            },
            [&](const core::WindowDiscoveredEvent&) -> Result
            {
                return reconcile_windows();
            },
            [&](const core::WindowDestroyedEvent& destroyed) -> Result
            {
                clear_pending_focus(destroyed.window);
                // Drop the launch-workspace anchor too -- if the
                // window was destroyed before it ever made it through
                // the managed branch in reconcile, the entry would
                // otherwise linger forever.
                m_intended_workspace_for_window.erase(destroyed.window);
                m_consecutive_cloaked_on_active.erase(destroyed.window);
                m_reconciles_since_kill_attempt.erase(destroyed.window);
                m_dropped_after_kill_ignored.erase(destroyed.window);
                m_last_window_facts.erase(destroyed.window);
                m_layout.remove_window(destroyed.window);
                return apply_current_layout();
            },
            [&](const core::WindowFocusedEvent& focused) -> Result
            {
                if(!window_is_in_active_workspace(focused.window))
                {
                    remember_cross_workspace_focus(focused.window);
                    return {};
                }
                if(!m_layout.focus_window(focused.window))
                {
                    return {};
                }
                auto applied = apply_current_layout();
                if(!applied)
                {
                    return applied;
                }
                // Most WindowFocusedEvents come from the foreground
                // WinEvent hook, where the OS has already moved the
                // foreground to `focused.window` and this call is a
                // no-op. The tab-strip click path also enqueues this
                // event but keeps the overlay non-activating, so
                // foreground hasn't moved yet -- pushing focus_window
                // here surfaces the now-visible tab without changing
                // semantics for the hook-driven path.
                static_cast<void>(m_backend.focus_window(focused.window));
                return {};
            },
            [&](const core::WindowDragCompletedEvent& drag) -> Result
            {
                const auto placements = current_placements_for_navigation();
                if(!m_layout.focus_window(drag.window))
                {
                    return apply_current_layout(true, false);
                }
                clear_pending_focus(drag.window);
                const auto target = detail::drag_target_for(placements, drag.window, drag.cursor);
                if(target)
                {
                    static_cast<void>(m_layout.move_window_relative_to(
                        drag.window,
                        target->window,
                        target->direction
                    ));
                }
                return apply_current_layout(true, false);
            },
            [&](const core::WindowResizeCompletedEvent& resize) -> Result
            {
                const auto placements = current_placements_for_navigation();
                const auto* current = detail::find_placement(placements, resize.window);
                if(!m_layout.focus_window(resize.window) || current == nullptr || !current->visible)
                {
                    return apply_current_layout(true, false);
                }
                static_cast<void>(m_layout.resize_window_to_rectangle(
                    resize.window,
                    resize.rectangle,
                    current->rectangle
                ));
                return apply_current_layout(true, false);
            },
            [&](const core::WindowMinimizedChangedEvent& minimized) -> Result
            {
                if(!m_layout.set_window_minimized(minimized.window, minimized.minimized))
                {
                    return {};
                }
                return apply_current_layout();
            },
            [&](const core::WindowMaximizedChangedEvent& maximized) -> Result
            {
                // OS maximize signals (chrome button, SC_MAXIMIZE,
                // Win+Up) all funnel through IsZoomed and arrive
                // here; we map them to a workspace-fullscreen toggle
                // so a "wants to be big" window actually gets big at
                // workspace scope. The previous "force back to tile"
                // policy made the maximize button look broken and
                // also tripped on apps that self-maximize on launch
                // (RDP, some installers).
                if(!m_layout.focus_window(maximized.window))
                {
                    return {};
                }
                clear_pending_focus(maximized.window);
                static_cast<void>(m_layout.set_window_fullscreen(
                    maximized.window,
                    maximized.maximized ? core::FullscreenMode::workspace
                                        : core::FullscreenMode::none
                ));
                return apply_current_layout(true);
            },
            [&](const core::WorkspaceActivatedEvent& workspace) -> Result
            {
                if(workspace.name.empty() || m_layout.active_workspace() == workspace.name)
                {
                    return {};
                }
                auto effects = m_layout.apply_command(
                    core::WorkspaceCommand{
                        .selector = core::WorkspaceSelector::named,
                        .name = workspace.name,
                    }
                );
                if(!effects)
                {
                    return std::unexpected{
                        detail::make_error(effects.error().code, effects.error().message)
                    };
                }
                apply_pending_focus_for_active_workspace();
                return apply_current_layout();
            },
            [&](const core::HotkeyPressedEvent& hotkey) -> Result
            {
                sync_foreground_focus(hotkey.foreground_window);
                const auto command =
                    detail::command_for_binding(m_config.bindings, m_current_mode, hotkey.binding);
                if(!command)
                {
                    note("no command for binding " + hotkey.binding + " in mode " + m_current_mode);
                    return {};
                }
                return apply_command(*command);
            },
            [&](const core::CommandReceivedEvent& command) -> Result
            {
                return apply_command(command.command);
            },
        },
        event
    );
}
} // namespace yucca::runtime
