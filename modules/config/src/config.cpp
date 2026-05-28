#include "yucca/config/config.hpp"

#include "yucca/core/classification.hpp"
#include "yucca/core/command.hpp"
#include "yucca/core/error.hpp"
#include "yucca/core/types.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace yucca::config
{

using namespace ::yucca::core;

namespace
{

[[nodiscard]] bool is_space(char character) noexcept
{
    return std::isspace(static_cast<unsigned char>(character)) != 0;
}

[[nodiscard]] bool is_variable_character(char character) noexcept
{
    return std::isalnum(static_cast<unsigned char>(character)) != 0 || character == '_';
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

[[nodiscard]] ConfigParseError config_error(std::size_t line, ErrorCode code, std::string message)
{
    return ConfigParseError{
        .line = line,
        .error = Error{.code = code, .message = std::move(message)},
    };
}

[[nodiscard]] std::optional<std::pair<std::string_view, std::string_view>> split_first_word(
    std::string_view text
) noexcept
{
    text = trim(text);
    if(text.empty())
    {
        return std::nullopt;
    }
    std::size_t word_size{};
    while(word_size < text.size() && !is_space(text[word_size]))
    {
        ++word_size;
    }
    auto word = text;
    word.remove_suffix(text.size() - word_size);
    text.remove_prefix(word_size);
    return std::pair{word, trim(text)};
}

[[nodiscard]] std::optional<int> parse_non_negative_int(std::string_view token)
{
    int value{};
    const auto* begin = token.data();
    const auto* end = token.data() + token.size();
    const auto result = std::from_chars(begin, end, value);
    if(result.ec != std::errc{} || result.ptr != end || value < 0)
    {
        return std::nullopt;
    }
    return value;
}

/// Parses an `#rrggbb` hex color token into a `core::Color`. Returns
/// `std::nullopt` on any malformed input (missing `#`, wrong length,
/// non-hex characters). Hex digits are case-insensitive. The shorter
/// `#rgb` form is not accepted: Sway's grammar uses 6-digit hex
/// throughout and accepting both would double the parser surface for
/// no real gain.
[[nodiscard]] std::optional<core::Color> parse_hex_color(std::string_view token) noexcept
{
    try
    {
        constexpr std::size_t expected_size = 7; // '#' + 6 hex digits
        if(token.size() != expected_size || token.front() != '#')
        {
            return std::nullopt;
        }
        const auto digits = token.substr(1);
        auto channel = [&](std::size_t offset) noexcept -> std::optional<std::uint8_t>
        {
            unsigned value{};
            const auto* begin = digits.data() + offset;
            const auto* end = begin + 2;
            const auto result = std::from_chars(begin, end, value, 16);
            if(result.ec != std::errc{} || result.ptr != end)
            {
                return std::nullopt;
            }
            return static_cast<std::uint8_t>(value);
        };
        const auto red = channel(0);
        const auto green = channel(2);
        const auto blue = channel(4);
        if(!red || !green || !blue)
        {
            return std::nullopt;
        }
        return core::Color{.red = *red, .green = *green, .blue = *blue};
    }
    catch(...)
    {
        return std::nullopt;
    }
}

[[nodiscard]] bool is_regex_metacharacter(char character) noexcept
{
    switch(character)
    {
        case '^':
        case '$':
        case '[':
        case ']':
        case '(':
        case ')':
        case '|':
        case '+':
        case '?':
        case '*':
        case '\\':
            return true;
        default:
            return false;
    }
}

[[nodiscard]] std::optional<WindowRuleField> parse_rule_field(std::string_view key) noexcept
{
    if(key == "title")
    {
        return WindowRuleField::title;
    }
    if(key == "class" || key == "instance")
    {
        return WindowRuleField::class_name;
    }
    if(key == "process" || key == "exe" || key == "app_id")
    {
        return WindowRuleField::process_name;
    }
    return std::nullopt;
}

[[nodiscard]] std::expected<WindowCriterion, ConfigParseError> compile_criterion(
    std::size_t line,
    std::string_view key,
    std::string value
)
{
    const auto field = parse_rule_field(key);
    if(!field)
    {
        return std::unexpected{config_error(
            line,
            ErrorCode::unsupported_command,
            "unsupported window criterion: " + std::string{key}
        )};
    }

    WindowTextMatch match{WindowTextMatch::exact};
    if(value == ".*")
    {
        match = WindowTextMatch::any;
        value.clear();
    }
    else
    {
        const bool prefix_wildcard = value.starts_with(".*");
        const bool suffix_wildcard = value.ends_with(".*");
        if(prefix_wildcard)
        {
            value.erase(0, 2);
        }
        if(suffix_wildcard)
        {
            value.erase(value.size() - 2);
        }
        if(prefix_wildcard && suffix_wildcard)
        {
            match = WindowTextMatch::contains;
        }
        else if(prefix_wildcard)
        {
            match = WindowTextMatch::suffix;
        }
        else if(suffix_wildcard)
        {
            match = WindowTextMatch::prefix;
        }
    }

    for(const char character : value)
    {
        if(is_regex_metacharacter(character))
        {
            return std::unexpected{config_error(
                line,
                ErrorCode::unsupported_command,
                "unsupported regex metacharacter in window criterion"
            )};
        }
    }

    return WindowCriterion{
        .field = *field,
        .match = match,
        .pattern = std::move(value),
    };
}

[[nodiscard]] std::expected<std::string, ConfigParseError> parse_criteria_value(
    std::string_view text,
    std::size_t line,
    std::size_t& index
)
{
    if(index >= text.size())
    {
        return std::unexpected{
            config_error(line, ErrorCode::config_parse_error, "window criterion requires a value")
        };
    }

    std::string value;
    if(text[index] != '"')
    {
        while(index < text.size() && !is_space(text[index]))
        {
            value.push_back(text[index]);
            ++index;
        }
        return value;
    }

    ++index;
    while(index < text.size())
    {
        const char character = text[index];
        if(character == '"')
        {
            ++index;
            break;
        }
        if(character == '\\' && index + 1 < text.size())
        {
            value.push_back(text[index + 1]);
            index += 2;
            continue;
        }
        value.push_back(character);
        ++index;
    }
    return value;
}

[[nodiscard]] std::expected<std::vector<WindowCriterion>, ConfigParseError> parse_criteria(
    std::string_view text,
    std::size_t line
)
{
    std::vector<WindowCriterion> criteria;
    std::size_t index = 0;
    while(index < text.size())
    {
        while(index < text.size() && is_space(text[index]))
        {
            ++index;
        }
        if(index >= text.size())
        {
            break;
        }

        const std::size_t key_begin = index;
        while(index < text.size() && text[index] != '=' && !is_space(text[index]))
        {
            ++index;
        }
        const auto key = text.substr(key_begin, index - key_begin);
        while(index < text.size() && is_space(text[index]))
        {
            ++index;
        }
        if(key.empty() || index >= text.size() || text[index] != '=')
        {
            return std::unexpected{config_error(
                line,
                ErrorCode::config_parse_error,
                "window criterion requires key=value"
            )};
        }
        ++index;
        while(index < text.size() && is_space(text[index]))
        {
            ++index;
        }

        auto value = parse_criteria_value(text, line, index);
        if(!value)
        {
            return std::unexpected{value.error()};
        }
        auto criterion = compile_criterion(line, key, std::move(*value));
        if(!criterion)
        {
            return std::unexpected{criterion.error()};
        }
        criteria.push_back(std::move(*criterion));
    }

    if(criteria.empty())
    {
        return std::unexpected{
            config_error(line, ErrorCode::config_parse_error, "window criteria must not be empty")
        };
    }
    return criteria;
}

struct CriteriaAndAction final
{
    std::string_view criteria;
    std::string_view action;
};

[[nodiscard]] std::expected<CriteriaAndAction, ConfigParseError> split_criteria_and_action(
    std::string_view text,
    std::size_t line
)
{
    text = trim(text);
    if(text.empty() || text.front() != '[')
    {
        return std::unexpected{config_error(
            line,
            ErrorCode::config_parse_error,
            "window rule requires a criteria block"
        )};
    }

    bool quoted = false;
    bool escaped = false;
    for(std::size_t index = 1; index < text.size(); ++index)
    {
        const char character = text[index];
        if(escaped)
        {
            escaped = false;
            continue;
        }
        if(character == '\\')
        {
            escaped = true;
            continue;
        }
        if(character == '"')
        {
            quoted = !quoted;
            continue;
        }
        if(character == ']' && !quoted)
        {
            return CriteriaAndAction{
                .criteria = text.substr(1, index - 1),
                .action = trim(text.substr(index + 1)),
            };
        }
    }

    return std::unexpected{
        config_error(line, ErrorCode::config_parse_error, "unterminated window criteria block")
    };
}

[[nodiscard]] bool is_supported_for_window_command(const Command& command)
{
    return std::holds_alternative<FloatingCommand>(command)
        || std::holds_alternative<MoveContainerToWorkspaceCommand>(command)
        || std::holds_alternative<BorderCommand>(command);
}

[[nodiscard]] std::expected<WindowRule, ConfigParseError> parse_for_window_rule(
    std::string_view text,
    std::size_t line
)
{
    auto split = split_criteria_and_action(text, line);
    if(!split)
    {
        return std::unexpected{split.error()};
    }
    if(split->action.empty())
    {
        return std::unexpected{
            config_error(line, ErrorCode::config_parse_error, "for_window requires a command")
        };
    }

    auto criteria = parse_criteria(split->criteria, line);
    if(!criteria)
    {
        return std::unexpected{criteria.error()};
    }
    auto command = parse_command(split->action);
    if(!command)
    {
        return std::unexpected{ConfigParseError{
            .line = line,
            .error = command.error(),
        }};
    }
    if(!is_supported_for_window_command(*command))
    {
        return std::unexpected{config_error(
            line,
            ErrorCode::unsupported_command,
            "unsupported for_window command: " + std::string{split->action}
        )};
    }
    return WindowRule{
        .criteria = std::move(*criteria),
        .command = *std::move(command),
    };
}

[[nodiscard]] std::expected<WindowRule, ConfigParseError> parse_assign_rule(
    std::string_view text,
    std::size_t line
)
{
    auto split = split_criteria_and_action(text, line);
    if(!split)
    {
        return std::unexpected{split.error()};
    }

    auto criteria = parse_criteria(split->criteria, line);
    if(!criteria)
    {
        return std::unexpected{criteria.error()};
    }

    if(!starts_with_keyword(split->action, "workspace"))
    {
        return std::unexpected{config_error(
            line,
            ErrorCode::unsupported_command,
            "assign only supports workspace targets"
        )};
    }
    auto workspace = remainder_after_keyword(split->action, "workspace");
    if(starts_with_keyword(workspace, "number"))
    {
        workspace = remainder_after_keyword(workspace, "number");
    }
    if(workspace.empty())
    {
        return std::unexpected{config_error(
            line,
            ErrorCode::config_parse_error,
            "assign workspace target must not be empty"
        )};
    }

    return WindowRule{
        .criteria = std::move(*criteria),
        .command = Command{MoveContainerToWorkspaceCommand{
            .workspace_name = std::string{workspace},
        }},
    };
}

[[nodiscard]] std::expected<void, ConfigParseError> apply_gaps_directive(
    Config& config,
    std::string_view text,
    std::size_t line
)
{
    const auto split = split_first_word(text);
    if(!split)
    {
        return std::unexpected{
            config_error(line, ErrorCode::config_parse_error, "gaps requires a target and value")
        };
    }

    if(const auto value = parse_non_negative_int(split->first))
    {
        if(!split->second.empty())
        {
            return std::unexpected{config_error(
                line,
                ErrorCode::unsupported_command,
                "unsupported gaps directive: " + std::string{text}
            )};
        }
        config.layout_options.inner_gap = *value;
        return {};
    }

    const auto value = parse_non_negative_int(split->second);
    if(!value)
    {
        return std::unexpected{config_error(
            line,
            ErrorCode::config_parse_error,
            "gaps value must be a non-negative integer"
        )};
    }
    if(split->first == "inner")
    {
        config.layout_options.inner_gap = *value;
        return {};
    }
    if(split->first == "outer")
    {
        config.layout_options.outer_gap = *value;
        return {};
    }

    return std::unexpected{config_error(
        line,
        ErrorCode::unsupported_command,
        "unsupported gaps target: " + std::string{split->first}
    )};
}

[[nodiscard]] std::expected<void, ConfigParseError> apply_border_directive(
    Config& config,
    std::string_view text,
    std::size_t line
)
{
    const auto split = split_first_word(text);
    if(!split)
    {
        return std::unexpected{
            config_error(line, ErrorCode::config_parse_error, "default_border requires a style")
        };
    }

    // Sway grammar: `default_border <normal|none|pixel> [<N>]`. `normal`
    // and `pixel` accept an optional width (default 2 to match Sway);
    // `none` rejects a width so a stray number is flagged loudly. The
    // style is stored alongside the width so the runtime can act on
    // both bits independently -- legacy versions of this parser
    // collapsed normal/pixel into the same width-only state and the
    // backend had no way to know whether to strip native chrome.
    if(split->first == "none")
    {
        if(!split->second.empty())
        {
            return std::unexpected{config_error(
                line,
                ErrorCode::unsupported_command,
                "default_border none does not accept a width"
            )};
        }
        config.layout_options.border_style = core::BorderStyle::none;
        config.layout_options.border_width = 0;
        return {};
    }
    if(split->first == "normal" || split->first == "pixel")
    {
        const auto style =
            split->first == "normal" ? core::BorderStyle::normal : core::BorderStyle::pixel;
        int width = 2;
        if(!split->second.empty())
        {
            const auto parsed_width = parse_non_negative_int(split->second);
            if(!parsed_width)
            {
                return std::unexpected{config_error(
                    line,
                    ErrorCode::config_parse_error,
                    "default_border " + std::string{split->first}
                        + " width must be a non-negative integer"
                )};
            }
            width = *parsed_width;
        }
        config.layout_options.border_style = style;
        config.layout_options.border_width = width;
        return {};
    }

    return std::unexpected{config_error(
        line,
        ErrorCode::unsupported_command,
        "unsupported default_border style: " + std::string{split->first}
    )};
}

/// Parses `<width> x <height>` into a pair, treating any non-positive
/// component as "no limit" (encoded as 0 in `LayoutOptions`).
[[nodiscard]] std::optional<std::pair<int, int>> parse_size_pair(std::string_view text) noexcept
{
    try
    {
        auto x_position = text.find('x');
        if(x_position == std::string_view::npos)
        {
            return std::nullopt;
        }
        const auto width_text = trim(text.substr(0, x_position));
        const auto height_text = trim(text.substr(x_position + 1));
        int width = 0;
        int height = 0;
        auto width_result =
            std::from_chars(width_text.data(), width_text.data() + width_text.size(), width);
        auto height_result =
            std::from_chars(height_text.data(), height_text.data() + height_text.size(), height);
        if(width_result.ec != std::errc{} || height_result.ec != std::errc{}
           || width_result.ptr != width_text.data() + width_text.size()
           || height_result.ptr != height_text.data() + height_text.size())
        {
            return std::nullopt;
        }
        width = std::max(width, 0);
        height = std::max(height, 0);
        return std::pair{width, height};
    }
    catch(...)
    {
        return std::nullopt;
    }
}

[[nodiscard]] std::expected<void, ConfigParseError> apply_floating_size_directive(
    Config& config,
    std::string_view text,
    std::size_t line,
    bool is_minimum
)
{
    const auto size = parse_size_pair(trim(text));
    if(!size)
    {
        return std::unexpected{config_error(
            line,
            ErrorCode::config_parse_error,
            std::string{is_minimum ? "floating_minimum_size" : "floating_maximum_size"}
                + " requires '<width> x <height>'"
        )};
    }
    if(is_minimum)
    {
        config.layout_options.floating_minimum_width = size->first;
        config.layout_options.floating_minimum_height = size->second;
    }
    else
    {
        config.layout_options.floating_maximum_width = size->first;
        config.layout_options.floating_maximum_height = size->second;
    }
    return {};
}

[[nodiscard]] std::expected<void, ConfigParseError> apply_client_focused_directive(
    Config& config,
    std::string_view text,
    std::size_t line
)
{
    // Sway grammar: `client.focused <border> <bg> <text> <indicator>
    // [<child_border>]`. Yucca only renders the focus rectangle
    // (Sway's `child_border`), so we pull `child_border` when present
    // and fall back to `border` otherwise -- matching Sway's own
    // fallback for older themes that omit the fifth color. The other
    // three Sway colors (background, text, indicator) have no
    // corresponding render target in Yucca and are accepted-but-
    // ignored so existing Sway themes load cleanly; we don't warn-
    // diagnose them here because the parser path has no diagnostics
    // channel, but the canonical config docs call out the constraint.
    std::array<core::Color, 5> colors{};
    std::size_t consumed = 0;
    auto remainder = text;
    while(consumed < colors.size())
    {
        const auto split = split_first_word(remainder);
        if(!split)
        {
            break;
        }
        const auto color = parse_hex_color(split->first);
        if(!color)
        {
            return std::unexpected{config_error(
                line,
                ErrorCode::config_parse_error,
                "client.focused color #" + std::to_string(consumed + 1)
                    + " must be #rrggbb hex: " + std::string{split->first}
            )};
        }
        colors[consumed] = *color;
        ++consumed;
        remainder = split->second;
    }
    if(consumed < 4)
    {
        return std::unexpected{config_error(
            line,
            ErrorCode::config_parse_error,
            "client.focused requires 4 or 5 #rrggbb colors"
            " (border background text indicator [child_border])"
        )};
    }
    if(!trim(remainder).empty())
    {
        return std::unexpected{config_error(
            line,
            ErrorCode::config_parse_error,
            "client.focused accepts at most 5 colors;"
            " unexpected trailing token: "
                + std::string{trim(remainder)}
        )};
    }
    // child_border (index 4) overrides border (index 0) for the focus
    // rectangle; when only 4 colors are provided, fall back to border.
    config.layout_options.focused_border_color = consumed == 5 ? colors[4] : colors[0];
    return {};
}

[[nodiscard]] std::expected<void, ConfigParseError> apply_floating_modifier_directive(
    Config& config,
    std::string_view text,
    std::size_t line
)
{
    const auto split = split_first_word(text);
    if(!split || split->first.empty())
    {
        return std::unexpected{config_error(
            line,
            ErrorCode::config_parse_error,
            "floating_modifier requires a modifier name"
        )};
    }
    // The optional 'normal' / 'inverse' suffix is accepted for config
    // compatibility but not yet consumed; the runtime has no floating
    // mouse backend to honor it.
    if(!split->second.empty() && split->second != "normal" && split->second != "inverse")
    {
        return std::unexpected{config_error(
            line,
            ErrorCode::unsupported_command,
            "unsupported floating_modifier suffix: " + std::string{split->second}
        )};
    }
    config.floating_modifier = std::string{split->first};
    return {};
}

[[nodiscard]] std::string lookup_variable(
    std::string_view name,
    const std::vector<ConfigVariable>& variables
)
{
    for(const auto& variable : variables)
    {
        if(variable.name == name)
        {
            return variable.value;
        }
    }
    return std::string{name};
}

[[nodiscard]] std::string expand_variables(
    std::string_view text,
    const std::vector<ConfigVariable>& variables
)
{
    std::string expanded;
    for(std::size_t index = 0; index < text.size();)
    {
        if(text[index] != '$')
        {
            expanded.push_back(text[index]);
            ++index;
            continue;
        }

        std::size_t end_index = index + 1;
        while(end_index < text.size() && is_variable_character(text[end_index]))
        {
            ++end_index;
        }
        const auto variable_name = text.substr(index, end_index - index);
        expanded += lookup_variable(variable_name, variables);
        index = end_index;
    }
    return expanded;
}

[[nodiscard]] std::optional<std::string> parse_mode_header(std::string_view line)
{
    if(line.empty() || !starts_with_keyword(line, "mode") || line.back() != '{')
    {
        return std::nullopt;
    }

    auto mode_name = trim(line.substr(4, line.size() - 5));
    if(mode_name.size() >= 2 && mode_name.front() == '"' && mode_name.back() == '"')
    {
        mode_name.remove_prefix(1);
        mode_name.remove_suffix(1);
    }
    if(mode_name.empty())
    {
        return std::nullopt;
    }
    return std::string{mode_name};
}

} // namespace

namespace
{

[[nodiscard]] std::string lower_ascii_copy(std::string_view text)
{
    std::string lowered;
    lowered.reserve(text.size());
    for(const char character : text)
    {
        lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
    }
    return lowered;
}

[[nodiscard]] bool match_text(
    std::string_view value,
    std::string_view pattern,
    WindowTextMatch match,
    bool case_sensitive
)
{
    std::string lowered_value;
    std::string lowered_pattern;
    if(!case_sensitive)
    {
        lowered_value = lower_ascii_copy(value);
        lowered_pattern = lower_ascii_copy(pattern);
        value = lowered_value;
        pattern = lowered_pattern;
    }

    switch(match)
    {
        case WindowTextMatch::any:
            return true;
        case WindowTextMatch::exact:
            return value == pattern;
        case WindowTextMatch::prefix:
            return value.starts_with(pattern);
        case WindowTextMatch::suffix:
            return value.ends_with(pattern);
        case WindowTextMatch::contains:
            return value.contains(pattern);
    }
    return false;
}

[[nodiscard]] std::string_view criterion_value(
    const WindowFacts& facts,
    WindowRuleField field
) noexcept
{
    switch(field)
    {
        case WindowRuleField::title:
            return facts.title;
        case WindowRuleField::class_name:
            return facts.class_name;
        case WindowRuleField::process_name:
            return facts.process_name;
    }
    return {};
}

} // namespace

bool window_rule_matches(const WindowRule& rule, const WindowFacts& facts)
{
    return std::ranges::all_of(
        rule.criteria,
        [&](const WindowCriterion& criterion)
        {
            const bool case_sensitive = criterion.field == WindowRuleField::title;
            return match_text(
                criterion_value(facts, criterion.field),
                criterion.pattern,
                criterion.match,
                case_sensitive
            );
        }
    );
}

namespace
{

struct ParseState final
{
    Config config;
    std::string active_mode{"default"};
    bool inside_mode = false;
};

struct LineSlice final
{
    std::string_view line;
    std::string_view rest;
};

// take_line uses `string_view::substr` at positions proven valid by the
// preceding `find('\n')`: `newline` is either `npos` (early-returned) or
// strictly less than `text.size()`, so neither `substr(0, newline)` nor
// `substr(newline + 1)` can throw `std::out_of_range`. clang-tidy's
// bugprone-exception-escape can't see that proof.
// NOLINTNEXTLINE(bugprone-exception-escape)
[[nodiscard]] LineSlice take_line(std::string_view text) noexcept
{
    const auto newline = text.find('\n');
    if(newline == std::string_view::npos)
    {
        return LineSlice{.line = text, .rest = {}};
    }
    return LineSlice{
        .line = text.substr(0, newline),
        .rest = text.substr(newline + 1),
    };
}

using DirectiveHandler = std::expected<void, ConfigParseError> (*)(
    ParseState& state,
    std::string_view full_line,
    std::string_view rest,
    std::size_t line_number
);

struct Directive final
{
    std::string_view keyword;
    DirectiveHandler handler;
};

[[nodiscard]] std::expected<void, ConfigParseError> handle_set(
    ParseState& state,
    std::string_view /*full_line*/,
    std::string_view rest,
    std::size_t line_number
)
{
    const auto split = split_first_word(rest);
    if(!split || split->first.empty() || split->second.empty())
    {
        return std::unexpected{config_error(
            line_number,
            ErrorCode::config_parse_error,
            "set requires a variable name and value"
        )};
    }
    state.config.variables.push_back(
        ConfigVariable{
            .name = std::string{split->first},
            .value = std::string{split->second},
        }
    );
    return {};
}

[[nodiscard]] std::expected<void, ConfigParseError> handle_bindsym(
    ParseState& state,
    std::string_view /*full_line*/,
    std::string_view rest,
    std::size_t line_number
)
{
    const auto split = split_first_word(rest);
    if(!split || split->first.empty() || split->second.empty())
    {
        return std::unexpected{config_error(
            line_number,
            ErrorCode::config_parse_error,
            "bindsym requires a key and command"
        )};
    }
    const auto command_text = expand_variables(split->second, state.config.variables);
    auto command = parse_command(command_text);
    if(!command)
    {
        return std::unexpected{ConfigParseError{
            .line = line_number,
            .error = command.error(),
        }};
    }
    state.config.bindings.push_back(
        KeyBinding{
            .mode = state.active_mode,
            .key = expand_variables(split->first, state.config.variables),
            .command = *std::move(command),
        }
    );
    return {};
}

[[nodiscard]] std::expected<void, ConfigParseError> handle_exec(
    ParseState& state,
    std::string_view full_line,
    std::string_view /*rest*/,
    std::size_t line_number
)
{
    auto command = parse_command(full_line);
    if(!command)
    {
        return std::unexpected{ConfigParseError{
            .line = line_number,
            .error = command.error(),
        }};
    }
    state.config.startup_commands.push_back(*std::move(command));
    return {};
}

[[nodiscard]] std::expected<void, ConfigParseError> handle_for_window(
    ParseState& state,
    std::string_view /*full_line*/,
    std::string_view rest,
    std::size_t line_number
)
{
    auto rule = parse_for_window_rule(expand_variables(rest, state.config.variables), line_number);
    if(!rule)
    {
        return std::unexpected{rule.error()};
    }
    state.config.window_rules.push_back(std::move(*rule));
    return {};
}

[[nodiscard]] std::expected<void, ConfigParseError> handle_assign(
    ParseState& state,
    std::string_view /*full_line*/,
    std::string_view rest,
    std::size_t line_number
)
{
    auto rule = parse_assign_rule(expand_variables(rest, state.config.variables), line_number);
    if(!rule)
    {
        return std::unexpected{rule.error()};
    }
    state.config.window_rules.push_back(std::move(*rule));
    return {};
}

/// Adapter for the `m_apply*` family that all take
/// `(Config&, std::string_view, std::size_t)` and return
/// `expected<void, ConfigParseError>`. Lets gaps / default_border /
/// client.focused / floating_modifier reuse the same handler shape
/// without per-directive boilerplate.
template<auto Apply>
[[nodiscard]] std::expected<void, ConfigParseError> handle_expanded_config_directive(
    ParseState& state,
    std::string_view /*full_line*/,
    std::string_view rest,
    std::size_t line_number
)
{
    return Apply(state.config, expand_variables(rest, state.config.variables), line_number);
}

[[nodiscard]] std::expected<void, ConfigParseError> handle_floating_min_size(
    ParseState& state,
    std::string_view /*full_line*/,
    std::string_view rest,
    std::size_t line_number
)
{
    return apply_floating_size_directive(
        state.config,
        expand_variables(rest, state.config.variables),
        line_number,
        /*is_minimum=*/true
    );
}

[[nodiscard]] std::expected<void, ConfigParseError> handle_floating_max_size(
    ParseState& state,
    std::string_view /*full_line*/,
    std::string_view rest,
    std::size_t line_number
)
{
    return apply_floating_size_directive(
        state.config,
        expand_variables(rest, state.config.variables),
        line_number,
        /*is_minimum=*/false
    );
}

/// The full Yucca config grammar in declaration order. `exec_always`
/// precedes `exec` so prefix-greedy match resolves the longer keyword
/// first (`starts_with_keyword` matches on a full token boundary, but
/// keeping longer-first ordering makes the precedence visible at the
/// call site rather than relying on the helper's word-boundary check).
constexpr std::array<Directive, 12> directives{{
    Directive{.keyword = "set", .handler = &handle_set},
    Directive{.keyword = "bindsym", .handler = &handle_bindsym},
    Directive{.keyword = "exec_always", .handler = &handle_exec},
    Directive{.keyword = "exec", .handler = &handle_exec},
    Directive{.keyword = "for_window", .handler = &handle_for_window},
    Directive{.keyword = "assign", .handler = &handle_assign},
    Directive{
        .keyword = "gaps",
        .handler = &handle_expanded_config_directive<apply_gaps_directive>,
    },
    Directive{
        .keyword = "default_border",
        .handler = &handle_expanded_config_directive<apply_border_directive>,
    },
    Directive{
        .keyword = "client.focused",
        .handler = &handle_expanded_config_directive<apply_client_focused_directive>,
    },
    Directive{.keyword = "floating_minimum_size", .handler = &handle_floating_min_size},
    Directive{.keyword = "floating_maximum_size", .handler = &handle_floating_max_size},
    Directive{
        .keyword = "floating_modifier",
        .handler = &handle_expanded_config_directive<apply_floating_modifier_directive>,
    },
}};

/// Walks the directive table and invokes the first handler whose
/// keyword matches. Returns true on a successful dispatch, false when
/// no directive matched (the caller surfaces that as
/// `unsupported_command`), or an error from the handler itself.
[[nodiscard]] std::expected<bool, ConfigParseError> dispatch_directive(
    ParseState& state,
    std::string_view line,
    std::size_t line_number
)
{
    for(const auto& directive : directives)
    {
        if(!starts_with_keyword(line, directive.keyword))
        {
            continue;
        }
        const auto rest = remainder_after_keyword(line, directive.keyword);
        auto result = directive.handler(state, line, rest, line_number);
        if(!result)
        {
            return std::unexpected{result.error()};
        }
        return true;
    }
    return false;
}

[[nodiscard]] std::expected<void, ConfigParseError> open_mode_block(
    ParseState& state,
    std::string name,
    std::size_t line_number
)
{
    if(state.inside_mode)
    {
        return std::unexpected{config_error(
            line_number,
            ErrorCode::config_parse_error,
            "nested mode blocks are not supported"
        )};
    }
    state.inside_mode = true;
    state.active_mode = std::move(name);
    return {};
}

[[nodiscard]] std::expected<void, ConfigParseError> close_mode_block(
    ParseState& state,
    std::size_t line_number
)
{
    if(!state.inside_mode)
    {
        return std::unexpected{
            config_error(line_number, ErrorCode::config_parse_error, "unexpected mode block close")
        };
    }
    state.inside_mode = false;
    state.active_mode = "default";
    return {};
}

} // namespace

std::expected<Config, ConfigParseError> parse_config(std::string_view text)
{
    ParseState state;
    std::size_t line_number = 0;

    while(!text.empty())
    {
        ++line_number;
        auto [line, rest_text] = take_line(text);
        text = rest_text;
        line = trim(line);

        if(line.empty() || line.front() == '#')
        {
            continue;
        }

        if(line == "}")
        {
            if(auto closed = close_mode_block(state, line_number); !closed)
            {
                return std::unexpected{closed.error()};
            }
            continue;
        }

        if(auto mode_name = parse_mode_header(line))
        {
            if(auto opened = open_mode_block(state, std::move(*mode_name), line_number); !opened)
            {
                return std::unexpected{opened.error()};
            }
            continue;
        }

        auto handled = dispatch_directive(state, line, line_number);
        if(!handled)
        {
            return std::unexpected{handled.error()};
        }
        if(!*handled)
        {
            return std::unexpected{config_error(
                line_number,
                ErrorCode::unsupported_command,
                "unsupported config directive: " + std::string{line}
            )};
        }
    }

    if(state.inside_mode)
    {
        return std::unexpected{
            config_error(line_number, ErrorCode::config_parse_error, "unterminated mode block")
        };
    }

    return std::move(state.config);
}

} // namespace yucca::config
