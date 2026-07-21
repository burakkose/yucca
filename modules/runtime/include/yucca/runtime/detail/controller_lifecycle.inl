#pragma once

// Implementation partial for `yucca::runtime::WindowManagerController`.
// Do NOT include this header directly: it is parsed in the context of
// `yucca/runtime/controller.inl`, which has already included the
// standard-library headers, the `controller.hpp` class declaration, and
// the `yucca::runtime::detail` free-helper block this file depends on.

namespace yucca::runtime
{
template<platform::BackendLike Backend>
WindowManagerController<Backend>::WindowManagerController(
    Backend& backend,
    RuntimeOptions options,
    std::ostream& diagnostics
) :
    m_backend{backend}, m_options{std::move(options)}, m_diagnostics_stream{diagnostics},
    m_layout{m_options.fallback_work_area}
{
}

template<platform::BackendLike Backend>
std::expected<void, RuntimeError> WindowManagerController<Backend>::initialize()
{
    auto loaded = m_options.config_search_paths
                    ? load_config_from_paths(m_options.config_path, *m_options.config_search_paths)
                    : load_config(m_options.config_path);
    if(!loaded)
    {
        return std::unexpected{loaded.error()};
    }
    m_config = std::move(loaded->config);
    m_layout.set_options(m_config.layout_options);
    const auto workspace_names = detail::configured_workspace_names(m_config);
    m_layout.configure_workspaces(workspace_names, detail::initial_workspace_name(m_config));
    if(loaded->defaulted)
    {
        note("using built-in default config because no user config was found");
    }
    else
    {
        note("loaded config from " + loaded->path.string());
    }

    if(auto registered = register_config_hotkeys(); !registered)
    {
        return std::unexpected{registered.error()};
    }
    if(m_options.run_startup_commands)
    {
        run_startup_commands(false);
    }
    adopt_current_native_workspace();
    if(auto reconciled = reconcile_windows(); !reconciled)
    {
        return std::unexpected{reconciled.error()};
    }
    focus_active_window();
    m_initialized = true;
    return {};
}

template<platform::BackendLike Backend>
std::expected<void, RuntimeError> WindowManagerController<Backend>::run_once()
{
    auto events = m_backend.poll_events();
    if(!events)
    {
        return std::unexpected{detail::make_error(
            events.error().code,
            "failed to poll backend events: " + events.error().message
        )};
    }
    if(events->empty())
    {
        std::this_thread::sleep_for(detail::idle_sleep);
        return {};
    }

    bool reconcile_pending = false;
    bool layout_reapply_pending = false;
    bool layout_reapply_force = false;
    for(const auto& event : *events)
    {
        if(const auto* reapply = std::get_if<core::LayoutReapplyRequestedEvent>(&event))
        {
            layout_reapply_pending = true;
            layout_reapply_force = layout_reapply_force || reapply->force;
            continue;
        }
        if(std::holds_alternative<core::ReconcileRequestedEvent>(event))
        {
            reconcile_pending = true;
            continue;
        }
        if(auto handled = handle_event(event); !handled)
        {
            return std::unexpected{handled.error()};
        }
    }
    if(m_exit_requested)
    {
        return {};
    }
    if(reconcile_pending)
    {
        if(auto reconciled = reconcile_windows(); !reconciled)
        {
            return reconciled;
        }
    }
    if(layout_reapply_pending)
    {
        return apply_current_layout(layout_reapply_force, false);
    }
    return {};
}

template<platform::BackendLike Backend>
std::expected<int, RuntimeError> WindowManagerController<Backend>::run()
{
    if(!m_initialized)
    {
        if(auto initialized = initialize(); !initialized)
        {
            return std::unexpected{initialized.error()};
        }
    }

    while(!m_exit_requested)
    {
        if(auto tick = run_once(); !tick)
        {
            return std::unexpected{tick.error()};
        }
    }
    return 0;
}

template<platform::BackendLike Backend>
bool WindowManagerController<Backend>::exit_requested() const noexcept
{
    return m_exit_requested;
}

template<platform::BackendLike Backend>
std::string_view WindowManagerController<Backend>::current_mode() const noexcept
{
    return m_current_mode;
}

template<platform::BackendLike Backend>
std::span<const RuntimeDiagnostic> WindowManagerController<Backend>::diagnostics() const noexcept
{
    return m_diagnostics;
}

template<platform::BackendLike Backend>
const core::LayoutEngine& WindowManagerController<Backend>::layout() const noexcept
{
    return m_layout;
}
} // namespace yucca::runtime
