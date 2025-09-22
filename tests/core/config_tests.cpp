#include "yucca/core/classification.hpp"
#include "yucca/core/command.hpp"
#include "yucca/core/error.hpp"
#include "yucca/core/types.hpp"

#include <bit>
#include <cstdint>
#include <string_view>
#include <variant>

#include "test_support.hpp"
#include "yucca/config/config.hpp"

using namespace yucca::core;
using namespace yucca::config;

namespace
{

void expect_config_parse_error(std::string_view text, ErrorCode code)
{
    const auto config = parse_config(text);
    YUCCA_EXPECT_TRUE(!config.has_value());
    YUCCA_EXPECT_EQ(config.error().error.code, code);
}

} // namespace

YUCCA_TEST(config_parser_reads_variables_bindings_modes_and_rules)
{
    const auto config = parse_config(R"(
# default mode bindings
set $mod Mod4
set $ws1 1:Main
bindsym $mod+Return exec wt
bindsym $mod+1 workspace $ws1
exec_always my-status-bar
for_window [title="Preferences"] floating enable
assign [process="slack.exe"] workspace 3
gaps inner 8
gaps outer 4
default_border pixel 2

mode "resize" {
    bindsym h resize shrink width 10 px
    bindsym Escape mode "default"
}
)");

    YUCCA_EXPECT_TRUE(config.has_value());
    YUCCA_EXPECT_EQ(config->variables.size(), 2U);
    YUCCA_EXPECT_EQ(config->variables.front().name, std::string_view{"$mod"});
    YUCCA_EXPECT_EQ(config->bindings.size(), 4U);
    YUCCA_EXPECT_EQ(config->bindings.front().key, std::string_view{"Mod4+Return"});
    YUCCA_EXPECT_EQ(config->bindings.front().mode, std::string_view{"default"});
    const auto* workspace = std::get_if<WorkspaceCommand>(&config->bindings[1].command);
    YUCCA_EXPECT_TRUE(workspace != nullptr);
    YUCCA_EXPECT_EQ(workspace->name, std::string_view{"1:Main"});
    YUCCA_EXPECT_EQ(config->bindings[2].mode, std::string_view{"resize"});
    YUCCA_EXPECT_EQ(command_name(config->bindings[2].command), std::string_view{"resize"});
    YUCCA_EXPECT_EQ(config->startup_commands.size(), 1U);
    YUCCA_EXPECT_EQ(command_name(config->startup_commands.front()), std::string_view{"exec"});
    YUCCA_EXPECT_EQ(config->window_rules.size(), 2U);
    YUCCA_EXPECT_EQ(config->window_rules.front().criteria.front().field, WindowRuleField::title);
    YUCCA_EXPECT_EQ(
        command_name(config->window_rules.front().command),
        std::string_view{"floating"}
    );
    YUCCA_EXPECT_EQ(
        command_name(config->window_rules[1].command),
        std::string_view{"move-container-to-workspace"}
    );
    YUCCA_EXPECT_EQ(config->layout_options.inner_gap, 8);
    YUCCA_EXPECT_EQ(config->layout_options.outer_gap, 4);
    YUCCA_EXPECT_EQ(config->layout_options.border_width, 2);
}

YUCCA_TEST(config_parser_types_window_rules_and_matches_facts)
{
    const auto config = parse_config(R"(
for_window [title="My Preferences" class="Dialog"] floating enable
assign [process=".*SLACK.EXE"] workspace number 3
for_window [instance=Dialog] move container to workspace 4
for_window [exe=SLACK.EXE] floating disable
for_window [app_id=Slack.*] floating toggle
for_window [title=".*Preferences.*"] floating enable
for_window [title="My.*"] floating enable
for_window [title=".*Preferences"] floating enable
for_window [title=".*"] floating enable
)");

    YUCCA_EXPECT_TRUE(config.has_value());
    YUCCA_EXPECT_EQ(config->window_rules.size(), 9U);

    const WindowFacts dialog{
        .visible = true,
        .has_parent = false,
        .has_owner = false,
        .tool_window = false,
        .app_window = true,
        .cloaked = false,
        .no_activate = false,
        .minimized = false,
        .process_name = "Slack.exe",
        .class_name = "Dialog",
        .title = "My Preferences",
    };
    YUCCA_EXPECT_TRUE(window_rule_matches(config->window_rules[0], dialog));
    YUCCA_EXPECT_TRUE(window_rule_matches(config->window_rules[1], dialog));
    YUCCA_EXPECT_TRUE(window_rule_matches(config->window_rules[2], dialog));
    YUCCA_EXPECT_TRUE(window_rule_matches(config->window_rules[3], dialog));
    YUCCA_EXPECT_TRUE(window_rule_matches(config->window_rules[4], dialog));
    YUCCA_EXPECT_TRUE(window_rule_matches(config->window_rules[5], dialog));
    YUCCA_EXPECT_TRUE(window_rule_matches(config->window_rules[6], dialog));
    YUCCA_EXPECT_TRUE(window_rule_matches(config->window_rules[7], dialog));
    YUCCA_EXPECT_TRUE(window_rule_matches(config->window_rules[8], dialog));

    const WindowFacts wrong_title{
        .visible = true,
        .has_parent = false,
        .has_owner = false,
        .tool_window = false,
        .app_window = true,
        .cloaked = false,
        .no_activate = false,
        .minimized = false,
        .process_name = "Slack.exe",
        .class_name = "Dialog",
        .title = "my preferences",
    };
    YUCCA_EXPECT_TRUE(!window_rule_matches(config->window_rules[0], wrong_title));
    YUCCA_EXPECT_TRUE(!window_rule_matches(config->window_rules[6], wrong_title));
    YUCCA_EXPECT_TRUE(!window_rule_matches(config->window_rules[7], wrong_title));
}

YUCCA_TEST(config_parser_handles_unquoted_and_escaped_window_criteria)
{
    const auto config = parse_config(R"(
for_window [title=Preferences] floating enable
for_window [title="Preferences \"Window\"" class = Dialog] floating enable
)");

    YUCCA_EXPECT_TRUE(config.has_value());
    YUCCA_EXPECT_EQ(config->window_rules.size(), 2U);

    const WindowFacts unquoted{
        .visible = true,
        .has_parent = false,
        .has_owner = false,
        .tool_window = false,
        .app_window = true,
        .cloaked = false,
        .no_activate = false,
        .minimized = false,
        .process_name = "settings.exe",
        .class_name = "dialog",
        .title = "Preferences",
    };
    const WindowFacts escaped{
        .visible = true,
        .has_parent = false,
        .has_owner = false,
        .tool_window = false,
        .app_window = true,
        .cloaked = false,
        .no_activate = false,
        .minimized = false,
        .process_name = "settings.exe",
        .class_name = "dialog",
        .title = "Preferences \"Window\"",
    };
    YUCCA_EXPECT_TRUE(window_rule_matches(config->window_rules[0], unquoted));
    YUCCA_EXPECT_TRUE(window_rule_matches(config->window_rules[1], escaped));
}

YUCCA_TEST(config_window_rule_matching_handles_unknown_diagnostic_values)
{
    const WindowFacts facts{
        .visible = true,
        .process_name = "app.exe",
        .class_name = "Dialog",
        .title = "Preferences",
    };
    WindowRule match_rule{
        .criteria =
            {
                WindowCriterion{
                    .field = WindowRuleField::title,
                    .match = std::bit_cast<WindowTextMatch>(std::uint8_t{255}),
                    .pattern = "Preferences",
                },
            },
        .command = Command{FloatingCommand{.mode = ToggleMode::enable}},
    };
    YUCCA_EXPECT_TRUE(!window_rule_matches(match_rule, facts));

    match_rule.criteria.front().field = std::bit_cast<WindowRuleField>(std::uint8_t{255});
    match_rule.criteria.front().match = WindowTextMatch::exact;
    match_rule.criteria.front().pattern.clear();
    YUCCA_EXPECT_TRUE(window_rule_matches(match_rule, facts));
}

YUCCA_TEST(config_parser_rejects_unsupported_window_rule_shapes)
{
    expect_config_parse_error("for_window [] floating enable\n", ErrorCode::config_parse_error);
    expect_config_parse_error(
        "for_window title=\"x\"] floating enable\n",
        ErrorCode::config_parse_error
    );
    expect_config_parse_error(
        "for_window [title=\"x\" floating enable\n",
        ErrorCode::config_parse_error
    );
    expect_config_parse_error(
        "for_window [title] floating enable\n",
        ErrorCode::config_parse_error
    );
    expect_config_parse_error(
        "for_window [title=] floating enable\n",
        ErrorCode::config_parse_error
    );
    expect_config_parse_error(
        "for_window [title=\"x] floating enable\n",
        ErrorCode::config_parse_error
    );
    expect_config_parse_error(
        "for_window [pid=\"123\"] floating enable\n",
        ErrorCode::unsupported_command
    );
    expect_config_parse_error(
        "for_window [title=\"foo|bar\"] floating enable\n",
        ErrorCode::unsupported_command
    );
    expect_config_parse_error(
        "for_window [title=\"^foo\"] floating enable\n",
        ErrorCode::unsupported_command
    );
    expect_config_parse_error(
        "for_window [title=\"foo$\"] floating enable\n",
        ErrorCode::unsupported_command
    );
    expect_config_parse_error(
        "for_window [title=\"[foo\"] floating enable\n",
        ErrorCode::unsupported_command
    );
    expect_config_parse_error(
        "for_window [title=\"Preferences ] Window\"] floating enable\n",
        ErrorCode::unsupported_command
    );
    expect_config_parse_error("for_window [title=\"x\"]\n", ErrorCode::config_parse_error);
    expect_config_parse_error(
        "for_window [title=\"x\"] floating sideways\n",
        ErrorCode::unsupported_command
    );
    expect_config_parse_error("for_window [title=\"x\"] kill\n", ErrorCode::unsupported_command);
    expect_config_parse_error("assign title=\"x\"] workspace 2\n", ErrorCode::config_parse_error);
    expect_config_parse_error("assign [pid=\"123\"] workspace 2\n", ErrorCode::unsupported_command);
    expect_config_parse_error(
        "assign [title=\"x\"] output HDMI-A-1\n",
        ErrorCode::unsupported_command
    );
    expect_config_parse_error("assign [title=\"x\"] workspace\n", ErrorCode::config_parse_error);
    expect_config_parse_error("gaps horizontal 3\n", ErrorCode::unsupported_command);
}

YUCCA_TEST(config_parser_applies_and_rejects_layout_options)
{
    const auto config = parse_config(R"(
set $gap 7
gaps $gap
default_border none
default_border normal
)");
    YUCCA_EXPECT_TRUE(config.has_value());
    YUCCA_EXPECT_EQ(config->layout_options.inner_gap, 7);
    YUCCA_EXPECT_EQ(config->layout_options.border_width, 2);
    YUCCA_EXPECT_TRUE(config->layout_options.border_style == BorderStyle::normal);

    expect_config_parse_error("gaps\n", ErrorCode::config_parse_error);
    expect_config_parse_error("gaps 7 8\n", ErrorCode::unsupported_command);
    expect_config_parse_error("gaps inner -1\n", ErrorCode::config_parse_error);
    expect_config_parse_error("gaps outer nope\n", ErrorCode::config_parse_error);
    expect_config_parse_error("default_border\n", ErrorCode::config_parse_error);
    expect_config_parse_error("default_border none 1\n", ErrorCode::unsupported_command);
    // `default_border pixel` (no width) is now accepted -- it defaults
    // to 2 to match Sway/i3. Same for `default_border normal 1`.
    expect_config_parse_error("default_border pixel -1\n", ErrorCode::config_parse_error);
    expect_config_parse_error("default_border fancy\n", ErrorCode::unsupported_command);

    const auto pixel = parse_config("default_border pixel 5\n");
    YUCCA_EXPECT_TRUE(pixel.has_value());
    YUCCA_EXPECT_TRUE(pixel->layout_options.border_style == BorderStyle::pixel);
    YUCCA_EXPECT_EQ(pixel->layout_options.border_width, 5);

    const auto normal_with_width = parse_config("default_border normal 1\n");
    YUCCA_EXPECT_TRUE(normal_with_width.has_value());
    YUCCA_EXPECT_TRUE(normal_with_width->layout_options.border_style == BorderStyle::normal);
    YUCCA_EXPECT_EQ(normal_with_width->layout_options.border_width, 1);

    const auto pixel_default_width = parse_config("default_border pixel\n");
    YUCCA_EXPECT_TRUE(pixel_default_width.has_value());
    YUCCA_EXPECT_TRUE(pixel_default_width->layout_options.border_style == BorderStyle::pixel);
    YUCCA_EXPECT_EQ(pixel_default_width->layout_options.border_width, 2);
}

YUCCA_TEST(config_parser_accepts_client_focused_with_four_or_five_colors)
{
    // Default focus border color is red so legacy configs that never
    // declare `client.focused` keep painting the same indicator.
    const auto baseline = parse_config("default_border pixel 2\n");
    YUCCA_EXPECT_TRUE(baseline.has_value());
    YUCCA_EXPECT_EQ(baseline->layout_options.focused_border_color.red, 255);
    YUCCA_EXPECT_EQ(baseline->layout_options.focused_border_color.green, 0);
    YUCCA_EXPECT_EQ(baseline->layout_options.focused_border_color.blue, 0);

    // Five-color form (Sway/i3 canonical): child_border (last) wins.
    const auto five = parse_config("client.focused #112233 #445566 #778899 #aabbcc #ddeeff\n");
    YUCCA_EXPECT_TRUE(five.has_value());
    YUCCA_EXPECT_EQ(five->layout_options.focused_border_color.red, 0xdd);
    YUCCA_EXPECT_EQ(five->layout_options.focused_border_color.green, 0xee);
    YUCCA_EXPECT_EQ(five->layout_options.focused_border_color.blue, 0xff);

    // Four-color form: Yucca falls back to `border` (first) because
    // there is no child_border to consume. Same fallback Sway/i3 uses
    // for older themes that omit the fifth color.
    const auto four = parse_config("client.focused #11aa22 #000000 #ffffff #cc8800\n");
    YUCCA_EXPECT_TRUE(four.has_value());
    YUCCA_EXPECT_EQ(four->layout_options.focused_border_color.red, 0x11);
    YUCCA_EXPECT_EQ(four->layout_options.focused_border_color.green, 0xaa);
    YUCCA_EXPECT_EQ(four->layout_options.focused_border_color.blue, 0x22);

    // Hex digits are case-insensitive.
    const auto mixed_case =
        parse_config("client.focused #ABCdef #000000 #FFFFFF #123abc #FEDcba\n");
    YUCCA_EXPECT_TRUE(mixed_case.has_value());
    YUCCA_EXPECT_EQ(mixed_case->layout_options.focused_border_color.red, 0xfe);
    YUCCA_EXPECT_EQ(mixed_case->layout_options.focused_border_color.green, 0xdc);
    YUCCA_EXPECT_EQ(mixed_case->layout_options.focused_border_color.blue, 0xba);

    // Too few colors: must be at least 4 (Sway/i3's minimum).
    expect_config_parse_error(
        "client.focused #111111 #222222 #333333\n",
        ErrorCode::config_parse_error
    );
    // Too many colors: more than 5 is an error.
    expect_config_parse_error("client.focused #1 #2 #3 #4 #5 #6\n", ErrorCode::config_parse_error);
    // Missing '#': not a valid hex color.
    expect_config_parse_error(
        "client.focused 112233 #445566 #778899 #aabbcc\n",
        ErrorCode::config_parse_error
    );
    // Wrong length: 5-digit form not supported.
    expect_config_parse_error(
        "client.focused #12345 #445566 #778899 #aabbcc\n",
        ErrorCode::config_parse_error
    );
    // Non-hex digits.
    expect_config_parse_error(
        "client.focused #gghhii #445566 #778899 #aabbcc\n",
        ErrorCode::config_parse_error
    );
    // No arguments at all.
    expect_config_parse_error("client.focused\n", ErrorCode::config_parse_error);
}

YUCCA_TEST(config_parser_accepts_floating_size_and_modifier_hooks)
{
    const auto config = parse_config(R"(
floating_minimum_size 80 x 60
floating_maximum_size 1920 x 1080
floating_modifier Mod4
)");
    YUCCA_EXPECT_TRUE(config.has_value());
    YUCCA_EXPECT_EQ(config->layout_options.floating_minimum_width, 80);
    YUCCA_EXPECT_EQ(config->layout_options.floating_minimum_height, 60);
    YUCCA_EXPECT_EQ(config->layout_options.floating_maximum_width, 1920);
    YUCCA_EXPECT_EQ(config->layout_options.floating_maximum_height, 1080);
    YUCCA_EXPECT_EQ(config->floating_modifier, std::string{"Mod4"});

    const auto unlimited = parse_config(R"(
floating_minimum_size -1 x -1
floating_maximum_size -1 x -1
)");
    YUCCA_EXPECT_TRUE(unlimited.has_value());
    YUCCA_EXPECT_EQ(unlimited->layout_options.floating_minimum_width, 0);
    YUCCA_EXPECT_EQ(unlimited->layout_options.floating_minimum_height, 0);
    YUCCA_EXPECT_EQ(unlimited->layout_options.floating_maximum_width, 0);
    YUCCA_EXPECT_EQ(unlimited->layout_options.floating_maximum_height, 0);

    const auto with_normal_suffix = parse_config("floating_modifier Mod1 normal\n");
    YUCCA_EXPECT_TRUE(with_normal_suffix.has_value());
    YUCCA_EXPECT_EQ(with_normal_suffix->floating_modifier, std::string{"Mod1"});

    const auto with_inverse_suffix = parse_config("floating_modifier Mod1 inverse\n");
    YUCCA_EXPECT_TRUE(with_inverse_suffix.has_value());

    expect_config_parse_error("floating_minimum_size 80\n", ErrorCode::config_parse_error);
    expect_config_parse_error("floating_minimum_size 80 60\n", ErrorCode::config_parse_error);
    expect_config_parse_error("floating_maximum_size foo x bar\n", ErrorCode::config_parse_error);
    expect_config_parse_error("floating_modifier\n", ErrorCode::config_parse_error);
    expect_config_parse_error("floating_modifier Mod1 weird\n", ErrorCode::unsupported_command);
}

YUCCA_TEST(config_parser_reports_line_numbers_for_invalid_input)
{
    const auto missing_set_value = parse_config("set $mod\n");
    YUCCA_EXPECT_TRUE(!missing_set_value.has_value());
    YUCCA_EXPECT_EQ(missing_set_value.error().error.code, ErrorCode::config_parse_error);

    const auto missing_binding_command = parse_config("bindsym $mod+h\n");
    YUCCA_EXPECT_TRUE(!missing_binding_command.has_value());
    YUCCA_EXPECT_EQ(missing_binding_command.error().error.code, ErrorCode::config_parse_error);

    const auto unsupported = parse_config("set $mod Mod4\nunknown thing\n");
    YUCCA_EXPECT_TRUE(!unsupported.has_value());
    YUCCA_EXPECT_EQ(unsupported.error().line, 2U);
    YUCCA_EXPECT_EQ(unsupported.error().error.code, ErrorCode::unsupported_command);

    const auto bad_binding = parse_config("bindsym $mod+h layout sideways\n");
    YUCCA_EXPECT_TRUE(!bad_binding.has_value());
    YUCCA_EXPECT_EQ(bad_binding.error().line, 1U);
    YUCCA_EXPECT_EQ(bad_binding.error().error.code, ErrorCode::unsupported_command);

    const auto bad_startup = parse_config("exec\n");
    YUCCA_EXPECT_TRUE(!bad_startup.has_value());
    YUCCA_EXPECT_EQ(bad_startup.error().error.code, ErrorCode::invalid_argument);
}

YUCCA_TEST(config_parser_rejects_malformed_mode_blocks)
{
    const auto stray_close = parse_config("}\n");
    YUCCA_EXPECT_TRUE(!stray_close.has_value());
    YUCCA_EXPECT_EQ(stray_close.error().error.code, ErrorCode::config_parse_error);

    const auto nested = parse_config("mode \"a\" {\nmode \"b\" {\n}\n");
    YUCCA_EXPECT_TRUE(!nested.has_value());
    YUCCA_EXPECT_EQ(nested.error().line, 2U);

    const auto unterminated = parse_config("mode \"resize\" {\n");
    YUCCA_EXPECT_TRUE(!unterminated.has_value());
    YUCCA_EXPECT_EQ(unterminated.error().line, 1U);
}

YUCCA_TEST(config_parser_preserves_unknown_variables_and_single_line_configs)
{
    const auto config = parse_config("bindsym $mod+x exec notepad.exe");
    YUCCA_EXPECT_TRUE(config.has_value());
    YUCCA_EXPECT_EQ(config->bindings.size(), 1U);
    YUCCA_EXPECT_EQ(config->bindings.front().key, std::string_view{"$mod+x"});
    YUCCA_EXPECT_EQ(command_name(config->bindings.front().command), std::string_view{"exec"});

    const auto empty_mode = parse_config("mode \"\" {\n");
    YUCCA_EXPECT_TRUE(!empty_mode.has_value());
    YUCCA_EXPECT_EQ(empty_mode.error().error.code, ErrorCode::unsupported_command);
}

YUCCA_TEST(config_parser_handles_trailing_criteria_space_and_invalid_enums)
{
    const auto config = parse_config("for_window [title=Preferences   ] floating enable\n");
    YUCCA_EXPECT_TRUE(config.has_value());

    const WindowFacts facts{
        .visible = true,
        .has_parent = false,
        .has_owner = false,
        .tool_window = false,
        .app_window = true,
        .cloaked = false,
        .no_activate = false,
        .minimized = false,
        .process_name = "settings.exe",
        .class_name = "Dialog",
        .title = "Preferences",
    };
    YUCCA_EXPECT_TRUE(window_rule_matches(config->window_rules.front(), facts));
}
