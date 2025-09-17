#pragma once

// Implementation partial for `yucca::runtime::WindowManagerController`.
// Do NOT include this header directly: it is parsed in the context of
// `yucca/runtime/controller.inl`, which has already included the
// standard-library headers, the `controller.hpp` class declaration, and
// the `yucca::runtime::detail` free-helper block this file depends on.

namespace yucca::runtime
{
template<platform::BackendLike Backend>
std::expected<void, RuntimeError> WindowManagerController<Backend>::apply_command(
    const core::Command& command
)
{
    if(m_options.strict_tiling && std::holds_alternative<core::FloatingCommand>(command))
    {
        note("floating command ignored because strict tiling is enabled");
        return {};
    }

    auto effects = m_layout.apply_command(command);
    if(!effects)
    {
        note("command failed: " + effects.error().message);
        return {};
    }
    return apply_effects(*effects);
}

template<platform::BackendLike Backend>
std::expected<void, RuntimeError> WindowManagerController<Backend>::apply_effect(
    const core::Effect& effect
)
{
    using Result = std::expected<void, RuntimeError>;
    return std::visit(
        detail::Visitor{
            [&](const core::ApplyLayoutEffect& layout) -> Result
            {
                return apply_layout_snapshot(layout.placements, false);
            },
            [&](const core::FocusWindowEffect& focus) -> Result
            {
                auto focused = m_backend.focus_window(focus.window);
                if(!focused)
                {
                    note("focus failed: " + focused.error().message);
                }
                return {};
            },
            [&](const core::UnfocusWindowEffect&) -> Result
            {
                // Backends that need per-window focus chrome (e.g., the
                // Win32 focus border) opt in by adding their own handler;
                // for backends that derive focus visuals from the latest
                // FocusWindowEffect alone, the explicit unfocus is a
                // hint and a no-op is correct.
                return {};
            },
            [&](const core::KillWindowEffect& kill) -> Result
            {
                auto closed = m_backend.kill_window(kill.window);
                if(!closed)
                {
                    note("close failed: " + closed.error().message);
                }
                // Start (or reset) the kill-debounce counter so the
                // reconcile loop can auto-forget the window if the
                // HWND silently ignores `WM_CLOSE` (the canonical case
                // is Explorer's visible `OperationStatusWindow` file-op
                // leftover). Real windows that respect close messages
                // generate a `WindowDestroyedEvent` inside the debounce
                // window, which clears the counter before it fires.
                // Setting to 0 (not 1) on every kill request gives the
                // window the full threshold of reconciles to respond
                // even when the user double-presses kill.
                m_reconciles_since_kill_attempt[kill.window] = 0;
                return {};
            },
            [&](const core::RunProcessEffect& run) -> Result
            {
                auto launched = m_backend.run_process(run.command_line);
                if(!launched)
                {
                    note("exec failed: " + launched.error().message);
                }
                return {};
            },
            [&](const core::RequestReconcileEffect&) -> Result
            {
                return reconcile_windows();
            },
            [&](const core::RequestReloadConfigEffect&) -> Result
            {
                // Real file-system reload: re-reads the config from
                // disk, re-applies layout_options (border style /
                // gaps / borders / etc.), reconfigures workspaces,
                // re-registers hotkeys (so changed `bindsym` lines
                // take effect without restart), re-runs
                // `exec_always` startups, and finishes with a
                // reconcile so newly-managed windows pick up any
                // changed `for_window` rules.
                //
                // Distinct from `RequestReconcileEffect` -- that
                // effect only re-enumerates the existing window set
                // and does not touch the config file. Historically
                // `reload` was wired to RequestReconcileEffect by
                // mistake, which made `yuccactl reload` /
                // `bindsym ... reload` look like no-ops from the
                // user's perspective (window enumeration ran but
                // dotfiles edits were ignored).
                return reload_config();
            },
            [&](const core::DumpStateEffect&) -> Result
            {
                dump_state_to_diagnostics();
                return {};
            },
            [&](const core::RequestExitEffect&) -> Result
            {
                m_exit_requested = true;
                return {};
            },
            [&](const core::ChangeModeEffect& mode) -> Result
            {
                m_current_mode = mode.mode.empty() ? std::string{detail::default_mode} : mode.mode;
                return register_config_hotkeys();
            },
        },
        effect
    );
}

template<platform::BackendLike Backend>
std::expected<void, RuntimeError> WindowManagerController<Backend>::apply_effects(
    std::span<const core::Effect> effects
)
{
    for(const auto& effect : effects)
    {
        if(auto applied = apply_effect(effect); !applied)
        {
            return std::unexpected{applied.error()};
        }
    }
    return {};
}
} // namespace yucca::runtime
