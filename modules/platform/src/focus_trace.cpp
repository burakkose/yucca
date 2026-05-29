#include "yucca/platform/focus_trace.hpp"

#if YUCCA_FOCUS_TRACE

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
        // share.h declares _SH_DENYWR; stdio.h declares _fsopen. Both
        // are Microsoft extensions whose canonical homes are the C
        // headers, and <windows.h> arms the target-architecture macros
        // that the SDK's processthreadsapi.h needs to resolve
        // GetCurrentThreadId. Suppress include-cleaner on the support
        // headers because the libc++ wrappers (<cstdio>) do not
        // re-export _fsopen.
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

namespace detail
{
// Runtime gate. Stays false until focus_trace_init() opens the sink.
// All hot-path checks read this with a relaxed load -- they are
// already wrapped in an `if (focus_trace_enabled()) [[unlikely]]`
// branch so a stale read just means one trace gets dropped during
// init, never a torn write or memory-order violation.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
std::atomic<bool> focus_trace_runtime_enabled{false};
} // namespace detail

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

TraceSink& sink() noexcept
{
    static TraceSink instance;
    return instance;
}

// Cross-platform thread-safe getenv wrapper. Yucca never mutates the
// process environment after startup, so getenv is effectively safe to
// call here; the concurrency-mt-unsafe suppression is intentional and
// documented.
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

[[nodiscard]] std::optional<std::filesystem::path> resolve_trace_path(
    std::string_view value
) noexcept
{
    try
    {
        if(value.empty() || value == "1" || value == "true" || value == "TRUE")
        {
    #ifdef _WIN32
            auto temp = safe_getenv(env_temp);
            if(!temp.has_value())
            {
                temp = safe_getenv(env_tmp);
            }
            std::filesystem::path path =
                temp.has_value() ? std::filesystem::path{*temp} : std::filesystem::path{"."};
            path /= default_filename;
            return path;
    #else
            return std::filesystem::temp_directory_path() / default_filename;
    #endif
        }
        return std::filesystem::path{value};
    }
    catch(...)
    {
        return std::nullopt;
    }
}

} // namespace

void focus_trace_init() noexcept
{
    static std::once_flag once;
    std::call_once(
        once,
        []() noexcept
        {
            try
            {
                const auto env = safe_getenv(env_var_name);
                if(!env.has_value())
                {
                    return;
                }
                const auto path = resolve_trace_path(*env);
                if(!path.has_value())
                {
                    return;
                }
                std::FILE* opened = nullptr;
    #ifdef _WIN32
                // _fsopen with _SH_DENYWR lets external readers
                // (powershell, notepad, ...) tail the trace while the
                // daemon writes.
                opened = ::_fsopen(path->string().c_str(), "w", _SH_DENYWR);
    #else
                opened = std::fopen(path->string().c_str(), "w");
    #endif
                if(opened == nullptr)
                {
                    return;
                }
                std::setvbuf(opened, nullptr, _IOLBF, 4096);
                sink().file = opened;
                // Release-store: a subsequent relaxed load on the hot
                // path may observe `true` without a fence, but the file
                // pointer write above is sequenced before the store and
                // any thread that reads `true` will then go through a
                // mutex-protected emit which synchronises with this
                // store via the standard library's mutex acquire.
                detail::focus_trace_runtime_enabled.store(true, std::memory_order_release);
            }
            catch(...) // NOLINT(bugprone-empty-catch)
            {
                // Init must never throw. A failure leaves the runtime
                // gate disabled and every YUCCA_TRACE* call becomes the
                // relaxed-load-and-branch no-op.
            }
        }
    );
}

namespace detail
{

void focus_trace_emit(std::string_view tag, std::string_view detail_text) noexcept
{
    auto& s = sink();
    if(s.file == nullptr)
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
        // pulled in transitively via <windows.h>; include-cleaner
        // only sees the umbrella header.
        // NOLINTNEXTLINE(misc-include-cleaner)
        const unsigned long thread_id = ::GetCurrentThreadId();
    #else
        const unsigned long thread_id = 0;
    #endif
        const std::scoped_lock lock{s.mutex};
        if(detail_text.empty())
        {
            std::println(s.file, "[{}.{:03}] [tid={}] {}", seconds, millis, thread_id, tag);
        }
        else
        {
            std::println(
                s.file,
                "[{}.{:03}] [tid={}] {}: {}",
                seconds,
                millis,
                thread_id,
                tag,
                detail_text
            );
        }
        std::fflush(s.file);
    }
    catch(...) // NOLINT(bugprone-empty-catch)
    {
        // Trace must never throw out to the caller. We cannot log
        // via focus_trace itself (would recurse), so the line is
        // dropped.
    }
}

} // namespace detail

} // namespace yucca::platform

#else // YUCCA_FOCUS_TRACE == 0

namespace yucca::platform
{

void focus_trace_init() noexcept
{
    // Compile-time gate is off; the runtime sink is never opened.
}

} // namespace yucca::platform

#endif
