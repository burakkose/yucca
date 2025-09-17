#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <thread>
#include <tuple>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <variant>

namespace yucca::runtime::detail
{

inline constexpr auto idle_sleep = std::chrono::milliseconds{10};
inline constexpr std::int64_t nearby_drop_distance = 48;

// Compile-time dispatch helper used in place of the
// "overloaded inheritance" idiom (`struct Visitor : Handlers...`).
// See `modules/core/src/layout_detail.hpp` for the rationale --
// the inheritance form triggers `misc-multiple-inheritance`.
template<typename... Handlers>
class Visitor final
{
public:
    constexpr explicit Visitor(Handlers... handlers) noexcept(
        (std::is_nothrow_move_constructible_v<Handlers> && ...)
    ) : m_handlers{std::move(handlers)...}
    {
    }

    template<typename Arg>
    constexpr decltype(auto) operator()(Arg&& arg)
    {
        return dispatch<0>(std::forward<Arg>(arg));
    }

    template<typename Arg>
    constexpr decltype(auto) operator()(Arg&& arg) const
    {
        return dispatch<0>(std::forward<Arg>(arg));
    }

private:
    std::tuple<Handlers...> m_handlers;

    template<std::size_t Index, typename Arg>
    [[nodiscard]] constexpr decltype(auto) dispatch(Arg&& arg)
    {
        using HandlerType = std::tuple_element_t<Index, std::tuple<Handlers...>>;
        if constexpr(std::is_invocable_v<HandlerType&, Arg>)
        {
            return std::get<Index>(m_handlers)(std::forward<Arg>(arg));
        }
        else
        {
            static_assert(
                Index + 1 < sizeof...(Handlers),
                "Visitor: no handler accepts the supplied argument type"
            );
            return dispatch<Index + 1>(std::forward<Arg>(arg));
        }
    }

    template<std::size_t Index, typename Arg>
    [[nodiscard]] constexpr decltype(auto) dispatch(Arg&& arg) const
    {
        using HandlerType = std::tuple_element_t<Index, std::tuple<Handlers...>>;
        if constexpr(std::is_invocable_v<const HandlerType&, Arg>)
        {
            return std::get<Index>(m_handlers)(std::forward<Arg>(arg));
        }
        else
        {
            static_assert(
                Index + 1 < sizeof...(Handlers),
                "Visitor: no handler accepts the supplied argument type"
            );
            return dispatch<Index + 1>(std::forward<Arg>(arg));
        }
    }
};

template<typename... Handlers>
Visitor(Handlers...) -> Visitor<Handlers...>;

struct DragTarget final
{
    core::WindowId window;
    core::Direction direction{core::Direction::right};
};

[[nodiscard]] inline std::int64_t center_x(core::Rect rectangle) noexcept
{
    return static_cast<std::int64_t>(rectangle.x())
         + (static_cast<std::int64_t>(rectangle.width()) / 2);
}

[[nodiscard]] inline std::int64_t center_y(core::Rect rectangle) noexcept
{
    return static_cast<std::int64_t>(rectangle.y())
         + (static_cast<std::int64_t>(rectangle.height()) / 2);
}

[[nodiscard]] inline std::int64_t absolute_difference(
    std::int64_t left,
    std::int64_t right
) noexcept
{
    return left >= right ? left - right : right - left;
}

[[nodiscard]] inline bool point_inside(core::Point point, core::Rect rectangle) noexcept
{
    return point.x >= rectangle.x() && point.x < rectangle.right() && point.y >= rectangle.y()
        && point.y < rectangle.bottom();
}

[[nodiscard]] inline std::int64_t interval_distance(int point, int start, int end) noexcept
{
    if(point < start)
    {
        return static_cast<std::int64_t>(start) - point;
    }
    if(point >= end)
    {
        return static_cast<std::int64_t>(point) - end + 1;
    }
    return 0;
}

[[nodiscard]] inline std::int64_t point_distance_to_rect(
    core::Point point,
    core::Rect rectangle
) noexcept
{
    return interval_distance(point.x, rectangle.x(), rectangle.right())
         + interval_distance(point.y, rectangle.y(), rectangle.bottom());
}

[[nodiscard]] inline core::Direction drop_direction_for(
    core::Point point,
    core::Rect target
) noexcept
{
    const auto left_distance = absolute_difference(point.x, static_cast<std::int64_t>(target.x()));
    const auto right_distance =
        absolute_difference(point.x, static_cast<std::int64_t>(target.right()));
    const auto top_distance = absolute_difference(point.y, static_cast<std::int64_t>(target.y()));
    const auto bottom_distance =
        absolute_difference(point.y, static_cast<std::int64_t>(target.bottom()));

    auto direction = core::Direction::left;
    auto best = left_distance;
    if(right_distance < best)
    {
        best = right_distance;
        direction = core::Direction::right;
    }
    if(top_distance < best)
    {
        best = top_distance;
        direction = core::Direction::up;
    }
    if(bottom_distance < best)
    {
        direction = core::Direction::down;
    }
    return direction;
}

[[nodiscard]] inline std::optional<DragTarget> drag_target_for(
    std::span<const core::Placement> placements,
    core::WindowId source,
    core::Point cursor
)
{
    const core::Placement* best = nullptr;
    std::int64_t best_distance = std::numeric_limits<std::int64_t>::max();
    for(const auto& placement : placements)
    {
        if(!placement.visible || placement.window == source)
        {
            continue;
        }
        if(point_inside(cursor, placement.rectangle))
        {
            return DragTarget{
                .window = placement.window,
                .direction = drop_direction_for(cursor, placement.rectangle),
            };
        }
        const auto distance = point_distance_to_rect(cursor, placement.rectangle);
        if(distance <= nearby_drop_distance && (best == nullptr || distance < best_distance))
        {
            best = &placement;
            best_distance = distance;
        }
    }

    if(best == nullptr)
    {
        return std::nullopt;
    }
    const auto delta_x = static_cast<std::int64_t>(cursor.x) - center_x(best->rectangle);
    const auto delta_y = static_cast<std::int64_t>(cursor.y) - center_y(best->rectangle);
    const auto direction = [&]
    {
        if(absolute_difference(delta_x, 0) >= absolute_difference(delta_y, 0))
        {
            return delta_x < 0 ? core::Direction::left : core::Direction::right;
        }
        return delta_y < 0 ? core::Direction::up : core::Direction::down;
    }();
    return DragTarget{.window = best->window, .direction = direction};
}

[[nodiscard]] inline bool contains_window(
    std::span<const core::Placement> placements,
    core::WindowId window
) noexcept
{
    return std::ranges::any_of(
        placements,
        [window](const core::Placement& placement)
        {
            return placement.window == window;
        }
    );
}

[[nodiscard]] inline const core::Placement* find_placement(
    std::span<const core::Placement> placements,
    core::WindowId window
) noexcept
{
    const auto found = std::ranges::find_if(
        placements,
        [window](const core::Placement& placement)
        {
            return placement.window == window;
        }
    );
    return found == placements.end() ? nullptr : std::addressof(*found);
}

} // namespace yucca::runtime::detail

#include "yucca/runtime/detail/controller_commands.inl"
#include "yucca/runtime/detail/controller_config.inl"
#include "yucca/runtime/detail/controller_diagnostics.inl"
#include "yucca/runtime/detail/controller_events.inl"
#include "yucca/runtime/detail/controller_focus.inl"
#include "yucca/runtime/detail/controller_layout.inl"
#include "yucca/runtime/detail/controller_lifecycle.inl"
#include "yucca/runtime/detail/controller_reconcile.inl"
#include "yucca/runtime/detail/controller_workspace_sync.inl"
