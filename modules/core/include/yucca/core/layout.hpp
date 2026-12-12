#pragma once

#include "yucca/core/command.hpp"
#include "yucca/core/effect.hpp"
#include "yucca/core/error.hpp"
#include "yucca/core/types.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace yucca::core
{

/// Managed window state owned by the layout engine.
struct ManagedWindow final
{
    WindowId id;
    bool floating{false};
    FullscreenMode fullscreen_mode{FullscreenMode::none};
    bool minimized{false};
    Rect floating_rectangle;
    /// Stable user-chosen labels attached to this window. Order matches
    /// insertion order; duplicates within a single window are deduped
    /// when the `mark` command would otherwise create them. The same
    /// label may live on multiple windows simultaneously — uniqueness
    /// across windows is the criteria match's responsibility.
    std::vector<std::string> marks;
    /// Per-window border style override. `std::nullopt` means "inherit
    /// from `LayoutOptions::border_style`" (the default). Set by a
    /// `for_window [...] border ...` rule at insertion time, or by the
    /// runtime `border` command applied to the focused window.
    std::optional<BorderStyle> border_style_override;
    /// Per-window border width override that pairs with
    /// `border_style_override`. `std::nullopt` falls back to
    /// `LayoutOptions::border_width`. Meaningless when the effective
    /// style is `normal` or `none`.
    std::optional<int> border_width_override;
};

/// Maximum number of recent focuses preserved per workspace's MRU stack.
/// 64 is generous for human workflows while keeping each workspace's stack
/// memory bounded; the stack drops the oldest entry when a new focus would
/// otherwise exceed the cap.
inline constexpr std::size_t workspace_focus_stack_cap = 64;

/// Target sum of a container's children's weights after renormalization.
/// Keeping the sum constant prevents unbounded weight drift across long
/// resize sequences and lets every child's weight be interpreted as a
/// share of `container_weight_sum_target`.
inline constexpr int container_weight_sum_target = 10000;

/// Height in pixels of the tab / stack bar drawn at the top of a
/// `tabbed` or `stacked` container's rectangle. The container's content
/// (the active child's window) gets `container_rect.height -
/// tab_bar_height` of vertical space. The Win32 backend's tab bar
/// overlay reads the same constant so the layout and the chrome agree
/// without a separate handshake. Matches Windows 11's default caption
/// (title-bar) height at 96 DPI so the strip reads as a native title
/// bar rather than a thin colour band. Caps at one quarter of the
/// container when the container is unusually short so we never invert
/// the content-vs-chrome ratio.
inline constexpr int collapsed_container_tab_bar_height = 32;

/// Logical workspace containing tiled and floating windows.
struct Workspace final
{
    /// Stable process-local id assigned by the engine on materialization.
    /// Never reused; safe to reference across the engine's lifetime.
    NodeId id;
    std::string name;
    Axis split_axis{Axis::horizontal};
    std::vector<ManagedWindow> windows;
    std::optional<WindowId> focused_window;
    /// Cached pointer to the window on THIS workspace whose
    /// `fullscreen_mode == FullscreenMode::workspace`, or nullopt when
    /// no such window exists. Lets focus/move paths reset the prior
    /// workspace-fullscreen window in O(1) instead of scanning every
    /// managed window. A workspace-fullscreen window and a global-
    /// fullscreen window may coexist on the same workspace (one is
    /// scoped to the workspace, the other to the entire engine); the
    /// global-scoped one is tracked separately by the engine via
    /// `m_global_fullscreen_window`. Invariants:
    ///   * at most one window in `windows` has
    ///     `fullscreen_mode == FullscreenMode::workspace`;
    ///   * if `workspace_fullscreen_window` is set, that window is in
    ///     `windows` and its `fullscreen_mode` is workspace.
    /// Mutations route through
    /// `LayoutEngine::assign_window_fullscreen_mode` so the invariants
    /// hold without per-call defensive scans.
    std::optional<WindowId> workspace_fullscreen_window;
    /// Most-recently-focused windows in this workspace, newest first. Used
    /// to restore a sensible focus after the active window is removed and
    /// to drive future focus_inactive / focus_tiling traversals. Length is
    /// bounded by `workspace_focus_stack_cap`; oldest entry is dropped on
    /// overflow. Entries are scrubbed when a window leaves the workspace.
    std::vector<WindowId> focus_stack;
};

/// Pure workspace/layout model that never calls Win32.
///
/// Ordered workspace vectors remain the source of tiling/focus order, while a
/// WindowId index gives average O(1) membership and location lookup.
class LayoutEngine final
{
public:
    explicit LayoutEngine(Rect work_area);

    /// Returns the currently visible workspace name.
    [[nodiscard]] std::string_view active_workspace() const noexcept;

    /// Returns immutable workspaces for inspection and tests.
    [[nodiscard]] std::span<const Workspace> workspaces() const noexcept;

    /// Returns the logical focus if the active workspace has one.
    [[nodiscard]] std::optional<WindowId> focused_window() const;

    /// Sets the work area used for future placement snapshots.
    void set_work_area(Rect work_area) noexcept;

    /// Sets spacing options used for future placement snapshots.
    void set_options(LayoutOptions options) noexcept;

    /// Returns the active spacing options.
    [[nodiscard]] LayoutOptions options() const noexcept;

    /// Ensures user-configured workspaces exist before windows are reconciled.
    void configure_workspaces(
        std::span<const std::string> names,
        std::optional<std::string_view> initial_active_name = std::nullopt
    );

    /// Returns whether a window is currently owned by any workspace.
    [[nodiscard]] bool is_managed(WindowId window) const;

    /// Inserts a newly managed window into the active workspace.
    [[nodiscard]] std::expected<void, Error> insert_window(WindowId window);

    /// Inserts a newly managed window with an initial floating state.
    [[nodiscard]] std::expected<void, Error> insert_window(WindowId window, bool floating);

    /// Inserts a newly managed window into a specific workspace.
    [[nodiscard]] std::expected<void, Error> insert_window(
        WindowId window,
        bool floating,
        std::string_view workspace_name
    );

    /// Removes a window from any workspace; unknown windows are harmless.
    void remove_window(WindowId window);

    /// Applies a `BorderCommand` to the currently focused window. The
    /// resolved style/width is stored as the per-window override on
    /// `ManagedWindow`, which the placement composition will then emit
    /// in the next snapshot. Returns false when there is no focused
    /// window.
    [[nodiscard]] bool set_focused_border(const BorderCommand& command);

    /// Sets (or clears) the per-window border override for an
    /// arbitrary managed window. `style == nullopt` removes the
    /// override so the window inherits `LayoutOptions::border_style`
    /// again. Used by `for_window` rule application during insertion
    /// and by tests that need to seed the override without driving
    /// focus first.
    void set_window_border_override(
        WindowId window,
        std::optional<BorderStyle> style,
        std::optional<int> width
    );

    /// Synchronizes logical focus with an already managed native foreground.
    [[nodiscard]] bool focus_window(WindowId window);

    /// Minimizes or restores a managed window while preserving ownership.
    [[nodiscard]] bool set_window_minimized(WindowId window, bool minimized);

    /// Sets fullscreen state and scope for a managed window. Passing
    /// `FullscreenMode::none` clears any prior fullscreen state.
    [[nodiscard]] bool set_window_fullscreen(WindowId window, FullscreenMode mode);

    /// Applies a `MarkCommand` to the currently focused window. Returns
    /// false when there is no focused window, when `name` is empty, or
    /// when the operation has no effect (e.g., toggling a missing mark
    /// after a toggle removes it — the second call returns true because
    /// it adds the mark back). When `operation` is `replace`, all
    /// existing marks on the focused window are cleared first.
    [[nodiscard]] bool mark_focused_window(std::string_view name, MarkOperation operation);

    /// Removes a mark from the focused window. When `name` is empty,
    /// clears every mark on the focused window. Returns false when
    /// there is no focused window or when the named mark is not present.
    bool unmark_focused_window(std::string_view name);

    /// Applies a typed command and returns backend effects.
    [[nodiscard]] std::expected<std::vector<Effect>, Error> apply_command(const Command& command);

    /// Computes a placement snapshot for the active workspace.
    [[nodiscard]] std::vector<Placement> compute_placements() const;

    /// Fills `out` with a placement snapshot for the active workspace.
    /// Reuses the caller's capacity so hot paths (e.g., the runtime
    /// controller's per-tick layout apply) avoid a heap allocation per
    /// frame. Semantically identical to the returning overload above;
    /// `out` is cleared first.
    void compute_placements_into(std::vector<Placement>& placements) const;

    /// Moves a tiled window next to a target tiled window in the active tree.
    [[nodiscard]] bool move_window_relative_to(
        WindowId source,
        WindowId target,
        Direction direction
    );

    /// Resizes a tiled window from a native resize result using current layout.
    [[nodiscard]] bool resize_window_to_rectangle(
        WindowId window,
        Rect target_rectangle,
        Rect current_rectangle
    );

    /// Returns the list of structural invariants currently violated.
    ///
    /// The check is intended for debug-only test wiring; cost is O(workspaces *
    /// windows). Each entry is a short, stable human-readable string identifying
    /// the failing invariant and the offending node so test failures point at a
    /// concrete bug. An empty vector means the engine state satisfies every
    /// invariant the layout engine currently enforces.
    [[nodiscard]] std::vector<std::string> check_invariants() const;

    /// Returns the stable id of the workspace named `name`, or an empty
    /// optional when no workspace with that name exists. Useful for tests
    /// and the future IPC layer that needs to reference workspaces across
    /// rename or reorder operations.
    [[nodiscard]] std::optional<NodeId> id_of_workspace(std::string_view name) const;

    /// Returns the stable id of the leaf node that wraps `window`, or an
    /// empty optional when no workspace currently manages it. Now that every
    /// tree node carries an id, callers can refer to the specific view
    /// rather than only the owning workspace.
    [[nodiscard]] std::optional<NodeId> id_of_window(WindowId window) const;

    /// Moves a specific window to the named workspace WITHOUT changing
    /// `active_workspace`. Used by the runtime to roll back a focused
    /// workspace move whose native Virtual Desktop relocation refused to
    /// follow, so the engine model stays consistent with what the user
    /// physically sees. The destination workspace is created if it does
    /// not yet exist (same semantics as `move_focused_to_workspace`).
    ///
    /// Returns `false` if the window is unknown, the destination name is
    /// empty, or the window is already on the target workspace.
    /// Otherwise the window is removed from its current workspace
    /// (preserving floating/marks/fullscreen/minimized state, with
    /// focus-stack and focus-scope hygiene applied) and appended on the
    /// destination workspace where it becomes the workspace's focused
    /// window. The currently-active workspace is left untouched.
    [[nodiscard]] bool move_window_to_workspace(WindowId window, std::string_view name);

private:
    struct WindowLocation final
    {
        std::size_t workspace_index{};
        std::size_t window_index{};
    };

    struct LayoutNode final
    {
        NodeId id;
        /// How this container arranges its children. For leaf nodes
        /// (`window.has_value()`) the layout is irrelevant. For split
        /// containers, `splith` / `splitv` distribute children
        /// horizontally / vertically by weight; `tabbed` and `stacked`
        /// stack children in the same rectangle and show only the
        /// MRU-focused child (i3/sway-style tab containers). `axis()`
        /// returns the navigation axis derived from this layout (tabbed
        /// → horizontal, stacked → vertical) for direction-based focus
        /// math that doesn't care about the rendering mode.
        ContainerLayout layout{ContainerLayout::splith};
        std::optional<WindowId> window;
        std::vector<LayoutNode> children;
        int weight{1000};

        [[nodiscard]] constexpr Axis axis() const noexcept
        {
            return axis_for_layout(layout);
        }

        [[nodiscard]] constexpr bool is_collapsed_container() const noexcept
        {
            return layout == ContainerLayout::tabbed || layout == ContainerLayout::stacked;
        }
    };

    using NodePath = std::vector<std::size_t>;

    struct FocusScopeAnchor final
    {
        WindowId anchor_leaf;
        std::size_t ancestor_depth{};
    };

    struct ResolvedFocusScope final
    {
        WindowId anchor_leaf;
        NodePath anchor_path;
        NodePath scope_path;
        std::size_t ancestor_depth{};
    };

    struct WindowIdHash final
    {
        [[nodiscard]] std::size_t operator()(WindowId window) const noexcept;
    };

    struct StringHash final
    {
        using is_transparent = void;

        [[nodiscard]] std::size_t operator()(const std::string& value) const noexcept;
        [[nodiscard]] std::size_t operator()(std::string_view value) const noexcept;
    };

    [[nodiscard]] Workspace& active_workspace_state();
    [[nodiscard]] const Workspace& active_workspace_state() const;
    [[nodiscard]] std::size_t active_workspace_index() const noexcept;
    [[nodiscard]] std::size_t ensure_workspace_index(std::string_view name);
    [[nodiscard]] std::optional<WindowLocation> location_of(WindowId window) const;
    void set_location(WindowId window, std::size_t workspace_index, std::size_t window_index);
    void set_workspace_focus(std::size_t workspace_index, WindowId window);

    /// Single point of mutation for `ManagedWindow::fullscreen_mode`.
    /// Updates both the per-window mode and the per-workspace
    /// `workspace_fullscreen_window` (for `FullscreenMode::workspace`)
    /// and the engine-wide `m_global_fullscreen_window` (for
    /// `FullscreenMode::global`) trackers so all three stay in sync
    /// without per-call defensive scans. Use this anywhere
    /// `managed.fullscreen_mode = ...` would otherwise be assigned
    /// directly. Safe to call with the same mode the window already has
    /// (no-op).
    void assign_window_fullscreen_mode(
        std::size_t workspace_index,
        std::size_t window_index,
        FullscreenMode mode
    );

    /// Pushes `window` to the front of the workspace's MRU focus stack,
    /// removing any prior entry for the same window. The stack is bounded
    /// by `workspace_focus_stack_cap`; the oldest entry is dropped on
    /// overflow.
    static void push_focus_history(Workspace& workspace, WindowId window);

    /// Removes every occurrence of `window` from the workspace's focus
    /// stack. Called when a window leaves the workspace (destroyed or
    /// moved away).
    static void scrub_focus_history(Workspace& workspace, WindowId window);
    void reindex_workspace(std::size_t workspace_index, std::size_t first_window);
    /// Erases `window_index` from `workspace.windows` in O(1) by moving
    /// the trailing window into the vacated slot and popping the tail,
    /// then updating only the moved window's `WindowLocation`. The
    /// caller is responsible for routing through
    /// `assign_window_fullscreen_mode` first if the erased window
    /// holds a fullscreen tracker entry, and for clearing
    /// `m_window_locations` for the erased window.
    /// The order of `workspace.windows` is treated as a storage
    /// detail: tiled layout order lives in `m_workspace_trees`, focus
    /// MRU order in `workspace.focus_stack`, and `focus_relative`
    /// simply walks the resulting array — none of them depend on the
    /// erase preserving the prior insertion order.
    void erase_workspace_window_swap_pop(std::size_t workspace_index, std::size_t window_index);
    [[nodiscard]] std::optional<std::size_t> active_index_of(WindowId window) const;
    [[nodiscard]] std::expected<WindowId, Error> require_focus() const;
    [[nodiscard]] std::vector<Effect> layout_effect() const;
    void switch_workspace(std::string_view name);
    void switch_relative_workspace(int offset);
    void focus_relative(int offset);
    void focus_direction(Direction direction);
    void focus_parent();
    void focus_child();
    void move_focused(Direction direction);
    void move_focused_to_workspace(std::string_view name);
    void set_focused_floating(ToggleMode mode);
    void set_focused_fullscreen(ToggleMode mode, FullscreenMode scope);
    /// Demotes every window whose `fullscreen_mode == FullscreenMode::global`
    /// to `FullscreenMode::none`, except `keep`. Called by both
    /// `set_window_fullscreen` and `set_focused_fullscreen` before they
    /// promote a window to global so the "at most one global fullscreen
    /// window across the engine" invariant always holds.
    void demote_other_global_fullscreen_windows(WindowId keep);
    /// Demotes every other window whose `fullscreen_mode` conflicts
    /// with promoting `keep` to `new_mode`:
    ///   * For `FullscreenMode::global`, demotes every other window
    ///     across the engine that is currently global.
    ///   * For `FullscreenMode::workspace`, demotes every other
    ///     window on the same workspace that is currently workspace-
    ///     fullscreen.
    /// Both `set_window_fullscreen` and `set_focused_fullscreen` route
    /// here before assigning a non-none mode so the
    /// `I-fullscreen-exclusive` and `I-fullscreen-global-exclusive`
    /// invariants always hold.
    void demote_conflicting_fullscreen_windows(WindowId keep, FullscreenMode new_mode);
    /// Removes `label` from every window in the engine except `except`.
    /// Called from `mark_focused_window` to enforce engine-global mark
    /// uniqueness: i3/sway treat marks as a single namespace shared
    /// across every workspace and every window; transferring a mark
    /// from a prior holder is implicit in any mark operation.
    void strip_mark_from_all_windows(const std::string& label, WindowId except);
    void resize_focused(const ResizeCommand& command);
    [[nodiscard]] static bool window_is_visible_tiled(const Workspace& workspace, WindowId window);
    [[nodiscard]] bool node_has_tiled_windows(
        const Workspace& workspace,
        const LayoutNode& node
    ) const;
    [[nodiscard]] std::optional<WindowId> first_visible_tiled_window(
        const Workspace& workspace,
        const LayoutNode& node
    ) const;
    /// Returns the visible tiled leaf inside `node` whose rectangle is
    /// closest to `source_center_perpendicular` along the perpendicular
    /// axis (the axis NOT being moved along). Used by directional focus
    /// so `focus right` from a bottom-left tile lands on the bottom-right
    /// neighbor instead of the top-right one. Falls back to
    /// `first_visible_tiled_window` when no rectangles can be computed.
    [[nodiscard]] std::optional<WindowId> closest_visible_tiled_window(
        const Workspace& workspace,
        const LayoutNode& node,
        Rect node_rectangle,
        int source_center_perpendicular,
        Axis perpendicular_axis,
        int inner_gap
    ) const;
    void ensure_focus_scope_storage(std::size_t workspace_index);
    void clear_focus_scope(std::size_t workspace_index) noexcept;
    void reset_focus_scope_to_window(std::size_t workspace_index, WindowId window);
    [[nodiscard]] std::optional<ResolvedFocusScope> resolve_focus_scope(
        std::size_t workspace_index
    );
    [[nodiscard]] static int node_weight(const LayoutNode& node) noexcept;
    [[nodiscard]] std::optional<Rect> rectangle_for_path(
        const Workspace& workspace,
        const LayoutNode& root,
        std::span<const std::size_t> path,
        Rect rectangle
    ) const;
    void append_tiled_placements(
        const Workspace& workspace,
        const LayoutNode& node,
        Rect rectangle,
        std::vector<Placement>& placements
    ) const;
    /// Returns the index in `node.children` of the visible child whose
    /// subtree should be the active tab/stack in a `tabbed`/`stacked`
    /// container. Walks the workspace MRU focus stack (skipping minimized
    /// or floating entries); falls back to `visible_children.front()` when
    /// no visible descendant of this container has been focused.
    [[nodiscard]] static std::size_t active_collapsed_child_index(
        const Workspace& workspace,
        const LayoutNode& node,
        std::span<const std::size_t> visible_children
    );
    /// Recursive `O(subtree size)` membership test. Used by
    /// `active_collapsed_child_index`; intentionally not exposed via the
    /// tree-walk helpers because the answer changes per active window
    /// per tab switch and caching it would invalidate the moment the
    /// MRU stack changes.
    [[nodiscard]] static bool subtree_contains_window(const LayoutNode& node, WindowId window);
    /// Emits `visible=false` placements for every tiled window in the
    /// subtree. Used to hide non-active tabs in a `tabbed`/`stacked`
    /// container; floating windows and minimized windows are emitted
    /// by their normal placement paths and are not touched here.
    void append_hidden_tiled_placements(
        const Workspace& workspace,
        const LayoutNode& node,
        std::vector<Placement>& placements
    ) const;
    void append_floating_placements(
        const Workspace& workspace,
        std::vector<Placement>& placements
    ) const;
    void append_tiled_window(std::size_t workspace_index, WindowId window);
    void remove_tiled_window(std::size_t workspace_index, WindowId window);
    void wrap_focused_window(ContainerLayout layout);
    void set_focused_container_layout(ContainerLayout layout);
    [[nodiscard]] static std::optional<NodePath> path_to_window(
        const LayoutNode& node,
        WindowId window
    );
    [[nodiscard]] static LayoutNode* node_at_path(
        LayoutNode& node,
        std::span<const std::size_t> path
    );
    [[nodiscard]] static const LayoutNode* node_at_path(
        const LayoutNode& node,
        std::span<const std::size_t> path
    );
    [[nodiscard]] std::optional<LayoutNode> remove_node_at_path(
        std::optional<LayoutNode>& tree,
        std::span<const std::size_t> path,
        bool normalize_after
    );
    void normalize_tree(std::optional<LayoutNode>& tree);
    void normalize_node(LayoutNode& node);

    /// Recursively fills in `NodeId` for any tree node whose id is the
    /// default-constructed sentinel. Called from `normalize_tree` so every
    /// mutation path that runs through normalization gets ids assigned
    /// without forcing every construction site through a factory.
    void assign_missing_node_ids(LayoutNode& node);

    /// Rescales `container`'s children weights so they sum to
    /// `container_weight_sum_target`, preserving each child's relative
    /// proportion. The last child receives the rounding remainder so the
    /// sum is exact. Called after weight mutations to prevent unbounded
    /// drift across long resize / move sequences.
    static void normalize_weights(LayoutNode& container) noexcept;

    /// Distributes `container_weight_sum_target` evenly across
    /// `container`'s children, overwriting any prior weights. Called
    /// after inserting a new tiled leaf so the new window gets an
    /// equal share of the parent container — matching Sway/i3's
    /// behavior where opening a tile shrinks siblings proportionally
    /// instead of forcing them into whatever ratios a prior resize
    /// happened to leave behind.
    static void equalize_child_weights(LayoutNode& container) noexcept;

    /// Appends an `UnfocusWindowEffect(previous_focus)` followed by
    /// `FocusWindowEffect(new_focus)` to `effects`, but skips the unfocus
    /// half when the previous focus is absent, equals the new focus, or
    /// is no longer managed. Always appends the focus effect itself.
    /// Updates the engine's tracking of the last focus reported to the
    /// backend so consecutive focus changes always see a coherent pair.
    void append_focus_effects(std::vector<Effect>& effects, WindowId new_focus);

    /// Clears the engine's tracking of the last-emitted focus when the
    /// previously-focused window leaves the engine. Prevents stale
    /// `UnfocusWindowEffect` emissions for windows the backend already
    /// considers destroyed.
    void forget_last_emitted_focus(WindowId window) noexcept;
    void rebuild_workspace_order(std::size_t workspace_index);
    void collect_tiled_windows(
        const Workspace& workspace,
        const LayoutNode& node,
        std::vector<WindowId>& windows
    ) const;
    [[nodiscard]] static bool insert_node_relative_to(
        std::optional<LayoutNode>& tree,
        WindowId target,
        LayoutNode node,
        Direction direction
    );
    [[nodiscard]] static std::optional<std::string_view> workspace_number_prefix(
        std::string_view name
    ) noexcept;
    [[nodiscard]] std::optional<std::size_t> workspace_index_for_numbered_name(
        std::string_view name
    ) const;

    /// Returns the next available node id and advances the generator.
    /// Ids start at 1 so a default-constructed `NodeId` reliably represents
    /// "no node". The generator is monotonic for the engine's lifetime.
    [[nodiscard]] NodeId allocate_node_id() noexcept;

    std::vector<Workspace> m_workspaces;
    std::vector<std::optional<LayoutNode>> m_workspace_trees;
    std::vector<std::optional<FocusScopeAnchor>> m_focused_scope_anchors;
    std::string m_active_workspace_name;
    std::string m_previous_workspace_name;
    std::size_t m_active_workspace_index{};
    std::unordered_map<WindowId, WindowLocation, WindowIdHash> m_window_locations;
    std::unordered_map<std::string, std::size_t, StringHash> m_workspace_indices;
    Rect m_work_area;
    LayoutOptions m_options;
    std::uint64_t m_next_node_id_value{1U};
    std::optional<WindowId> m_last_emitted_focus_window;
    /// Engine-wide cache of the window currently in
    /// `FullscreenMode::global`, or nullopt when no window is global-
    /// fullscreen anywhere in the engine. Lets
    /// `demote_conflicting_fullscreen_windows` and reconcile paths
    /// reset the prior global window in O(1) instead of scanning every
    /// workspace's windows. Maintained alongside
    /// `Workspace::workspace_fullscreen_window` by
    /// `assign_window_fullscreen_mode`.
    std::optional<WindowId> m_global_fullscreen_window;
};

} // namespace yucca::core
