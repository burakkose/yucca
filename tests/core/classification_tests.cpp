#include "yucca/core/classification.hpp"
#include "yucca/core/types.hpp"

#include <bit>
#include <cstdint>
#include <string_view>

#include "test_support.hpp"

using namespace yucca::core;

namespace
{

[[nodiscard]] WindowFacts normal_window()
{
    return WindowFacts{
        .visible = true,
        .alt_tab_window = true,
        .process_name = "WindowsTerminal.exe",
        .class_name = "ApplicationFrameWindow",
        .title = "Terminal",
    };
}

} // namespace

YUCCA_TEST(classifier_manages_normal_top_level_windows_as_tiled)
{
    const auto decision = classify_window(normal_window());
    YUCCA_EXPECT_EQ(decision.disposition, WindowDisposition::managed_tiled);
    YUCCA_EXPECT_EQ(disposition_name(decision.disposition), std::string_view{"managed_tiled"});
}

YUCCA_TEST(classifier_ignores_shell_invisible_child_and_no_activate_windows)
{
    auto shell = normal_window();
    shell.class_name = "Shell_TrayWnd";
    YUCCA_EXPECT_EQ(classify_window(shell).disposition, WindowDisposition::ignored);

    auto invisible = normal_window();
    invisible.visible = false;
    YUCCA_EXPECT_EQ(classify_window(invisible).disposition, WindowDisposition::ignored);

    auto no_activate = normal_window();
    no_activate.no_activate = true;
    YUCCA_EXPECT_EQ(classify_window(no_activate).disposition, WindowDisposition::ignored);

    auto child = normal_window();
    child.has_parent = true;
    YUCCA_EXPECT_EQ(classify_window(child).disposition, WindowDisposition::ignored);

    auto popup = normal_window();
    popup.alt_tab_window = false;
    YUCCA_EXPECT_EQ(classify_window(popup).disposition, WindowDisposition::ignored);

    auto core_window = normal_window();
    core_window.process_name = "SystemSettings.exe";
    core_window.class_name = "Windows.UI.Core.CoreWindow";
    YUCCA_EXPECT_EQ(classify_window(core_window).disposition, WindowDisposition::ignored);

    auto task_manager = normal_window();
    task_manager.process_name = "Taskmgr.exe";
    task_manager.class_name = "TaskManagerWindow";
    YUCCA_EXPECT_EQ(classify_window(task_manager).disposition, WindowDisposition::ignored);

    auto snipping_tool = normal_window();
    snipping_tool.process_name = "SnippingTool.exe";
    snipping_tool.class_name = "Microsoft.UI.Content.DesktopChildSiteBridge";
    snipping_tool.title = "Snipping Tool";
    YUCCA_EXPECT_EQ(classify_window(snipping_tool).disposition, WindowDisposition::ignored);

    auto snip_and_sketch = normal_window();
    snip_and_sketch.process_name = "ScreenClippingHost.exe";
    snip_and_sketch.class_name = "ScreenClippingHostWindow";
    snip_and_sketch.title = "Snip & Sketch";
    YUCCA_EXPECT_EQ(classify_window(snip_and_sketch).disposition, WindowDisposition::ignored);
}

YUCCA_TEST(classifier_defers_unstable_window_metadata)
{
    auto cloaked = normal_window();
    cloaked.cloaked = true;
    YUCCA_EXPECT_EQ(classify_window(cloaked).disposition, WindowDisposition::pending);

    auto minimized = normal_window();
    minimized.minimized = true;
    YUCCA_EXPECT_EQ(classify_window(minimized).disposition, WindowDisposition::pending);

    auto untitled = normal_window();
    untitled.title.clear();
    YUCCA_EXPECT_EQ(classify_window(untitled).disposition, WindowDisposition::pending);
}

YUCCA_TEST(classifier_admits_minimized_window_when_caller_opts_in)
{
    // First-reconcile policy: the daemon admits manageable windows
    // that happen to be minimized at startup so the user does not
    // have to hunt their existing windows down out of the taskbar.
    auto minimized = normal_window();
    minimized.minimized = true;
    const ClassificationOptions startup_options{.defer_minimized_as_pending = false};
    YUCCA_EXPECT_EQ(
        classify_window(minimized, startup_options).disposition,
        WindowDisposition::managed_tiled
    );

    // Other "metadata not stable" reasons MUST still defer even
    // when the caller opts into admitting minimized windows; we are
    // only relaxing the minimize rule, not the cloaked or empty-title
    // rules (those signal a window that genuinely is not ready to
    // be managed yet).
    auto cloaked = normal_window();
    cloaked.cloaked = true;
    YUCCA_EXPECT_EQ(
        classify_window(cloaked, startup_options).disposition,
        WindowDisposition::pending
    );
    auto untitled = normal_window();
    untitled.title.clear();
    YUCCA_EXPECT_EQ(
        classify_window(untitled, startup_options).disposition,
        WindowDisposition::pending
    );

    // The same fact set must still be rejected when the caller has
    // not opted in (the default policy applied by every reconcile
    // after the first one).
    YUCCA_EXPECT_EQ(
        classify_window(minimized, ClassificationOptions{}).disposition,
        WindowDisposition::pending
    );

    // The startup policy never overrides hard ignore rules: a
    // minimized window that ALSO matches an ignored-class rule
    // stays ignored.
    auto ignored = normal_window();
    ignored.minimized = true;
    ignored.process_name = "Taskmgr.exe";
    ignored.class_name = "TaskManagerWindow";
    YUCCA_EXPECT_EQ(
        classify_window(ignored, startup_options).disposition,
        WindowDisposition::ignored
    );
}

YUCCA_TEST(classifier_floats_transient_windows)
{
    auto owned = normal_window();
    owned.has_owner = true;
    YUCCA_EXPECT_EQ(classify_window(owned).disposition, WindowDisposition::managed_floating);

    auto tool = normal_window();
    tool.tool_window = true;
    YUCCA_EXPECT_EQ(classify_window(tool).disposition, WindowDisposition::managed_floating);
    YUCCA_EXPECT_EQ(disposition_name(WindowDisposition::ignored), std::string_view{"ignored"});
    YUCCA_EXPECT_EQ(disposition_name(WindowDisposition::pending), std::string_view{"pending"});
    YUCCA_EXPECT_EQ(
        disposition_name(WindowDisposition::managed_floating),
        std::string_view{"managed_floating"}
    );
}

YUCCA_TEST(classifier_names_unknown_diagnostic_values_safely)
{
    const auto unknown = std::bit_cast<WindowDisposition>(std::uint8_t{255});
    YUCCA_EXPECT_EQ(disposition_name(unknown), std::string_view{"unknown"});
}

YUCCA_TEST(classifier_ignores_teams_sharing_control_bar_overlay)
{
    // Real-session reproduction: starting a screen-share in Microsoft
    // Teams spawns a small toolbar Teams positions itself across the
    // top of the screen. Its class name (`TeamsWebView`) is the same
    // as every other Teams top-level window, so a class-only rule
    // would either kill the whole app or catch nothing. The signature
    // matcher pairs the process name with a title prefix to single
    // out the overlay without disturbing the rest of Teams.
    auto sharing_bar = normal_window();
    sharing_bar.process_name = "ms-teams.exe";
    sharing_bar.class_name = "TeamsWebView";
    sharing_bar.title = "Sharing control bar | Microsoft Teams";
    YUCCA_EXPECT_EQ(classify_window(sharing_bar).disposition, WindowDisposition::ignored);

    // Teams' main app window uses the same class name but a totally
    // different title; it must still tile.
    auto main_window = normal_window();
    main_window.process_name = "ms-teams.exe";
    main_window.class_name = "TeamsWebView";
    main_window.title = "Microsoft Teams";
    YUCCA_EXPECT_EQ(classify_window(main_window).disposition, WindowDisposition::managed_tiled);
}

YUCCA_TEST(classifier_ignores_teams_topmost_caption_less_popup_overlay)
{
    // Catches the Sharing control bar at FIRST classification, BEFORE
    // Microsoft Teams renames the HWND's title into the
    // `"Sharing control bar | Microsoft Teams"` signature. The toolbar
    // is created with a neutral title (just `"Microsoft Teams"`) and
    // renamed a few ticks later; relying on the title alone produces
    // a brief visible flash of the toolbar being tiled. The style-
    // based catch closes that gap by recognising the
    // `(ms-teams.exe, topmost, no caption)` shape, which legitimate
    // top-level Teams windows do not have.
    auto pre_rename_bar = normal_window();
    pre_rename_bar.process_name = "ms-teams.exe";
    pre_rename_bar.class_name = "TeamsWebView";
    pre_rename_bar.title = "Microsoft Teams";
    pre_rename_bar.topmost = true;
    pre_rename_bar.caption = false;
    YUCCA_EXPECT_EQ(classify_window(pre_rename_bar).disposition, WindowDisposition::ignored);

    // Same process, same title, but the OS reports a caption -- this
    // is a regular Teams top-level window (meeting, calendar, chat,
    // or the main app) and must still tile.
    auto regular = normal_window();
    regular.process_name = "ms-teams.exe";
    regular.class_name = "TeamsWebView";
    regular.title = "Microsoft Teams";
    regular.topmost = false;
    regular.caption = true;
    YUCCA_EXPECT_EQ(classify_window(regular).disposition, WindowDisposition::managed_tiled);

    // The style-based catch is process-scoped: a borderless topmost
    // popup from some OTHER process (e.g. a tiling-friendly game
    // launcher that legitimately renders without a caption) must NOT
    // be caught -- the rule is opt-in per known host app, not a
    // blanket "no caption-less topmost popups."
    auto other_process = normal_window();
    other_process.process_name = "OtherApp.exe";
    other_process.class_name = "OtherAppClass";
    other_process.title = "Other App";
    other_process.topmost = true;
    other_process.caption = false;
    YUCCA_EXPECT_EQ(classify_window(other_process).disposition, WindowDisposition::managed_tiled);
}

YUCCA_TEST(classifier_floats_classic_outlook_reminder_form_by_class)
{
    // Classic Outlook opens its reminders pop-up as an independent
    // top-level window (no owner) so the default classifier would
    // otherwise tile it. The dedicated `RctrlReminderForm` class is
    // private to the reminder form -- not shared with the Outlook
    // main window -- so a class-only match is safe and language-
    // agnostic.
    auto reminder = normal_window();
    reminder.process_name = "OUTLOOK.EXE";
    reminder.class_name = "RctrlReminderForm";
    reminder.title = "1 Reminder(s)";
    YUCCA_EXPECT_EQ(classify_window(reminder).disposition, WindowDisposition::managed_floating);

    // Outlook's main window has a different class and must still
    // tile -- the floating-class rule must not over-match.
    auto main_window = normal_window();
    main_window.process_name = "OUTLOOK.EXE";
    main_window.class_name = "rctrl_renwnd32";
    main_window.title = "Inbox - user@example.com - Outlook";
    YUCCA_EXPECT_EQ(classify_window(main_window).disposition, WindowDisposition::managed_tiled);
}

YUCCA_TEST(classifier_floats_outlook_reminder_by_process_title_signature)
{
    // Belt-and-suspenders catch for builds that rename the class.
    // The signature matches classic Outlook (`outlook.exe`) and new
    // Outlook (`olk.exe`) reminder pop-ups by title prefix.
    auto classic = normal_window();
    classic.process_name = "outlook.exe";
    classic.class_name = "WindowsForms10.Window.8.app.0.abcdef_r6_ad1";
    classic.title = "Reminder";
    YUCCA_EXPECT_EQ(classify_window(classic).disposition, WindowDisposition::managed_floating);

    auto monarch = normal_window();
    monarch.process_name = "olk.exe";
    monarch.class_name = "Win32 reminder";
    monarch.title = "Reminders - 2";
    YUCCA_EXPECT_EQ(classify_window(monarch).disposition, WindowDisposition::managed_floating);

    // Same title prefix but a different process must not be caught.
    auto unrelated = normal_window();
    unrelated.process_name = "Notepad.exe";
    unrelated.class_name = "Notepad";
    unrelated.title = "Reminder.txt";
    YUCCA_EXPECT_EQ(classify_window(unrelated).disposition, WindowDisposition::managed_tiled);
}

YUCCA_TEST(fullscreen_passthrough_matches_native_browser_and_rdp_fullscreen)
{
    constexpr Rect monitor{0, 0, 1920, 1080};
    constexpr Rect work_area{0, 0, 1920, 1032};

    // Browser HTML5 / F11 fullscreen covering the monitor (e.g. DevBox RDP in Edge).
    YUCCA_EXPECT_TRUE(should_passthrough_hotkeys_to_fullscreen(
        NativeFullscreenFacts{
            .has_caption = false,
            .has_thickframe = false,
            .chrome_stripped_by_wm = false,
            .observed_with_caption = true,
            .engine_fullscreen = false,
            .class_name = "Chrome_WidgetWin_1",
            .window_rect = monitor,
            .monitor_rect = monitor,
            .work_area_rect = work_area,
        }
    ));

    // Browser HTML5 fullscreen constrained to the work area while the taskbar is visible.
    YUCCA_EXPECT_TRUE(should_passthrough_hotkeys_to_fullscreen(
        NativeFullscreenFacts{
            .has_caption = false,
            .has_thickframe = false,
            .chrome_stripped_by_wm = false,
            .observed_with_caption = true,
            .engine_fullscreen = false,
            .class_name = "Chrome_WidgetWin_1",
            .window_rect = work_area,
            .monitor_rect = monitor,
            .work_area_rect = work_area,
        }
    ));

    // Native fullscreen RDP client (`TscShellContainerClass`) that never had WS_CAPTION.
    YUCCA_EXPECT_TRUE(should_passthrough_hotkeys_to_fullscreen(
        NativeFullscreenFacts{
            .has_caption = false,
            .has_thickframe = false,
            .chrome_stripped_by_wm = false,
            .observed_with_caption = false,
            .engine_fullscreen = false,
            .class_name = "TscShellContainerClass",
            .window_rect = monitor,
            .monitor_rect = monitor,
            .work_area_rect = work_area,
        }
    ));

    // Engine-accepted borderless fullscreen covering the work area.
    YUCCA_EXPECT_TRUE(should_passthrough_hotkeys_to_fullscreen(
        NativeFullscreenFacts{
            .has_caption = false,
            .has_thickframe = false,
            .chrome_stripped_by_wm = false,
            .observed_with_caption = false,
            .engine_fullscreen = true,
            .class_name = "TscShellContainerClass",
            .window_rect = work_area,
            .monitor_rect = monitor,
            .work_area_rect = work_area,
        }
    ));
}

YUCCA_TEST(fullscreen_passthrough_ignores_tiled_wm_stripped_and_shell_windows)
{
    constexpr Rect monitor{0, 0, 1920, 1080};
    constexpr Rect work_area{0, 0, 1920, 1032};
    constexpr Rect half_tile{0, 0, 960, 1032};

    // Normal tiled browser or Yucca `$mod+f` fullscreen keeps WS_CAPTION / WS_THICKFRAME.
    YUCCA_EXPECT_TRUE(!should_passthrough_hotkeys_to_fullscreen(
        NativeFullscreenFacts{
            .has_caption = true,
            .has_thickframe = true,
            .observed_with_caption = true,
            .engine_fullscreen = true,
            .class_name = "Chrome_WidgetWin_1",
            .window_rect = monitor,
            .monitor_rect = monitor,
            .work_area_rect = work_area,
        }
    ));

    // Browser exited from workspace-fullscreen via `$mod+f` into a half-screen tile
    // while JS fullscreen stays active must keep host hotkeys working.
    YUCCA_EXPECT_TRUE(!should_passthrough_hotkeys_to_fullscreen(
        NativeFullscreenFacts{
            .has_caption = false,
            .has_thickframe = false,
            .observed_with_caption = true,
            .engine_fullscreen = false,
            .class_name = "Chrome_WidgetWin_1",
            .window_rect = half_tile,
            .monitor_rect = monitor,
            .work_area_rect = work_area,
        }
    ));

    // Standard Win32 app whose chrome Yucca stripped under `default_border pixel 2`.
    YUCCA_EXPECT_TRUE(!should_passthrough_hotkeys_to_fullscreen(
        NativeFullscreenFacts{
            .has_caption = false,
            .has_thickframe = false,
            .chrome_stripped_by_wm = true,
            .observed_with_caption = true,
            .engine_fullscreen = false,
            .class_name = "Notepad",
            .window_rect = monitor,
            .monitor_rect = monitor,
            .work_area_rect = work_area,
        }
    ));

    // Desktop (`Progman`), taskbar (`Shell_TrayWnd`), and Input Host (`CoreWindow`)
    // cover the monitor without caption/thickframe and must never suppress hotkeys.
    for(const std::string_view shell_class :
        {"Progman", "Shell_TrayWnd", "Windows.UI.Core.CoreWindow"})
    {
        YUCCA_EXPECT_TRUE(!should_passthrough_hotkeys_to_fullscreen(
            NativeFullscreenFacts{
                .has_caption = false,
                .has_thickframe = false,
                .class_name = shell_class,
                .window_rect = monitor,
                .monitor_rect = monitor,
                .work_area_rect = work_area,
            }
        ));
    }

    // Invalid geometry must fail closed (do not pass through).
    YUCCA_EXPECT_TRUE(!should_passthrough_hotkeys_to_fullscreen(
        NativeFullscreenFacts{
            .has_caption = false,
            .has_thickframe = false,
            .class_name = "Chrome_WidgetWin_1",
            .window_rect = Rect{},
            .monitor_rect = monitor,
            .work_area_rect = work_area,
        }
    ));
}

YUCCA_TEST(classifier_ignores_teams_meeting_compact_view_overlay)
{
    auto compact_view = normal_window();
    compact_view.process_name = "ms-teams.exe";
    compact_view.class_name = "TeamsWebView";
    compact_view.title = "Meeting compact view | Meeting with User | Microsoft Teams";
    compact_view.caption = true;
    compact_view.resizable = false;
    YUCCA_EXPECT_EQ(classify_window(compact_view).disposition, WindowDisposition::ignored);
    YUCCA_EXPECT_TRUE(matches_ignored_title_signature(compact_view));

    // Even if a future Teams build makes Meeting compact view resizable,
    // the title signature still ignores and auto-forgets it.
    auto resizable_compact_view = compact_view;
    resizable_compact_view.resizable = true;
    YUCCA_EXPECT_EQ(
        classify_window(resizable_compact_view).disposition,
        WindowDisposition::ignored
    );

    // Pre-rename catch: before WebView2 sets the document title, the
    // compact PiP window arrives as a fixed-size captioned Teams window.
    auto pre_rename_compact = normal_window();
    pre_rename_compact.process_name = "ms-teams.exe";
    pre_rename_compact.class_name = "TeamsWebView";
    pre_rename_compact.title = "Microsoft Teams";
    pre_rename_compact.caption = true;
    pre_rename_compact.resizable = false;
    YUCCA_EXPECT_EQ(classify_window(pre_rename_compact).disposition, WindowDisposition::ignored);

    // Regular Teams top-level windows (Calendar, Chat, Meeting) expose a
    // resizable frame and must continue to tile.
    auto regular_teams = pre_rename_compact;
    regular_teams.resizable = true;
    YUCCA_EXPECT_EQ(classify_window(regular_teams).disposition, WindowDisposition::managed_tiled);

    // Fixed-size rule is scoped to ms-teams.exe so other apps still tile.
    auto other_fixed = pre_rename_compact;
    other_fixed.process_name = "OtherApp.exe";
    YUCCA_EXPECT_EQ(classify_window(other_fixed).disposition, WindowDisposition::managed_tiled);
}
