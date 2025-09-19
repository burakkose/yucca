#include "hotkey.hpp"

#include "yucca/platform/backend.hpp"

#include <cstddef>
#include <cwctype>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "string_utils.hpp"
#include <imm.h>
#include <minwindef.h>
#include <windef.h>
#include <windows.h>

namespace yucca::win32::detail
{

namespace
{

/// Parses a single token (between '+' delimiters) into its virtual-key
/// code. Handles single ASCII letters/digits, named keys (return, space,
/// arrows, etc.), and function keys F1-F24. Returns nullopt for unknown
/// tokens so the caller can surface the failing binding to the user.
[[nodiscard]] std::optional<UINT> parse_virtual_key(std::wstring_view token)
{
    const auto lowered = lower_ascii(token);
    if(lowered.size() == 1)
    {
        const wchar_t character = lowered.front();
        if(character >= L'a' && character <= L'z')
        {
            return static_cast<UINT>(std::towupper(character));
        }
        if(character >= L'0' && character <= L'9')
        {
            return static_cast<UINT>(character);
        }
    }

    if(lowered == L"return" || lowered == L"enter")
    {
        return VK_RETURN;
    }
    if(lowered == L"space")
    {
        return VK_SPACE;
    }
    if(lowered == L"tab")
    {
        return VK_TAB;
    }
    if(lowered == L"escape" || lowered == L"esc")
    {
        return VK_ESCAPE;
    }
    if(lowered == L"left")
    {
        return VK_LEFT;
    }
    if(lowered == L"right")
    {
        return VK_RIGHT;
    }
    if(lowered == L"up")
    {
        return VK_UP;
    }
    if(lowered == L"down")
    {
        return VK_DOWN;
    }

    if(lowered.size() >= 2 && lowered.front() == L'f')
    {
        if(lowered.size() > 3)
        {
            return std::nullopt;
        }

        int function_index = 0;
        for(std::size_t index = 1; index < lowered.size(); ++index)
        {
            if(lowered[index] < L'0' || lowered[index] > L'9')
            {
                return std::nullopt;
            }
            function_index = (function_index * 10) + static_cast<int>(lowered[index] - L'0');
        }
        if(function_index >= 1 && function_index <= 24)
        {
            return static_cast<UINT>(VK_F1 + function_index - 1);
        }
    }

    return std::nullopt;
}

} // namespace

std::optional<ParsedHotkey> parse_hotkey(std::string_view key)
{
    const auto wide_key = utf8_to_wide(key);
    if(wide_key.empty())
    {
        return std::nullopt;
    }

    ParsedHotkey parsed;
    std::size_t start = 0;
    while(start < wide_key.size())
    {
        const auto end = wide_key.find(L'+', start);
        const auto token =
            wide_key.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start);
        const auto lowered = lower_ascii(token);
        if(lowered == L"mod1" || lowered == L"alt")
        {
            parsed.modifiers |= MOD_ALT;
        }
        else if(lowered == L"mod4" || lowered == L"super" || lowered == L"win")
        {
            parsed.modifiers |= MOD_WIN;
        }
        else if(lowered == L"ctrl" || lowered == L"control")
        {
            parsed.modifiers |= MOD_CONTROL;
        }
        else if(lowered == L"shift")
        {
            parsed.modifiers |= MOD_SHIFT;
        }
        else if(const auto virtual_key = parse_virtual_key(token))
        {
            parsed.virtual_key = *virtual_key;
        }
        else
        {
            return std::nullopt;
        }

        if(end == std::wstring::npos)
        {
            break;
        }
        start = end + 1;
    }

    if(parsed.virtual_key == 0)
    {
        return std::nullopt;
    }
    return parsed;
}

void HotkeyRegistry::bind_to(HWND window) noexcept
{
    m_affinity.assert_current();
    m_window = window;
}

platform::HotkeyRegistrationResult HotkeyRegistry::register_hotkey(
    int id,
    std::string_view key,
    UINT modifiers,
    UINT virtual_key
)
{
    m_affinity.assert_current();
    if(m_window == nullptr)
    {
        return platform::HotkeyRegistrationResult{
            .key = std::string{key},
            .registered = false,
            .message = "hotkey registry is not bound to a message window",
        };
    }
    if(RegisterHotKey(m_window, id, modifiers, virtual_key) == FALSE)
    {
        return platform::HotkeyRegistrationResult{
            .key = std::string{key},
            .registered = false,
            .message = last_error_message("RegisterHotKey failed"),
        };
    }

    auto result_key = std::string{key};
    {
        const std::scoped_lock lock{m_mutex};
        m_hotkeys.emplace(id, result_key);
    }
    return platform::HotkeyRegistrationResult{
        .key = std::move(result_key),
        .registered = true,
        .message = {},
    };
}

std::optional<std::string> HotkeyRegistry::key_for(int id) const
{
    const std::scoped_lock lock{m_mutex};
    const auto hotkey = m_hotkeys.find(id);
    if(hotkey == m_hotkeys.end())
    {
        return std::nullopt;
    }
    return hotkey->second;
}

void HotkeyRegistry::reset() noexcept
{
    m_affinity.assert_current();
    const std::scoped_lock lock{m_mutex};
    if(m_window != nullptr)
    {
        for(const auto& [id, key] : m_hotkeys)
        {
            static_cast<void>(key);
            static_cast<void>(UnregisterHotKey(m_window, id));
        }
    }
    m_hotkeys.clear();
}

} // namespace yucca::win32::detail
