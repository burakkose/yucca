#pragma once

/// @file
/// Small helpers shared across runtime-driving tests: building
/// `RuntimeOptions`, writing/cleaning up temporary config files, and locating
/// items inside enumerable spans without repeating range boilerplate.
///
/// All helpers are header-only so they can be reused by any test binary that
/// links `yucca::test_support`.

#include "yucca/core/classification.hpp"
#include "yucca/core/layout.hpp"
#include "yucca/core/types.hpp"
#include "yucca/platform/backend.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "yucca/runtime/controller.hpp"

namespace yucca::tests
{

/// Returns a synthetic `WindowFacts` value matching the heuristics
/// `yucca::core::classify_window` accepts as a normal alt-tabbable window.
[[nodiscard]] inline yucca::core::WindowFacts normal_window_facts(std::string title)
{
    return yucca::core::WindowFacts{
        .visible = true,
        .has_parent = false,
        .has_owner = false,
        .tool_window = false,
        .app_window = false,
        .alt_tab_window = true,
        .cloaked = false,
        .no_activate = false,
        .minimized = false,
        .process_name = "app.exe",
        .class_name = "AppWindow",
        .title = std::move(title),
    };
}

/// Returns a path in the system temp directory with the test-friendly suffix
/// `.conf`. Callers are responsible for removing the file when done; the
/// `unique_config_path` -> `write_config` -> drive -> remove pattern keeps
/// each test self-contained.
[[nodiscard]] inline std::filesystem::path unique_config_path(std::string_view name)
{
    auto path = std::filesystem::temp_directory_path();
    path /= std::string{name} + ".conf";
    return path;
}

/// Writes the provided UTF-8 text to `path`, creating parent directories as
/// needed.
inline void write_config(const std::filesystem::path& path, std::string_view text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output{path};
    output << text;
}

/// Removes a file ignoring errors; safe to call on cleanup paths where
/// non-existence is acceptable.
inline void remove_quietly(const std::filesystem::path& path) noexcept
{
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
}

/// Returns the default test work area (a generous 1000x500 region offset to
/// catch off-by-origin bugs).
[[nodiscard]] inline yucca::core::Rect default_test_work_area() noexcept
{
    return yucca::core::Rect{10, 20, 1000, 500};
}

/// Builds a `RuntimeOptions` targeting a single explicit config path.
[[nodiscard]] inline yucca::runtime::RuntimeOptions options_for(const std::filesystem::path& path)
{
    return yucca::runtime::RuntimeOptions{
        .config_path = path,
        .config_search_paths = std::nullopt,
        .fallback_work_area = yucca::core::Rect{0, 0, 800, 600},
        .run_startup_commands = true,
        .strict_tiling = false,
    };
}

/// Builds a `RuntimeOptions` using a list of default-resolved search paths.
[[nodiscard]] inline yucca::runtime::RuntimeOptions options_with_search_paths(
    std::vector<std::filesystem::path> paths
)
{
    return yucca::runtime::RuntimeOptions{
        .config_path = std::nullopt,
        .config_search_paths = std::move(paths),
        .fallback_work_area = yucca::core::Rect{0, 0, 800, 600},
        .run_startup_commands = true,
        .strict_tiling = false,
    };
}

/// Returns the first workspace matching `name`, or `nullptr` if no match.
[[nodiscard]] inline const yucca::core::Workspace* find_workspace(
    std::span<const yucca::core::Workspace> workspaces,
    std::string_view name
)
{
    for(const auto& workspace : workspaces)
    {
        if(workspace.name == name)
        {
            return &workspace;
        }
    }
    return nullptr;
}

/// Returns the first placement targeting `window`, or `nullptr` if no match.
[[nodiscard]] inline const yucca::core::Placement* find_placement(
    std::span<const yucca::core::Placement> placements,
    yucca::core::WindowId window
)
{
    const auto found = std::ranges::find_if(
        placements,
        [window](const yucca::core::Placement& placement)
        {
            return placement.window == window;
        }
    );
    return found == placements.end() ? nullptr : &*found;
}

/// Returns the first synced workspace snapshot named `name`, or `nullptr` if
/// no match.
[[nodiscard]] inline const yucca::platform::WorkspaceDesktopSnapshot* find_synced_workspace(
    std::span<const yucca::platform::WorkspaceDesktopSnapshot> workspaces,
    std::string_view name
)
{
    const auto found = std::ranges::find_if(
        workspaces,
        [name](const yucca::platform::WorkspaceDesktopSnapshot& workspace)
        {
            return workspace.name == name;
        }
    );
    return found == workspaces.end() ? nullptr : &*found;
}

/// Returns true when `window` is in `windows`.
[[nodiscard]] inline bool contains_window(
    std::span<const yucca::core::WindowId> windows,
    yucca::core::WindowId window
) noexcept
{
    return std::ranges::find(windows, window) != windows.end();
}

} // namespace yucca::tests
