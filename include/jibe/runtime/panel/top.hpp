#pragma once
// jibe::ui::panel — THE routing function for panel priority.
//
// The overlay state itself lives in ONE variant slot (m.ui.panel — see
// overlay_state.hpp): opening is assignment, exclusivity is structural.
// This header answers the one remaining question the slot cannot answer
// alone: WHO OWNS THE KEYBOARD when the slot's overlay coexists with the
// deliberate non-members —
//
//   login       (its own state machine; auth gates everything)
//   permission  (domain state raised mid-turn by the stream reducer)
//
// top(m) composes those sources in canonical priority order.
// subscribe.cpp routes keys to top(m); view.cpp renders top(m). Same
// function ⇒ keys and pixels cannot diverge. Both consumers are
// exhaustive switches on Kind, so a new overlay without arms is a
// -Wswitch warning, not a silent dead key or an invisible modal.

#include "jibe/runtime/model.hpp"
#include "jibe/runtime/login.hpp"
#include "jibe/runtime/panel/slot.hpp"

namespace jibe::ui::panel {

// The active (topmost) overlay, in canonical priority order:
//   1. login       — owns the whole keyboard until auth completes.
//   2. permission  — a blocked tool's y/n must be answerable over anything.
//   3. the slot    — whatever exclusive panel is open (at most one, by
//                    construction).
[[nodiscard]] inline Kind top(const Model& m) noexcept {
    if (login::is_open(m.ui.login))         return Kind::Login;
    if (m.d.pending_permission.has_value()) return Kind::Permission;
    if (m.d.pending_git_review.has_value()) return Kind::GitReview;
    if (m.d.pending_question.has_value())   return Kind::Question;
    if (const Kind k = kind_of(m.ui.panel); k != Kind::None) return k;
    return Kind::None;
}

} // namespace jibe::ui::panel
