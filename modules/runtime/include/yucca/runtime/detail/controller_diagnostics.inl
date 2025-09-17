#pragma once

// Implementation partial for `yucca::runtime::WindowManagerController`.
// Do NOT include this header directly: it is parsed in the context of
// `yucca/runtime/controller.inl`, which has already included the
// standard-library headers, the `controller.hpp` class declaration, and
// the `yucca::runtime::detail` free-helper block this file depends on.

namespace yucca::runtime
{
template<platform::BackendLike Backend>
void WindowManagerController<Backend>::note(std::string message)
{
    m_diagnostics_stream << message << '\n';
    m_diagnostics.push_back(RuntimeDiagnostic{.message = std::move(message)});
}

template<platform::BackendLike Backend>
void WindowManagerController<Backend>::dump_state_to_diagnostics()
{
    m_diagnostics_stream << "=== yucca state dump ===\n";
    m_diagnostics_stream << "active workspace: '" << m_layout.active_workspace() << "'\n";
    const auto workspaces = m_layout.workspaces();
    m_diagnostics_stream << "workspace count: " << workspaces.size() << "\n";
    for(const auto& workspace : workspaces)
    {
        m_diagnostics_stream << "  ws '" << workspace.name << "': " << workspace.windows.size()
                             << " window(s)";
        if(workspace.focused_window)
        {
            m_diagnostics_stream << ", focus=W" << workspace.focused_window->value();
        }
        m_diagnostics_stream << "\n";
        for(const auto& window : workspace.windows)
        {
            m_diagnostics_stream << "    W" << window.id.value();
            if(const auto facts = m_last_window_facts.find(window.id);
               facts != m_last_window_facts.end())
            {
                m_diagnostics_stream << " '" << facts->second.title << "'"
                                     << " class=" << facts->second.class_name
                                     << " process=" << facts->second.process_name;
            }
            if(window.floating)
            {
                m_diagnostics_stream << " floating";
            }
            if(window.minimized)
            {
                m_diagnostics_stream << " minimized";
            }
            if(window.fullscreen_mode != core::FullscreenMode::none)
            {
                m_diagnostics_stream
                    << (window.fullscreen_mode == core::FullscreenMode::global
                            ? " fullscreen=global"
                            : " fullscreen=workspace");
            }
            if(window.border_style_override)
            {
                m_diagnostics_stream << " border=";
                switch(*window.border_style_override)
                {
                    case core::BorderStyle::normal:
                        m_diagnostics_stream << "normal";
                        break;
                    case core::BorderStyle::none:
                        m_diagnostics_stream << "none";
                        break;
                    case core::BorderStyle::pixel:
                        m_diagnostics_stream << "pixel";
                        break;
                }
            }
            if(!window.marks.empty())
            {
                m_diagnostics_stream << " marks=[";
                bool first = true;
                for(const auto& mark : window.marks)
                {
                    if(!first)
                    {
                        m_diagnostics_stream << ",";
                    }
                    m_diagnostics_stream << mark;
                    first = false;
                }
                m_diagnostics_stream << "]";
            }
            m_diagnostics_stream << "\n";
        }
    }
    m_diagnostics_stream << "=== end state dump ===\n";
    m_diagnostics_stream.flush();
}
} // namespace yucca::runtime
