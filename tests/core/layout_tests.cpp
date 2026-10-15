#include "yucca/core/command.hpp"
#include "yucca/core/effect.hpp"
#include "yucca/core/error.hpp"
#include "yucca/core/layout.hpp"
#include "yucca/core/types.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "test_support.hpp"

using namespace yucca::core;

namespace
{

constexpr WindowId first_window{1};
constexpr WindowId second_window{2};
constexpr WindowId third_window{3};
constexpr WindowId fourth_window{4};
constexpr Rect work_area{0, 0, 1200, 800};

[[nodiscard]] Command parse_or_throw(std::string_view text)
{
    auto command = parse_command(text);
    if(!command)
    {
        throw yucca::tests::AssertionFailure{command.error().message};
    }
    return *std::move(command);
}

[[nodiscard]] const Placement* find_placement(
    std::span<const Placement> placements,
    WindowId window
)
{
    const auto found = std::ranges::find_if(
        placements,
        [window](const Placement& placement)
        {
            return placement.window == window;
        }
    );
    return found == placements.end() ? nullptr : &*found;
}

} // namespace

YUCCA_TEST(layout_engine_inserts_windows_and_splits_horizontally)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_EQ(engine.active_workspace(), std::string_view{"1"});
    YUCCA_EXPECT_EQ(engine.workspaces().size(), 1U);
    YUCCA_EXPECT_TRUE(work_area.is_valid());
    YUCCA_EXPECT_EQ(work_area.right(), 1200);
    YUCCA_EXPECT_EQ(work_area.bottom(), 800);
    YUCCA_EXPECT_TRUE(static_cast<bool>(first_window));
    YUCCA_EXPECT_TRUE(static_cast<bool>(MonitorId{1}));
    YUCCA_EXPECT_EQ(MonitorId{1}.value(), 1U);

    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());

    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 2U);
    YUCCA_EXPECT_EQ(placements[0].rectangle.width(), 600);
    YUCCA_EXPECT_EQ(placements[1].rectangle.x(), 600);
    YUCCA_EXPECT_TRUE(!placements[0].focused);
    YUCCA_EXPECT_TRUE(placements[1].focused);
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{second_window});

    const auto duplicate = engine.insert_window(second_window);
    YUCCA_EXPECT_TRUE(!duplicate.has_value());
    YUCCA_EXPECT_EQ(duplicate.error().code, ErrorCode::duplicate_window);
}

YUCCA_TEST(layout_engine_applies_vertical_split_and_resize_as_layout_effect)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());

    auto split_effects = engine.apply_command(parse_or_throw("layout splitv"));
    YUCCA_EXPECT_TRUE(split_effects.has_value());
    YUCCA_EXPECT_TRUE(std::holds_alternative<ApplyLayoutEffect>((*split_effects)[0]));

    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements[0].rectangle.height(), 400);
    YUCCA_EXPECT_EQ(placements[1].rectangle.y(), 400);

    auto resize_effects = engine.apply_command(parse_or_throw("resize grow width 10 px"));
    YUCCA_EXPECT_TRUE(resize_effects.has_value());
    YUCCA_EXPECT_TRUE(std::holds_alternative<ApplyLayoutEffect>((*resize_effects)[0]));

    auto layout_effects = engine.apply_command(parse_or_throw("layout splitv"));
    YUCCA_EXPECT_TRUE(layout_effects.has_value());
    YUCCA_EXPECT_TRUE(std::holds_alternative<ApplyLayoutEffect>((*layout_effects)[0]));
}

YUCCA_TEST(layout_engine_resizes_horizontal_siblings_like_i3)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));

    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("resize grow width 50 px")).has_value());
    auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements[0].rectangle, (Rect{0, 0, 650, 800}));
    YUCCA_EXPECT_EQ(placements[1].rectangle, (Rect{650, 0, 550, 800}));

    YUCCA_EXPECT_TRUE(
        engine.apply_command(parse_or_throw("resize shrink width 100 px")).has_value()
    );
    placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements[0].rectangle, (Rect{0, 0, 550, 800}));
    YUCCA_EXPECT_EQ(placements[1].rectangle, (Rect{550, 0, 650, 800}));
}

YUCCA_TEST(layout_engine_resizes_vertical_siblings_like_i3)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("layout splitv")).has_value());

    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("resize grow height 50 px")).has_value());
    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements[0].rectangle, (Rect{0, 0, 1200, 350}));
    YUCCA_EXPECT_EQ(placements[1].rectangle, (Rect{0, 350, 1200, 450}));
}

YUCCA_TEST(layout_engine_resizes_nearest_matching_ancestor_like_i3)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());

    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("split v")).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));

    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("resize set width 800 px")).has_value());
    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements[0].window, first_window);
    YUCCA_EXPECT_EQ(placements[0].rectangle, (Rect{0, 0, 800, 400}));
    YUCCA_EXPECT_EQ(placements[1].window, third_window);
    YUCCA_EXPECT_EQ(placements[1].rectangle, (Rect{0, 400, 800, 400}));
    YUCCA_EXPECT_EQ(placements[2].window, second_window);
    YUCCA_EXPECT_EQ(placements[2].rectangle, (Rect{800, 0, 400, 800}));
}

YUCCA_TEST(layout_engine_resizes_with_percentage_points_and_gaps)
{
    LayoutEngine engine{work_area};
    engine.set_options(LayoutOptions{.inner_gap = 10});
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));

    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("resize grow width 10 ppt")).has_value());
    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements[0].rectangle, (Rect{0, 0, 714, 800}));
    YUCCA_EXPECT_EQ(placements[1].rectangle, (Rect{724, 0, 476, 800}));
}

YUCCA_TEST(layout_engine_clamps_resize_to_keep_adjacent_tile_visible)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));

    YUCCA_EXPECT_TRUE(
        engine.apply_command(parse_or_throw("resize grow width 100000 px")).has_value()
    );
    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements[0].rectangle, (Rect{0, 0, 1199, 800}));
    YUCCA_EXPECT_EQ(placements[1].rectangle, (Rect{1199, 0, 1, 800}));
}

YUCCA_TEST(layout_engine_splits_only_the_focused_container_like_i3)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());

    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("split v")).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());

    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("split h")).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());

    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 3U);
    YUCCA_EXPECT_EQ(placements[0].window, first_window);
    YUCCA_EXPECT_EQ(placements[0].rectangle, (Rect{0, 0, 1200, 400}));
    YUCCA_EXPECT_EQ(placements[1].window, second_window);
    YUCCA_EXPECT_EQ(placements[1].rectangle, (Rect{0, 400, 600, 400}));
    YUCCA_EXPECT_EQ(placements[2].window, third_window);
    YUCCA_EXPECT_EQ(placements[2].rectangle, (Rect{600, 400, 600, 400}));
    YUCCA_EXPECT_TRUE(placements[2].focused);
}

YUCCA_TEST(layout_engine_moves_focused_container_through_tree_like_i3)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());

    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("split v")).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(second_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("move left")).has_value());

    auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 2U);
    YUCCA_EXPECT_EQ(placements[0].window, first_window);
    YUCCA_EXPECT_EQ(placements[0].rectangle, (Rect{0, 0, 1200, 400}));
    YUCCA_EXPECT_EQ(placements[1].window, second_window);
    YUCCA_EXPECT_EQ(placements[1].rectangle, (Rect{0, 400, 1200, 400}));
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{second_window});

    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(third_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("move right")).has_value());
    placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 3U);
    YUCCA_EXPECT_EQ(placements.back().window, third_window);
    YUCCA_EXPECT_EQ(placements.back().rectangle.x(), 600);
}

YUCCA_TEST(layout_engine_moves_nested_container_out_beside_sibling)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());

    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("split v")).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(fourth_window).has_value());

    YUCCA_EXPECT_TRUE(engine.focus_window(third_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("move right")).has_value());
    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 4U);
    YUCCA_EXPECT_EQ(placements[0].window, first_window);
    YUCCA_EXPECT_EQ(placements[0].rectangle, (Rect{0, 0, 400, 400}));
    YUCCA_EXPECT_EQ(placements[1].window, fourth_window);
    YUCCA_EXPECT_EQ(placements[1].rectangle, (Rect{0, 400, 400, 400}));
    YUCCA_EXPECT_EQ(placements[2].window, third_window);
    YUCCA_EXPECT_EQ(placements[2].rectangle, (Rect{400, 0, 400, 800}));
    YUCCA_EXPECT_EQ(placements[3].window, second_window);
    YUCCA_EXPECT_EQ(placements[3].rectangle, (Rect{800, 0, 400, 800}));
    YUCCA_EXPECT_TRUE(placements[2].focused);
}

YUCCA_TEST(layout_engine_moves_nested_window_left_beside_its_container)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(second_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("split v")).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());

    YUCCA_EXPECT_TRUE(engine.focus_window(second_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("move left")).has_value());

    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 3U);
    YUCCA_EXPECT_EQ(placements[0].window, first_window);
    YUCCA_EXPECT_EQ(placements[1].window, second_window);
    YUCCA_EXPECT_EQ(placements[2].window, third_window);
    YUCCA_EXPECT_EQ(placements[1].rectangle.x(), 400);
    YUCCA_EXPECT_TRUE(placements[1].focused);
}

YUCCA_TEST(layout_engine_moves_nested_window_left_one_step_at_a_time)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(second_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("split v")).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());

    YUCCA_EXPECT_TRUE(engine.focus_window(second_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("move left")).has_value());
    auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 3U);
    YUCCA_EXPECT_EQ(placements[0].window, first_window);
    YUCCA_EXPECT_EQ(placements[1].window, second_window);
    YUCCA_EXPECT_EQ(placements[2].window, third_window);
    YUCCA_EXPECT_EQ(placements[1].rectangle.x(), 400);
    YUCCA_EXPECT_TRUE(placements[1].focused);

    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("move left")).has_value());
    placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 3U);
    YUCCA_EXPECT_EQ(placements[0].window, second_window);
    YUCCA_EXPECT_EQ(placements[1].window, first_window);
    YUCCA_EXPECT_EQ(placements[2].window, third_window);
    YUCCA_EXPECT_EQ(placements[0].rectangle.x(), 0);
    YUCCA_EXPECT_TRUE(placements[0].focused);
}

YUCCA_TEST(layout_engine_moves_dropped_window_relative_to_target_tile)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());

    YUCCA_EXPECT_TRUE(engine.move_window_relative_to(third_window, first_window, Direction::up));
    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 3U);
    YUCCA_EXPECT_EQ(placements[0].window, third_window);
    YUCCA_EXPECT_EQ(placements[0].rectangle, (Rect{0, 0, 600, 400}));
    YUCCA_EXPECT_EQ(placements[1].window, first_window);
    YUCCA_EXPECT_EQ(placements[1].rectangle, (Rect{0, 400, 600, 400}));
    YUCCA_EXPECT_EQ(placements[2].window, second_window);
    YUCCA_EXPECT_EQ(placements[2].rectangle, (Rect{600, 0, 600, 800}));
    YUCCA_EXPECT_TRUE(placements[0].focused);
}

YUCCA_TEST(layout_engine_focuses_by_i3_tree_directions)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("split v")).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(second_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("split v")).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(fourth_window).has_value());

    YUCCA_EXPECT_TRUE(engine.focus_window(third_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("focus up")).has_value());
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{first_window});
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("focus down")).has_value());
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{third_window});
    // Geometry-aware descent: from third_window (bottom-left), focus
    // right descends into the right vertical column at the row aligned
    // with third_window's vertical center — that's fourth_window
    // (bottom-right), not second_window (top-right).
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("focus right")).has_value());
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{fourth_window});
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("focus right")).has_value());
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{fourth_window});
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("focus left")).has_value());
    // Symmetric: from fourth_window (bottom-right), focus left lands on
    // the bottom-left neighbor (third_window), not the top-left
    // (first_window).
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{third_window});
}

YUCCA_TEST(layout_engine_focus_parent_and_child_use_container_scope)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("split v")).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(second_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("split v")).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(fourth_window).has_value());

    YUCCA_EXPECT_TRUE(engine.focus_window(third_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("focus parent")).has_value());
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{third_window});
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("focus up")).has_value());
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{third_window});
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("focus child")).has_value());
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("focus up")).has_value());
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{first_window});
}

YUCCA_TEST(layout_engine_inserts_into_focused_parent_container)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("split v")).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());

    YUCCA_EXPECT_TRUE(engine.focus_window(third_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("focus parent")).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(fourth_window).has_value());

    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 4U);
    YUCCA_EXPECT_EQ(placements[0].window, first_window);
    YUCCA_EXPECT_EQ(placements[1].window, third_window);
    YUCCA_EXPECT_EQ(placements[2].window, fourth_window);
    YUCCA_EXPECT_EQ(placements[3].window, second_window);
    YUCCA_EXPECT_EQ(placements[0].rectangle.x(), 0);
    YUCCA_EXPECT_EQ(placements[2].rectangle.x(), 0);
    YUCCA_EXPECT_EQ(placements[3].rectangle.x(), 600);
}

YUCCA_TEST(layout_engine_focus_scope_survives_tree_normalization)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("split v")).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());

    YUCCA_EXPECT_TRUE(engine.focus_window(third_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("focus parent")).has_value());
    engine.remove_window(first_window);
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("focus child")).has_value());
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{third_window});
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("focus right")).has_value());
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{second_window});
}

YUCCA_TEST(layout_engine_rejects_invalid_mouse_drop_moves)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());

    YUCCA_EXPECT_TRUE(
        !engine.move_window_relative_to(first_window, first_window, Direction::right)
    );
    YUCCA_EXPECT_TRUE(
        !engine.move_window_relative_to(WindowId{99}, first_window, Direction::right)
    );

    YUCCA_EXPECT_TRUE(engine.focus_window(second_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("floating enable")).has_value());
    YUCCA_EXPECT_TRUE(
        !engine.move_window_relative_to(second_window, first_window, Direction::right)
    );
    YUCCA_EXPECT_TRUE(
        !engine.move_window_relative_to(first_window, second_window, Direction::right)
    );

    YUCCA_EXPECT_TRUE(engine.focus_window(second_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("floating disable")).has_value());
    YUCCA_EXPECT_TRUE(engine.set_window_minimized(second_window, true));
    YUCCA_EXPECT_TRUE(
        !engine.move_window_relative_to(second_window, first_window, Direction::right)
    );
}

YUCCA_TEST(layout_engine_preserves_split_context_while_window_is_minimized)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("split v")).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());

    YUCCA_EXPECT_TRUE(engine.set_window_minimized(third_window, true));
    auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 3U);
    YUCCA_EXPECT_EQ(placements[0].window, first_window);
    YUCCA_EXPECT_EQ(placements[0].rectangle, (Rect{0, 0, 600, 800}));
    YUCCA_EXPECT_EQ(placements[1].window, second_window);
    YUCCA_EXPECT_EQ(placements[1].rectangle, (Rect{600, 0, 600, 800}));
    YUCCA_EXPECT_TRUE(!placements[2].visible);
    YUCCA_EXPECT_TRUE(placements[2].minimized);

    YUCCA_EXPECT_TRUE(engine.set_window_minimized(third_window, false));
    placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 3U);
    YUCCA_EXPECT_EQ(placements[0].window, first_window);
    YUCCA_EXPECT_EQ(placements[0].rectangle, (Rect{0, 0, 600, 400}));
    YUCCA_EXPECT_EQ(placements[1].window, third_window);
    YUCCA_EXPECT_EQ(placements[1].rectangle, (Rect{0, 400, 600, 400}));
    YUCCA_EXPECT_EQ(placements[2].window, second_window);
    YUCCA_EXPECT_EQ(placements[2].rectangle, (Rect{600, 0, 600, 800}));
    YUCCA_EXPECT_TRUE(placements[1].focused);
}

YUCCA_TEST(layout_engine_clears_fullscreen_when_focus_moves_away)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));
    YUCCA_EXPECT_TRUE(engine.set_window_fullscreen(first_window, FullscreenMode::workspace));

    auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 2U);
    const auto* first = find_placement(placements, first_window);
    const auto* second = find_placement(placements, second_window);
    YUCCA_EXPECT_TRUE(first != nullptr);
    YUCCA_EXPECT_TRUE(second != nullptr);
    YUCCA_EXPECT_TRUE(first->visible);
    YUCCA_EXPECT_EQ(first->rectangle, work_area);
    YUCCA_EXPECT_TRUE(!second->visible);

    YUCCA_EXPECT_TRUE(engine.focus_window(second_window));
    placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 2U);
    first = find_placement(placements, first_window);
    second = find_placement(placements, second_window);
    YUCCA_EXPECT_TRUE(first != nullptr);
    YUCCA_EXPECT_TRUE(second != nullptr);
    YUCCA_EXPECT_TRUE(first->visible);
    YUCCA_EXPECT_TRUE(second->visible);
    YUCCA_EXPECT_EQ(first->rectangle, (Rect{0, 0, 600, 800}));
    YUCCA_EXPECT_EQ(second->rectangle, (Rect{600, 0, 600, 800}));

    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));
    placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 2U);
    first = find_placement(placements, first_window);
    second = find_placement(placements, second_window);
    YUCCA_EXPECT_TRUE(first != nullptr);
    YUCCA_EXPECT_TRUE(second != nullptr);
    YUCCA_EXPECT_TRUE(first->visible);
    YUCCA_EXPECT_TRUE(second->visible);
    YUCCA_EXPECT_EQ(first->rectangle, (Rect{0, 0, 600, 800}));
    YUCCA_EXPECT_EQ(second->rectangle, (Rect{600, 0, 600, 800}));
}

YUCCA_TEST(layout_engine_clears_fullscreen_when_new_window_takes_focus)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.set_window_fullscreen(first_window, FullscreenMode::workspace));

    auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 1U);
    const auto* first = find_placement(placements, first_window);
    YUCCA_EXPECT_TRUE(first != nullptr);
    YUCCA_EXPECT_TRUE(first->visible);
    YUCCA_EXPECT_EQ(first->rectangle, work_area);

    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    placements = engine.compute_placements();
    const auto* second = find_placement(placements, second_window);
    first = find_placement(placements, first_window);
    YUCCA_EXPECT_TRUE(first != nullptr);
    YUCCA_EXPECT_TRUE(second != nullptr);
    YUCCA_EXPECT_TRUE(first->visible);
    YUCCA_EXPECT_TRUE(second->visible);
    YUCCA_EXPECT_TRUE(second->focused);

    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));
    placements = engine.compute_placements();
    first = find_placement(placements, first_window);
    second = find_placement(placements, second_window);
    YUCCA_EXPECT_TRUE(first != nullptr);
    YUCCA_EXPECT_TRUE(second != nullptr);
    YUCCA_EXPECT_TRUE(first->visible);
    YUCCA_EXPECT_TRUE(second->visible);
    YUCCA_EXPECT_EQ(first->rectangle, (Rect{0, 0, 600, 800}));
    YUCCA_EXPECT_EQ(second->rectangle, (Rect{600, 0, 600, 800}));
}

YUCCA_TEST(layout_engine_clears_stale_fullscreen_after_minimize_then_refocus)
{
    // Regression: minimizing a fullscreen window clears `focused_window`
    // while its workspace-fullscreen tracker still points at it. Focusing
    // a different window must still exit that stale fullscreen, otherwise
    // restoring the original window re-fullscreens it unexpectedly.
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));
    YUCCA_EXPECT_TRUE(engine.set_window_fullscreen(first_window, FullscreenMode::workspace));

    YUCCA_EXPECT_TRUE(engine.set_window_minimized(first_window, true));
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.set_window_minimized(first_window, false));

    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 2U);
    const auto* first = find_placement(placements, first_window);
    const auto* second = find_placement(placements, second_window);
    YUCCA_EXPECT_TRUE(first != nullptr);
    YUCCA_EXPECT_TRUE(second != nullptr);
    YUCCA_EXPECT_TRUE(first->visible);
    YUCCA_EXPECT_TRUE(second->visible);
    YUCCA_EXPECT_TRUE(!first->fullscreen);
    YUCCA_EXPECT_TRUE(!second->fullscreen);
    YUCCA_EXPECT_EQ(first->rectangle, (Rect{0, 0, 600, 800}));
    YUCCA_EXPECT_EQ(second->rectangle, (Rect{600, 0, 600, 800}));
}

YUCCA_TEST(layout_engine_demotes_floating_window_when_made_fullscreen)
{
    // Regression: `set_window_fullscreen` on a floating window must demote
    // it to tiled (mirroring the `fullscreen` command path). A
    // floating+fullscreen window is an invalid state, and exiting
    // fullscreen would otherwise leave no tiled node to return to.
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window, true).has_value());
    YUCCA_EXPECT_TRUE(engine.set_window_fullscreen(first_window, FullscreenMode::workspace));

    auto placements = engine.compute_placements();
    const auto* first = find_placement(placements, first_window);
    YUCCA_EXPECT_TRUE(first != nullptr);
    YUCCA_EXPECT_TRUE(first->fullscreen);
    YUCCA_EXPECT_EQ(first->rectangle, work_area);

    // After exiting fullscreen the window must be tiled: a second window
    // splits the work area with it, rather than the floating window
    // overlapping a single full-area tile.
    YUCCA_EXPECT_TRUE(engine.set_window_fullscreen(first_window, FullscreenMode::none));
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    placements = engine.compute_placements();
    first = find_placement(placements, first_window);
    const auto* second = find_placement(placements, second_window);
    YUCCA_EXPECT_TRUE(first != nullptr);
    YUCCA_EXPECT_TRUE(second != nullptr);
    YUCCA_EXPECT_TRUE(!first->fullscreen);
    YUCCA_EXPECT_EQ(first->rectangle, (Rect{0, 0, 600, 800}));
    YUCCA_EXPECT_EQ(second->rectangle, (Rect{600, 0, 600, 800}));
}

YUCCA_TEST(layout_engine_handles_directional_commands_without_visible_focus)
{
    LayoutEngine empty{work_area};
    YUCCA_EXPECT_TRUE(!empty.apply_command(parse_or_throw("focus left")).has_value());

    LayoutEngine single{work_area};
    YUCCA_EXPECT_TRUE(single.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(single.apply_command(parse_or_throw("split h")).has_value());
    YUCCA_EXPECT_TRUE(single.apply_command(parse_or_throw("resize grow width 10 px")).has_value());
    YUCCA_EXPECT_TRUE(single.apply_command(parse_or_throw("split v")).has_value());
    YUCCA_EXPECT_TRUE(single.apply_command(parse_or_throw("layout splitv")).has_value());

    LayoutEngine floating{work_area};
    YUCCA_EXPECT_TRUE(floating.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(floating.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(floating.focus_window(second_window));
    YUCCA_EXPECT_TRUE(floating.apply_command(parse_or_throw("floating enable")).has_value());
    YUCCA_EXPECT_TRUE(floating.apply_command(parse_or_throw("move right")).has_value());
    YUCCA_EXPECT_TRUE(floating.apply_command(parse_or_throw("layout splitv")).has_value());
}

YUCCA_TEST(layout_engine_restores_tiles_without_a_focused_anchor)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());

    YUCCA_EXPECT_TRUE(engine.set_window_minimized(second_window, true));
    YUCCA_EXPECT_TRUE(engine.set_window_minimized(first_window, true));
    YUCCA_EXPECT_TRUE(!engine.focused_window().has_value());

    YUCCA_EXPECT_TRUE(engine.set_window_minimized(first_window, false));
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{first_window});
    YUCCA_EXPECT_TRUE(engine.set_window_minimized(second_window, false));

    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 2U);
    YUCCA_EXPECT_EQ(placements[0].window, first_window);
    YUCCA_EXPECT_EQ(placements[1].window, second_window);
    YUCCA_EXPECT_TRUE(placements[1].focused);
}

YUCCA_TEST(layout_engine_appends_tiles_when_focus_is_floating)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());

    YUCCA_EXPECT_TRUE(engine.focus_window(second_window));
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("floating enable")).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(fourth_window).has_value());

    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 4U);
    YUCCA_EXPECT_EQ(placements[0].window, first_window);
    YUCCA_EXPECT_EQ(placements[1].window, third_window);
    YUCCA_EXPECT_EQ(placements[2].window, fourth_window);
    YUCCA_EXPECT_EQ(placements[3].window, second_window);
    YUCCA_EXPECT_TRUE(placements[2].focused);
}

YUCCA_TEST(layout_engine_moves_root_and_into_nested_siblings)
{
    {
        LayoutEngine engine{work_area};
        YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
        YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
        YUCCA_EXPECT_TRUE(engine.focus_window(first_window));
        YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("move left")).has_value());

        const auto placements = engine.compute_placements();
        YUCCA_EXPECT_EQ(placements.front().window, first_window);
        YUCCA_EXPECT_TRUE(placements.front().focused);
    }

    LayoutEngine nested{work_area};
    YUCCA_EXPECT_TRUE(nested.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(nested.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(nested.focus_window(second_window));
    YUCCA_EXPECT_TRUE(nested.apply_command(parse_or_throw("split v")).has_value());
    YUCCA_EXPECT_TRUE(nested.insert_window(third_window).has_value());

    YUCCA_EXPECT_TRUE(nested.focus_window(first_window));
    YUCCA_EXPECT_TRUE(nested.apply_command(parse_or_throw("move right")).has_value());
    const auto placements = nested.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 3U);
    YUCCA_EXPECT_EQ(placements[0].window, first_window);
    YUCCA_EXPECT_EQ(placements[1].window, second_window);
    YUCCA_EXPECT_EQ(placements[2].window, third_window);
}

YUCCA_TEST(layout_engine_noops_layout_commands_when_focus_cannot_tile)
{
    LayoutEngine empty{work_area};
    YUCCA_EXPECT_TRUE(empty.apply_command(parse_or_throw("split v")).has_value());
    YUCCA_EXPECT_TRUE(empty.apply_command(parse_or_throw("layout splith")).has_value());
    YUCCA_EXPECT_TRUE(empty
                          .apply_command(
                              Command{ResizeCommand{
                                  .action = ResizeAction::grow,
                                  .dimension = ResizeDimension::width,
                                  .unit = ResizeUnit::pixels,
                                  .amount = 10,
                              }}
                          )
                          .has_value());

    LayoutEngine floating{work_area};
    YUCCA_EXPECT_TRUE(floating.insert_window(first_window, true).has_value());
    YUCCA_EXPECT_TRUE(floating
                          .apply_command(
                              Command{ResizeCommand{
                                  .action = ResizeAction::grow,
                                  .dimension = ResizeDimension::width,
                                  .unit = ResizeUnit::pixels,
                                  .amount = 10,
                              }}
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(floating.compute_placements().front().rectangle, (Rect{300, 200, 600, 400}));
}

YUCCA_TEST(layout_engine_resize_noops_when_no_matching_or_available_extent)
{
    LayoutEngine horizontal{work_area};
    YUCCA_EXPECT_TRUE(horizontal.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(horizontal.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(horizontal
                          .apply_command(
                              Command{ResizeCommand{
                                  .action = ResizeAction::grow,
                                  .dimension = ResizeDimension::height,
                                  .unit = ResizeUnit::pixels,
                                  .amount = 10,
                              }}
                          )
                          .has_value());
    auto placements = horizontal.compute_placements();
    YUCCA_EXPECT_EQ(placements[0].rectangle, (Rect{0, 0, 600, 800}));
    YUCCA_EXPECT_EQ(placements[1].rectangle, (Rect{600, 0, 600, 800}));

    LayoutEngine tiny{Rect{0, 0, 2, 1}};
    tiny.set_options(LayoutOptions{.inner_gap = 10});
    YUCCA_EXPECT_TRUE(tiny.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(tiny.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(tiny.apply_command(
                              Command{ResizeCommand{
                                  .action = ResizeAction::grow,
                                  .dimension = ResizeDimension::width,
                                  .unit = ResizeUnit::percentage_points,
                                  .amount = 10,
                              }}
    ).has_value());

    LayoutEngine percentage{Rect{0, 0, 50, 50}};
    YUCCA_EXPECT_TRUE(percentage.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(percentage.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(percentage
                          .apply_command(
                              Command{ResizeCommand{
                                  .action = ResizeAction::grow,
                                  .dimension = ResizeDimension::width,
                                  .unit = ResizeUnit::percentage_points,
                                  .amount = 1,
                              }}
                          )
                          .has_value());
    placements = percentage.compute_placements();
    YUCCA_EXPECT_EQ(placements[1].rectangle.width(), 26);

    LayoutEngine nested{work_area};
    YUCCA_EXPECT_TRUE(nested.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(nested.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(nested.focus_window(first_window));
    YUCCA_EXPECT_TRUE(nested.apply_command(parse_or_throw("split v")).has_value());
    YUCCA_EXPECT_TRUE(nested.insert_window(third_window).has_value());
    YUCCA_EXPECT_TRUE(nested.focus_window(first_window));
    YUCCA_EXPECT_TRUE(nested
                          .apply_command(
                              Command{ResizeCommand{
                                  .action = ResizeAction::grow,
                                  .dimension = ResizeDimension::height,
                                  .unit = ResizeUnit::pixels,
                                  .amount = 10,
                              }}
                          )
                          .has_value());
    placements = nested.compute_placements();
    YUCCA_EXPECT_EQ(placements[0].rectangle.height(), 410);

    LayoutEngine zero_delta{work_area};
    YUCCA_EXPECT_TRUE(zero_delta.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(zero_delta.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(zero_delta
                          .apply_command(
                              Command{ResizeCommand{
                                  .action = ResizeAction::grow,
                                  .dimension = ResizeDimension::width,
                                  .unit = ResizeUnit::pixels,
                                  .amount = 0,
                              }}
                          )
                          .has_value());
    placements = zero_delta.compute_placements();
    YUCCA_EXPECT_EQ(placements[0].rectangle, (Rect{0, 0, 600, 800}));
    YUCCA_EXPECT_EQ(placements[1].rectangle, (Rect{600, 0, 600, 800}));
}

YUCCA_TEST(layout_engine_resizes_window_from_native_rectangle)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));

    YUCCA_EXPECT_TRUE(
        engine.resize_window_to_rectangle(first_window, Rect{0, 0, 750, 800}, Rect{0, 0, 600, 800})
    );

    auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements[0].rectangle, (Rect{0, 0, 750, 800}));
    YUCCA_EXPECT_EQ(placements[1].rectangle, (Rect{750, 0, 450, 800}));

    YUCCA_EXPECT_TRUE(
        engine.resize_window_to_rectangle(first_window, Rect{0, 0, 750, 500}, Rect{0, 0, 750, 800})
    );
    placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements[0].rectangle, (Rect{0, 0, 750, 800}));
    YUCCA_EXPECT_TRUE(
        !engine.resize_window_to_rectangle(first_window, Rect{0, 0, 0, 500}, Rect{0, 0, 750, 500})
    );
    YUCCA_EXPECT_TRUE(
        !engine.resize_window_to_rectangle(WindowId{99}, Rect{0, 0, 750, 500}, Rect{0, 0, 750, 500})
    );
}

YUCCA_TEST(layout_engine_covers_workspace_and_state_edge_paths)
{
    LayoutEngine engine{work_area};
    const std::vector<std::string> no_workspaces;
    engine.configure_workspaces(no_workspaces);
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("workspace named")).has_value());
    YUCCA_EXPECT_EQ(engine.active_workspace(), std::string_view{"named"});
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("workspace 1abc")).has_value());
    YUCCA_EXPECT_EQ(engine.active_workspace(), std::string_view{"1abc"});

    YUCCA_EXPECT_TRUE(!engine.focus_window(WindowId{99}));
    YUCCA_EXPECT_TRUE(!engine.set_window_minimized(WindowId{99}, true));
    YUCCA_EXPECT_TRUE(!engine.set_window_fullscreen(WindowId{99}, FullscreenMode::workspace));

    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(
        engine.apply_command(parse_or_throw("move container to workspace 2")).has_value()
    );
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("workspace 1abc")).has_value());
    YUCCA_EXPECT_TRUE(engine.set_window_fullscreen(second_window, FullscreenMode::workspace));
    YUCCA_EXPECT_EQ(engine.active_workspace(), std::string_view{"2"});

    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("floating enable")).has_value());
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("fullscreen enable")).has_value());
    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_TRUE(placements.front().visible);
    YUCCA_EXPECT_EQ(placements.front().rectangle, work_area);

    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("fullscreen disable")).has_value());
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("floating enable")).has_value());
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("floating disable")).has_value());
}

YUCCA_TEST(layout_engine_treats_numbered_workspace_names_as_same_workspace)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());

    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("workspace 1:Main")).has_value());

    YUCCA_EXPECT_EQ(engine.active_workspace(), std::string_view{"1:Main"});
    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 1U);
    YUCCA_EXPECT_EQ(placements.front().window, first_window);
    YUCCA_EXPECT_TRUE(placements.front().visible);
}

YUCCA_TEST(layout_engine_configures_initial_workspaces_from_names)
{
    LayoutEngine engine{work_area};
    const std::vector<std::string> names{"1:Main", "2:Internet", "3:Code"};
    engine.configure_workspaces(names, std::string_view{"1:Main"});

    YUCCA_EXPECT_EQ(engine.active_workspace(), std::string_view{"1:Main"});
    YUCCA_EXPECT_EQ(engine.workspaces().size(), 3U);
    YUCCA_EXPECT_EQ(engine.workspaces()[0].name, std::string_view{"1:Main"});
    YUCCA_EXPECT_EQ(engine.workspaces()[1].name, std::string_view{"2:Internet"});
    YUCCA_EXPECT_EQ(engine.workspaces()[2].name, std::string_view{"3:Code"});

    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("workspace 2:Internet")).has_value());
    const std::vector<std::string> reloaded_names{"1:Main", "2:Internet"};
    engine.configure_workspaces(reloaded_names);
    YUCCA_EXPECT_EQ(engine.active_workspace(), std::string_view{"2:Internet"});
}

YUCCA_TEST(layout_engine_applies_gap_options_to_tiled_placements)
{
    LayoutEngine engine{work_area};
    engine.set_options(LayoutOptions{.inner_gap = 20, .outer_gap = 10, .border_width = 2});
    YUCCA_EXPECT_EQ(engine.options().border_width, 2);
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());

    auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 2U);
    const Rect first_horizontal{10, 10, 580, 780};
    const Rect second_horizontal{610, 10, 580, 780};
    YUCCA_EXPECT_EQ(placements.front().rectangle, first_horizontal);
    YUCCA_EXPECT_EQ(placements.back().rectangle, second_horizontal);

    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("layout splitv")).has_value());
    placements = engine.compute_placements();
    const Rect first_vertical{10, 10, 1180, 380};
    const Rect second_vertical{10, 410, 1180, 380};
    YUCCA_EXPECT_EQ(placements.front().rectangle, first_vertical);
    YUCCA_EXPECT_EQ(placements.back().rectangle, second_vertical);
}

YUCCA_TEST(layout_engine_clamps_extreme_geometry_without_overflow)
{
    constexpr Rect extreme{
        std::numeric_limits<int>::max(),
        std::numeric_limits<int>::max(),
        std::numeric_limits<int>::max(),
        std::numeric_limits<int>::max(),
    };
    YUCCA_EXPECT_EQ(extreme.right(), std::numeric_limits<int>::max());
    YUCCA_EXPECT_EQ(extreme.bottom(), std::numeric_limits<int>::max());
    constexpr Rect negative_extreme{
        std::numeric_limits<int>::min(),
        std::numeric_limits<int>::min(),
        -1,
        -1,
    };
    YUCCA_EXPECT_EQ(negative_extreme.right(), std::numeric_limits<int>::min());
    YUCCA_EXPECT_EQ(negative_extreme.bottom(), std::numeric_limits<int>::min());

    LayoutEngine engine{extreme};
    engine.set_options(
        LayoutOptions{
            .inner_gap = std::numeric_limits<int>::max(),
            .outer_gap = std::numeric_limits<int>::max(),
            .border_width = 0,
        }
    );
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());

    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 3U);
    YUCCA_EXPECT_TRUE(placements.front().rectangle.width() >= 0);
    YUCCA_EXPECT_TRUE(placements.front().rectangle.height() >= 0);
    YUCCA_EXPECT_TRUE(placements.back().rectangle.width() >= 0);
    YUCCA_EXPECT_TRUE(placements.back().rectangle.height() >= 0);

    LayoutEngine zero_extent{Rect{0, 0, 0, 0}};
    YUCCA_EXPECT_TRUE(zero_extent.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(zero_extent.insert_window(second_window).has_value());
    const auto zero_placements = zero_extent.compute_placements();
    YUCCA_EXPECT_EQ(zero_placements.back().rectangle.x(), 0);
}

YUCCA_TEST(layout_engine_focuses_and_moves_windows_in_logical_order)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());

    auto focus_effects = engine.apply_command(parse_or_throw("focus prev"));
    YUCCA_EXPECT_TRUE(focus_effects.has_value());
    YUCCA_EXPECT_TRUE(std::holds_alternative<ApplyLayoutEffect>((*focus_effects)[0]));
    YUCCA_EXPECT_TRUE(std::holds_alternative<FocusWindowEffect>((*focus_effects)[1]));
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{second_window});

    auto move_effects = engine.apply_command(parse_or_throw("move left"));
    YUCCA_EXPECT_TRUE(move_effects.has_value());
    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements[0].window, second_window);

    auto focus_forward = engine.apply_command(parse_or_throw("focus right"));
    YUCCA_EXPECT_TRUE(focus_forward.has_value());
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{first_window});
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("focus right")).has_value());
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{third_window});
    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("focus right")).has_value());
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{third_window});

    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{first_window});

    auto move_forward = engine.apply_command(parse_or_throw("move right"));
    YUCCA_EXPECT_TRUE(move_forward.has_value());
    YUCCA_EXPECT_EQ(engine.compute_placements()[2].window, first_window);
}

YUCCA_TEST(layout_engine_switches_workspaces_and_moves_windows_between_them)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());

    auto move_effects = engine.apply_command(parse_or_throw("move container to workspace 2"));
    YUCCA_EXPECT_TRUE(move_effects.has_value());
    YUCCA_EXPECT_EQ(engine.active_workspace(), std::string_view{"2"});
    YUCCA_EXPECT_TRUE(std::holds_alternative<FocusWindowEffect>(move_effects->back()));
    auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 2U);
    YUCCA_EXPECT_EQ(placements.front().window, second_window);
    YUCCA_EXPECT_TRUE(placements.front().visible);
    YUCCA_EXPECT_EQ(placements.back().window, first_window);
    YUCCA_EXPECT_TRUE(!placements.back().visible);

    auto workspace_effects = engine.apply_command(parse_or_throw("workspace 2"));
    YUCCA_EXPECT_TRUE(workspace_effects.has_value());
    YUCCA_EXPECT_EQ(engine.active_workspace(), std::string_view{"2"});
    placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 2U);
    YUCCA_EXPECT_EQ(placements.front().window, second_window);
    YUCCA_EXPECT_TRUE(placements.front().visible);
    YUCCA_EXPECT_EQ(placements.back().window, first_window);
    YUCCA_EXPECT_TRUE(!placements.back().visible);

    auto back_effects = engine.apply_command(parse_or_throw("workspace back_and_forth"));
    YUCCA_EXPECT_TRUE(back_effects.has_value());
    YUCCA_EXPECT_EQ(engine.active_workspace(), std::string_view{"1"});

    auto next_effects = engine.apply_command(parse_or_throw("workspace next"));
    YUCCA_EXPECT_TRUE(next_effects.has_value());
    YUCCA_EXPECT_EQ(engine.active_workspace(), std::string_view{"2"});

    auto previous_effects = engine.apply_command(parse_or_throw("workspace previous"));
    YUCCA_EXPECT_TRUE(previous_effects.has_value());
    YUCCA_EXPECT_EQ(engine.active_workspace(), std::string_view{"1"});

    auto same_workspace_effects = engine.apply_command(parse_or_throw("workspace 1"));
    YUCCA_EXPECT_TRUE(same_workspace_effects.has_value());
    YUCCA_EXPECT_EQ(engine.active_workspace(), std::string_view{"1"});

    auto empty_workspace_effects = engine.apply_command(
        Command{WorkspaceCommand{
            .selector = WorkspaceSelector::named,
            .name = {},
        }}
    );
    YUCCA_EXPECT_TRUE(empty_workspace_effects.has_value());
    YUCCA_EXPECT_EQ(engine.active_workspace(), std::string_view{"1"});
}

YUCCA_TEST(layout_engine_moves_window_to_workspace_without_changing_active)
{
    // `move_window_to_workspace` is the silent primitive the runtime uses
    // to roll back a focused `move_focused_to_workspace` when the
    // backend's Virtual Desktop relocation refused to follow. Unlike
    // `move_focused_to_workspace`, this operation must leave the active
    // workspace untouched -- the user has already physically switched
    // virtual desktops, and snapping back would compound the surprise.
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());
    YUCCA_EXPECT_TRUE(engine.focus_window(second_window));

    YUCCA_EXPECT_TRUE(engine.move_window_to_workspace(first_window, "5"));

    YUCCA_EXPECT_EQ(engine.active_workspace(), std::string_view{"1"});
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{second_window});

    const auto& workspaces = engine.workspaces();
    const auto source_iter = std::ranges::find_if(
        workspaces,
        [](const Workspace& ws)
        {
            return ws.name == "1";
        }
    );
    const auto destination_iter = std::ranges::find_if(
        workspaces,
        [](const Workspace& ws)
        {
            return ws.name == "5";
        }
    );
    YUCCA_EXPECT_TRUE(source_iter != workspaces.end());
    YUCCA_EXPECT_TRUE(destination_iter != workspaces.end());
    if(source_iter == workspaces.end() || destination_iter == workspaces.end())
    {
        return;
    }
    YUCCA_EXPECT_EQ(source_iter->windows.size(), std::size_t{2});
    YUCCA_EXPECT_TRUE(
        std::ranges::none_of(
            source_iter->windows,
            [](const ManagedWindow& window)
            {
                return window.id == first_window;
            }
        )
    );
    YUCCA_EXPECT_EQ(destination_iter->windows.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(destination_iter->windows.front().id, first_window);
    YUCCA_EXPECT_EQ(destination_iter->focused_window, std::optional{first_window});
}

YUCCA_TEST(layout_engine_move_window_to_workspace_rejects_no_op_and_unknown_inputs)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());

    YUCCA_EXPECT_TRUE(!engine.move_window_to_workspace(first_window, ""));
    YUCCA_EXPECT_TRUE(!engine.move_window_to_workspace(first_window, "1"));
    YUCCA_EXPECT_TRUE(!engine.move_window_to_workspace(WindowId{9999}, "2"));
    YUCCA_EXPECT_EQ(engine.active_workspace(), std::string_view{"1"});
}

YUCCA_TEST(layout_engine_move_window_to_workspace_restores_source_focus_to_mru)
{
    // When the moved window was the source workspace's focused window,
    // the primitive must restore focus there to the next entry in the
    // workspace's focus stack (MRU) rather than blindly to the last
    // surviving window. This matches Sway/i3's i3 behaviour for orphaned
    // focus and matches the `remove_window` recovery path.
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());

    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));
    YUCCA_EXPECT_TRUE(engine.focus_window(third_window));
    YUCCA_EXPECT_TRUE(engine.focus_window(second_window));

    YUCCA_EXPECT_TRUE(engine.move_window_to_workspace(second_window, "9"));

    const auto& workspaces = engine.workspaces();
    const auto source_iter = std::ranges::find_if(
        workspaces,
        [](const Workspace& ws)
        {
            return ws.name == "1";
        }
    );
    YUCCA_EXPECT_TRUE(source_iter != workspaces.end());
    if(source_iter == workspaces.end())
    {
        return;
    }
    YUCCA_EXPECT_EQ(source_iter->focused_window, std::optional{third_window});
}
YUCCA_TEST(layout_engine_minimizes_windows_without_losing_workspace_membership)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());

    YUCCA_EXPECT_TRUE(engine.focus_window(second_window));
    YUCCA_EXPECT_TRUE(engine.set_window_minimized(second_window, true));
    auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 3U);
    YUCCA_EXPECT_EQ(placements[0].window, first_window);
    YUCCA_EXPECT_EQ(placements[0].rectangle, (Rect{0, 0, 600, 800}));
    YUCCA_EXPECT_EQ(placements[1].window, third_window);
    YUCCA_EXPECT_EQ(placements[1].rectangle, (Rect{600, 0, 600, 800}));
    YUCCA_EXPECT_EQ(placements[2].window, second_window);
    YUCCA_EXPECT_TRUE(!placements[2].visible);
    YUCCA_EXPECT_TRUE(placements[2].minimized);
    YUCCA_EXPECT_TRUE(engine.is_managed(second_window));
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{third_window});

    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));
    YUCCA_EXPECT_TRUE(engine.set_window_minimized(second_window, false));
    placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 3U);
    YUCCA_EXPECT_EQ(placements[0].window, first_window);
    YUCCA_EXPECT_EQ(placements[1].window, second_window);
    YUCCA_EXPECT_TRUE(placements[1].visible);
    YUCCA_EXPECT_TRUE(placements[1].focused);
}

YUCCA_TEST(layout_engine_reports_minimized_state_for_inactive_workspace_windows)
{
    // Regression: a minimized window on an INACTIVE workspace must still
    // report `minimized = true` in the placement snapshot. Reporting it
    // as not-minimized lets the backend treat it as merely hidden and
    // un-minimize it when the workspace re-activates.
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.move_window_to_workspace(second_window, "9"));
    YUCCA_EXPECT_TRUE(engine.set_window_minimized(second_window, true));

    // The move keeps "1" active; "9" (holding the minimized window) is
    // inactive, so the second window flows through the hidden-inactive
    // placement path.
    YUCCA_EXPECT_EQ(engine.active_workspace(), std::string_view{"1"});
    const auto placements = engine.compute_placements();
    const auto* second = find_placement(placements, second_window);
    YUCCA_EXPECT_TRUE(second != nullptr);
    YUCCA_EXPECT_TRUE(!second->visible);
    YUCCA_EXPECT_TRUE(second->minimized);
}

YUCCA_TEST(layout_engine_remove_focused_does_not_park_focus_on_minimized_window)
{
    // Regression: removing the focused window must not leave stored focus
    // on a minimized survivor. Doing so leaves workspace.focused_window
    // set while focused_window() reports null -- an inconsistent state.
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.set_window_minimized(second_window, true));
    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));

    engine.remove_window(first_window);

    // second is the only survivor but is minimized, so stored focus must
    // be cleared to stay consistent with focused_window() == nullopt.
    YUCCA_EXPECT_TRUE(!engine.focused_window().has_value());
    const auto remaining = engine.workspaces();
    YUCCA_EXPECT_TRUE(!remaining.empty());
    YUCCA_EXPECT_TRUE(!remaining.front().focused_window.has_value());
}

YUCCA_TEST(layout_engine_remove_focused_prefers_non_minimized_mru)
{
    // Removing the focused window restores focus to the most-recent
    // NON-minimized window in MRU order, skipping a minimized window that
    // sits at the MRU front once the removed window is scrubbed.
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());
    // Focus first (it lands just behind the soon-to-be-removed window in
    // MRU order), then focus second. Minimizing first while it is NOT
    // focused keeps it at the MRU front exposed by removing second.
    YUCCA_EXPECT_TRUE(engine.focus_window(first_window));
    YUCCA_EXPECT_TRUE(engine.focus_window(second_window));
    YUCCA_EXPECT_TRUE(engine.set_window_minimized(first_window, true));

    engine.remove_window(second_window);

    // first is the MRU front but minimized; third is the next
    // non-minimized survivor and must win over a blind MRU pick.
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{third_window});
}

YUCCA_TEST(layout_engine_handles_floating_and_fullscreen_without_tree_mutation)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());

    auto floating_effects = engine.apply_command(parse_or_throw("floating enable"));
    YUCCA_EXPECT_TRUE(floating_effects.has_value());
    auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 2U);
    YUCCA_EXPECT_EQ(placements[1].rectangle.width(), 600);
    YUCCA_EXPECT_EQ(placements[1].rectangle.height(), 400);

    auto fullscreen_effects = engine.apply_command(parse_or_throw("fullscreen enable"));
    YUCCA_EXPECT_TRUE(fullscreen_effects.has_value());
    placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 2U);
    YUCCA_EXPECT_EQ(placements.front().rectangle, work_area);
    YUCCA_EXPECT_TRUE(placements.front().visible);
    YUCCA_EXPECT_TRUE(!placements.back().visible);

    auto disable_fullscreen = engine.apply_command(parse_or_throw("fullscreen disable"));
    YUCCA_EXPECT_TRUE(disable_fullscreen.has_value());
    placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 2U);

    auto toggle_floating = engine.apply_command(parse_or_throw("floating toggle"));
    YUCCA_EXPECT_TRUE(toggle_floating.has_value());
    placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements[1].rectangle.width(), 600);

    auto unknown_toggle_mode = engine.apply_command(
        Command{FloatingCommand{
            .mode = std::bit_cast<ToggleMode>(std::uint8_t{255}),
        }}
    );
    YUCCA_EXPECT_TRUE(unknown_toggle_mode.has_value());
}

YUCCA_TEST(layout_engine_emits_non_layout_effects_for_actor_boundaries)
{
    LayoutEngine engine{work_area};

    auto kill_without_focus = engine.apply_command(parse_or_throw("kill"));
    YUCCA_EXPECT_TRUE(!kill_without_focus.has_value());
    YUCCA_EXPECT_EQ(kill_without_focus.error().code, ErrorCode::no_focused_window);

    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());

    auto exec_effects = engine.apply_command(parse_or_throw("exec wt"));
    YUCCA_EXPECT_TRUE(std::holds_alternative<RunProcessEffect>((*exec_effects)[0]));

    auto reload_effects = engine.apply_command(parse_or_throw("reload"));
    YUCCA_EXPECT_TRUE(std::holds_alternative<RequestReloadConfigEffect>((*reload_effects)[0]));

    auto exit_effects = engine.apply_command(parse_or_throw("exit"));
    YUCCA_EXPECT_TRUE(std::holds_alternative<RequestExitEffect>((*exit_effects)[0]));

    auto kill_effects = engine.apply_command(parse_or_throw("kill"));
    YUCCA_EXPECT_TRUE(std::holds_alternative<KillWindowEffect>((*kill_effects)[0]));

    auto output_effects = engine.apply_command(parse_or_throw("move workspace to output right"));
    YUCCA_EXPECT_TRUE(std::holds_alternative<RequestReconcileEffect>((*output_effects)[0]));

    auto mode_effects = engine.apply_command(parse_or_throw("mode resize"));
    YUCCA_EXPECT_TRUE(std::holds_alternative<ChangeModeEffect>((*mode_effects)[0]));

    LayoutEngine empty{work_area};
    auto focus_without_window = empty.apply_command(parse_or_throw("focus next"));
    YUCCA_EXPECT_TRUE(!focus_without_window.has_value());
    YUCCA_EXPECT_EQ(focus_without_window.error().code, ErrorCode::no_focused_window);

    auto empty_move = empty.apply_command(parse_or_throw("move right"));
    YUCCA_EXPECT_TRUE(empty_move.has_value());
    YUCCA_EXPECT_TRUE(std::get<ApplyLayoutEffect>((*empty_move)[0]).placements.empty());

    auto empty_floating = empty.apply_command(parse_or_throw("floating enable"));
    YUCCA_EXPECT_TRUE(empty_floating.has_value());
    YUCCA_EXPECT_TRUE(std::get<ApplyLayoutEffect>((*empty_floating)[0]).placements.empty());

    auto empty_fullscreen = empty.apply_command(parse_or_throw("fullscreen enable"));
    YUCCA_EXPECT_TRUE(empty_fullscreen.has_value());
    YUCCA_EXPECT_TRUE(std::get<ApplyLayoutEffect>((*empty_fullscreen)[0]).placements.empty());

    LayoutEngine single{work_area};
    YUCCA_EXPECT_TRUE(single.insert_window(first_window).has_value());
    auto single_move = single.apply_command(parse_or_throw("move right"));
    YUCCA_EXPECT_TRUE(single_move.has_value());

    auto empty_workspace_move = single.apply_command(
        Command{MoveContainerToWorkspaceCommand{
            .workspace_name = {},
        }}
    );
    YUCCA_EXPECT_TRUE(empty_workspace_move.has_value());

    auto move_only_window = single.apply_command(parse_or_throw("move container to workspace 2"));
    YUCCA_EXPECT_TRUE(move_only_window.has_value());
    YUCCA_EXPECT_EQ(single.focused_window(), std::optional{first_window});
}

YUCCA_TEST(layout_engine_removes_windows_idempotently_and_rejects_zero_ids)
{
    LayoutEngine engine{work_area};

    const auto zero = engine.insert_window(WindowId{});
    YUCCA_EXPECT_TRUE(!zero.has_value());
    YUCCA_EXPECT_EQ(zero.error().code, ErrorCode::invalid_argument);

    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    engine.remove_window(first_window);
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{second_window});
    engine.remove_window(second_window);
    engine.remove_window(WindowId{99});

    YUCCA_EXPECT_TRUE(!engine.focused_window().has_value());
    YUCCA_EXPECT_TRUE(engine.compute_placements().empty());
}

YUCCA_TEST(layout_engine_keeps_window_index_consistent_after_mutations)
{
    LayoutEngine engine{work_area};
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(second_window).has_value());
    YUCCA_EXPECT_TRUE(engine.insert_window(third_window).has_value());

    YUCCA_EXPECT_TRUE(engine.apply_command(parse_or_throw("move left")).has_value());
    engine.remove_window(third_window);
    YUCCA_EXPECT_TRUE(!engine.is_managed(third_window));
    YUCCA_EXPECT_TRUE(engine.is_managed(first_window));
    YUCCA_EXPECT_TRUE(engine.is_managed(second_window));
    YUCCA_EXPECT_EQ(engine.focused_window(), std::optional{second_window});

    YUCCA_EXPECT_TRUE(
        engine.apply_command(parse_or_throw("move container to workspace 2")).has_value()
    );
    YUCCA_EXPECT_TRUE(engine.is_managed(second_window));
    auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 2U);
    YUCCA_EXPECT_EQ(placements.front().window, second_window);
    YUCCA_EXPECT_TRUE(placements.front().visible);
    YUCCA_EXPECT_EQ(placements.back().window, first_window);
    YUCCA_EXPECT_TRUE(!placements.back().visible);

    engine.remove_window(second_window);
    YUCCA_EXPECT_TRUE(!engine.is_managed(second_window));
    placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 1U);
    YUCCA_EXPECT_EQ(placements.front().window, first_window);
}

YUCCA_TEST(layout_engine_updates_work_area_for_future_snapshots)
{
    LayoutEngine engine{work_area};
    engine.set_work_area(Rect{10, 20, 300, 200});
    YUCCA_EXPECT_TRUE(engine.insert_window(first_window).has_value());

    const auto placements = engine.compute_placements();
    YUCCA_EXPECT_EQ(placements.size(), 1U);
    YUCCA_EXPECT_EQ(placements.front().rectangle.x(), 10);
    YUCCA_EXPECT_EQ(placements.front().rectangle.y(), 20);
    YUCCA_EXPECT_EQ(placements.front().rectangle.width(), 300);
    YUCCA_EXPECT_EQ(placements.front().rectangle.height(), 200);
}
