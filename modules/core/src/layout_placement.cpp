#include "yucca/core/layout.hpp"
#include "yucca/core/types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "layout_detail.hpp"

namespace yucca::core
{
using namespace layout_detail;

namespace
{

/// Resolved border + provenance for a single window. The bool tracks
/// whether the effective style came from an explicit per-window
/// override (a `for_window [...] border ...` rule or runtime `border`
/// command). Width-only overrides do NOT count as "overridden" --
/// the heuristic gate in the backend is about style intent, not
/// thickness preference.
struct ResolvedBorder final
{
    BorderStyle style;
    int width;
    bool overridden;
};

/// Resolves a window's effective border style + width by preferring the
/// per-window override (set by `for_window [...] border ...` or a
/// runtime `border` command) and falling back to engine-wide
/// `LayoutOptions` defaults. Centralizes the rule so every
/// `Placement` constructor in this file emits consistent values.
[[nodiscard]] ResolvedBorder resolve_border(
    const ManagedWindow& window,
    const LayoutOptions& options
) noexcept
{
    return ResolvedBorder{
        .style = window.border_style_override.value_or(options.border_style),
        .width = window.border_width_override.value_or(options.border_width),
        .overridden = window.border_style_override.has_value(),
    };
}

} // namespace

std::vector<Placement> LayoutEngine::compute_placements() const
{
    std::vector<Placement> placements;
    compute_placements_into(placements);
    return placements;
}

void LayoutEngine::compute_placements_into(std::vector<Placement>& placements) const
{
    placements.clear();
    const auto& workspace = active_workspace_state();
    // std::ranges::fold_left is provided by <algorithm> (already included), but
    // clang-tidy's include-cleaner mapping does not yet know about the C++23
    // ranges fold algorithms.
    // NOLINTNEXTLINE(misc-include-cleaner)
    const auto window_count = std::ranges::fold_left(
        m_workspaces,
        std::size_t{0},
        [](std::size_t total, const Workspace& candidate)
        {
            return total + candidate.windows.size();
        }
    );
    placements.reserve(window_count);

    const auto append_hidden_inactive_workspaces = [&]()
    {
        for(const auto& candidate : m_workspaces)
        {
            if(candidate.name == m_active_workspace_name)
            {
                continue;
            }
            for(const auto& window : candidate.windows)
            {
                // The rectangle for a hidden placement is intentionally
                // a zero-sized rect rather than the workspace work area.
                // If anything in the apply path were to mistakenly use
                // the rectangle (e.g., during a future cache change or
                // a backend that doesn't yet route hidden placements
                // through apply_hidden), a zero rect would leave the
                // window invisible — far safer than ballooning it to
                // full screen, which is what the user reported when a
                // Virtual Desktop move silently failed and the rect was
                // m_work_area.
                const auto border = resolve_border(window, m_options);
                placements.push_back(
                    Placement{
                        .window = window.id,
                        .rectangle = Rect{},
                        .visible = false,
                        .focused = false,
                        // Preserve the window's real minimized state even
                        // on an inactive workspace. Reporting a minimized
                        // window as `minimized = false` here lets the
                        // backend's hidden-placement path treat a window
                        // the user minimized as merely hidden, so it would
                        // be un-minimized when the workspace re-activates.
                        .minimized = window.minimized,
                        .border_style = border.style,
                        .border_width = border.width,
                        .border_overridden = border.overridden,
                        .tab_bar = std::nullopt,
                    }
                );
            }
        }
    };

    if(workspace.focused_window)
    {
        const auto fullscreen_window = std::ranges::find_if(
            workspace.windows,
            [&](const ManagedWindow& window)
            {
                return window.id == *workspace.focused_window
                    && window.fullscreen_mode != FullscreenMode::none && !window.minimized;
            }
        );
        if(fullscreen_window != workspace.windows.end())
        {
            const auto fs_border = resolve_border(*fullscreen_window, m_options);
            placements.push_back(
                Placement{
                    .window = fullscreen_window->id,
                    .rectangle = m_work_area,
                    .visible = true,
                    .focused = true,
                    .minimized = false,
                    .border_style = fs_border.style,
                    .border_width = fs_border.width,
                    .border_overridden = fs_border.overridden,
                    .fullscreen = true,
                    .tab_bar = std::nullopt,
                }
            );
            for(const auto& window : workspace.windows)
            {
                if(window.id == fullscreen_window->id)
                {
                    continue;
                }
                const auto border = resolve_border(window, m_options);
                placements.push_back(
                    Placement{
                        .window = window.id,
                        .rectangle = m_work_area,
                        .visible = false,
                        .focused = false,
                        .minimized = window.minimized,
                        .border_style = border.style,
                        .border_width = border.width,
                        .border_overridden = border.overridden,
                        .tab_bar = std::nullopt,
                    }
                );
            }
            append_hidden_inactive_workspaces();
            return;
        }
    }

    const Rect tiled_area = inset_rect(m_work_area, m_options.outer_gap);
    const auto& tree = m_workspace_trees[active_workspace_index()];
    if(tree)
    {
        append_tiled_placements(workspace, *tree, tiled_area, placements);
    }
    append_floating_placements(workspace, placements);
    for(const auto& window : workspace.windows)
    {
        if(window.minimized)
        {
            const auto border = resolve_border(window, m_options);
            placements.push_back(
                Placement{
                    .window = window.id,
                    .rectangle = m_work_area,
                    .visible = false,
                    .focused = false,
                    .minimized = true,
                    .border_style = border.style,
                    .border_width = border.width,
                    .border_overridden = border.overridden,
                    .tab_bar = std::nullopt,
                }
            );
        }
    }

    append_hidden_inactive_workspaces();
}

int LayoutEngine::node_weight(const LayoutNode& node) noexcept
{
    return std::max(minimum_node_weight, node.weight);
}

bool LayoutEngine::window_is_visible_tiled(const Workspace& workspace, WindowId window)
{
    const auto candidate = std::ranges::find_if(
        workspace.windows,
        [&](const ManagedWindow& managed)
        {
            return managed.id == window;
        }
    );
    return candidate != workspace.windows.end() && !candidate->floating && !candidate->minimized;
}

bool LayoutEngine::node_has_tiled_windows(const Workspace& workspace, const LayoutNode& node) const
{
    if(node.window)
    {
        return window_is_visible_tiled(workspace, *node.window);
    }

    return std::ranges::any_of(
        node.children,
        [&](const LayoutNode& child)
        {
            return node_has_tiled_windows(workspace, child);
        }
    );
}

std::optional<WindowId> LayoutEngine::first_visible_tiled_window(
    const Workspace& workspace,
    const LayoutNode& node
) const
{
    if(node.window)
    {
        if(window_is_visible_tiled(workspace, *node.window))
        {
            return node.window;
        }
        return std::nullopt;
    }

    for(const auto& child : node.children)
    {
        if(auto window = first_visible_tiled_window(workspace, child))
        {
            return window;
        }
    }
    return std::nullopt;
}

std::optional<WindowId> LayoutEngine::closest_visible_tiled_window(
    const Workspace& workspace,
    const LayoutNode& node,
    Rect node_rectangle,
    int source_center_perpendicular,
    Axis perpendicular_axis,
    int inner_gap
) const
{
    if(node.window)
    {
        if(window_is_visible_tiled(workspace, *node.window))
        {
            return node.window;
        }
        return std::nullopt;
    }

    std::optional<WindowId> best;
    std::int64_t best_distance = std::numeric_limits<std::int64_t>::max();

    for_each_tiled_child_slice(
        node,
        node_rectangle,
        std::max(0, inner_gap),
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
            const auto& child = node.children[slice.child_index];
            const auto candidate = closest_visible_tiled_window(
                workspace,
                child,
                slice.rectangle,
                source_center_perpendicular,
                perpendicular_axis,
                inner_gap
            );
            if(!candidate)
            {
                return;
            }
            // Distance is measured between the candidate's child rectangle
            // center (along the perpendicular axis) and the source's
            // perpendicular center. Picks the leaf whose row (for
            // horizontal moves) or column (for vertical moves) aligns
            // most closely with the source's row/column.
            const int candidate_center =
                perpendicular_axis == Axis::horizontal
                    ? saturating_add(slice.rectangle.x(), slice.rectangle.width() / 2)
                    : saturating_add(slice.rectangle.y(), slice.rectangle.height() / 2);
            const auto distance = std::abs(
                static_cast<std::int64_t>(candidate_center)
                - static_cast<std::int64_t>(source_center_perpendicular)
            );
            if(distance < best_distance)
            {
                best_distance = distance;
                best = candidate;
            }
        }
    );
    if(best)
    {
        return best;
    }
    return first_visible_tiled_window(workspace, node);
}

void LayoutEngine::ensure_focus_scope_storage(std::size_t workspace_index)
{
    const auto target_size = std::max(m_workspaces.size(), workspace_index + 1U);
    if(m_focused_scope_anchors.size() < target_size)
    {
        m_focused_scope_anchors.resize(target_size);
    }
}

void LayoutEngine::clear_focus_scope(std::size_t workspace_index) noexcept
{
    if(workspace_index < m_focused_scope_anchors.size())
    {
        m_focused_scope_anchors[workspace_index].reset();
    }
}

void LayoutEngine::reset_focus_scope_to_window(std::size_t workspace_index, WindowId window)
{
    if(workspace_index >= m_workspaces.size() || !window)
    {
        clear_focus_scope(workspace_index);
        return;
    }
    ensure_focus_scope_storage(workspace_index);

    const auto location = location_of(window);
    if(!location || location->workspace_index != workspace_index)
    {
        clear_focus_scope(workspace_index);
        return;
    }
    const auto& managed = m_workspaces[location->workspace_index].windows[location->window_index];
    if(managed.floating || managed.minimized)
    {
        clear_focus_scope(workspace_index);
        return;
    }

    m_focused_scope_anchors[workspace_index] =
        FocusScopeAnchor{.anchor_leaf = window, .ancestor_depth = 0U};
}

std::optional<LayoutEngine::ResolvedFocusScope> LayoutEngine::resolve_focus_scope(
    std::size_t workspace_index
)
{
    if(workspace_index >= m_workspaces.size() || workspace_index >= m_workspace_trees.size())
    {
        return std::nullopt;
    }
    ensure_focus_scope_storage(workspace_index);

    auto& workspace = m_workspaces[workspace_index];
    const auto& tree = m_workspace_trees[workspace_index];
    if(!tree)
    {
        clear_focus_scope(workspace_index);
        return std::nullopt;
    }

    const auto make_resolved = [&](FocusScopeAnchor anchor) -> std::optional<ResolvedFocusScope>
    {
        if(!anchor.anchor_leaf)
        {
            return std::nullopt;
        }

        auto anchor_path = path_to_window(*tree, anchor.anchor_leaf);
        if(!anchor_path || !window_is_visible_tiled(workspace, anchor.anchor_leaf))
        {
            return std::nullopt;
        }

        const auto ancestor_depth = std::min(anchor.ancestor_depth, anchor_path->size());
        const auto scope_size = anchor_path->size() - ancestor_depth;
        NodePath scope_path;
        scope_path.reserve(scope_size);
        for(std::size_t index = 0; index < scope_size; ++index)
        {
            scope_path.push_back((*anchor_path)[index]);
        }

        const auto* scope_node = node_at_path(*tree, scope_path);
        if(scope_node == nullptr || !node_has_tiled_windows(workspace, *scope_node))
        {
            return std::nullopt;
        }

        return ResolvedFocusScope{
            .anchor_leaf = anchor.anchor_leaf,
            .anchor_path = std::move(*anchor_path),
            .scope_path = std::move(scope_path),
            .ancestor_depth = ancestor_depth,
        };
    };

    const auto focus_location =
        workspace.focused_window ? location_of(*workspace.focused_window) : std::nullopt;
    const bool focus_is_valid = focus_location && focus_location->workspace_index == workspace_index
                             && !workspace.windows[focus_location->window_index].minimized;
    if(focus_is_valid)
    {
        const FocusScopeAnchor focused_leaf{
            .anchor_leaf = *workspace.focused_window,
            .ancestor_depth = 0U,
        };
        if(auto focused_scope = make_resolved(focused_leaf))
        {
            const auto& anchor = m_focused_scope_anchors[workspace_index];
            if(!anchor || anchor->anchor_leaf != focused_leaf.anchor_leaf)
            {
                m_focused_scope_anchors[workspace_index] = focused_leaf;
                return focused_scope;
            }
        }
        else
        {
            clear_focus_scope(workspace_index);
            return std::nullopt;
        }
    }

    if(const auto& anchor = m_focused_scope_anchors[workspace_index])
    {
        if(auto resolved = make_resolved(*anchor))
        {
            m_focused_scope_anchors[workspace_index] = FocusScopeAnchor{
                .anchor_leaf = resolved->anchor_leaf,
                .ancestor_depth = resolved->ancestor_depth,
            };
            workspace.focused_window = resolved->anchor_leaf;
            return resolved;
        }
    }

    if(!focus_is_valid)
    {
        if(auto replacement = first_visible_tiled_window(workspace, *tree))
        {
            workspace.focused_window = *replacement;
            const FocusScopeAnchor replacement_anchor{
                .anchor_leaf = *replacement,
                .ancestor_depth = 0U,
            };
            m_focused_scope_anchors[workspace_index] = replacement_anchor;
            return make_resolved(replacement_anchor);
        }
        workspace.focused_window = std::nullopt;
    }

    clear_focus_scope(workspace_index);
    return std::nullopt;
}

std::optional<Rect> LayoutEngine::rectangle_for_path(
    const Workspace& workspace,
    const LayoutNode& root,
    std::span<const std::size_t> path,
    Rect rectangle
) const
{
    const auto* node = &root;
    for(const auto child_index : path)
    {
        if(node->window || child_index >= node->children.size())
        {
            return std::nullopt;
        }
        std::optional<Rect> child_rectangle;
        for_each_tiled_child_slice(
            *node,
            rectangle,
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
                if(slice.child_index == child_index)
                {
                    child_rectangle = slice.rectangle;
                }
            }
        );
        if(!child_rectangle)
        {
            return std::nullopt;
        }
        rectangle = *child_rectangle;
        node = &node->children[child_index];
    }
    return rectangle;
}

void LayoutEngine::append_tiled_placements(
    const Workspace& workspace,
    const LayoutNode& node,
    Rect rectangle,
    std::vector<Placement>& placements
) const
{
    if(node.window)
    {
        const auto window = std::ranges::find_if(
            workspace.windows,
            [&](const ManagedWindow& candidate)
            {
                return candidate.id == *node.window;
            }
        );
        if(window != workspace.windows.end() && !window->floating && !window->minimized)
        {
            const auto border = resolve_border(*window, m_options);
            placements.push_back(
                Placement{
                    .window = window->id,
                    .rectangle = rectangle,
                    .visible = true,
                    .focused = workspace.focused_window == window->id,
                    .minimized = false,
                    .border_style = border.style,
                    .border_width = border.width,
                    .border_overridden = border.overridden,
                    .tab_bar = std::nullopt,
                }
            );
        }
        return;
    }

    if(node.is_collapsed_container() && !node.children.empty())
    {
        // Only children with at least one visible tiled window occupy a
        // tab/stack row. Minimized children keep their tree slot for
        // restore, but must not reserve blank "ghost" rows in the bar
        // or steal the active tab from visible siblings.
        std::vector<std::size_t> visible_children;
        visible_children.reserve(node.children.size());
        for(std::size_t index = 0; index < node.children.size(); ++index)
        {
            if(node_has_tiled_windows(workspace, node.children[index]))
            {
                visible_children.push_back(index);
            }
        }
        if(visible_children.empty())
        {
            return;
        }

        // Tabbed / stacked container: only the MRU-active child renders
        // into the rectangle (minus the tab bar strip at the top); all
        // sibling children's windows are emitted as hidden placements
        // so the backend can hide them while the user is on a
        // different tab. The tab bar itself is chrome the Win32 backend
        // draws as an overlay window using the same height constant
        // (`collapsed_container_tab_bar_height`) so the layout and the
        // chrome stay in lockstep without a separate handshake.
        //
        // Tabbed containers reserve a single Windows-caption-height row
        // and split it into N horizontal segments; stacked containers
        // reserve one full-height row PER visible child so every title
        // gets the same vertical room as a native Windows title bar. The
        // cap at half the container height keeps the chrome from
        // inverting the content-vs-chrome ratio on unusually short
        // containers (deep stacks on a tiny screen fall back to per-row
        // sharing instead of erasing the active child).
        const std::size_t active_index =
            active_collapsed_child_index(workspace, node, visible_children);
        const int per_row_height = collapsed_container_tab_bar_height;
        const int requested_chrome = node.layout == ContainerLayout::stacked
                                       ? per_row_height * static_cast<int>(visible_children.size())
                                       : per_row_height;
        const int reserved_chrome = std::min(requested_chrome, std::max(0, rectangle.height() / 2));
        const Rect content_rectangle{
            rectangle.x(),
            rectangle.y() + reserved_chrome,
            rectangle.width(),
            std::max(0, rectangle.height() - reserved_chrome),
        };
        const Rect chrome_strip{
            rectangle.x(),
            rectangle.y(),
            rectangle.width(),
            reserved_chrome,
        };
        const auto active_leaf = first_visible_tiled_window(workspace, node.children[active_index]);
        const std::size_t placements_before_active = placements.size();
        for(const std::size_t index : visible_children)
        {
            if(index == active_index)
            {
                append_tiled_placements(
                    workspace,
                    node.children[index],
                    content_rectangle,
                    placements
                );
            }
            else
            {
                append_hidden_tiled_placements(workspace, node.children[index], placements);
            }
        }
        // Attach the chrome-strip indicator to whichever placement
        // among the newly emitted ones represents the active leaf
        // window. The Win32 backend uses this rectangle + segment
        // count + active index to paint a thin tab/stack bar above
        // the visible tile so the user can see they're inside a
        // collapsed container (and how many visible siblings exist)
        // without having to remember the workspace structure. The list
        // of per-segment WindowIds (`tab_window_ids`) lets the backend
        // look up each tab's title from its own Win32 cache and
        // render it inside the segment.
        if(active_leaf && reserved_chrome > 0)
        {
            std::vector<WindowId> tab_window_ids;
            tab_window_ids.reserve(visible_children.size());
            std::size_t visible_active_index = 0U;
            for(std::size_t visible_pos = 0; visible_pos < visible_children.size(); ++visible_pos)
            {
                const std::size_t child_index = visible_children[visible_pos];
                if(child_index == active_index)
                {
                    visible_active_index = visible_pos;
                }
                tab_window_ids.push_back(
                    first_visible_tiled_window(workspace, node.children[child_index])
                        .value_or(WindowId{})
                );
            }
            for(std::size_t index = placements_before_active; index < placements.size(); ++index)
            {
                if(placements[index].window == *active_leaf && placements[index].visible)
                {
                    placements[index].tab_bar = Placement::TabBarInfo{
                        .rectangle = chrome_strip,
                        .count = static_cast<std::uint16_t>(std::min<std::size_t>(
                            visible_children.size(),
                            std::numeric_limits<std::uint16_t>::max()
                        )),
                        .active_index = static_cast<std::uint16_t>(std::min<std::size_t>(
                            visible_active_index,
                            std::numeric_limits<std::uint16_t>::max()
                        )),
                        .layout = node.layout,
                        .tab_window_ids = std::move(tab_window_ids),
                    };
                    break;
                }
            }
        }
        return;
    }

    for_each_tiled_child_slice(
        node,
        rectangle,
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
            append_tiled_placements(
                workspace,
                node.children[slice.child_index],
                slice.rectangle,
                placements
            );
        }
    );
}

std::size_t LayoutEngine::active_collapsed_child_index(
    const Workspace& workspace,
    const LayoutNode& node,
    std::span<const std::size_t> visible_children
)
{
    // Walk the workspace's MRU focus stack from most to least recent;
    // return the index of the first visible child subtree that contains
    // a visible tiled window from that stack. Minimized windows stay in
    // `focus_stack` for restore, so they must not steal the active tab
    // from visible siblings.
    for(const auto window : workspace.focus_stack)
    {
        if(!window_is_visible_tiled(workspace, window))
        {
            continue;
        }
        for(const std::size_t index : visible_children)
        {
            if(subtree_contains_window(node.children[index], window))
            {
                return index;
            }
        }
    }
    // Fallback when no visible tiled descendant in this container has
    // ever been focused on this workspace: default to the first visible
    // child so a real window is shown.
    return visible_children.front();
}

bool LayoutEngine::subtree_contains_window(const LayoutNode& node, WindowId window)
{
    if(node.window)
    {
        return *node.window == window;
    }
    return std::ranges::any_of(
        node.children,
        [window](const LayoutNode& child)
        {
            return subtree_contains_window(child, window);
        }
    );
}

void LayoutEngine::append_hidden_tiled_placements(
    const Workspace& workspace,
    const LayoutNode& node,
    std::vector<Placement>& placements
) const
{
    if(node.window)
    {
        const auto window = std::ranges::find_if(
            workspace.windows,
            [&](const ManagedWindow& candidate)
            {
                return candidate.id == *node.window;
            }
        );
        if(window != workspace.windows.end() && !window->floating && !window->minimized)
        {
            // Zero-sized rect for the same reason hidden inactive
            // workspace placements use it (compute_placements top
            // comment): if anything in the apply path mistakenly used
            // the rectangle, a zero rect leaves the window invisible
            // rather than ballooning to full screen.
            const auto border = resolve_border(*window, m_options);
            placements.push_back(
                Placement{
                    .window = window->id,
                    .rectangle = Rect{},
                    .visible = false,
                    .focused = false,
                    .minimized = false,
                    .border_style = border.style,
                    .border_width = border.width,
                    .border_overridden = border.overridden,
                    .tab_bar = std::nullopt,
                }
            );
        }
        return;
    }
    for(const auto& child : node.children)
    {
        append_hidden_tiled_placements(workspace, child, placements);
    }
}

void LayoutEngine::append_floating_placements(
    const Workspace& workspace,
    std::vector<Placement>& placements
) const
{
    for(const auto& window : workspace.windows)
    {
        if(!window.floating || window.minimized)
        {
            continue;
        }
        const auto border = resolve_border(window, m_options);
        placements.push_back(
            Placement{
                .window = window.id,
                .rectangle = window.floating_rectangle,
                .visible = true,
                .focused = workspace.focused_window == window.id,
                .minimized = false,
                .border_style = border.style,
                .border_width = border.width,
                .border_overridden = border.overridden,
                .tab_bar = std::nullopt,
            }
        );
    }
}

void LayoutEngine::focus_direction(Direction direction)
{
    const auto workspace_index = active_workspace_index();
    auto scope = resolve_focus_scope(workspace_index);
    if(!scope || scope->scope_path.empty())
    {
        return;
    }

    auto& workspace = m_workspaces[workspace_index];
    const auto& tree = m_workspace_trees[workspace_index];
    if(!tree)
    {
        return;
    }

    const auto focus_location = location_of(scope->anchor_leaf);
    if(focus_location
       && m_workspaces[focus_location->workspace_index]
                  .windows[focus_location->window_index]
                  .fullscreen_mode
              != FullscreenMode::none)
    {
        return;
    }

    const Axis focus_axis = axis_for_direction(direction);
    const Axis perpendicular_axis =
        focus_axis == Axis::horizontal ? Axis::vertical : Axis::horizontal;
    const bool before = direction_is_before(direction);
    const auto scope_span = std::span<const std::size_t>{
        scope->scope_path.data(),
        scope->scope_path.size(),
    };
    const auto anchor_span = std::span<const std::size_t>{
        scope->anchor_path.data(),
        scope->anchor_path.size(),
    };
    const Rect tiled_area = inset_rect(m_work_area, m_options.outer_gap);
    const auto source_rect = rectangle_for_path(workspace, *tree, anchor_span, tiled_area);
    const int source_center_perpendicular = [&]() -> int
    {
        if(!source_rect)
        {
            return 0;
        }
        if(perpendicular_axis == Axis::horizontal)
        {
            return saturating_add(source_rect->x(), source_rect->width() / 2);
        }
        return saturating_add(source_rect->y(), source_rect->height() / 2);
    }();
    for(std::size_t depth = scope->scope_path.size(); depth > 0U; --depth)
    {
        const auto parent_path = scope_span.subspan(0U, depth - 1U);
        const auto* parent = node_at_path(*tree, parent_path);
        if(parent == nullptr || parent->window || parent->axis() != focus_axis)
        {
            continue;
        }

        const auto child_index = scope->scope_path[depth - 1U];
        if(child_index >= parent->children.size())
        {
            continue;
        }

        const auto descend = [&](std::size_t sibling_index) -> std::optional<WindowId>
        {
            std::vector<std::size_t> sibling_path(parent_path.begin(), parent_path.end());
            sibling_path.push_back(sibling_index);
            const auto sibling_rect = rectangle_for_path(
                workspace,
                *tree,
                std::span<const std::size_t>{
                    sibling_path.data(),
                    sibling_path.size(),
                },
                tiled_area
            );
            if(!sibling_rect || !source_rect)
            {
                return first_visible_tiled_window(workspace, parent->children[sibling_index]);
            }
            return closest_visible_tiled_window(
                workspace,
                parent->children[sibling_index],
                *sibling_rect,
                source_center_perpendicular,
                perpendicular_axis,
                std::max(0, m_options.inner_gap)
            );
        };

        if(before)
        {
            for(std::size_t index = child_index; index > 0U; --index)
            {
                const auto sibling_index = index - 1U;
                if(auto window = descend(sibling_index))
                {
                    set_workspace_focus(workspace_index, *window);
                    return;
                }
            }
        }
        else
        {
            for(std::size_t sibling_index = child_index + 1U;
                sibling_index < parent->children.size();
                ++sibling_index)
            {
                if(auto window = descend(sibling_index))
                {
                    set_workspace_focus(workspace_index, *window);
                    return;
                }
            }
        }
    }
}

void LayoutEngine::focus_parent()
{
    const auto workspace_index = active_workspace_index();
    auto scope = resolve_focus_scope(workspace_index);
    if(!scope || scope->scope_path.empty())
    {
        return;
    }

    m_focused_scope_anchors[workspace_index] = FocusScopeAnchor{
        .anchor_leaf = scope->anchor_leaf,
        .ancestor_depth = std::min(scope->ancestor_depth + 1U, scope->anchor_path.size()),
    };
    m_workspaces[workspace_index].focused_window = scope->anchor_leaf;
}

void LayoutEngine::focus_child()
{
    const auto workspace_index = active_workspace_index();
    auto scope = resolve_focus_scope(workspace_index);
    if(!scope || scope->ancestor_depth == 0U)
    {
        return;
    }

    m_focused_scope_anchors[workspace_index] = FocusScopeAnchor{
        .anchor_leaf = scope->anchor_leaf,
        .ancestor_depth = scope->ancestor_depth - 1U,
    };
    m_workspaces[workspace_index].focused_window = scope->anchor_leaf;
}

} // namespace yucca::core
