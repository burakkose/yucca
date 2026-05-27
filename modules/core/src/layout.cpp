#include "yucca/core/layout.hpp"

#include "yucca/core/types.hpp"

#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "layout_detail.hpp"

namespace yucca::core
{
using namespace layout_detail;
LayoutEngine::LayoutEngine(Rect work_area) :
    m_workspaces{Workspace{
        .id = NodeId{1U},
        .name = default_workspace_name,
        .split_axis = Axis::horizontal,
        .windows = {},
        .focused_window = std::nullopt,
        .workspace_fullscreen_window = std::nullopt,
        .focus_stack = {},
    }},
    m_workspace_trees{std::nullopt}, m_focused_scope_anchors{std::nullopt},
    m_active_workspace_name{default_workspace_name},
    m_previous_workspace_name{default_workspace_name},
    m_workspace_indices{{std::string{default_workspace_name}, 0U}}, m_work_area{work_area},
    m_next_node_id_value{2U}
{
}

std::string_view LayoutEngine::active_workspace() const noexcept
{
    return m_active_workspace_name;
}

std::span<const Workspace> LayoutEngine::workspaces() const noexcept
{
    return m_workspaces;
}

std::optional<WindowId> LayoutEngine::focused_window() const
{
    const auto workspace_index = active_workspace_index();
    if(workspace_index >= m_workspaces.size())
    {
        return std::nullopt;
    }
    const auto focus = m_workspaces[workspace_index].focused_window;
    if(!focus)
    {
        return std::nullopt;
    }
    const auto location = location_of(*focus);
    if(!location || location->workspace_index != workspace_index)
    {
        return std::nullopt;
    }
    const auto& window = m_workspaces[location->workspace_index].windows[location->window_index];
    if(window.minimized)
    {
        return std::nullopt;
    }
    return focus;
}

bool LayoutEngine::is_managed(WindowId window) const
{
    return location_of(window).has_value();
}

void LayoutEngine::set_work_area(Rect work_area) noexcept
{
    m_work_area = work_area;
}

void LayoutEngine::set_options(LayoutOptions options) noexcept
{
    m_options = options;
}

LayoutOptions LayoutEngine::options() const noexcept
{
    return m_options;
}

} // namespace yucca::core
