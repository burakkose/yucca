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
            [&](const core::WindowDiscoveredEvent& discovered) -> Result
            {
                return handle_discovered_window(discovered);
            },
            [&](const core::WindowDestroyedEvent& destroyed) -> Result
            {
                clear_pending_focus(destroyed.window);
                if(m_focus_intent && m_focus_intent->target == destroyed.window)
                {
                    m_focus_intent.reset();
                }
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
                yucca::logging::log(
                    "ctrl.focus_event",
                    "window={} os_synced={}",
                    focused.window.value(),
                    focused.foreground_already_changed ? 1 : 0
                );
                // Focus-intent guard: catch the Chromium new-HWND
                // bounce by re-pushing the intent target once when an
                // unexpected foreground event lands inside the
                // debounce window. We deliberately do not clear the
                // intent on a target-matching event because a stale
                // hook from before we armed could otherwise disarm us
                // right before the real bounce arrives.
                if(m_focus_intent)
                {
                    const auto now = std::chrono::steady_clock::now();
                    if(now >= m_focus_intent->deadline)
                    {
                        yucca::logging::log("ctrl.focus_event", "intent_expired");
                        m_focus_intent.reset();
                    }
                    else if(
                        focused.window != m_focus_intent->target
                        && m_focus_intent->reenforce_count < focus_intent_max_reenforcements
                        && m_layout.focused_window() == m_focus_intent->target
                        && window_is_in_active_workspace(m_focus_intent->target)
                    )
                    {
                        yucca::logging::log(
                            "ctrl.focus_event",
                            "reject=intent_violation target={} got={}",
                            m_focus_intent->target.value(),
                            focused.window.value()
                        );
                        ++m_focus_intent->reenforce_count;
                        const auto target = m_focus_intent->target;
                        if(auto pushed = m_backend.focus_window(target); !pushed)
                        {
                            note("focus re-push failed: " + pushed.error().message);
                            m_focus_intent.reset();
                        }
                        return {};
                    }
                }
                if(!window_is_in_active_workspace(focused.window))
                {
                    yucca::logging::log("ctrl.focus_event", "skip=cross_workspace");
                    remember_cross_workspace_focus(focused.window);
                    return {};
                }
                // Foreground-echo guard: when the OS hook reports that
                // foreground moved to the window our layout already
                // considers focused, no model or backend update is
                // needed (re-issuing `focus_window` here would risk a
                // foreground-echo storm).
                //
                // When `foreground_already_changed` is `false` (an
                // explicit user click on the stacked/tabbed bar), force
                // a layout reapply and re-push `focus_window` even if
                // the layout already considers the window focused. This
                // recovers from an occluding sibling (such as Microsoft
                // Teams raising itself while sharing a stacked window)
                // so clicking the window's bar entry always resurfaces
                // it.
                if(m_layout.focused_window() == focused.window)
                {
                    if(focused.foreground_already_changed)
                    {
                        yucca::logging::log("ctrl.focus_event", "skip=already_focused");
                        return {};
                    }
                    yucca::logging::log(
                        "ctrl.focus_event",
                        "reassert_already_focused window={}",
                        focused.window.value()
                    );
                    auto applied = apply_current_layout(true);
                    if(!applied)
                    {
                        yucca::logging::log("ctrl.focus_event", "skip=reassert_apply_failed");
                        return applied;
                    }
                    static_cast<void>(m_backend.focus_window(focused.window));
                    return {};
                }
                if(!m_layout.focus_window(focused.window))
                {
                    yucca::logging::log("ctrl.focus_event", "skip=layout_rejected");
                    return {};
                }
                auto applied = apply_current_layout();
                if(!applied)
                {
                    yucca::logging::log("ctrl.focus_event", "skip=apply_failed");
                    return applied;
                }
                // The hook-driven path (`EVENT_SYSTEM_FOREGROUND`)
                // fires only AFTER the OS has already moved foreground
                // to `focused.window`, so re-issuing
                // `backend.focus_window` is at best a no-op and at
                // worst the seed of the focus storm: our own
                // `SetForegroundWindow` re-fires the hook, which
                // re-enqueues a `WindowFocusedEvent`, indefinitely.
                // The tab-strip click path keeps the overlay
                // non-activating, so foreground hasn't moved yet --
                // pushing focus_window there surfaces the now-visible
                // tab.
                if(focused.foreground_already_changed)
                {
                    yucca::logging::log("ctrl.focus_event", "skip=os_already_focused");
                    return {};
                }
                yucca::logging::log(
                    "ctrl.focus_event",
                    "call_backend_focus window={}",
                    focused.window.value()
                );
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
                yucca::logging::log(
                    "ctrl.max_changed",
                    "id={} max={}",
                    maximized.window.value(),
                    maximized.maximized ? 1 : 0
                );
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
                if(workspace.name.empty())
                {
                    yucca::logging::log("ctrl.ws_activated.skip_empty");
                    return {};
                }
                if(m_layout.active_workspace() == workspace.name)
                {
                    // Engine already considers this workspace active.
                    // This happens when the native virtual desktop is
                    // re-activated without an intervening switch the
                    // engine observed (fast away-and-back from Windows
                    // VD hotkeys, or polling that coalesced a pair of
                    // transitions). The engine has nothing to update,
                    // but native HWND state may have drifted while a
                    // window was on a hidden desktop -- e.g., Chromium
                    // browsers in HTML5 fullscreen keep re-asserting
                    // monitor cover in the background. Force a backend
                    // re-validation so any drifted window is snapped
                    // back to its tile rect before the user sees the
                    // workspace return.
                    yucca::logging::log(
                        "ctrl.ws_activated.same_name_force_apply",
                        "ws={}",
                        workspace.name
                    );
                    apply_pending_focus_for_active_workspace();
                    auto applied = apply_current_layout(true);
                    if(!applied)
                    {
                        return applied;
                    }
                    // Always push focus to the backend on workspace
                    // activation -- the OS-driven VD switch path
                    // (Win+Ctrl+Left/Right) does not flow through
                    // apply_command, so the focus effect emitted by
                    // WorkspaceCommand would never reach the backend
                    // here. Without this call the foreground (and
                    // therefore the keyboard input target) stays on
                    // whichever window last held it -- typically a
                    // window on the workspace we just left.
                    focus_active_window();
                    return applied;
                }
                yucca::logging::log(
                    "ctrl.ws_activated.switch",
                    "from={} to={}",
                    m_layout.active_workspace(),
                    workspace.name
                );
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
                auto applied = apply_current_layout(true);
                if(!applied)
                {
                    return applied;
                }
                // See same-name branch above: OS-driven VD switches
                // never dispatch effects through the controller, so
                // the FocusWindowEffect that WorkspaceCommand now
                // emits in layout_commands.cpp would be discarded.
                // Calling focus_active_window() unconditionally here
                // restores the invariant that workspace activation
                // routes keyboard input to the workspace's focused
                // window.
                focus_active_window();
                return applied;
            },
            [&](const core::HotkeyPressedEvent& hotkey) -> Result
            {
                yucca::logging::log("ctrl.hotkey", "{}", hotkey.binding);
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
