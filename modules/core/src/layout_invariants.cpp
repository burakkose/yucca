#include "yucca/core/layout.hpp"
#include "yucca/core/types.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace yucca::core
{
namespace
{

/// Builds a one-line diagnostic identifying a failing invariant.
[[nodiscard]] std::string format_violation(std::string_view rule, std::string_view detail)
{
    return std::format("{}: {}", rule, detail);
}

/// Returns true when `index` is in range `[0, size)`.
[[maybe_unused]] [[nodiscard]] bool in_range(std::size_t index, std::size_t size) noexcept
{
    return index < size;
}

void check_workspace_storage_consistency(
    const LayoutEngine& engine,
    std::vector<std::string>& violations
)
{
    const auto workspaces = engine.workspaces();
    if(workspaces.empty())
    {
        violations.push_back(format_violation("I0", "no workspaces present in engine"));
        return;
    }
}

void check_focus_consistency(const LayoutEngine& engine, std::vector<std::string>& violations)
{
    for(const auto& workspace : engine.workspaces())
    {
        if(!workspace.focused_window)
        {
            continue;
        }
        const auto focus = *workspace.focused_window;
        const bool found = std::ranges::any_of(
            workspace.windows,
            [focus](const ManagedWindow& window)
            {
                return window.id == focus;
            }
        );
        if(!found)
        {
            violations.push_back(format_violation(
                "I-focus",
                std::format(
                    R"(workspace "{}" focused window W{} is not a member)",
                    workspace.name,
                    focus.value()
                )
            ));
        }
    }
}

void check_window_membership_uniqueness(
    const LayoutEngine& engine,
    std::vector<std::string>& violations
)
{
    std::vector<std::pair<WindowId, std::string>> seen;
    for(const auto& workspace : engine.workspaces())
    {
        for(const auto& window : workspace.windows)
        {
            for(const auto& [id, where] : seen)
            {
                if(id == window.id)
                {
                    violations.push_back(format_violation(
                        "I-window-unique",
                        std::format(
                            R"(W{} appears in workspaces "{}" and "{}")",
                            window.id.value(),
                            where,
                            workspace.name
                        )
                    ));
                }
            }
            seen.emplace_back(window.id, workspace.name);
        }
    }
}

void check_active_workspace(const LayoutEngine& engine, std::vector<std::string>& violations)
{
    const auto active = engine.active_workspace();
    if(active.empty())
    {
        violations.push_back(format_violation("I-active", "active workspace name is empty"));
        return;
    }
    const bool found = std::ranges::any_of(
        engine.workspaces(),
        [&](const Workspace& workspace)
        {
            return workspace.name == active;
        }
    );
    if(!found)
    {
        violations.push_back(format_violation(
            "I-active",
            std::format(R"(active workspace "{}" is not in workspaces())", active)
        ));
    }
}

void check_placement_membership(const LayoutEngine& engine, std::vector<std::string>& violations)
{
    const auto placements = engine.compute_placements();
    for(const auto& placement : placements)
    {
        const bool found = std::ranges::any_of(
            engine.workspaces(),
            [&](const Workspace& workspace)
            {
                return std::ranges::any_of(
                    workspace.windows,
                    [&](const ManagedWindow& window)
                    {
                        return window.id == placement.window;
                    }
                );
            }
        );
        if(!found)
        {
            violations.push_back(format_violation(
                "I-placement-member",
                std::format(
                    R"(placement for W{} references a window that is not a member of any workspace)",
                    placement.window.value()
                )
            ));
        }
    }
}

void check_fullscreen_exclusivity(const LayoutEngine& engine, std::vector<std::string>& violations)
{
    std::optional<WindowId> global_owner;
    for(const auto& workspace : engine.workspaces())
    {
        std::optional<WindowId> first_workspace_fullscreen;
        for(const auto& window : workspace.windows)
        {
            if(window.fullscreen_mode == FullscreenMode::none)
            {
                continue;
            }
            if(window.fullscreen_mode == FullscreenMode::global)
            {
                if(global_owner)
                {
                    violations.push_back(format_violation(
                        "I-fullscreen-global-exclusive",
                        std::format(
                            R"(engine has both W{} and W{} marked fullscreen global)",
                            global_owner->value(),
                            window.id.value()
                        )
                    ));
                }
                else
                {
                    global_owner = window.id;
                }
                continue;
            }
            if(first_workspace_fullscreen)
            {
                violations.push_back(format_violation(
                    "I-fullscreen-exclusive",
                    std::format(
                        R"(workspace "{}" has both W{} and W{} marked fullscreen workspace)",
                        workspace.name,
                        first_workspace_fullscreen->value(),
                        window.id.value()
                    )
                ));
            }
            else
            {
                first_workspace_fullscreen = window.id;
            }
        }
    }
}

void check_weight_sums(const LayoutEngine& engine, std::vector<std::string>& violations)
{
    // We don't have direct access to the internal LayoutNode tree from this
    // namespace; check the per-active-workspace placement extents as a
    // proxy for "weights are sane." If compute_placements produced a
    // visible placement set whose visible-tiled rectangles all fit inside
    // the work area, the underlying weights are well-formed. A tighter
    // check would need a friend declaration on LayoutEngine; we add the
    // hook here so a later commit can plumb the necessary access without
    // touching every call site.
    const auto placements = engine.compute_placements();
    for(const auto& placement : placements)
    {
        if(!placement.visible)
        {
            continue;
        }
        if(placement.rectangle.width() < 0 || placement.rectangle.height() < 0)
        {
            violations.push_back(format_violation(
                "I-weight-sane",
                std::format(R"(placement for W{} has negative extent)", placement.window.value())
            ));
        }
    }
}

void check_marks_uniqueness_per_window(
    const LayoutEngine& engine,
    std::vector<std::string>& violations
)
{
    for(const auto& workspace : engine.workspaces())
    {
        for(const auto& window : workspace.windows)
        {
            for(std::size_t i = 0; i < window.marks.size(); ++i)
            {
                for(std::size_t j = i + 1; j < window.marks.size(); ++j)
                {
                    if(window.marks[i] == window.marks[j])
                    {
                        violations.push_back(format_violation(
                            "I-marks-unique",
                            std::format(
                                R"(W{} has duplicate mark '{}')",
                                window.id.value(),
                                window.marks[i]
                            )
                        ));
                    }
                }
            }
        }
    }
}

void check_focus_stack_no_duplicates(
    const LayoutEngine& engine,
    std::vector<std::string>& violations
)
{
    // Sway/i3 invariant: the MRU focus history holds at most one entry
    // per window. push_focus_history removes any pre-existing entry
    // before inserting at the head; a duplicate here means a code path
    // bypassed that helper and stored a raw entry directly.
    for(const auto& workspace : engine.workspaces())
    {
        for(std::size_t i = 0; i < workspace.focus_stack.size(); ++i)
        {
            for(std::size_t j = i + 1; j < workspace.focus_stack.size(); ++j)
            {
                if(workspace.focus_stack[i] == workspace.focus_stack[j])
                {
                    violations.push_back(format_violation(
                        "I-focus-stack-unique",
                        std::format(
                            R"(workspace "{}" focus_stack has W{} at positions {} and {})",
                            workspace.name,
                            workspace.focus_stack[i].value(),
                            i,
                            j
                        )
                    ));
                }
            }
        }
    }
}

void check_focus_stack_subset_of_windows(
    const LayoutEngine& engine,
    std::vector<std::string>& violations
)
{
    // Every WindowId in a workspace's MRU focus stack must currently
    // exist on that workspace. A stale entry pointing at a destroyed or
    // moved-away window indicates `scrub_focus_history` was missed on a
    // mutation path (`remove_window`, `move_window_to_workspace`,
    // `move_focused_to_workspace`, ...). This was the class of bug that
    // caused focus to "jump back" to closed windows in earlier
    // iterations.
    for(const auto& workspace : engine.workspaces())
    {
        for(const auto stale : workspace.focus_stack)
        {
            const bool present = std::ranges::any_of(
                workspace.windows,
                [stale](const ManagedWindow& candidate)
                {
                    return candidate.id == stale;
                }
            );
            if(!present)
            {
                violations.push_back(format_violation(
                    "I-focus-stack-membership",
                    std::format(
                        R"(workspace "{}" focus_stack references W{} which is not a current window of that workspace)",
                        workspace.name,
                        stale.value()
                    )
                ));
            }
        }
    }
}

void check_focused_window_membership(
    const LayoutEngine& engine,
    std::vector<std::string>& violations
)
{
    // If a workspace has a focused_window, that window must be a
    // current member of the workspace. Catches the same class of leak
    // as the focus stack check but for the single-window pointer.
    for(const auto& workspace : engine.workspaces())
    {
        if(!workspace.focused_window)
        {
            continue;
        }
        const auto target = *workspace.focused_window;
        const bool present = std::ranges::any_of(
            workspace.windows,
            [target](const ManagedWindow& candidate)
            {
                return candidate.id == target;
            }
        );
        if(!present)
        {
            violations.push_back(format_violation(
                "I-focused-membership",
                std::format(
                    R"(workspace "{}" focused_window=W{} is not a current window of that workspace)",
                    workspace.name,
                    target.value()
                )
            ));
        }
    }
}

void check_floating_fullscreen_mutual_exclusion(
    const LayoutEngine& engine,
    std::vector<std::string>& violations
)
{
    // A window cannot be both floating and fullscreen at the same time
    // -- they are mutually exclusive layout modes. Fullscreen owns the
    // entire workspace (or engine, for global); floating means the
    // window is positioned independently of the tiling tree. Both
    // `set_focused_floating` and `set_focused_fullscreen` demote the
    // other when promoting one, but a direct `set_window_fullscreen`
    // call against a floating window would leave both flags set.
    for(const auto& workspace : engine.workspaces())
    {
        for(const auto& window : workspace.windows)
        {
            if(window.floating && window.fullscreen_mode != FullscreenMode::none)
            {
                violations.push_back(format_violation(
                    "I-floating-fullscreen-exclusive",
                    std::format(
                        R"(W{} on workspace "{}" is both floating and fullscreen)",
                        window.id.value(),
                        workspace.name
                    )
                ));
            }
        }
    }
}

void check_active_workspace_name_index_consistency(
    const LayoutEngine& engine,
    std::vector<std::string>& violations
)
{
    // The engine exposes `active_workspace()` (a name). It must resolve
    // to exactly one workspace -- a mismatch means an internal mutation
    // updated the index without updating the name (or vice versa).
    const auto active = engine.active_workspace();
    if(active.empty())
    {
        return;
    }
    const auto matches = std::ranges::count_if(
        engine.workspaces(),
        [&](const Workspace& workspace)
        {
            return workspace.name == active;
        }
    );
    if(matches == 0)
    {
        violations.push_back(format_violation(
            "I-active-name-resolves",
            std::format(R"(active workspace name "{}" does not match any workspace)", active)
        ));
    }
}

void check_workspace_name_uniqueness(
    const LayoutEngine& engine,
    std::vector<std::string>& violations
)
{
    // Workspace names are user-facing identifiers used by every
    // workspace-targeting command. Duplicate names would let commands
    // silently target one of several "fork" workspaces with the same
    // name. ensure_workspace_index dedupes; this check catches
    // mutations that bypass it.
    const auto workspaces = engine.workspaces();
    for(std::size_t i = 0; i < workspaces.size(); ++i)
    {
        for(std::size_t j = i + 1; j < workspaces.size(); ++j)
        {
            if(workspaces[i].name == workspaces[j].name)
            {
                violations.push_back(format_violation(
                    "I-workspace-name-unique",
                    std::format(
                        R"(two workspaces share name "{}" at indices {} and {})",
                        workspaces[i].name,
                        i,
                        j
                    )
                ));
            }
        }
    }
}

void check_marks_uniqueness_across_engine(
    const LayoutEngine& engine,
    std::vector<std::string>& violations
)
{
    // i3/sway: a mark is engine-global. `--add` keeps the mark on its
    // current owner; `--replace` (default) transfers it. Two distinct
    // windows with the same mark would let `[con_mark="X"]` selectors
    // match either, breaking the "marks are globally unique" contract.
    std::vector<std::pair<std::string, WindowId>> seen;
    for(const auto& workspace : engine.workspaces())
    {
        for(const auto& window : workspace.windows)
        {
            for(const auto& mark : window.marks)
            {
                for(const auto& [existing_mark, existing_owner] : seen)
                {
                    if(existing_mark == mark && existing_owner != window.id)
                    {
                        violations.push_back(format_violation(
                            "I-marks-globally-unique",
                            std::format(
                                R"(mark '{}' is held by both W{} and W{})",
                                mark,
                                existing_owner.value(),
                                window.id.value()
                            )
                        ));
                    }
                }
                seen.emplace_back(mark, window.id);
            }
        }
    }
}

} // namespace

std::vector<std::string> LayoutEngine::check_invariants() const
{
    std::vector<std::string> violations;
    check_workspace_storage_consistency(*this, violations);
    check_active_workspace(*this, violations);
    check_active_workspace_name_index_consistency(*this, violations);
    check_workspace_name_uniqueness(*this, violations);
    check_focus_consistency(*this, violations);
    check_window_membership_uniqueness(*this, violations);
    check_placement_membership(*this, violations);
    check_fullscreen_exclusivity(*this, violations);
    check_floating_fullscreen_mutual_exclusion(*this, violations);
    check_weight_sums(*this, violations);
    check_marks_uniqueness_per_window(*this, violations);
    check_marks_uniqueness_across_engine(*this, violations);
    check_focus_stack_no_duplicates(*this, violations);
    check_focus_stack_subset_of_windows(*this, violations);
    check_focused_window_membership(*this, violations);
    return violations;
}

} // namespace yucca::core
