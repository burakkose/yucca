#pragma once

#include "yucca/core/effect.hpp"
#include "yucca/core/event.hpp"
#include "yucca/core/layout.hpp"
#include "yucca/platform/backend.hpp"
#include "yucca/platform/logging.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "yucca/config/config.hpp"
#include "yucca/runtime/config_loader.hpp"
#include "yucca/runtime/controller_support.hpp"

namespace yucca::runtime
{

/// Selects how `focus_active_window` interacts with the focus-intent
/// debounce. `debounce_os_bounce` arms a short-lived intent so the
/// `WindowFocusedEvent` handler can re-push the target once if the OS
/// races us (Chromium new-HWND startup bounce); `none` is best-effort.
enum class FocusIntentPolicy : std::uint8_t
{
    none,
    debounce_os_bounce,
};

struct RuntimeOptions final
{
    std::optional<std::filesystem::path> config_path;
    std::optional<std::vector<std::filesystem::path>> config_search_paths;
    core::Rect fallback_work_area{0, 0, 1920, 1080};
    bool run_startup_commands{true};
    bool strict_tiling{false};
};

struct RuntimeDiagnostic final
{
    std::string message;
};

template<platform::BackendLike Backend>
class WindowManagerController final
{
public:
    WindowManagerController(Backend& backend, RuntimeOptions options, std::ostream& diagnostics);
    WindowManagerController(const WindowManagerController&) = delete;
    WindowManagerController& operator=(const WindowManagerController&) = delete;
    WindowManagerController(WindowManagerController&&) = delete;
    WindowManagerController& operator=(WindowManagerController&&) = delete;
    ~WindowManagerController() = default;

    [[nodiscard]] std::expected<void, RuntimeError> initialize();

    [[nodiscard]] std::expected<void, RuntimeError> reload_config();

    [[nodiscard]] std::expected<void, RuntimeError> reconcile_windows();

    [[nodiscard]] std::expected<void, RuntimeError> handle_event(const core::Event& event);

    [[nodiscard]] std::expected<void, RuntimeError> run_once();

    [[nodiscard]] std::expected<int, RuntimeError> run();

    [[nodiscard]] bool exit_requested() const noexcept;

    [[nodiscard]] std::string_view current_mode() const noexcept;

    [[nodiscard]] std::span<const RuntimeDiagnostic> diagnostics() const noexcept;

    [[nodiscard]] const core::LayoutEngine& layout() const noexcept;

private:
    [[nodiscard]] std::expected<void, RuntimeError> apply_command(const core::Command& command);

    [[nodiscard]] std::expected<void, RuntimeError> apply_effect(const core::Effect& effect);

    [[nodiscard]] std::expected<void, RuntimeError> apply_effects(
        std::span<const core::Effect> effects
    );

    [[nodiscard]] std::expected<void, RuntimeError> handle_discovered_window(
        const core::WindowDiscoveredEvent& discovered
    );

    [[nodiscard]] std::expected<void, RuntimeError> apply_current_layout(
        bool force = false,
        bool sync_workspaces = true
    );

    [[nodiscard]] std::expected<void, RuntimeError> apply_layout_snapshot(
        std::vector<core::Placement> placements,
        bool force,
        bool sync_workspaces = true
    );

    /// Applies whatever is currently in `m_cached_placements` without
    /// taking ownership of a fresh snapshot. Shared backend by
    /// `apply_current_layout` (which fills the buffer in place) and
    /// `apply_layout_snapshot` (which moves the caller's vector in
    /// first). Splitting the body out keeps the hot per-tick apply path
    /// allocation-free.
    [[nodiscard]] std::expected<void, RuntimeError> apply_layout_snapshot_inplace(
        bool force,
        bool sync_workspaces
    );

    [[nodiscard]] std::vector<platform::WorkspaceDesktopSnapshot>
    workspace_desktop_snapshot() const;

    [[nodiscard]] bool workspace_desktop_snapshot_changed(
        std::span<const platform::WorkspaceDesktopSnapshot> snapshot
    ) const;

    [[nodiscard]] std::optional<std::string_view> workspace_name_for_window(
        core::WindowId window
    ) const noexcept;

    [[nodiscard]] bool window_is_in_active_workspace(core::WindowId window) const noexcept;

    void remember_cross_workspace_focus(core::WindowId window);

    void clear_pending_focus(core::WindowId window) noexcept;

    void apply_pending_focus_for_active_workspace();

    void focus_active_window(FocusIntentPolicy policy = FocusIntentPolicy::none);

    /// Queries the backend for the workspace currently active on the
    /// native side (e.g., the Yucca workspace mapped to the current
    /// Windows Virtual Desktop) and, when the backend returns a hint
    /// pointing at a configured workspace, switches the layout engine
    /// to it. This must run after `configure_workspaces` but before
    /// `reconcile_windows` so newly-discovered windows route to the
    /// user's existing desktop instead of being force-moved to the
    /// config's first declared workspace.
    void adopt_current_native_workspace();

    void sync_foreground_focus(std::optional<core::WindowId> window);

    [[nodiscard]] std::span<const core::Placement> current_placements_for_navigation();

    [[nodiscard]] std::vector<core::Placement> changed_placements(
        std::span<const core::Placement> placements
    ) const;

    void prune_applied_placements(std::span<const core::Placement> placements);

    void remember_applied_placement(const core::Placement& placement);

    [[nodiscard]] std::expected<void, RuntimeError> register_config_hotkeys();

    void run_startup_commands(bool reload);

    void note(std::string message);

    /// Writes a human-readable snapshot of the engine's current state
    /// (active workspace, per-workspace window list with their key
    /// flags, focus pointers) to `m_diagnostics_stream`. The format is
    /// stable enough for debugging but is not a structured IPC
    /// protocol -- yuccactl currently can't round-trip arbitrary
    /// responses over the named pipe (only `ok`/`error: ...`), so
    /// the dump goes to the daemon's stderr where users can tail it.
    /// Triggered by `TreeCommand` -> `DumpStateEffect`; bound in
    /// dotfiles as `bindsym $mod+... tree` or invoked via
    /// `yuccactl tree`.
    void dump_state_to_diagnostics();

    /// Hasher for `core::WindowId` used by every `unordered_map` keyed on
    /// `WindowId` in this controller. Declared up-front so member function
    /// signatures (e.g., `window_workspace_assignments`) can use the alias
    /// `WindowIdMap<V>` regardless of declaration order.
    struct WindowIdHasher final
    {
        [[nodiscard]] std::size_t operator()(core::WindowId window) const noexcept
        {
            std::uint64_t value = window.value();
            value ^= value >> 33U;
            value *= 0xff51afd7ed558ccdULL;
            value ^= value >> 33U;
            return static_cast<std::size_t>(value);
        }
    };

    template<typename Value>
    using WindowIdMap = std::unordered_map<core::WindowId, Value, WindowIdHasher>;

    /// Builds a `WindowId → workspace_name` lookup from a previously-synced
    /// workspace snapshot. Used by `apply_layout_snapshot` to find each
    /// failed-to-move window's prior workspace before reverting the engine
    /// assignment that the backend was unable to apply.
    [[nodiscard]] WindowIdMap<std::string> window_workspace_assignments(
        std::span<const platform::WorkspaceDesktopSnapshot> snapshot
    ) const;

    /// Reverts engine workspace assignments for every window in
    /// `failed_window_moves` whose previous workspace is known. Returns
    /// `true` when at least one window was successfully moved back, so
    /// the caller knows to recompute placements and force-apply the
    /// corrected layout. Failures (unknown previous workspace, missing
    /// window, current/target workspace identical) are surfaced via
    /// `note()` and do not count toward the return value — only an
    /// actual engine-side revert flips the flag.
    [[nodiscard]] bool revert_failed_workspace_moves(
        std::span<const core::WindowId> failed_window_moves,
        const WindowIdMap<std::string>& previous_assignments
    );

    Backend& m_backend;
    RuntimeOptions m_options;
    std::ostream& m_diagnostics_stream;
    config::Config m_config;
    core::LayoutEngine m_layout;
    std::string m_current_mode{"default"};
    std::vector<core::Placement> m_cached_placements;
    std::vector<core::Placement> m_applied_placements;
    std::vector<platform::WorkspaceDesktopSnapshot> m_synced_workspace_snapshot;
    bool m_workspace_sync_dirty{true};
    std::optional<core::WindowId> m_pending_cross_workspace_focus;
    /// Tracks the intended foreground target after a debounced
    /// `focus_active_window` push so the `WindowFocusedEvent` handler
    /// can re-push once if Windows bounces foreground back to the
    /// previous window. Cleared on destroy, expiry, backend failure,
    /// or supersession by another debounced push.
    struct FocusIntent final
    {
        core::WindowId target;
        std::chrono::steady_clock::time_point deadline;
        int reenforce_count{0};
    };
    std::optional<FocusIntent> m_focus_intent;
    /// Maximum delay between our deliberate push and an OS bounce we
    /// will still re-push against; matches the worst-case Chromium
    /// new-HWND bounce delay we observed (~150 ms) with a margin.
    static constexpr std::chrono::milliseconds focus_intent_debounce_window{250};
    /// Re-push cap per intent. Capped at one so we make exactly one
    /// corrective `SetForegroundWindow` and then accept reality.
    static constexpr int focus_intent_max_reenforcements{1};
    bool m_initialized{false};
    bool m_exit_requested{false};
    std::vector<RuntimeDiagnostic> m_diagnostics;
    /// Per-managed-window count of consecutive reconciles in which the
    /// backend did NOT include the window in `enumerate_windows`. The
    /// reconcile loop only removes a window after the count crosses a
    /// small threshold so transient cloaks (e.g., a Windows Virtual
    /// Desktop switch hiding the window from the current desktop's
    /// enumeration view) don't cause Yucca to drop the window and
    /// force the user to close + reopen it. Real destroys come through
    /// `WindowDestroyedEvent` and bypass this counter entirely.
    WindowIdMap<int> m_consecutive_missing_reconciles;
    /// Maps every observed-but-not-yet-managed window to the Yucca
    /// workspace that was active when we first saw it. When the window
    /// later transitions from `pending` to `managed` (or simply enters
    /// at first management), we use this stored workspace instead of
    /// the current `workspace_hint` -- so a slow-launching app
    /// (e.g. RDP) launched on workspace 3 still ends up on workspace 3
    /// even if the user switched to workspace 1 before the app
    /// finished loading and Windows finally placed the visible window
    /// on the current active desktop. Entries are cleared on
    /// successful insertion and on `WindowDestroyedEvent`.
    WindowIdMap<std::string> m_intended_workspace_for_window;
    /// Per-managed-window count of consecutive reconciles in which the
    /// window was observed as `cloaked-by-shell` while its assigned
    /// yucca workspace is the currently active workspace. Such a
    /// window SHOULD be visible (it's on the workspace the user is
    /// looking at) but Windows has marked it cloaked anyway -- the
    /// canonical example is Explorer's `OperationStatusWindow`
    /// (file-operation progress dialog) which Explorer keeps alive in
    /// cloaked-by-shell state after the operation completes, expecting
    /// to reuse the HWND. The HWND ignores WM_CLOSE/SC_CLOSE so neither
    /// the user nor yucca's `kill` can dismiss it. After
    /// `cloaked_leftover_threshold` consecutive observations the
    /// reconciler auto-forgets the window from the engine. The HWND
    /// stays alive on the OS side; if Windows ever un-cloaks it, the
    /// next reconcile pass re-classifies and re-manages cleanly.
    /// Counter resets to zero whenever the window is observed
    /// non-cloaked or on an inactive workspace. Cleaned up on
    /// `WindowDestroyedEvent`.
    WindowIdMap<int> m_consecutive_cloaked_on_active;
    /// Per-window count of reconciles since the user explicitly asked
    /// yucca to `kill` (close) the window. The counter starts when
    /// the `KillWindowEffect` handler invokes `m_backend.kill_window`
    /// and increments every reconcile pass thereafter. If the window
    /// is still observed in the next enumeration after
    /// `kill_ignored_threshold` reconciles, the reconciler concludes
    /// the HWND is ignoring close messages and auto-forgets it. This
    /// catches the VISIBLE variant of Explorer's
    /// `OperationStatusWindow` leftover (and any other window that
    /// silently ignores `WM_CLOSE`) which the cloaked-leftover heuristic
    /// misses because the leftover isn't necessarily cloaked. Real
    /// windows that respect close messages either come down inside the
    /// debounce window (cleared via `WindowDestroyedEvent`) or were
    /// never tracked here in the first place. Entries are cleaned up
    /// on `WindowDestroyedEvent` and on successful auto-forget.
    WindowIdMap<int> m_reconciles_since_kill_attempt;
    /// Window IDs we've already auto-forgotten via the kill-ignored
    /// heuristic. Required because the HWND is still alive on the OS
    /// side after auto-forget (it ignored `WM_CLOSE` -- that's the
    /// whole reason we forgot it) and the next reconcile pass would
    /// re-discover and re-classify it as a fresh managed window,
    /// putting the leftover right back into the user's tile space.
    /// During reconcile we consult this set BEFORE classifying any
    /// not-yet-managed snapshot and skip the window entirely if it's
    /// listed. Entries are cleared on `WindowDestroyedEvent` so a
    /// genuine destroy-and-recreate (e.g., Explorer eventually tearing
    /// down and rebuilding the HWND) lets the new instance be managed
    /// normally.
    std::unordered_set<core::WindowId, WindowIdHasher> m_dropped_after_kill_ignored;
    /// Per-managed-window cached identifying facts. Captured during
    /// reconcile when a window is first managed (and re-captured on
    /// every reconcile pass that observes the window) so the engine-
    /// side `tree` dump can render human-readable identity (title,
    /// class, process) alongside each `Wxx` ID. Without this, users
    /// looking at `yuccactl tree` get a list of opaque IDs they cannot
    /// correlate to real windows -- the canonical pain point being
    /// "which of my four `Microsoft Teams` windows is the one that
    /// keeps showing up tiled but I do not want." Cleared on
    /// `WindowDestroyedEvent` so stale entries do not pile up.
    struct CachedWindowFacts final
    {
        std::string title;
        std::string class_name;
        std::string process_name;
    };
    WindowIdMap<CachedWindowFacts> m_last_window_facts;
    /// Latches `true` the first time `reconcile_windows()` runs to
    /// completion. The first reconcile passes
    /// `ClassificationOptions{ defer_minimized_as_pending = false }`
    /// so any pre-existing manageable window the user had minimized
    /// before the daemon started is admitted to the engine and
    /// un-minimized into a tile on the first pass instead of being
    /// deferred to `pending` forever. Subsequent reconciles use the
    /// default policy, where an iconic window is treated as
    /// metadata-not-stable and deferred -- this keeps the steady
    /// state correct (minimize gestures during normal operation
    /// still flow through `WindowMinimizedChangedEvent`). The flag
    /// is intentionally only set on success: if the first reconcile
    /// errors out before the end, the next attempt repeats the
    /// startup pass.
    bool m_first_reconcile_done{false};
};

} // namespace yucca::runtime

#include "yucca/runtime/controller.inl"
