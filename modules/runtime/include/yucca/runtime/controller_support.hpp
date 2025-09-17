#pragma once

#include "yucca/core/classification.hpp"
#include "yucca/core/command.hpp"
#include "yucca/core/error.hpp"
#include "yucca/core/types.hpp"
#include "yucca/platform/backend.hpp"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "yucca/config/config.hpp"
#include "yucca/runtime/config_loader.hpp"

namespace yucca::runtime::detail
{

inline constexpr auto default_mode = "default";

struct WindowInsertionPlan final
{
    bool floating{false};
    std::optional<std::string> workspace_name;
    /// Per-window border override matched from a `for_window` rule with
    /// a `border` action. `std::nullopt` means "use engine default".
    std::optional<core::BorderStyle> border_style_override;
    /// Width companion for `border_style_override`. `std::nullopt`
    /// means "use engine default width". Combined with the style during
    /// engine insertion to populate the `ManagedWindow::m_border*_override`
    /// fields.
    std::optional<int> border_width_override;
};

[[nodiscard]] RuntimeError make_error(core::ErrorCode code, std::string message);

[[nodiscard]] core::Rect selected_work_area(
    std::span<const platform::MonitorSnapshot> monitors,
    core::Rect fallback
);

[[nodiscard]] bool command_is_reload_startup(const core::Command& command);

[[nodiscard]] bool command_is_initial_startup(const core::Command& command);

[[nodiscard]] std::vector<std::string> configured_workspace_names(const config::Config& config);

[[nodiscard]] std::optional<std::string_view> initial_workspace_name(
    const config::Config& config
) noexcept;

[[nodiscard]] WindowInsertionPlan insertion_plan_for(
    const config::Config& config,
    const core::WindowFacts& facts,
    bool default_floating
);

[[nodiscard]] std::vector<platform::HotkeyBinding> unique_hotkey_bindings(
    std::span<const config::KeyBinding> bindings,
    std::string_view current_mode
);

[[nodiscard]] std::optional<core::Command> command_for_binding(
    std::span<const config::KeyBinding> bindings,
    std::string_view current_mode,
    std::string_view key
);

} // namespace yucca::runtime::detail
