/// @file
/// Property-based / fuzz-style regression tests for the layout engine.
///
/// Sway and i3 both rely on "exercise the engine through a long sequence
/// of user-shaped operations" testing to catch state-corruption bugs
/// that scenario tests miss because no human author would have written
/// the exact failing sequence. i3 does this implicitly through its
/// `testcases/t/` suite (each `.t` drives a long synthetic IPC stream);
/// sway does it informally with manual runs. We formalize it here.
///
/// The contract: every command we model, applied in any order at any
/// time, must leave the engine in an invariant-clean state. The test
/// fixture deterministically (fixed PRNG seeds) generates many such
/// sequences and runs `check_invariants` after every step. On failure
/// the seed, step index, and violation list are printed so the failing
/// sequence can be reproduced by hand.
///
/// This is intentionally cheap: ~250 lines, zero external deps, runs in
/// well under a second on a single core. Coverage scales with the
/// sequence length × seed count constants; bump them if you add a new
/// command that the existing generator should reach.

#include "yucca/core/command.hpp"
#include "yucca/core/layout.hpp"
#include "yucca/core/types.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#include "test_support.hpp"

namespace
{

/// Discards a `[[nodiscard]]` return value from a layout-engine fuzz
/// call. The fuzzer deliberately drives the engine through nonsense
/// command sequences (insert into a workspace that does not exist,
/// focus a stale window id, etc.) so most calls will return an
/// `std::expected<...>` error variant -- the test only cares that the
/// engine remains invariant-clean afterwards, never the per-call
/// success/failure. Using a dedicated `void` sink instead of
/// `discard(...)` keeps the bugprone-unused-return-value
/// check satisfied without compromising the "we really do want to
/// discard this" intent.
template<typename T>
constexpr void discard(T&& /*ignored*/) noexcept
{
}

using namespace yucca::core;

constexpr Rect fuzz_work_area{0, 0, 1920, 1080};

/// xorshift64* — deterministic, well-distributed, header-only. Used to
/// pick commands and arguments per fuzz step.
class Rng final
{
public:
    explicit Rng(std::uint64_t seed) noexcept : m_state{seed == 0 ? 1ULL : seed} {}

    [[nodiscard]] std::uint64_t next() noexcept
    {
        m_state ^= m_state << 13U;
        m_state ^= m_state >> 7U;
        m_state ^= m_state << 17U;
        return m_state;
    }

    [[nodiscard]] std::uint64_t in_range(std::uint64_t bound) noexcept
    {
        return bound == 0U ? 0U : next() % bound;
    }

    [[nodiscard]] bool flip() noexcept
    {
        return (next() & 1U) != 0U;
    }

private:
    std::uint64_t m_state;
};

void seed_engine(LayoutEngine& engine)
{
    const auto names = std::to_array<std::string>({"1", "2", "3", "4"});
    engine.configure_workspaces(std::span<const std::string>{names}, std::string_view{"1"});
    discard(engine.insert_window(WindowId{1001}));
    discard(engine.insert_window(WindowId{1002}));
    discard(engine.insert_window(WindowId{1003}));
}

[[nodiscard]] std::vector<WindowId> all_managed_windows(const LayoutEngine& engine)
{
    std::vector<WindowId> out;
    for(const auto& workspace : engine.workspaces())
    {
        for(const auto& window : workspace.windows)
        {
            out.push_back(window.id);
        }
    }
    return out;
}

void apply_random_step(LayoutEngine& engine, Rng& rng, std::uint64_t& next_id)
{
    enum class Action : std::uint8_t
    {
        insert,
        remove,
        focus_window,
        focus_direction,
        focus_relative,
        move_direction,
        split,
        layout,
        workspace,
        move_to_workspace,
        fullscreen,
        minimize,
        toggle_floating,
        resize,
        mark,
        unmark,
        k_count,
    };

    const auto action =
        static_cast<Action>(rng.in_range(static_cast<std::uint64_t>(Action::k_count)));
    const auto windows = all_managed_windows(engine);

    switch(action)
    {
        case Action::insert:
        {
            discard(engine.insert_window(WindowId{next_id++}, rng.flip()));
            break;
        }
        case Action::remove:
        {
            if(!windows.empty())
            {
                engine.remove_window(windows[rng.in_range(windows.size())]);
            }
            break;
        }
        case Action::focus_window:
        {
            if(!windows.empty())
            {
                discard(engine.focus_window(windows[rng.in_range(windows.size())]));
            }
            break;
        }
        case Action::focus_direction:
        {
            const auto targets = std::to_array<FocusTarget>({
                FocusTarget::left,
                FocusTarget::right,
                FocusTarget::up,
                FocusTarget::down,
                FocusTarget::parent,
                FocusTarget::child,
            });
            discard(engine.apply_command(
                Command{FocusCommand{
                    .target = targets[rng.in_range(targets.size())],
                }}
            ));
            break;
        }
        case Action::focus_relative:
        {
            discard(engine.apply_command(
                Command{FocusCommand{
                    .target = rng.flip() ? FocusTarget::next : FocusTarget::previous,
                }}
            ));
            break;
        }
        case Action::move_direction:
        {
            const auto dirs = std::to_array<Direction>({
                Direction::left,
                Direction::right,
                Direction::up,
                Direction::down,
            });
            discard(engine.apply_command(
                Command{MoveCommand{
                    .direction = dirs[rng.in_range(dirs.size())],
                }}
            ));
            break;
        }
        case Action::split:
        {
            const auto layouts = std::to_array<ContainerLayout>({
                ContainerLayout::splith,
                ContainerLayout::splitv,
                ContainerLayout::tabbed,
                ContainerLayout::stacked,
            });
            discard(engine.apply_command(
                Command{SplitCommand{
                    .layout = layouts[rng.in_range(layouts.size())],
                }}
            ));
            break;
        }
        case Action::layout:
        {
            const auto layouts = std::to_array<ContainerLayout>({
                ContainerLayout::splith,
                ContainerLayout::splitv,
                ContainerLayout::tabbed,
                ContainerLayout::stacked,
            });
            discard(engine.apply_command(
                Command{LayoutCommand{
                    .layout = layouts[rng.in_range(layouts.size())],
                }}
            ));
            break;
        }
        case Action::workspace:
        {
            const auto targets = std::to_array<std::string>({"1", "2", "3", "4", "5", "fuzz"});
            discard(engine.apply_command(
                Command{WorkspaceCommand{
                    .selector = WorkspaceSelector::named,
                    .name = targets[rng.in_range(targets.size())],
                }}
            ));
            break;
        }
        case Action::move_to_workspace:
        {
            const auto targets = std::to_array<std::string>({"1", "2", "3", "4", "fuzz"});
            discard(engine.apply_command(
                Command{MoveContainerToWorkspaceCommand{
                    .workspace_name = targets[rng.in_range(targets.size())],
                }}
            ));
            break;
        }
        case Action::fullscreen:
        {
            const auto modes = std::to_array<ToggleMode>({
                ToggleMode::toggle,
                ToggleMode::enable,
                ToggleMode::disable,
            });
            const auto scopes = std::to_array<FullscreenMode>({
                FullscreenMode::workspace,
                FullscreenMode::global,
            });
            discard(engine.apply_command(
                Command{FullscreenCommand{
                    .mode = modes[rng.in_range(modes.size())],
                    .scope = scopes[rng.in_range(scopes.size())],
                }}
            ));
            break;
        }
        case Action::minimize:
        {
            if(!windows.empty())
            {
                discard(
                    engine.set_window_minimized(windows[rng.in_range(windows.size())], rng.flip())
                );
            }
            break;
        }
        case Action::mark:
        {
            const auto names = std::to_array<std::string>({"a", "b", "c", "fuzzy"});
            const auto ops = std::to_array<MarkOperation>({
                MarkOperation::add,
                MarkOperation::replace,
                MarkOperation::toggle,
            });
            discard(engine.mark_focused_window(
                names[rng.in_range(names.size())],
                ops[rng.in_range(ops.size())]
            ));
            break;
        }
        case Action::unmark:
        {
            const auto names = std::to_array<std::string>({"", "a", "b", "c", "fuzzy"});
            discard(engine.unmark_focused_window(names[rng.in_range(names.size())]));
            break;
        }
        case Action::toggle_floating:
        {
            const auto modes = std::to_array<ToggleMode>({
                ToggleMode::toggle,
                ToggleMode::enable,
                ToggleMode::disable,
            });
            discard(engine.apply_command(
                Command{FloatingCommand{
                    .mode = modes[rng.in_range(modes.size())],
                }}
            ));
            break;
        }
        case Action::resize:
        {
            const auto actions = std::to_array<ResizeAction>({
                ResizeAction::grow,
                ResizeAction::shrink,
            });
            const auto dims = std::to_array<ResizeDimension>({
                ResizeDimension::width,
                ResizeDimension::height,
            });
            discard(engine.apply_command(
                Command{ResizeCommand{
                    .action = actions[rng.in_range(actions.size())],
                    .dimension = dims[rng.in_range(dims.size())],
                    .unit = ResizeUnit::pixels,
                    .amount = 10 + static_cast<int>(rng.in_range(40)),
                }}
            ));
            break;
        }
        case Action::k_count:
            break;
    }
}

void run_seed(std::uint64_t seed, int sequence_length)
{
    LayoutEngine engine{fuzz_work_area};
    seed_engine(engine);
    Rng rng{seed};
    std::uint64_t next_id = 2000;

    for(int step = 0; step < sequence_length; ++step)
    {
        apply_random_step(engine, rng, next_id);
        const auto violations = engine.check_invariants();
        if(violations.empty())
        {
            continue;
        }
        std::ostringstream report;
        report << "random sequence broke an invariant. seed=" << seed << " step=" << step
               << " violations:";
        for(const auto& v : violations)
        {
            report << "\n  - " << v;
        }
        throw yucca::tests::AssertionFailure{report.str()};
    }
}

} // namespace

YUCCA_TEST(layout_engine_invariants_hold_under_random_command_sequences)
{
    // 1000 seeds × 100 steps = 100 000 random command applications.
    // Densely exercises the command surface; any new command added to
    // the generator above gets covered without additional plumbing.
    //
    // To reproduce a specific failure: change seed_count to 1 and the
    // single seed below to the failing seed from the report; the
    // sequence is fully deterministic.
    constexpr int seed_count = 1000;
    constexpr int sequence_length = 100;
    for(std::uint64_t seed = 1; seed <= seed_count; ++seed)
    {
        run_seed(seed, sequence_length);
    }
}

YUCCA_TEST(layout_engine_invariants_hold_under_long_focused_fuzz_sequences)
{
    // Single very long sequence per seed -- catches accumulated drift
    // (focus stack overflow, workspace creation growth, weight
    // normalization drift, marks-table growth, etc.) that short
    // sequences miss.
    constexpr int seed_count = 50;
    constexpr int sequence_length = 3000;
    for(std::uint64_t seed = 1; seed <= seed_count; ++seed)
    {
        run_seed(seed * 7919U, sequence_length);
    }
}

YUCCA_TEST(layout_engine_invariants_hold_under_high_window_count_stress)
{
    // Specialized stress: keep window count high (>60 windows) so
    // every step exercises the multi-window paths
    // (cross-workspace moves, focus stack capping, weight
    // normalization across many siblings, mark uniqueness against a
    // large mark set, etc.). The default fuzz generator alternates
    // insert/remove which keeps counts low on average; this test
    // biases insertion 4:1 over removal so the engine actually
    // accumulates the populations we care about.
    constexpr int seed_count = 15;
    constexpr int sequence_length = 600;
    constexpr int preload_windows = 60;
    for(std::uint64_t seed = 1; seed <= seed_count; ++seed)
    {
        LayoutEngine engine{fuzz_work_area};
        seed_engine(engine);
        Rng rng{seed * 6151U};
        std::uint64_t next_id = 3000;

        for(int i = 0; i < preload_windows; ++i)
        {
            discard(engine.insert_window(WindowId{next_id++}));
        }
        for(int step = 0; step < sequence_length; ++step)
        {
            if(rng.in_range(5U) == 0U)
            {
                discard(engine.insert_window(WindowId{next_id++}));
            }
            else
            {
                apply_random_step(engine, rng, next_id);
            }
            const auto violations = engine.check_invariants();
            if(violations.empty())
            {
                continue;
            }
            std::ostringstream report;
            report << "high-window-count stress broke an invariant. seed=" << seed
                   << " step=" << step << " violations:";
            for(const auto& v : violations)
            {
                report << "\n  - " << v;
            }
            throw yucca::tests::AssertionFailure{report.str()};
        }
    }
}

YUCCA_TEST(layout_engine_invariants_hold_under_split_heavy_stress)
{
    // Specialized stress: bias toward split/wrap commands so the tree
    // grows deeply nested before being torn down. Exercises the
    // squash/normalize/equalize-weights paths under maximum churn.
    constexpr int seed_count = 15;
    constexpr int sequence_length = 600;
    for(std::uint64_t seed = 1; seed <= seed_count; ++seed)
    {
        LayoutEngine engine{fuzz_work_area};
        seed_engine(engine);
        Rng rng{seed * 4889U};
        std::uint64_t next_id = 4000;

        for(int step = 0; step < sequence_length; ++step)
        {
            if(rng.in_range(100U) < 35U)
            {
                const auto layouts = std::to_array<ContainerLayout>({
                    ContainerLayout::splith,
                    ContainerLayout::splitv,
                    ContainerLayout::tabbed,
                    ContainerLayout::stacked,
                });
                discard(engine.apply_command(
                    Command{SplitCommand{
                        .layout = layouts[rng.in_range(layouts.size())],
                    }}
                ));
                discard(engine.insert_window(WindowId{next_id++}));
            }
            else
            {
                apply_random_step(engine, rng, next_id);
            }
            const auto violations = engine.check_invariants();
            if(violations.empty())
            {
                continue;
            }
            std::ostringstream report;
            report << "split-heavy stress broke an invariant. seed=" << seed << " step=" << step
                   << " violations:";
            for(const auto& v : violations)
            {
                report << "\n  - " << v;
            }
            throw yucca::tests::AssertionFailure{report.str()};
        }
    }
}
