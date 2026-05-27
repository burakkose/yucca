#include "yucca/runtime/controller_support.hpp"

#include "yucca/core/classification.hpp"
#include "yucca/core/command.hpp"
#include "yucca/core/error.hpp"
#include "yucca/core/types.hpp"
#include "yucca/platform/backend.hpp"

#include <algorithm>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "yucca/config/config.hpp"
#include "yucca/runtime/config_loader.hpp"

namespace yucca::runtime::detail
{

RuntimeError make_error(core::ErrorCode code, std::string message)
{
    return RuntimeError{.code = code, .message = std::move(message)};
}

core::Rect selected_work_area(
    std::span<const platform::MonitorSnapshot> monitors,
    core::Rect fallback
)
{
    const auto primary = std::ranges::find_if(
        monitors,
        [](const platform::MonitorSnapshot& monitor)
        {
            return monitor.primary && monitor.work_area.is_valid();
        }
    );
    if(primary != monitors.end())
    {
        return primary->work_area;
    }

    const auto valid = std::ranges::find_if(
        monitors,
        [](const platform::MonitorSnapshot& monitor)
        {
            return monitor.work_area.is_valid();
        }
    );
    return valid == monitors.end() ? fallback : valid->work_area;
}

bool command_is_reload_startup(const core::Command& command)
{
    const auto* exec = std::get_if<core::ExecCommand>(&command);
    return exec != nullptr && exec->always;
}

bool command_is_initial_startup(const core::Command& command)
{
    return std::holds_alternative<core::ExecCommand>(command);
}

namespace
{

[[nodiscard]] std::optional<std::string_view> workspace_name_for(
    const core::Command& command
) noexcept
{
    if(const auto* workspace = std::get_if<core::WorkspaceCommand>(&command);
       workspace != nullptr && workspace->selector == core::WorkspaceSelector::named
       && !workspace->name.empty())
    {
        return workspace->name;
    }
    if(const auto* move = std::get_if<core::MoveContainerToWorkspaceCommand>(&command);
       move != nullptr && !move->workspace_name.empty())
    {
        return move->workspace_name;
    }
    return std::nullopt;
}

void append_unique_workspace_name(std::vector<std::string>& names, std::string_view name)
{
    const auto duplicate = std::ranges::any_of(
        names,
        [&](const std::string& existing)
        {
            return existing == name;
        }
    );
    if(!duplicate)
    {
        names.emplace_back(name);
    }
}

void apply_rule_command(WindowInsertionPlan& plan, const core::Command& command)
{
    if(const auto* floating = std::get_if<core::FloatingCommand>(&command))
    {
        switch(floating->mode)
        {
            case core::ToggleMode::toggle:
                plan.floating = !plan.floating;
                break;
            case core::ToggleMode::enable:
                plan.floating = true;
                break;
            case core::ToggleMode::disable:
                plan.floating = false;
                break;
        }
        return;
    }

    if(const auto* border = std::get_if<core::BorderCommand>(&command))
    {
        plan.border_style_override = border->style;
        plan.border_width_override = border->width;
        return;
    }

    if(const auto* workspace = std::get_if<core::MoveContainerToWorkspaceCommand>(&command))
    {
        plan.workspace_name = workspace->workspace_name;
    }
}

} // namespace

std::vector<std::string> configured_workspace_names(const config::Config& config)
{
    std::vector<std::string> names;
    names.reserve(config.bindings.size() + config.window_rules.size());
    for(const auto& binding : config.bindings)
    {
        if(const auto name = workspace_name_for(binding.command))
        {
            append_unique_workspace_name(names, *name);
        }
    }
    for(const auto& rule : config.window_rules)
    {
        if(const auto name = workspace_name_for(rule.command))
        {
            append_unique_workspace_name(names, *name);
        }
    }
    return names;
}

std::optional<std::string_view> initial_workspace_name(const config::Config& config) noexcept
{
    const auto match = std::ranges::find_if(
        config.bindings,
        [](const config::KeyBinding& binding)
        {
            const auto* workspace = std::get_if<core::WorkspaceCommand>(&binding.command);
            return workspace != nullptr && workspace->selector == core::WorkspaceSelector::named
                && !workspace->name.empty();
        }
    );
    if(match == config.bindings.end())
    {
        return std::nullopt;
    }
    return std::get<core::WorkspaceCommand>(match->command).name;
}

WindowInsertionPlan insertion_plan_for(
    const config::Config& config,
    const core::WindowFacts& facts,
    bool default_floating
)
{
    WindowInsertionPlan plan{
        .floating = default_floating,
        .workspace_name = std::nullopt,
        .border_style_override = std::nullopt,
        .border_width_override = std::nullopt,
    };
    for(const auto& rule : config.window_rules)
    {
        if(config::window_rule_matches(rule, facts))
        {
            apply_rule_command(plan, rule.command);
        }
    }
    return plan;
}

std::vector<platform::HotkeyBinding> unique_hotkey_bindings(
    std::span<const config::KeyBinding> bindings,
    std::string_view current_mode
)
{
    std::vector<platform::HotkeyBinding> hotkeys;
    hotkeys.reserve(bindings.size());
    for(const auto& binding : bindings)
    {
        if(binding.mode != current_mode)
        {
            continue;
        }
        const auto duplicate = std::ranges::any_of(
            hotkeys,
            [&](const platform::HotkeyBinding& registered)
            {
                return registered.key == binding.key;
            }
        );
        if(!duplicate)
        {
            hotkeys.push_back(
                platform::HotkeyBinding{
                    .key = binding.key,
                    .allow_repeat = false,
                }
            );
        }
    }
    return hotkeys;
}

std::optional<core::Command> command_for_binding(
    std::span<const config::KeyBinding> bindings,
    std::string_view current_mode,
    std::string_view key
)
{
    const auto binding = std::ranges::find_if(
        bindings,
        [&](const config::KeyBinding& candidate)
        {
            return candidate.mode == current_mode && candidate.key == key;
        }
    );
    if(binding == bindings.end())
    {
        return std::nullopt;
    }
    return binding->command;
}

} // namespace yucca::runtime::detail
