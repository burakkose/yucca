#include "yucca/core/effect.hpp"
#include "yucca/core/error.hpp"
#include "yucca/core/layout.hpp"
#include "yucca/core/types.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "layout_detail.hpp"

namespace yucca::core
{
using namespace layout_detail;

Workspace& LayoutEngine::active_workspace_state()
{
    return m_workspaces[active_workspace_index()];
}

const Workspace& LayoutEngine::active_workspace_state() const
{
    return m_workspaces[active_workspace_index()];
}

std::size_t LayoutEngine::active_workspace_index() const noexcept
{
    if(m_active_workspace_index >= m_workspaces.size())
    {
        return 0U;
    }
    return m_active_workspace_index;
}

std::size_t LayoutEngine::WindowIdHash::operator()(WindowId window) const noexcept
{
    std::uint64_t value = window.value();
    value ^= value >> 33U;
    value *= 0xff51afd7ed558ccdULL;
    value ^= value >> 33U;
    return static_cast<std::size_t>(value);
}

std::size_t LayoutEngine::StringHash::operator()(const std::string& value) const noexcept
{
    return (*this)(std::string_view{value});
}

std::size_t LayoutEngine::StringHash::operator()(std::string_view value) const noexcept
{
    std::uint64_t hash = 1469598103934665603ULL;
    for(const char character : value)
    {
        hash ^= static_cast<unsigned char>(character);
        hash *= 1099511628211ULL;
    }
    return static_cast<std::size_t>(hash);
}

std::size_t LayoutEngine::ensure_workspace_index(std::string_view name)
{
    const std::string key{name};
    const auto existing = m_workspace_indices.find(key);
    if(existing != m_workspace_indices.end())
    {
        return existing->second;
    }

    if(const auto numbered_index = workspace_index_for_numbered_name(key))
    {
        auto& workspace = m_workspaces[*numbered_index];
        const auto old_name = workspace.name;
        m_workspace_indices.erase(workspace.name);
        workspace.name = key;
        m_workspace_indices.emplace(workspace.name, *numbered_index);
        if(m_active_workspace_index == *numbered_index)
        {
            m_active_workspace_name = workspace.name;
        }
        if(m_previous_workspace_name == old_name)
        {
            m_previous_workspace_name = workspace.name;
        }
        return *numbered_index;
    }

    const auto workspace_index = m_workspaces.size();
    m_workspaces.push_back(
        Workspace{
            .id = allocate_node_id(),
            .name = key,
            .split_axis = Axis::horizontal,
            .windows = {},
            .focused_window = std::nullopt,
            .workspace_fullscreen_window = std::nullopt,
            .focus_stack = {},
        }
    );
    m_workspace_trees.emplace_back(std::nullopt);
    m_focused_scope_anchors.emplace_back(std::nullopt);
    m_workspace_indices.emplace(m_workspaces.back().name, workspace_index);
    return workspace_index;
}

std::optional<std::string_view> LayoutEngine::workspace_number_prefix(
    std::string_view name
) noexcept
{
    if(name.empty() || std::isdigit(static_cast<unsigned char>(name.front())) == 0)
    {
        return std::nullopt;
    }

    std::size_t end = 0;
    while(end < name.size() && std::isdigit(static_cast<unsigned char>(name[end])) != 0)
    {
        ++end;
    }
    if(end == name.size() || name[end] == ':' || name[end] == ' ')
    {
        auto prefix = name;
        prefix.remove_suffix(name.size() - end);
        return prefix;
    }
    return std::nullopt;
}

std::optional<std::size_t> LayoutEngine::workspace_index_for_numbered_name(
    std::string_view name
) const
{
    const auto requested_number = workspace_number_prefix(name);
    if(!requested_number)
    {
        return std::nullopt;
    }

    for(std::size_t index = 0; index < m_workspaces.size(); ++index)
    {
        const auto existing_number = workspace_number_prefix(m_workspaces[index].name);
        if(existing_number && *existing_number == *requested_number)
        {
            return index;
        }
    }
    return std::nullopt;
}

std::optional<LayoutEngine::WindowLocation> LayoutEngine::location_of(WindowId window) const
{
    const auto location = m_window_locations.find(window);
    if(location == m_window_locations.end())
    {
        return std::nullopt;
    }
    const auto [workspace_index, window_index] = location->second;
    std::optional<WindowLocation> verified_location;
    if(workspace_index < m_workspaces.size())
    {
        const auto& windows = m_workspaces[workspace_index].windows;
        if(window_index < windows.size() && windows[window_index].id == window)
        {
            verified_location = location->second;
        }
    }
    return verified_location;
}

void LayoutEngine::set_location(
    WindowId window,
    std::size_t workspace_index,
    std::size_t window_index
)
{
    const WindowLocation next_location{
        .workspace_index = workspace_index,
        .window_index = window_index,
    };
    const auto existing = m_window_locations.find(window);
    if(existing != m_window_locations.end())
    {
        existing->second = next_location;
        return;
    }
    m_window_locations.emplace(window, next_location);
}

void LayoutEngine::append_focus_effects(std::vector<Effect>& effects, WindowId new_focus)
{
    if(m_last_emitted_focus_window && *m_last_emitted_focus_window != new_focus
       && is_managed(*m_last_emitted_focus_window))
    {
        effects.emplace_back(UnfocusWindowEffect{.window = *m_last_emitted_focus_window});
    }
    effects.emplace_back(FocusWindowEffect{.window = new_focus});
    m_last_emitted_focus_window = new_focus;
}

void LayoutEngine::forget_last_emitted_focus(WindowId window) noexcept
{
    if(m_last_emitted_focus_window && *m_last_emitted_focus_window == window)
    {
        m_last_emitted_focus_window.reset();
    }
}

NodeId LayoutEngine::allocate_node_id() noexcept
{
    const auto value = m_next_node_id_value;
    ++m_next_node_id_value;
    return NodeId{value};
}

std::optional<NodeId> LayoutEngine::id_of_workspace(std::string_view name) const
{
    const std::string key{name};
    const auto entry = m_workspace_indices.find(key);
    if(entry == m_workspace_indices.end())
    {
        return std::nullopt;
    }
    return m_workspaces[entry->second].id;
}

std::optional<NodeId> LayoutEngine::id_of_window(WindowId window) const
{
    const auto location = location_of(window);
    if(!location)
    {
        return std::nullopt;
    }
    if(location->workspace_index >= m_workspace_trees.size())
    {
        return std::nullopt;
    }
    const auto& tree = m_workspace_trees[location->workspace_index];
    if(!tree)
    {
        return std::nullopt;
    }
    const auto path = path_to_window(*tree, window);
    if(!path)
    {
        return std::nullopt;
    }
    const auto* leaf = node_at_path(*tree, *path);
    if(leaf == nullptr || !leaf->id)
    {
        return std::nullopt;
    }
    return leaf->id;
}

void LayoutEngine::set_workspace_focus(std::size_t workspace_index, WindowId window)
{
    if(workspace_index >= m_workspaces.size() || !window)
    {
        return;
    }

    auto& workspace = m_workspaces[workspace_index];
    // Focusing a different window exits a stale workspace-fullscreen
    // even when there is currently no focused window. After the
    // fullscreen window is minimized, `focused_window` is cleared while
    // its `workspace_fullscreen_window` tracker still points at it;
    // keying the clear on `focused_window` being set would let that
    // stale fullscreen survive and re-fullscreen the window the moment
    // it is restored.
    if(workspace.workspace_fullscreen_window && *workspace.workspace_fullscreen_window != window)
    {
        const auto fs_location = location_of(*workspace.workspace_fullscreen_window);
        if(fs_location && fs_location->workspace_index == workspace_index
           && workspace.windows[fs_location->window_index].fullscreen_mode
                  == FullscreenMode::workspace)
        {
            assign_window_fullscreen_mode(
                workspace_index,
                fs_location->window_index,
                FullscreenMode::none
            );
        }
    }
    workspace.focused_window = window;
    push_focus_history(workspace, window);
    reset_focus_scope_to_window(workspace_index, window);
}

void LayoutEngine::assign_window_fullscreen_mode(
    std::size_t workspace_index,
    std::size_t window_index,
    FullscreenMode mode
)
{
    if(workspace_index >= m_workspaces.size())
    {
        return;
    }
    auto& workspace = m_workspaces[workspace_index];
    if(window_index >= workspace.windows.size())
    {
        return;
    }
    auto& managed = workspace.windows[window_index];
    const FullscreenMode previous = managed.fullscreen_mode;
    if(previous == mode)
    {
        return;
    }
    managed.fullscreen_mode = mode;
    // Drop the previous mode's tracker entry first so a workspace->global
    // (or global->workspace) transition for the same window cleanly
    // releases the old slot before reclaiming the new one. Skipping this
    // would leak the workspace tracker into nullopt while the window
    // simultaneously becomes the engine's global owner, or vice versa.
    if(previous == FullscreenMode::workspace && workspace.workspace_fullscreen_window
       && *workspace.workspace_fullscreen_window == managed.id)
    {
        workspace.workspace_fullscreen_window.reset();
    }
    else if(
        previous == FullscreenMode::global && m_global_fullscreen_window
        && *m_global_fullscreen_window == managed.id
    )
    {
        m_global_fullscreen_window.reset();
    }
    if(mode == FullscreenMode::workspace)
    {
        workspace.workspace_fullscreen_window = managed.id;
    }
    else if(mode == FullscreenMode::global)
    {
        m_global_fullscreen_window = managed.id;
    }
}

void LayoutEngine::push_focus_history(Workspace& workspace, WindowId window)
{
    auto& stack = workspace.focus_stack;
    if(!stack.empty() && stack.front() == window)
    {
        return;
    }
    const auto existing = std::ranges::find(stack, window);
    if(existing != stack.end())
    {
        stack.erase(existing);
    }
    stack.insert(stack.begin(), window);
    if(stack.size() > workspace_focus_stack_cap)
    {
        stack.resize(workspace_focus_stack_cap);
    }
}

void LayoutEngine::scrub_focus_history(Workspace& workspace, WindowId window)
{
    auto& stack = workspace.focus_stack;
    const auto removed = std::ranges::remove(stack, window);
    stack.erase(removed.begin(), stack.end());
}

void LayoutEngine::reindex_workspace(std::size_t workspace_index, std::size_t first_window)
{
    const auto& windows = m_workspaces[workspace_index].windows;
    for(std::size_t index = first_window; index < windows.size(); ++index)
    {
        set_location(windows[index].id, workspace_index, index);
    }
}

void LayoutEngine::erase_workspace_window_swap_pop(
    std::size_t workspace_index,
    std::size_t window_index
)
{
    if(workspace_index >= m_workspaces.size())
    {
        return;
    }
    auto& windows = m_workspaces[workspace_index].windows;
    if(window_index >= windows.size())
    {
        return;
    }
    const auto last_index = windows.size() - 1U;
    if(window_index != last_index)
    {
        windows[window_index] = std::move(windows.back());
        // The window that just moved now lives at `window_index` instead
        // of `last_index`; update its location so subsequent
        // `location_of` lookups land on the new slot.
        set_location(windows[window_index].id, workspace_index, window_index);
    }
    windows.pop_back();
}

std::optional<std::size_t> LayoutEngine::active_index_of(WindowId window) const
{
    const auto location = location_of(window);
    std::optional<std::size_t> active_index;
    if(location && location->workspace_index == active_workspace_index())
    {
        active_index = location->window_index;
    }
    return active_index;
}

std::expected<WindowId, Error> LayoutEngine::require_focus() const
{
    const auto focus = focused_window();
    if(!focus)
    {
        return std::unexpected{make_error(ErrorCode::no_focused_window, "no focused window")};
    }
    return *focus;
}

std::vector<Effect> LayoutEngine::layout_effect() const
{
    return std::vector<Effect>{ApplyLayoutEffect{.placements = compute_placements()}};
}

void LayoutEngine::switch_workspace(std::string_view name)
{
    if(name.empty() || name == m_active_workspace_name)
    {
        return;
    }
    const auto next_workspace_index = ensure_workspace_index(name);
    m_previous_workspace_name = m_active_workspace_name;
    m_active_workspace_index = next_workspace_index;
    m_active_workspace_name = m_workspaces[next_workspace_index].name;
}

void LayoutEngine::switch_relative_workspace(int offset)
{
    const auto workspace_count = m_workspaces.size();
    const auto active_index = active_workspace_index();
    const auto step = offset >= 0 ? static_cast<std::size_t>(offset) % workspace_count
                                  : static_cast<std::size_t>(-(static_cast<std::int64_t>(offset)))
                                        % workspace_count;
    const auto next_index = offset >= 0 ? (active_index + step) % workspace_count
                                        : (active_index + workspace_count - step) % workspace_count;
    switch_workspace(m_workspaces[next_index].name);
}

void LayoutEngine::focus_relative(int offset)
{
    const auto focus = focused_window();
    if(!focus)
    {
        return;
    }
    const auto focus_index = active_index_of(*focus);
    auto& workspace = active_workspace_state();
    if(!focus_index || workspace.windows.empty())
    {
        return;
    }

    const auto window_count = static_cast<int>(workspace.windows.size());
    for(int step = 1; step < window_count; ++step)
    {
        const auto next_index =
            (static_cast<int>(*focus_index) + (offset * step) + window_count) % window_count;
        const auto& candidate = workspace.windows[static_cast<std::size_t>(next_index)];
        if(!candidate.minimized)
        {
            set_workspace_focus(active_workspace_index(), candidate.id);
            return;
        }
    }
}

bool LayoutEngine::move_window_to_workspace(WindowId window, std::string_view name)
{
    if(name.empty())
    {
        return false;
    }
    const auto source_location = location_of(window);
    if(!source_location)
    {
        return false;
    }
    const auto destination_workspace_index = ensure_workspace_index(name);
    if(destination_workspace_index == source_location->workspace_index)
    {
        return false;
    }

    const auto source_workspace_index = source_location->workspace_index;
    m_workspaces[destination_workspace_index].windows.reserve(
        m_workspaces[destination_workspace_index].windows.size() + 1U
    );

    auto& source_workspace = m_workspaces[source_workspace_index];
    const auto moved_window = source_workspace.windows[source_location->window_index];
    const bool was_source_focused = source_workspace.focused_window == window;
    // Release the source's tracker entries before erasing the
    // ManagedWindow; we cannot route through
    // `assign_window_fullscreen_mode` since we're about to destroy the
    // underlying slot. The destination side seeds its trackers below
    // once the copied window is in place.
    if(moved_window.fullscreen_mode == FullscreenMode::workspace
       && source_workspace.workspace_fullscreen_window
       && *source_workspace.workspace_fullscreen_window == window)
    {
        source_workspace.workspace_fullscreen_window.reset();
    }
    else if(
        moved_window.fullscreen_mode == FullscreenMode::global && m_global_fullscreen_window
        && *m_global_fullscreen_window == window
    )
    {
        m_global_fullscreen_window.reset();
    }
    if(!moved_window.floating)
    {
        remove_tiled_window(source_workspace_index, window);
    }
    m_window_locations.erase(window);
    erase_workspace_window_swap_pop(source_workspace_index, source_location->window_index);
    forget_last_emitted_focus(window);
    scrub_focus_history(source_workspace, window);
    if(was_source_focused)
    {
        if(!source_workspace.windows.empty())
        {
            const auto restore = !source_workspace.focus_stack.empty()
                                   ? source_workspace.focus_stack.front()
                                   : source_workspace.windows.back().id;
            set_workspace_focus(source_workspace_index, restore);
        }
        else
        {
            source_workspace.focused_window = std::nullopt;
            clear_focus_scope(source_workspace_index);
        }
    }
    else if(source_workspace.focused_window && !location_of(*source_workspace.focused_window))
    {
        source_workspace.focused_window = std::nullopt;
        clear_focus_scope(source_workspace_index);
    }

    auto& destination_workspace = m_workspaces[destination_workspace_index];
    destination_workspace.windows.push_back(moved_window);
    const auto destination_window_index = destination_workspace.windows.size() - 1U;
    if(!moved_window.floating)
    {
        append_tiled_window(destination_workspace_index, moved_window.id);
    }
    set_location(moved_window.id, destination_workspace_index, destination_window_index);

    // Demote BEFORE seeding the destination's tracker so
    // `demote_conflicting_fullscreen_windows` can still find the
    // incumbent fullscreen window on the destination workspace (for
    // mode==workspace) or anywhere in the engine (for mode==global).
    // Seeding the tracker before demote would point it at the arriving
    // window and cause demote to skip the very incumbent it needs to
    // clear, breaking I-fullscreen-exclusive / -global-exclusive.
    if(moved_window.fullscreen_mode == FullscreenMode::workspace
       || moved_window.fullscreen_mode == FullscreenMode::global)
    {
        demote_conflicting_fullscreen_windows(moved_window.id, moved_window.fullscreen_mode);
    }
    if(moved_window.fullscreen_mode == FullscreenMode::workspace)
    {
        destination_workspace.workspace_fullscreen_window = moved_window.id;
    }
    else if(moved_window.fullscreen_mode == FullscreenMode::global)
    {
        m_global_fullscreen_window = moved_window.id;
    }

    set_workspace_focus(destination_workspace_index, moved_window.id);
    return true;
}

void LayoutEngine::move_focused_to_workspace(std::string_view name)
{
    const auto focus = focused_window();
    if(!focus || name.empty())
    {
        return;
    }

    const auto source_location = location_of(*focus);
    if(!source_location || source_location->workspace_index != active_workspace_index())
    {
        return;
    }

    const auto source_workspace_name = m_workspaces[source_location->workspace_index].name;
    if(!move_window_to_workspace(*focus, name))
    {
        return;
    }

    const auto destination_index = m_workspace_indices.find(std::string{name});
    if(destination_index == m_workspace_indices.end())
    {
        return;
    }
    m_previous_workspace_name = source_workspace_name;
    m_active_workspace_index = destination_index->second;
    m_active_workspace_name = m_workspaces[destination_index->second].name;
}

} // namespace yucca::core
