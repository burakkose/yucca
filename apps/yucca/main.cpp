#ifdef _WIN32
    #include "yucca/win32/backend.hpp"

    #include "yucca/runtime/controller.hpp"
#endif

#include "yucca/platform/focus_trace.hpp"

#include <exception>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string_view>

namespace
{

struct CliOptions final
{
    std::optional<std::filesystem::path> config_path;
    bool show_help{false};
    bool show_version{false};
};

[[nodiscard]] bool is_help(std::string_view argument) noexcept
{
    return argument == "--help" || argument == "-h";
}

[[nodiscard]] bool is_version(std::string_view argument) noexcept
{
    return argument == "--version" || argument == "-V";
}

[[nodiscard]] std::optional<CliOptions> parse_arguments(int argument_count, char** arguments)
{
    CliOptions options;
    for(int index = 1; index < argument_count; ++index)
    {
        const std::string_view argument{arguments[index]};
        if(is_help(argument))
        {
            options.show_help = true;
            continue;
        }
        if(is_version(argument))
        {
            options.show_version = true;
            continue;
        }
        if(argument == "--config" && index + 1 < argument_count)
        {
            ++index;
            options.config_path = std::filesystem::path{arguments[index]};
            continue;
        }
        std::cerr << "unsupported argument: " << argument << '\n';
        return std::nullopt;
    }
    return options;
}

void print_help()
{
    std::cout << "usage: yucca [--config PATH] [--version] [--help]\n"
              << "Runs a tiling window manager for Windows that reuses the "
                 "Sway/i3 config grammar.\n"
              << "\n"
              << "Options:\n"
              << "  --config PATH   Load configuration from PATH instead of the "
                 "default search paths.\n"
              << "  --version, -V   Print version and exit.\n"
              << "  --help, -h      Print this help and exit.\n";
}

void print_version()
{
    std::cout << "yucca " << YUCCA_VERSION_STRING << '\n';
}

} // namespace

int main(int argument_count, char** arguments)
{
    try
    {
        // Initialise the diagnostic trace sink before any worker
        // thread spawns. Reads YUCCA_FOCUS_TRACE from the env once;
        // every YUCCA_TRACE / YUCCA_TRACEF site is a relaxed-load
        // no-op until this enables it.
        yucca::platform::focus_trace_init();

        auto cli = parse_arguments(argument_count, arguments);
        if(!cli)
        {
            return 2;
        }
        if(cli->show_help)
        {
            print_help();
            return 0;
        }
        if(cli->show_version)
        {
            print_version();
            return 0;
        }

#ifdef _WIN32
        yucca::win32::Win32Backend backend;
        yucca::runtime::WindowManagerController controller{
            backend,
            yucca::runtime::RuntimeOptions{
                .config_path = cli->config_path,
                .config_search_paths = {},
                .fallback_work_area = yucca::core::Rect{0, 0, 1920, 1080},
                .run_startup_commands = true,
                .strict_tiling = true,
            },
            std::cerr,
        };

        auto result = controller.run();
        if(!result)
        {
            std::cerr << result.error().message << '\n';
            return 1;
        }
        return *result;
#else
        std::cerr << "yucca is a Windows window manager. Build and run this target on "
                     "Windows; Linux builds validate the shared core/runtime logic.\n";
        return 1;
#endif
    }
    catch(const std::exception& exception)
    {
        std::cerr << exception.what() << '\n';
        return 1;
    }
}
