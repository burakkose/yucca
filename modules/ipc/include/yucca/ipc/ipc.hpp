#pragma once

#include <cstddef>
#include <string_view>

namespace yucca::ipc
{

inline constexpr const wchar_t* command_pipe_name = LR"(\\.\pipe\yucca.command)";
inline constexpr std::size_t max_command_bytes =
    static_cast<std::size_t>(64) * static_cast<std::size_t>(1024);
inline constexpr std::string_view ok_response{"ok\n"};
inline constexpr std::string_view error_response_prefix{"error: "};

} // namespace yucca::ipc
