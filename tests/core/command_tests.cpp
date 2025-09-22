#include "yucca/core/command.hpp"
#include "yucca/core/error.hpp"
#include "yucca/core/types.hpp"

#include <array>
#include <string_view>
#include <utility>

#include "test_support.hpp"

using namespace yucca::core;

namespace
{

template<typename CommandType>
[[nodiscard]] const CommandType& as(const Command& command)
{
    return std::get<CommandType>(command);
}

} // namespace

YUCCA_TEST(command_parser_accepts_process_launch_commands)
{
    const auto exec = parse_command("exec wt -d C:/work");
    YUCCA_EXPECT_TRUE(exec.has_value());
    YUCCA_EXPECT_EQ(command_name(*exec), std::string_view{"exec"});
    YUCCA_EXPECT_EQ(as<ExecCommand>(*exec).command_line, std::string_view{"wt -d C:/work"});
    YUCCA_EXPECT_TRUE(!as<ExecCommand>(*exec).always);

    const auto exec_always = parse_command("exec_always my-status-bar");
    YUCCA_EXPECT_TRUE(exec_always.has_value());
    YUCCA_EXPECT_TRUE(as<ExecCommand>(*exec_always).always);
}

YUCCA_TEST(command_parser_accepts_core_single_word_commands)
{
    const std::array<std::pair<std::string_view, std::string_view>, 3> cases{
        std::pair{std::string_view{"reload \t"}, std::string_view{"reload"}},
        std::pair{std::string_view{"exit"}, std::string_view{"exit"}},
        std::pair{std::string_view{"kill"}, std::string_view{"kill"}},
    };

    for(const auto& [text, expected_name] : cases)
    {
        const auto command = parse_command(text);
        YUCCA_EXPECT_TRUE(command.has_value());
        YUCCA_EXPECT_EQ(command_name(*command), expected_name);
    }
}

YUCCA_TEST(command_parser_accepts_focus_and_move_commands)
{
    const auto focus = parse_command("focus prev");
    YUCCA_EXPECT_TRUE(focus.has_value());
    YUCCA_EXPECT_EQ(as<FocusCommand>(*focus).target, FocusTarget::previous);
    YUCCA_EXPECT_EQ(command_name(*focus), std::string_view{"focus"});

    const auto move = parse_command("move left");
    YUCCA_EXPECT_TRUE(move.has_value());
    YUCCA_EXPECT_EQ(as<MoveCommand>(*move).direction, Direction::left);
    YUCCA_EXPECT_EQ(command_name(*move), std::string_view{"move"});

    const auto move_to_workspace = parse_command("move container to workspace 3 chat");
    YUCCA_EXPECT_TRUE(move_to_workspace.has_value());
    YUCCA_EXPECT_EQ(
        as<MoveContainerToWorkspaceCommand>(*move_to_workspace).workspace_name,
        std::string_view{"3 chat"}
    );
    YUCCA_EXPECT_EQ(
        command_name(*move_to_workspace),
        std::string_view{"move-container-to-workspace"}
    );

    const auto move_workspace = parse_command("move workspace to output right");
    YUCCA_EXPECT_TRUE(move_workspace.has_value());
    YUCCA_EXPECT_EQ(
        as<MoveWorkspaceToOutputCommand>(*move_workspace).output_target,
        std::string_view{"right"}
    );
    YUCCA_EXPECT_EQ(command_name(*move_workspace), std::string_view{"move-workspace-to-output"});
}

YUCCA_TEST(command_parser_accepts_layout_workspace_and_mode_commands)
{
    const auto split = parse_command("split v");
    YUCCA_EXPECT_TRUE(split.has_value());
    YUCCA_EXPECT_EQ(as<SplitCommand>(*split).layout, ContainerLayout::splitv);
    YUCCA_EXPECT_EQ(command_name(*split), std::string_view{"split"});

    const auto layout = parse_command("layout splith");
    YUCCA_EXPECT_TRUE(layout.has_value());
    YUCCA_EXPECT_EQ(as<LayoutCommand>(*layout).layout, ContainerLayout::splith);
    YUCCA_EXPECT_EQ(command_name(*layout), std::string_view{"layout"});

    const auto tabbed = parse_command("layout tabbed");
    YUCCA_EXPECT_TRUE(tabbed.has_value());
    YUCCA_EXPECT_EQ(as<LayoutCommand>(*tabbed).layout, ContainerLayout::tabbed);

    const auto stacked = parse_command("layout stacked");
    YUCCA_EXPECT_TRUE(stacked.has_value());
    YUCCA_EXPECT_EQ(as<LayoutCommand>(*stacked).layout, ContainerLayout::stacked);

    const auto stacking = parse_command("layout stacking");
    YUCCA_EXPECT_TRUE(stacking.has_value());
    YUCCA_EXPECT_EQ(as<LayoutCommand>(*stacking).layout, ContainerLayout::stacked);

    const auto workspace = parse_command("workspace back_and_forth");
    YUCCA_EXPECT_TRUE(workspace.has_value());
    YUCCA_EXPECT_EQ(as<WorkspaceCommand>(*workspace).selector, WorkspaceSelector::back_and_forth);
    YUCCA_EXPECT_EQ(command_name(*workspace), std::string_view{"workspace"});

    const auto named_workspace = parse_command("workspace 2 web");
    YUCCA_EXPECT_TRUE(named_workspace.has_value());
    YUCCA_EXPECT_EQ(as<WorkspaceCommand>(*named_workspace).name, std::string_view{"2 web"});

    const auto mode = parse_command("mode \"resize\"");
    YUCCA_EXPECT_TRUE(mode.has_value());
    YUCCA_EXPECT_EQ(as<ModeCommand>(*mode).name, std::string_view{"resize"});
    YUCCA_EXPECT_EQ(command_name(*mode), std::string_view{"mode"});
}

YUCCA_TEST(command_parser_accepts_state_and_resize_commands)
{
    const auto fullscreen = parse_command("fullscreen toggle");
    YUCCA_EXPECT_TRUE(fullscreen.has_value());
    YUCCA_EXPECT_EQ(as<FullscreenCommand>(*fullscreen).mode, ToggleMode::toggle);
    YUCCA_EXPECT_EQ(command_name(*fullscreen), std::string_view{"fullscreen"});

    const auto floating = parse_command("floating enable");
    YUCCA_EXPECT_TRUE(floating.has_value());
    YUCCA_EXPECT_EQ(as<FloatingCommand>(*floating).mode, ToggleMode::enable);
    YUCCA_EXPECT_EQ(command_name(*floating), std::string_view{"floating"});

    const auto resize = parse_command("resize grow width 20 px");
    YUCCA_EXPECT_TRUE(resize.has_value());
    YUCCA_EXPECT_EQ(as<ResizeCommand>(*resize).action, ResizeAction::grow);
    YUCCA_EXPECT_EQ(as<ResizeCommand>(*resize).dimension, ResizeDimension::width);
    YUCCA_EXPECT_EQ(as<ResizeCommand>(*resize).unit, ResizeUnit::pixels);
    YUCCA_EXPECT_EQ(as<ResizeCommand>(*resize).amount, 20);
}

YUCCA_TEST(command_parser_accepts_border_command_shapes)
{
    const auto pixel = parse_command("border pixel 2");
    YUCCA_EXPECT_TRUE(pixel.has_value());
    YUCCA_EXPECT_TRUE(as<BorderCommand>(*pixel).style == BorderStyle::pixel);
    YUCCA_EXPECT_EQ(as<BorderCommand>(*pixel).width, 2);
    YUCCA_EXPECT_EQ(command_name(*pixel), std::string_view{"border"});

    const auto none = parse_command("border none");
    YUCCA_EXPECT_TRUE(none.has_value());
    YUCCA_EXPECT_TRUE(as<BorderCommand>(*none).style == BorderStyle::none);

    const auto normal = parse_command("border normal");
    YUCCA_EXPECT_TRUE(normal.has_value());
    YUCCA_EXPECT_TRUE(as<BorderCommand>(*normal).style == BorderStyle::normal);
    // Sway/i3 parity: `border normal` defaults to width 2.
    YUCCA_EXPECT_EQ(as<BorderCommand>(*normal).width, 2);

    const auto normal_explicit = parse_command("border normal 5");
    YUCCA_EXPECT_TRUE(normal_explicit.has_value());
    YUCCA_EXPECT_EQ(as<BorderCommand>(*normal_explicit).width, 5);

    const auto pixel_default = parse_command("border pixel");
    YUCCA_EXPECT_TRUE(pixel_default.has_value());
    YUCCA_EXPECT_TRUE(as<BorderCommand>(*pixel_default).style == BorderStyle::pixel);
    YUCCA_EXPECT_EQ(as<BorderCommand>(*pixel_default).width, 2);

    // `border toggle` and `border csd` are Sway/i3 forms Yucca has no
    // mapping for on Windows. We reject loudly rather than accept-and-
    // silently-do-nothing.
    YUCCA_EXPECT_TRUE(!parse_command("border toggle").has_value());
    YUCCA_EXPECT_TRUE(!parse_command("border csd").has_value());

    // Bad shapes.
    YUCCA_EXPECT_TRUE(!parse_command("border none 1").has_value());
    YUCCA_EXPECT_TRUE(!parse_command("border fancy").has_value());
    YUCCA_EXPECT_TRUE(!parse_command("border").has_value());
}

YUCCA_TEST(command_parser_accepts_directional_aliases_and_resize_shapes)
{
    const std::array<std::pair<std::string_view, FocusTarget>, 8> focus_cases{
        std::pair{std::string_view{"focus left"}, FocusTarget::left},
        std::pair{std::string_view{"focus right"}, FocusTarget::right},
        std::pair{std::string_view{"focus up"}, FocusTarget::up},
        std::pair{std::string_view{"focus down"}, FocusTarget::down},
        std::pair{std::string_view{"focus parent"}, FocusTarget::parent},
        std::pair{std::string_view{"focus child"}, FocusTarget::child},
        std::pair{std::string_view{"focus next"}, FocusTarget::next},
        std::pair{std::string_view{"focus previous"}, FocusTarget::previous},
    };
    for(const auto& [text, target] : focus_cases)
    {
        const auto command = parse_command(text);
        YUCCA_EXPECT_TRUE(command.has_value());
        YUCCA_EXPECT_EQ(as<FocusCommand>(*command).target, target);
    }

    const std::array<std::pair<std::string_view, Direction>, 3> move_cases{
        std::pair{std::string_view{"move right"}, Direction::right},
        std::pair{std::string_view{"move up"}, Direction::up},
        std::pair{std::string_view{"move down"}, Direction::down},
    };
    for(const auto& [text, direction] : move_cases)
    {
        const auto command = parse_command(text);
        YUCCA_EXPECT_TRUE(command.has_value());
        YUCCA_EXPECT_EQ(as<MoveCommand>(*command).direction, direction);
    }

    YUCCA_EXPECT_EQ(as<SplitCommand>(*parse_command("split h")).layout, ContainerLayout::splith);
    YUCCA_EXPECT_EQ(
        as<SplitCommand>(*parse_command("split horizontal")).layout,
        ContainerLayout::splith
    );
    YUCCA_EXPECT_EQ(
        as<SplitCommand>(*parse_command("split vertical")).layout,
        ContainerLayout::splitv
    );
    YUCCA_EXPECT_EQ(
        as<LayoutCommand>(*parse_command("layout splitv")).layout,
        ContainerLayout::splitv
    );
    YUCCA_EXPECT_EQ(
        as<WorkspaceCommand>(*parse_command("workspace next")).selector,
        WorkspaceSelector::next
    );
    YUCCA_EXPECT_EQ(
        as<WorkspaceCommand>(*parse_command("workspace previous")).selector,
        WorkspaceSelector::previous
    );
    YUCCA_EXPECT_EQ(
        as<FullscreenCommand>(*parse_command("fullscreen enable")).mode,
        ToggleMode::enable
    );
    YUCCA_EXPECT_EQ(
        as<FloatingCommand>(*parse_command("floating disable")).mode,
        ToggleMode::disable
    );
    YUCCA_EXPECT_EQ(
        as<ResizeCommand>(*parse_command("resize set height 400 px")).action,
        ResizeAction::set
    );
    YUCCA_EXPECT_EQ(
        as<ResizeCommand>(*parse_command("resize shrink height 5 px")).action,
        ResizeAction::shrink
    );
    YUCCA_EXPECT_EQ(
        as<ResizeCommand>(*parse_command("resize set height 400 px")).dimension,
        ResizeDimension::height
    );
    YUCCA_EXPECT_EQ(
        as<ResizeCommand>(*parse_command("resize grow width 10 ppt")).unit,
        ResizeUnit::percentage_points
    );
}

YUCCA_TEST(command_parser_rejects_unsupported_or_incomplete_input)
{
    const auto empty = parse_command("   ");
    YUCCA_EXPECT_TRUE(!empty.has_value());
    YUCCA_EXPECT_EQ(empty.error().code, ErrorCode::empty_input);

    const auto missing_exec = parse_command("exec");
    YUCCA_EXPECT_TRUE(!missing_exec.has_value());
    YUCCA_EXPECT_EQ(missing_exec.error().code, ErrorCode::invalid_argument);

    const auto missing_exec_always = parse_command("exec_always");
    YUCCA_EXPECT_TRUE(!missing_exec_always.has_value());
    YUCCA_EXPECT_EQ(missing_exec_always.error().code, ErrorCode::invalid_argument);

    const auto bad_resize = parse_command("resize grow width nope px");
    YUCCA_EXPECT_TRUE(!bad_resize.has_value());
    YUCCA_EXPECT_EQ(bad_resize.error().code, ErrorCode::unsupported_command);

    const auto bad_resize_action = parse_command("resize expand width 10 px");
    YUCCA_EXPECT_TRUE(!bad_resize_action.has_value());
    YUCCA_EXPECT_EQ(bad_resize_action.error().code, ErrorCode::unsupported_command);

    const auto bad_resize_dimension = parse_command("resize grow depth 10 px");
    YUCCA_EXPECT_TRUE(!bad_resize_dimension.has_value());
    YUCCA_EXPECT_EQ(bad_resize_dimension.error().code, ErrorCode::unsupported_command);

    const auto bad_resize_amount = parse_command("resize grow width 0 px");
    YUCCA_EXPECT_TRUE(!bad_resize_amount.has_value());
    YUCCA_EXPECT_EQ(bad_resize_amount.error().code, ErrorCode::unsupported_command);

    const auto bad_resize_unit = parse_command("resize grow width 10 em");
    YUCCA_EXPECT_TRUE(!bad_resize_unit.has_value());
    YUCCA_EXPECT_EQ(bad_resize_unit.error().code, ErrorCode::unsupported_command);

    const auto bad_resize_trailing = parse_command("resize grow width 10 px now");
    YUCCA_EXPECT_TRUE(!bad_resize_trailing.has_value());
    YUCCA_EXPECT_EQ(bad_resize_trailing.error().code, ErrorCode::unsupported_command);

    const auto bad_focus = parse_command("focus diagonal");
    YUCCA_EXPECT_TRUE(!bad_focus.has_value());
    YUCCA_EXPECT_EQ(bad_focus.error().code, ErrorCode::unsupported_command);

    const auto bad_move = parse_command("move diagonal");
    YUCCA_EXPECT_TRUE(!bad_move.has_value());
    YUCCA_EXPECT_EQ(bad_move.error().code, ErrorCode::unsupported_command);

    const auto fullscreen_default = parse_command("fullscreen");
    YUCCA_EXPECT_TRUE(fullscreen_default.has_value());
    YUCCA_EXPECT_EQ(as<FullscreenCommand>(*fullscreen_default).mode, ToggleMode::toggle);
    YUCCA_EXPECT_EQ(as<FullscreenCommand>(*fullscreen_default).scope, FullscreenMode::workspace);

    const auto fullscreen_global = parse_command("fullscreen global");
    YUCCA_EXPECT_TRUE(fullscreen_global.has_value());
    YUCCA_EXPECT_EQ(as<FullscreenCommand>(*fullscreen_global).scope, FullscreenMode::global);

    const auto fullscreen_enable_global = parse_command("fullscreen enable global");
    YUCCA_EXPECT_TRUE(fullscreen_enable_global.has_value());
    YUCCA_EXPECT_EQ(as<FullscreenCommand>(*fullscreen_enable_global).mode, ToggleMode::enable);
    YUCCA_EXPECT_EQ(as<FullscreenCommand>(*fullscreen_enable_global).scope, FullscreenMode::global);

    const auto bad_toggle = parse_command("floating maybe");
    YUCCA_EXPECT_TRUE(!bad_toggle.has_value());
    YUCCA_EXPECT_EQ(bad_toggle.error().code, ErrorCode::unsupported_command);

    const auto unknown_layout = parse_command("layout sideways");
    YUCCA_EXPECT_TRUE(!unknown_layout.has_value());
    YUCCA_EXPECT_EQ(unknown_layout.error().code, ErrorCode::unsupported_command);
}

YUCCA_TEST(command_parser_accepts_mark_unmark_and_show_marks)
{
    const auto mark_replace = parse_command("mark important");
    YUCCA_EXPECT_TRUE(mark_replace.has_value());
    YUCCA_EXPECT_EQ(as<MarkCommand>(*mark_replace).name, std::string{"important"});
    YUCCA_EXPECT_EQ(as<MarkCommand>(*mark_replace).operation, MarkOperation::replace);
    YUCCA_EXPECT_EQ(command_name(*mark_replace), std::string_view{"mark"});

    const auto mark_add = parse_command("mark --add inbox");
    YUCCA_EXPECT_TRUE(mark_add.has_value());
    YUCCA_EXPECT_EQ(as<MarkCommand>(*mark_add).operation, MarkOperation::add);

    const auto mark_toggle = parse_command("mark --toggle pinned");
    YUCCA_EXPECT_TRUE(mark_toggle.has_value());
    YUCCA_EXPECT_EQ(as<MarkCommand>(*mark_toggle).operation, MarkOperation::toggle);

    const auto bare_unmark = parse_command("unmark");
    YUCCA_EXPECT_TRUE(bare_unmark.has_value());
    YUCCA_EXPECT_TRUE(as<UnmarkCommand>(*bare_unmark).name.empty());
    YUCCA_EXPECT_EQ(command_name(*bare_unmark), std::string_view{"unmark"});

    const auto named_unmark = parse_command("unmark inbox");
    YUCCA_EXPECT_TRUE(named_unmark.has_value());
    YUCCA_EXPECT_EQ(as<UnmarkCommand>(*named_unmark).name, std::string{"inbox"});

    const auto show_marks_default = parse_command("show_marks");
    YUCCA_EXPECT_TRUE(show_marks_default.has_value());
    YUCCA_EXPECT_EQ(as<ShowMarksCommand>(*show_marks_default).mode, ToggleMode::toggle);
    YUCCA_EXPECT_EQ(command_name(*show_marks_default), std::string_view{"show_marks"});

    const auto show_marks_enable = parse_command("show_marks enable");
    YUCCA_EXPECT_TRUE(show_marks_enable.has_value());
    YUCCA_EXPECT_EQ(as<ShowMarksCommand>(*show_marks_enable).mode, ToggleMode::enable);

    const auto bad_show_marks = parse_command("show_marks loud");
    YUCCA_EXPECT_TRUE(!bad_show_marks.has_value());
    YUCCA_EXPECT_EQ(bad_show_marks.error().code, ErrorCode::unsupported_command);

    const auto empty_mark = parse_command("mark");
    YUCCA_EXPECT_TRUE(!empty_mark.has_value());
}

YUCCA_TEST(command_parser_accepts_move_position_and_scratchpad_no_ops)
{
    const auto move_center = parse_command("move position center");
    YUCCA_EXPECT_TRUE(move_center.has_value());
    YUCCA_EXPECT_EQ(as<MovePositionCommand>(*move_center).target, MovePositionTarget::center);
    YUCCA_EXPECT_EQ(command_name(*move_center), std::string_view{"move-position"});

    const auto move_xy = parse_command("move position 100 200");
    YUCCA_EXPECT_TRUE(move_xy.has_value());
    YUCCA_EXPECT_EQ(as<MovePositionCommand>(*move_xy).target, MovePositionTarget::coordinates);
    YUCCA_EXPECT_EQ(as<MovePositionCommand>(*move_xy).x, 100);
    YUCCA_EXPECT_EQ(as<MovePositionCommand>(*move_xy).y, 200);

    const auto move_mouse = parse_command("move position mouse");
    YUCCA_EXPECT_TRUE(!move_mouse.has_value());
    YUCCA_EXPECT_EQ(move_mouse.error().code, ErrorCode::unsupported_command);

    const auto bad_move_position = parse_command("move position alot");
    YUCCA_EXPECT_TRUE(!bad_move_position.has_value());

    const auto scratchpad_show = parse_command("scratchpad show");
    YUCCA_EXPECT_TRUE(scratchpad_show.has_value());
    YUCCA_EXPECT_EQ(command_name(*scratchpad_show), std::string_view{"scratchpad-show"});

    const auto move_scratchpad = parse_command("move scratchpad");
    YUCCA_EXPECT_TRUE(move_scratchpad.has_value());
    YUCCA_EXPECT_EQ(command_name(*move_scratchpad), std::string_view{"move-to-scratchpad"});
}
