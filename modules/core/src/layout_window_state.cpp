#include "yucca/core/command.hpp"
#include "yucca/core/error.hpp"
#include "yucca/core/layout.hpp"
#include "yucca/core/types.hpp"

#include <algorithm>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "layout_detail.hpp"

namespace yucca::core
{
using namespace layout_detail;

void LayoutEngine::configure_workspaces(
    std::span<const std::string> names,
    std::optional<std::string_view> initial_active_name
)
{
    if(names.empty())
    {
        return;
    }

    const bool initial_empty_layout = m_workspaces.size() == 1U && m_workspace_trees.size() == 1U
                                   && m_workspaces.front().windows.empty()
                                   && m_workspaces.front().name == default_workspace_name;
    if(initial_empty_layout && initial_active_name && !initial_active_name->empty())
    {
        m_workspace_indices.erase(m_workspaces.front().name);
        m_workspaces.front().name = *initial_active_name;
        m_workspace_indices.emplace(m_workspaces.front().name, 0U);
        m_active_workspace_index = 0U;
        m_active_workspace_name = m_workspaces.front().name;
        m_previous_workspace_name = m_active_workspace_name;
    }

    for(const auto& name : names)
    {
        if(!name.empty())
        {
            static_cast<void>(ensure_workspace_index(name));
        }
    }
}

std::expected<void, Error> LayoutEngine::insert_window(WindowId window)
{
    return insert_window(window, false);
}

std::expected<void, Error> LayoutEngine::insert_window(WindowId window, bool floating)
{
    return insert_window(window, floating, m_active_workspace_name);
}

std::expected<void, Error> LayoutEngine::insert_window(
    WindowId window,
    bool floating,
    std::string_view workspace_name
)
{
    if(!window)
    {
        return std::unexpected{
            make_error(ErrorCode::invalid_argument, "window id must be non-zero")
        };
    }
    if(is_managed(window))
    {
        return std::unexpected{
            make_error(ErrorCode::duplicate_window, "window is already managed")
        };
    }
    const auto workspace_index =
        workspace_name.empty() ? active_workspace_index() : ensure_workspace_index(workspace_name);
    auto& workspace = m_workspaces[workspace_index];
    const auto window_index = workspace.windows.size();
    workspace.windows.reserve(window_index + 1U);
    m_window_locations.reserve(m_window_locations.size() + 1U);
    set_location(window, workspace_index, window_index);
    workspace.windows.push_back(
        ManagedWindow{
            .id = window,
            .floating = floating,
            .fullscreen_mode = FullscreenMode::none,
            .minimized = false,
            .floating_rectangle = centered_floating_rect(m_work_area),
            .marks = {},
            .border_style_override = std::nullopt,
            .border_width_override = std::nullopt,
        }
    );
    if(!floating)
    {
        append_tiled_window(workspace_index, window);
    }
    set_workspace_focus(workspace_index, window);
    return {};
}

void LayoutEngine::remove_window(WindowId window)
{
    const auto location = location_of(window);
    if(!location)
    {
        return;
    }

    auto& workspace = m_workspaces[location->workspace_index];
    const auto& managed_to_remove = workspace.windows[location->window_index];
    const bool was_tiled = !managed_to_remove.floating;
    const bool was_focused = workspace.focused_window == window;
    // Release tracker entries for whichever fullscreen mode the window
    // currently holds; the actual `ManagedWindow` is about to be erased
    // so we cannot route through `assign_window_fullscreen_mode`.
    if(managed_to_remove.fullscreen_mode == FullscreenMode::workspace
       && workspace.workspace_fullscreen_window && *workspace.workspace_fullscreen_window == window)
    {
        workspace.workspace_fullscreen_window.reset();
    }
    else if(
        managed_to_remove.fullscreen_mode == FullscreenMode::global && m_global_fullscreen_window
        && *m_global_fullscreen_window == window
    )
    {
        m_global_fullscreen_window.reset();
    }
    if(was_tiled)
    {
        remove_tiled_window(location->workspace_index, window);
    }
    m_window_locations.erase(window);
    erase_workspace_window_swap_pop(location->workspace_index, location->window_index);
    forget_last_emitted_focus(window);
    scrub_focus_history(workspace, window);
    if(was_focused && !workspace.windows.empty())
    {
        // Restore focus to the most-recently-focused window that is
        // still present and NOT minimized. Picking a minimized window
        // leaves `focused_window` pointing at a hidden window while
        // `focused_window()` reports null -- an inconsistent state that
        // breaks focus-follows and MRU restore. Prefer the focus stack
        // (MRU order), fall back to the last non-minimized window, and
        // clear focus entirely when every survivor is minimized.
        std::optional<WindowId> restore;
        for(const auto candidate : workspace.focus_stack)
        {
            const auto found = std::ranges::find_if(
                workspace.windows,
                [candidate](const ManagedWindow& managed)
                {
                    return managed.id == candidate && !managed.minimized;
                }
            );
            if(found != workspace.windows.end())
            {
                restore = candidate;
                break;
            }
        }
        if(!restore)
        {
            const auto last_visible = std::ranges::find_if(
                workspace.windows.rbegin(),
                workspace.windows.rend(),
                [](const ManagedWindow& managed)
                {
                    return !managed.minimized;
                }
            );
            if(last_visible != workspace.windows.rend())
            {
                restore = last_visible->id;
            }
        }
        if(restore)
        {
            set_workspace_focus(location->workspace_index, *restore);
        }
        else
        {
            workspace.focused_window = std::nullopt;
            clear_focus_scope(location->workspace_index);
        }
    }
    else if(workspace.focused_window && !location_of(*workspace.focused_window))
    {
        workspace.focused_window = std::nullopt;
        clear_focus_scope(location->workspace_index);
    }
    else if(workspace.focused_window)
    {
        reset_focus_scope_to_window(location->workspace_index, *workspace.focused_window);
    }
    else
    {
        clear_focus_scope(location->workspace_index);
    }
}

bool LayoutEngine::focus_window(WindowId window)
{
    const auto location = location_of(window);
    if(!location)
    {
        return false;
    }

    auto& workspace = m_workspaces[location->workspace_index];
    set_workspace_focus(location->workspace_index, window);
    if(location->workspace_index != active_workspace_index())
    {
        m_previous_workspace_name = m_active_workspace_name;
        m_active_workspace_index = location->workspace_index;
        m_active_workspace_name = workspace.name;
    }
    return true;
}

bool LayoutEngine::set_window_minimized(WindowId window, bool minimized)
{
    const auto location = location_of(window);
    if(!location)
    {
        return false;
    }

    auto& workspace = m_workspaces[location->workspace_index];
    auto& managed = workspace.windows[location->window_index];
    if(managed.minimized == minimized)
    {
        return true;
    }

    if(!managed.floating && !minimized)
    {
        managed.minimized = false;
        const auto& tree = m_workspace_trees[location->workspace_index];
        if(!tree || !path_to_window(*tree, window))
        {
            append_tiled_window(location->workspace_index, window);
        }
    }
    managed.minimized = minimized;
    if(minimized && workspace.focused_window == window)
    {
        auto replacement = std::ranges::find_if(
            workspace.windows.rbegin(),
            workspace.windows.rend(),
            [](const ManagedWindow& candidate)
            {
                return !candidate.minimized;
            }
        );
        if(replacement != workspace.windows.rend())
        {
            set_workspace_focus(location->workspace_index, replacement->id);
        }
        else
        {
            workspace.focused_window = std::nullopt;
            clear_focus_scope(location->workspace_index);
        }
    }
    else if(!minimized)
    {
        set_workspace_focus(location->workspace_index, window);
    }
    return true;
}

bool LayoutEngine::set_window_fullscreen(WindowId window, FullscreenMode mode)
{
    const auto location = location_of(window);
    if(!location)
    {
        return false;
    }

    auto& workspace = m_workspaces[location->workspace_index];
    auto& managed = workspace.windows[location->window_index];
    const bool was_floating = managed.floating;
    if(mode == FullscreenMode::global || mode == FullscreenMode::workspace)
    {
        demote_conflicting_fullscreen_windows(window, mode);
    }
    assign_window_fullscreen_mode(location->workspace_index, location->window_index, mode);
    if(mode != FullscreenMode::none)
    {
        managed.minimized = false;
        // A fullscreen window cannot also be floating: floating windows
        // live outside the tile tree, but fullscreen entry/exit assume a
        // tiled node to return to. Demote to tiled and append it so
        // exiting fullscreen lands on a real tile instead of leaving the
        // window in an invalid floating+fullscreen state. Mirrors the
        // `set_focused_fullscreen` command path.
        if(managed.floating)
        {
            managed.floating = false;
        }
        if(was_floating && !managed.floating)
        {
            append_tiled_window(location->workspace_index, window);
        }
        workspace.focused_window = window;
        reset_focus_scope_to_window(location->workspace_index, window);
        if(location->workspace_index != active_workspace_index())
        {
            m_previous_workspace_name = m_active_workspace_name;
            m_active_workspace_index = location->workspace_index;
            m_active_workspace_name = workspace.name;
        }
    }
    return true;
}

void LayoutEngine::demote_conflicting_fullscreen_windows(WindowId keep, FullscreenMode new_mode)
{
    // Enforces both fullscreen exclusivity invariants in one place:
    //   * `FullscreenMode::global` — at most one window across the
    //     entire engine.
    //   * `FullscreenMode::workspace` — at most one window per
    //     workspace.
    // Called from both `set_window_fullscreen` and
    // `set_focused_fullscreen` before they assign a non-none mode.
    // Sequence like `fullscreen workspace A; focus B; fullscreen
    // workspace B` (where B is on the same workspace as A) used to
    // leave both A and B in workspace-fullscreen and break
    // `I-fullscreen-exclusive`; same story for global. Sway/i3
    // enforce both rules at the command boundary; we now do too.
    if(new_mode == FullscreenMode::global)
    {
        // Fast path: the engine-wide global tracker uniquely identifies
        // the incumbent global-fullscreen window (if any). Nothing to do
        // when there isn't one or when it's already `keep`.
        if(!m_global_fullscreen_window || *m_global_fullscreen_window == keep)
        {
            return;
        }
        const auto incumbent_location = location_of(*m_global_fullscreen_window);
        if(!incumbent_location)
        {
            m_global_fullscreen_window.reset();
            return;
        }
        assign_window_fullscreen_mode(
            incumbent_location->workspace_index,
            incumbent_location->window_index,
            FullscreenMode::none
        );
        return;
    }
    if(new_mode == FullscreenMode::workspace)
    {
        const auto location = location_of(keep);
        if(!location)
        {
            return;
        }
        auto& workspace = m_workspaces[location->workspace_index];
        if(!workspace.workspace_fullscreen_window || *workspace.workspace_fullscreen_window == keep)
        {
            return;
        }
        const auto fs_location = location_of(*workspace.workspace_fullscreen_window);
        if(!fs_location || fs_location->workspace_index != location->workspace_index)
        {
            workspace.workspace_fullscreen_window.reset();
            return;
        }
        assign_window_fullscreen_mode(
            location->workspace_index,
            fs_location->window_index,
            FullscreenMode::none
        );
    }
}

void LayoutEngine::demote_other_global_fullscreen_windows(WindowId keep)
{
    demote_conflicting_fullscreen_windows(keep, FullscreenMode::global);
}

void LayoutEngine::set_focused_floating(ToggleMode mode)
{
    const auto focus = focused_window();
    if(!focus)
    {
        return;
    }
    const auto location = location_of(*focus);
    if(location && location->workspace_index == active_workspace_index())
    {
        auto& window = m_workspaces[location->workspace_index].windows[location->window_index];
        const bool was_floating = window.floating;
        window.floating = toggled_value(window.floating, mode);
        if(window.floating && window.fullscreen_mode != FullscreenMode::none)
        {
            assign_window_fullscreen_mode(
                location->workspace_index,
                location->window_index,
                FullscreenMode::none
            );
        }
        if(!was_floating && window.floating)
        {
            remove_tiled_window(location->workspace_index, window.id);
        }
        else if(was_floating && !window.floating)
        {
            append_tiled_window(location->workspace_index, window.id);
        }
        reset_focus_scope_to_window(location->workspace_index, window.id);
    }
}

bool LayoutEngine::set_focused_border(const BorderCommand& command)
{
    const auto focus = focused_window();
    if(!focus)
    {
        return false;
    }
    const auto location = location_of(*focus);
    if(!location)
    {
        return false;
    }
    auto& window = m_workspaces[location->workspace_index].windows[location->window_index];
    // The runtime command always carries an explicit style and width
    // (parser-enforced); store both so future placement snapshots emit
    // the override instead of falling back to LayoutOptions. A user
    // who wants to clear the override and re-inherit the engine
    // default can re-issue `default_border ...` via reload + send
    // `border <engine_default_style>`; an explicit "clear" command
    // would need to be added to the parser to do better than that.
    window.border_style_override = command.style;
    window.border_width_override = command.width;
    return true;
}

void LayoutEngine::set_window_border_override(
    WindowId window,
    std::optional<BorderStyle> style,
    std::optional<int> width
)
{
    const auto location = location_of(window);
    if(!location)
    {
        return;
    }
    auto& managed = m_workspaces[location->workspace_index].windows[location->window_index];
    managed.border_style_override = style;
    managed.border_width_override = width;
}

void LayoutEngine::set_focused_fullscreen(ToggleMode mode, FullscreenMode scope)
{
    const auto focus = focused_window();
    if(!focus)
    {
        return;
    }
    const auto location = location_of(*focus);
    if(location && location->workspace_index == active_workspace_index())
    {
        auto& window = m_workspaces[location->workspace_index].windows[location->window_index];
        const bool was_floating = window.floating;
        const bool was_fullscreen = window.fullscreen_mode != FullscreenMode::none;
        const bool target_active = toggled_value(was_fullscreen, mode);
        const FullscreenMode target_scope =
            scope == FullscreenMode::none ? FullscreenMode::workspace : scope;
        const FullscreenMode next_mode = target_active ? target_scope : FullscreenMode::none;
        if(next_mode == FullscreenMode::global || next_mode == FullscreenMode::workspace)
        {
            demote_conflicting_fullscreen_windows(window.id, next_mode);
        }
        assign_window_fullscreen_mode(location->workspace_index, location->window_index, next_mode);
        if(window.fullscreen_mode != FullscreenMode::none && window.floating)
        {
            window.floating = false;
        }
        if(was_floating && !window.floating)
        {
            append_tiled_window(location->workspace_index, window.id);
        }
        reset_focus_scope_to_window(location->workspace_index, window.id);
    }
}

bool LayoutEngine::mark_focused_window(std::string_view name, MarkOperation operation)
{
    if(name.empty())
    {
        return false;
    }
    const auto focus = focused_window();
    if(!focus)
    {
        return false;
    }
    const auto location = location_of(*focus);
    if(!location)
    {
        return false;
    }
    auto& window = m_workspaces[location->workspace_index].windows[location->window_index];
    const std::string label{name};
    const auto existing = std::ranges::find(window.marks, label);
    switch(operation)
    {
        case MarkOperation::add:
            if(existing != window.marks.end())
            {
                return false;
            }
            // i3/sway: marks are engine-globally unique. Even with
            // `--add`, the new mark transfers from any prior holder
            // rather than coexisting on two windows.
            strip_mark_from_all_windows(label, /*except=*/window.id);
            window.marks.push_back(label);
            return true;
        case MarkOperation::replace:
            window.marks.clear();
            strip_mark_from_all_windows(label, /*except=*/window.id);
            window.marks.push_back(label);
            return true;
        case MarkOperation::toggle:
            if(existing != window.marks.end())
            {
                window.marks.erase(existing);
            }
            else
            {
                strip_mark_from_all_windows(label, /*except=*/window.id);
                window.marks.push_back(label);
            }
            return true;
    }
    return false;
}

void LayoutEngine::strip_mark_from_all_windows(const std::string& label, WindowId except)
{
    // Engine-global uniqueness enforcement for marks. Every place that
    // would create a duplicate mark routes here first; `except` is the
    // window that will hold the mark after the operation so we don't
    // accidentally strip it from itself.
    for(auto& workspace : m_workspaces)
    {
        for(auto& window : workspace.windows)
        {
            if(window.id == except)
            {
                continue;
            }
            const auto found = std::ranges::find(window.marks, label);
            if(found != window.marks.end())
            {
                window.marks.erase(found);
            }
        }
    }
}

bool LayoutEngine::unmark_focused_window(std::string_view name)
{
    const auto focus = focused_window();
    if(!focus)
    {
        return false;
    }
    const auto location = location_of(*focus);
    if(!location)
    {
        return false;
    }
    auto& window = m_workspaces[location->workspace_index].windows[location->window_index];
    if(name.empty())
    {
        if(window.marks.empty())
        {
            return false;
        }
        window.marks.clear();
        return true;
    }
    const std::string label{name};
    const auto existing = std::ranges::find(window.marks, label);
    if(existing == window.marks.end())
    {
        return false;
    }
    window.marks.erase(existing);
    return true;
}

} // namespace yucca::core
