#include "yucca/core/types.hpp"

#include <cstddef>

#ifndef _WIN32
    #include "yucca/core/command.hpp"

    #include <optional>
    #include <span>
    #include <utility>
    #include <vector>
#endif

// Toolchain detection: the private-access tests below use a
// `#define private public` trick to reach LayoutEngine internals
// without a friend declaration. On Windows the trick breaks the
// system standard-library headers it forwards through, so we skip
// these tests there and fall back to a placeholder so the suite
// still has at least one entry per file. Linux / macOS clang and
// GCC keep the full private-access coverage where the trick is
// portable.
#ifdef _WIN32
    #include "yucca/core/layout.hpp"

    #include <string_view>
#else
    #if defined(__clang__)
        #pragma clang diagnostic push
        #pragma clang diagnostic ignored "-Wkeyword-macro"
    #endif
    #define private public
    #include "yucca/core/layout.hpp"
    #undef private
    #if defined(__clang__)
        #pragma clang diagnostic pop
    #endif
#endif

#include "test_support.hpp"

using namespace yucca::core;

namespace
{

[[maybe_unused]] constexpr WindowId first_window{1};
[[maybe_unused]] constexpr WindowId second_window{2};
[[maybe_unused]] constexpr WindowId third_window{3};
[[maybe_unused]] constexpr Rect work_area{0, 0, 1200, 800};

#ifndef _WIN32
[[nodiscard]] LayoutEngine::LayoutNode leaf(WindowId window)
{
    return LayoutEngine::LayoutNode{
        .id = NodeId{},
        .layout = ContainerLayout::splith,
        .window = window,
        .children = {},
    };
}

[[nodiscard]] ResizeCommand grow_width()
{
    return ResizeCommand{
        .action = ResizeAction::grow,
        .dimension = ResizeDimension::width,
        .unit = ResizeUnit::pixels,
        .amount = 10,
    };
}
#endif

} // namespace

#ifdef _WIN32

YUCCA_TEST(layout_internal_private_access_tests_are_windows_only_placeholder)
{
    const LayoutEngine engine{work_area};
    YUCCA_EXPECT_EQ(engine.active_workspace(), std::string_view{"1"});
}

#else

// NOLINTBEGIN(bugprone-unchecked-optional-access)

YUCCA_TEST(layout_internal_handles_stale_or_empty_tiling_nodes)
{
    LayoutEngine empty{work_area};
    empty.m_workspace_trees[0] = LayoutEngine::LayoutNode{
        .id = NodeId{},
        .layout = ContainerLayout::splith,
        .window = std::nullopt,
        .children = {},
    };
    YUCCA_EXPECT_TRUE(empty.compute_placements().empty());

    LayoutEngine stale{work_area};
    YUCCA_EXPECT_TRUE(stale.insert_window(first_window).has_value());
    stale.m_workspace_trees[0] = LayoutEngine::LayoutNode{
        .id = NodeId{},
        .layout = ContainerLayout::splith,
        .window = std::nullopt,
        .children = {},
    };
    stale.m_workspace_trees[0]->children.push_back(leaf(first_window));
    stale.m_workspace_trees[0]->children.push_back(leaf(WindowId{999}));

    const auto placements = stale.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(placements.front().window, first_window);
}

YUCCA_TEST(layout_internal_normalizes_degenerate_trees)
{
    LayoutEngine engine{work_area};

    std::optional<LayoutEngine::LayoutNode> missing_tree;
    engine.normalize_tree(missing_tree);
    YUCCA_EXPECT_TRUE(!missing_tree.has_value());
    YUCCA_EXPECT_TRUE(
        !engine.remove_node_at_path(missing_tree, std::span<const std::size_t>{}, true).has_value()
    );

    auto empty_tree = LayoutEngine::LayoutNode{
        .id = NodeId{},
        .layout = ContainerLayout::splith,
        .window = std::nullopt,
        .children = {},
    };
    std::optional<LayoutEngine::LayoutNode> tree{std::move(empty_tree)};
    engine.normalize_tree(tree);
    YUCCA_EXPECT_TRUE(!tree.has_value());

    auto root = LayoutEngine::LayoutNode{
        .id = NodeId{},
        .layout = ContainerLayout::splith,
        .window = std::nullopt,
        .children = {},
    };
    root.children.push_back(
        LayoutEngine::LayoutNode{
            .id = NodeId{},
            .layout = ContainerLayout::splitv,
            .window = std::nullopt,
            .children = {},
        }
    );
    auto wrapper = LayoutEngine::LayoutNode{
        .id = NodeId{},
        .layout = ContainerLayout::splitv,
        .window = std::nullopt,
        .children = {},
    };
    wrapper.children.push_back(leaf(first_window));
    root.children.push_back(std::move(wrapper));
    tree = std::move(root);
    engine.normalize_tree(tree);
    YUCCA_EXPECT_TRUE(tree.has_value());
    YUCCA_EXPECT_TRUE(tree->window.has_value());
    YUCCA_EXPECT_EQ(*tree->window, first_window);
}

YUCCA_TEST(layout_internal_rejects_invalid_paths)
{
    LayoutEngine engine{work_area};
    auto root = LayoutEngine::LayoutNode{
        .id = NodeId{},
        .layout = ContainerLayout::splith,
        .window = std::nullopt,
        .children = {},
    };
    root.children.push_back(leaf(first_window));

    const std::vector<std::size_t> invalid_path{0U, 1U};
    YUCCA_EXPECT_TRUE(engine.node_at_path(root, invalid_path) == nullptr);

    const LayoutEngine::LayoutNode& const_root = root;
    const std::vector<std::size_t> valid_path{0U};
    YUCCA_EXPECT_TRUE(engine.node_at_path(const_root, valid_path) != nullptr);
    YUCCA_EXPECT_TRUE(engine.node_at_path(const_root, invalid_path) == nullptr);

    auto tree = std::optional<LayoutEngine::LayoutNode>{std::move(root)};
    const std::vector<std::size_t> missing_child{1U};
    YUCCA_EXPECT_TRUE(!engine.remove_node_at_path(tree, missing_child, true).has_value());
    YUCCA_EXPECT_TRUE(!engine.path_to_window(*tree, second_window).has_value());

    const Workspace workspace{
        .id = NodeId{},
        .name = "1",
        .split_axis = Axis::horizontal,
        .windows = {},
        .focused_window = std::nullopt,
        .workspace_fullscreen_window = std::nullopt,
        .focus_stack = {},
    };
    YUCCA_EXPECT_TRUE(
        !engine.rectangle_for_path(workspace, leaf(first_window), valid_path, work_area).has_value()
    );
    auto stale_root = LayoutEngine::LayoutNode{
        .id = NodeId{},
        .layout = ContainerLayout::splith,
        .window = std::nullopt,
        .children = {},
    };
    stale_root.children.push_back(leaf(first_window));
    YUCCA_EXPECT_TRUE(
        !engine.rectangle_for_path(workspace, stale_root, valid_path, work_area).has_value()
    );
}

YUCCA_TEST(layout_internal_relative_insertion_covers_root_and_empty_trees)
{
    const LayoutEngine engine{work_area};

    std::optional<LayoutEngine::LayoutNode> empty_tree;
    YUCCA_EXPECT_TRUE(engine.insert_node_relative_to(
        empty_tree,
        first_window,
        leaf(second_window),
        Direction::right
    ));
    YUCCA_EXPECT_EQ(*empty_tree->window, second_window);

    std::optional<LayoutEngine::LayoutNode> before_tree{leaf(first_window)};
    YUCCA_EXPECT_TRUE(engine.insert_node_relative_to(
        before_tree,
        first_window,
        leaf(second_window),
        Direction::left
    ));
    YUCCA_EXPECT_EQ(before_tree->children.front().window, second_window);

    std::optional<LayoutEngine::LayoutNode> after_tree{leaf(first_window)};
    YUCCA_EXPECT_TRUE(engine.insert_node_relative_to(
        after_tree,
        first_window,
        leaf(second_window),
        Direction::right
    ));
    YUCCA_EXPECT_EQ(after_tree->children.back().window, second_window);

    YUCCA_EXPECT_TRUE(!engine.insert_node_relative_to(
        after_tree,
        third_window,
        leaf(second_window),
        Direction::right
    ));
}

YUCCA_TEST(layout_internal_movement_guards_corrupt_state)
{
    LayoutEngine missing_tree{work_area};
    YUCCA_EXPECT_TRUE(missing_tree.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(missing_tree.insert_window(second_window).has_value());
    missing_tree.m_workspace_trees[0] = std::nullopt;
    YUCCA_EXPECT_TRUE(
        !missing_tree.move_window_relative_to(first_window, second_window, Direction::right)
    );
    missing_tree.move_focused(Direction::right);

    LayoutEngine missing_source_path{work_area};
    YUCCA_EXPECT_TRUE(missing_source_path.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(missing_source_path.insert_window(second_window).has_value());
    missing_source_path.m_workspace_trees[0] = leaf(second_window);
    YUCCA_EXPECT_TRUE(
        !missing_source_path.move_window_relative_to(first_window, second_window, Direction::right)
    );
    static_cast<void>(missing_source_path.focus_window(first_window));
    missing_source_path.move_focused(Direction::right);

    LayoutEngine removed_tree{work_area};
    YUCCA_EXPECT_TRUE(removed_tree.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(removed_tree.insert_window(second_window).has_value());
    removed_tree.m_workspace_trees[0] = leaf(first_window);
    YUCCA_EXPECT_TRUE(
        !removed_tree.move_window_relative_to(first_window, second_window, Direction::right)
    );

    LayoutEngine invalid_focus{work_area};
    YUCCA_EXPECT_TRUE(invalid_focus.insert_window(first_window).has_value());
    invalid_focus.m_workspaces[0].focused_window = WindowId{999};
    invalid_focus.move_focused(Direction::right);
    invalid_focus.focus_direction(Direction::right);

    LayoutEngine boundary{work_area};
    YUCCA_EXPECT_TRUE(boundary.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(boundary.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(boundary.focus_window(second_window));
    boundary.move_focused(Direction::right);
}

YUCCA_TEST(layout_internal_resize_guards_corrupt_state)
{
    LayoutEngine invalid_focus{work_area};
    YUCCA_EXPECT_TRUE(invalid_focus.insert_window(first_window).has_value());
    invalid_focus.m_workspaces[0].focused_window = WindowId{999};
    invalid_focus.resize_focused(grow_width());

    LayoutEngine missing_tree{work_area};
    YUCCA_EXPECT_TRUE(missing_tree.insert_window(first_window).has_value());
    missing_tree.m_workspace_trees[0] = std::nullopt;
    missing_tree.resize_focused(grow_width());

    LayoutEngine missing_path{work_area};
    YUCCA_EXPECT_TRUE(missing_path.insert_window(first_window).has_value());
    missing_path.m_workspace_trees[0] = leaf(second_window);
    missing_path.resize_focused(grow_width());
}

YUCCA_TEST(layout_internal_workspace_focus_relative_ignores_invalid_focus)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    engine.m_workspaces[0].focused_window = WindowId{999};
    engine.focus_relative(1);
    YUCCA_EXPECT_EQ(engine.m_workspaces[0].focused_window, WindowId{999});
}

YUCCA_TEST(layout_internal_focus_scope_recovers_from_stale_anchor)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(second_window));
    engine.m_focused_scope_anchors[0] = LayoutEngine::FocusScopeAnchor{
        .anchor_leaf = WindowId{999},
        .ancestor_depth = 99U,
    };

    engine.focus_direction(Direction::left);

    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{first_window});
}

YUCCA_TEST(layout_internal_focus_scope_repairs_invalid_focus)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    engine.m_workspaces[0].focused_window = WindowId{999};
    engine.m_focused_scope_anchors[0] = LayoutEngine::FocusScopeAnchor{
        .anchor_leaf = WindowId{999},
        .ancestor_depth = 99U,
    };

    engine.focus_direction(Direction::right);

    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{second_window});
}

YUCCA_TEST(layout_internal_tree_operations_cover_degenerate_state)
{
    LayoutEngine append_without_focus{work_area};
    YUCCA_EXPECT_TRUE(append_without_focus.insert_window(first_window).has_value());
    append_without_focus.m_workspaces[0].focused_window = std::nullopt;
    append_without_focus.append_tiled_window(0U, second_window);
    YUCCA_EXPECT_TRUE(!append_without_focus.m_workspace_trees[0]->window);

    LayoutEngine remove_missing_tree{work_area};
    remove_missing_tree.remove_tiled_window(0U, first_window);

    LayoutEngine remove_nested{work_area};
    YUCCA_EXPECT_TRUE(remove_nested.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(remove_nested.insert_window(second_window).has_value());
    auto wrapper = LayoutEngine::LayoutNode{
        .id = NodeId{},
        .layout = ContainerLayout::splitv,
        .window = std::nullopt,
        .children = {},
    };
    wrapper.children.push_back(leaf(second_window));
    wrapper.children.push_back(leaf(third_window));
    remove_nested.m_workspace_trees[0] = LayoutEngine::LayoutNode{
        .id = NodeId{},
        .layout = ContainerLayout::splith,
        .window = std::nullopt,
        .children = {},
    };
    remove_nested.m_workspace_trees[0]->children.push_back(leaf(first_window));
    remove_nested.m_workspace_trees[0]->children.push_back(std::move(wrapper));
    remove_nested.remove_tiled_window(0U, second_window);
    remove_nested.remove_tiled_window(0U, third_window);

    LayoutEngine remove_absent{work_area};
    YUCCA_EXPECT_TRUE(remove_absent.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(remove_absent.insert_window(second_window).has_value());
    remove_absent.remove_tiled_window(0U, third_window);

    LayoutEngine rebuild{work_area};
    YUCCA_EXPECT_TRUE(rebuild.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(rebuild.insert_window(second_window).has_value());
    rebuild.m_workspaces[0].windows[1].floating = true;
    rebuild.rebuild_workspace_order(0U);
    YUCCA_EXPECT_EQ(rebuild.m_workspaces[0].windows.back().id, second_window);

    LayoutEngine restore_missing_node{work_area};
    YUCCA_EXPECT_TRUE(restore_missing_node.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(restore_missing_node.set_window_minimized(first_window, true));
    restore_missing_node.m_workspace_trees[0] = std::nullopt;
    YUCCA_EXPECT_TRUE(restore_missing_node.set_window_minimized(first_window, false));
    YUCCA_EXPECT_TRUE(restore_missing_node.m_workspace_trees[0].has_value());
    YUCCA_EXPECT_EQ(*restore_missing_node.m_workspace_trees[0]->window, first_window);

    LayoutEngine close_minimized{work_area};
    YUCCA_EXPECT_TRUE(close_minimized.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(close_minimized.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(close_minimized.set_window_minimized(first_window, true));
    close_minimized.remove_window(first_window);
    YUCCA_EXPECT_TRUE(
        !close_minimized.path_to_window(*close_minimized.m_workspace_trees[0], first_window)
    );
}

YUCCA_TEST(layout_internal_wrap_and_layout_axis_cover_recursive_paths)
{
    LayoutEngine missing_tree{work_area};
    YUCCA_EXPECT_TRUE(missing_tree.insert_window(first_window).has_value());
    missing_tree.m_workspace_trees[0] = std::nullopt;
    missing_tree.wrap_focused_window(ContainerLayout::splitv);

    LayoutEngine nested_wrap{work_area};
    YUCCA_EXPECT_TRUE(nested_wrap.insert_window(first_window).has_value());
    auto child = LayoutEngine::LayoutNode{
        .id = NodeId{},
        .layout = ContainerLayout::splith,
        .window = std::nullopt,
        .children = {},
    };
    child.children.push_back(leaf(first_window));
    nested_wrap.m_workspace_trees[0] = LayoutEngine::LayoutNode{
        .id = NodeId{},
        .layout = ContainerLayout::splith,
        .window = std::nullopt,
        .children = {},
    };
    nested_wrap.m_workspace_trees[0]->children.push_back(std::move(child));
    nested_wrap.wrap_focused_window(ContainerLayout::splitv);

    LayoutEngine nested_axis{work_area};
    YUCCA_EXPECT_TRUE(nested_axis.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(nested_axis.insert_window(second_window).has_value());
    nested_axis.m_workspace_trees[0] = LayoutEngine::LayoutNode{
        .id = NodeId{},
        .layout = ContainerLayout::splith,
        .window = std::nullopt,
        .children = {},
    };
    auto nested_child = LayoutEngine::LayoutNode{
        .id = NodeId{},
        .layout = ContainerLayout::splith,
        .window = std::nullopt,
        .children = {},
    };
    nested_child.children.push_back(leaf(second_window));
    nested_axis.m_workspace_trees[0]->children.push_back(leaf(first_window));
    nested_axis.m_workspace_trees[0]->children.push_back(std::move(nested_child));
    YUCCA_EXPECT_TRUE(nested_axis.focus_window(second_window));
    nested_axis.set_focused_container_layout(ContainerLayout::splitv);

    YUCCA_EXPECT_TRUE(nested_axis.focus_window(first_window));
    nested_axis.set_focused_floating(ToggleMode::enable);
    nested_axis.m_workspace_trees[0] = LayoutEngine::LayoutNode{
        .id = NodeId{},
        .layout = ContainerLayout::splith,
        .window = std::nullopt,
        .children = {},
    };
    nested_axis.m_workspace_trees[0]->children.push_back(leaf(second_window));
    nested_axis.m_workspaces[0].focused_window = WindowId{999};
    nested_axis.set_focused_container_layout(ContainerLayout::splitv);
}

// NOLINTEND(bugprone-unchecked-optional-access)

#endif
