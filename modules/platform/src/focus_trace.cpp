#include "yucca/platform/focus_trace.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <optional>
#include <print>
#include <string>
#include <string_view>

#ifdef _WIN32
    #define WIN32_LEAN_AND_MEAN
    #define NOMINMAX
    // share.h declares _SH_DENYWR; stdio.h declares _fsopen. Both are
    // Microsoft extensions whose canonical homes are the C headers, and
    // <windows.h> arms the target-architecture macros that the SDK's
    // processthreadsapi.h needs to resolve GetCurrentThreadId. Suppress
    // include-cleaner on the support headers because the libc++ wrappers
    // (<cstdio>) do not re-export _fsopen.
    #include <share.h> // NOLINT(misc-include-cleaner)
    // NOLINTNEXTLINE(modernize-deprecated-headers,misc-include-cleaner)
    #include <stdio.h>
    // <windows.h> arms the target-architecture macros for the SDK
    // headers below and is the canonical home of GetCurrentThreadId
    // on this toolchain configuration.
    #include <windows.h> // NOLINT(misc-include-cleaner)
#endif

namespace yucca::platform
{

namespace
{

constexpr const char* env_var_name = "YUCCA_FOCUS_TRACE";
#ifdef _WIN32
constexpr const char* env_temp = "TEMP";
constexpr const char* env_tmp = "TMP";
#endif
constexpr std::string_view default_filename = "yucca-focus.log";

struct TraceSink final
{
    std::FILE* file{nullptr};
    std::mutex mutex;
};

// Cross-platform thread-safe getenv wrapper. Returns std::nullopt when unset
// or on allocation failure. The returned std::string is caller-owned so the
// result stays valid even if a later environment mutation invalidates the
// underlying buffer.
//
// Yucca never mutates the process environment after startup, so getenv is
// effectively safe to call from multiple threads here; the suppression is
// intentional and documented.
std::optional<std::string> safe_getenv(const char* name) noexcept
{
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    const char* value = std::getenv(name);
    if(value == nullptr)
    {
        return std::nullopt;
    }
    try
    {
        return std::string{value};
    }
    catch(...)
    {
        return std::nullopt;
    }
}

TraceSink* acquire_sink() noexcept
{
    static std::atomic<int> state{0}; // 0: uninit, 1: initialising, 2: ready, 3: disabled
    static TraceSink sink;

    int expected = 0;
    if(state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel))
    {
        try
        {
            const auto env = safe_getenv(env_var_name);
            if(!env.has_value())
            {
                state.store(3, std::memory_order_release);
                return nullptr;
            }

            std::filesystem::path path;
            const std::string_view value{*env};
            if(value.empty() || value == "1" || value == "true" || value == "TRUE")
            {
#ifdef _WIN32
                auto temp = safe_getenv(env_temp);
                if(!temp.has_value())
                {
                    temp = safe_getenv(env_tmp);
                }
                path = temp.has_value() ? std::filesystem::path{*temp} : std::filesystem::path{"."};
                path /= default_filename;
#else
                path = std::filesystem::temp_directory_path() / default_filename;
#endif
            }
            else
            {
                path = std::filesystem::path{value};
            }

            std::FILE* opened = nullptr;
#ifdef _WIN32
            // _fsopen with _SH_DENYWR lets external readers (powershell,
            // notepad, ...) tail the trace while the daemon writes.
            opened = ::_fsopen(path.string().c_str(), "w", _SH_DENYWR);
#else
            opened = std::fopen(path.string().c_str(), "w");
#endif
            if(opened == nullptr)
            {
                state.store(3, std::memory_order_release);
                return nullptr;
            }
            std::setvbuf(opened, nullptr, _IOLBF, 4096);
            sink.file = opened;
            state.store(2, std::memory_order_release);
            return &sink;
        }
        catch(...)
        {
            state.store(3, std::memory_order_release);
            return nullptr;
        }
    }

    while(true)
    {
        const int current = state.load(std::memory_order_acquire);
        if(current == 2)
        {
            return &sink;
        }
        if(current == 3)
        {
            return nullptr;
        }
        // Spin briefly while another thread initialises. Sink setup
        // happens once per process so this loop terminates fast.
    }
}

} // namespace

void focus_trace(std::string_view tag, std::string_view detail) noexcept
{
    auto* sink = acquire_sink();
    if(sink == nullptr)
    {
        return;
    }
    try
    {
        const auto now = std::chrono::system_clock::now();
        const auto since_epoch = now.time_since_epoch();
        const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(since_epoch).count();
        const auto millis =
            std::chrono::duration_cast<std::chrono::milliseconds>(since_epoch).count() % 1000;
#ifdef _WIN32
        // GetCurrentThreadId is documented in <processthreadsapi.h>,
        // pulled in transitively via <windows.h>; include-cleaner only
        // sees the umbrella header.
        // NOLINTNEXTLINE(misc-include-cleaner)
        const unsigned long thread_id = ::GetCurrentThreadId();
#else
        const unsigned long thread_id = 0;
#endif
        const std::scoped_lock lock{sink->mutex};
        if(detail.empty())
        {
            std::println(sink->file, "[{}.{:03}] [tid={}] {}", seconds, millis, thread_id, tag);
        }
        else
        {
            std::println(
                sink->file,
                "[{}.{:03}] [tid={}] {}: {}",
                seconds,
                millis,
                thread_id,
                tag,
                detail
            );
        }
        std::fflush(sink->file);
    }
    catch(...) // NOLINT(bugprone-empty-catch)
    {
        // Trace must never throw out to the caller. We cannot log via
        // focus_trace itself (would recurse), so the line is dropped.
    }
}

} // namespace yucca::platform
