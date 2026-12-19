// settings_list_view.cpp — the settings lists (Ctrl+K → Settings, and the
// Commands/Subagents/Hooks lists it opens). One list overlay, built
// on the house Picker widget so it frames/scrolls like every other picker.
//
// Two modes, both rendered here:
//   • list  — rows from settings::items_for(concern), each led by a HEALTH
//             badge (● connected / ◌ connecting / ⚠ attention) or, for
//             navigation rows, an affordance arrow; the Enter action lives in
//             the right-aligned hint + footer, never the badge.
//   • add   — a one-line prompt (header) with a live caret; footer shows
//             the format hint + submit/cancel keys.

#include "jibe/runtime/view/panels.hpp"
#include "panels_common.hpp"   // kPanel* widths, panel_viewport_h

#include "jibe/runtime/view/helpers.hpp"
#include "jibe/runtime/view/hints.hpp"   // key_hints — the shared footer idiom
#include "jibe/runtime/view/palette.hpp"
#include "jibe/runtime/panel/settings/list.hpp"
#include "jibe/runtime/panel/settings/items.hpp"
#include "jibe/runtime/fuzzy.hpp"   // search hit highlight

#include <maya/widget/jibe/panel.hpp>
#include <maya/widget/jibe/panel/caret.hpp>

#include <algorithm>
#include <string>
#include "jibe/runtime/view/look.hpp"
#include <maya/widget/jibe/rows.hpp>

namespace pn = jibe::ui::panel;

namespace jibe::ui {

namespace se = jibe::settings;

namespace {

struct Badge { std::string glyph; Color color; };

// Health badge — the LEADING glyph on a top-level row. A row shows its STATE
// at a glance (connected / connecting / failed), the way every jibe status
// surface does. The Enter action (remove / approve) is communicated by the
// footer + the right-aligned hint, NOT the badge — so a healthy connected
// server never wears a scary red ✕.
Badge status_badge(se::Item::Status s) {
    switch (s) {
        case se::Item::Status::Ok:      return {ui::mark::on, success};  // ● connected/healthy
        case se::Item::Status::Pending: return {ui::mark::pending, muted};    // ◌ connecting…
        case se::Item::Status::Bad:     return {ui::mark::warn, warn};     // ⚠ error/attention
        case se::Item::Status::Neutral:
        default:                        return {" ", muted};
    }
}

// Navigation rows (RAG / Smart / Appearance / profile) that jump elsewhere
// show a subtle affordance arrow instead of a health dot — they have no
// health, they're doors. Returns std::nullopt for rows that should use the
// status badge.
//
// Every action that OPENS A PANE belongs here. Appearance was missing, so
// the one row that opens the biggest pane in Settings was the only door
// without a handle — it read as a value row that happened to do something
// when you pressed Enter. The arrow is the affordance that says "this leads
// somewhere", and a door without it is just a surprise.
std::optional<Badge> nav_badge(se::Action a) {
    // Every door, from the enum's own definition — not a list restated here
    // and left to drift.
    if (se::opens_pane(a)) return Badge{ui::mark::arrow, highlight};   // →
    // Cycling a value in place is not a door: it changes something HERE, so
    // it gets a distinct glyph rather than the one that means "leads away".
    if (a == se::Action::CycleProfile) return Badge{ui::mark::redo, info};  // ↻
    return std::nullopt;
}

// Whether this concern supports the inline `a`dd flow.
bool can_add(se::Category c) {
    return c == se::Category::Commands
        || c == se::Category::Agents;
}

// The prompt shown while typing a new entry, per concern.
const char* add_prompt(se::Category c) {
    switch (c) {
        case se::Category::Commands: return "new command name (creates .jibe/commands/<name>.md)";
        case se::Category::Agents:   return "new subagent name (creates .jibe/agents/<name>.md)";
        default:                     return "";
    }
}

} // namespace

Element settings_list_panel(const Model& m) {
    const auto* o = m.ui.panel.get<pn::SettingsList>();
    if (!o) return maya::Panel::empty();

    const bool adding = o->input_active;
    auto rows = se::items_for(m, o->concern);

    Panel::Config cfg;
    cfg.title      = std::string{" "} + se::label(o->concern) + " ";
    cfg.accent     = highlight;   // cyan, matching the command palette
    cfg.min_width  = panel_detail::kPanelWide;   // value + provenance column
    // The SHARED responsive height, not a hardcoded 14. A fixed list taller
    // than the terminal scrolls the base's top rows into native scrollback
    // that cannot be reclaimed — which is the whole reason
    // panel_viewport_h() exists (see pickers_common.hpp).
    cfg.viewport_h = panel_detail::panel_viewport_h();
    // Scroll like every other picker: a scroll-less panel paints the
    // overflow past the modal border.
    cfg.scroll     = &m.ui.settings_list_scroll;
    cfg.selected   = adding ? -1 : o->index;

    // ── Header ─────────────────────────────────────────────────
    if (adding) {
        // The live add prompt. Make it visually own the pane: a bright
        // prompt line with a REAL caret, the format hint above it dim.
        // cfg.selected == -1 already removes the list highlight, so the
        // eye lands here.
        //
        // with_caret, not a glyph appended at the end: the caret renders
        // AT o->cursor (←/→ work mid-string), and a long paste windows
        // under it (‹/› markers) instead of walking off the
        // right edge — same machinery as every panel text field.
        cfg.header.push_back(ui::pane::Note{add_prompt(o->concern)});
        cfg.header.push_back(ui::pane::Field{.text = o->input, .cursor = o->cursor,
                                         .width = panel_detail::panel_terminal_cols() - 12});
    } else if (o->concern == se::Category::General) {
        // The hub searches every setting: the filter line is the header.
        cfg.header.push_back(filter_header(o->query, "every setting", highlight));
    } else {
        cfg.header.push_back(ui::pane::Note{se::subtitle(o->concern)});
    }
    cfg.header.push_back(ui::pane::Gap{});

    // ── Search results (hub with a query) ─────────────────────────────
    if (se::is_search(*o)) {
        const auto hits = se::search(o->index_rows, o->query);
        if (hits.empty()) {
            cfg.prebuilt.push_back(ui::pane::Empty{"no setting matches \"" + o->query + "\""});
        }
        for (int k = 0; k < static_cast<int>(hits.size()); ++k) {
            const auto& hit = o->index_rows[static_cast<std::size_t>(hits[static_cast<std::size_t>(k)])];
            Panel::Item row;
            row.badge       = ui::mark::arrow;   // → opens a pane
            row.badge_style = fg_of(highlight);
            row.leading       = hit.label;
            row.leading_style = fg_of(fg);
            // Highlight each typed word where it hits the label.
            row.highlight     = se::label_match(hit.label, o->query);
            row.highlight_fg  = highlight;
            // The current value stands out; where it lives stays quiet.
            std::string where = se::pane_label(hit.pane);
            if (!hit.section.empty()) where += ui::mark::sep + hit.section;
            if (!hit.value.empty()) {
                row.trailing       = hit.value;
                row.trailing_style = fg_of(info);
                row.origin         = where;
            } else {
                row.trailing       = where;
                row.trailing_style = fg_dim(muted);
            }
            row.help = hit.help;   // the widget shows it on the selected row only
            cfg.items.push_back(std::move(row));
        }
        cfg.selected = hits.empty() ? -1 : o->index;
        cfg.footer.push_back(ui::pane::Gap{});
        if (!hits.empty())
            cfg.footer.push_back(ui::pane::Position{.at = o->index, .of = static_cast<int>(hits.size()),
                                                .noun = "settings"});
        cfg.footer.push_back(key_hints({{ui::mark::updown, "move", 5},
                                        {ui::mark::enter, "open", 5},
                                        {"esc", "clear", 5}}));
        return Panel{std::move(cfg)}.build();
    }

    // ── Rows (dimmed while adding, to focus the prompt) ──────────
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        const auto& it = rows[static_cast<std::size_t>(i)];
        // Top-level rows lead with a HEALTH badge (status), except pure
        // navigation rows (RAG / Smart / Appearance / profile), which show an
        // affordance arrow — see nav_badge, which owns that list.
        const Badge b = nav_badge(it.action).value_or(status_badge(it.status));

        Panel::Item row;
        row.badge         = b.glyph;
        row.badge_style   = fg_of(adding ? muted : b.color);
        row.leading       = it.primary;
        row.leading_style = fg_of(adding ? muted : fg);
        row.trailing       = it.secondary;
        row.trailing_style = fg_dim(muted);
        // Info rows (no Enter action) carry PROSE in `secondary`. As a
        // trailing cell that prose right-aligns and fights the leading for
        // one row's width. Prose belongs UNDER the row — the same
        // Item::help idiom the palette uses — full width, shown on the
        // focused row. Actionable rows keep secondary as trailing: theirs
        // is short reference data (a command line, a path), not prose.
        if (it.action == se::Action::None) {
            row.help = it.secondary;
            row.trailing.clear();
        }
        cfg.items.push_back(std::move(row));
    }

    // ── Footer ─────────────────────────────────────────────────
    if (adding) {
        // Mode hint in the note line — the same slot the panel's derived
        // editing hint uses, so the add prompt reads like every other
        // editing mode.
        cfg.note = std::string{"typing"} + ui::mark::sep + ui::mark::enter + " create" + ui::mark::sep + "esc cancel";
    } else {
        cfg.footer.push_back(ui::pane::Gap{});
        // Action hint for the focused row, then keys (+ `a add`).
        std::string act_hint;
        if (o->index >= 0 && o->index < static_cast<int>(rows.size()))
            act_hint = rows[static_cast<std::size_t>(o->index)].hint;
        if (!act_hint.empty())
            cfg.footer.push_back(ui::pane::KeyAction{.key = ui::mark::enter, .action = act_hint, .prominent = true});

        // The shared key_hints idiom (hints.hpp), not hand-built runs —
        // every other picker's footer goes through it, and the drift this
        // file had (its own spacing, its own hue choices) is exactly what
        // the helper exists to prevent. Conditional verbs stay conditional.
        std::vector<Hint> keys{{ui::mark::updown, "move", 5},
                               {ui::mark::enter, "act", 5}};
        if (o->concern == se::Category::General) keys.push_back({"type", "search", 4});
        if (can_add(o->concern)) {        } else if (can_add(o->concern)) {
            keys.push_back({"a", "add", 2, success});
        }
        keys.push_back({"esc", "close", 5});
        cfg.footer.push_back(key_hints(std::move(keys)));
    }

    return Panel{std::move(cfg)}.build();
}

} // namespace jibe::ui
