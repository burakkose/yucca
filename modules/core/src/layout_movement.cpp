#include "yucca/core/layout.hpp"
#include "yucca/core/types.hpp"

#include <cstddef>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "layout_detail.hpp"

namespace yucca::core
{
using namespace layout_detail;

bool LayoutEngine::move_window_relative_to(WindowId source, WindowId target, Direction direction)
{
    if(source == target)
    {
        return false;
    }
    const auto source_location = location_of(source);
    const auto target_location = location_of(target);
    if(!source_location || !target_location
       || source_location->workspace_index != active_workspace_index()
       || target_location->workspace_index != active_workspace_index())
    {
        return false;
    }

    const auto workspace_index = active_workspace_index();
    const auto& workspace = m_workspaces[workspace_index];
    if(workspace.windows[source_location->window_index].floating
       || workspace.windows[source_location->window_index].minimized
       || workspace.windows[target_location->window_index].floating
       || workspace.windows[target_location->window_index].minimized)
    {
        return false;
    }

    auto& tree = m_workspace_trees[workspace_index];
    if(!tree)
    {
        return false;
    }
    const auto source_path = path_to_window(*tree, source);
    if(!source_path)
    {
        return false;
    }
    const auto restore_source_to_root = [&](LayoutNode moving)
    {
        if(!tree)
        {
            tree = std::move(moving);
        }
        else if(tree->window)
        {
            LayoutNode old_root = std::move(*tree);
            LayoutNode next_root{
                .id = NodeId{},
                .layout = layout_for_axis(axis_for_direction(direction)),
                .window = std::nullopt,
                .children = {},
            };
            next_root.children.push_back(std::move(old_root));
            next_root.children.push_back(std::move(moving));
            tree = std::move(next_root);
        }
        else
        {
            tree->children.push_back(std::move(moving));
        }
        normalize_tree(tree);
        rebuild_workspace_order(workspace_index);
    };
    auto moving = remove_node_at_path(tree, *source_path, false);
    if(!moving || !tree)
    {
        if(moving)
        {
            restore_source_to_root(std::move(*moving));
            return false;
        }
        normalize_tree(tree);
        rebuild_workspace_order(workspace_index);
        return false;
    }
    if(!path_to_window(*tree, target))
    {
        restore_source_to_root(std::move(*moving));
        return false;
    }
    const bool inserted = insert_node_relative_to(tree, target, std::move(*moving), direction);
    normalize_tree(tree);
    rebuild_workspace_order(workspace_index);
    if(inserted)
    {
        set_workspace_focus(workspace_index, source);
    }
    return inserted;
}

void LayoutEngine::move_focused(Direction direction)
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

    const auto restore_moving_to_root = [&](LayoutNode moving)
    {
        if(!tree)
        {
            tree = std::move(moving);
        }
        else if(tree->window)
        {
            LayoutNode old_root = std::move(*tree);
            LayoutNode next_root{
                .id = NodeId{},
                .layout = layout_for_axis(workspace.split_axis),
                .window = std::nullopt,
                .children = {},
            };
            next_root.children.push_back(std::move(old_root));
            next_root.children.push_back(std::move(moving));
            tree = std::move(next_root);
        }
        else
        {
            tree->children.push_back(std::move(moving));
        }
        normalize_tree(tree);
        rebuild_workspace_order(workspace_index);
        set_workspace_focus(workspace_index, *focus);
    };

    const Axis move_axis = axis_for_direction(direction);
    const bool before = direction_is_before(direction);

    for(std::size_t depth = source_path->size(); depth > 0U; --depth)
    {
        const auto source_span = std::span<const std::size_t>{
            source_path->data(),
            source_path->size(),
        };
        const auto parent_path = source_span.subspan(0U, depth - 1U);
        auto* parent = node_at_path(*tree, parent_path);
        if(parent == nullptr || parent->window || parent->axis() != move_axis)
        {
            continue;
        }

        const auto child_index = (*source_path)[depth - 1U];
        if(before && child_index == 0U)
        {
            continue;
        }
        if(!before && child_index + 1U >= parent->children.size())
        {
            continue;
        }

        const auto sibling_index = before ? child_index - 1U : child_index + 1U;
        auto moving = remove_node_at_path(tree, *source_path, false);
        if(!moving)
        {
            normalize_tree(tree);
            rebuild_workspace_order(workspace_index);
            return;
        }
        if(!tree)
        {
            restore_moving_to_root(std::move(*moving));
            return;
        }

        auto* next_parent = node_at_path(*tree, parent_path);
        if(next_parent == nullptr || next_parent->window)
        {
            restore_moving_to_root(std::move(*moving));
            return;
        }
        const bool removed_direct_child = depth == source_path->size();
        const auto adjusted_sibling_index =
            !before && removed_direct_child ? sibling_index - 1U : sibling_index;
        if(adjusted_sibling_index >= next_parent->children.size())
        {
            restore_moving_to_root(std::move(*moving));
            return;
        }

        if(!removed_direct_child)
        {
            const auto insert_index = child_index + (before ? 0U : 1U);
            if(insert_index > next_parent->children.size())
            {
                restore_moving_to_root(std::move(*moving));
                return;
            }
            next_parent->children.insert(
                next_parent->children.begin()
                    + static_cast<std::vector<LayoutNode>::difference_type>(insert_index),
                std::move(*moving)
            );
            normalize_tree(tree);
            rebuild_workspace_order(workspace_index);
            set_workspace_focus(workspace_index, *focus);
            return;
        }

        auto& sibling = next_parent->children[adjusted_sibling_index];
        if(sibling.window)
        {
            const auto insert_index = adjusted_sibling_index + (before ? 0U : 1U);
            next_parent->children.insert(
                next_parent->children.begin()
                    + static_cast<std::vector<LayoutNode>::difference_type>(insert_index),
                std::move(*moving)
            );
        }
        else if(before)
        {
            sibling.children.push_back(std::move(*moving));
        }
        else
        {
            sibling.children.insert(sibling.children.begin(), std::move(*moving));
        }

        normalize_tree(tree);
        rebuild_workspace_order(workspace_index);
        set_workspace_focus(workspace_index, *focus);
        return;
    }

    auto moving = remove_node_at_path(tree, *source_path, true);
    if(!moving)
    {
        normalize_tree(tree);
        rebuild_workspace_order(workspace_index);
        return;
    }

    LayoutNode next_root{
        .id = NodeId{},
        .layout = layout_for_axis(move_axis),
        .window = std::nullopt,
        .children = {},
    };
    if(before)
    {
        next_root.children.push_back(std::move(*moving));
        if(tree)
        {
            next_root.children.push_back(std::move(*tree));
        }
    }
    else
    {
        if(tree)
        {
            next_root.children.push_back(std::move(*tree));
        }
        next_root.children.push_back(std::move(*moving));
    }
    tree = std::move(next_root);
    normalize_tree(tree);
    rebuild_workspace_order(workspace_index);
    set_workspace_focus(workspace_index, *focus);
}

} // namespace yucca::core
