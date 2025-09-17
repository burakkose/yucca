#pragma once

#include "yucca/core/error.hpp"

#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "yucca/config/config.hpp"

namespace yucca::runtime
{

struct RuntimeError final
{
    core::ErrorCode code{core::ErrorCode::invalid_argument};
    std::string message;
};

struct LoadedConfig final
{
    config::Config config;
    std::filesystem::path path;
    bool defaulted{false};
};

struct ConfigEnvironment final
{
    std::optional<std::filesystem::path> app_data;
    std::optional<std::filesystem::path> user_profile;
    std::optional<std::filesystem::path> xdg_config_home;
    std::optional<std::filesystem::path> home;
};

[[nodiscard]] std::string default_config_text();

[[nodiscard]] std::vector<std::filesystem::path> default_config_paths(
    const ConfigEnvironment& environment
);

[[nodiscard]] std::vector<std::filesystem::path> default_config_paths();

[[nodiscard]] std::expected<LoadedConfig, RuntimeError> load_config_from_paths(
    const std::optional<std::filesystem::path>& requested_path,
    std::span<const std::filesystem::path> default_paths
);

[[nodiscard]] std::expected<LoadedConfig, RuntimeError> load_config_from_paths(
    const std::optional<std::filesystem::path>& requested_path,
    std::span<const std::filesystem::path> default_paths,
    std::string_view fallback_config_text
);

[[nodiscard]] std::expected<LoadedConfig, RuntimeError> load_config(
    const std::optional<std::filesystem::path>& requested_path
);

} // namespace yucca::runtime
