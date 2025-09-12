#pragma once

#include "yucca/core/command.hpp"
#include "yucca/core/types.hpp"

#include <optional>
#include <string>
#include <variant>

namespace yucca::core
{

/// Event emitted after backend discovery of a top-level window.
struct WindowDiscoveredEvent final
{
    WindowId window;
};

/// Event emitted after a managed or pending window disappears.
struct WindowDestroyedEvent final
{
    WindowId window;
};

/// Event emitted when a registered binding is pressed.
struct HotkeyPressedEvent final
{
    std::string binding;
    std::optional<WindowId> foreground_window;
};

/// Event emitted when native foreground focus moves to a managed window.
struct WindowFocusedEvent final
{
    WindowId window;
};

/// Event emitted after a native mouse drag of a managed tiled window.
struct WindowDragCompletedEvent final
{
    WindowId window;
    Rect rectangle;
    Point cursor;
};

/// Event emitted after a native mouse resize of a managed tiled window.
struct WindowResizeCompletedEvent final
{
    WindowId window;
    Rect rectangle;
};

/// Event emitted when a managed native window is minimized or restored.
struct WindowMinimizedChangedEvent final
{
    WindowId window;
    bool minimized{false};
};

/// Event emitted when native maximize state changes outside Yucca.
struct WindowMaximizedChangedEvent final
{
    WindowId window;
    bool maximized{false};
};

/// Event emitted when the native workspace/desktop changes outside Yucca.
struct WorkspaceActivatedEvent final
{
    std::string name;
};

/// Event emitted by IPC or config bindings after command parsing.
struct CommandReceivedEvent final
{
    Command command;
};

/// Event requesting reconciliation with actual Windows state.
struct ReconcileRequestedEvent final
{
};

/// Event requesting reapplication of the current layout snapshot.
struct LayoutReapplyRequestedEvent final
{
    /// Force backend placement even when the WM model's desired snapshot is
    /// unchanged. Native move/size/location events use this to correct drift.
    bool force{true};
};

/// Event emitted when the native message pump is shutting down.
struct ExitRequestedEvent final
{
};

/// Typed event queue payload for the future single-owner WM actor.
using Event = std::variant<
    WindowDiscoveredEvent,
    WindowDestroyedEvent,
    HotkeyPressedEvent,
    WindowFocusedEvent,
    WindowDragCompletedEvent,
    WindowResizeCompletedEvent,
    WindowMinimizedChangedEvent,
    WindowMaximizedChangedEvent,
    WorkspaceActivatedEvent,
    CommandReceivedEvent,
    ReconcileRequestedEvent,
    LayoutReapplyRequestedEvent,
    ExitRequestedEvent>;

} // namespace yucca::core
