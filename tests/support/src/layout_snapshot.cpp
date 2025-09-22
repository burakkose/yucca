#include "yucca/tests/layout_snapshot.hpp"

#include "yucca/core/layout.hpp"
#include "yucca/core/types.hpp"

#include <sstream>
#include <string>

namespace yucca::tests
{
namespace
{

void write_rect(std::ostringstream& out, const yucca::core::Rect& rect)
{
    out << '(' << rect.x() << ',' << rect.y() << ")x(" << rect.width() << ',' << rect.height()
        << ')';
}

void write_workspace_header(
    std::ostringstream& out,
    const yucca::core::Workspace& workspace,
    bool active
)
{
    out << "ws \"" << workspace.name << '"';
    if(active)
    {
        out << " active";
    }
    if(workspace.focused_window)
    {
        out << " focus=W" << workspace.focused_window->value();
    }
    out << '\n';
}

void write_window_membership(std::ostringstream& out, const yucca::core::Workspace& workspace)
{
    out << "  windows:";
    if(workspace.windows.empty())
    {
        out << " (none)";
    }
    for(const auto& window : workspace.windows)
    {
        out << " W" << window.id.value();
        if(window.floating)
        {
            out << "[float]";
        }
        if(window.fullscreen_mode == yucca::core::FullscreenMode::workspace)
        {
            out << "[full]";
        }
        else if(window.fullscreen_mode == yucca::core::FullscreenMode::global)
        {
            out << "[full-global]";
        }
        if(window.minimized)
        {
            out << "[min]";
        }
        if(!window.marks.empty())
        {
            out << "[marks=";
            bool first = true;
            for(const auto& mark : window.marks)
            {
                if(!first)
                {
                    out << ',';
                }
                out << mark;
                first = false;
            }
            out << ']';
        }
    }
    out << '\n';
}

void write_active_placements(std::ostringstream& out, const yucca::core::LayoutEngine& engine)
{
    const auto placements = engine.compute_placements();
    out << "  placements:";
    if(placements.empty())
    {
        out << " (none)\n";
        return;
    }
    out << '\n';
    for(const auto& placement : placements)
    {
        out << "    W" << placement.window.value() << " rect=";
        write_rect(out, placement.rectangle);
        out << (placement.visible ? " visible" : " hidden");
        if(placement.focused)
        {
            out << " focused";
        }
        if(placement.minimized)
        {
            out << " minimized";
        }
        out << '\n';
    }
}

} // namespace

std::string serialize_layout_snapshot(const yucca::core::LayoutEngine& engine)
{
    std::ostringstream out;

    const auto options = engine.options();
    out << "engine inner_gap=" << options.inner_gap << " outer_gap=" << options.outer_gap
        << " border_width=" << options.border_width << '\n';

    const auto active_name = engine.active_workspace();
    for(const auto& workspace : engine.workspaces())
    {
        const bool is_active = workspace.name == active_name;
        write_workspace_header(out, workspace, is_active);
        write_window_membership(out, workspace);
        if(is_active)
        {
            write_active_placements(out, engine);
        }
    }
    return out.str();
}

} // namespace yucca::tests
