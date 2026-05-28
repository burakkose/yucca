#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace yucca::core
{

/// Backend-collected facts used by the platform-neutral classifier.
struct WindowFacts final
{
    bool visible{false};
    bool has_parent{false};
    bool has_owner{false};
    bool tool_window{false};
    bool app_window{false};
    bool alt_tab_window{false};
    bool cloaked{false};
    bool no_activate{false};
    bool minimized{false};
    /// True when the window has `WS_EX_TOPMOST` set. Floating-overlay
    /// controls (Microsoft Teams' "Sharing control bar", browser
    /// picture-in-picture chrome, in-app HUDs, etc.) routinely use
    /// this to stay above ordinary app windows; the classifier
    /// combines it with the `caption` flag to filter caption-less
    /// topmost popups that almost always represent a host app's
    /// own UI overlay rather than a real top-level window the user
    /// would want tiled.
    bool topmost{false};
    /// True when the window has `WS_CAPTION` set. Real top-level
    /// application windows almost always have a caption (the OS-
    /// drawn title bar); caption-less topmost windows are almost
    /// always overlays.
    bool caption{false};
    std::string process_name;
    std::string class_name;
    std::string title;
};

/// Conservative manageability decision for a discovered top-level window.
enum class WindowDisposition : std::uint8_t
{
    ignored,
    pending,
    managed_tiled,
    managed_floating,
};

/// Classification result plus a diagnostic reason for logs and IPC.
struct ManageDecision final
{
    WindowDisposition disposition{WindowDisposition::ignored};
    std::string reason;
};

/// Tweaks to the default classifier policy.
///
/// The classifier is a pure function of `WindowFacts`, but a small
/// number of contextual decisions need to differ between the daemon's
/// **first** reconcile (when we want to absorb every pre-existing
/// manageable window into the layout, even ones the user had
/// previously minimized to the taskbar) and every subsequent
/// reconcile (when an iconic window is almost always one that has
/// not finished publishing its metadata yet, and deferring it to
/// `pending` lets the next pass classify it cleanly once it
/// un-minimizes on its own). Threading this as an explicit options
/// argument keeps the classifier itself a pure function -- the
/// runtime decides when to flip a knob, the classifier never
/// observes wall-clock state.
struct ClassificationOptions final
{
    /// When `true` (the default, used by ordinary reconciles), a
    /// `facts.minimized == true` window is short-circuited to
    /// `WindowDisposition::pending` so the classifier waits for the
    /// window to surface on its own. When `false` (used by the
    /// runtime's first-reconcile pass), the minimize flag is
    /// ignored by this single rule -- all other classifier checks
    /// (shell class, no-activate, child, ignored process, etc.)
    /// still apply, so a system-tray helper minimized at startup
    /// stays ignored for its other disqualifying traits, not for
    /// being iconic. The downstream effect is that an otherwise
    /// manageable iconic window is admitted to the engine; the
    /// engine's own minimize bookkeeping starts at "not minimized",
    /// the next layout pass computes a tile rect for it, and the
    /// backend's visible-placement path un-minimizes the HWND when
    /// it applies the placement.
    bool defer_minimized_as_pending{true};
};

/// Classifies a window using testable policy rather than raw Win32 calls.
[[nodiscard]] ManageDecision classify_window(const WindowFacts& facts);

/// Variant that accepts caller-supplied `ClassificationOptions`. The
/// no-argument overload is equivalent to passing a default-constructed
/// `ClassificationOptions{}`.
[[nodiscard]] ManageDecision classify_window(
    const WindowFacts& facts,
    const ClassificationOptions& options
);

/// Returns `true` when the window's `(process_name, title_prefix)` pair
/// matches one of the built-in "always-floating overlay" signatures
/// (e.g. Microsoft Teams' "Sharing control bar" toolbar). This is the
/// stable subset of the classifier's ignore rules -- it depends only
/// on identifying metadata the OS does not change without the host
/// app's involvement, so it is safe to re-check on every reconcile
/// pass. The reconciler uses it to auto-forget windows that an app
/// renamed INTO a floating-overlay signature after first management.
/// Reasons like `not visible`, `cloaked`, or `metadata not stable`
/// are deliberately NOT covered here -- those are transient states
/// the existing cull-threshold path handles independently.
[[nodiscard]] bool matches_ignored_title_signature(const WindowFacts& facts) noexcept;

/// Returns `true` when the window matches one of the built-in
/// "always-floating pop-up" rules (a `floating_classes` class name
/// or a `floating_title_signatures` `(process, title prefix)`
/// pair). The reconciler uses it to demote a window that was first
/// classified as `managed_tiled` (e.g., because the title or class
/// hadn't stabilised yet) once the app's identifying metadata
/// settles into a known floating-pop-up signature -- without this,
/// the demotion only happens at first management and the window
/// is stuck tiled for the rest of its lifetime.
[[nodiscard]] bool matches_floating_classification(const WindowFacts& facts) noexcept;

/// Returns a stable diagnostic name for a classification disposition.
[[nodiscard]] std::string_view disposition_name(WindowDisposition disposition) noexcept;

} // namespace yucca::core
