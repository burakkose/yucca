#include "yucca/core/classification.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <string_view>
#include <utility>

namespace yucca::core
{
namespace
{

constexpr std::array shell_classes{
    "Shell_TrayWnd",
    "Shell_SecondaryTrayWnd",
    "Progman",
    "WorkerW",
    "DV2ControlHost",
};

constexpr std::array ignored_content_classes{
    "Windows.UI.Core.CoreWindow",
    "TaskManagerWindow",
};

constexpr std::array ignored_processes{
    "Taskmgr.exe",
    "TextInputHost.exe",
    // Windows Snipping Tool. When Yucca tiles its capture overlay
    // the screen-capture region selector and resulting screenshot
    // both end up misaligned (the tool measures coordinates against
    // the OS-positioned overlay, not the WM-relocated one), so the
    // user gets corrupt screenshots. Leave it entirely unmanaged
    // so it floats at the position the OS assigns. Covers both the
    // Windows 11 `SnippingTool.exe` (unified app) and the legacy
    // Windows 10 `ScreenClippingHost.exe` (Snip & Sketch host).
    "SnippingTool.exe",
    "ScreenClippingHost.exe",
};

/// Windows whose `(process, title prefix)` pair matches a known
/// floating UI overlay that the host application keeps top-most and
/// positions itself (sharing toolbars, picture-in-picture controls,
/// system-tray fly-out menus that briefly become top-level, ...).
/// Yucca ignores these so the host app's positioning stands and the
/// overlay does not get pulled into the tile layout. The match is on
/// `(process, title prefix)` because the class name is typically
/// shared with the host app's main window (e.g., `TeamsWebView` is
/// used by every Microsoft Teams top-level window), so a class-only
/// rule would either over-ignore (kill the whole app) or under-match
/// (catch nothing).
struct IgnoredTitleSignature final
{
    const char* process_name{};
    const char* title_prefix{};
};

constexpr std::array ignored_title_signatures{
    // Microsoft Teams' floating "sharing control bar" toolbar that
    // pops up while the user is sharing a screen / window. Teams
    // positions and re-positions it itself; tiling it shows up as
    // an unwanted extra pane that disappears the moment the user
    // stops sharing.
    IgnoredTitleSignature{
        .process_name = "ms-teams.exe",
        .title_prefix = "Sharing control bar",
    },
    // Microsoft Teams' floating compact Picture-in-Picture meeting
    // window spawned during screen sharing (holds the Stop Sharing,
    // mute, and speaker video controls). Teams creates it as a small
    // fixed-size overlay; tiling stretches it across the full screen
    // and breaks its controls.
    IgnoredTitleSignature{
        .process_name = "ms-teams.exe",
        .title_prefix = "Meeting compact view",
    },
};

/// Windows whose `(process, title prefix)` pair matches a known
/// transient pop-up dialog the host application opens at its own
/// position and expects to keep there (notification banners,
/// reminder pop-ups, app-driven option panels, ...). Yucca keeps
/// tracking these (so they can still be `$mod+drag`'d, marked, or
/// destroyed via the engine) but classifies them as
/// `managed_floating` so they do NOT participate in the tile
/// layout. The match key is `(process, title prefix)` for the same
/// reason as `IgnoredTitleSignature`: class names are typically
/// shared between the pop-up and the host app's main window, so a
/// class-only rule would either over-match (float the whole app's
/// main window too) or under-match (catch nothing).
struct FloatingTitleSignature final
{
    const char* process_name{};
    const char* title_prefix{};
};

constexpr std::array floating_title_signatures{
    // Classic Outlook reminders pop-up. Title is typically
    // "1 Reminder(s)" / "N Reminder(s)" / "Reminder"; `OUTLOOK.EXE`
    // opens it as an independent top-level (no owner) so the
    // default classifier would otherwise tile it. The dedicated
    // reminder form class `RctrlReminderForm` is matched separately
    // by `floating_classes` below; this signature is the
    // belt-and-suspenders catch for builds that rename the class.
    FloatingTitleSignature{
        .process_name = "outlook.exe",
        .title_prefix = "Reminder",
    },
    // New Outlook (Outlook Monarch). The pop-up is hosted as a
    // separate `olk.exe` top-level with the same "Reminder" title
    // prefix.
    FloatingTitleSignature{
        .process_name = "olk.exe",
        .title_prefix = "Reminder",
    },
};

/// Window classes that always belong to floating, app-positioned
/// pop-ups regardless of process. These are extremely specific
/// classes private to one app feature -- generic classes
/// (`#32770`, `WindowsForms*`, ...) DO NOT belong here because
/// they're shared with the host app's own dialogs and tiling.
constexpr std::array floating_classes{
    // Classic Outlook reminders pop-up. The class is private to
    // the reminder form and not shared with any other Outlook
    // window, so a class-only match is safe and catches every
    // language/title variant.
    "RctrlReminderForm",
};

[[nodiscard]] bool ascii_equals_ignore_case(std::string_view left, std::string_view right) noexcept
{
    return left.size() == right.size()
        && std::ranges::equal(
               left,
               right,
               [](char lhs, char rhs)
               {
                   return std::tolower(static_cast<unsigned char>(lhs))
                       == std::tolower(static_cast<unsigned char>(rhs));
               }
        );
}

[[nodiscard]] bool is_shell_class(std::string_view class_name) noexcept
{
    return std::ranges::any_of(
        shell_classes,
        [class_name](const auto* shell_class)
        {
            return class_name == shell_class;
        }
    );
}

[[nodiscard]] bool is_ignored_class(std::string_view class_name) noexcept
{
    return std::ranges::any_of(
        ignored_content_classes,
        [class_name](const auto* ignored_class)
        {
            return class_name == ignored_class;
        }
    );
}

[[nodiscard]] bool is_ignored_process(std::string_view process_name) noexcept
{
    return std::ranges::any_of(
        ignored_processes,
        [process_name](const auto* ignored_process)
        {
            return ascii_equals_ignore_case(process_name, ignored_process);
        }
    );
}

[[nodiscard]] bool is_ignored_title_signature(
    std::string_view process_name,
    std::string_view title
) noexcept
{
    return std::ranges::any_of(
        ignored_title_signatures,
        [process_name, title](const auto& signature)
        {
            return ascii_equals_ignore_case(process_name, signature.process_name)
                && title.starts_with(signature.title_prefix);
        }
    );
}

[[nodiscard]] bool is_floating_title_signature(
    std::string_view process_name,
    std::string_view title
) noexcept
{
    return std::ranges::any_of(
        floating_title_signatures,
        [process_name, title](const auto& signature)
        {
            return ascii_equals_ignore_case(process_name, signature.process_name)
                && title.starts_with(signature.title_prefix);
        }
    );
}

[[nodiscard]] bool is_floating_class(std::string_view class_name) noexcept
{
    return std::ranges::any_of(
        floating_classes,
        [class_name](const auto* floating_class)
        {
            return class_name == floating_class;
        }
    );
}

[[nodiscard]] ManageDecision decision(WindowDisposition disposition, std::string reason)
{
    return ManageDecision{
        .disposition = disposition,
        .reason = std::move(reason),
    };
}

} // namespace

ManageDecision classify_window(const WindowFacts& facts)
{
    return classify_window(facts, ClassificationOptions{});
}

ManageDecision classify_window(const WindowFacts& facts, const ClassificationOptions& options)
{
    if(is_shell_class(facts.class_name))
    {
        return decision(WindowDisposition::ignored, "shell window");
    }
    if(is_ignored_class(facts.class_name) || is_ignored_process(facts.process_name))
    {
        return decision(WindowDisposition::ignored, "system utility window");
    }
    if(is_ignored_title_signature(facts.process_name, facts.title))
    {
        return decision(
            WindowDisposition::ignored,
            "floating UI overlay (process+title signature)"
        );
    }
    // Catch host-app floating overlays at first management even when
    // the title hasn't yet been renamed into a known signature.
    // Microsoft Teams' "Sharing control bar" (topmost, no caption) and
    // "Meeting compact view" (caption, neither WS_THICKFRAME nor
    // WS_MAXIMIZEBOX) briefly appear with a neutral title before Teams
    // renames them; this style-based check stops Yucca from tiling and
    // stretching them on creation. Restricted to a small allow-list of
    // host processes so regular apps are unaffected.
    if(ascii_equals_ignore_case(facts.process_name, "ms-teams.exe")
       && ((facts.topmost && !facts.caption) || (facts.caption && !facts.resizable)))
    {
        return decision(
            WindowDisposition::ignored,
            "floating UI overlay (host overlay popup style)"
        );
    }
    if(!facts.visible)
    {
        return decision(WindowDisposition::ignored, "not visible");
    }
    if(facts.no_activate)
    {
        return decision(WindowDisposition::ignored, "no-activate window");
    }
    if(facts.has_parent)
    {
        return decision(WindowDisposition::ignored, "child window");
    }
    if(!facts.alt_tab_window && !facts.app_window)
    {
        return decision(WindowDisposition::ignored, "not an application window");
    }
    if(facts.cloaked || facts.title.empty()
       || (options.defer_minimized_as_pending && facts.minimized))
    {
        return decision(WindowDisposition::pending, "metadata not stable");
    }
    if(facts.has_owner || (facts.tool_window && !facts.app_window))
    {
        return decision(WindowDisposition::managed_floating, "transient window");
    }
    if(is_floating_class(facts.class_name))
    {
        return decision(
            WindowDisposition::managed_floating,
            "app-positioned floating pop-up (class signature)"
        );
    }
    if(is_floating_title_signature(facts.process_name, facts.title))
    {
        return decision(
            WindowDisposition::managed_floating,
            "app-positioned floating pop-up (process+title signature)"
        );
    }
    return decision(WindowDisposition::managed_tiled, "normal top-level window");
}

bool matches_ignored_title_signature(const WindowFacts& facts) noexcept
{
    return is_ignored_title_signature(facts.process_name, facts.title);
}

bool matches_floating_classification(const WindowFacts& facts) noexcept
{
    return is_floating_class(facts.class_name)
        || is_floating_title_signature(facts.process_name, facts.title);
}

bool should_passthrough_hotkeys_to_fullscreen(const NativeFullscreenFacts& facts) noexcept
{
    if(facts.chrome_stripped_by_wm || facts.has_caption || facts.has_thickframe)
    {
        return false;
    }
    if(is_shell_class(facts.class_name) || is_ignored_class(facts.class_name))
    {
        return false;
    }
    if(!facts.window_rect.is_valid() || !facts.monitor_rect.is_valid())
    {
        return false;
    }
    constexpr int slack = 4;
    const auto covers = [](Rect actual, Rect bounds) noexcept
    {
        return bounds.is_valid() && actual.x() <= bounds.x() + slack
            && actual.y() <= bounds.y() + slack && actual.right() >= bounds.right() - slack
            && actual.bottom() >= bounds.bottom() - slack;
    };
    if(covers(facts.window_rect, facts.monitor_rect))
    {
        return true;
    }
    return (facts.engine_fullscreen || facts.observed_with_caption)
        && covers(facts.window_rect, facts.work_area_rect);
}

std::string_view disposition_name(WindowDisposition disposition) noexcept
{
    switch(disposition)
    {
        case WindowDisposition::ignored:
            return "ignored";
        case WindowDisposition::pending:
            return "pending";
        case WindowDisposition::managed_tiled:
            return "managed_tiled";
        case WindowDisposition::managed_floating:
            return "managed_floating";
    }
    return "unknown";
}

} // namespace yucca::core
