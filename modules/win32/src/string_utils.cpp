#include "string_utils.hpp"

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

#include <errhandlingapi.h>
#include <minwindef.h>
#include <stringapiset.h>
#include <windows.h>
#include <winerror.h>
#include <winnls.h>
#include <winnt.h>

namespace yucca::win32::detail
{

std::string wide_to_utf8(std::wstring_view text)
{
    if(text.empty())
    {
        return {};
    }
    const int required = WideCharToMultiByte(
        CP_UTF8,
        0,
        text.data(),
        static_cast<int>(text.size()),
        nullptr,
        0,
        nullptr,
        nullptr
    );
    if(required <= 0)
    {
        return {};
    }
    std::string result(static_cast<std::size_t>(required), '\0');
    static_cast<void>(WideCharToMultiByte(
        CP_UTF8,
        0,
        text.data(),
        static_cast<int>(text.size()),
        result.data(),
        required,
        nullptr,
        nullptr
    ));
    return result;
}

std::wstring utf8_to_wide(std::string_view text)
{
    if(text.empty())
    {
        return {};
    }
    const int required = MultiByteToWideChar(
        CP_UTF8,
        MB_ERR_INVALID_CHARS,
        text.data(),
        static_cast<int>(text.size()),
        nullptr,
        0
    );
    if(required <= 0)
    {
        return {};
    }
    std::wstring result(static_cast<std::size_t>(required), L'\0');
    static_cast<void>(MultiByteToWideChar(
        CP_UTF8,
        MB_ERR_INVALID_CHARS,
        text.data(),
        static_cast<int>(text.size()),
        result.data(),
        required
    ));
    return result;
}

std::string last_error_message(std::string_view prefix)
{
    const DWORD error = GetLastError();
    if(error == ERROR_SUCCESS)
    {
        return std::string{prefix};
    }

    std::array<wchar_t, 1024> buffer{};
    const DWORD size = FormatMessageW(
        FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        error,
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        buffer.data(),
        static_cast<DWORD>(buffer.size()),
        nullptr
    );
    std::string message{prefix};
    message += " (";
    message += std::to_string(error);
    message += ')';
    if(size != 0)
    {
        message += ": ";
        message += wide_to_utf8(std::wstring_view{buffer.data(), size});
    }
    return message;
}

std::wstring lower_ascii(std::wstring_view text)
{
    std::wstring lowered;
    lowered.reserve(text.size());
    for(const auto character : text)
    {
        if(character >= L'A' && character <= L'Z')
        {
            lowered.push_back(static_cast<wchar_t>(character + (L'a' - L'A')));
            continue;
        }
        lowered.push_back(character);
    }
    return lowered;
}

} // namespace yucca::win32::detail
