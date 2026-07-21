#include "yucca/core/classification.hpp"
#include "yucca/core/command.hpp"
#include "yucca/core/event.hpp"
#include "yucca/core/layout.hpp"
#include "yucca/core/types.hpp"
#include "yucca/platform/backend.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <iostream>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "yucca/runtime/controller.hpp"

#ifdef _WIN32
// clang-format off
#include <processthreadsapi.h>
#include <psapi.h>
// clang-format on
#endif

using namespace yucca::core;
using namespace yucca::platform;
using namespace yucca::runtime;

namespace
{

constexpr Rect bench_work_area{0, 0, 1920, 1080};
constexpr std::size_t layout_iterations = 20'000U;
constexpr std::size_t runtime_iterations = 5'000U;
constexpr std::size_t scale_iterations = 2'000U;
constexpr std::size_t scale_window_count = 100U;
constexpr std::size_t churn_iterations = 1'000U;

[[nodiscard]] Command parse_or_throw(std::string_view text)
{
    auto command = parse_command(text);
    if(!command)
    {
        throw std::runtime_error{command.error().message};
    }
    return *std::move(command);
}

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
        .process_name = "bench.exe",
        .class_name = "BenchWindow",
        .title = std::move(title),
    };
}

struct BenchmarkResult final
{
    std::string_view name;
    std::size_t iterations{};
    std::chrono::nanoseconds elapsed{};
    std::uint64_t checksum{};
};

template<typename Function>
[[nodiscard]] BenchmarkResult run_benchmark(
    std::string_view name,
    std::size_t iterations,
    Function function
)
{
    std::uint64_t checksum = 0;
    const auto start = std::chrono::steady_clock::now();
    for(std::size_t index = 0; index < iterations; ++index)
    {
        checksum += function(index);
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    return BenchmarkResult{
        .name = name,
        .iterations = iterations,
        .elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed),
        .checksum = checksum,
    };
}

void print_result(const BenchmarkResult& result)
{
    const auto per_iteration =
        result.iterations == 0U
            ? 0.0
            : static_cast<double>(result.elapsed.count()) / static_cast<double>(result.iterations);
    std::cout << result.name << ": " << result.iterations << " iterations, "
              << result.elapsed.count() << " ns total, " << per_iteration
              << " ns/iteration, checksum " << result.checksum << '\n';
}

void report_peak_memory()
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX counters{};
    if(GetProcessMemoryInfo(
           GetCurrentProcess(),
           reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
           sizeof(counters)
       )
       != 0)
    {
        constexpr double kib = 1024.0;
        std::cout << "memory.peak_working_set: "
                  << (static_cast<double>(counters.PeakWorkingSetSize) / kib)
                  << " KiB, working_set: " << (static_cast<double>(counters.WorkingSetSize) / kib)
                  << " KiB, private: " << (static_cast<double>(counters.PrivateUsage) / kib)
                  << " KiB\n";
    }
#endif
}

[[nodiscard]] std::uint64_t placement_checksum(std::span<const Placement> placements)
{
    std::uint64_t checksum = 0;
    for(const auto& placement : placements)
    {
        checksum += placement.window.value();
        checksum += static_cast<std::uint64_t>(std::max(0, placement.rectangle.x()));
        checksum += static_cast<std::uint64_t>(std::max(0, placement.rectangle.y()));
        checksum += static_cast<std::uint64_t>(std::max(0, placement.rectangle.width()));
        checksum += static_cast<std::uint64_t>(std::max(0, placement.rectangle.height()));
        checksum += placement.visible ? 17U : 3U;
        checksum += placement.focused ? 31U : 5U;
    }
    return checksum;
}

class BenchmarkBackend final
{
public:
    [[nodiscard]] std::expected<std::vector<NativeWindowSnapshot>, BackendError> enumerate_windows()
    {
        ++enumerate_windows_count;
        return windows;
    }

    [[nodiscard]] std::expected<std::vector<MonitorSnapshot>, BackendError> enumerate_monitors()
    {
        ++enumerate_monitors_count;
        return monitors;
    }

    [[nodiscard]] std::expected<std::vector<HotkeyRegistrationResult>, BackendError>
    register_hotkeys(std::span<const HotkeyBinding> bindings)
    {
        registered_hotkey_count = bindings.size();
        std::vector<HotkeyRegistrationResult> results;
        results.reserve(bindings.size());
        for(const auto& binding : bindings)
        {
            results.push_back(
                HotkeyRegistrationResult{
                    .key = binding.key,
                    .registered = true,
                    .message = {},
                }
            );
        }
        return results;
    }

    [[nodiscard]] static std::expected<std::vector<Event>, BackendError> poll_events()
    {
        return std::vector<Event>{};
    }

    [[nodiscard]] std::expected<WorkspaceSyncReport, BackendError> sync_workspaces(
        std::span<const WorkspaceDesktopSnapshot> workspaces
    )
    {
        ++sync_count;
        synced_window_count = 0;
        for(const auto& workspace : workspaces)
        {
            synced_window_count += workspace.windows.size();
        }
        return WorkspaceSyncReport{};
    }

    [[nodiscard]] static std::expected<std::optional<std::string>, BackendError>
    current_native_workspace(
        std::span<const WorkspaceDesktopSnapshot> /*unused*/
    )
    {
        return std::optional<std::string>{};
    }

    [[nodiscard]] static std::expected<std::optional<std::string>, BackendError>
    native_workspace_for_window(WindowId /*unused*/)
    {
        return std::optional<std::string>{};
    }

    [[nodiscard]] std::expected<std::vector<PlacementResult>, BackendError> apply_layout(
        std::span<const Placement> placements,
        LayoutApplyOptions /*unused*/
    )
    {
        ++apply_count;
        last_checksum = placement_checksum(placements);
        std::vector<PlacementResult> results;
        results.reserve(placements.size());
        for(const auto& placement : placements)
        {
            results.push_back(
                PlacementResult{
                    .window = placement.window,
                    .applied = true,
                    .message = {},
                }
            );
        }
        return results;
    }

    [[nodiscard]] std::expected<void, BackendError> focus_window(WindowId window)
    {
        last_focused = window;
        return {};
    }

    [[nodiscard]] static std::expected<void, BackendError> kill_window(WindowId /*unused*/)
    {
        return {};
    }

    [[nodiscard]] static std::expected<void, BackendError> run_process(std::string_view /*unused*/)
    {
        return {};
    }

    std::vector<NativeWindowSnapshot> windows;
    std::vector<MonitorSnapshot> monitors{
        MonitorSnapshot{
            .id = MonitorId{1},
            .work_area = bench_work_area,
            .primary = true,
        },
    };
    std::optional<WindowId> last_focused;
    std::size_t registered_hotkey_count{};
    std::size_t synced_window_count{};
    std::uint64_t last_checksum{};
    int enumerate_windows_count{};
    int enumerate_monitors_count{};
    int sync_count{};
    int apply_count{};
};

[[nodiscard]] LayoutEngine populated_layout(std::size_t window_count)
{
    LayoutEngine engine{bench_work_area};
    for(std::size_t index = 0; index < window_count; ++index)
    {
        const auto inserted = engine.insert_window(WindowId{index + 1U});
        if(!inserted)
        {
            throw std::runtime_error{inserted.error().message};
        }
    }
    return engine;
}

[[nodiscard]] BenchmarkResult benchmark_directional_focus()
{
    auto engine = populated_layout(16U);
    const std::array commands{
        parse_or_throw("focus left"),
        parse_or_throw("focus right"),
        parse_or_throw("focus up"),
        parse_or_throw("focus down"),
    };
    return run_benchmark(
        "core.directional_focus",
        layout_iterations,
        [&](std::size_t index)
        {
            const auto applied = engine.apply_command(commands[index % commands.size()]);
            if(!applied)
            {
                return std::uint64_t{};
            }
            return engine.focused_window().value_or(WindowId{}).value();
        }
    );
}

[[nodiscard]] BenchmarkResult benchmark_keyboard_resize()
{
    auto engine = populated_layout(8U);
    const std::array commands{
        parse_or_throw("resize grow width 10 px"),
        parse_or_throw("resize shrink width 10 px"),
    };
    return run_benchmark(
        "core.keyboard_resize",
        layout_iterations,
        [&](std::size_t index)
        {
            const auto applied = engine.apply_command(commands[index % commands.size()]);
            if(!applied)
            {
                return std::uint64_t{};
            }
            const auto placements = engine.compute_placements();
            return placement_checksum(placements);
        }
    );
}

[[nodiscard]] BenchmarkResult benchmark_layout_scale()
{
    auto engine = populated_layout(scale_window_count);
    return run_benchmark(
        "core.layout_compute_100",
        scale_iterations,
        [&](std::size_t /*index*/)
        {
            const auto placements = engine.compute_placements();
            return placement_checksum(placements);
        }
    );
}

[[nodiscard]] BenchmarkResult benchmark_layout_churn()
{
    auto engine = populated_layout(scale_window_count);
    std::uint64_t next_id = scale_window_count + 1U;
    return run_benchmark(
        "core.layout_insert_remove",
        churn_iterations,
        [&](std::size_t index)
        {
            const WindowId fresh{next_id++};
            const auto inserted = engine.insert_window(fresh);
            if(!inserted)
            {
                return std::uint64_t{};
            }
            const auto victim =
                WindowId{static_cast<std::uint64_t>((index % scale_window_count) + 1U)};
            engine.remove_window(victim);
            const auto placements = engine.compute_placements();
            return placement_checksum(placements);
        }
    );
}

[[nodiscard]] BenchmarkBackend benchmark_backend()
{
    BenchmarkBackend backend;
    backend.windows.reserve(12U);
    for(std::size_t index = 0; index < 12U; ++index)
    {
        backend.windows.push_back(
            NativeWindowSnapshot{
                .id = WindowId{index + 1U},
                .facts = normal_window("bench-" + std::to_string(index)),
                .workspace_hint = std::nullopt,
            }
        );
    }
    return backend;
}

[[nodiscard]] WindowManagerController<BenchmarkBackend> benchmark_controller(
    BenchmarkBackend& backend,
    std::ostringstream& diagnostics
)
{
    return WindowManagerController<BenchmarkBackend>{
        backend,
        RuntimeOptions{
            .config_path = std::nullopt,
            .config_search_paths = std::vector<std::filesystem::path>{},
            .fallback_work_area = bench_work_area,
            .run_startup_commands = false,
            .strict_tiling = true,
        },
        diagnostics,
    };
}

[[nodiscard]] BenchmarkResult benchmark_workspace_switch()
{
    auto backend = benchmark_backend();
    std::ostringstream diagnostics;
    auto controller = benchmark_controller(backend, diagnostics);
    if(auto initialized = controller.initialize(); !initialized)
    {
        throw std::runtime_error{initialized.error().message};
    }

    return run_benchmark(
        "runtime.workspace_switch",
        runtime_iterations,
        [&](std::size_t index)
        {
            const auto* const binding = index % 2U == 0U ? "Mod1+1" : "Mod1+2";
            if(auto handled = controller.handle_event(
                   HotkeyPressedEvent{
                       .binding = binding,
                       .foreground_window = std::nullopt,
                   }
               );
               !handled)
            {
                throw std::runtime_error{handled.error().message};
            }
            return backend.last_checksum + static_cast<std::uint64_t>(backend.sync_count);
        }
    );
}

[[nodiscard]] BenchmarkResult benchmark_drag_snapback()
{
    auto backend = benchmark_backend();
    std::ostringstream diagnostics;
    auto controller = benchmark_controller(backend, diagnostics);
    if(auto initialized = controller.initialize(); !initialized)
    {
        throw std::runtime_error{initialized.error().message};
    }

    return run_benchmark(
        "runtime.drag_snapback",
        runtime_iterations,
        [&](std::size_t index)
        {
            if(auto handled = controller.handle_event(
                   WindowDragCompletedEvent{
                       .window = WindowId{1},
                       .rectangle = Rect{100, 100, 640, 480},
                       .cursor =
                           Point{
                               .x = 10'000 + static_cast<int>(index % 17U),
                               .y = 10'000,
                           },
                   }
               );
               !handled)
            {
                throw std::runtime_error{handled.error().message};
            }
            return backend.last_checksum + static_cast<std::uint64_t>(backend.apply_count);
        }
    );
}

} // namespace

int main()
{
    try
    {
        print_result(benchmark_directional_focus());
        print_result(benchmark_keyboard_resize());
        print_result(benchmark_layout_scale());
        print_result(benchmark_layout_churn());
        print_result(benchmark_workspace_switch());
        print_result(benchmark_drag_snapback());
        report_peak_memory();
    }
    catch(const std::exception& exception)
    {
        std::cerr << exception.what() << '\n';
        return 1;
    }
    return 0;
}
