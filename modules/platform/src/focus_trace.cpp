#include "yucca/platform/focus_trace.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>

#if defined(_WIN32)
    #define WIN32_LEAN_AND_MEAN
    #define NOMINMAX
    #include <share.h>
    #include <windows.h>
#endif

namespace yucca::platform
{

namespace
{

constexpr std::string_view env_var_name = "YUCCA_FOCUS_TRACE";
constexpr std::string_view default_filename = "yucca-focus.log";

struct TraceSink final
{
    std::FILE* file{nullptr};
    std::mutex mutex;
};

TraceSink* acquire_sink() noexcept
{
    static std::atomic<int> state{0}; // 0: uninit, 1: initialising, 2: ready, 3: disabled
    static TraceSink sink;

    int expected = 0;
    if(state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel))
    {
        const char* env = std::getenv(std::string{env_var_name}.c_str());
        if(env == nullptr)
        {
            state.store(3, std::memory_order_release);
            return nullptr;
        }

        std::filesystem::path path;
        const std::string_view value{env};
        if(value.empty() || value == "1" || value == "true" || value == "TRUE")
        {
#if defined(_WIN32)
            const char* temp = std::getenv("TEMP");
            if(temp == nullptr)
            {
                temp = std::getenv("TMP");
            }
            path = (temp != nullptr) ? std::filesystem::path{temp} : std::filesystem::path{"."};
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
#if defined(_WIN32)
        // _fsopen with _SH_DENYWR lets external readers (powershell,
        // notepad, ...) tail the trace while the daemon writes.
        opened = _fsopen(path.string().c_str(), "w", _SH_DENYWR);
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
#if defined(_WIN32)
        const unsigned long thread_id = ::GetCurrentThreadId();
#else
        const unsigned long thread_id = 0;
#endif
        std::lock_guard lock{sink->mutex};
        if(detail.empty())
        {
            std::fprintf(
                sink->file,
                "[%lld.%03lld] [tid=%lu] %.*s\n",
                static_cast<long long>(seconds),
                static_cast<long long>(millis),
                thread_id,
                static_cast<int>(tag.size()),
                tag.data()
            );
        }
        else
        {
            std::fprintf(
                sink->file,
                "[%lld.%03lld] [tid=%lu] %.*s: %.*s\n",
                static_cast<long long>(seconds),
                static_cast<long long>(millis),
                thread_id,
                static_cast<int>(tag.size()),
                tag.data(),
                static_cast<int>(detail.size()),
                detail.data()
            );
        }
        std::fflush(sink->file);
    }
    catch(...)
    {
        // Trace must never throw out to the caller. Drop the line.
    }
}

} // namespace yucca::platform
