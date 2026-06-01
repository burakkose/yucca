#include "yucca/runtime/config_loader.hpp"

#include "yucca/core/error.hpp"

#include <cstddef>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "yucca/config/config.hpp"

#ifdef _WIN32
    #define NOMINMAX
    #define WIN32_LEAN_AND_MEAN
    #include <algorithm>

    #include <minwindef.h>
    #include <processenv.h>
#endif

namespace yucca::runtime
{
namespace
{

[[nodiscard]] std::optional<std::filesystem::path> path_if_not_empty(
    const std::optional<std::filesystem::path>& path
)
{
    if(!path || path->empty())
    {
        return std::nullopt;
    }
    return path;
}

#ifdef _WIN32
[[nodiscard]] std::wstring ascii_to_wide(std::string_view text)
{
    std::wstring result;
    result.reserve(text.size());
    std::ranges::transform(
        text,
        std::back_inserter(result),
        [](char character)
        {
            return static_cast<wchar_t>(character);
        }
    );
    return result;
}

[[nodiscard]] std::optional<std::filesystem::path> environment_path(std::string_view name)
{
    const auto wide_name = ascii_to_wide(name);
    const DWORD required = GetEnvironmentVariableW(wide_name.c_str(), nullptr, 0);
    if(required == 0)
    {
        return std::nullopt;
    }

    std::wstring value(static_cast<std::size_t>(required), L'\0');
    const DWORD written = GetEnvironmentVariableW(wide_name.c_str(), value.data(), required);
    if(written != 0)
    {
        value.resize(static_cast<std::size_t>(written));
    }
    return written == 0 ? std::nullopt : path_if_not_empty(std::filesystem::path{value});
}
#else
[[nodiscard]] std::optional<std::string> linux_initial_environment_value(std::string_view name)
{
    std::ifstream environment{"/proc/self/environ", std::ios::binary};
    std::string contents{
        std::istreambuf_iterator<char>{environment},
        std::istreambuf_iterator<char>{}
    };
    const std::string prefix{name};
    std::size_t offset = 0;
    while(offset < contents.size())
    {
        const auto end = contents.find('\0', offset);
        const auto entry_end = end == std::string::npos ? contents.size() : end;
        const std::string_view entry{contents.data() + offset, entry_end - offset};
        if(entry.starts_with(prefix) && entry.size() > prefix.size() && entry[prefix.size()] == '=')
        {
            return std::string{entry.substr(prefix.size() + 1U)};
        }
        offset = end == std::string::npos ? contents.size() : end + 1U;
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<std::filesystem::path> environment_path(std::string_view name)
{
    const auto value = linux_initial_environment_value(name);
    if(!value || value->empty())
    {
        return std::nullopt;
    }
    return std::filesystem::path{*value};
}
#endif

[[nodiscard]] RuntimeError make_error(core::ErrorCode code, std::string message)
{
    return RuntimeError{.code = code, .message = std::move(message)};
}

[[nodiscard]] std::expected<std::string, RuntimeError> read_text_file(
    const std::filesystem::path& path
)
{
    if(!std::filesystem::is_regular_file(path))
    {
        return std::unexpected{make_error(
            core::ErrorCode::invalid_argument,
            "config path is not a regular file: " + path.string()
        )};
    }

    const std::ifstream input{path, std::ios::binary};
    if(!input)
    {
        return std::unexpected{
            make_error(core::ErrorCode::invalid_argument, "failed to open config: " + path.string())
        };
    }

    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

[[nodiscard]] std::expected<config::Config, RuntimeError> parse_config_text(
    std::string_view text,
    const std::filesystem::path& path
)
{
    auto parsed = config::parse_config(text);
    if(parsed)
    {
        return *std::move(parsed);
    }

    return std::unexpected{make_error(
        parsed.error().error.code,
        path.empty() ? "default config line " + std::to_string(parsed.error().line) + ": "
                           + parsed.error().error.message
                     : path.string() + ':' + std::to_string(parsed.error().line) + ": "
                           + parsed.error().error.message
    )};
}

} // namespace

std::string default_config_text()
{
    return R"(# yucca default Sway/i3-grammar starter config
# Mod1 = Left Alt. Mod4 = Win is intentionally avoided because the
# Windows shell owns most Win+letter / Win+number shortcuts and
# capturing them would require a low-level keyboard hook.
set $mod Mod1
set $ws1 1:Main
set $ws2 2:Internet
set $ws3 3:Code
set $ws4 4:Doc
set $ws5 5:Work
set $ws6 6:Other

# Launchers and lifecycle
bindsym $mod+Ctrl+t exec wt
bindsym $mod+Shift+q kill
bindsym $mod+Ctrl+Shift+c reload
bindsym $mod+Ctrl+Shift+r reload

# Focus — arrows (Sway/i3 default) plus vim-style h/j/k/l (matches
# glazewm and komorebi so muscle memory carries over either way).
bindsym $mod+Left focus left
bindsym $mod+Down focus down
bindsym $mod+Up focus up
bindsym $mod+Right focus right
bindsym $mod+h focus left
bindsym $mod+j focus down
bindsym $mod+k focus up
bindsym $mod+l focus right

# Move — arrows plus h/j/k/l, same convention.
bindsym $mod+Shift+Left move left
bindsym $mod+Shift+Down move down
bindsym $mod+Shift+Up move up
bindsym $mod+Shift+Right move right
bindsym $mod+Shift+h move left
bindsym $mod+Shift+j move down
bindsym $mod+Shift+k move up
bindsym $mod+Shift+l move right

# Splits. Sway/i3 uses $mod+h for split h, but $mod+h is now focus
# left; horizontal split lives on $mod+b like glazewm does.
bindsym $mod+b split h
bindsym $mod+v split v

# Layouts
bindsym $mod+e layout splith
bindsym $mod+w layout tabbed
bindsym $mod+s layout stacked
bindsym $mod+f fullscreen toggle

# Workspaces
bindsym $mod+Ctrl+Left workspace prev
bindsym $mod+Ctrl+Right workspace next
bindsym $mod+1 workspace $ws1
bindsym $mod+2 workspace $ws2
bindsym $mod+3 workspace $ws3
bindsym $mod+4 workspace $ws4
bindsym $mod+5 workspace $ws5
bindsym $mod+6 workspace $ws6

bindsym $mod+Shift+1 move container to workspace $ws1
bindsym $mod+Shift+2 move container to workspace $ws2
bindsym $mod+Shift+3 move container to workspace $ws3
bindsym $mod+Shift+4 move container to workspace $ws4
bindsym $mod+Shift+5 move container to workspace $ws5
bindsym $mod+Shift+6 move container to workspace $ws6

mode "resize" {
    bindsym Left resize shrink width 10 px
    bindsym Down resize shrink height 10 px
    bindsym Up resize grow height 10 px
    bindsym Right resize grow width 10 px
    bindsym h resize shrink width 10 px
    bindsym j resize shrink height 10 px
    bindsym k resize grow height 10 px
    bindsym l resize grow width 10 px
    bindsym Return mode default
    bindsym Escape mode default
}

bindsym $mod+Shift+r mode "resize"
)";
}

std::vector<std::filesystem::path> default_config_paths()
{
    return default_config_paths(
        ConfigEnvironment{
            .app_data = environment_path("APPDATA"),
            .user_profile = environment_path("USERPROFILE"),
            .xdg_config_home = environment_path("XDG_CONFIG_HOME"),
            .home = environment_path("HOME"),
        }
    );
}

std::vector<std::filesystem::path> default_config_paths(const ConfigEnvironment& environment)
{
    std::vector<std::filesystem::path> paths;
    paths.reserve(4);

    if(const auto app_data = path_if_not_empty(environment.app_data))
    {
        paths.push_back(*app_data / "yucca" / "config");
    }
    if(const auto user_profile = path_if_not_empty(environment.user_profile))
    {
        paths.push_back(*user_profile / ".config" / "yucca" / "config");
    }
    if(const auto xdg_config_home = path_if_not_empty(environment.xdg_config_home))
    {
        paths.push_back(*xdg_config_home / "yucca" / "config");
    }
    if(const auto home = path_if_not_empty(environment.home))
    {
        paths.push_back(*home / ".config" / "yucca" / "config");
    }

    return paths;
}

std::expected<LoadedConfig, RuntimeError> load_config_from_paths(
    const std::optional<std::filesystem::path>& requested_path,
    std::span<const std::filesystem::path> default_paths
)
{
    return load_config_from_paths(requested_path, default_paths, default_config_text());
}

std::expected<LoadedConfig, RuntimeError> load_config_from_paths(
    const std::optional<std::filesystem::path>& requested_path,
    std::span<const std::filesystem::path> default_paths,
    std::string_view fallback_config_text
)
{
    if(requested_path)
    {
        auto text = read_text_file(*requested_path);
        if(!text)
        {
            return std::unexpected{text.error()};
        }
        auto parsed = parse_config_text(*text, *requested_path);
        if(!parsed)
        {
            return std::unexpected{parsed.error()};
        }
        return LoadedConfig{
            .config = *std::move(parsed),
            .path = *requested_path,
            .defaulted = false,
        };
    }

    for(const auto& path : default_paths)
    {
        if(!std::filesystem::exists(path))
        {
            continue;
        }
        auto text = read_text_file(path);
        if(!text)
        {
            return std::unexpected{text.error()};
        }
        auto parsed = parse_config_text(*text, path);
        if(!parsed)
        {
            return std::unexpected{parsed.error()};
        }
        return LoadedConfig{
            .config = *std::move(parsed),
            .path = path,
            .defaulted = false,
        };
    }

    auto parsed = parse_config_text(fallback_config_text, {});
    if(!parsed)
    {
        return std::unexpected{parsed.error()};
    }
    return LoadedConfig{
        .config = *std::move(parsed),
        .path = {},
        .defaulted = true,
    };
}

std::expected<LoadedConfig, RuntimeError> load_config(
    const std::optional<std::filesystem::path>& requested_path
)
{
    const auto paths = default_config_paths();
    return load_config_from_paths(requested_path, paths);
}

} // namespace yucca::runtime
