#pragma once

// Implementation partial for `yucca::runtime::WindowManagerController`.
// Do NOT include this header directly: it is parsed in the context of
// `yucca/runtime/controller.inl`, which has already included the
// standard-library headers, the `controller.hpp` class declaration, and
// the `yucca::runtime::detail` free-helper block this file depends on.

namespace yucca::runtime
{
template<platform::BackendLike Backend>
std::expected<void, RuntimeError> WindowManagerController<Backend>::reload_config()
{
    auto loaded = m_options.config_search_paths
                    ? load_config_from_paths(m_options.config_path, *m_options.config_search_paths)
                    : load_config(m_options.config_path);
    if(!loaded)
    {
        note("reload failed: " + loaded.error().message);
        return std::unexpected{loaded.error()};
    }

    m_config = std::move(loaded->config);
    m_layout.set_options(m_config.layout_options);
    const auto workspace_names = detail::configured_workspace_names(m_config);
    m_layout.configure_workspaces(workspace_names);
    m_current_mode = detail::default_mode;
    if(auto registered = register_config_hotkeys(); !registered)
    {
        return std::unexpected{registered.error()};
    }
    if(m_options.run_startup_commands)
    {
        run_startup_commands(true);
    }
    return reconcile_windows();
}

template<platform::BackendLike Backend>
std::expected<void, RuntimeError> WindowManagerController<Backend>::register_config_hotkeys()
{
    const auto bindings = detail::unique_hotkey_bindings(m_config.bindings, m_current_mode);

    auto results = m_backend.register_hotkeys(bindings);
    if(!results)
    {
        return std::unexpected{detail::make_error(
            results.error().code,
            "failed to register hotkeys: " + results.error().message
        )};
    }
    for(const auto& result : *results)
    {
        if(!result.registered)
        {
            note("hotkey unavailable " + result.key + ": " + result.message);
        }
    }
    return {};
}

template<platform::BackendLike Backend>
void WindowManagerController<Backend>::run_startup_commands(bool reload)
{
    for(const auto& command : m_config.startup_commands)
    {
        const bool should_run = reload ? detail::command_is_reload_startup(command)
                                       : detail::command_is_initial_startup(command);
        if(!should_run)
        {
            continue;
        }
        const auto* exec = std::get_if<core::ExecCommand>(&command);
        auto launched = m_backend.run_process(exec->command_line);
        if(!launched)
        {
            note("startup exec failed: " + launched.error().message);
        }
    }
}
} // namespace yucca::runtime
