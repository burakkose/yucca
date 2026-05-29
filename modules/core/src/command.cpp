#include "yucca/core/command.hpp"

#include "yucca/core/error.hpp"
#include "yucca/core/types.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <expected>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace yucca::core
{
namespace
{

[[nodiscard]] bool is_space(char character) noexcept
{
    return std::isspace(static_cast<unsigned char>(character)) != 0;
}

[[nodiscard]] std::string_view trim(std::string_view text) noexcept
{
    while(!text.empty() && is_space(text.front()))
    {
        text.remove_prefix(1);
    }
    while(!text.empty() && is_space(text.back()))
    {
        text.remove_suffix(1);
    }
    return text;
}

[[nodiscard]] bool starts_with_keyword(std::string_view text, std::string_view keyword) noexcept
{
    return text == keyword
        || (text.size() > keyword.size() && text.starts_with(keyword)
            && is_space(text[keyword.size()]));
}

[[nodiscard]] std::string_view remainder_after_keyword(
    std::string_view text,
    std::string_view keyword
) noexcept
{
    if(text.size() <= keyword.size())
    {
        return {};
    }
    text.remove_prefix(keyword.size());
    return trim(text);
}

[[nodiscard]] std::vector<std::string_view> split_words(std::string_view text)
{
    std::vector<std::string_view> words;
    text = trim(text);
    while(!text.empty())
    {
        // The deduced type of `next_space` is a raw `const char*` with
        // libc++/libstdc++ where `string_view::iterator` is a pointer
        // alias, but a non-pointer iterator class on toolchains that
        // wrap the iterator. Both forms compile here; suppress the
        // qualified-auto check so the variable name stays stable.
        // NOLINTNEXTLINE(readability-qualified-auto)
        const auto next_space = std::ranges::find_if(text, is_space);
        const auto token_size = static_cast<std::size_t>(std::distance(text.begin(), next_space));
        words.push_back(text.substr(0, token_size));
        text.remove_prefix(token_size);
        text = trim(text);
    }
    return words;
}

[[nodiscard]] std::string join_words(
    const std::vector<std::string_view>& words,
    std::size_t first_word
)
{
    if(first_word >= words.size())
    {
        return {};
    }
    const auto tail = std::span{words}.subspan(first_word);
    auto joined = tail | std::views::join_with(' ');
    return std::string{joined.begin(), joined.end()};
}

[[nodiscard]] std::string unquote(std::string_view text)
{
    text = trim(text);
    if(text.size() >= 2 && text.front() == '"' && text.back() == '"')
    {
        text.remove_prefix(1);
        text.remove_suffix(1);
    }
    return std::string{text};
}

[[nodiscard]] Error make_error(ErrorCode code, std::string message)
{
    return Error{.code = code, .message = std::move(message)};
}

[[nodiscard]] std::optional<FocusTarget> parse_focus_target(std::string_view token) noexcept
{
    if(token == "left")
    {
        return FocusTarget::left;
    }
    if(token == "right")
    {
        return FocusTarget::right;
    }
    if(token == "up")
    {
        return FocusTarget::up;
    }
    if(token == "down")
    {
        return FocusTarget::down;
    }
    if(token == "parent")
    {
        return FocusTarget::parent;
    }
    if(token == "child")
    {
        return FocusTarget::child;
    }
    if(token == "next")
    {
        return FocusTarget::next;
    }
    if(token == "prev" || token == "previous")
    {
        return FocusTarget::previous;
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<Direction> parse_direction(std::string_view token) noexcept
{
    if(token == "left")
    {
        return Direction::left;
    }
    if(token == "right")
    {
        return Direction::right;
    }
    if(token == "up")
    {
        return Direction::up;
    }
    if(token == "down")
    {
        return Direction::down;
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<ToggleMode> parse_toggle_mode(std::string_view token) noexcept
{
    if(token == "toggle")
    {
        return ToggleMode::toggle;
    }
    if(token == "enable")
    {
        return ToggleMode::enable;
    }
    if(token == "disable")
    {
        return ToggleMode::disable;
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<ResizeUnit> parse_resize_unit(std::string_view token) noexcept
{
    if(token == "px")
    {
        return ResizeUnit::pixels;
    }
    if(token == "ppt")
    {
        return ResizeUnit::percentage_points;
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<int> parse_positive_int(std::string_view token)
{
    int value{};
    const auto* begin = token.data();
    const auto* end = token.data() + token.size();
    const auto result = std::from_chars(begin, end, value);
    if(result.ec != std::errc{} || result.ptr != end || value <= 0)
    {
        return std::nullopt;
    }
    return value;
}

} // namespace

std::expected<Command, Error> parse_command(std::string_view text)
{
    text = trim(text);
    if(text.empty())
    {
        return std::unexpected{make_error(ErrorCode::empty_input, "command is empty")};
    }

    if(starts_with_keyword(text, "exec_always"))
    {
        const auto command_line = remainder_after_keyword(text, "exec_always");
        if(command_line.empty())
        {
            return std::unexpected{
                make_error(ErrorCode::invalid_argument, "exec_always requires a command")
            };
        }
        return Command{ExecCommand{
            .command_line = std::string{command_line},
            .always = true,
        }};
    }

    if(starts_with_keyword(text, "exec"))
    {
        const auto command_line = remainder_after_keyword(text, "exec");
        if(command_line.empty())
        {
            return std::unexpected{
                make_error(ErrorCode::invalid_argument, "exec requires a command")
            };
        }
        return Command{ExecCommand{
            .command_line = std::string{command_line},
            .always = false,
        }};
    }

    const auto words = split_words(text);
    if(words.size() == 1 && words.front() == "reload")
    {
        return Command{ReloadCommand{}};
    }
    if(words.size() == 1 && words.front() == "exit")
    {
        return Command{ExitCommand{}};
    }
    if(words.size() == 1 && words.front() == "tree")
    {
        return Command{TreeCommand{}};
    }
    if(words.size() == 1 && words.front() == "kill")
    {
        return Command{KillCommand{}};
    }

    if(words.size() == 2 && words.front() == "focus")
    {
        if(const auto target = parse_focus_target(words[1]))
        {
            return Command{FocusCommand{.target = *target}};
        }
    }

    if(words.size() == 2 && words.front() == "move")
    {
        if(const auto direction = parse_direction(words[1]))
        {
            return Command{MoveCommand{.direction = *direction}};
        }
    }

    if(words.size() >= 5 && words[0] == "move" && words[1] == "container" && words[2] == "to"
       && words[3] == "workspace")
    {
        return Command{MoveContainerToWorkspaceCommand{
            .workspace_name = join_words(words, 4),
        }};
    }

    if(words.size() >= 5 && words[0] == "move" && words[1] == "workspace" && words[2] == "to"
       && words[3] == "output")
    {
        return Command{MoveWorkspaceToOutputCommand{
            .output_target = join_words(words, 4),
        }};
    }

    if(words.size() >= 2 && words[0] == "move" && words[1] == "position")
    {
        if(words.size() == 3 && words[2] == "center")
        {
            return Command{MovePositionCommand{
                .target = MovePositionTarget::center,
                .x = 0,
                .y = 0,
            }};
        }
        if(words.size() == 3 && words[2] == "mouse")
        {
            return std::unexpected{make_error(
                ErrorCode::unsupported_command,
                "move position mouse is not supported on Windows: pointer "
                "warping is blocked by UIPI"
            )};
        }
        if(words.size() == 4)
        {
            const auto x_value = parse_positive_int(words[2]);
            const auto y_value = parse_positive_int(words[3]);
            if(x_value && y_value)
            {
                return Command{MovePositionCommand{
                    .target = MovePositionTarget::coordinates,
                    .x = *x_value,
                    .y = *y_value,
                }};
            }
        }
    }

    if(words.size() == 2 && words[0] == "move" && words[1] == "scratchpad")
    {
        return Command{MoveToScratchpadCommand{}};
    }

    if(words.size() == 2 && words[0] == "scratchpad" && words[1] == "show")
    {
        return Command{ScratchpadShowCommand{}};
    }

    if(words.size() == 2 && words.front() == "split")
    {
        if(words[1] == "h" || words[1] == "horizontal")
        {
            return Command{SplitCommand{.layout = ContainerLayout::splith}};
        }
        if(words[1] == "v" || words[1] == "vertical")
        {
            return Command{SplitCommand{.layout = ContainerLayout::splitv}};
        }
    }

    if(words.size() == 2 && words.front() == "layout")
    {
        if(words[1] == "splith" || words[1] == "horizontal")
        {
            return Command{LayoutCommand{.layout = ContainerLayout::splith}};
        }
        if(words[1] == "splitv" || words[1] == "vertical")
        {
            return Command{LayoutCommand{.layout = ContainerLayout::splitv}};
        }
        if(words[1] == "tabbed")
        {
            return Command{LayoutCommand{.layout = ContainerLayout::tabbed}};
        }
        if(words[1] == "stacked" || words[1] == "stacking")
        {
            return Command{LayoutCommand{.layout = ContainerLayout::stacked}};
        }
    }

    if(words.size() >= 2 && words.front() == "workspace")
    {
        if(words[1] == "next")
        {
            return Command{WorkspaceCommand{
                .selector = WorkspaceSelector::next,
                .name = {},
            }};
        }
        if(words[1] == "prev" || words[1] == "previous")
        {
            return Command{WorkspaceCommand{
                .selector = WorkspaceSelector::previous,
                .name = {},
            }};
        }
        if(words[1] == "back_and_forth")
        {
            return Command{WorkspaceCommand{
                .selector = WorkspaceSelector::back_and_forth,
                .name = {},
            }};
        }
        return Command{WorkspaceCommand{
            .selector = WorkspaceSelector::named,
            .name = join_words(words, 1),
        }};
    }

    if(!words.empty() && words.front() == "fullscreen")
    {
        FullscreenMode scope = FullscreenMode::workspace;
        std::size_t remaining = words.size();
        if(remaining > 1 && words.back() == "global")
        {
            scope = FullscreenMode::global;
            --remaining;
        }
        if(remaining == 1)
        {
            return Command{FullscreenCommand{
                .mode = ToggleMode::toggle,
                .scope = scope,
            }};
        }
        if(remaining == 2)
        {
            if(const auto mode = parse_toggle_mode(words[1]))
            {
                return Command{FullscreenCommand{.mode = *mode, .scope = scope}};
            }
        }
    }

    if(words.size() == 2 && words.front() == "floating")
    {
        if(const auto mode = parse_toggle_mode(words[1]))
        {
            return Command{FloatingCommand{.mode = *mode}};
        }
    }

    if(words.size() == 5 && words.front() == "resize")
    {
        const auto action = [&]() -> std::optional<ResizeAction>
        {
            if(words[1] == "grow")
            {
                return ResizeAction::grow;
            }
            if(words[1] == "shrink")
            {
                return ResizeAction::shrink;
            }
            if(words[1] == "set")
            {
                return ResizeAction::set;
            }
            return std::nullopt;
        }();
        const auto dimension = [&]() -> std::optional<ResizeDimension>
        {
            if(words[2] == "width")
            {
                return ResizeDimension::width;
            }
            if(words[2] == "height")
            {
                return ResizeDimension::height;
            }
            return std::nullopt;
        }();
        const auto amount = parse_positive_int(words[3]);
        const auto unit = parse_resize_unit(words[4]);
        if(action && dimension && amount && unit)
        {
            return Command{ResizeCommand{
                .action = *action,
                .dimension = *dimension,
                .unit = *unit,
                .amount = *amount,
            }};
        }
    }

    if(words.size() >= 2 && words.front() == "mode")
    {
        return Command{ModeCommand{.name = unquote(join_words(words, 1))}};
    }

    if(words.size() >= 2 && words.front() == "mark")
    {
        MarkOperation operation = MarkOperation::replace;
        std::size_t name_start = 1;
        if(words[1] == "--add")
        {
            operation = MarkOperation::add;
            name_start = 2;
        }
        else if(words[1] == "--replace")
        {
            operation = MarkOperation::replace;
            name_start = 2;
        }
        else if(words[1] == "--toggle")
        {
            operation = MarkOperation::toggle;
            name_start = 2;
        }
        if(name_start < words.size())
        {
            auto name = unquote(join_words(words, name_start));
            if(!name.empty())
            {
                return Command{MarkCommand{
                    .name = std::move(name),
                    .operation = operation,
                }};
            }
        }
    }

    if(!words.empty() && words.front() == "unmark")
    {
        std::string name;
        if(words.size() >= 2)
        {
            name = unquote(join_words(words, 1));
        }
        return Command{UnmarkCommand{.name = std::move(name)}};
    }

    if(!words.empty() && words.front() == "show_marks")
    {
        ToggleMode mode = ToggleMode::toggle;
        if(words.size() == 2)
        {
            if(const auto parsed = parse_toggle_mode(words[1]))
            {
                mode = *parsed;
            }
            else
            {
                return std::unexpected{make_error(
                    ErrorCode::unsupported_command,
                    "unsupported show_marks argument: " + std::string{words[1]}
                )};
            }
        }
        return Command{ShowMarksCommand{.mode = mode}};
    }

    // Sway/i3 grammar: `border <normal|none|pixel> [<N>]`. `normal` and
    // `pixel` accept an optional width; the engine default of 2 is used
    // when omitted (matching Sway/i3's documented default). `none` rejects
    // a width so a stray `border none 2` fails loudly instead of
    // silently dropping the number.
    if(!words.empty() && words.front() == "border")
    {
        if(words.size() < 2 || words.size() > 3)
        {
            return std::unexpected{make_error(
                ErrorCode::unsupported_command,
                "border requires a style (normal|none|pixel) and optional "
                "width"
            )};
        }
        const auto style_token = words[1];
        BorderStyle style{};
        bool width_allowed = false;
        const bool width_required = false;
        if(style_token == "normal")
        {
            style = BorderStyle::normal;
            width_allowed = true;
        }
        else if(style_token == "none")
        {
            style = BorderStyle::none;
        }
        else if(style_token == "pixel")
        {
            style = BorderStyle::pixel;
            width_allowed = true;
        }
        else if(style_token == "toggle" || style_token == "csd")
        {
            // Sway/i3 accepts `border toggle` and `border csd`; Yucca has
            // no compositor-side rendering for those, so reject loudly
            // rather than silently no-op.
            return std::unexpected{make_error(
                ErrorCode::unsupported_command,
                "border " + std::string{style_token} + " is not supported on Windows"
            )};
        }
        else
        {
            return std::unexpected{make_error(
                ErrorCode::unsupported_command,
                "unsupported border style: " + std::string{style_token}
            )};
        }
        int width = 2;
        if(words.size() == 3)
        {
            if(!width_allowed)
            {
                return std::unexpected{make_error(
                    ErrorCode::unsupported_command,
                    "border " + std::string{style_token} + " does not accept a width"
                )};
            }
            const auto parsed_width = parse_positive_int(words[2]);
            if(!parsed_width || *parsed_width < 0)
            {
                return std::unexpected{make_error(
                    ErrorCode::unsupported_command,
                    "border width must be a non-negative integer"
                )};
            }
            width = *parsed_width;
        }
        else if(width_required)
        {
            return std::unexpected{make_error(
                ErrorCode::unsupported_command,
                "border " + std::string{style_token} + " requires a width"
            )};
        }
        return Command{BorderCommand{.style = style, .width = width}};
    }

    return std::unexpected{
        make_error(ErrorCode::unsupported_command, "unsupported command: " + std::string{text})
    };
}

std::string_view command_name(const Command& command) noexcept
{
    if(std::holds_alternative<ExecCommand>(command))
    {
        return "exec";
    }
    if(std::holds_alternative<ReloadCommand>(command))
    {
        return "reload";
    }
    if(std::holds_alternative<ExitCommand>(command))
    {
        return "exit";
    }
    if(std::holds_alternative<KillCommand>(command))
    {
        return "kill";
    }
    if(std::holds_alternative<FocusCommand>(command))
    {
        return "focus";
    }
    if(std::holds_alternative<MoveCommand>(command))
    {
        return "move";
    }
    if(std::holds_alternative<MoveContainerToWorkspaceCommand>(command))
    {
        return "move-container-to-workspace";
    }
    if(std::holds_alternative<MoveWorkspaceToOutputCommand>(command))
    {
        return "move-workspace-to-output";
    }
    if(std::holds_alternative<SplitCommand>(command))
    {
        return "split";
    }
    if(std::holds_alternative<LayoutCommand>(command))
    {
        return "layout";
    }
    if(std::holds_alternative<WorkspaceCommand>(command))
    {
        return "workspace";
    }
    if(std::holds_alternative<FullscreenCommand>(command))
    {
        return "fullscreen";
    }
    if(std::holds_alternative<FloatingCommand>(command))
    {
        return "floating";
    }
    if(std::holds_alternative<ResizeCommand>(command))
    {
        return "resize";
    }
    if(std::holds_alternative<ModeCommand>(command))
    {
        return "mode";
    }
    if(std::holds_alternative<MarkCommand>(command))
    {
        return "mark";
    }
    if(std::holds_alternative<UnmarkCommand>(command))
    {
        return "unmark";
    }
    if(std::holds_alternative<TreeCommand>(command))
    {
        return "tree";
    }
    if(std::holds_alternative<BorderCommand>(command))
    {
        return "border";
    }
    if(std::holds_alternative<ShowMarksCommand>(command))
    {
        return "show_marks";
    }
    if(std::holds_alternative<MovePositionCommand>(command))
    {
        return "move-position";
    }
    if(std::holds_alternative<ScratchpadShowCommand>(command))
    {
        return "scratchpad-show";
    }
    if(std::holds_alternative<MoveToScratchpadCommand>(command))
    {
        return "move-to-scratchpad";
    }
    return "mode";
}

} // namespace yucca::core
