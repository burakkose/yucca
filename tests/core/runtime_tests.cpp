#include "yucca/core/classification.hpp"
#include "yucca/core/command.hpp"
#include "yucca/core/error.hpp"
#include "yucca/core/event.hpp"
#include "yucca/core/layout.hpp"
#include "yucca/core/types.hpp"
#include "yucca/platform/backend.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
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
    #include <fileapi.h>
    #include <handleapi.h>
    #include <winnt.h>
#endif

#include "test_support.hpp"
#include "yucca/runtime/config_loader.hpp"
#include "yucca/runtime/controller.hpp"
#include "yucca/runtime/controller_support.hpp"

using namespace yucca::core;
using namespace yucca::config;
using namespace yucca::platform;
using namespace yucca::runtime;

namespace
{

constexpr WindowId first_runtime_window{101};
constexpr WindowId second_runtime_window{102};
constexpr WindowId third_runtime_window{103};
constexpr Rect runtime_work_area{10, 20, 1000, 500};

[[nodiscard]] WindowFacts normal_window(std::string title)
{
    return WindowFacts{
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

struct FakeBackendState final
{
    std::vector<NativeWindowSnapshot> windows{
        NativeWindowSnapshot{
            .id = first_runtime_window,
            .facts = normal_window("one"),
            .workspace_hint = std::nullopt
        },
        NativeWindowSnapshot{
            .id = second_runtime_window,
            .facts = normal_window("two"),
            .workspace_hint = std::nullopt
        },
    };
    std::vector<MonitorSnapshot> monitors{
        MonitorSnapshot{
            .id = MonitorId{1},
            .work_area = runtime_work_area,
            .primary = true,
        },
    };
    std::vector<HotkeyBinding> registered_hotkeys;
    std::vector<WorkspaceDesktopSnapshot> synced_workspaces;
    std::vector<std::vector<WorkspaceDesktopSnapshot>> synced_workspace_batches;
    std::vector<Placement> applied_placements;
    std::vector<std::vector<Placement>> applied_layout_batches;
    std::vector<std::string> call_log;
    std::vector<WindowId> focused_windows;
    std::vector<WindowId> killed_windows;
    std::vector<std::string> launched_processes;
    std::vector<Event> queued_events;
    std::vector<WindowId> next_sync_failed_window_moves;
    bool fail_next_registration{false};
    bool fail_hotkey_backend{false};
    bool fail_monitors{false};
    bool fail_windows{false};
    bool fail_workspace_sync{false};
    bool fail_poll{false};
    bool fail_layout{false};
    bool partial_layout_failure{false};
    bool fail_focus{false};
    bool fail_kill{false};
    bool fail_process{false};
    bool last_layout_force{false};
    Color last_focus_border_color{.red = 255, .green = 0, .blue = 0};
    int apply_layout_count{};
    int enumerate_windows_count{};
    int enumerate_monitors_count{};
    int native_workspace_query_count{};
};

class FakeBackend final
{
public:
    [[nodiscard]] FakeBackendState& state() noexcept
    {
        return m_state;
    }

    [[nodiscard]] const FakeBackendState& state() const noexcept
    {
        return m_state;
    }

    [[nodiscard]] std::expected<std::vector<NativeWindowSnapshot>, BackendError> enumerate_windows()
    {
        ++m_state.enumerate_windows_count;
        if(m_state.fail_windows)
        {
            return std::unexpected{BackendError{
                .code = ErrorCode::invalid_argument,
                .message = "window enumeration failed",
            }};
        }
        return m_state.windows;
    }

    [[nodiscard]] std::expected<std::vector<MonitorSnapshot>, BackendError> enumerate_monitors()
    {
        ++m_state.enumerate_monitors_count;
        if(m_state.fail_monitors)
        {
            return std::unexpected{BackendError{
                .code = ErrorCode::invalid_argument,
                .message = "monitor enumeration failed",
            }};
        }
        return m_state.monitors;
    }

    [[nodiscard]] std::expected<std::vector<HotkeyRegistrationResult>, BackendError>
    register_hotkeys(std::span<const HotkeyBinding> bindings)
    {
        if(m_state.fail_hotkey_backend)
        {
            return std::unexpected{BackendError{
                .code = ErrorCode::invalid_argument,
                .message = "hotkey backend failed",
            }};
        }
        m_state.registered_hotkeys.assign(bindings.begin(), bindings.end());
        std::vector<HotkeyRegistrationResult> results;
        results.reserve(bindings.size());
        for(const auto& binding : bindings)
        {
            results.push_back(
                HotkeyRegistrationResult{
                    .key = binding.key,
                    .registered = !m_state.fail_next_registration,
                    .message = m_state.fail_next_registration ? "conflict" : "",
                }
            );
        }
        m_state.fail_next_registration = false;
        return results;
    }

    [[nodiscard]] std::expected<std::vector<Event>, BackendError> poll_events()
    {
        if(m_state.fail_poll)
        {
            return std::unexpected{BackendError{
                .code = ErrorCode::invalid_argument,
                .message = "poll failed",
            }};
        }
        auto events = std::move(m_state.queued_events);
        m_state.queued_events.clear();
        return events;
    }

    [[nodiscard]] std::expected<WorkspaceSyncReport, BackendError> sync_workspaces(
        std::span<const WorkspaceDesktopSnapshot> workspaces
    )
    {
        m_state.call_log.emplace_back("sync");
        m_state.synced_workspaces.assign(workspaces.begin(), workspaces.end());
        m_state.synced_workspace_batches.emplace_back(workspaces.begin(), workspaces.end());
        if(m_state.fail_workspace_sync)
        {
            return std::unexpected{BackendError{
                .code = ErrorCode::invalid_argument,
                .message = "workspace sync failed",
            }};
        }
        WorkspaceSyncReport report{
            .failed_window_moves = std::move(m_state.next_sync_failed_window_moves),
        };
        m_state.next_sync_failed_window_moves.clear();
        return report;
    }

    [[nodiscard]] static std::expected<std::optional<std::string>, BackendError>
    current_native_workspace(
        std::span<const WorkspaceDesktopSnapshot> /*workspaces*/
    )
    {
        return std::optional<std::string>{};
    }

    [[nodiscard]] std::expected<std::optional<std::string>, BackendError>
    native_workspace_for_window(WindowId window)
    {
        ++m_state.native_workspace_query_count;
        const auto snapshot = std::ranges::find(m_state.windows, window, &NativeWindowSnapshot::id);
        return snapshot == m_state.windows.end() ? std::optional<std::string>{}
                                                 : snapshot->workspace_hint;
    }

    [[nodiscard]] std::expected<std::vector<PlacementResult>, BackendError> apply_layout(
        std::span<const Placement> placements,
        LayoutApplyOptions options
    )
    {
        m_state.call_log.emplace_back("apply");
        ++m_state.apply_layout_count;
        m_state.last_layout_force = options.force;
        m_state.last_focus_border_color = options.focus_border_color;
        if(m_state.fail_layout)
        {
            return std::unexpected{BackendError{
                .code = ErrorCode::invalid_argument,
                .message = "layout failed",
            }};
        }
        m_state.applied_placements.assign(placements.begin(), placements.end());
        m_state.applied_layout_batches.emplace_back(placements.begin(), placements.end());
        std::vector<PlacementResult> results;
        results.reserve(placements.size());
        for(const auto& placement : placements)
        {
            results.push_back(
                PlacementResult{
                    .window = placement.window,
                    .applied = !m_state.partial_layout_failure,
                    .message = m_state.partial_layout_failure ? "blocked" : "",
                }
            );
        }
        return results;
    }

    [[nodiscard]] std::expected<void, BackendError> focus_window(WindowId window)
    {
        if(m_state.fail_focus)
        {
            return std::unexpected{BackendError{
                .code = ErrorCode::invalid_argument,
                .message = "focus failed",
            }};
        }
        m_state.focused_windows.push_back(window);
        return {};
    }

    [[nodiscard]] std::expected<void, BackendError> kill_window(WindowId window)
    {
        if(m_state.fail_kill)
        {
            return std::unexpected{BackendError{
                .code = ErrorCode::invalid_argument,
                .message = "kill failed",
            }};
        }
        m_state.killed_windows.push_back(window);
        return {};
    }

    [[nodiscard]] std::expected<void, BackendError> run_process(std::string_view command_line)
    {
        if(m_state.fail_process)
        {
            return std::unexpected{BackendError{
                .code = ErrorCode::invalid_argument,
                .message = "process failed",
            }};
        }
        m_state.launched_processes.emplace_back(command_line);
        return {};
    }

private:
    FakeBackendState m_state;
};

#ifdef _WIN32
class ExclusiveFileLock final
{
public:
    explicit ExclusiveFileLock(const std::filesystem::path& path) :
        m_handle{CreateFileW(
            path.c_str(),
            GENERIC_READ,
            0,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr
        )}
    {
    }

    ExclusiveFileLock(const ExclusiveFileLock&) = delete;
    ExclusiveFileLock& operator=(const ExclusiveFileLock&) = delete;
    ExclusiveFileLock(ExclusiveFileLock&&) = delete;
    ExclusiveFileLock& operator=(ExclusiveFileLock&&) = delete;

    ~ExclusiveFileLock()
    {
        if(valid())
        {
            static_cast<void>(CloseHandle(m_handle));
        }
    }

    [[nodiscard]] bool valid() const noexcept
    {
        return m_handle != INVALID_HANDLE_VALUE;
    }

private:
    HANDLE m_handle{INVALID_HANDLE_VALUE};
};
#endif

[[nodiscard]] std::filesystem::path unique_config_path(std::string_view name)
{
    auto path = std::filesystem::temp_directory_path();
    path /= std::string{name} + ".conf";
    return path;
}

void write_config(const std::filesystem::path& path, std::string_view text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output{path};
    output << text;
}

[[nodiscard]] RuntimeOptions options_for(const std::filesystem::path& path)
{
    return RuntimeOptions{
        .config_path = path,
        .config_search_paths = {},
        .fallback_work_area = Rect{0, 0, 800, 600},
        .run_startup_commands = true,
    };
}

[[nodiscard]] RuntimeOptions options_with_search_paths(std::vector<std::filesystem::path> paths)
{
    return RuntimeOptions{
        .config_path = std::nullopt,
        .config_search_paths = std::move(paths),
        .fallback_work_area = Rect{0, 0, 800, 600},
        .run_startup_commands = true,
    };
}

[[nodiscard]] const Workspace* find_workspace(
    std::span<const Workspace> workspaces,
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

[[nodiscard]] const Placement* find_placement(
    std::span<const Placement> placements,
    WindowId window
)
{
    const auto found = std::ranges::find_if(
        placements,
        [window](const Placement& placement)
        {
            return placement.window == window;
        }
    );
    return found == placements.end() ? nullptr : &*found;
}

[[nodiscard]] const WorkspaceDesktopSnapshot* find_synced_workspace(
    std::span<const WorkspaceDesktopSnapshot> workspaces,
    std::string_view name
)
{
    const auto found = std::ranges::find_if(
        workspaces,
        [name](const WorkspaceDesktopSnapshot& workspace)
        {
            return workspace.name == name;
        }
    );
    return found == workspaces.end() ? nullptr : &*found;
}

[[nodiscard]] bool contains_window(std::span<const WindowId> windows, WindowId window) noexcept
{
    return std::ranges::find(windows, window) != windows.end();
}

} // namespace

YUCCA_TEST(config_loader_reports_explicit_missing_config)
{
    const auto missing_path = unique_config_path("yucca-missing-test");
    std::filesystem::remove(missing_path);

    const auto loaded = load_config(missing_path);
    YUCCA_EXPECT_TRUE(!loaded.has_value());
    YUCCA_EXPECT_EQ(loaded.error().code, ErrorCode::invalid_argument);

    const auto default_config = parse_config(default_config_text());
    YUCCA_EXPECT_TRUE(default_config.has_value());
    YUCCA_EXPECT_TRUE(!default_config->bindings.empty());
    YUCCA_EXPECT_EQ(default_config->variables.front().value, std::string_view{"Mod1"});
    YUCCA_EXPECT_TRUE(
        std::ranges::none_of(
            default_config->bindings,
            [](const KeyBinding& binding)
            {
                return command_name(binding.command) == std::string_view{"floating"};
            }
        )
    );
    YUCCA_EXPECT_TRUE(
        std::ranges::any_of(
            default_config->variables,
            [](const ConfigVariable& variable)
            {
                return variable.name == "$ws1" && variable.value == "1:Main";
            }
        )
    );
    YUCCA_EXPECT_TRUE(
        std::ranges::any_of(
            default_config->variables,
            [](const ConfigVariable& variable)
            {
                return variable.name == "$ws2" && variable.value == "2:Internet";
            }
        )
    );
    YUCCA_EXPECT_TRUE(
        std::ranges::any_of(
            default_config->variables,
            [](const ConfigVariable& variable)
            {
                return variable.name == "$ws3" && variable.value == "3:Code";
            }
        )
    );
}

YUCCA_TEST(config_loader_uses_default_paths_and_reports_parse_errors)
{
    const auto root = std::filesystem::temp_directory_path() / "yucca-default-config-test";
    const auto config_path = root / "yucca" / "config";
    write_config(config_path, "bindsym Mod4+Return exec terminal\n");

    const auto all_default_paths = default_config_paths(
        ConfigEnvironment{
            .app_data = root / "appdata",
            .user_profile = root / "profile",
            .xdg_config_home = root,
            .home = root / "home",
        }
    );
    YUCCA_EXPECT_EQ(all_default_paths.size(), std::size_t{4});
    YUCCA_EXPECT_EQ(all_default_paths[0], root / "appdata" / "yucca" / "config");
    YUCCA_EXPECT_EQ(all_default_paths[1], root / "profile" / ".config" / "yucca" / "config");

    const auto loaded = load_config_from_paths(
        std::nullopt,
        default_config_paths(
            ConfigEnvironment{
                .app_data = {},
                .user_profile = {},
                .xdg_config_home = root,
                .home = root / "home",
            }
        )
    );
    YUCCA_EXPECT_TRUE(loaded.has_value());
    YUCCA_EXPECT_TRUE(!loaded->defaulted);
    YUCCA_EXPECT_EQ(loaded->path, config_path);

    write_config(config_path, "not_a_directive\n");
    const auto invalid = load_config_from_paths(
        std::nullopt,
        default_config_paths(
            ConfigEnvironment{
                .app_data = {},
                .user_profile = {},
                .xdg_config_home = root,
                .home = root / "home",
            }
        )
    );
    YUCCA_EXPECT_TRUE(!invalid.has_value());
    YUCCA_EXPECT_EQ(invalid.error().code, ErrorCode::unsupported_command);

    const std::vector<std::filesystem::path> no_default_paths;
    const auto invalid_default =
        load_config_from_paths(std::nullopt, no_default_paths, "not_a_directive\n");
    YUCCA_EXPECT_TRUE(!invalid_default.has_value());
    YUCCA_EXPECT_EQ(invalid_default.error().code, ErrorCode::unsupported_command);

    std::filesystem::remove_all(root);
}

YUCCA_TEST(config_loader_falls_back_to_builtin_default_config)
{
    const auto root = std::filesystem::temp_directory_path() / "yucca-builtin-config-test";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);

    const auto loaded = load_config_from_paths(
        std::nullopt,
        default_config_paths(
            ConfigEnvironment{
                .app_data = {},
                .user_profile = {},
                .xdg_config_home = root / "xdg",
                .home = root / "home",
            }
        )
    );
    YUCCA_EXPECT_TRUE(loaded.has_value());
    YUCCA_EXPECT_TRUE(loaded->defaulted);
    YUCCA_EXPECT_TRUE(!loaded->config.bindings.empty());

    std::filesystem::remove_all(root);
}

YUCCA_TEST(config_loader_reports_parse_and_read_failures)
{
    const auto root = std::filesystem::temp_directory_path() / "yucca-config-error-test";
    const auto config_path = root / "config";
    std::filesystem::remove_all(root);
    write_config(config_path, "not_a_directive\n");

    const auto explicit_invalid = load_config(config_path);
    YUCCA_EXPECT_TRUE(!explicit_invalid.has_value());
    YUCCA_EXPECT_EQ(explicit_invalid.error().code, ErrorCode::unsupported_command);

    const auto directory_config = load_config(root);
    YUCCA_EXPECT_TRUE(!directory_config.has_value());
    YUCCA_EXPECT_EQ(directory_config.error().code, ErrorCode::invalid_argument);

    const auto unreadable_path = root / "unreadable.conf";
    write_config(unreadable_path, "bindsym Mod4+x exec x\n");
    const auto unreadable_config = [&]
    {
#ifdef _WIN32
        const ExclusiveFileLock lock{unreadable_path};
        YUCCA_EXPECT_TRUE(lock.valid());
        return load_config(unreadable_path);
#else
        std::filesystem::permissions(
            unreadable_path,
            std::filesystem::perms::none,
            std::filesystem::perm_options::replace
        );
        const auto config = load_config(unreadable_path);
        std::filesystem::permissions(
            unreadable_path,
            std::filesystem::perms::owner_all,
            std::filesystem::perm_options::replace
        );
        return config;
#endif
    }();
    YUCCA_EXPECT_TRUE(!unreadable_config.has_value());
    YUCCA_EXPECT_EQ(unreadable_config.error().code, ErrorCode::invalid_argument);

    const std::vector<std::filesystem::path> config_paths{config_path};
    const auto default_invalid = load_config_from_paths(std::nullopt, config_paths);
    YUCCA_EXPECT_TRUE(!default_invalid.has_value());
    YUCCA_EXPECT_EQ(default_invalid.error().code, ErrorCode::unsupported_command);

    const std::vector<std::filesystem::path> directory_paths{root};
    const auto default_directory = load_config_from_paths(std::nullopt, directory_paths);
    YUCCA_EXPECT_TRUE(!default_directory.has_value());
    YUCCA_EXPECT_EQ(default_directory.error().code, ErrorCode::invalid_argument);

    std::filesystem::remove_all(root);
}

YUCCA_TEST(runtime_initializes_registers_hotkeys_and_reconciles_windows)
{
    const auto config_path = unique_config_path("yucca-runtime-init-test");
    write_config(
        config_path,
        R"(set $mod Mod4
bindsym $mod+Return exec terminal
exec app-once
exec_always app-always
gaps inner 20
gaps outer 10
)"
    );

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};

    const auto initialized = controller.initialize();
    YUCCA_EXPECT_TRUE(initialized.has_value());
    YUCCA_EXPECT_EQ(backend.state().registered_hotkeys.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(backend.state().registered_hotkeys[0].key, std::string{"Mod4+Return"});
    YUCCA_EXPECT_TRUE(!backend.state().registered_hotkeys[0].allow_repeat);
    YUCCA_EXPECT_EQ(backend.state().launched_processes.size(), std::size_t{2});
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});
    YUCCA_EXPECT_EQ(backend.state().focused_windows.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(backend.state().focused_windows.front(), second_runtime_window);
    const Rect expected_first_placement{20, 30, 480, 480};
    YUCCA_EXPECT_EQ(backend.state().applied_placements.front().rectangle, expected_first_placement);
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(first_runtime_window));
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(second_runtime_window));
    YUCCA_EXPECT_TRUE(!controller.diagnostics().empty());

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_first_reconcile_admits_minimized_windows_then_defers_later_ones)
{
    const auto config_path = unique_config_path("yucca-runtime-startup-minimized-test");
    write_config(
        config_path,
        R"(set $mod Mod4
bindsym $mod+Return exec terminal
)"
    );

    // Daemon-startup scenario: the two pre-existing top-level
    // application windows are currently minimized to the taskbar.
    // The user expects them to be tiled the moment the daemon comes
    // up, not to stay parked in the taskbar until they manually
    // restore each one.
    FakeBackend backend;
    backend.state().windows[0].facts.minimized = true;
    backend.state().windows[1].facts.minimized = true;

    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};

    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(first_runtime_window));
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(second_runtime_window));
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});

    // A NEW minimized window discovered AFTER the first reconcile
    // must use the default policy: a brand-new iconic window is far
    // more likely "still loading metadata" than "user explicitly
    // wants tiled right now", so it defers to `pending` and the
    // ordinary `WindowMinimizedChangedEvent` flow takes over once
    // the window stabilises.
    backend.state().windows.push_back(
        NativeWindowSnapshot{
            .id = third_runtime_window,
            .facts =
                [&]
            {
                auto facts = normal_window("three");
                facts.minimized = true;
                return facts;
            }(),
            .workspace_hint = std::nullopt,
        }
    );
    backend.state().queued_events.emplace_back(ReconcileRequestedEvent{});
    YUCCA_EXPECT_TRUE(controller.run_once().has_value());
    YUCCA_EXPECT_TRUE(!controller.layout().is_managed(third_runtime_window));

    // Once the same window un-minimizes on its own, the next
    // reconcile classifies it normally and pulls it into the layout.
    backend.state().windows.back().facts.minimized = false;
    backend.state().queued_events.emplace_back(ReconcileRequestedEvent{});
    YUCCA_EXPECT_TRUE(controller.run_once().has_value());
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(third_runtime_window));

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_uses_built_in_config_when_search_paths_are_empty)
{
    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_with_search_paths({}), diagnostics};

    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    YUCCA_EXPECT_TRUE(diagnostics.str().contains("built-in default config"));
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string_view{"1:Main"});
    YUCCA_EXPECT_TRUE(find_workspace(controller.layout().workspaces(), "2:Internet") != nullptr);
    YUCCA_EXPECT_TRUE(!backend.state().registered_hotkeys.empty());
    YUCCA_EXPECT_TRUE(controller.reload_config().has_value());
}

YUCCA_TEST(runtime_applies_window_rules_during_reconcile)
{
    const auto config_path = unique_config_path("yucca-runtime-rules");
    write_config(
        config_path,
        R"(
for_window [title="one"] floating enable
assign [title="two"] workspace 3
)"
    );

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};

    const auto initialized = controller.initialize();
    YUCCA_EXPECT_TRUE(initialized.has_value());

    const Workspace* const workspace_one = find_workspace(controller.layout().workspaces(), "1");
    const Workspace* const workspace_three = find_workspace(controller.layout().workspaces(), "3");
    if(workspace_one == nullptr || workspace_three == nullptr)
    {
        YUCCA_EXPECT_TRUE(workspace_one != nullptr);
        YUCCA_EXPECT_TRUE(workspace_three != nullptr);
        return;
    }

    const Workspace& workspace_one_ref = *workspace_one;
    const Workspace& workspace_three_ref = *workspace_three;
    YUCCA_EXPECT_EQ(workspace_one_ref.windows.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(workspace_one_ref.windows.front().id, first_runtime_window);
    YUCCA_EXPECT_TRUE(workspace_one_ref.windows.front().floating);
    YUCCA_EXPECT_EQ(workspace_three_ref.windows.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(workspace_three_ref.windows.front().id, second_runtime_window);
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string_view{"1"});
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});
    YUCCA_EXPECT_TRUE(backend.state().applied_placements.front().visible);
    YUCCA_EXPECT_TRUE(!backend.state().applied_placements.back().visible);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_rule_insertion_plan_applies_toggle_modes_in_order)
{
    const auto config = parse_config(R"(
for_window [title="one"] floating toggle
for_window [title="one"] floating disable
)");
    YUCCA_EXPECT_TRUE(config.has_value());

    const auto plan =
        yucca::runtime::detail::insertion_plan_for(*config, normal_window("one"), false);
    YUCCA_EXPECT_TRUE(!plan.floating);
}

YUCCA_TEST(runtime_rule_insertion_plan_captures_border_overrides)
{
    const auto config = parse_config(R"(
default_border pixel 2
for_window [title="bare"] border none
for_window [title="thick"] border pixel 8
for_window [title="native"] border normal
)");
    YUCCA_EXPECT_TRUE(config.has_value());

    const auto bare =
        yucca::runtime::detail::insertion_plan_for(*config, normal_window("bare"), false);
    YUCCA_EXPECT_TRUE(bare.border_style_override.has_value());
    if(bare.border_style_override.has_value())
    {
        YUCCA_EXPECT_TRUE(*bare.border_style_override == BorderStyle::none);
    }

    const auto thick =
        yucca::runtime::detail::insertion_plan_for(*config, normal_window("thick"), false);
    YUCCA_EXPECT_TRUE(thick.border_style_override.has_value());
    YUCCA_EXPECT_TRUE(thick.border_width_override.has_value());
    if(thick.border_style_override.has_value() && thick.border_width_override.has_value())
    {
        YUCCA_EXPECT_TRUE(*thick.border_style_override == BorderStyle::pixel);
        YUCCA_EXPECT_EQ(*thick.border_width_override, 8);
    }

    const auto native =
        yucca::runtime::detail::insertion_plan_for(*config, normal_window("native"), false);
    YUCCA_EXPECT_TRUE(native.border_style_override.has_value());
    if(native.border_style_override.has_value())
    {
        YUCCA_EXPECT_TRUE(*native.border_style_override == BorderStyle::normal);
    }

    // No matching rule -> no override; engine falls back to
    // LayoutOptions::border_style (which `default_border pixel 2`
    // already set on the config side).
    const auto unmatched =
        yucca::runtime::detail::insertion_plan_for(*config, normal_window("nothing"), false);
    YUCCA_EXPECT_TRUE(!unmatched.border_style_override.has_value());
    YUCCA_EXPECT_TRUE(config->layout_options.border_style == BorderStyle::pixel);
    YUCCA_EXPECT_EQ(config->layout_options.border_width, 2);
}

YUCCA_TEST(runtime_dispatches_hotkeys_to_focus_and_kill_effects)
{
    const auto config_path = unique_config_path("yucca-runtime-hotkey-test");
    write_config(
        config_path,
        R"(set $mod Mod4
bindsym $mod+l focus right
bindsym $mod+Shift+q kill
)"
    );

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    backend.state().focused_windows.clear();

    backend.state().queued_events.emplace_back(
        HotkeyPressedEvent{
            .binding = "Mod4+l",
            .foreground_window = std::nullopt,
        }
    );
    YUCCA_EXPECT_TRUE(controller.run_once().has_value());
    YUCCA_EXPECT_EQ(backend.state().focused_windows.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(backend.state().focused_windows[0], second_runtime_window);

    backend.state().queued_events.emplace_back(
        HotkeyPressedEvent{
            .binding = "Mod4+Shift+q",
            .foreground_window = std::nullopt,
        }
    );
    YUCCA_EXPECT_TRUE(controller.run_once().has_value());
    YUCCA_EXPECT_EQ(backend.state().killed_windows.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(backend.state().killed_windows[0], second_runtime_window);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_tabbed_focus_hotkey_applies_active_tab_before_native_focus)
{
    const auto config_path = unique_config_path("yucca-runtime-tabbed-focus-test");
    write_config(
        config_path,
        R"(bindsym Mod4+t layout tabbed
bindsym Mod4+h focus left
)"
    );

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod4+t",
                                  .foreground_window = std::nullopt,
                              }
                          )
                          .has_value());

    const int applies_before_focus = backend.state().apply_layout_count;
    backend.state().applied_placements.clear();
    backend.state().focused_windows.clear();
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod4+h",
                                  .foreground_window = std::nullopt,
                              }
                          )
                          .has_value());

    YUCCA_EXPECT_EQ(backend.state().apply_layout_count, applies_before_focus + 1);
    const auto* const first =
        find_placement(backend.state().applied_placements, first_runtime_window);
    const auto* const second =
        find_placement(backend.state().applied_placements, second_runtime_window);
    YUCCA_EXPECT_TRUE(first != nullptr);
    YUCCA_EXPECT_TRUE(second != nullptr);
    if(first != nullptr)
    {
        YUCCA_EXPECT_TRUE(first->visible);
        YUCCA_EXPECT_TRUE(first->focused);
        YUCCA_EXPECT_TRUE(first->tab_bar.has_value());
        if(first->tab_bar)
        {
            YUCCA_EXPECT_EQ(first->tab_bar->active_index, std::uint16_t{0});
        }
    }
    if(second != nullptr)
    {
        YUCCA_EXPECT_TRUE(!second->visible);
        YUCCA_EXPECT_TRUE(!second->focused);
    }
    YUCCA_EXPECT_EQ(backend.state().focused_windows.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(backend.state().focused_windows.front(), first_runtime_window);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_dispatches_configured_workspace_hotkeys)
{
    const auto config_path = unique_config_path("yucca-runtime-workspace-hotkey-test");
    write_config(
        config_path,
        R"(set $mod Mod1
set $ws1 1:Main
set $ws2 2:Internet
bindsym $mod+1 workspace $ws1
bindsym $mod+2 workspace $ws2
bindsym $mod+Shift+2 move container to workspace $ws2
)"
    );

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string_view{"1:Main"});
    YUCCA_EXPECT_TRUE(!backend.state().synced_workspaces.empty());
    YUCCA_EXPECT_TRUE(backend.state().synced_workspaces.front().active);
    YUCCA_EXPECT_EQ(backend.state().synced_workspaces.front().name, std::string{"1:Main"});
    backend.state().call_log.clear();

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+Shift+2",
                                  .foreground_window = second_runtime_window,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string_view{"2:Internet"});
    const auto active_sync = std::ranges::find_if(
        backend.state().synced_workspaces,
        [](const WorkspaceDesktopSnapshot& workspace)
        {
            return workspace.active;
        }
    );
    YUCCA_EXPECT_TRUE(active_sync != backend.state().synced_workspaces.end());
    YUCCA_EXPECT_EQ(active_sync->name, std::string{"2:Internet"});
    YUCCA_EXPECT_TRUE(backend.state().call_log.size() >= 2U);
    YUCCA_EXPECT_EQ(backend.state().call_log[0], std::string{"sync"});
    YUCCA_EXPECT_EQ(backend.state().call_log[1], std::string{"apply"});
    YUCCA_EXPECT_EQ(backend.state().focused_windows.back(), second_runtime_window);
    YUCCA_EXPECT_TRUE(backend.state().last_layout_force);
    const Workspace* const internet =
        find_workspace(controller.layout().workspaces(), "2:Internet");
    YUCCA_EXPECT_TRUE(internet != nullptr);
    if(internet == nullptr)
    {
        return;
    }
    YUCCA_EXPECT_EQ(internet->windows.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(internet->windows.front().id, second_runtime_window);
    const auto* const main_sync =
        find_synced_workspace(backend.state().synced_workspaces, "1:Main");
    const auto* const internet_sync =
        find_synced_workspace(backend.state().synced_workspaces, "2:Internet");
    YUCCA_EXPECT_TRUE(main_sync != nullptr);
    YUCCA_EXPECT_TRUE(internet_sync != nullptr);
    YUCCA_EXPECT_TRUE(!contains_window(main_sync->windows, second_runtime_window));
    YUCCA_EXPECT_TRUE(contains_window(internet_sync->windows, second_runtime_window));
    YUCCA_EXPECT_TRUE(internet_sync->active);

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+2",
                                  .foreground_window = first_runtime_window,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string_view{"2:Internet"});
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});
    YUCCA_EXPECT_EQ(backend.state().applied_placements.front().window, second_runtime_window);
    YUCCA_EXPECT_TRUE(backend.state().applied_placements.front().visible);
    YUCCA_EXPECT_EQ(backend.state().applied_placements.back().window, first_runtime_window);
    YUCCA_EXPECT_TRUE(!backend.state().applied_placements.back().visible);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_workspace_round_trip_keeps_visibility_and_membership)
{
    const auto config_path = unique_config_path("yucca-runtime-workspace-round-trip-test");
    write_config(
        config_path,
        R"(set $mod Mod1
set $ws1 1:Main
set $ws2 2:Internet
bindsym $mod+1 workspace $ws1
bindsym $mod+2 workspace $ws2
bindsym $mod+Shift+2 move container to workspace $ws2
)"
    );

    FakeBackend backend;
    backend.state().windows.push_back(
        NativeWindowSnapshot{
            .id = third_runtime_window,
            .facts = normal_window("three"),
            .workspace_hint = std::nullopt,
        }
    );
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+Shift+2",
                                  .foreground_window = second_runtime_window,
                              }
                          )
                          .has_value());
    const auto* target_after_move =
        find_placement(backend.state().applied_placements, second_runtime_window);
    YUCCA_EXPECT_TRUE(target_after_move != nullptr);
    YUCCA_EXPECT_TRUE(target_after_move->visible);
    YUCCA_EXPECT_TRUE(target_after_move->focused);

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+1",
                                  .foreground_window = first_runtime_window,
                              }
                          )
                          .has_value());
    const auto* moved_on_source =
        find_placement(backend.state().applied_placements, second_runtime_window);
    const auto* first_on_source =
        find_placement(backend.state().applied_placements, first_runtime_window);
    YUCCA_EXPECT_TRUE(moved_on_source != nullptr);
    YUCCA_EXPECT_TRUE(first_on_source != nullptr);
    YUCCA_EXPECT_TRUE(!moved_on_source->visible);
    YUCCA_EXPECT_TRUE(first_on_source->visible);

    backend.state().applied_placements.clear();
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+2",
                                  .foreground_window = std::nullopt,
                              }
                          )
                          .has_value());
    const auto* moved_after_return =
        find_placement(backend.state().applied_placements, second_runtime_window);
    YUCCA_EXPECT_TRUE(moved_after_return != nullptr);
    YUCCA_EXPECT_TRUE(moved_after_return->visible);
    YUCCA_EXPECT_TRUE(moved_after_return->focused);

    const auto* const main_sync =
        find_synced_workspace(backend.state().synced_workspaces, "1:Main");
    const auto* const internet_sync =
        find_synced_workspace(backend.state().synced_workspaces, "2:Internet");
    YUCCA_EXPECT_TRUE(main_sync != nullptr);
    YUCCA_EXPECT_TRUE(internet_sync != nullptr);
    if(main_sync != nullptr && internet_sync != nullptr)
    {
        YUCCA_EXPECT_TRUE(contains_window(internet_sync->windows, second_runtime_window));
        YUCCA_EXPECT_TRUE(!contains_window(main_sync->windows, second_runtime_window));
        YUCCA_EXPECT_TRUE(internet_sync->active);
    }

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_pending_window_anchors_to_first_seen_workspace)
{
    // Reproduces the slow-launch bug: user is on workspace 3:Code, launches
    // an app, the app's window is pending (no title yet); user switches to
    // 1:Main while the app finishes loading; when the window finally
    // classifies as managed, Windows has placed it on the (now active)
    // 1:Main desktop. Without the anchor, Yucca would assign it to
    // 1:Main, surprising the user. With the anchor, the first-seen
    // workspace (3:Code) wins and `sync_workspaces` moves the OS window
    // back to its launch desktop.
    const auto config_path = unique_config_path("yucca-runtime-launch-anchor-test");
    write_config(
        config_path,
        R"(set $mod Mod1
set $ws1 1:Main
set $ws3 3:Code
bindsym $mod+1 workspace $ws1
bindsym $mod+3 workspace $ws3
)"
    );

    constexpr WindowId launching = WindowId{555};

    FakeBackend backend;
    backend.state().windows.clear();
    // Start on 3:Code so reconcile picks it as the active workspace.
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+3",
                                  .foreground_window = std::nullopt,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string{"3:Code"});

    // Slow-launching app appears as a pending window on 3:Code (no
    // title yet). workspace_hint matches the OS desktop.
    auto pending_facts = normal_window("");
    backend.state().windows.push_back(
        NativeWindowSnapshot{
            .id = launching,
            .facts = pending_facts,
            .workspace_hint = std::string{"3:Code"},
        }
    );
    YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
    // Still pending -> not yet in the engine, but we should have
    // recorded its intent.
    YUCCA_EXPECT_TRUE(!controller.layout().is_managed(launching));

    // User switches to 1:Main while the app keeps loading.
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+1",
                                  .foreground_window = std::nullopt,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string{"1:Main"});

    // App finishes loading: it now has a title (managed-eligible) and
    // Windows has moved it to the current active desktop (1:Main) as
    // is typical for slow-launching apps.
    backend.state().windows.front().facts.title = "rdp window";
    backend.state().windows.front().workspace_hint = std::string{"1:Main"};
    YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());

    // Engine should have anchored the window to 3:Code (the
    // first-seen workspace) NOT 1:Main (the current workspace_hint).
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(launching));
    const auto* code_sync = find_synced_workspace(backend.state().synced_workspaces, "3:Code");
    const auto* main_sync = find_synced_workspace(backend.state().synced_workspaces, "1:Main");
    YUCCA_EXPECT_TRUE(code_sync != nullptr);
    YUCCA_EXPECT_TRUE(main_sync != nullptr);
    if(code_sync != nullptr && main_sync != nullptr)
    {
        YUCCA_EXPECT_TRUE(contains_window(code_sync->windows, launching));
        YUCCA_EXPECT_TRUE(!contains_window(main_sync->windows, launching));
    }

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_auto_forgets_cloaked_window_on_active_workspace)
{
    // Regression: a managed window that becomes cloaked-by-shell
    // while on the active yucca workspace is a "leftover" -- the
    // canonical case is Explorer's OperationStatusWindow (file
    // operation progress dialog) which Explorer keeps alive in a
    // cloaked state after the operation completes and refuses to
    // close in response to WM_CLOSE. The reconcile loop should
    // notice the persistent cloaked-while-on-active state and forget
    // the window without user intervention, leaving the HWND alone
    // for Windows to manage. Windows on inactive workspaces are
    // EXPECTED to be cloaked (Windows cloaks inactive virtual
    // desktops' windows) and must NOT be auto-forgotten.
    const auto config_path = unique_config_path("yucca-runtime-auto-forget-cloaked-test");
    write_config(
        config_path,
        R"(set $mod Mod1
set $ws1 1:Main
set $ws2 2:Internet
bindsym $mod+1 workspace $ws1
bindsym $mod+2 workspace $ws2
)"
    );

    FakeBackend backend;
    backend.state().windows = {
        NativeWindowSnapshot{
            .id = first_runtime_window,
            .facts = normal_window("normal"),
            .workspace_hint = std::nullopt,
        },
        NativeWindowSnapshot{
            .id = second_runtime_window,
            .facts = normal_window("leftover"),
            .workspace_hint = std::nullopt,
        },
    };
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(first_runtime_window));
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(second_runtime_window));

    // One cloaked observation followed by a targeted uncloak must reset
    // recovery state. A later cloak gets a fresh grace interval.
    backend.state().windows[1].facts.cloaked = true;
    YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowDiscoveredEvent{
                                  .window = second_runtime_window,
                                  .facts = normal_window("leftover"),
                                  .workspace_hint = std::nullopt,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(second_runtime_window));

    // The second consecutive cloaked audit now crosses the debounce threshold.
    YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
    YUCCA_EXPECT_TRUE(!controller.layout().is_managed(second_runtime_window));
    YUCCA_EXPECT_TRUE(diagnostics.str().contains("auto-forgetting leftover"));
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(first_runtime_window));

    // Reset and verify the inverse: a cloaked window on an INACTIVE
    // workspace must NOT be auto-forgotten (workspaces on inactive
    // virtual desktops are routinely cloaked by Windows; that's
    // legitimate, not a leftover).
    backend.state().windows[1].facts.cloaked = false;
    YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(second_runtime_window));

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+2",
                                  .foreground_window = std::nullopt,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string{"2:Internet"});
    backend.state().windows[1].facts.cloaked = true;
    // first_runtime_window is now on inactive 1:Main and cloaked --
    // the heuristic must leave it alone.
    backend.state().windows[0].facts.cloaked = true;
    for(int i = 0; i < 15; ++i)
    {
        YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
    }
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(first_runtime_window));

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_auto_forgets_window_whose_hwnd_silently_ignores_kill)
{
    // When the user invokes `kill` on a managed window and the backend
    // call succeeds but the HWND is STILL alive several reconciles
    // later (the canonical case is Explorer's visible
    // `OperationStatusWindow` -- file-operation progress dialogs after
    // the operation completes silently ignore `WM_CLOSE`), the
    // reconciler must auto-forget the window after a debounce so the
    // user gets their tile space back. The window must ALSO stay
    // forgotten across subsequent reconciles -- the HWND is still in
    // the OS enumeration, so without a permanent ignore mark the next
    // reconcile would re-classify and re-manage the same WindowId,
    // putting the leftover right back where the user didn't want it.
    const auto config_path = unique_config_path("yucca-runtime-kill-debounce-test");
    write_config(
        config_path,
        R"(set $mod Mod1
bindsym $mod+Shift+q kill
)"
    );

    FakeBackend backend;
    backend.state().windows = {
        NativeWindowSnapshot{
            .id = first_runtime_window,
            .facts = normal_window("normal"),
            .workspace_hint = std::nullopt,
        },
        NativeWindowSnapshot{
            .id = second_runtime_window,
            .facts = normal_window("100% complete"),
            .workspace_hint = std::nullopt,
        },
    };
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(first_runtime_window));
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(second_runtime_window));

    // Focus the soon-to-be-killed window so the bound `kill` command
    // targets it instead of the other one.
    backend.state().queued_events.emplace_back(
        HotkeyPressedEvent{
            .binding = "Mod1+l",
            .foreground_window = std::nullopt,
        }
    );
    YUCCA_EXPECT_TRUE(controller.run_once().has_value());

    backend.state().queued_events.emplace_back(
        HotkeyPressedEvent{
            .binding = "Mod1+Shift+q",
            .foreground_window = std::nullopt,
        }
    );
    YUCCA_EXPECT_TRUE(controller.run_once().has_value());
    // Backend received the kill request: this is the contract regardless
    // of whether the HWND actually honored it.
    YUCCA_EXPECT_EQ(backend.state().killed_windows.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(backend.state().killed_windows[0], second_runtime_window);

    // FakeBackend pretends the HWND ignored the kill: it stays in the
    // enumeration. Drive enough reconciles to cross the kill-ignored
    // debounce threshold (10) and assert the window is now forgotten.
    for(int i = 0; i < 15; ++i)
    {
        YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
    }
    YUCCA_EXPECT_TRUE(!controller.layout().is_managed(second_runtime_window));
    YUCCA_EXPECT_TRUE(diagnostics.str().contains("kill ignored"));
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(first_runtime_window));

    // Subsequent reconciles must NOT re-manage the stuck HWND. This is
    // the persistent-ignore contract: the HWND is alive on the OS side
    // (that's why we forgot it -- it ignored `WM_CLOSE`), but the
    // engine deliberately keeps it out so the leftover doesn't keep
    // resurrecting itself.
    for(int i = 0; i < 5; ++i)
    {
        YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
        YUCCA_EXPECT_TRUE(!controller.layout().is_managed(second_runtime_window));
    }

    // When the OS finally destroys the HWND (a `WindowDestroyedEvent`
    // arrives), the ignore mark must clear so a re-created HWND with
    // the same WindowId is classified normally the next time it shows
    // up in the enumeration.
    backend.state().windows.erase(backend.state().windows.begin() + 1);
    YUCCA_EXPECT_TRUE(
        controller.handle_event(WindowDestroyedEvent{.window = second_runtime_window}).has_value()
    );
    backend.state().windows.push_back(
        NativeWindowSnapshot{
            .id = second_runtime_window,
            .facts = normal_window("brand new content"),
            .workspace_hint = std::nullopt,
        }
    );
    YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(second_runtime_window));

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_auto_forgets_window_renamed_into_ignore_signature)
{
    // Real-session reproduction: Microsoft Teams creates the
    // "Sharing control bar" toolbar with some neutral initial title
    // (just "Microsoft Teams") and then renames the HWND in place the
    // moment the user starts a screen share. The classifier had
    // already returned `managed_tiled` at first management, so without
    // a re-classification pass the toolbar stayed tiled forever even
    // though it matches the `(ms-teams.exe, "Sharing control bar")`
    // ignore signature at the time of the rename.
    const auto config_path = unique_config_path("yucca-runtime-rename-into-ignore-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    backend.state().windows = {
        NativeWindowSnapshot{
            .id = first_runtime_window,
            .facts =
                WindowFacts{
                    .visible = true,
                    .alt_tab_window = true,
                    .process_name = "ms-teams.exe",
                    .class_name = "TeamsWebView",
                    .title = "Microsoft Teams",
                },
            .workspace_hint = std::nullopt,
        },
        NativeWindowSnapshot{
            .id = second_runtime_window,
            .facts =
                WindowFacts{
                    .visible = true,
                    .alt_tab_window = true,
                    .process_name = "ms-teams.exe",
                    .class_name = "TeamsWebView",
                    .title = "Calendar | Microsoft Teams",
                },
            .workspace_hint = std::nullopt,
        },
    };
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    // Both windows tile at first management because neither title
    // matches the sharing-toolbar signature yet.
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(first_runtime_window));
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(second_runtime_window));

    // Simulate Teams renaming the first window into the sharing-bar
    // signature: same WindowId, same HWND, new title.
    backend.state().windows.front().facts.title = "Sharing control bar | Microsoft Teams";
    const auto enumerations_before_rename = backend.state().enumerate_windows_count;
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowDiscoveredEvent{
                                  .window = first_runtime_window,
                                  .facts = backend.state().windows.front().facts,
                                  .workspace_hint = std::nullopt,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(!controller.layout().is_managed(first_runtime_window));
    // The unrelated Calendar window is untouched.
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(second_runtime_window));
    YUCCA_EXPECT_TRUE(diagnostics.str().contains("renamed it"));
    YUCCA_EXPECT_EQ(backend.state().enumerate_windows_count, enumerations_before_rename);

    // Teams routinely renames the HWND back to a non-matching title
    // (the toolbar comes and goes as the user toggles sharing). The
    // persistent-ignore set must keep the window out of the layout
    // even when its title transiently looks "normal" again --
    // otherwise the bar flaps in and out forever, which is the bug
    // the user originally hit.
    backend.state().windows.front().facts.title = "Microsoft Teams";
    for(int i = 0; i < 5; ++i)
    {
        YUCCA_EXPECT_TRUE(controller
                              .handle_event(
                                  WindowDiscoveredEvent{
                                      .window = first_runtime_window,
                                      .facts = backend.state().windows.front().facts,
                                      .workspace_hint = std::nullopt,
                                  }
                              )
                              .has_value());
        YUCCA_EXPECT_TRUE(!controller.layout().is_managed(first_runtime_window));
    }

    // A real `WindowDestroyedEvent` clears the persistent ignore so a
    // recycled WindowId on a brand-new HWND tiles normally.
    backend.state().windows.erase(backend.state().windows.begin());
    YUCCA_EXPECT_TRUE(
        controller.handle_event(WindowDestroyedEvent{.window = first_runtime_window}).has_value()
    );
    backend.state().windows.insert(
        backend.state().windows.begin(),
        NativeWindowSnapshot{
            .id = first_runtime_window,
            .facts =
                WindowFacts{
                    .visible = true,
                    .alt_tab_window = true,
                    .process_name = "ms-teams.exe",
                    .class_name = "TeamsWebView",
                    .title = "Microsoft Teams",
                },
            .workspace_hint = std::nullopt,
        }
    );
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowDiscoveredEvent{
                                  .window = first_runtime_window,
                                  .facts = backend.state().windows.front().facts,
                                  .workspace_hint = std::nullopt,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(first_runtime_window));

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_skips_workspace_sync_when_snapshot_is_unchanged)
{
    const auto config_path = unique_config_path("yucca-runtime-workspace-sync-test");
    write_config(
        config_path,
        R"(set $mod Mod1
set $ws1 1:Main
set $ws2 2:Internet
bindsym $mod+1 workspace $ws1
bindsym $mod+2 workspace $ws2
)"
    );

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    const auto initial_sync_count = backend.state().synced_workspace_batches.size();
    const auto initial_apply_count = backend.state().apply_layout_count;

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+1",
                                  .foreground_window = std::nullopt,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(backend.state().apply_layout_count, initial_apply_count);
    YUCCA_EXPECT_EQ(backend.state().synced_workspace_batches.size(), initial_sync_count);
    YUCCA_EXPECT_TRUE(backend.state().synced_workspaces.front().active);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_retries_workspace_switch_after_native_sync_failure)
{
    const auto config_path = unique_config_path("yucca-runtime-workspace-sync-retry-test");
    write_config(
        config_path,
        R"(set $mod Mod1
set $ws1 1:Main
set $ws2 2:Internet
bindsym $mod+1 workspace $ws1
bindsym $mod+2 workspace $ws2
)"
    );

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    backend.state().fail_workspace_sync = true;
    const auto syncs_before_failure = backend.state().synced_workspace_batches.size();
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+2",
                                  .foreground_window = std::nullopt,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string_view{"2:Internet"});
    YUCCA_EXPECT_EQ(backend.state().synced_workspace_batches.size(), syncs_before_failure + 1U);

    backend.state().fail_workspace_sync = false;
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+2",
                                  .foreground_window = std::nullopt,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(backend.state().synced_workspace_batches.size(), syncs_before_failure + 2U);
    const auto active_sync = std::ranges::find_if(
        backend.state().synced_workspaces,
        [](const WorkspaceDesktopSnapshot& workspace)
        {
            return workspace.active;
        }
    );
    YUCCA_EXPECT_TRUE(active_sync != backend.state().synced_workspaces.end());
    YUCCA_EXPECT_EQ(active_sync->name, std::string{"2:Internet"});

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_defers_cross_workspace_focus_until_native_activation)
{
    const auto config_path = unique_config_path("yucca-runtime-deferred-focus-test");
    write_config(
        config_path,
        R"(set $mod Mod1
set $ws1 1:Main
set $ws2 2:Internet
bindsym $mod+1 workspace $ws1
bindsym $mod+2 workspace $ws2
bindsym $mod+Shift+2 move container to workspace $ws2
)"
    );

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+Shift+2",
                                  .foreground_window = second_runtime_window,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+1",
                                  .foreground_window = first_runtime_window,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string_view{"1:Main"});
    backend.state().call_log.clear();
    backend.state().applied_placements.clear();

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowFocusedEvent{
                                  .window = second_runtime_window,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string_view{"1:Main"});
    YUCCA_EXPECT_TRUE(backend.state().call_log.empty());
    YUCCA_EXPECT_TRUE(backend.state().applied_placements.empty());

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WorkspaceActivatedEvent{
                                  .name = "2:Internet",
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string_view{"2:Internet"});
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});
    const auto* const first =
        find_placement(backend.state().applied_placements, first_runtime_window);
    const auto* const second =
        find_placement(backend.state().applied_placements, second_runtime_window);
    YUCCA_EXPECT_TRUE(first != nullptr);
    YUCCA_EXPECT_TRUE(second != nullptr);
    YUCCA_EXPECT_TRUE(!first->visible);
    YUCCA_EXPECT_TRUE(second->visible);
    YUCCA_EXPECT_TRUE(second->focused);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_deferred_cross_workspace_focus_restores_minimized_window)
{
    const auto config_path = unique_config_path("yucca-runtime-deferred-minimized-focus-test");
    write_config(
        config_path,
        R"(set $mod Mod1
set $ws1 1:Main
set $ws2 2:Internet
bindsym $mod+1 workspace $ws1
bindsym $mod+Shift+2 move container to workspace $ws2
)"
    );

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+Shift+2",
                                  .foreground_window = second_runtime_window,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+1",
                                  .foreground_window = first_runtime_window,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowMinimizedChangedEvent{
                                  .window = second_runtime_window,
                                  .minimized = true,
                              }
                          )
                          .has_value());
    backend.state().call_log.clear();
    backend.state().applied_placements.clear();

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowFocusedEvent{
                                  .window = second_runtime_window,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string_view{"1:Main"});
    YUCCA_EXPECT_TRUE(backend.state().call_log.empty());
    YUCCA_EXPECT_TRUE(backend.state().applied_placements.empty());

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WorkspaceActivatedEvent{
                                  .name = "2:Internet",
                              }
                          )
                          .has_value());
    const auto* const second =
        find_placement(backend.state().applied_placements, second_runtime_window);
    YUCCA_EXPECT_TRUE(second != nullptr);
    YUCCA_EXPECT_TRUE(second->visible);
    YUCCA_EXPECT_TRUE(second->focused);
    YUCCA_EXPECT_TRUE(!second->minimized);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_move_to_workspace_keeps_target_workspace_consistent)
{
    const auto config_path = unique_config_path("yucca-runtime-move-workspace-consistency-test");
    write_config(
        config_path,
        R"(set $mod Mod1
set $ws1 1:Main
set $ws2 2:Internet
bindsym $mod+1 workspace $ws1
bindsym $mod+2 workspace $ws2
bindsym $mod+Shift+2 move container to workspace $ws2
bindsym $mod+h focus left
)"
    );

    FakeBackend backend;
    backend.state().windows.push_back(
        NativeWindowSnapshot{
            .id = third_runtime_window,
            .facts = normal_window("three"),
            .workspace_hint = std::nullopt,
        }
    );
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+Shift+2",
                                  .foreground_window = second_runtime_window,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string_view{"2:Internet"});
    YUCCA_EXPECT_TRUE(backend.state().last_layout_force);

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+1",
                                  .foreground_window = first_runtime_window,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+Shift+2",
                                  .foreground_window = first_runtime_window,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string_view{"2:Internet"});
    YUCCA_EXPECT_TRUE(backend.state().last_layout_force);

    const auto* const main = find_workspace(controller.layout().workspaces(), "1:Main");
    const auto* const internet = find_workspace(controller.layout().workspaces(), "2:Internet");
    YUCCA_EXPECT_TRUE(main != nullptr);
    YUCCA_EXPECT_TRUE(internet != nullptr);
    if(main == nullptr || internet == nullptr)
    {
        return;
    }
    YUCCA_EXPECT_EQ(main->windows.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(main->windows.front().id, third_runtime_window);
    YUCCA_EXPECT_EQ(internet->windows.size(), std::size_t{2});
    YUCCA_EXPECT_TRUE(
        std::ranges::any_of(
            internet->windows,
            [](const ManagedWindow& window)
            {
                return window.id == first_runtime_window;
            }
        )
    );
    YUCCA_EXPECT_TRUE(
        std::ranges::any_of(
            internet->windows,
            [](const ManagedWindow& window)
            {
                return window.id == second_runtime_window;
            }
        )
    );
    const auto* moved_first =
        find_placement(backend.state().applied_placements, first_runtime_window);
    const auto* moved_second =
        find_placement(backend.state().applied_placements, second_runtime_window);
    const auto* remaining_third =
        find_placement(backend.state().applied_placements, third_runtime_window);
    YUCCA_EXPECT_TRUE(moved_first != nullptr);
    YUCCA_EXPECT_TRUE(moved_second != nullptr);
    YUCCA_EXPECT_TRUE(remaining_third != nullptr);
    YUCCA_EXPECT_TRUE(moved_first->visible);
    YUCCA_EXPECT_TRUE(moved_second->visible);
    YUCCA_EXPECT_TRUE(!remaining_third->visible);

    backend.state().call_log.clear();
    backend.state().applied_placements.clear();
    const auto syncs_before_focus = backend.state().synced_workspace_batches.size();
    const auto applies_before_focus = backend.state().apply_layout_count;
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+h",
                                  .foreground_window = first_runtime_window,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string_view{"2:Internet"});
    YUCCA_EXPECT_EQ(backend.state().synced_workspace_batches.size(), syncs_before_focus);
    YUCCA_EXPECT_EQ(backend.state().apply_layout_count, applies_before_focus + 1);
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{3});
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string_view{"2:Internet"});
    YUCCA_EXPECT_EQ(controller.layout().focused_window(), std::optional{second_runtime_window});
    YUCCA_EXPECT_EQ(backend.state().focused_windows.back(), second_runtime_window);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_reverts_workspace_move_when_backend_refuses_to_relocate_window)
{
    const auto config_path = unique_config_path("yucca-runtime-workspace-move-revert-test");
    write_config(
        config_path,
        R"(set $mod Mod1
set $ws1 1:Main
set $ws2 2:Internet
bindsym $mod+1 workspace $ws1
bindsym $mod+2 workspace $ws2
bindsym $mod+Shift+2 move container to workspace $ws2
)"
    );

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    const auto* const main_before = find_workspace(controller.layout().workspaces(), "1:Main");
    YUCCA_EXPECT_TRUE(main_before != nullptr);
    if(main_before == nullptr)
    {
        std::filesystem::remove(config_path);
        return;
    }
    YUCCA_EXPECT_EQ(main_before->windows.size(), std::size_t{2});

    backend.state().call_log.clear();
    backend.state().applied_placements.clear();
    backend.state().next_sync_failed_window_moves.push_back(second_runtime_window);

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+Shift+2",
                                  .foreground_window = second_runtime_window,
                              }
                          )
                          .has_value());

    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string_view{"2:Internet"});

    const auto* const main_after = find_workspace(controller.layout().workspaces(), "1:Main");
    const auto* const internet_after =
        find_workspace(controller.layout().workspaces(), "2:Internet");
    YUCCA_EXPECT_TRUE(main_after != nullptr);
    YUCCA_EXPECT_TRUE(internet_after != nullptr);
    if(main_after == nullptr || internet_after == nullptr)
    {
        std::filesystem::remove(config_path);
        return;
    }
    YUCCA_EXPECT_TRUE(
        std::ranges::any_of(
            main_after->windows,
            [](const ManagedWindow& window)
            {
                return window.id == second_runtime_window;
            }
        )
    );
    YUCCA_EXPECT_TRUE(
        std::ranges::none_of(
            internet_after->windows,
            [](const ManagedWindow& window)
            {
                return window.id == second_runtime_window;
            }
        )
    );
    YUCCA_EXPECT_TRUE(backend.state().last_layout_force);

    const auto* const reverted_placement =
        find_placement(backend.state().applied_placements, second_runtime_window);
    YUCCA_EXPECT_TRUE(reverted_placement != nullptr);
    if(reverted_placement != nullptr)
    {
        YUCCA_EXPECT_TRUE(!reverted_placement->visible);
        YUCCA_EXPECT_EQ(reverted_placement->rectangle.width(), 0);
        YUCCA_EXPECT_EQ(reverted_placement->rectangle.height(), 0);
    }

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_keeps_workspace_sync_dirty_when_failed_move_cannot_be_reverted)
{
    // Regression: when the backend reports a failed window move that the
    // runtime CANNOT revert (the window has no prior synced assignment,
    // e.g. it was just managed), the runtime must NOT bless the snapshot
    // and clear the dirty flag. Blessing would leave the engine
    // permanently believing the window sits on a workspace/desktop it is
    // not -- which a later focus push can turn into a workspace/focus
    // ping-pong. Keeping sync dirty forces a retry on the next apply.
    const auto config_path = unique_config_path("yucca-runtime-failed-move-keeps-dirty");
    write_config(
        config_path,
        R"(set $mod Mod1
bindsym $mod+1 workspace 1
)"
    );

    FakeBackend backend;
    // The first workspace sync (during initialize) reports a failed move
    // for a freshly-managed window; there is no prior assignment to
    // revert to.
    backend.state().next_sync_failed_window_moves.push_back(first_runtime_window);

    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    const auto syncs_after_init = backend.state().synced_workspace_batches.size();
    YUCCA_EXPECT_TRUE(syncs_after_init >= 1U);

    // A follow-up reconcile changes nothing in the model, so the only
    // thing that can force another sync is the dirty flag the unrevertable
    // failed move must have left set. A blessed snapshot would skip it.
    YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
    YUCCA_EXPECT_TRUE(backend.state().synced_workspace_batches.size() > syncs_after_init);

    std::filesystem::remove(config_path);
}
YUCCA_TEST(runtime_follows_native_workspace_activation_event)
{
    const auto config_path = unique_config_path("yucca-runtime-native-workspace-test");
    write_config(
        config_path,
        R"(set $mod Mod1
set $ws1 1:Main
set $ws2 2:Internet
bindsym $mod+1 workspace $ws1
bindsym $mod+2 workspace $ws2
)"
    );

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    backend.state().call_log.clear();
    backend.state().focused_windows.clear();

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WorkspaceActivatedEvent{
                                  .name = "2:Internet",
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string_view{"2:Internet"});
    YUCCA_EXPECT_TRUE(backend.state().call_log.size() >= 2U);
    YUCCA_EXPECT_EQ(backend.state().call_log[0], std::string{"sync"});
    YUCCA_EXPECT_EQ(backend.state().call_log[1], std::string{"apply"});
    YUCCA_EXPECT_TRUE(backend.state().focused_windows.empty());

    const auto active_sync = std::ranges::find_if(
        backend.state().synced_workspaces,
        [](const WorkspaceDesktopSnapshot& workspace)
        {
            return workspace.active;
        }
    );
    YUCCA_EXPECT_TRUE(active_sync != backend.state().synced_workspaces.end());
    YUCCA_EXPECT_EQ(active_sync->name, std::string{"2:Internet"});

    const int apply_count = backend.state().apply_layout_count;
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WorkspaceActivatedEvent{
                                  .name = "2:Internet",
                              }
                          )
                          .has_value());
    // Same-name workspace activation forces a backend re-validation so
    // any HWND drift incurred while the workspace was hidden (e.g.,
    // Chromium browsers in HTML5 fullscreen reasserting monitor cover
    // in the background) is repaired before the user sees the return.
    // We accept one additional apply per same-name activation; the
    // engine itself does not mutate.
    YUCCA_EXPECT_EQ(backend.state().apply_layout_count, apply_count + 1);
    YUCCA_EXPECT_TRUE(backend.state().last_layout_force);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_hotkey_foreground_sync_does_not_cross_workspaces)
{
    const auto config_path = unique_config_path("yucca-runtime-hotkey-cross-workspace-focus-test");
    write_config(
        config_path,
        R"(set $mod Mod1
set $ws1 1:Main
set $ws2 2:Internet
bindsym $mod+1 workspace $ws1
bindsym $mod+2 workspace $ws2
bindsym $mod+Right focus right
)"
    );

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+2",
                                  .foreground_window = std::nullopt,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string_view{"2:Internet"});
    const auto syncs_before_focus = backend.state().synced_workspace_batches.size();
    const auto applies_before_focus = backend.state().apply_layout_count;

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+Right",
                                  .foreground_window = first_runtime_window,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(controller.layout().active_workspace(), std::string_view{"2:Internet"});
    YUCCA_EXPECT_EQ(backend.state().synced_workspace_batches.size(), syncs_before_focus);
    YUCCA_EXPECT_EQ(backend.state().apply_layout_count, applies_before_focus);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_syncs_hotkey_commands_to_native_foreground)
{
    const auto config_path = unique_config_path("yucca-runtime-foreground-focus-test");
    write_config(config_path, "bindsym Mod4+Shift+q kill\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    backend.state().queued_events.emplace_back(
        HotkeyPressedEvent{
            .binding = "Mod4+Shift+q",
            .foreground_window = first_runtime_window,
        }
    );
    YUCCA_EXPECT_TRUE(controller.run_once().has_value());
    YUCCA_EXPECT_EQ(backend.state().killed_windows.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(backend.state().killed_windows[0], first_runtime_window);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_strict_tiling_ignores_floating_commands)
{
    const auto config_path = unique_config_path("yucca-runtime-strict-tiling-test");
    write_config(config_path, "bindsym Mod4+Shift+space floating toggle\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    auto options = options_for(config_path);
    options.strict_tiling = true;
    WindowManagerController controller{backend, options, diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    backend.state().applied_placements.clear();
    backend.state().queued_events.emplace_back(
        HotkeyPressedEvent{
            .binding = "Mod4+Shift+space",
            .foreground_window = std::nullopt,
        }
    );
    YUCCA_EXPECT_TRUE(controller.run_once().has_value());
    YUCCA_EXPECT_TRUE(backend.state().applied_placements.empty());
    YUCCA_EXPECT_TRUE(diagnostics.str().contains("strict tiling"));

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_reloads_config_and_only_repeats_exec_always)
{
    const auto config_path = unique_config_path("yucca-runtime-reload-test");
    write_config(
        config_path,
        R"(set $mod Mod4
bindsym $mod+r reload
exec app-once
exec_always app-always
)"
    );

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    backend.state().launched_processes.clear();

    YUCCA_EXPECT_TRUE(controller.reload_config().has_value());
    YUCCA_EXPECT_EQ(backend.state().launched_processes.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(backend.state().launched_processes[0], std::string{"app-always"});

    std::filesystem::remove(config_path);
    const auto missing_reload = controller.reload_config();
    YUCCA_EXPECT_TRUE(!missing_reload.has_value());
    YUCCA_EXPECT_TRUE(diagnostics.str().contains("reload failed"));
}

YUCCA_TEST(runtime_reload_surfaces_hotkey_registration_failures)
{
    const auto config_path = unique_config_path("yucca-runtime-reload-hotkey-fail-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    backend.state().fail_hotkey_backend = true;
    const auto reloaded = controller.reload_config();
    YUCCA_EXPECT_TRUE(!reloaded.has_value());

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_window_destroy_event_removes_layout_state)
{
    const auto config_path = unique_config_path("yucca-runtime-destroy-test");
    write_config(config_path, "bindsym Mod4+q kill\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    backend.state().windows.erase(backend.state().windows.begin());
    const auto handled =
        controller.handle_event(WindowDestroyedEvent{.window = first_runtime_window});
    YUCCA_EXPECT_TRUE(handled.has_value());
    YUCCA_EXPECT_TRUE(!controller.layout().is_managed(first_runtime_window));
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(second_runtime_window));
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(backend.state().applied_placements[0].window, second_runtime_window);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_modes_gate_binding_dispatch_and_exit_event_stops_run)
{
    const auto config_path = unique_config_path("yucca-runtime-mode-test");
    write_config(
        config_path,
        R"(bindsym Mod4+r mode resize
mode "resize" {
    bindsym Right resize grow width 10 px
    bindsym Return mode default
    bindsym Escape mode default
    bindsym q exit
}
)"
    );

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    YUCCA_EXPECT_EQ(backend.state().registered_hotkeys.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(backend.state().registered_hotkeys.front().key, std::string{"Mod4+r"});
    YUCCA_EXPECT_TRUE(!backend.state().registered_hotkeys.front().allow_repeat);
    YUCCA_EXPECT_TRUE(
        std::ranges::none_of(
            backend.state().registered_hotkeys,
            [](const HotkeyBinding& binding)
            {
                return binding.key == "Return";
            }
        )
    );

    backend.state().queued_events.emplace_back(
        HotkeyPressedEvent{.binding = "q", .foreground_window = std::nullopt}
    );
    YUCCA_EXPECT_TRUE(controller.run_once().has_value());
    YUCCA_EXPECT_TRUE(!controller.exit_requested());

    backend.state().queued_events.emplace_back(
        HotkeyPressedEvent{
            .binding = "Return",
            .foreground_window = std::nullopt,
        }
    );
    YUCCA_EXPECT_TRUE(controller.run_once().has_value());
    YUCCA_EXPECT_EQ(controller.current_mode(), std::string_view{"default"});

    backend.state().queued_events.emplace_back(
        HotkeyPressedEvent{
            .binding = "Mod4+r",
            .foreground_window = std::nullopt,
        }
    );
    YUCCA_EXPECT_TRUE(controller.run_once().has_value());
    YUCCA_EXPECT_EQ(controller.current_mode(), std::string_view{"resize"});
    YUCCA_EXPECT_EQ(backend.state().registered_hotkeys.size(), std::size_t{4});
    YUCCA_EXPECT_TRUE(
        std::ranges::any_of(
            backend.state().registered_hotkeys,
            [](const HotkeyBinding& binding)
            {
                return binding.key == "Escape";
            }
        )
    );
    YUCCA_EXPECT_TRUE(
        std::ranges::any_of(
            backend.state().registered_hotkeys,
            [](const HotkeyBinding& binding)
            {
                return binding.key == "Right" && !binding.allow_repeat;
            }
        )
    );
    YUCCA_EXPECT_TRUE(
        std::ranges::any_of(
            backend.state().registered_hotkeys,
            [](const HotkeyBinding& binding)
            {
                return binding.key == "Return";
            }
        )
    );
    YUCCA_EXPECT_TRUE(
        std::ranges::none_of(
            backend.state().registered_hotkeys,
            [](const HotkeyBinding& binding)
            {
                return binding.key == "Mod4+r";
            }
        )
    );

    backend.state().queued_events.emplace_back(
        HotkeyPressedEvent{.binding = "q", .foreground_window = std::nullopt}
    );
    YUCCA_EXPECT_TRUE(controller.run_once().has_value());
    YUCCA_EXPECT_TRUE(controller.exit_requested());

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_surfaces_hotkey_registration_diagnostics)
{
    const auto config_path = unique_config_path("yucca-runtime-diagnostics-test");
    write_config(config_path, "bindsym Mod4+Return exec terminal\n");

    FakeBackend backend;
    backend.state().fail_next_registration = true;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};

    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    YUCCA_EXPECT_TRUE(!controller.diagnostics().empty());
    YUCCA_EXPECT_TRUE(diagnostics.str().contains("hotkey unavailable"));

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_initialization_surfaces_backend_failures)
{
    const auto missing_path = unique_config_path("yucca-runtime-missing-test");
    std::filesystem::remove(missing_path);
    FakeBackend missing_backend;
    std::ostringstream missing_diagnostics;
    WindowManagerController missing_controller{
        missing_backend,
        options_for(missing_path),
        missing_diagnostics
    };
    YUCCA_EXPECT_TRUE(!missing_controller.initialize().has_value());

    const auto config_path = unique_config_path("yucca-runtime-backend-fail-test");
    write_config(config_path, "bindsym Mod4+Return exec terminal\n");

    FakeBackend hotkey_backend;
    hotkey_backend.state().fail_hotkey_backend = true;
    std::ostringstream hotkey_diagnostics;
    WindowManagerController hotkey_controller{
        hotkey_backend,
        options_for(config_path),
        hotkey_diagnostics
    };
    YUCCA_EXPECT_TRUE(!hotkey_controller.initialize().has_value());

    FakeBackend monitor_backend;
    monitor_backend.state().fail_monitors = true;
    std::ostringstream monitor_diagnostics;
    WindowManagerController monitor_controller{
        monitor_backend,
        options_for(config_path),
        monitor_diagnostics
    };
    YUCCA_EXPECT_TRUE(!monitor_controller.initialize().has_value());

    FakeBackend window_backend;
    window_backend.state().fail_windows = true;
    std::ostringstream window_diagnostics;
    WindowManagerController window_controller{
        window_backend,
        options_for(config_path),
        window_diagnostics
    };
    YUCCA_EXPECT_TRUE(!window_controller.initialize().has_value());

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_reconcile_handles_ignored_stale_and_non_primary_monitors)
{
    const auto config_path = unique_config_path("yucca-runtime-reconcile-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    backend.state().monitors = {
        MonitorSnapshot{
            .id = MonitorId{2},
            .work_area = Rect{0, 0, 0, 0},
            .primary = false,
        },
        MonitorSnapshot{
            .id = MonitorId{3},
            .work_area = Rect{100, 200, 640, 480},
            .primary = false,
        },
    };
    backend.state().windows.push_back(
        NativeWindowSnapshot{
            .id = WindowId{999},
            .facts =
                WindowFacts{
                    .visible = true,
                    .has_parent = false,
                    .has_owner = false,
                    .tool_window = false,
                    .app_window = false,
                    .alt_tab_window = false,
                    .cloaked = false,
                    .no_activate = false,
                    .minimized = false,
                    .process_name = "explorer.exe",
                    .class_name = "Shell_TrayWnd",
                    .title = "taskbar",
                },
            .workspace_hint = std::nullopt,
        }
    );

    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    YUCCA_EXPECT_EQ(backend.state().applied_placements[0].rectangle.x(), 100);
    YUCCA_EXPECT_TRUE(!controller.layout().is_managed(WindowId{999}));
    backend.state().focused_windows.clear();

    backend.state().windows.front().facts.visible = false;
    YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(first_runtime_window));
    YUCCA_EXPECT_TRUE(backend.state().focused_windows.empty());

    backend.state().windows.erase(backend.state().windows.begin());
    // The reconcile cull now requires a window to be missing from
    // backend enumeration for several consecutive reconciles before
    // Yucca drops it (transient cloaks from Virtual Desktop switches
    // would otherwise cause us to forget live windows). Drive enough
    // reconciles to exceed the threshold.
    for(int i = 0; i < 12; ++i)
    {
        YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
    }
    YUCCA_EXPECT_TRUE(!controller.layout().is_managed(first_runtime_window));

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_ignores_utility_windows_without_reserving_tiles)
{
    const auto config_path = unique_config_path("yucca-runtime-utility-window-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    backend.state().windows = {
        NativeWindowSnapshot{
            .id = first_runtime_window,
            .facts = normal_window("one"),
            .workspace_hint = std::nullopt,
        },
        NativeWindowSnapshot{
            .id = WindowId{777},
            .facts =
                []()
            {
                auto facts = normal_window("Task Manager");
                facts.process_name = "Taskmgr.exe";
                facts.class_name = "TaskManagerWindow";
                return facts;
            }(),
            .workspace_hint = std::nullopt,
        },
        NativeWindowSnapshot{
            .id = WindowId{778},
            .facts =
                []()
            {
                auto facts = normal_window("Settings");
                facts.process_name = "SystemSettings.exe";
                facts.class_name = "Windows.UI.Core.CoreWindow";
                return facts;
            }(),
            .workspace_hint = std::nullopt,
        },
        NativeWindowSnapshot{
            .id = second_runtime_window,
            .facts = normal_window("two"),
            .workspace_hint = std::nullopt,
        },
    };
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    YUCCA_EXPECT_TRUE(!controller.layout().is_managed(WindowId{777}));
    YUCCA_EXPECT_TRUE(!controller.layout().is_managed(WindowId{778}));
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});
    YUCCA_EXPECT_EQ(backend.state().applied_placements[0].window, first_runtime_window);
    YUCCA_EXPECT_EQ(backend.state().applied_placements[0].rectangle, (Rect{10, 20, 500, 500}));
    YUCCA_EXPECT_EQ(backend.state().applied_placements[1].window, second_runtime_window);
    YUCCA_EXPECT_EQ(backend.state().applied_placements[1].rectangle, (Rect{510, 20, 500, 500}));

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_discovery_focuses_new_window_and_burst_does_not_repeat)
{
    // Regression for "new tab/window does not receive keyboard focus":
    // when a window is discovered (i3/sway semantics: newly managed
    // windows receive focus), reconcile must push that focus to the
    // backend so `SetForegroundWindow` actually moves the OS keyboard
    // target. Without this, the new tab becomes visible (correct in the
    // core model) but typing still goes to the previously-focused -- and
    // now hidden -- sibling. Repeated reconcile/reapply events in the
    // same burst must NOT re-issue the focus call once the model has
    // settled.
    const auto config_path = unique_config_path("yucca-runtime-input-burst-focus-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    backend.state().focused_windows.clear();
    backend.state().call_log.clear();
    backend.state().applied_placements.clear();
    backend.state().windows.push_back(
        NativeWindowSnapshot{
            .id = third_runtime_window,
            .facts = normal_window("three"),
            .workspace_hint = std::nullopt,
        }
    );
    backend.state().queued_events.emplace_back(
        WindowDiscoveredEvent{
            .window = third_runtime_window,
            .facts = normal_window("three"),
            .workspace_hint = std::nullopt,
        }
    );
    backend.state().queued_events.emplace_back(ReconcileRequestedEvent{});
    backend.state().queued_events.emplace_back(LayoutReapplyRequestedEvent{.force = true});

    YUCCA_EXPECT_TRUE(controller.run_once().has_value());
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(third_runtime_window));
    YUCCA_EXPECT_EQ(controller.layout().focused_window(), std::optional{third_runtime_window});
    // Exactly one focus push: the WindowDiscoveredEvent's reconcile
    // observed a focus change (W2 -> W3); the follow-up
    // ReconcileRequestedEvent and LayoutReapplyRequestedEvent see the
    // model already settled on W3 and must not refire focus.
    YUCCA_EXPECT_EQ(backend.state().focused_windows.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(backend.state().focused_windows.front(), third_runtime_window);
    YUCCA_EXPECT_TRUE(!backend.state().applied_placements.empty());
    YUCCA_EXPECT_TRUE(backend.state().last_layout_force);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_discovery_updates_one_window_without_global_enumeration)
{
    const auto config_path = unique_config_path("yucca-runtime-incremental-discovery-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    const auto enumerations_after_startup = backend.state().enumerate_windows_count;

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowDiscoveredEvent{
                                  .window = third_runtime_window,
                                  .facts = normal_window("three"),
                                  .workspace_hint = std::nullopt,
                              }
                          )
                          .has_value());

    YUCCA_EXPECT_TRUE(controller.layout().is_managed(third_runtime_window));
    for(int i = 0; i < 50; ++i)
    {
        YUCCA_EXPECT_TRUE(controller
                              .handle_event(
                                  WindowDiscoveredEvent{
                                      .window = third_runtime_window,
                                      .facts = normal_window("three"),
                                      .workspace_hint = std::nullopt,
                                  }
                              )
                              .has_value());
    }
    YUCCA_EXPECT_EQ(backend.state().enumerate_windows_count, enumerations_after_startup);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_discovery_resolves_native_workspace_outside_callback)
{
    const auto config_path = unique_config_path("yucca-runtime-discovery-workspace-test");
    write_config(
        config_path,
        R"(bindsym Mod1+1 workspace 1:Main
bindsym Mod1+3 workspace 3:Code
)"
    );

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    backend.state().windows.push_back(
        NativeWindowSnapshot{
            .id = third_runtime_window,
            .facts = normal_window("three"),
            .workspace_hint = std::string{"3:Code"},
        }
    );
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowDiscoveredEvent{
                                  .window = third_runtime_window,
                                  .facts = normal_window("three"),
                                  .workspace_hint = std::nullopt,
                              }
                          )
                          .has_value());

    const auto* code_sync = find_synced_workspace(backend.state().synced_workspaces, "3:Code");
    YUCCA_EXPECT_TRUE(code_sync != nullptr);
    if(code_sync != nullptr)
    {
        YUCCA_EXPECT_TRUE(contains_window(code_sync->windows, third_runtime_window));
    }

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_pending_discovery_retries_with_fresh_facts)
{
    const auto config_path = unique_config_path("yucca-runtime-incremental-pending-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    const auto enumerations_after_startup = backend.state().enumerate_windows_count;

    auto pending_facts = normal_window("three");
    pending_facts.minimized = true;
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowDiscoveredEvent{
                                  .window = third_runtime_window,
                                  .facts = std::move(pending_facts),
                                  .workspace_hint = std::nullopt,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(!controller.layout().is_managed(third_runtime_window));

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowDiscoveredEvent{
                                  .window = third_runtime_window,
                                  .facts = normal_window("three"),
                                  .workspace_hint = std::nullopt,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(third_runtime_window));
    YUCCA_EXPECT_EQ(backend.state().enumerate_windows_count, enumerations_after_startup);
    YUCCA_EXPECT_EQ(backend.state().native_workspace_query_count, 1);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_recovery_reconcile_discovers_missed_window)
{
    const auto config_path = unique_config_path("yucca-runtime-recovery-audit-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    const auto enumerations_after_startup = backend.state().enumerate_windows_count;

    backend.state().windows.push_back(
        NativeWindowSnapshot{
            .id = third_runtime_window,
            .facts = normal_window("three"),
            .workspace_hint = std::nullopt,
        }
    );
    backend.state().queued_events.emplace_back(ReconcileRequestedEvent{});
    YUCCA_EXPECT_TRUE(controller.run_once().has_value());

    YUCCA_EXPECT_TRUE(controller.layout().is_managed(third_runtime_window));
    YUCCA_EXPECT_EQ(backend.state().enumerate_windows_count, enumerations_after_startup + 1);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_exit_overtakes_recovery_reconcile)
{
    const auto config_path = unique_config_path("yucca-runtime-exit-priority-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    const auto enumerations_after_startup = backend.state().enumerate_windows_count;

    backend.state().queued_events.emplace_back(ReconcileRequestedEvent{});
    backend.state().queued_events.emplace_back(ExitRequestedEvent{});
    YUCCA_EXPECT_TRUE(controller.run_once().has_value());

    YUCCA_EXPECT_TRUE(controller.exit_requested());
    YUCCA_EXPECT_EQ(backend.state().enumerate_windows_count, enumerations_after_startup);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_no_op_reconcile_burst_does_not_refocus)
{
    // Companion to the discovery-focus regression: when reconcile is
    // triggered (periodic tick, EVENT_OBJECT_CREATE for a tooltip,
    // ...) and the active workspace's focused window does NOT change,
    // we must not call `backend.focus_window` -- doing so would race
    // against the user's most recent native focus action (e.g., they
    // clicked into another app and we'd yank focus right back).
    const auto config_path = unique_config_path("yucca-runtime-noop-reconcile-focus-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    backend.state().focused_windows.clear();
    backend.state().call_log.clear();
    backend.state().applied_placements.clear();

    for(int i = 0; i < 5; ++i)
    {
        backend.state().queued_events.emplace_back(ReconcileRequestedEvent{});
    }
    YUCCA_EXPECT_TRUE(controller.run_once().has_value());

    YUCCA_EXPECT_TRUE(backend.state().focused_windows.empty());

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_discovery_focus_intent_repushes_on_os_bounce)
{
    // Regression for "new tab loses focus ~150 ms after creation":
    // when an OS bounce takes foreground back to the previous window,
    // the intent guard must re-push the discovered target once.
    const auto config_path = unique_config_path("yucca-runtime-focus-intent-repush-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    backend.state().focused_windows.clear();
    backend.state().call_log.clear();
    backend.state().applied_placements.clear();
    backend.state().windows.push_back(
        NativeWindowSnapshot{
            .id = third_runtime_window,
            .facts = normal_window("three"),
            .workspace_hint = std::nullopt,
        }
    );
    backend.state().queued_events.emplace_back(
        WindowDiscoveredEvent{
            .window = third_runtime_window,
            .facts = normal_window("three"),
            .workspace_hint = std::nullopt,
        }
    );
    // Simulate the OS bounce: a hook-driven WindowFocusedEvent for
    // the previously-focused window arrives right after the discovery
    // reconcile, with `foreground_already_changed = true` matching
    // the real `EVENT_SYSTEM_FOREGROUND` path.
    backend.state().queued_events.emplace_back(
        WindowFocusedEvent{
            .window = second_runtime_window,
            .foreground_already_changed = true,
        }
    );

    YUCCA_EXPECT_TRUE(controller.run_once().has_value());

    YUCCA_EXPECT_TRUE(controller.layout().is_managed(third_runtime_window));
    YUCCA_EXPECT_EQ(controller.layout().focused_window(), std::optional{third_runtime_window});
    // One push from reconcile (W2 -> W3) plus one re-push from the
    // intent guard rejecting the bounce back to W2.
    YUCCA_EXPECT_EQ(backend.state().focused_windows.size(), std::size_t{2});
    YUCCA_EXPECT_EQ(backend.state().focused_windows.front(), third_runtime_window);
    YUCCA_EXPECT_EQ(backend.state().focused_windows.back(), third_runtime_window);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_discovery_focus_intent_accepts_repeat_bounce)
{
    // The intent cap is 1: after a single corrective re-push the
    // controller stops fighting the OS. A second bounce inside the
    // debounce window is accepted as legitimate -- otherwise a
    // genuinely uncooperative window could ping-pong forever.
    const auto config_path = unique_config_path("yucca-runtime-focus-intent-cap-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    backend.state().focused_windows.clear();
    backend.state().call_log.clear();
    backend.state().applied_placements.clear();
    backend.state().windows.push_back(
        NativeWindowSnapshot{
            .id = third_runtime_window,
            .facts = normal_window("three"),
            .workspace_hint = std::nullopt,
        }
    );
    backend.state().queued_events.emplace_back(
        WindowDiscoveredEvent{
            .window = third_runtime_window,
            .facts = normal_window("three"),
            .workspace_hint = std::nullopt,
        }
    );
    backend.state().queued_events.emplace_back(
        WindowFocusedEvent{
            .window = second_runtime_window,
            .foreground_already_changed = true,
        }
    );
    backend.state().queued_events.emplace_back(
        WindowFocusedEvent{
            .window = second_runtime_window,
            .foreground_already_changed = true,
        }
    );

    YUCCA_EXPECT_TRUE(controller.run_once().has_value());

    // The second bounce is accepted: layout focused snaps to W2.
    YUCCA_EXPECT_EQ(controller.layout().focused_window(), std::optional{second_runtime_window});
    // First push (W3 from discovery) plus one re-push (W3 from intent
    // guard); the second bounce flows through unchallenged.
    YUCCA_EXPECT_EQ(backend.state().focused_windows.size(), std::size_t{2});
    YUCCA_EXPECT_EQ(backend.state().focused_windows.front(), third_runtime_window);
    YUCCA_EXPECT_EQ(backend.state().focused_windows.back(), third_runtime_window);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_focus_intent_stale_target_event_does_not_disarm)
{
    // A `WindowFocusedEvent` matching the intent target must NOT
    // disarm the guard - it can be a stale `EVENT_SYSTEM_FOREGROUND`
    // enqueued by the hook before we armed, and clearing on it would
    // leave the real bounce arriving later unguarded.
    const auto config_path = unique_config_path("yucca-runtime-focus-intent-stale-match-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    backend.state().focused_windows.clear();
    backend.state().call_log.clear();
    backend.state().applied_placements.clear();
    backend.state().windows.push_back(
        NativeWindowSnapshot{
            .id = third_runtime_window,
            .facts = normal_window("three"),
            .workspace_hint = std::nullopt,
        }
    );
    backend.state().queued_events.emplace_back(
        WindowDiscoveredEvent{
            .window = third_runtime_window,
            .facts = normal_window("three"),
            .workspace_hint = std::nullopt,
        }
    );
    backend.state().queued_events.emplace_back(
        WindowFocusedEvent{
            .window = third_runtime_window,
            .foreground_already_changed = true,
        }
    );
    backend.state().queued_events.emplace_back(
        WindowFocusedEvent{
            .window = second_runtime_window,
            .foreground_already_changed = true,
        }
    );

    YUCCA_EXPECT_TRUE(controller.run_once().has_value());

    YUCCA_EXPECT_EQ(controller.layout().focused_window(), std::optional{third_runtime_window});
    // Discovery push (W3) plus intent re-push (W3) after the bounce
    // to W2 was rejected; the stale target-matching W3 event in
    // between is dropped and does not disarm the intent.
    YUCCA_EXPECT_EQ(backend.state().focused_windows.size(), std::size_t{2});
    YUCCA_EXPECT_EQ(backend.state().focused_windows.front(), third_runtime_window);
    YUCCA_EXPECT_EQ(backend.state().focused_windows.back(), third_runtime_window);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_focus_intent_destroyed_target_clears_intent)
{
    // If the intent target is destroyed before the debounce expires,
    // the intent must clear so a later foreground event for another
    // window is processed normally instead of re-pushed against the
    // dead HWND.
    const auto config_path = unique_config_path("yucca-runtime-focus-intent-destroyed-target-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    backend.state().focused_windows.clear();
    backend.state().call_log.clear();
    backend.state().applied_placements.clear();
    backend.state().windows.push_back(
        NativeWindowSnapshot{
            .id = third_runtime_window,
            .facts = normal_window("three"),
            .workspace_hint = std::nullopt,
        }
    );
    backend.state().queued_events.emplace_back(
        WindowDiscoveredEvent{
            .window = third_runtime_window,
            .facts = normal_window("three"),
            .workspace_hint = std::nullopt,
        }
    );
    backend.state().queued_events.emplace_back(
        WindowDestroyedEvent{.window = third_runtime_window}
    );
    backend.state().queued_events.emplace_back(
        WindowFocusedEvent{
            .window = first_runtime_window,
            .foreground_already_changed = true,
        }
    );

    YUCCA_EXPECT_TRUE(controller.run_once().has_value());

    // After destroy + focused-event on W1, layout focus should be W1
    // (the OS bounce IS accepted because intent was cleared).
    YUCCA_EXPECT_EQ(controller.layout().focused_window(), std::optional{first_runtime_window});
    // Only the initial discovery push (W3); no re-push because the
    // intent was cleared by WindowDestroyedEvent before the W1 event
    // arrived.
    YUCCA_EXPECT_EQ(backend.state().focused_windows.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(backend.state().focused_windows.front(), third_runtime_window);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_reconcile_reports_invalid_backend_window_ids)
{
    const auto config_path = unique_config_path("yucca-runtime-invalid-window-id-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    backend.state().windows = {
        NativeWindowSnapshot{
            .id = WindowId{},
            .facts = normal_window("invalid"),
            .workspace_hint = std::nullopt,
        },
    };
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};

    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    YUCCA_EXPECT_TRUE(diagnostics.str().contains("failed to manage window"));

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_handles_discovered_exit_command_and_empty_poll_events)
{
    const auto config_path = unique_config_path("yucca-runtime-events-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowDiscoveredEvent{
                                  .window = WindowId{777},
                                  .facts = WindowFacts{},
                                  .workspace_hint = std::nullopt,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(
        controller.handle_event(
                      CommandReceivedEvent{.command = Command{ReloadCommand{}}}
        ).has_value()
    );
    YUCCA_EXPECT_TRUE(controller.run_once().has_value());
    YUCCA_EXPECT_TRUE(controller.handle_event(ExitRequestedEvent{}).has_value());
    YUCCA_EXPECT_TRUE(controller.exit_requested());

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_reload_command_rereads_config_from_disk)
{
    // Regression: `reload` from a `bindsym` or `yuccactl reload`
    // historically emitted RequestReconcileEffect, which only
    // re-enumerated the existing window set and did NOT re-read the
    // config file. The user could edit their dotfiles, run
    // `yuccactl reload`, and the daemon would silently ignore the
    // edits. This test exercises the full command pipeline
    // (CommandReceivedEvent -> ReloadCommand -> RequestReloadConfigEffect
    // -> reload_config()) and asserts that a `bindsym` added to the
    // config file between init and reload IS visible after reload.
    const auto config_path = unique_config_path("yucca-runtime-reload-rereads-config-test");
    write_config(config_path, "bindsym Mod4+q kill\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    // Initial config has one binding.
    YUCCA_EXPECT_EQ(backend.state().registered_hotkeys.size(), 1U);

    // Edit the config on disk: add a second binding the user could
    // not possibly want to wait for a daemon restart to receive.
    write_config(config_path, "bindsym Mod4+q kill\nbindsym Mod4+r reload\n");

    // Send the reload command through the same path `yuccactl reload`
    // uses (CommandReceivedEvent carrying a ReloadCommand). If the
    // pipeline is still wired to RequestReconcileEffect we won't
    // see the new binding registered; if wired to
    // RequestReloadConfigEffect we will.
    YUCCA_EXPECT_TRUE(
        controller.handle_event(
                      CommandReceivedEvent{.command = Command{ReloadCommand{}}}
        ).has_value()
    );

    YUCCA_EXPECT_EQ(backend.state().registered_hotkeys.size(), 2U);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_reapplies_layout_without_reconciling_windows)
{
    const auto config_path = unique_config_path("yucca-runtime-layout-reapply-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    const int window_enumerations = backend.state().enumerate_windows_count;
    const int monitor_enumerations = backend.state().enumerate_monitors_count;
    const auto workspace_syncs = backend.state().synced_workspace_batches.size();
    backend.state().applied_placements.clear();
    YUCCA_EXPECT_TRUE(controller.handle_event(LayoutReapplyRequestedEvent{}).has_value());
    YUCCA_EXPECT_EQ(backend.state().enumerate_windows_count, window_enumerations);
    YUCCA_EXPECT_EQ(backend.state().enumerate_monitors_count, monitor_enumerations);
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});
    YUCCA_EXPECT_TRUE(backend.state().applied_placements.back().focused);
    YUCCA_EXPECT_EQ(backend.state().synced_workspace_batches.size(), workspace_syncs);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_skips_unchanged_model_only_layout_snapshots)
{
    const auto config_path = unique_config_path("yucca-runtime-layout-diff-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    const int layout_applications = backend.state().apply_layout_count;
    backend.state().applied_placements.clear();
    YUCCA_EXPECT_TRUE(
        controller.handle_event(LayoutReapplyRequestedEvent{.force = false}).has_value()
    );
    YUCCA_EXPECT_EQ(backend.state().apply_layout_count, layout_applications);
    YUCCA_EXPECT_TRUE(backend.state().applied_placements.empty());

    YUCCA_EXPECT_TRUE(controller.handle_event(LayoutReapplyRequestedEvent{}).has_value());
    YUCCA_EXPECT_EQ(backend.state().apply_layout_count, layout_applications + 1);
    YUCCA_EXPECT_TRUE(backend.state().last_layout_force);
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_retries_layout_placements_that_backend_skipped)
{
    const auto config_path = unique_config_path("yucca-runtime-layout-retry-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    backend.state().partial_layout_failure = true;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    backend.state().partial_layout_failure = false;
    backend.state().applied_placements.clear();
    const int failed_applications = backend.state().apply_layout_count;
    YUCCA_EXPECT_TRUE(
        controller.handle_event(LayoutReapplyRequestedEvent{.force = false}).has_value()
    );
    YUCCA_EXPECT_EQ(backend.state().apply_layout_count, failed_applications + 1);
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});

    backend.state().applied_placements.clear();
    YUCCA_EXPECT_TRUE(
        controller.handle_event(LayoutReapplyRequestedEvent{.force = false}).has_value()
    );
    YUCCA_EXPECT_EQ(backend.state().apply_layout_count, failed_applications + 1);
    YUCCA_EXPECT_TRUE(backend.state().applied_placements.empty());

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_coalesces_reapply_bursts_but_preserves_later_forced_reapply)
{
    const auto config_path = unique_config_path("yucca-runtime-reapply-coalesce-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    const int initialized_applications = backend.state().apply_layout_count;
    backend.state().queued_events.emplace_back(LayoutReapplyRequestedEvent{});
    backend.state().queued_events.emplace_back(LayoutReapplyRequestedEvent{});
    backend.state().queued_events.emplace_back(LayoutReapplyRequestedEvent{});
    backend.state().queued_events.emplace_back(ReconcileRequestedEvent{});
    YUCCA_EXPECT_TRUE(controller.run_once().has_value());
    YUCCA_EXPECT_EQ(backend.state().apply_layout_count, initialized_applications + 1);

    backend.state().queued_events.emplace_back(LayoutReapplyRequestedEvent{.force = false});
    backend.state().queued_events.emplace_back(
        WindowMinimizedChangedEvent{
            .window = first_runtime_window,
            .minimized = true,
        }
    );
    backend.state().queued_events.emplace_back(LayoutReapplyRequestedEvent{});
    YUCCA_EXPECT_TRUE(controller.run_once().has_value());
    YUCCA_EXPECT_EQ(backend.state().apply_layout_count, initialized_applications + 3);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_prunes_removed_windows_from_layout_diff_cache)
{
    const auto config_path = unique_config_path("yucca-runtime-layout-prune-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    backend.state().windows.pop_back();
    // Drive past the consecutive-missing-reconciles threshold so the
    // dropped window actually leaves the layout cache.
    for(int i = 0; i < 12; ++i)
    {
        YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
    }
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{1});

    backend.state().windows.push_back(
        NativeWindowSnapshot{
            .id = second_runtime_window,
            .facts = normal_window("two"),
            .workspace_hint = std::nullopt
        }
    );
    backend.state().applied_placements.clear();
    YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});
    YUCCA_EXPECT_EQ(backend.state().applied_placements.back().window, second_runtime_window);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_no_op_reconcile_does_not_resync_workspaces)
{
    // Regression for the EVENT_OBJECT_CREATE flood: in production the
    // Win32 backend fires a ReconcileRequestedEvent on every top-level
    // OS-window creation (tooltips, popups, IMEs, browser children,
    // notifications). Each one used to unconditionally mark the
    // workspace-sync flag dirty and round-trip through the Virtual
    // Desktop COM API, which burned CPU and starved real user events.
    // After the idempotence guard a reconcile that discovers no model
    // change must not produce any further `sync_workspaces` calls.
    const auto config_path = unique_config_path("yucca-runtime-noop-reconcile-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    // One steady-state reconcile to flush any pending sync from
    // initialize(), then snapshot the baseline.
    YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
    const auto baseline_syncs = backend.state().synced_workspace_batches.size();

    for(int i = 0; i < 50; ++i)
    {
        YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
    }
    YUCCA_EXPECT_EQ(backend.state().synced_workspace_batches.size(), baseline_syncs);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_diffs_focus_only_layout_changes)
{
    const auto config_path = unique_config_path("yucca-runtime-focus-diff-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    const int layout_applications = backend.state().apply_layout_count;
    const auto workspace_syncs = backend.state().synced_workspace_batches.size();
    backend.state().applied_placements.clear();
    backend.state().call_log.clear();
    backend.state().focused_windows.clear();
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowFocusedEvent{
                                  .window = first_runtime_window,
                              }
                          )
                          .has_value());

    YUCCA_EXPECT_EQ(backend.state().apply_layout_count, layout_applications + 1);
    YUCCA_EXPECT_EQ(backend.state().synced_workspace_batches.size(), workspace_syncs);
    // A naked WindowFocusedEvent (default `foreground_already_changed`
    // == false) models the tab-strip click path: the non-activating
    // overlay leaves OS foreground untouched, so the controller must
    // drive `backend.focus_window` to surface the newly-visible tab.
    YUCCA_EXPECT_EQ(backend.state().focused_windows.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(backend.state().focused_windows.front(), first_runtime_window);
    YUCCA_EXPECT_EQ(backend.state().call_log.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(backend.state().call_log.front(), std::string{"apply"});
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});
    YUCCA_EXPECT_EQ(backend.state().applied_placements.front().window, first_runtime_window);
    YUCCA_EXPECT_TRUE(backend.state().applied_placements.front().focused);
    YUCCA_EXPECT_EQ(backend.state().applied_placements.back().window, second_runtime_window);
    YUCCA_EXPECT_TRUE(!backend.state().applied_placements.back().focused);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_window_focused_event_from_os_hook_skips_backend_focus)
{
    // Regression test for the foreground-feedback storm. When the OS
    // tells us (via EVENT_SYSTEM_FOREGROUND) that foreground has
    // already moved to a managed window, the controller must update
    // its internal model but MUST NOT call `backend.focus_window` --
    // that would synthesize another foreground change, re-fire the
    // hook, and indefinitely replenish a stale event queue.
    const auto config_path = unique_config_path("yucca-runtime-focus-os-synced-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    backend.state().applied_placements.clear();
    backend.state().call_log.clear();
    backend.state().focused_windows.clear();

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowFocusedEvent{
                                  .window = first_runtime_window,
                                  .foreground_already_changed = true,
                              }
                          )
                          .has_value());

    // The layout was updated and re-applied -- the focused placement
    // reflects the OS-driven focus change.
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});
    YUCCA_EXPECT_EQ(backend.state().applied_placements.front().window, first_runtime_window);
    YUCCA_EXPECT_TRUE(backend.state().applied_placements.front().focused);

    // ...but the controller never touched the backend's focus path.
    YUCCA_EXPECT_TRUE(backend.state().focused_windows.empty());

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_alternating_os_focus_events_do_not_thrash_backend)
{
    // Storm scenario: the user mashes Alt+Left fast, the queue ends up
    // with alternating WindowFocusedEvent(A), WindowFocusedEvent(B)
    // from the foreground hook. Before the
    // `foreground_already_changed` discriminator existed, each event
    // would slip past the layout-state echo guard (the previous event
    // had just flipped the layout) and call `backend.focus_window`,
    // which fired `SetForegroundWindow`, which re-fired the hook, ad
    // infinitum. Assert that no matter how many hook events arrive,
    // the backend's focus path is never invoked.
    const auto config_path = unique_config_path("yucca-runtime-focus-storm-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    backend.state().focused_windows.clear();

    for(int i = 0; i < 32; ++i)
    {
        const auto window = (i % 2 == 0) ? first_runtime_window : second_runtime_window;
        YUCCA_EXPECT_TRUE(controller
                              .handle_event(
                                  WindowFocusedEvent{
                                      .window = window,
                                      .foreground_already_changed = true,
                                  }
                              )
                              .has_value());
    }

    YUCCA_EXPECT_TRUE(backend.state().focused_windows.empty());

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_drag_drop_moves_window_in_tree_without_reconcile)
{
    const auto config_path = unique_config_path("yucca-runtime-drag-drop-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    const int window_enumerations = backend.state().enumerate_windows_count;
    const int layout_applications = backend.state().apply_layout_count;
    backend.state().applied_placements.clear();
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowDragCompletedEvent{
                                  .window = second_runtime_window,
                                  .rectangle = Rect{10, 20, 500, 500},
                                  .cursor = Point{250, 25},
                              }
                          )
                          .has_value());

    YUCCA_EXPECT_EQ(backend.state().enumerate_windows_count, window_enumerations);
    YUCCA_EXPECT_EQ(backend.state().apply_layout_count, layout_applications + 1);
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});
    YUCCA_EXPECT_EQ(backend.state().applied_placements[0].window, second_runtime_window);
    YUCCA_EXPECT_EQ(backend.state().applied_placements[0].rectangle, (Rect{10, 20, 1000, 250}));
    YUCCA_EXPECT_TRUE(backend.state().applied_placements[0].focused);
    YUCCA_EXPECT_EQ(backend.state().applied_placements[1].window, first_runtime_window);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_mouse_resize_updates_layout_weights_without_reconcile)
{
    const auto config_path = unique_config_path("yucca-runtime-mouse-resize-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    const int window_enumerations = backend.state().enumerate_windows_count;
    const int layout_applications = backend.state().apply_layout_count;
    backend.state().applied_placements.clear();
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowResizeCompletedEvent{
                                  .window = first_runtime_window,
                                  .rectangle = Rect{10, 20, 700, 500},
                              }
                          )
                          .has_value());

    YUCCA_EXPECT_EQ(backend.state().enumerate_windows_count, window_enumerations);
    YUCCA_EXPECT_EQ(backend.state().apply_layout_count, layout_applications + 1);
    YUCCA_EXPECT_TRUE(backend.state().last_layout_force);
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});
    YUCCA_EXPECT_EQ(backend.state().applied_placements[0].rectangle, (Rect{10, 20, 700, 500}));
    YUCCA_EXPECT_EQ(backend.state().applied_placements[1].rectangle, (Rect{710, 20, 300, 500}));

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_mouse_resize_does_not_retry_dirty_workspace_sync)
{
    const auto config_path = unique_config_path("yucca-runtime-resize-sync-skip-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    backend.state().fail_workspace_sync = true;
    YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
    backend.state().fail_workspace_sync = false;
    const auto sync_count = backend.state().synced_workspace_batches.size();
    backend.state().applied_placements.clear();

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowResizeCompletedEvent{
                                  .window = first_runtime_window,
                                  .rectangle = Rect{10, 20, 700, 500},
                              }
                          )
                          .has_value());

    YUCCA_EXPECT_EQ(backend.state().synced_workspace_batches.size(), sync_count);
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});
    YUCCA_EXPECT_TRUE(backend.state().last_layout_force);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_drag_drop_snaps_back_when_cursor_is_far_from_targets)
{
    const auto config_path = unique_config_path("yucca-runtime-drag-nearest-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    const int layout_applications = backend.state().apply_layout_count;
    backend.state().applied_placements.clear();
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowDragCompletedEvent{
                                  .window = first_runtime_window,
                                  .rectangle = Rect{10, 20, 500, 500},
                                  .cursor = Point{5000, 5000},
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(backend.state().apply_layout_count, layout_applications + 1);
    YUCCA_EXPECT_TRUE(backend.state().last_layout_force);
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});
    YUCCA_EXPECT_EQ(backend.state().applied_placements.front().window, first_runtime_window);
    YUCCA_EXPECT_EQ(backend.state().applied_placements.front().rectangle, (Rect{10, 20, 500, 500}));

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_drag_drop_handles_direction_edges_and_missing_targets)
{
    const auto config_path = unique_config_path("yucca-runtime-drag-direction-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    {
        FakeBackend backend;
        std::ostringstream diagnostics;
        WindowManagerController controller{backend, options_for(config_path), diagnostics};
        YUCCA_EXPECT_TRUE(controller.initialize().has_value());

        YUCCA_EXPECT_TRUE(controller
                              .handle_event(
                                  WindowDragCompletedEvent{
                                      .window = second_runtime_window,
                                      .rectangle = Rect{10, 20, 500, 500},
                                      .cursor = Point{250, 519},
                                  }
                              )
                              .has_value());
        YUCCA_EXPECT_EQ(backend.state().applied_placements.front().window, first_runtime_window);
    }

    {
        FakeBackend backend;
        std::ostringstream diagnostics;
        WindowManagerController controller{backend, options_for(config_path), diagnostics};
        YUCCA_EXPECT_TRUE(controller.initialize().has_value());

        YUCCA_EXPECT_TRUE(controller
                              .handle_event(
                                  WindowDragCompletedEvent{
                                      .window = second_runtime_window,
                                      .rectangle = Rect{10, 20, 500, 500},
                                      .cursor = Point{510, 250},
                                  }
                              )
                              .has_value());
        YUCCA_EXPECT_EQ(backend.state().applied_placements.front().window, first_runtime_window);
    }

    {
        FakeBackend backend;
        std::ostringstream diagnostics;
        WindowManagerController controller{backend, options_for(config_path), diagnostics};
        YUCCA_EXPECT_TRUE(controller.initialize().has_value());

        YUCCA_EXPECT_TRUE(controller
                              .handle_event(
                                  WindowDragCompletedEvent{
                                      .window = first_runtime_window,
                                      .rectangle = Rect{10, 20, 500, 500},
                                      .cursor = Point{509, 250},
                                  }
                              )
                              .has_value());
        YUCCA_EXPECT_EQ(backend.state().applied_placements.front().window, first_runtime_window);
    }

    {
        FakeBackend backend;
        backend.state().windows.resize(1U);
        std::ostringstream diagnostics;
        WindowManagerController controller{backend, options_for(config_path), diagnostics};
        YUCCA_EXPECT_TRUE(controller.initialize().has_value());
        backend.state().applied_placements.clear();

        YUCCA_EXPECT_TRUE(controller
                              .handle_event(
                                  WindowDragCompletedEvent{
                                      .window = first_runtime_window,
                                      .rectangle = Rect{10, 20, 500, 500},
                                      .cursor = Point{5000, 5000},
                                  }
                              )
                              .has_value());
        YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{1});
        YUCCA_EXPECT_TRUE(backend.state().last_layout_force);
    }

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_ignores_unknown_window_state_events)
{
    const auto config_path = unique_config_path("yucca-runtime-unknown-events-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    const int layout_applications = backend.state().apply_layout_count;
    YUCCA_EXPECT_TRUE(
        controller.handle_event(WindowFocusedEvent{.window = WindowId{909}}).has_value()
    );
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowMinimizedChangedEvent{
                                  .window = WindowId{909},
                                  .minimized = true,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowMaximizedChangedEvent{
                                  .window = WindowId{909},
                                  .maximized = true,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(backend.state().apply_layout_count, layout_applications);

    WindowManagerController uninitialized{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(uninitialized
                          .handle_event(
                              WindowDragCompletedEvent{
                                  .window = first_runtime_window,
                                  .rectangle = Rect{10, 20, 500, 500},
                                  .cursor = Point{250, 25},
                              }
                          )
                          .has_value());

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_preserves_managed_minimized_windows_as_strict_tiling_drift)
{
    const auto config_path = unique_config_path("yucca-runtime-minimize-drift-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    backend.state().windows.front().facts.minimized = true;
    backend.state().windows.front().facts.visible = true;
    YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());

    YUCCA_EXPECT_TRUE(controller.layout().is_managed(first_runtime_window));
    YUCCA_EXPECT_TRUE(controller.layout().is_managed(second_runtime_window));
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_minimizes_windows_and_reflows_layout)
{
    const auto config_path = unique_config_path("yucca-runtime-hide-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowMinimizedChangedEvent{
                                  .window = first_runtime_window,
                                  .minimized = true,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});
    YUCCA_EXPECT_EQ(backend.state().applied_placements[0].window, second_runtime_window);
    YUCCA_EXPECT_TRUE(backend.state().applied_placements[0].visible);
    YUCCA_EXPECT_EQ(backend.state().applied_placements[0].rectangle, runtime_work_area);
    YUCCA_EXPECT_EQ(backend.state().applied_placements[1].window, first_runtime_window);
    YUCCA_EXPECT_TRUE(!backend.state().applied_placements[1].visible);
    YUCCA_EXPECT_TRUE(backend.state().applied_placements[1].minimized);

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowMinimizedChangedEvent{
                                  .window = first_runtime_window,
                                  .minimized = false,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});
    YUCCA_EXPECT_EQ(backend.state().applied_placements[0].window, first_runtime_window);
    YUCCA_EXPECT_EQ(backend.state().applied_placements[1].window, second_runtime_window);
    YUCCA_EXPECT_TRUE(backend.state().applied_placements[0].focused);
    YUCCA_EXPECT_TRUE(backend.state().killed_windows.empty());

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_minimized_reconcile_and_restore_do_not_duplicate_windows)
{
    const auto config_path = unique_config_path("yucca-runtime-minimize-restore-loop-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowMinimizedChangedEvent{
                                  .window = first_runtime_window,
                                  .minimized = true,
                              }
                          )
                          .has_value());
    backend.state().windows.front().facts.minimized = true;
    YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
    const auto* minimized =
        find_placement(backend.state().applied_placements, first_runtime_window);
    YUCCA_EXPECT_TRUE(minimized != nullptr);
    YUCCA_EXPECT_TRUE(!minimized->visible);
    YUCCA_EXPECT_TRUE(minimized->minimized);
    YUCCA_EXPECT_EQ(controller.layout().workspaces().front().windows.size(), 2U);

    backend.state().windows.front().facts.minimized = false;
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowMinimizedChangedEvent{
                                  .window = first_runtime_window,
                                  .minimized = false,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(controller.handle_event(ReconcileRequestedEvent{}).has_value());
    const auto* restored = find_placement(backend.state().applied_placements, first_runtime_window);
    YUCCA_EXPECT_TRUE(restored != nullptr);
    YUCCA_EXPECT_TRUE(restored->visible);
    YUCCA_EXPECT_TRUE(restored->focused);
    YUCCA_EXPECT_TRUE(!restored->minimized);
    YUCCA_EXPECT_EQ(controller.layout().workspaces().front().windows.size(), 2U);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_focus_event_does_not_restore_minimized_window)
{
    const auto config_path = unique_config_path("yucca-runtime-minimized-focus-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowMinimizedChangedEvent{
                                  .window = first_runtime_window,
                                  .minimized = true,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowFocusedEvent{
                                  .window = first_runtime_window,
                              }
                          )
                          .has_value());

    const auto minimized = std::ranges::find_if(
        backend.state().applied_placements,
        [](const Placement& placement)
        {
            return placement.window == first_runtime_window;
        }
    );
    YUCCA_EXPECT_TRUE(minimized != backend.state().applied_placements.end());
    YUCCA_EXPECT_TRUE(!minimized->visible);
    YUCCA_EXPECT_TRUE(minimized->minimized);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_native_maximize_enters_workspace_fullscreen)
{
    // The OS-level maximize signal (chrome button click,
    // `WM_SYSCOMMAND` SC_MAXIMIZE, Win+Up) maps onto Yucca's
    // workspace-fullscreen state -- the i3-style interpretation a
    // tiling user expects. The previous behavior of force-reverting
    // the maximize to the tile rectangle made the chrome maximize
    // button look broken (window expanded briefly then snapped back).
    const auto config_path = unique_config_path("yucca-runtime-maximize-test");
    write_config(config_path, "bindsym Mod4+r reload\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    // Record the per-window tile rectangles from the initial tiled
    // layout so we can compare the post-maximize sizes against them.
    YUCCA_EXPECT_EQ(backend.state().applied_placements.size(), std::size_t{2});
    const Rect first_tile = backend.state().applied_placements[0].rectangle;
    const Rect second_tile = backend.state().applied_placements[1].rectangle;
    backend.state().applied_placements.clear();

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowMaximizedChangedEvent{
                                  .window = first_runtime_window,
                                  .maximized = true,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(backend.state().last_layout_force);
    // After maximize: the first window must end up STRICTLY larger
    // than its tile (workspace-fullscreen claims the full work area),
    // and -- critically -- must NOT be at the original tile rect
    // (which is what the previous force-revert policy produced).
    const auto* first_maxed =
        find_placement(backend.state().applied_placements, first_runtime_window);
    YUCCA_EXPECT_TRUE(first_maxed != nullptr);
    YUCCA_EXPECT_TRUE(first_maxed->visible);
    YUCCA_EXPECT_TRUE(first_maxed->focused);
    // The width must grow because the window now claims both columns
    // of the prior tile layout; the height may stay equal in a
    // horizontal split where the tile already spanned the full work
    // area height, so we don't assert on height here.
    YUCCA_EXPECT_TRUE(first_maxed->rectangle.width() > first_tile.width());

    // Toggling maximize off (chrome restore button, restore via the
    // OS Win+Down shortcut) must return the workspace to its prior
    // tiled layout.
    backend.state().applied_placements.clear();
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowMaximizedChangedEvent{
                                  .window = first_runtime_window,
                                  .maximized = false,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(backend.state().last_layout_force);
    const auto* first_restored =
        find_placement(backend.state().applied_placements, first_runtime_window);
    const auto* second_restored =
        find_placement(backend.state().applied_placements, second_runtime_window);
    YUCCA_EXPECT_TRUE(first_restored != nullptr);
    YUCCA_EXPECT_TRUE(second_restored != nullptr);
    YUCCA_EXPECT_EQ(first_restored->rectangle, first_tile);
    YUCCA_EXPECT_EQ(second_restored->rectangle, second_tile);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_surfaces_effect_and_poll_failures_without_desync)
{
    const auto config_path = unique_config_path("yucca-runtime-effect-fail-test");
    write_config(
        config_path,
        R"(bindsym Mod4+l focus right
bindsym Mod4+q kill
bindsym Mod4+Return exec terminal
bindsym Mod4+r reload
)"
    );

    FakeBackend backend;
    backend.state().partial_layout_failure = true;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    YUCCA_EXPECT_TRUE(diagnostics.str().contains("layout skipped"));

    backend.state().fail_focus = true;
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod4+l",
                                  .foreground_window = std::nullopt,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(diagnostics.str().contains("focus failed"));

    backend.state().fail_kill = true;
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod4+q",
                                  .foreground_window = std::nullopt,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(diagnostics.str().contains("close failed"));

    backend.state().fail_process = true;
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod4+Return",
                                  .foreground_window = std::nullopt,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(diagnostics.str().contains("exec failed"));

    backend.state().fail_layout = true;
    YUCCA_EXPECT_TRUE(!controller.handle_event(ReconcileRequestedEvent{}).has_value());

    backend.state().fail_layout = false;
    backend.state().fail_monitors = true;
    YUCCA_EXPECT_TRUE(!controller
                           .handle_event(
                               HotkeyPressedEvent{
                                   .binding = "Mod4+r",
                                   .foreground_window = std::nullopt,
                               }
                           )
                           .has_value());

    backend.state().fail_monitors = false;
    backend.state().fail_poll = true;
    YUCCA_EXPECT_TRUE(!controller.run_once().has_value());

    backend.state().queued_events.emplace_back(ReconcileRequestedEvent{});
    backend.state().fail_poll = false;
    backend.state().fail_monitors = true;
    YUCCA_EXPECT_TRUE(!controller.run_once().has_value());

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_command_errors_and_startup_exec_failures_are_diagnostic)
{
    const auto config_path = unique_config_path("yucca-runtime-command-fail-test");
    write_config(
        config_path,
        R"(bindsym Mod4+q kill
exec startup-app
)"
    );

    FakeBackend backend;
    backend.state().windows.clear();
    backend.state().fail_process = true;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    YUCCA_EXPECT_TRUE(diagnostics.str().contains("startup exec failed"));

    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod4+q",
                                  .foreground_window = std::nullopt,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_TRUE(diagnostics.str().contains("command failed"));

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_run_initializes_and_exits_from_native_event)
{
    const auto config_path = unique_config_path("yucca-runtime-run-test");
    write_config(config_path, "bindsym Mod4+e exit\n");

    FakeBackend backend;
    backend.state().queued_events.emplace_back(ExitRequestedEvent{});
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};

    const auto result = controller.run();
    YUCCA_EXPECT_TRUE(result.has_value());
    YUCCA_EXPECT_EQ(*result, 0);
    YUCCA_EXPECT_TRUE(controller.exit_requested());

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_run_returns_initialization_and_tick_errors)
{
    const auto missing_path = unique_config_path("yucca-runtime-run-missing-test");
    std::filesystem::remove(missing_path);

    FakeBackend missing_backend;
    std::ostringstream missing_diagnostics;
    WindowManagerController missing_controller{
        missing_backend,
        options_for(missing_path),
        missing_diagnostics
    };
    const auto missing_result = missing_controller.run();
    YUCCA_EXPECT_TRUE(!missing_result.has_value());

    const auto config_path = unique_config_path("yucca-runtime-run-tick-fail-test");
    write_config(config_path, "bindsym Mod4+e exit\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    backend.state().fail_poll = true;
    const auto tick_result = controller.run();
    YUCCA_EXPECT_TRUE(!tick_result.has_value());

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_plumbs_client_focused_color_to_backend_apply_layout)
{
    const auto config_path = unique_config_path("yucca-runtime-client-focused-color-test");
    write_config(
        config_path,
        R"(client.focused #112233 #445566 #778899 #aabbcc #ddeeff
default_border pixel 2
)"
    );

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    // The runtime forwards LayoutOptions.focused_border_color on every
    // apply_layout call; with `client.focused`'s five-color form set,
    // the backend must receive child_border (the fifth token).
    YUCCA_EXPECT_EQ(backend.state().last_focus_border_color.red, 0xdd);
    YUCCA_EXPECT_EQ(backend.state().last_focus_border_color.green, 0xee);
    YUCCA_EXPECT_EQ(backend.state().last_focus_border_color.blue, 0xff);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_defaults_focus_border_color_to_red_when_unset)
{
    const auto config_path = unique_config_path("yucca-runtime-focus-color-default-test");
    write_config(
        config_path,
        R"(default_border pixel 2
)"
    );

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());

    // Configs that never declare `client.focused` must keep the
    // historical red indicator -- otherwise existing configs would
    // silently change appearance after upgrading Yucca.
    YUCCA_EXPECT_EQ(backend.state().last_focus_border_color.red, 255);
    YUCCA_EXPECT_EQ(backend.state().last_focus_border_color.green, 0);
    YUCCA_EXPECT_EQ(backend.state().last_focus_border_color.blue, 0);

    std::filesystem::remove(config_path);
}

YUCCA_TEST(runtime_tab_bar_click_on_already_focused_stacked_window_reasserts_layout_and_focus)
{
    const auto config_path = unique_config_path("yucca-runtime-stacked-reassert-test");
    write_config(config_path, "bindsym Mod1+s layout stacking\n");

    FakeBackend backend;
    std::ostringstream diagnostics;
    WindowManagerController controller{backend, options_for(config_path), diagnostics};
    YUCCA_EXPECT_TRUE(controller.initialize().has_value());
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              HotkeyPressedEvent{
                                  .binding = "Mod1+s",
                                  .foreground_window = second_runtime_window,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(controller.layout().focused_window(), second_runtime_window);

    // An OS foreground echo for the already-focused window stays a no-op so
    // it cannot feed a focus storm.
    const int applies_before_echo = backend.state().apply_layout_count;
    backend.state().focused_windows.clear();
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowFocusedEvent{
                                  .window = second_runtime_window,
                                  .foreground_already_changed = true,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(backend.state().apply_layout_count, applies_before_echo);
    YUCCA_EXPECT_TRUE(backend.state().focused_windows.empty());

    // An explicit click on the stacked bar (`foreground_already_changed == false`)
    // for the already-focused window forces a layout reapply and calls
    // `backend.focus_window` so an occluding sibling (such as Teams during
    // window sharing) is sunk and the clicked window resurfaces.
    backend.state().last_layout_force = false;
    YUCCA_EXPECT_TRUE(controller
                          .handle_event(
                              WindowFocusedEvent{
                                  .window = second_runtime_window,
                                  .foreground_already_changed = false,
                              }
                          )
                          .has_value());
    YUCCA_EXPECT_EQ(backend.state().apply_layout_count, applies_before_echo + 1);
    YUCCA_EXPECT_TRUE(backend.state().last_layout_force);
    YUCCA_EXPECT_EQ(backend.state().focused_windows.size(), std::size_t{1});
    YUCCA_EXPECT_EQ(backend.state().focused_windows.front(), second_runtime_window);

    // If the forced reapply fails, propagate the error and do not call focus_window.
    backend.state().focused_windows.clear();
    backend.state().fail_layout = true;
    const auto failed = controller.handle_event(
        WindowFocusedEvent{
            .window = second_runtime_window,
            .foreground_already_changed = false,
        }
    );
    YUCCA_EXPECT_TRUE(!failed.has_value());
    YUCCA_EXPECT_TRUE(backend.state().focused_windows.empty());

    std::filesystem::remove(config_path);
}
