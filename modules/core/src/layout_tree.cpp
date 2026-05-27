#include "yucca/core/layout.hpp"
#include "yucca/core/types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "layout_detail.hpp"

namespace yucca::core
{
using namespace layout_detail;

void LayoutEngine::append_tiled_window(std::size_t workspace_index, WindowId window)
{
    auto make_leaf = [this, window]()
    {
        return LayoutNode{
            .id = allocate_node_id(),
            .layout = ContainerLayout::splith,
            .window = window,
            .children = {},
        };
    };

    auto& tree = m_workspace_trees[workspace_index];
    auto& workspace = m_workspaces[workspace_index];
    if(!tree)
    {
        tree = make_leaf();
        return;
    }

    const auto append_to_root = [&]()
    {
        if(tree->window)
        {
            LayoutNode old_root = std::move(*tree);
            LayoutNode next_root{
                .id = allocate_node_id(),
                .layout = layout_for_axis(workspace.split_axis),
                .window = std::nullopt,
                .children = {},
            };
            next_root.children.push_back(std::move(old_root));
            next_root.children.push_back(make_leaf());
            tree = std::move(next_root);
            equalize_child_weights(*tree);
            return;
        }
        tree->children.push_back(make_leaf());
        equalize_child_weights(*tree);
    };

    if(!workspace.focused_window)
    {
        append_to_root();
        return;
    }

    if(tree->window)
    {
        append_to_root();
        return;
    }

    if(auto scope = resolve_focus_scope(workspace_index))
    {
        auto* scope_node = node_at_path(*tree, scope->scope_path);
        if(scope_node != nullptr && !scope_node->window)
        {
            scope_node->children.push_back(make_leaf());
            equalize_child_weights(*scope_node);
            return;
        }
    }
    if(!workspace.focused_window)
    {
        append_to_root();
        return;
    }

    const WindowId focused = *workspace.focused_window;
    const auto insert_after_focus = [&](auto& self, LayoutNode& node) -> bool
    {
        if(node.window)
        {
            return false;
        }
        for(std::size_t index = 0; index < node.children.size(); ++index)
        {
            auto& child = node.children[index];
            if(child.window && *child.window == focused)
            {
                node.children.insert(
                    node.children.begin()
                        + static_cast<std::vector<LayoutNode>::difference_type>(index + 1U),
                    make_leaf()
                );
                equalize_child_weights(node);
                return true;
            }
            if(self(self, child))
            {
                return true;
            }
        }
        return false;
    };

    if(!insert_after_focus(insert_after_focus, *tree))
    {
        append_to_root();
    }
}

void LayoutEngine::remove_tiled_window(std::size_t workspace_index, WindowId window)
{
    auto& tree = m_workspace_trees[workspace_index];
    if(!tree)
    {
        return;
    }
    if(tree->window && *tree->window == window)
    {
        tree.reset();
        return;
    }

    const auto remove_from = [&](auto& self, LayoutNode& node) -> bool
    {
        if(node.window)
        {
            return false;
        }
        for(auto iterator = node.children.begin(); iterator != node.children.end(); ++iterator)
        {
            if(iterator->window && *iterator->window == window)
            {
                node.children.erase(iterator);
                return true;
            }
            if(self(self, *iterator))
            {
                if(!iterator->window && iterator->children.size() == 1U)
                {
                    const int collapsed_weight = iterator->weight;
                    LayoutNode only_child = std::move(iterator->children.front());
                    *iterator = std::move(only_child);
                    iterator->weight = collapsed_weight;
                }
                return true;
            }
        }
        return false;
    };

    if(remove_from(remove_from, *tree))
    {
        normalize_tree(tree);
    }
}

std::optional<LayoutEngine::NodePath> LayoutEngine::path_to_window(
    const LayoutNode& node,
    WindowId window
)
{
    NodePath path;
    const auto find_path = [&](auto& self, const LayoutNode& candidate) -> bool
    {
        if(candidate.window)
        {
            return *candidate.window == window;
        }
        for(std::size_t index = 0; index < candidate.children.size(); ++index)
        {
            path.push_back(index);
            if(self(self, candidate.children[index]))
            {
                return true;
            }
            path.pop_back();
        }
        return false;
    };

    if(find_path(find_path, node))
    {
        return path;
    }
    return std::nullopt;
}

LayoutEngine::LayoutNode* LayoutEngine::node_at_path(
    LayoutNode& node,
    std::span<const std::size_t> path
)
{
    auto* current = &node;
    for(const auto index : path)
    {
        if(current->window || index >= current->children.size())
        {
            return nullptr;
        }
        current = &current->children[index];
    }
    return current;
}

const LayoutEngine::LayoutNode* LayoutEngine::node_at_path(
    const LayoutNode& node,
    std::span<const std::size_t> path
)
{
    const auto* current = &node;
    for(const auto index : path)
    {
        if(current->window || index >= current->children.size())
        {
            return nullptr;
        }
        current = &current->children[index];
    }
    return current;
}

std::optional<LayoutEngine::LayoutNode> LayoutEngine::remove_node_at_path(
    std::optional<LayoutNode>& tree,
    std::span<const std::size_t> path,
    bool normalize_after
)
{
    if(!tree)
    {
        return std::nullopt;
    }
    if(path.empty())
    {
        auto removed = std::move(*tree);
        tree.reset();
        return removed;
    }

    const auto parent_path = path.subspan(0U, path.size() - 1U);
    auto* parent = node_at_path(*tree, parent_path);
    const auto child_index = path.back();
    if(parent == nullptr || parent->window || child_index >= parent->children.size())
    {
        return std::nullopt;
    }

    auto removed = std::move(parent->children[child_index]);
    parent->children.erase(
        parent->children.begin()
        + static_cast<std::vector<LayoutNode>::difference_type>(child_index)
    );
    if(normalize_after)
    {
        normalize_tree(tree);
    }
    return removed;
}

void LayoutEngine::normalize_tree(std::optional<LayoutNode>& tree)
{
    if(!tree)
    {
        return;
    }
    normalize_node(*tree);
    while(tree && !tree->window && tree->children.size() == 1U)
    {
        LayoutNode only_child = std::move(tree->children.front());
        *tree = std::move(only_child);
        normalize_node(*tree);
    }
    if(tree && !tree->window && tree->children.empty())
    {
        tree.reset();
        return;
    }
    if(tree)
    {
        assign_missing_node_ids(*tree);
    }
}

void LayoutEngine::assign_missing_node_ids(LayoutNode& node)
{
    if(!node.id)
    {
        node.id = allocate_node_id();
    }
    for(auto& child : node.children)
    {
        assign_missing_node_ids(child);
    }
}

void LayoutEngine::normalize_weights(LayoutNode& container) noexcept
{
    if(container.children.empty())
    {
        return;
    }
    std::int64_t total = 0;
    for(const auto& child : container.children)
    {
        total += static_cast<std::int64_t>(node_weight(child));
    }
    if(total <= 0)
    {
        const int even = std::max(
            minimum_node_weight,
            container_weight_sum_target / static_cast<int>(container.children.size())
        );
        std::int64_t assigned = 0;
        for(std::size_t index = 0; index < container.children.size(); ++index)
        {
            const bool last = index + 1U == container.children.size();
            const int value = last ? std::max(
                                         minimum_node_weight,
                                         container_weight_sum_target - static_cast<int>(assigned)
                                     )
                                   : even;
            container.children[index].weight = value;
            assigned += value;
        }
        return;
    }
    std::int64_t assigned = 0;
    for(std::size_t index = 0; index < container.children.size(); ++index)
    {
        const bool last = index + 1U == container.children.size();
        int scaled = minimum_node_weight;
        if(last)
        {
            scaled = std::max(
                minimum_node_weight,
                container_weight_sum_target - static_cast<int>(assigned)
            );
        }
        else
        {
            scaled = std::max(
                minimum_node_weight,
                static_cast<int>(
                    (static_cast<std::int64_t>(node_weight(container.children[index]))
                     * container_weight_sum_target)
                    / total
                )
            );
            assigned += scaled;
        }
        container.children[index].weight = scaled;
    }
}

void LayoutEngine::equalize_child_weights(LayoutNode& container) noexcept
{
    if(container.children.empty())
    {
        return;
    }
    // Reset every child to the default per-leaf weight. The layout
    // algorithm divides each child's weight by the parent's total, so
    // equal absolute weights yield equal extents regardless of count
    // and avoid the rounding drift that scaling to a fixed sum (like
    // container_weight_sum_target) introduces when the sum is not
    // divisible by the child count (e.g., 10000 / 3).
    constexpr int per_child_weight = 1000;
    for(auto& child : container.children)
    {
        child.weight = per_child_weight;
    }
}

void LayoutEngine::normalize_node(LayoutNode& node)
{
    if(node.window)
    {
        node.children.clear();
        return;
    }

    for(auto iterator = node.children.begin(); iterator != node.children.end();)
    {
        normalize_node(*iterator);
        if(!iterator->window && iterator->children.empty())
        {
            iterator = node.children.erase(iterator);
            continue;
        }
        if(!iterator->window && iterator->children.size() == 1U)
        {
            const int collapsed_weight = iterator->weight;
            LayoutNode only_child = std::move(iterator->children.front());
            *iterator = std::move(only_child);
            iterator->weight = collapsed_weight;
            normalize_node(*iterator);
        }
        // Same-axis flattening: H[H[a b] c] -> H[a b c]. When a container
        // child shares the parent's axis, splice its grandchildren in place
        // and rescale their weights so they sum to the container's original
        // weight. This keeps the visual layout transparent across the flatten.
        if(!iterator->window && iterator->children.size() > 1U && iterator->axis() == node.axis())
        {
            const int container_weight = iterator->weight;
            std::int64_t total_child_weight = 0;
            for(const auto& grandchild : iterator->children)
            {
                total_child_weight += static_cast<std::int64_t>(node_weight(grandchild));
            }
            if(total_child_weight > 0)
            {
                std::vector<LayoutNode> grandchildren = std::move(iterator->children);
                std::int64_t assigned = 0;
                for(std::size_t gc = 0; gc < grandchildren.size(); ++gc)
                {
                    int scaled = minimum_node_weight;
                    if(gc + 1U == grandchildren.size())
                    {
                        scaled = std::max(
                            minimum_node_weight,
                            container_weight - static_cast<int>(assigned)
                        );
                    }
                    else
                    {
                        scaled = std::max(
                            minimum_node_weight,
                            static_cast<int>(
                                (static_cast<std::int64_t>(node_weight(grandchildren[gc]))
                                 * container_weight)
                                / total_child_weight
                            )
                        );
                        assigned += scaled;
                    }
                    grandchildren[gc].weight = scaled;
                }
                const auto insert_offset = iterator - node.children.begin();
                iterator = node.children.erase(iterator);
                iterator = node.children.insert(
                    iterator,
                    std::make_move_iterator(grandchildren.begin()),
                    std::make_move_iterator(grandchildren.end())
                );
                iterator = node.children.begin() + insert_offset;
                continue;
            }
        }
        ++iterator;
    }
}

void LayoutEngine::collect_tiled_windows(
    const Workspace& workspace,
    const LayoutNode& node,
    std::vector<WindowId>& windows
) const
{
    if(node.window)
    {
        const auto window = std::ranges::find_if(
            workspace.windows,
            [&](const ManagedWindow& candidate)
            {
                return candidate.id == *node.window && !candidate.floating;
            }
        );
        if(window != workspace.windows.end())
        {
            windows.push_back(*node.window);
        }
        return;
    }

    for(const auto& child : node.children)
    {
        collect_tiled_windows(workspace, child, windows);
    }
}

void LayoutEngine::rebuild_workspace_order(std::size_t workspace_index)
{
    auto& workspace = m_workspaces[workspace_index];
    std::vector<WindowId> tiled_order;
    if(const auto& tree = m_workspace_trees[workspace_index])
    {
        tiled_order.reserve(workspace.windows.size());
        collect_tiled_windows(workspace, *tree, tiled_order);
    }

    auto previous = std::move(workspace.windows);
    std::vector<ManagedWindow> next;
    next.reserve(previous.size());

    for(const auto window_id : tiled_order)
    {
        auto window = std::ranges::find_if(
            previous,
            [&](const ManagedWindow& candidate)
            {
                return candidate.id == window_id && !candidate.floating && !candidate.minimized;
            }
        );
        if(window != previous.end())
        {
            next.push_back(*window);
            window->id = WindowId{};
        }
    }
    for(auto& window : previous)
    {
        if(window.id && (window.floating || window.minimized))
        {
            next.push_back(window);
        }
    }

    workspace.windows = std::move(next);
    reindex_workspace(workspace_index, 0U);
    if(workspace.focused_window && !location_of(*workspace.focused_window))
    {
        workspace.focused_window = std::nullopt;
    }
    if(!workspace.focused_window && !workspace.windows.empty())
    {
        set_workspace_focus(workspace_index, workspace.windows.back().id);
    }
    else if(workspace.focused_window)
    {
        reset_focus_scope_to_window(workspace_index, *workspace.focused_window);
    }
    else
    {
        clear_focus_scope(workspace_index);
    }
    if(const auto& tree = m_workspace_trees[workspace_index])
    {
        workspace.split_axis = tree->axis();
    }
}

bool LayoutEngine::insert_node_relative_to(
    std::optional<LayoutNode>& tree,
    WindowId target,
    LayoutNode node,
    Direction direction
)
{
    const Axis axis = axis_for_direction(direction);
    const bool insert_before = direction_is_before(direction);
    const auto recover_to_root = [&]() -> bool
    {
        if(!tree)
        {
            tree = std::move(node);
            return false;
        }
        if(tree->window)
        {
            LayoutNode old_root = std::move(*tree);
            LayoutNode next_root{
                .id = NodeId{},
                .layout = layout_for_axis(axis),
                .window = std::nullopt,
                .children = {},
            };
            if(insert_before)
            {
                next_root.children.push_back(std::move(node));
                next_root.children.push_back(std::move(old_root));
            }
            else
            {
                next_root.children.push_back(std::move(old_root));
                next_root.children.push_back(std::move(node));
            }
            tree = std::move(next_root);
            return false;
        }
        tree->children.push_back(std::move(node));
        return false;
    };

    if(!tree)
    {
        tree = std::move(node);
        return true;
    }

    auto target_path = path_to_window(*tree, target);
    if(!target_path)
    {
        return recover_to_root();
    }

    if(target_path->empty())
    {
        LayoutNode old_root = std::move(*tree);
        LayoutNode next_root{
            .id = NodeId{},
            .layout = layout_for_axis(axis),
            .window = std::nullopt,
            .children = {},
        };
        if(insert_before)
        {
            next_root.children.push_back(std::move(node));
            next_root.children.push_back(std::move(old_root));
        }
        else
        {
            next_root.children.push_back(std::move(old_root));
            next_root.children.push_back(std::move(node));
        }
        tree = std::move(next_root);
        return true;
    }

    const auto target_span = std::span<const std::size_t>{target_path->data(), target_path->size()};
    const auto parent_path = target_span.subspan(0U, target_span.size() - 1U);
    auto* parent = node_at_path(*tree, parent_path);
    const auto target_index = target_path->back();
    if(parent == nullptr || parent->window || target_index >= parent->children.size())
    {
        return recover_to_root();
    }

    if(parent->axis() == axis)
    {
        const auto insert_index = target_index + (insert_before ? 0U : 1U);
        parent->children.insert(
            parent->children.begin()
                + static_cast<std::vector<LayoutNode>::difference_type>(insert_index),
            std::move(node)
        );
        return true;
    }

    LayoutNode old_target = std::move(parent->children[target_index]);
    LayoutNode wrapper{
        .id = NodeId{},
        .layout = layout_for_axis(axis),
        .window = std::nullopt,
        .children = {},
        .weight = old_target.weight,
    };
    if(insert_before)
    {
        wrapper.children.push_back(std::move(node));
        wrapper.children.push_back(std::move(old_target));
    }
    else
    {
        wrapper.children.push_back(std::move(old_target));
        wrapper.children.push_back(std::move(node));
    }
    parent->children[target_index] = std::move(wrapper);
    return true;
}

void LayoutEngine::wrap_focused_window(ContainerLayout layout)
{
    auto& workspace = active_workspace_state();
    workspace.split_axis = axis_for_layout(layout);
    const auto focus = workspace.focused_window;
    if(!focus)
    {
        return;
    }

    auto& tree = m_workspace_trees[active_workspace_index()];
    if(!tree)
    {
        return;
    }
    if(auto scope = resolve_focus_scope(active_workspace_index()))
    {
        auto* scope_node = node_at_path(*tree, scope->scope_path);
        if(scope_node != nullptr && !scope_node->window)
        {
            scope_node->layout = layout;
            return;
        }
    }
    if(tree->window && *tree->window == *focus)
    {
        LayoutNode old_root = std::move(*tree);
        LayoutNode next_root{
            .id = allocate_node_id(),
            .layout = layout,
            .window = std::nullopt,
            .children = {},
        };
        next_root.children.push_back(std::move(old_root));
        tree = std::move(next_root);
        return;
    }

    const auto wrap_child = [&](auto& self, LayoutNode& node) -> bool
    {
        if(node.window)
        {
            return false;
        }
        for(auto& child : node.children)
        {
            if(child.window && *child.window == *focus)
            {
                if(node.children.size() == 1U)
                {
                    node.layout = layout;
                    return true;
                }
                LayoutNode old_child = std::move(child);
                LayoutNode wrapper{
                    .id = allocate_node_id(),
                    .layout = layout,
                    .window = std::nullopt,
                    .children = {},
                    .weight = old_child.weight,
                };
                wrapper.children.push_back(std::move(old_child));
                child = std::move(wrapper);
                return true;
            }
            if(self(self, child))
            {
                return true;
            }
        }
        return false;
    };
    static_cast<void>(wrap_child(wrap_child, *tree));
}

void LayoutEngine::set_focused_container_layout(ContainerLayout layout)
{
    auto& workspace = active_workspace_state();
    workspace.split_axis = axis_for_layout(layout);
    const auto focus = workspace.focused_window;
    auto& tree = m_workspace_trees[active_workspace_index()];
    if(!focus || !tree || tree->window)
    {
        return;
    }
    if(auto scope = resolve_focus_scope(active_workspace_index()))
    {
        auto* scope_node = node_at_path(*tree, scope->scope_path);
        if(scope_node != nullptr && !scope_node->window)
        {
            scope_node->layout = layout;
            return;
        }
    }

    const auto set_parent_layout = [&](auto& self, LayoutNode& node) -> bool
    {
        if(node.window)
        {
            return false;
        }
        for(auto& child : node.children)
        {
            if(child.window && *child.window == *focus)
            {
                node.layout = layout;
                return true;
            }
            if(self(self, child))
            {
                return true;
            }
        }
        return false;
    };
    static_cast<void>(set_parent_layout(set_parent_layout, *tree));
}

} // namespace yucca::core
