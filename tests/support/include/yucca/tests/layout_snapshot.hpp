#pragma once

/// @file
/// Deterministic, human-readable serializer for a `LayoutEngine`'s observable
/// state. Tests use this to lock behavior baselines so internal refactors
/// (notably the Phase 2 tree restructure) can be verified by snapshot diffs
/// without leaking the tree's internal shape.
///
/// The output captures only what callers of the public API can observe:
/// active workspace, per-workspace window membership and focus, options, and
/// the active workspace's placement snapshot. It is intentionally NOT a tree
/// dump — the active placement list is the user-visible contract that must
/// stay stable across the upcoming tree refactor.

#include "yucca/core/layout.hpp"

#include <string>

namespace yucca::tests
{

/// Renders a stable, multi-line snapshot of `engine`'s observable state.
///
/// Format (subject to extension; existing lines are stable):
/// ```
/// engine inner_gap=N outer_gap=N border_width=N
/// ws "name" [active] [focus=Wnnn]
///   windows: Wnnn[flags] Wnnn[flags] ...
///   placements:
///     Wnnn rect=(x,y)x(w,h) visible|hidden [focused] [minimized]
///     ...
/// ```
///
/// Non-active workspaces still appear but emit only their window list and
/// focus pointer because `LayoutEngine::compute_placements` is scoped to the
/// active workspace. The serializer never throws and never mutates `engine`.
[[nodiscard]] std::string serialize_layout_snapshot(const yucca::core::LayoutEngine& engine);

} // namespace yucca::tests
