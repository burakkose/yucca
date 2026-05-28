#pragma once

// Implementation partial for `yucca::runtime::WindowManagerController`.
// Do NOT include this header directly: it is parsed in the context of
// `yucca/runtime/controller.inl`, which has already included the
// standard-library headers, the `controller.hpp` class declaration, and
// the `yucca::runtime::detail` free-helper block this file depends on.

namespace yucca::runtime
{
template<platform::BackendLike Backend>
void WindowManagerController<Backend>::remember_cross_workspace_focus(core::WindowId window)
{
    if(workspace_name_for_window(window))
    {
        m_pending_cross_workspace_focus = window;
    }
}

template<platform::BackendLike Backend>
void WindowManagerController<Backend>::clear_pending_focus(core::WindowId window) noexcept
{
    if(m_pending_cross_workspace_focus && *m_pending_cross_workspace_focus == window)
    {
        m_pending_cross_workspace_focus.reset();
    }
}

template<platform::BackendLike Backend>
void WindowManagerController<Backend>::apply_pending_focus_for_active_workspace()
{
    if(!m_pending_cross_workspace_focus)
    {
        return;
    }
    const auto pending_workspace = workspace_name_for_window(*m_pending_cross_workspace_focus);
    if(!pending_workspace)
    {
        m_pending_cross_workspace_focus.reset();
        return;
    }
    if(*pending_workspace != m_layout.active_workspace())
    {
        m_pending_cross_workspace_focus.reset();
        return;
    }
    static_cast<void>(m_layout.set_window_minimized(*m_pending_cross_workspace_focus, false));
    static_cast<void>(m_layout.focus_window(*m_pending_cross_workspace_focus));
    m_pending_cross_workspace_focus.reset();
}

template<platform::BackendLike Backend>
void WindowManagerController<Backend>::focus_active_window()
{
    const auto focus = m_layout.focused_window();
    if(!focus)
    {
        platform::focus_trace("ctrl.focus_active", "skip=no_focus");
        return;
    }
    platform::focus_trace(
        "ctrl.focus_active",
        "call_backend window=" + std::to_string(focus->value())
    );
    if(auto focused = m_backend.focus_window(*focus); !focused)
    {
        note("focus failed: " + focused.error().message);
    }
}

template<platform::BackendLike Backend>
void WindowManagerController<Backend>::sync_foreground_focus(std::optional<core::WindowId> window)
{
    if(!window)
    {
        return;
    }
    if(!window_is_in_active_workspace(*window))
    {
        remember_cross_workspace_focus(*window);
        return;
    }
    clear_pending_focus(*window);
    static_cast<void>(m_layout.focus_window(*window));
}
} // namespace yucca::runtime
