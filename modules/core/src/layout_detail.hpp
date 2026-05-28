#pragma once

#include "yucca/core/command.hpp"
#include "yucca/core/error.hpp"
#include "yucca/core/types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>

namespace yucca::core::layout_detail
{

inline constexpr auto default_workspace_name = "1";
inline constexpr int floating_divisor = 2;
inline constexpr int minimum_resize_extent = 1;
inline constexpr int minimum_node_weight = 1;

// Compile-time dispatch helper used in place of the
// "overloaded inheritance" idiom (`struct Visitor : Handlers...`).
// The variadic-inheritance form triggers
// `misc-multiple-inheritance` because the bases are not pure-
// virtual interfaces; this composition-based form stores each
// handler in a tuple and dispatches at compile time to the first
// handler whose `operator()` accepts the supplied argument.
// Behaviour is identical to the inheritance form when each
// variant alternative is handled by exactly one of the
// `Handlers` -- the recursive `dispatch` picks the first match
// in declaration order. Drop-in compatible with the existing
// `Visitor{lambda1, lambda2, ...}` call sites via the deduction
// guide below.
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

struct TiledChildSlice final
{
    std::size_t child_index{};
    Rect rectangle;
    int extent{};
};

[[nodiscard]] inline int clamp_to_int(std::int64_t value) noexcept
{
    return detail::clamp_to_int(value);
}

[[nodiscard]] inline int saturating_add(int left, int right) noexcept
{
    return clamp_to_int(static_cast<std::int64_t>(left) + static_cast<std::int64_t>(right));
}

[[nodiscard]] inline int non_negative_difference(int right, int left) noexcept
{
    const auto difference = static_cast<std::int64_t>(right) - static_cast<std::int64_t>(left);
    return difference <= 0 ? 0 : clamp_to_int(difference);
}

[[nodiscard]] inline int available_extent_after_gaps(
    int extent,
    int gap,
    std::size_t count
) noexcept
{
    const int safe_extent = std::max(0, extent);
    if(count <= 1U || gap <= 0)
    {
        return safe_extent;
    }

    const auto gap_count = count - 1U;
    const auto max_gap_count = static_cast<std::size_t>(safe_extent / gap);
    if(gap_count > max_gap_count)
    {
        return 0;
    }
    return safe_extent - (static_cast<int>(gap_count) * gap);
}

[[nodiscard]] inline Error make_error(ErrorCode code, std::string message)
{
    return Error{.code = code, .message = std::move(message)};
}

[[nodiscard]] inline Axis axis_for_direction(Direction direction) noexcept
{
    if(direction == Direction::left || direction == Direction::right)
    {
        return Axis::horizontal;
    }
    return Axis::vertical;
}

[[nodiscard]] inline bool direction_is_before(Direction direction) noexcept
{
    return direction == Direction::left || direction == Direction::up;
}

[[nodiscard]] inline int axis_extent(Rect rectangle, Axis axis) noexcept
{
    return axis == Axis::horizontal ? rectangle.width() : rectangle.height();
}

[[nodiscard]] inline int resize_amount_to_pixels(
    const ResizeCommand& command,
    int available_extent
) noexcept
{
    if(command.unit == ResizeUnit::pixels)
    {
        return command.amount;
    }
    const auto scaled = (static_cast<std::int64_t>(std::max(0, available_extent))
                         * static_cast<std::int64_t>(command.amount))
                      / 100;
    if(scaled == 0 && available_extent > 0)
    {
        return 1;
    }
    return clamp_to_int(scaled);
}

[[nodiscard]] inline int offset_with_gap(int content_offset, int gap, std::size_t index) noexcept
{
    return clamp_to_int(
        static_cast<std::int64_t>(std::max(0, content_offset))
        + (static_cast<std::int64_t>(std::max(0, gap)) * static_cast<std::int64_t>(index))
    );
}

template<typename Node, typename IsTiled, typename WeightOf, typename Fn>
void for_each_tiled_child_slice(
    const Node& node,
    Rect rectangle,
    int inner_gap,
    IsTiled is_tiled,
    WeightOf weight_of,
    Fn fn
)
{
    std::size_t tiled_count = 0;
    std::int64_t total_weight = 0;
    for(const auto& child : node.children)
    {
        if(is_tiled(child))
        {
            ++tiled_count;
            total_weight += weight_of(child);
        }
    }
    if(tiled_count == 0U)
    {
        return;
    }

    const int available_extent = tiled_count == 1U ? axis_extent(rectangle, node.axis())
                                                   : available_extent_after_gaps(
                                                         axis_extent(rectangle, node.axis()),
                                                         inner_gap,
                                                         tiled_count
                                                     );
    int content_offset = 0;
    std::int64_t cumulative_weight = 0;
    std::size_t visible_index = 0;
    for(std::size_t child_index = 0; child_index < node.children.size(); ++child_index)
    {
        const auto& child = node.children[child_index];
        if(!is_tiled(child))
        {
            continue;
        }

        cumulative_weight += weight_of(child);
        const int next_content_offset =
            visible_index + 1U == tiled_count
                ? available_extent
                : clamp_to_int(
                      (static_cast<std::int64_t>(available_extent) * cumulative_weight)
                      / std::max<std::int64_t>(total_weight, 1)
                  );
        const int child_extent = non_negative_difference(next_content_offset, content_offset);
        Rect child_rectangle = rectangle;
        const int child_offset = offset_with_gap(content_offset, inner_gap, visible_index);
        if(node.axis() == Axis::horizontal)
        {
            child_rectangle.x() = saturating_add(rectangle.x(), child_offset);
            child_rectangle.width() =
                visible_index + 1U == tiled_count
                    ? non_negative_difference(rectangle.right(), child_rectangle.x())
                    : child_extent;
        }
        else
        {
            child_rectangle.y() = saturating_add(rectangle.y(), child_offset);
            child_rectangle.height() =
                visible_index + 1U == tiled_count
                    ? non_negative_difference(rectangle.bottom(), child_rectangle.y())
                    : child_extent;
        }

        fn(TiledChildSlice{
            .child_index = child_index,
            .rectangle = child_rectangle,
            .extent = child_extent,
        });
        content_offset = next_content_offset;
        ++visible_index;
    }
}

[[nodiscard]] inline Rect centered_floating_rect(Rect work_area) noexcept
{
    const int safe_width = std::max(0, work_area.width());
    const int safe_height = std::max(0, work_area.height());
    const int width = safe_width / floating_divisor;
    const int height = safe_height / floating_divisor;
    return Rect{
        saturating_add(work_area.x(), (safe_width - width) / floating_divisor),
        saturating_add(work_area.y(), (safe_height - height) / floating_divisor),
        width,
        height,
    };
}

[[nodiscard]] inline Rect inset_rect(Rect rect, int amount) noexcept
{
    if(amount <= 0)
    {
        return rect;
    }
    const int safe_width = std::max(0, rect.width());
    const int safe_height = std::max(0, rect.height());
    const int max_horizontal = safe_width / 2;
    const int max_vertical = safe_height / 2;
    const int x_inset = std::min(amount, max_horizontal);
    const int y_inset = std::min(amount, max_vertical);
    return Rect{
        saturating_add(rect.x(), x_inset),
        saturating_add(rect.y(), y_inset),
        safe_width - (x_inset * 2),
        safe_height - (y_inset * 2),
    };
}

[[nodiscard]] inline bool toggled_value(bool current, ToggleMode mode) noexcept
{
    switch(mode)
    {
        case ToggleMode::toggle:
            return !current;
        case ToggleMode::enable:
            return true;
        case ToggleMode::disable:
            return false;
    }
    return current;
}

} // namespace yucca::core::layout_detail
