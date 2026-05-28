#include "yucca/core/command.hpp"
#include "yucca/core/layout.hpp"
#include "yucca/core/types.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>

#include "layout_detail.hpp"

namespace yucca::core
{
using namespace layout_detail;

void LayoutEngine::resize_focused(const ResizeCommand& command)
{
    const auto focus = focused_window();
    if(!focus)
    {
        return;
    }
    const auto location = location_of(*focus);
    if(!location || location->workspace_index != active_workspace_index())
    {
        return;
    }

    const auto workspace_index = active_workspace_index();
    auto& workspace = m_workspaces[workspace_index];
    if(workspace.windows[location->window_index].floating
       || workspace.windows[location->window_index].minimized)
    {
        return;
    }

    auto& tree = m_workspace_trees[workspace_index];
    if(!tree)
    {
        return;
    }
    const auto source_path = path_to_window(*tree, *focus);
    if(!source_path)
    {
        return;
    }

    const Axis resize_axis =
        command.dimension == ResizeDimension::width ? Axis::horizontal : Axis::vertical;
    const Rect tiled_area = inset_rect(m_work_area, m_options.outer_gap);
    const auto source_span = std::span<const std::size_t>{source_path->data(), source_path->size()};
    for(std::size_t depth = source_path->size(); depth > 0U; --depth)
    {
        const auto parent_path = source_span.subspan(0U, depth - 1U);
        auto* parent = node_at_path(*tree, parent_path);
        if(parent == nullptr || parent->window || parent->axis() != resize_axis)
        {
            continue;
        }

        const auto parent_rectangle = rectangle_for_path(workspace, *tree, parent_path, tiled_area);
        if(!parent_rectangle)
        {
            continue;
        }
        std::optional<TiledChildSlice> previous;
        std::optional<TiledChildSlice> target;
        std::optional<TiledChildSlice> next;
        std::size_t visible_count = 0;
        for_each_tiled_child_slice(
            *parent,
            *parent_rectangle,
            std::max(0, m_options.inner_gap),
            [&](const LayoutNode& child)
            {
                return node_has_tiled_windows(workspace, child);
            },
            [](const LayoutNode& child)
            {
                return node_weight(child);
            },
            [&](TiledChildSlice slice)
            {
                ++visible_count;
                if(slice.child_index == (*source_path)[depth - 1U])
                {
                    target = slice;
                    return;
                }
                if(target)
                {
                    if(!next)
                    {
                        next = slice;
                    }
                    return;
                }
                previous = slice;
            }
        );
        const auto neighbor = next ? next : previous;
        if(!target || !neighbor)
        {
            continue;
        }

        const int available_extent = available_extent_after_gaps(
            axis_extent(*parent_rectangle, parent->axis()),
            std::max(0, m_options.inner_gap),
            visible_count
        );
        if(available_extent <= 0)
        {
            return;
        }

        const int current_extent = target->extent;
        const int neighbor_extent = neighbor->extent;
        int delta = resize_amount_to_pixels(command, available_extent);
        switch(command.action)
        {
            case ResizeAction::grow:
                break;
            case ResizeAction::shrink:
                delta = -delta;
                break;
            case ResizeAction::set:
                delta = delta - current_extent;
                break;
        }

        const int max_gain = std::max(0, neighbor_extent - minimum_resize_extent);
        const int max_loss = std::max(0, current_extent - minimum_resize_extent);
        delta = std::clamp(delta, -max_loss, max_gain);
        if(delta == 0)
        {
            return;
        }

        for_each_tiled_child_slice(
            *parent,
            *parent_rectangle,
            std::max(0, m_options.inner_gap),
            [&](const LayoutNode& child)
            {
                return node_has_tiled_windows(workspace, child);
            },
            [](const LayoutNode& child)
            {
                return node_weight(child);
            },
            [&](TiledChildSlice slice)
            {
                parent->children[slice.child_index].weight =
                    std::max(minimum_node_weight, slice.extent);
            }
        );
        parent->children[target->child_index].weight =
            std::max(minimum_node_weight, current_extent + delta);
        parent->children[neighbor->child_index].weight =
            std::max(minimum_node_weight, neighbor_extent - delta);
        return;
    }
}

bool LayoutEngine::resize_window_to_rectangle(
    WindowId window,
    Rect target_rectangle,
    Rect current_rectangle
)
{
    if(!target_rectangle.is_valid() || !current_rectangle.is_valid())
    {
        return false;
    }
    if(!focus_window(window))
    {
        return false;
    }

    bool resized = false;
    if(target_rectangle.width() != current_rectangle.width())
    {
        resize_focused(
            ResizeCommand{
                .action = ResizeAction::set,
                .dimension = ResizeDimension::width,
                .unit = ResizeUnit::pixels,
                .amount = std::max(1, target_rectangle.width()),
            }
        );
        resized = true;
    }
    if(target_rectangle.height() != current_rectangle.height())
    {
        resize_focused(
            ResizeCommand{
                .action = ResizeAction::set,
                .dimension = ResizeDimension::height,
                .unit = ResizeUnit::pixels,
                .amount = std::max(1, target_rectangle.height()),
            }
        );
        resized = true;
    }
    return resized;
}

} // namespace yucca::core
