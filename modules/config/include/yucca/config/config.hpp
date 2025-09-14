#pragma once

#include "yucca/core/classification.hpp"
#include "yucca/core/command.hpp"
#include "yucca/core/error.hpp"
#include "yucca/core/types.hpp"

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace yucca::config
{

/// Named variable from a Sway/i3-like config file.
struct ConfigVariable final
{
    std::string name;
    std::string value;
};

/// Keybinding mapped to a typed command in a binding mode.
struct KeyBinding final
{
    std::string mode;
    std::string key;
    core::Command command;
};

/// Window fact selected by a Sway/i3-like criteria entry.
enum class WindowRuleField : std::uint8_t
{
    title,
    class_name,
    process_name,
};

/// Fast literal criteria subset accepted for Sway/i3-like rule values.
enum class WindowTextMatch : std::uint8_t
{
    exact,
    prefix,
    suffix,
    contains,
    any,
};

/// One key=value predicate inside a window criteria block.
struct WindowCriterion final
{
    WindowRuleField field{WindowRuleField::title};
    WindowTextMatch match{WindowTextMatch::exact};
    std::string pattern;
};

/// Typed rule derived from a for_window or assign directive.
struct WindowRule final
{
    std::vector<WindowCriterion> criteria;
    core::Command command;
};

/// Parsed first-slice configuration.
struct Config final
{
    std::vector<ConfigVariable> variables;
    std::vector<KeyBinding> bindings;
    std::vector<core::Command> startup_commands;
    std::vector<WindowRule> window_rules;
    core::LayoutOptions layout_options;
    /// Modifier key (e.g., "Mod4") used by mouse drag/resize on floating
    /// windows. Stored for config compatibility; Yucca's strict-tiling
    /// runtime ignores it until a floating-window mouse backend lands.
    std::string floating_modifier;
};

/// Parses the supported Sway/i3-like config subset.
[[nodiscard]] std::expected<Config, core::ConfigParseError> parse_config(std::string_view text);

/// Returns true when all rule criteria match backend-collected facts.
[[nodiscard]] bool window_rule_matches(const WindowRule& rule, const core::WindowFacts& facts);

} // namespace yucca::config
