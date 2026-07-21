#pragma once

// Implementation partial for `yucca::runtime::WindowManagerController`.
// Do NOT include this header directly: it is parsed in the context of
// `yucca/runtime/controller.inl`, which has already included the
// standard-library headers, the `controller.hpp` class declaration, and
// the `yucca::runtime::detail` free-helper block this file depends on.

namespace yucca::runtime
{
template<platform::BackendLike Backend>
std::expected<void, RuntimeError> WindowManagerController<Backend>::handle_discovered_window(
    const core::WindowDiscoveredEvent& discovered
)
{
    if(m_dropped_after_kill_ignored.contains(discovered.window))
    {
        return {};
    }

    const auto focus_before = m_layout.focused_window();
    if(m_layout.is_managed(discovered.window))
    {
        m_last_window_facts[discovered.window] = CachedWindowFacts{
            .title = discovered.facts.title,
            .class_name = discovered.facts.class_name,
            .process_name = discovered.facts.process_name,
        };
        m_consecutive_missing_reconciles.erase(discovered.window);
        if(!discovered.facts.cloaked)
        {
            m_consecutive_cloaked_on_active.erase(discovered.window);
        }
        if(!core::matches_ignored_title_signature(discovered.facts))
        {
            return {};
        }

        note(
            "auto-forgetting W" + std::to_string(discovered.window.value()) + " '"
            + discovered.facts.title + "' class=" + discovered.facts.class_name
            + ": now matches a known floating-overlay signature after the host app renamed it"
        );
        m_layout.remove_window(discovered.window);
        clear_pending_focus(discovered.window);
        m_consecutive_cloaked_on_active.erase(discovered.window);
        m_intended_workspace_for_window.erase(discovered.window);
        m_consecutive_missing_reconciles.erase(discovered.window);
        m_reconciles_since_kill_attempt.erase(discovered.window);
        m_last_window_facts.erase(discovered.window);
        m_dropped_after_kill_ignored.insert(discovered.window);
        m_workspace_sync_dirty = true;

        auto applied = apply_current_layout();
        if(applied && m_initialized && m_layout.focused_window() != focus_before)
        {
            focus_active_window(FocusIntentPolicy::debounce_os_bounce);
        }
        return applied;
    }

    const auto decision = core::classify_window(
        discovered.facts,
        core::ClassificationOptions{
            .defer_minimized_as_pending = m_first_reconcile_done,
        }
    );
    const bool managed = decision.disposition == core::WindowDisposition::managed_tiled
                      || decision.disposition == core::WindowDisposition::managed_floating;
    auto workspace_hint = discovered.workspace_hint;
    if((managed || decision.disposition == core::WindowDisposition::pending)
       && !m_intended_workspace_for_window.contains(discovered.window))
    {
        if(!workspace_hint)
        {
            auto native_workspace = m_backend.native_workspace_for_window(discovered.window);
            if(!native_workspace)
            {
                note(
                    "native workspace probe failed for W"
                    + std::to_string(discovered.window.value()) + ": "
                    + native_workspace.error().message
                );
            }
            else
            {
                workspace_hint = std::move(*native_workspace);
            }
        }
        std::string initial_workspace = workspace_hint && !workspace_hint->empty()
                                          ? *workspace_hint
                                          : std::string{m_layout.active_workspace()};
        if(!initial_workspace.empty())
        {
            m_intended_workspace_for_window.emplace(
                discovered.window,
                std::move(initial_workspace)
            );
        }
    }
    if(!managed)
    {
        return {};
    }

    const auto plan = detail::insertion_plan_for(
        m_config,
        discovered.facts,
        !m_options.strict_tiling
            && decision.disposition == core::WindowDisposition::managed_floating
    );
    const bool floating = m_options.strict_tiling ? false : plan.floating;

    std::string_view workspace_name;
    if(plan.workspace_name)
    {
        workspace_name = *plan.workspace_name;
    }
    else if(
        const auto intended = m_intended_workspace_for_window.find(discovered.window);
        intended != m_intended_workspace_for_window.end() && !intended->second.empty()
    )
    {
        workspace_name = intended->second;
    }
    else if(workspace_hint && !workspace_hint->empty())
    {
        workspace_name = *workspace_hint;
    }

    auto inserted = m_layout.insert_window(discovered.window, floating, workspace_name);
    if(!inserted)
    {
        note("failed to manage window: " + inserted.error().message);
        return {};
    }

    note(
        "managed W" + std::to_string(discovered.window.value()) + " '" + discovered.facts.title
        + "' class=" + discovered.facts.class_name + " process=" + discovered.facts.process_name
        + " workspace='"
        + (workspace_name.empty() ? std::string{m_layout.active_workspace()}
                                  : std::string{workspace_name})
        + "'"
    );
    m_last_window_facts[discovered.window] = CachedWindowFacts{
        .title = discovered.facts.title,
        .class_name = discovered.facts.class_name,
        .process_name = discovered.facts.process_name,
    };
    if(plan.border_style_override || plan.border_width_override)
    {
        m_layout.set_window_border_override(
            discovered.window,
            plan.border_style_override,
            plan.border_width_override
        );
    }
    m_intended_workspace_for_window.erase(discovered.window);
    m_workspace_sync_dirty = true;

    auto applied = apply_current_layout();
    if(applied && m_initialized && m_layout.focused_window() != focus_before)
    {
        focus_active_window(FocusIntentPolicy::debounce_os_bounce);
    }
    return applied;
}

template<platform::BackendLike Backend>
std::expected<void, RuntimeError> WindowManagerController<Backend>::reconcile_windows()
{
    // Snapshot the active workspace's focused window BEFORE any model
    // mutation so we can detect whether this reconcile changed it (new
    // window discovered, focused window auto-forgotten, MRU restore,
    // ...). If it did, we must push that to the backend at the end --
    // see the post-apply block below for the full rationale.
    const auto focus_before = m_layout.focused_window();

    auto monitors = m_backend.enumerate_monitors();
    if(!monitors)
    {
        return std::unexpected{detail::make_error(
            monitors.error().code,
            "failed to enumerate monitors: " + monitors.error().message
        )};
    }
    m_layout.set_work_area(detail::selected_work_area(*monitors, m_options.fallback_work_area));

    auto windows = m_backend.enumerate_windows();
    if(!windows)
    {
        return std::unexpected{detail::make_error(
            windows.error().code,
            "failed to enumerate windows: " + windows.error().message
        )};
    }

    std::unordered_set<std::uint64_t> discovered;
    discovered.reserve(windows->size());
    int managed_count = 0;
    int ignored_count = 0;
    int pending_count = 0;
    int reused_count = 0;
    std::vector<std::string> rejection_reasons;
    // Recovery audits run once per second. Two consecutive observations
    // preserve roughly one second of grace without stretching cleanup to ten
    // seconds under the bounded audit cadence.
    constexpr int cloaked_leftover_threshold = 2;
    constexpr int kill_ignored_threshold = 2;
    std::vector<core::WindowId> auto_forgotten_leftovers;
    // Subset of `auto_forgotten_leftovers` that came specifically from
    // the kill-debounce heuristic. These get hard-ignored on future
    // enumerations (HWND alive but won't die); the cloaked-leftover
    // path is excluded because a cloaked-now-uncloaked window IS a
    // legitimate window the user expects to come back.
    std::vector<core::WindowId> auto_forgotten_via_kill_ignored;
    for(const auto& snapshot : *windows)
    {
        // Hard-skip windows we've already auto-forgotten via the
        // kill-ignored heuristic. The HWND is alive (it ignored
        // `WM_CLOSE`) so the OS keeps returning it from
        // `enumerate_windows`, but we deliberately keep it out of the
        // engine so the leftover doesn't keep coming back into the
        // user's tile space. The mark is cleared on
        // `WindowDestroyedEvent`, so a real destroy lets the next
        // incarnation be classified normally.
        if(m_dropped_after_kill_ignored.contains(snapshot.id))
        {
            continue;
        }

        if(m_layout.is_managed(snapshot.id))
        {
            // Kill-debounce leftover detection. If the user invoked
            // `kill` on this window N reconciles ago and the HWND is
            // STILL in the enumeration, the OS is ignoring the close
            // message -- canonical case is Explorer's
            // `OperationStatusWindow` (file-operation progress dialog)
            // after the operation completes. Forget the window so the
            // user gets their tile space back; the HWND stays alive on
            // the OS side and will be re-managed if Windows ever
            // re-enables it. Real windows that respect close messages
            // come down via `WindowDestroyedEvent` inside the debounce
            // window, which clears the counter before this fires.
            if(auto kill_attempt = m_reconciles_since_kill_attempt.find(snapshot.id);
               kill_attempt != m_reconciles_since_kill_attempt.end())
            {
                ++kill_attempt->second;
                if(kill_attempt->second >= kill_ignored_threshold)
                {
                    std::string note_text = "auto-forgetting leftover W";
                    note_text += std::to_string(snapshot.id.value());
                    note_text += " '";
                    note_text += snapshot.facts.title;
                    note_text += "' class=";
                    note_text += snapshot.facts.class_name;
                    note_text += ": kill ignored for ";
                    note_text += std::to_string(kill_ignored_threshold);
                    note_text += " consecutive reconciles "
                                 "(HWND silently ignored WM_CLOSE)";
                    note(std::move(note_text));
                    auto_forgotten_leftovers.push_back(snapshot.id);
                    auto_forgotten_via_kill_ignored.push_back(snapshot.id);
                    continue;
                }
            }
            // Cloaked-leftover detection. A managed window that is
            // assigned to the active yucca workspace but is cloaked
            // by the shell shouldn't exist -- it should be visible
            // (we're on its workspace) or un-cloaked. Persistently
            // cloaked-while-active means Windows is holding the HWND
            // in a stuck state we can't recover from via close
            // messages (the canonical case is Explorer's
            // OperationStatusWindow after a file operation
            // completes). Forget it.
            const bool on_active_workspace = [&]()
            {
                const auto workspace_of_window = workspace_name_for_window(snapshot.id);
                return workspace_of_window && *workspace_of_window == m_layout.active_workspace();
            }();
            if(snapshot.facts.cloaked && on_active_workspace)
            {
                auto& counter = m_consecutive_cloaked_on_active[snapshot.id];
                ++counter;
                if(counter >= cloaked_leftover_threshold)
                {
                    std::string note_text = "auto-forgetting leftover W";
                    note_text += std::to_string(snapshot.id.value());
                    note_text += " '";
                    note_text += snapshot.facts.title;
                    note_text += "' class=";
                    note_text += snapshot.facts.class_name;
                    note_text += ": cloaked-by-shell for ";
                    note_text += std::to_string(cloaked_leftover_threshold);
                    note_text += " consecutive reconciles while on the "
                                 "active workspace";
                    note(std::move(note_text));
                    auto_forgotten_leftovers.push_back(snapshot.id);
                    continue;
                }
            }
            else
            {
                m_consecutive_cloaked_on_active.erase(snapshot.id);
            }
            // Refresh the cached identifying facts every reconcile so
            // the `tree` dump shows current titles even when an app
            // renames its top-level window in place (Microsoft Teams,
            // browsers, IDEs all do this). Cheap: a few small string
            // copies per managed window per reconcile tick.
            m_last_window_facts[snapshot.id] = CachedWindowFacts{
                .title = snapshot.facts.title,
                .class_name = snapshot.facts.class_name,
                .process_name = snapshot.facts.process_name,
            };
            // Re-classify managed windows against the STABLE subset
            // of the ignore rules: identifying-metadata signatures
            // that change only when the host app intentionally
            // renames its window (Microsoft Teams creates the
            // "Sharing control bar" with some neutral initial title,
            // then renames it the moment screen sharing starts).
            // Without this, classification runs at first management
            // only, the rename happens "behind the classifier's
            // back," and the now-matching ignore signature has no
            // path to take effect -- the window stays tiled until
            // the daemon restarts.
            //
            // Transient ignore reasons (`not visible`, `cloaked`,
            // `metadata not stable`) are deliberately excluded:
            // those go through the existing cull-threshold path
            // which absorbs Virtual Desktop switch cloaks and
            // similar OS-level state oscillations without dropping
            // the window outright.
            if(core::matches_ignored_title_signature(snapshot.facts))
            {
                std::string note_text = "auto-forgetting W";
                note_text += std::to_string(snapshot.id.value());
                note_text += " '";
                note_text += snapshot.facts.title;
                note_text += "' class=";
                note_text += snapshot.facts.class_name;
                note_text += ": now matches a known floating-overlay signature "
                             "after the host app renamed it";
                note(std::move(note_text));
                auto_forgotten_leftovers.push_back(snapshot.id);
                // Persist the ignore until the HWND is genuinely
                // destroyed. Without this the host app's NEXT rename
                // back to a non-matching title would re-classify the
                // SAME WindowId as managed_tiled, then a few ticks
                // later Teams renames it back into the overlay
                // signature, we auto-forget again, and the user sees
                // the toolbar flapping in and out of the layout
                // forever. The `auto_forgotten_via_kill_ignored`
                // vector is the existing "never re-manage until
                // destroyed" channel; the rename case has the same
                // semantics so it reuses the same set.
                auto_forgotten_via_kill_ignored.push_back(snapshot.id);
                continue;
            }
            // Re-classify path for floating pop-ups: a window the
            // classifier first saw before its title settled into a
            // known floating signature (e.g., Outlook's Reminders
            // pop-up launches with an empty title) would otherwise
            // stay stuck as `managed_tiled` forever. We don't add to
            // the kill-ignored set since these are real user-facing
            // windows that should re-enter on the next pass with
            // their now-final disposition.
            //
            // DISABLED 2026-05-25: fires every reconcile for any
            // window matching a floating signature, including
            // `managed_floating` windows the prior reconcile just
            // created — produces a visible re-render loop and races
            // with sibling classification under load. Re-enabling
            // requires plumbing the current per-window disposition
            // here so we only drop on a `managed_tiled` →
            // `managed_floating` transition.
            discovered.insert(snapshot.id.value());
            ++reused_count;
            continue;
        }

        const core::ClassificationOptions classification_options{
            // First reconcile after daemon start admits manageable
            // windows even if currently minimized -- the engine's
            // own state starts non-minimized for them and the
            // backend's visible-placement path un-minimizes the HWND
            // when it lands the tile.
            .defer_minimized_as_pending = m_first_reconcile_done,
        };
        const auto decision = core::classify_window(snapshot.facts, classification_options);
        const bool managed = decision.disposition == core::WindowDisposition::managed_tiled
                          || decision.disposition == core::WindowDisposition::managed_floating;

        // Record the first-seen yucca workspace for any window we
        // might eventually manage (currently pending OR ready to
        // manage). We keep the FIRST observation's choice so a window
        // that is pending while the user switches desktops still
        // anchors to where it was launched, not where it happens to
        // be when its metadata stabilizes. Prefer the backend's
        // `workspace_hint` over `m_layout.active_workspace()` because
        // at first observation the OS has typically already placed
        // the window on the desktop that was active at the moment of
        // creation -- exactly the "launched from desktop X" anchor
        // we want. Falls back to the current active workspace when
        // Windows hasn't published a desktop for the window yet
        // (very-newly-created windows during their cloaked startup
        // phase). Ignored windows never reach the engine, so we skip
        // tracking them to keep the map bounded.
        if(managed || decision.disposition == core::WindowDisposition::pending)
        {
            if(!m_intended_workspace_for_window.contains(snapshot.id))
            {
                std::string initial_workspace;
                if(snapshot.workspace_hint && !snapshot.workspace_hint->empty())
                {
                    initial_workspace = *snapshot.workspace_hint;
                }
                else
                {
                    initial_workspace = std::string{m_layout.active_workspace()};
                }
                if(!initial_workspace.empty())
                {
                    m_intended_workspace_for_window.emplace(
                        snapshot.id,
                        std::move(initial_workspace)
                    );
                }
            }
        }

        if(!managed)
        {
            if(decision.disposition == core::WindowDisposition::pending)
            {
                ++pending_count;
            }
            else
            {
                ++ignored_count;
            }
            if(rejection_reasons.size() < 32U)
            {
                std::string sample = "rejected '";
                sample += snapshot.facts.title;
                sample += "' (class=";
                sample += snapshot.facts.class_name;
                sample += ", process=";
                sample += snapshot.facts.process_name;
                sample += "): ";
                sample += decision.reason;
                rejection_reasons.push_back(std::move(sample));
            }
            continue;
        }

        discovered.insert(snapshot.id.value());
        const auto plan = detail::insertion_plan_for(
            m_config,
            snapshot.facts,
            !m_options.strict_tiling
                && decision.disposition == core::WindowDisposition::managed_floating
        );
        const bool floating = m_options.strict_tiling ? false : plan.floating;
        // Routing precedence:
        //   1. explicit `for_window` / `assign` rule (`plan.workspace_name`)
        //   2. the first-seen workspace we anchored above
        //      (`m_intended_workspace_for_window`), which captures where the
        //      user was when the window was launched -- this is what fixes
        //      the slow-launch-app bug where Windows moves a still-loading
        //      window to whatever desktop is active when the window finally
        //      becomes visible
        //   3. the backend's per-window hint (so a freshly-discovered
        //      window we didn't see before stays on the desktop the user
        //      already has it on)
        //   4. the active workspace as a fallback
        std::string_view workspace_name;
        if(plan.workspace_name)
        {
            workspace_name = *plan.workspace_name;
        }
        else if(
            const auto intended = m_intended_workspace_for_window.find(snapshot.id);
            intended != m_intended_workspace_for_window.end() && !intended->second.empty()
        )
        {
            workspace_name = intended->second;
        }
        else if(snapshot.workspace_hint && !snapshot.workspace_hint->empty())
        {
            workspace_name = *snapshot.workspace_hint;
        }
        auto inserted = m_layout.insert_window(snapshot.id, floating, workspace_name);
        if(!inserted)
        {
            note("failed to manage window: " + inserted.error().message);
            continue;
        }
        {
            // Log the per-window details when we first manage a window
            // so users can correlate WindowId values from `yuccactl
            // tree` back to actual processes / titles when debugging
            // leftovers and stale entries.
            std::string note_text = "managed W";
            note_text += std::to_string(snapshot.id.value());
            note_text += " '";
            note_text += snapshot.facts.title;
            note_text += "' class=";
            note_text += snapshot.facts.class_name;
            note_text += " process=";
            note_text += snapshot.facts.process_name;
            note_text += " workspace='";
            note_text += workspace_name.empty() ? std::string{m_layout.active_workspace()}
                                                : std::string{workspace_name};
            note_text += "'";
            note(std::move(note_text));
        }
        // Seed the per-window facts cache for the newly-managed
        // window so the `tree` dump can render its title alongside
        // the `Wxx` id from the very first reconcile pass after
        // management.
        m_last_window_facts[snapshot.id] = CachedWindowFacts{
            .title = snapshot.facts.title,
            .class_name = snapshot.facts.class_name,
            .process_name = snapshot.facts.process_name,
        };
        if(plan.border_style_override || plan.border_width_override)
        {
            m_layout.set_window_border_override(
                snapshot.id,
                plan.border_style_override,
                plan.border_width_override
            );
        }
        // Once the window is in the engine, the anchor has done its
        // job: subsequent reconciles see it as managed and the engine
        // owns the workspace assignment. Drop the entry so the map
        // stays bounded.
        m_intended_workspace_for_window.erase(snapshot.id);
        ++managed_count;
    }

    // Apply the auto-forget decisions made during the snapshot loop.
    // Done outside the loop so we don't mutate engine state while
    // iterating its dependencies. Each forgotten window's tracking
    // state in this controller is dropped here too -- the engine's
    // own state was already mutated indirectly by `remove_window`.
    for(const auto window : auto_forgotten_leftovers)
    {
        m_layout.remove_window(window);
        clear_pending_focus(window);
        m_consecutive_cloaked_on_active.erase(window);
        m_intended_workspace_for_window.erase(window);
        m_consecutive_missing_reconciles.erase(window);
        m_reconciles_since_kill_attempt.erase(window);
        m_last_window_facts.erase(window);
    }
    // Permanently ignore windows we auto-forgot because they are
    // either resisting close messages (kill-debounce path) or because
    // the host app renamed them into a known floating-overlay
    // signature (rename-into-ignore path). Both cases share the
    // semantics "never re-manage this WindowId until the HWND is
    // actually destroyed" -- without that, the next reconcile would
    // re-discover the live HWND and re-classify it as managed,
    // putting the leftover / overlay right back into the user's tile
    // space. The cloaked-leftover heuristic deliberately does NOT
    // add to this set because a now-cloaked window may legitimately
    // un-cloak again on a Virtual Desktop switch.
    for(const auto window : auto_forgotten_via_kill_ignored)
    {
        m_dropped_after_kill_ignored.insert(window);
    }

    {
        std::string summary = "reconcile: enumerated ";
        summary += std::to_string(windows->size());
        summary += " windows (";
        summary += std::to_string(managed_count);
        summary += " newly managed, ";
        summary += std::to_string(reused_count);
        summary += " already managed, ";
        summary += std::to_string(ignored_count);
        summary += " ignored, ";
        summary += std::to_string(pending_count);
        summary += " pending)";
        note(summary);
    }
    if(managed_count == 0 && reused_count == 0)
    {
        for(const auto& reason : rejection_reasons)
        {
            note(reason);
        }
    }

    std::vector<core::WindowId> currently_managed;
    for(const auto& workspace : m_layout.workspaces())
    {
        for(const auto& window : workspace.windows)
        {
            currently_managed.push_back(window.id);
        }
    }
    // A window that "disappears" from a single enumeration cycle is
    // usually a transient cloak — e.g., the user switched Virtual
    // Desktops and the window is still alive but momentarily not
    // visible to EnumWindows from the current desktop's vantage point.
    // Only remove after the window has been missing for several
    // reconciles in a row. Real destroys arrive via WindowDestroyedEvent
    // and are handled there, so this counter is purely a safety net
    // for catalog inconsistencies (which should be rare).
    constexpr int reconcile_missing_threshold = 2;
    int removed_due_to_missing_threshold = 0;
    for(const auto window : currently_managed)
    {
        if(discovered.contains(window.value()))
        {
            m_consecutive_missing_reconciles.erase(window);
            continue;
        }
        const auto entry = m_consecutive_missing_reconciles.emplace(window, 0);
        entry.first->second += 1;
        if(entry.first->second >= reconcile_missing_threshold)
        {
            note(
                "removing window not seen for " + std::to_string(reconcile_missing_threshold)
                + " consecutive reconciles: W" + std::to_string(window.value())
            );
            m_layout.remove_window(window);
            clear_pending_focus(window);
            m_consecutive_missing_reconciles.erase(entry.first);
            removed_due_to_missing_threshold += 1;
        }
    }

    // Only mark workspace sync dirty when this reconcile actually changed
    // the model. A bare reconcile triggered by EVENT_OBJECT_CREATE for a
    // tooltip / popup / IME / browser child window will see managed_count
    // == 0 and no removals, and there's no point round-tripping through
    // the Virtual Desktop COM API just to confirm what we already know.
    // The Win32 backend may still fire one reconcile per second of churn
    // even after coalescing, so this idempotence guard is the second line
    // of defense after EventQueue's coalesce-on-push.
    const bool model_changed = managed_count > 0 || !auto_forgotten_leftovers.empty()
                            || !auto_forgotten_via_kill_ignored.empty()
                            || removed_due_to_missing_threshold > 0;
    if(model_changed)
    {
        m_workspace_sync_dirty = true;
    }
    // Latch after the snapshot loop has fully run so subsequent
    // reconciles use the default (defer minimized as pending) policy.
    // Done before `apply_current_layout` so an apply-layout failure on
    // the very first reconcile does not cause us to retry the
    // "un-minimize everything" pass on every tick after.
    m_first_reconcile_done = true;

    auto applied = apply_current_layout();

    // `apply_layout` only sizes/shows/hides HWNDs - it never issues
    // `SetForegroundWindow`. So when reconcile changes focused (new
    // tab in a tabbed/stacked container, MRU restore after a kill,
    // etc.) the OS keyboard target stays on the previously-focused
    // window unless we push it here. The `m_initialized` gate avoids
    // doubling up with `initialize`'s post-reconcile focus push, and
    // `debounce_os_bounce` lets the event handler re-push once if
    // Windows races us with a foreground reversal.
    if(applied && m_initialized && m_layout.focused_window() != focus_before)
    {
        yucca::logging::log(
            "ctrl.reconcile",
            "focus_changed before={} after={}",
            focus_before ? focus_before->value() : 0U,
            m_layout.focused_window() ? m_layout.focused_window()->value() : 0U
        );
        focus_active_window(FocusIntentPolicy::debounce_os_bounce);
    }

    return applied;
}
} // namespace yucca::runtime
