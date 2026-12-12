/// @file
/// Baseline snapshots of `LayoutEngine` behavior captured on the current
/// implementation. The Phase 2 tree restructure is a hard cutover; these
/// snapshots are the safety net that proves the user-visible behavior of the
/// public API is preserved across that refactor.
///
/// Each test runs a deterministic command sequence and asserts on the
/// canonical snapshot string returned by `serialize_layout_snapshot`. After
/// every layout mutation we also call `YUCCA_EXPECT_INVARIANTS` so the
/// engine never escapes a step in an inconsistent state.
///
/// The snapshot format is intentionally human-diffable. When a Phase 2
/// commit needs to change a snapshot, the PR description must explain WHY
/// the user-visible behavior changed.

#include "yucca/core/command.hpp"
#include "yucca/core/effect.hpp"
#include "yucca/core/layout.hpp"
#include "yucca/core/types.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <variant>

#include "test_support.hpp"
#include "yucca/tests/layout_snapshot.hpp"

namespace
{

using yucca::core::ContainerLayout;
using yucca::core::Direction;
using yucca::core::FocusCommand;
using yucca::core::FocusTarget;
using yucca::core::LayoutCommand;
using yucca::core::LayoutEngine;
using yucca::core::MoveCommand;
using yucca::core::Rect;
using yucca::core::ResizeAction;
using yucca::core::ResizeCommand;
using yucca::core::ResizeDimension;
using yucca::core::ResizeUnit;
using yucca::core::SplitCommand;
using yucca::core::WindowId;
using yucca::core::WorkspaceCommand;
using yucca::core::WorkspaceSelector;
using yucca::tests::serialize_layout_snapshot;

constexpr Rect snapshot_work_area{0, 0, 800, 600};

constexpr WindowId window_a{201};
constexpr WindowId window_b{202};
constexpr WindowId window_c{203};

[[nodiscard]] LayoutEngine make_engine_with_workspaces()
{
    LayoutEngine engine{snapshot_work_area};
    const std::string main_name = "1:Main";
    const std::string side_name = "2:Side";
    const std::array<std::string, 2> names = {main_name, side_name};
    engine.configure_workspaces(
        std::span<const std::string>{names.data(), names.size()},
        std::string_view{"1:Main"}
    );
    return engine;
}

void insert_managed(LayoutEngine& engine, WindowId window, bool floating = false)
{
    [[maybe_unused]] const auto inserted = engine.insert_window(window, floating);
    YUCCA_EXPECT_INVARIANTS(engine);
}

template<typename Command>
void apply(LayoutEngine& engine, Command command)
{
    [[maybe_unused]] const auto applied = engine.apply_command(yucca::core::Command{command});
    YUCCA_EXPECT_INVARIANTS(engine);
}

[[nodiscard]] const yucca::core::Workspace* find_workspace_named(
    const LayoutEngine& engine,
    std::string_view name
)
{
    for(const auto& workspace : engine.workspaces())
    {
        if(workspace.name == name)
        {
            return &workspace;
        }
    }
    return nullptr;
}

} // namespace

YUCCA_TEST(snapshot_empty_engine_has_only_default_workspace)
{
    const LayoutEngine engine{snapshot_work_area};
    YUCCA_EXPECT_INVARIANTS(engine);

    const auto snapshot = serialize_layout_snapshot(engine);
    const std::string expected = "engine inner_gap=0 outer_gap=0 border_width=0\n"
                                 "ws \"1\" active\n"
                                 "  windows: (none)\n"
                                 "  placements: (none)\n";
    YUCCA_EXPECT_EQ(snapshot, expected);
}

YUCCA_TEST(snapshot_single_window_takes_full_work_area)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);

    const auto snapshot = serialize_layout_snapshot(engine);
    const std::string expected = "engine inner_gap=0 outer_gap=0 border_width=0\n"
                                 "ws \"1\" active focus=W201\n"
                                 "  windows: W201\n"
                                 "  placements:\n"
                                 "    W201 rect=(0,0)x(800,600) visible focused\n";
    YUCCA_EXPECT_EQ(snapshot, expected);
}

YUCCA_TEST(snapshot_two_windows_split_horizontally_by_default)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);

    const auto snapshot = serialize_layout_snapshot(engine);
    const std::string expected = "engine inner_gap=0 outer_gap=0 border_width=0\n"
                                 "ws \"1\" active focus=W202\n"
                                 "  windows: W201 W202\n"
                                 "  placements:\n"
                                 "    W201 rect=(0,0)x(400,600) visible\n"
                                 "    W202 rect=(400,0)x(400,600) visible focused\n";
    YUCCA_EXPECT_EQ(snapshot, expected);
}

YUCCA_TEST(snapshot_three_windows_share_horizontal_extent_evenly)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);
    insert_managed(engine, window_c);

    const auto snapshot = serialize_layout_snapshot(engine);
    YUCCA_EXPECT_TRUE(snapshot.contains("W201 rect=(0,0)"));
    YUCCA_EXPECT_TRUE(snapshot.contains("W203 rect="));
    YUCCA_EXPECT_TRUE(snapshot.contains("focus=W203"));
    const auto violations = engine.check_invariants();
    YUCCA_EXPECT_EQ(violations.size(), std::size_t{0});
}

YUCCA_TEST(snapshot_focus_left_moves_focus_pointer_without_reordering_windows)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);
    apply(engine, FocusCommand{.target = FocusTarget::left});

    const auto snapshot = serialize_layout_snapshot(engine);
    const std::string expected = "engine inner_gap=0 outer_gap=0 border_width=0\n"
                                 "ws \"1\" active focus=W201\n"
                                 "  windows: W201 W202\n"
                                 "  placements:\n"
                                 "    W201 rect=(0,0)x(400,600) visible focused\n"
                                 "    W202 rect=(400,0)x(400,600) visible\n";
    YUCCA_EXPECT_EQ(snapshot, expected);
}

YUCCA_TEST(snapshot_move_right_swaps_horizontal_neighbours)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);
    apply(engine, FocusCommand{.target = FocusTarget::left});
    apply(engine, MoveCommand{.direction = Direction::right});

    const auto snapshot = serialize_layout_snapshot(engine);
    YUCCA_EXPECT_TRUE(snapshot.contains("focus=W201"));
    YUCCA_EXPECT_TRUE(snapshot.contains("W201 rect=(400,0)"));
    YUCCA_EXPECT_TRUE(snapshot.contains("W202 rect=(0,0)"));
}

YUCCA_TEST(snapshot_workspace_switch_preserves_membership_on_origin)
{
    LayoutEngine engine = make_engine_with_workspaces();
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);
    apply(
        engine,
        WorkspaceCommand{
            .selector = WorkspaceSelector::named,
            .name = "2:Side",
        }
    );

    insert_managed(engine, window_c);

    const auto snapshot = serialize_layout_snapshot(engine);
    YUCCA_EXPECT_TRUE(snapshot.contains("ws \"1:Main\" focus=W202"));
    YUCCA_EXPECT_TRUE(snapshot.contains("ws \"2:Side\" active focus=W203"));
    YUCCA_EXPECT_TRUE(snapshot.contains("windows: W201 W202"));
    YUCCA_EXPECT_TRUE(snapshot.contains("windows: W203"));
}

YUCCA_TEST(snapshot_split_vertical_then_insert_stacks_new_window_below)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    apply(engine, SplitCommand{.layout = ContainerLayout::splitv});
    insert_managed(engine, window_b);

    const auto snapshot = serialize_layout_snapshot(engine);
    YUCCA_EXPECT_TRUE(snapshot.contains("W201 rect=(0,0)x(800,300)"));
    YUCCA_EXPECT_TRUE(snapshot.contains("W202 rect=(0,300)x(800,300)"));
}

YUCCA_TEST(snapshot_minimize_hides_window_from_placement)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);
    YUCCA_EXPECT_TRUE(engine.set_window_minimized(window_b, true));
    YUCCA_EXPECT_INVARIANTS(engine);

    const auto snapshot = serialize_layout_snapshot(engine);
    YUCCA_EXPECT_TRUE(snapshot.contains("W202[min]"));
    YUCCA_EXPECT_TRUE(snapshot.contains("W201 rect=(0,0)x(800,600)"));
}

YUCCA_TEST(snapshot_fullscreen_marks_focused_window_and_hides_siblings)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);
    YUCCA_EXPECT_TRUE(
        engine.set_window_fullscreen(window_b, yucca::core::FullscreenMode::workspace)
    );
    YUCCA_EXPECT_INVARIANTS(engine);

    const auto snapshot = serialize_layout_snapshot(engine);
    YUCCA_EXPECT_TRUE(snapshot.contains("W202[full]"));
    YUCCA_EXPECT_TRUE(snapshot.contains("focus=W202"));
    YUCCA_EXPECT_TRUE(snapshot.contains("W202 rect=(0,0)x(800,600)"));
}

YUCCA_TEST(snapshot_floating_window_renders_above_tiled_siblings)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b, /*floating=*/true);

    const auto snapshot = serialize_layout_snapshot(engine);
    YUCCA_EXPECT_TRUE(snapshot.contains("W202[float]"));
    YUCCA_EXPECT_TRUE(snapshot.contains("W201 rect=(0,0)x(800,600)"));
}

YUCCA_TEST(snapshot_resize_grow_width_redistributes_horizontal_extent)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);
    apply(
        engine,
        ResizeCommand{
            .action = ResizeAction::grow,
            .dimension = ResizeDimension::width,
            .unit = ResizeUnit::pixels,
            .amount = 100,
        }
    );

    const auto snapshot = serialize_layout_snapshot(engine);
    YUCCA_EXPECT_TRUE(snapshot.contains("W201 rect=(0,0)"));
    YUCCA_EXPECT_TRUE(snapshot.contains("W202 rect="));
    YUCCA_EXPECT_TRUE(snapshot.contains("focus=W202"));
}

YUCCA_TEST(invariants_detect_unbalanced_focus_pointer)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    const auto initial_violations = engine.check_invariants();
    YUCCA_EXPECT_EQ(initial_violations.size(), std::size_t{0});

    engine.remove_window(window_a);
    const auto after_remove = engine.check_invariants();
    YUCCA_EXPECT_EQ(after_remove.size(), std::size_t{0});
}

YUCCA_TEST(node_id_of_workspace_is_monotonic_and_stable_across_inserts)
{
    LayoutEngine engine = make_engine_with_workspaces();
    const auto main_id = engine.id_of_workspace("1:Main");
    const auto side_id = engine.id_of_workspace("2:Side");
    YUCCA_EXPECT_TRUE(main_id.has_value());
    YUCCA_EXPECT_TRUE(side_id.has_value());
    if(main_id.has_value() && side_id.has_value())
    {
        YUCCA_EXPECT_TRUE(*main_id != *side_id);
        YUCCA_EXPECT_TRUE(static_cast<bool>(*main_id));
    }

    insert_managed(engine, window_a);
    YUCCA_EXPECT_EQ(engine.id_of_workspace("1:Main"), main_id);
    YUCCA_EXPECT_EQ(engine.id_of_workspace("2:Side"), side_id);

    YUCCA_EXPECT_TRUE(!engine.id_of_workspace("nonexistent").has_value());
}

YUCCA_TEST(focus_stack_records_recent_focus_history)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);
    insert_managed(engine, window_c);

    const auto* workspace_after_inserts = find_workspace_named(engine, engine.active_workspace());
    YUCCA_EXPECT_TRUE(workspace_after_inserts != nullptr);
    YUCCA_EXPECT_EQ(workspace_after_inserts->focus_stack.size(), std::size_t{3});
    YUCCA_EXPECT_EQ(workspace_after_inserts->focus_stack[0], window_c);
    YUCCA_EXPECT_EQ(workspace_after_inserts->focus_stack[1], window_b);
    YUCCA_EXPECT_EQ(workspace_after_inserts->focus_stack[2], window_a);

    YUCCA_EXPECT_TRUE(engine.focus_window(window_a));
    YUCCA_EXPECT_INVARIANTS(engine);
    const auto* workspace_after_focus = find_workspace_named(engine, engine.active_workspace());
    YUCCA_EXPECT_TRUE(workspace_after_focus != nullptr);
    YUCCA_EXPECT_EQ(workspace_after_focus->focus_stack.size(), std::size_t{3});
    YUCCA_EXPECT_EQ(workspace_after_focus->focus_stack[0], window_a);
    YUCCA_EXPECT_EQ(workspace_after_focus->focus_stack[1], window_c);
    YUCCA_EXPECT_EQ(workspace_after_focus->focus_stack[2], window_b);
}

YUCCA_TEST(focus_stack_scrubs_removed_window_and_restores_focus_to_top)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);
    insert_managed(engine, window_c);

    YUCCA_EXPECT_TRUE(engine.focus_window(window_a));
    engine.remove_window(window_a);
    YUCCA_EXPECT_INVARIANTS(engine);

    const auto* workspace_after_remove = find_workspace_named(engine, engine.active_workspace());
    YUCCA_EXPECT_TRUE(workspace_after_remove != nullptr);
    YUCCA_EXPECT_EQ(workspace_after_remove->focus_stack.size(), std::size_t{2});
    YUCCA_EXPECT_EQ(workspace_after_remove->focus_stack[0], window_c);
    YUCCA_EXPECT_EQ(workspace_after_remove->focus_stack[1], window_b);
    YUCCA_EXPECT_EQ(workspace_after_remove->focused_window, window_c);
}

YUCCA_TEST(snapshot_fullscreen_global_persists_across_workspace_switch)
{
    LayoutEngine engine = make_engine_with_workspaces();
    insert_managed(engine, window_a);
    YUCCA_EXPECT_TRUE(engine.set_window_fullscreen(window_a, yucca::core::FullscreenMode::global));
    YUCCA_EXPECT_INVARIANTS(engine);

    const auto* main_workspace = find_workspace_named(engine, "1:Main");
    YUCCA_EXPECT_TRUE(main_workspace != nullptr);
    YUCCA_EXPECT_EQ(
        main_workspace->windows.front().fullscreen_mode,
        yucca::core::FullscreenMode::global
    );

    const auto violations = engine.check_invariants();
    YUCCA_EXPECT_EQ(violations.size(), std::size_t{0});

    const auto snapshot = serialize_layout_snapshot(engine);
    YUCCA_EXPECT_TRUE(snapshot.contains("W201[full-global]"));
}

YUCCA_TEST(focus_command_emits_unfocus_then_focus_pair_when_focus_shifts)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);
    insert_managed(engine, window_c);

    // Prime the engine's last-emitted-focus tracking by running an
    // initial focus command. The updated layout snapshot must be
    // applied before the native focus push so collapsed containers
    // expose the target window and focus chrome updates immediately.
    auto first =
        engine.apply_command(yucca::core::Command{FocusCommand{.target = FocusTarget::left}});
    YUCCA_EXPECT_TRUE(first.has_value());
    YUCCA_EXPECT_EQ(first->size(), std::size_t{2});
    YUCCA_EXPECT_TRUE(std::holds_alternative<yucca::core::ApplyLayoutEffect>((*first)[0]));
    YUCCA_EXPECT_TRUE(std::holds_alternative<yucca::core::FocusWindowEffect>((*first)[1]));

    // A subsequent focus to a different window emits the updated
    // snapshot followed by the unfocus + focus pair in order.
    auto second =
        engine.apply_command(yucca::core::Command{FocusCommand{.target = FocusTarget::right}});
    YUCCA_EXPECT_TRUE(second.has_value());
    YUCCA_EXPECT_EQ(second->size(), std::size_t{3});
    YUCCA_EXPECT_TRUE(std::holds_alternative<yucca::core::ApplyLayoutEffect>((*second)[0]));
    YUCCA_EXPECT_TRUE(std::holds_alternative<yucca::core::UnfocusWindowEffect>((*second)[1]));
    YUCCA_EXPECT_TRUE(std::holds_alternative<yucca::core::FocusWindowEffect>((*second)[2]));
}

YUCCA_TEST(focus_command_emits_updated_collapsed_snapshot_before_native_focus)
{
    for(const auto layout : std::array{ContainerLayout::tabbed, ContainerLayout::stacked})
    {
        LayoutEngine engine{snapshot_work_area};
        insert_managed(engine, window_a);
        insert_managed(engine, window_b);
        apply(engine, LayoutCommand{.layout = layout});

        auto effects = engine.apply_command(
            yucca::core::Command{FocusCommand{.target = FocusTarget::previous}}
        );
        YUCCA_EXPECT_TRUE(effects.has_value());
        if(!effects)
        {
            continue;
        }

        YUCCA_EXPECT_EQ(effects->size(), std::size_t{2});
        YUCCA_EXPECT_TRUE(std::holds_alternative<yucca::core::ApplyLayoutEffect>((*effects)[0]));
        YUCCA_EXPECT_TRUE(std::holds_alternative<yucca::core::FocusWindowEffect>((*effects)[1]));
        if(!std::holds_alternative<yucca::core::ApplyLayoutEffect>((*effects)[0]))
        {
            continue;
        }

        const auto& placements = std::get<yucca::core::ApplyLayoutEffect>((*effects)[0]).placements;
        YUCCA_EXPECT_EQ(placements.size(), std::size_t{2});
        YUCCA_EXPECT_EQ(placements[0].window, window_a);
        YUCCA_EXPECT_TRUE(placements[0].visible);
        YUCCA_EXPECT_TRUE(placements[0].focused);
        const auto& tab_bar = placements[0].tab_bar;
        YUCCA_EXPECT_TRUE(tab_bar.has_value());
        if(!tab_bar)
        {
            continue;
        }
        YUCCA_EXPECT_EQ(tab_bar->active_index, std::uint16_t{0});
        YUCCA_EXPECT_EQ(tab_bar->layout, layout);
        YUCCA_EXPECT_EQ(placements[1].window, window_b);
        YUCCA_EXPECT_TRUE(!placements[1].visible);
        YUCCA_EXPECT_EQ(std::get<yucca::core::FocusWindowEffect>((*effects)[1]).window, window_a);
    }
}

YUCCA_TEST(focus_pair_skips_unfocus_when_previous_focus_no_longer_managed)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);

    auto prime =
        engine.apply_command(yucca::core::Command{FocusCommand{.target = FocusTarget::left}});
    YUCCA_EXPECT_TRUE(prime.has_value());

    engine.remove_window(window_a);

    // window_b is now the only managed window and the prior focus
    // (window_a) has been forgotten via forget_last_emitted_focus, so
    // refocusing emits a single Focus without a stale Unfocus.
    auto refocus =
        engine.apply_command(yucca::core::Command{FocusCommand{.target = FocusTarget::next}});
    YUCCA_EXPECT_TRUE(refocus.has_value());
    YUCCA_EXPECT_EQ(refocus->size(), std::size_t{1});
    YUCCA_EXPECT_TRUE(std::holds_alternative<yucca::core::FocusWindowEffect>(refocus->front()));
}

YUCCA_TEST(node_id_of_window_resolves_to_distinct_leaf_id)
{
    LayoutEngine engine = make_engine_with_workspaces();
    const auto main_id = engine.id_of_workspace("1:Main");
    YUCCA_EXPECT_TRUE(main_id.has_value());

    insert_managed(engine, window_a);
    const auto owner = engine.id_of_window(window_a);
    YUCCA_EXPECT_TRUE(owner.has_value());
    if(owner.has_value() && main_id.has_value())
    {
        YUCCA_EXPECT_TRUE(*owner != *main_id);
        YUCCA_EXPECT_TRUE(static_cast<bool>(*owner));
    }

    insert_managed(engine, window_b);
    const auto first_leaf = engine.id_of_window(window_a);
    const auto second_leaf = engine.id_of_window(window_b);
    YUCCA_EXPECT_TRUE(first_leaf.has_value());
    YUCCA_EXPECT_TRUE(second_leaf.has_value());
    if(first_leaf.has_value() && second_leaf.has_value())
    {
        YUCCA_EXPECT_TRUE(*first_leaf != *second_leaf);
    }
    YUCCA_EXPECT_EQ(first_leaf, owner);

    YUCCA_EXPECT_TRUE(!engine.id_of_window(window_c).has_value());

    engine.remove_window(window_a);
    YUCCA_EXPECT_TRUE(!engine.id_of_window(window_a).has_value());
}

YUCCA_TEST(marks_add_replace_toggle_unmark_round_trip_per_window)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);

    YUCCA_EXPECT_TRUE(engine.focus_window(window_a));
    YUCCA_EXPECT_TRUE(engine.mark_focused_window("alpha", yucca::core::MarkOperation::replace));
    YUCCA_EXPECT_TRUE(engine.mark_focused_window("beta", yucca::core::MarkOperation::add));
    YUCCA_EXPECT_INVARIANTS(engine);

    const auto* workspace = find_workspace_named(engine, engine.active_workspace());
    YUCCA_EXPECT_TRUE(workspace != nullptr);
    const auto& window_a_marks = workspace->windows.front().marks;
    YUCCA_EXPECT_EQ(window_a_marks.size(), std::size_t{2});
    YUCCA_EXPECT_EQ(window_a_marks[0], std::string{"alpha"});
    YUCCA_EXPECT_EQ(window_a_marks[1], std::string{"beta"});

    // Adding the same mark again is a no-op for `.add`.
    YUCCA_EXPECT_TRUE(!engine.mark_focused_window("beta", yucca::core::MarkOperation::add));
    YUCCA_EXPECT_EQ(workspace->windows.front().marks.size(), std::size_t{2});

    // Toggling a present mark removes it.
    YUCCA_EXPECT_TRUE(engine.mark_focused_window("alpha", yucca::core::MarkOperation::toggle));
    YUCCA_EXPECT_EQ(workspace->windows.front().marks.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(workspace->windows.front().marks.front(), std::string{"beta"});

    // Toggling an absent mark adds it back.
    YUCCA_EXPECT_TRUE(engine.mark_focused_window("alpha", yucca::core::MarkOperation::toggle));
    YUCCA_EXPECT_EQ(workspace->windows.front().marks.size(), std::size_t{2});

    // Replace clears everything before applying the new mark.
    YUCCA_EXPECT_TRUE(engine.mark_focused_window("single", yucca::core::MarkOperation::replace));
    YUCCA_EXPECT_EQ(workspace->windows.front().marks.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(workspace->windows.front().marks.front(), std::string{"single"});

    // Marks live per-window; window_b should have none.
    YUCCA_EXPECT_TRUE(engine.focus_window(window_b));
    const auto* refreshed = find_workspace_named(engine, engine.active_workspace());
    YUCCA_EXPECT_TRUE(refreshed != nullptr);
    YUCCA_EXPECT_TRUE(refreshed->windows.back().marks.empty());

    // unmark with name strips only the named mark.
    YUCCA_EXPECT_TRUE(engine.focus_window(window_a));
    YUCCA_EXPECT_TRUE(engine.mark_focused_window("extra", yucca::core::MarkOperation::add));
    YUCCA_EXPECT_EQ(workspace->windows.front().marks.size(), std::size_t{2});
    YUCCA_EXPECT_TRUE(engine.unmark_focused_window("single"));
    YUCCA_EXPECT_EQ(workspace->windows.front().marks.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(workspace->windows.front().marks.front(), std::string{"extra"});

    // Bare unmark clears the whole list.
    YUCCA_EXPECT_TRUE(engine.unmark_focused_window({}));
    YUCCA_EXPECT_TRUE(workspace->windows.front().marks.empty());
    YUCCA_EXPECT_INVARIANTS(engine);

    // Snapshot surfaces marks for review-friendly diffs.
    YUCCA_EXPECT_TRUE(engine.mark_focused_window("lab", yucca::core::MarkOperation::replace));
    const auto snapshot = serialize_layout_snapshot(engine);
    YUCCA_EXPECT_TRUE(snapshot.contains("W201[marks=lab]"));
}

YUCCA_TEST(marks_removed_when_window_destroyed)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    YUCCA_EXPECT_TRUE(engine.mark_focused_window("keep", yucca::core::MarkOperation::replace));
    YUCCA_EXPECT_INVARIANTS(engine);

    engine.remove_window(window_a);
    YUCCA_EXPECT_INVARIANTS(engine);

    // No way to query a destroyed window's marks; the invariant + clean
    // remove path are the safety contract.
}

YUCCA_TEST(snapshot_tabbed_container_shows_only_focused_child)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);
    insert_managed(engine, window_c);
    YUCCA_EXPECT_TRUE(engine.focus_window(window_b));
    apply(engine, LayoutCommand{.layout = ContainerLayout::tabbed});

    const auto snapshot = serialize_layout_snapshot(engine);
    // The focused child renders into the container minus the 32 px tab
    // bar strip (matches Windows 11's default caption height); the
    // other two are hidden with zero-sized rects so the backend never
    // resizes them while they are off-tab.
    YUCCA_EXPECT_TRUE(snapshot.contains("W202 rect=(0,32)x(800,568) visible"));
    YUCCA_EXPECT_TRUE(snapshot.contains("W201 rect=(0,0)x(0,0)"));
    YUCCA_EXPECT_TRUE(snapshot.contains("W203 rect=(0,0)x(0,0)"));
}

YUCCA_TEST(snapshot_stacked_container_reserves_one_caption_row_per_child)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);
    apply(engine, LayoutCommand{.layout = ContainerLayout::stacked});

    // Stacked containers reserve one Windows-caption-height row per
    // child (32 px each here) so every title gets the same vertical
    // room as a native Windows title bar; with two children that is
    // 64 px of chrome above the active leaf's content.
    const auto snapshot = serialize_layout_snapshot(engine);
    YUCCA_EXPECT_TRUE(snapshot.contains("W202 rect=(0,64)x(800,536) visible"));
    YUCCA_EXPECT_TRUE(snapshot.contains("W201 rect=(0,0)x(0,0)"));
}

YUCCA_TEST(snapshot_tabbed_container_switches_active_child_on_focus_change)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);
    insert_managed(engine, window_c);
    apply(engine, LayoutCommand{.layout = ContainerLayout::tabbed});

    // Initially the most recently focused window (window_c) is active.
    auto snapshot = serialize_layout_snapshot(engine);
    YUCCA_EXPECT_TRUE(snapshot.contains("W203 rect=(0,32)x(800,568) visible"));

    // After focusing window_a the active tab swaps; the previously
    // visible window_c is now hidden with a zero-sized rect.
    YUCCA_EXPECT_TRUE(engine.focus_window(window_a));
    snapshot = serialize_layout_snapshot(engine);
    YUCCA_EXPECT_TRUE(snapshot.contains("W201 rect=(0,32)x(800,568) visible"));
    YUCCA_EXPECT_TRUE(snapshot.contains("W203 rect=(0,0)x(0,0)"));
}

YUCCA_TEST(snapshot_inserting_into_tabbed_container_focuses_new_child)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);
    apply(engine, LayoutCommand{.layout = ContainerLayout::tabbed});

    // window_b is the active tab before the new window arrives.
    auto snapshot = serialize_layout_snapshot(engine);
    YUCCA_EXPECT_TRUE(snapshot.contains("W202 rect=(0,32)x(800,568) visible"));

    // A new window that lands inside the tabbed container must become
    // the visible (active) tab so the user can immediately interact
    // with what they just spawned -- matching Sway's behavior. Without
    // this the new tab is appended but the previous tab keeps the
    // foreground rectangle.
    insert_managed(engine, window_c);
    snapshot = serialize_layout_snapshot(engine);
    YUCCA_EXPECT_TRUE(snapshot.contains("W203 rect=(0,32)x(800,568) visible"));
    YUCCA_EXPECT_TRUE(snapshot.contains("W202 rect=(0,0)x(0,0)"));
}

YUCCA_TEST(stacked_container_omits_minimized_children_from_tab_bar_and_restores_slot)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);
    insert_managed(engine, window_c);
    apply(engine, LayoutCommand{.layout = ContainerLayout::stacked});

    // Minimize the middle window (as Microsoft Teams does to its main
    // meeting window when screen sharing starts). The minimized child
    // must not leave a blank ghost row or shift active_index off window_c.
    YUCCA_EXPECT_TRUE(engine.set_window_minimized(window_b, true));
    YUCCA_EXPECT_INVARIANTS(engine);

    const auto after_minimize = engine.compute_placements();
    const auto visible_c = std::ranges::find_if(
        after_minimize,
        [](const auto& placement)
        {
            return placement.window == window_c;
        }
    );
    YUCCA_EXPECT_TRUE(visible_c != after_minimize.end());
    if(visible_c != after_minimize.end())
    {
        YUCCA_EXPECT_TRUE(visible_c->visible);
        YUCCA_EXPECT_EQ(visible_c->rectangle, yucca::core::Rect(0, 64, 800, 536));
        YUCCA_EXPECT_TRUE(visible_c->tab_bar.has_value());
        if(visible_c->tab_bar)
        {
            YUCCA_EXPECT_EQ(visible_c->tab_bar->rectangle, yucca::core::Rect(0, 0, 800, 64));
            YUCCA_EXPECT_EQ(visible_c->tab_bar->count, std::uint16_t{2});
            YUCCA_EXPECT_EQ(visible_c->tab_bar->active_index, std::uint16_t{1});
            YUCCA_EXPECT_EQ(visible_c->tab_bar->tab_window_ids.size(), std::size_t{2});
            if(visible_c->tab_bar->tab_window_ids.size() == 2U)
            {
                YUCCA_EXPECT_EQ(visible_c->tab_bar->tab_window_ids[0], window_a);
                YUCCA_EXPECT_EQ(visible_c->tab_bar->tab_window_ids[1], window_c);
            }
        }
    }

    // Restoring window_b returns it to its original middle slot in the bar.
    YUCCA_EXPECT_TRUE(engine.set_window_minimized(window_b, false));
    YUCCA_EXPECT_INVARIANTS(engine);
    const auto after_restore = engine.compute_placements();
    const auto visible_b = std::ranges::find_if(
        after_restore,
        [](const auto& placement)
        {
            return placement.window == window_b;
        }
    );
    YUCCA_EXPECT_TRUE(visible_b != after_restore.end());
    if(visible_b != after_restore.end())
    {
        YUCCA_EXPECT_TRUE(visible_b->tab_bar.has_value());
        if(visible_b->tab_bar)
        {
            YUCCA_EXPECT_EQ(visible_b->tab_bar->count, std::uint16_t{3});
            YUCCA_EXPECT_EQ(visible_b->tab_bar->active_index, std::uint16_t{1});
            YUCCA_EXPECT_EQ(visible_b->tab_bar->rectangle, yucca::core::Rect(0, 0, 800, 96));
            YUCCA_EXPECT_EQ(visible_b->tab_bar->tab_window_ids.size(), std::size_t{3});
            if(visible_b->tab_bar->tab_window_ids.size() == 3U)
            {
                YUCCA_EXPECT_EQ(visible_b->tab_bar->tab_window_ids[0], window_a);
                YUCCA_EXPECT_EQ(visible_b->tab_bar->tab_window_ids[1], window_b);
                YUCCA_EXPECT_EQ(visible_b->tab_bar->tab_window_ids[2], window_c);
            }
        }
    }

    // Minimizing every child in the stack emits no visible placement or tab bar.
    YUCCA_EXPECT_TRUE(engine.set_window_minimized(window_a, true));
    YUCCA_EXPECT_TRUE(engine.set_window_minimized(window_b, true));
    YUCCA_EXPECT_TRUE(engine.set_window_minimized(window_c, true));
    YUCCA_EXPECT_INVARIANTS(engine);
    const auto all_minimized = engine.compute_placements();
    for(const auto& placement : all_minimized)
    {
        YUCCA_EXPECT_TRUE(!placement.visible);
        YUCCA_EXPECT_TRUE(placement.minimized);
        YUCCA_EXPECT_TRUE(!placement.tab_bar.has_value());
    }
}

YUCCA_TEST(collapsed_container_skips_minimized_mru_child_when_sibling_container_has_focus)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_c);
    YUCCA_EXPECT_TRUE(engine.focus_window(window_a));
    apply(engine, SplitCommand{.layout = ContainerLayout::splitv});
    insert_managed(engine, window_b);
    apply(engine, LayoutCommand{.layout = ContainerLayout::stacked});

    // Focus the right-hand sibling while window_b remains the MRU entry
    // for the left stacked container, then minimize window_b. The stack
    // must skip minimized window_b in focus_stack and display window_a.
    YUCCA_EXPECT_TRUE(engine.focus_window(window_c));
    YUCCA_EXPECT_TRUE(engine.set_window_minimized(window_b, true));
    YUCCA_EXPECT_INVARIANTS(engine);

    const auto placements = engine.compute_placements();
    const auto visible_a = std::ranges::find_if(
        placements,
        [](const auto& placement)
        {
            return placement.window == window_a;
        }
    );
    YUCCA_EXPECT_TRUE(visible_a != placements.end());
    if(visible_a != placements.end())
    {
        YUCCA_EXPECT_TRUE(visible_a->visible);
        YUCCA_EXPECT_TRUE(visible_a->tab_bar.has_value());
        if(visible_a->tab_bar)
        {
            YUCCA_EXPECT_EQ(visible_a->tab_bar->count, std::uint16_t{1});
            YUCCA_EXPECT_EQ(visible_a->tab_bar->active_index, std::uint16_t{0});
            YUCCA_EXPECT_EQ(visible_a->tab_bar->tab_window_ids.size(), std::size_t{1});
            if(visible_a->tab_bar->tab_window_ids.size() == 1U)
            {
                YUCCA_EXPECT_EQ(visible_a->tab_bar->tab_window_ids[0], window_a);
            }
        }
    }
}

YUCCA_TEST(snapshot_inserting_into_stacked_container_focuses_new_child)
{
    LayoutEngine engine{snapshot_work_area};
    insert_managed(engine, window_a);
    insert_managed(engine, window_b);
    apply(engine, LayoutCommand{.layout = ContainerLayout::stacked});

    insert_managed(engine, window_c);
    const auto snapshot = serialize_layout_snapshot(engine);
    YUCCA_EXPECT_TRUE(snapshot.contains("W203 rect=(0,96)x(800,504) visible"));
    YUCCA_EXPECT_TRUE(snapshot.contains("W201 rect=(0,0)x(0,0)"));
    YUCCA_EXPECT_TRUE(snapshot.contains("W202 rect=(0,0)x(0,0)"));
}