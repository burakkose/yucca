#include "yucca/core/command.hpp"
#include "yucca/core/effect.hpp"
#include "yucca/core/error.hpp"
#include "yucca/core/layout.hpp"
#include "yucca/core/types.hpp"

#include <expected>
#include <utility>
#include <variant>
#include <vector>

#include "layout_detail.hpp"

namespace yucca::core
{
using namespace layout_detail;

std::expected<std::vector<Effect>, Error> LayoutEngine::apply_command(const Command& command)
{
    using Result = std::expected<std::vector<Effect>, Error>;
    const auto one_effect = [](Effect effect) -> Result
    {
        return std::vector<Effect>{std::move(effect)};
    };

    return std::visit(
        Visitor{
            [&](const ExecCommand& exec) -> Result
            {
                return one_effect(
                    RunProcessEffect{
                        .command_line = exec.command_line,
                        .always = exec.always,
                    }
                );
            },
            [&](const ReloadCommand&) -> Result
            {
                return one_effect(RequestReloadConfigEffect{});
            },
            [&](const ExitCommand&) -> Result
            {
                return one_effect(RequestExitEffect{});
            },
            [&](const TreeCommand&) -> Result
            {
                return one_effect(DumpStateEffect{});
            },
            [&](const KillCommand&) -> Result
            {
                auto focus = require_focus();
                if(!focus)
                {
                    return std::unexpected{focus.error()};
                }
                return one_effect(KillWindowEffect{.window = *focus});
            },
            [&](const FocusCommand& focus) -> Result
            {
                const auto previous_focus = focused_window();
                switch(focus.target)
                {
                    case FocusTarget::left:
                        focus_direction(Direction::left);
                        break;
                    case FocusTarget::right:
                        focus_direction(Direction::right);
                        break;
                    case FocusTarget::up:
                        focus_direction(Direction::up);
                        break;
                    case FocusTarget::down:
                        focus_direction(Direction::down);
                        break;
                    case FocusTarget::parent:
                        focus_parent();
                        break;
                    case FocusTarget::previous:
                        focus_relative(-1);
                        break;
                    case FocusTarget::child:
                        focus_child();
                        break;
                    case FocusTarget::next:
                        focus_relative(1);
                        break;
                }
                auto focused = require_focus();
                if(!focused)
                {
                    return std::unexpected{focused.error()};
                }
                std::vector<Effect> effects;
                if(!previous_focus || *previous_focus != *focused)
                {
                    effects = layout_effect();
                }
                append_focus_effects(effects, *focused);
                return effects;
            },
            [&](const MoveCommand& move) -> Result
            {
                move_focused(move.direction);
                return layout_effect();
            },
            [&](const MoveContainerToWorkspaceCommand& move) -> Result
            {
                move_focused_to_workspace(move.workspace_name);
                auto effects = layout_effect();
                if(const auto focus = focused_window())
                {
                    append_focus_effects(effects, *focus);
                }
                return effects;
            },
            [&](const MoveWorkspaceToOutputCommand&) -> Result
            {
                return one_effect(RequestReconcileEffect{});
            },
            [&](const SplitCommand& split) -> Result
            {
                wrap_focused_window(split.layout);
                return layout_effect();
            },
            [&](const LayoutCommand& layout) -> Result
            {
                set_focused_container_layout(layout.layout);
                return layout_effect();
            },
            [&](const WorkspaceCommand& workspace) -> Result
            {
                switch(workspace.selector)
                {
                    case WorkspaceSelector::named:
                        switch_workspace(workspace.name);
                        break;
                    case WorkspaceSelector::next:
                        switch_relative_workspace(1);
                        break;
                    case WorkspaceSelector::previous:
                        switch_relative_workspace(-1);
                        break;
                    case WorkspaceSelector::back_and_forth:
                        switch_workspace(m_previous_workspace_name);
                        break;
                }
                // Emit focus effects so the controller pushes the new
                // workspace's focused window all the way to the backend
                // (SetForegroundWindow + keyboard input attach).
                // Without these effects only the visual focus border
                // updates (apply_layout draws from placement.focused);
                // the OS still routes keyboard input to whatever window
                // last held foreground -- typically a window on the
                // workspace we just switched away from.
                auto effects = layout_effect();
                if(const auto focus = focused_window())
                {
                    append_focus_effects(effects, *focus);
                }
                return effects;
            },
            [&](const FullscreenCommand& fullscreen) -> Result
            {
                set_focused_fullscreen(fullscreen.mode, fullscreen.scope);
                return layout_effect();
            },
            [&](const FloatingCommand& floating) -> Result
            {
                set_focused_floating(floating.mode);
                return layout_effect();
            },
            [&](const ResizeCommand& resize) -> Result
            {
                resize_focused(resize);
                return layout_effect();
            },
            [&](const ModeCommand& mode) -> Result
            {
                return one_effect(ChangeModeEffect{.mode = mode.name});
            },
            [&](const MarkCommand& mark) -> Result
            {
                static_cast<void>(mark_focused_window(mark.name, mark.operation));
                return std::vector<Effect>{};
            },
            [&](const UnmarkCommand& unmark) -> Result
            {
                static_cast<void>(unmark_focused_window(unmark.name));
                return std::vector<Effect>{};
            },
            [&](const BorderCommand& border) -> Result
            {
                static_cast<void>(set_focused_border(border));
                return layout_effect();
            },
            [&](const ShowMarksCommand&) -> Result
            {
                // Yucca has no chrome layer yet; the command is parsed
                // for config compatibility and recorded as a no-op until
                // the future render path lands.
                return std::vector<Effect>{};
            },
            [&](const MovePositionCommand&) -> Result
            {
                // Yucca's strict-tiling runtime owns geometry for tiled
                // windows; move position is a no-op for them. A future
                // floating backend will honor this for floating windows.
                return std::vector<Effect>{};
            },
            [&](const ScratchpadShowCommand&) -> Result
            {
                // Yucca does not implement a scratchpad pool. Accept
                // the command for shared-config compatibility; the
                // runtime emits a diagnostic when the command surfaces.
                return std::vector<Effect>{};
            },
            [&](const MoveToScratchpadCommand&) -> Result
            {
                // See ScratchpadShowCommand handler.
                return std::vector<Effect>{};
            },
        },
        command
    );
}

} // namespace yucca::core
