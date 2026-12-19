// settings_list_update — reducer for the settings pickers (Ctrl+K →
// Commands/Agents/Hooks). One list modal parameterised by the
// concern it was opened with. ↑↓ move over the live rows; Enter runs the
// focused row's Action; Esc closes. Row resolution is index-into-live
// (settings::items_for), never a stale enum — the same correctness rule
// the command palette uses.

#include "jibe/runtime/app/update/internal.hpp"
#include "jibe/runtime/app/update.hpp"
#include "jibe/runtime/app/deps.hpp"
#include "jibe/domain/ui_theme.hpp"
#include "jibe/runtime/app/cmd_factory.hpp"   // settings_add, load_library

#include <algorithm>
#include <utility>

#include <maya/core/overload.hpp>

#include "jibe/runtime/panel/settings/items.hpp"
#include "jibe/runtime/panel/step.hpp"
#include "jibe/runtime/view/helpers.hpp"   // utf8_encode / utf8_prev

namespace pn = jibe::ui::panel;

namespace jibe::app::detail {

namespace {
// Re-enter the whole-Msg reducer, in place.
//
// These rows dispatch across FIVE different domains (profile, rag, smart,
// appearance, meta), which is exactly why they go through the top-level
// reducer instead of naming a domain reducer each: the row's action IS the
// dispatch table. update() still returns a pair, so unpack it here — one
// place rather than at every row.
[[nodiscard]] Cmd reenter(Model& m, Msg msg) {
    auto [next, cmd] = jibe::app::update(std::move(m), std::move(msg));
    m = std::move(next);
    return std::move(cmd);
}
} // namespace


using maya::overload;
namespace se = jibe::settings;
namespace cmdf = jibe::app::cmd;   // cmd_factory (local vars named `cmd` shadow the ns)

namespace {
// True when row `i` is one the user can act on (Enter/toggle/etc).
[[nodiscard]] bool actionable_at(const std::vector<se::Item>& rows, int i) {
    return i >= 0 && i < static_cast<int>(rows.size())
        && rows[static_cast<std::size_t>(i)].action != se::Action::None;
}

// Cursor-landing SSOT for the settings list: the index of the first row the
// user can ACT on, scanning from `start` in `dir` (+1 down / -1 up), `start`
// included. Skips Action::None rows (headers, built-in listings, empty-state
// placeholders). If nothing actionable exists that way, returns `start`
// clamped — so a wholly-informational pane (e.g. Agents built-ins) still has
// a valid, stable cursor and never lands out of range. Used by open and move
// so "where the cursor sits" is decided in ONE place.
[[nodiscard]] int first_actionable(const std::vector<se::Item>& rows,
                                   int start, int dir) {
    const int n = static_cast<int>(rows.size());
    if (n <= 0) return 0;
    start = std::clamp(start, 0, n - 1);
    const int step = dir < 0 ? -1 : 1;
    for (int i = start; i >= 0 && i < n; i += step)
        if (rows[static_cast<std::size_t>(i)].action != se::Action::None)
            return i;
    return start;
}

// Open the pane a search hit lives in, on that row. Descends, so Esc comes
// back to the search with its query.
[[nodiscard]] Msg open_hit(const se::ListOpen::Hit& h) {
    using P = se::ListOpen::Pane;
    switch (h.pane) {
        case P::Smart:      return Msg{OpenSmartMode{h.row}};
        case P::Appearance: return Msg{OpenAppearance{h.row}};
        case P::Sandbox:    return Msg{OpenSandbox{h.row}};
        case P::WebSearch:  return Msg{OpenWebSearch{h.row}};
        case P::Prefill:    return Msg{OpenPrefill{h.row}};
        case P::Skills:     return Msg{OpenSkillsSettings{h.row}};
        case P::General:    break;   // handled in place by the caller
    }
    return Msg{NoOp{}};
}
}  // namespace

// Every setting in every form pane, from each pane's own form builder.
std::vector<se::ListOpen::Hit> settings_search_index(const Model& m) {
    using P = se::ListOpen::Pane;
    std::vector<se::ListOpen::Hit> out;
    se::index_form(out, build_smart_form(m, true),     P::Smart);
    se::index_form(out, appearance_form_for_search(m), P::Appearance);
    se::index_form(out, sandbox_form_for_search(m),    P::Sandbox);
    se::index_form(out, web_search_form_for_search(m), P::WebSearch);
    se::index_form(out, prefill_form_for_search(m),    P::Prefill);
    se::index_form(out, skills_form_for_search(m),     P::Skills);
    // The hub's own rows (#133), from the same items_for the hub renders.
    // Door rows (Appearance, Sandbox, ...) stay in: finding a pane by its
    // own name is useful, and they rank alongside that pane's fields.
    const auto rows = se::items_for(m, se::Category::General);
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        const auto& r = rows[static_cast<std::size_t>(i)];
        if (r.action == se::Action::None) continue;
        se::ListOpen::Hit h;
        h.label = r.primary;
        h.help  = r.secondary;
        h.pane  = P::General;
        h.item  = i;
        out.push_back(std::move(h));
    }
    return out;
}

Cmd settings_list_update(Model& m, msg::SettingsListMsg sm) {
    return std::visit(overload{
        [&](OpenSettingsList& e) -> Cmd {
            // Land the cursor on the first ACTIONABLE row, not a leading
            // header. first_actionable clamps to a valid index for a
            // wholly-informational / empty pane too.
            const int start =
                first_actionable(se::items_for(m, e.concern), 0, +1);
            // descend(), not assignment.
            //
            // Assignment overwrites whatever was open, so the pane Esc came
            // FROM is gone and Esc closes the whole stack instead of
            // stepping back one. Reached from Ctrl+K the palette's adopt()
            // used to paper over this; reached any other way — a direct
            // key, another pane handing off — there was nothing to adopt and
            // Esc dropped the user on the thread. descend() stashes the
            // parent at the open site, which is the one place that always
            // knows what it is replacing.
            // A different list opened from a list (the hub's doors) is a step
            // down, so Esc returns to the hub; reopening the same list is a
            // rebuild.
            const auto* cur = m.ui.panel.get<pn::SettingsList>();
            if (cur && cur->concern != e.concern)
                m.ui.panel.push(pn::SettingsList{{e.concern, start}});
            else
                m.ui.panel.descend(pn::SettingsList{{e.concern, start}});
            // A fresh open starts at the top — don't inherit the scroll
            // offset of the last visit (the widget's keep-selection-in-view
            // would fight the stale offset for a frame). PR #34.
            m.ui.settings_list_scroll.y = 0;
            if (e.concern == se::Category::General)
                if (auto* hub = m.ui.panel.get<pn::SettingsList>())
                    hub->index_rows = settings_search_index(m);
            return Cmd::none();
        },
        [&](CloseSettingsList) -> Cmd {
            // Esc unwinds one level: the palette snapshot stashed at open
            // (query and cursor intact), or the thread when ^S-style direct
            // entry left no parent. The old hand-reconstruction mapped the
            // category back to a palette command; the snapshot just IS the
            // palette the user left.
            ascend(m);
            return Cmd::none();
        },
        [&](SettingsListMove& e) -> Cmd {
            auto* o = m.ui.panel.get<pn::SettingsList>();
            if (!o) return Cmd::none();
            if (se::is_search(*o)) {
                const int hits = static_cast<int>(se::search(o->index_rows, o->query).size());
                o->index = ui::step(o->index, e.delta, hits);
                return Cmd::none();
            }
            auto rows = se::items_for(m, o->concern);
            const int n = static_cast<int>(rows.size());
            if (n <= 0) { o->index = 0; return Cmd::none(); }

            // Land only on rows you can act on, and wrap at the ends like
            // every list. A pane with no actionable row still scrolls.
            const int idx = std::clamp(o->index, 0, n - 1);
            bool any = false;
            for (int i = 0; i < n; ++i) any = any || actionable_at(rows, i);
            o->index = any
                ? ui::step_over(idx, e.delta, n,
                                [&](int i) { return !actionable_at(rows, i); })
                : ui::step(idx, e.delta, n);
            return Cmd::none();
        },
        [&](SettingsListActivate) -> Cmd {
            auto* o = m.ui.panel.get<pn::SettingsList>();
            if (!o) return Cmd::none();
            if (se::is_search(*o)) {
                const auto hits = se::search(o->index_rows, o->query);
                if (o->index < 0 || o->index >= static_cast<int>(hits.size()))
                    return Cmd::none();
                const auto& h = o->index_rows[static_cast<std::size_t>(
                    hits[static_cast<std::size_t>(o->index)])];
                if (h.pane == se::ListOpen::Pane::General) {
                    // A hub row: a fresh hub, cursor on that row, pushed
                    // over the search so Esc returns to it (query intact),
                    // like every other hit. Nothing fires until Enter.
                    pn::SettingsList hub{{se::Category::General, h.item}};
                    hub.index_rows = settings_search_index(m);
                    m.ui.panel.push(std::move(hub));
                    m.ui.settings_list_scroll.y = 0;
                    return Cmd::none();
                }
                return reenter(m, open_hit(h));
            }
            auto rows = se::items_for(m, o->concern);
            if (o->index < 0 || o->index >= static_cast<int>(rows.size()))
                return Cmd::none();
            const se::Item& row = rows[static_cast<std::size_t>(o->index)];

            switch (row.action) {
                case se::Action::CycleProfile:
                    return reenter(m, Msg{CycleProfile{}});
                case se::Action::OpenSmart: {
                    // Descending, not jumping: the pane opens with the list
                    // still open, so descend() stashes it as the Esc target.
                    return reenter(m, Msg{OpenSmartMode{}});
                }
                case se::Action::OpenAppearance: {
                    return reenter(m, Msg{OpenAppearance{}});
                }
                case se::Action::OpenSandbox: {
                    return reenter(m, Msg{OpenSandbox{}});
                }
                case se::Action::OpenWebSearch: {
                    return reenter(m, Msg{OpenWebSearch{}});
                }
                case se::Action::OpenPrefill: {
                    return reenter(m, Msg{OpenPrefill{}});
                }
                case se::Action::OpenWireTools: {
                    return reenter(m, Msg{OpenPrefill{{}, true}});
                }
                case se::Action::OpenSkillsSettings: {
                    return reenter(m, Msg{OpenSkillsSettings{}});
                }
                case se::Action::OpenList:
                    // OpenSettingsList descends, so Esc comes back here.
                    return reenter(m, Msg{OpenSettingsList{row.target}});
                case se::Action::ToggleChangesStrip: {
                    return reenter(m, Msg{ToggleChangesStrip{}});
                }
                case se::Action::ToggleAutoTitle: {
                    return reenter(m, Msg{ToggleAutoTitle{}});
                }
                case se::Action::CycleCompactAt: {
                    return reenter(m, Msg{CycleCompactAt{}});
                }
                case se::Action::ToggleKeepRetrying: {
                    return reenter(m, Msg{ToggleKeepRetrying{}});
                }
                case se::Action::ToggleQuestions: {
                    return reenter(m, Msg{ToggleQuestions{}});
                }
                case se::Action::CycleToolLoading: {
                    return reenter(m, Msg{CycleToolLoading{}});
                }
                case se::Action::ApproveHooks:
                    // Consent MUST be a deliberate terminal action — the
                    // picker can't safely own the y/N prompt while it holds
                    // the screen. Point at the CLI.
                    return set_status_toast(m,
                        "run `jibe hooks approve` in a shell to review "
                        "+ approve (consent is deliberate by design)");
                case se::Action::PickSubagentModel: {
                    if (row.arg.empty()) return Cmd::none();
                    // Same hand-off as a Smart Mode slot: the Subagents list
                    // rides in the picker's `from`, Esc or a pick returns.
                    pn::Models picker{{0, ""}, {}, std::nullopt, row.arg};
                    m.ui.panel.descend(std::move(picker));
                    return models_update(m, msg::ModelsMsg{OpenModels{}});
                }
                case se::Action::None:
                default:
                    return Cmd::none();
            }
        },
        [&](SettingsListRemove) -> Cmd {
            // On a Subagents row, `d` puts that type back on the automatic
            // routing (nothing destructive, so no two-step confirm).
            if (auto* so = m.ui.panel.get<pn::SettingsList>();
                so && so->concern == se::Category::Agents && !so->input_active) {
                const auto rows = se::items_for(m, so->concern);
                if (so->index < 0 || so->index >= static_cast<int>(rows.size())) return Cmd::none();
                const se::Item& row = rows[static_cast<std::size_t>(so->index)];
                if (row.action != se::Action::PickSubagentModel
                    || !m.d.persisted.subagent_models.erase(row.arg))
                    return Cmd::none();
                auto save = save_record(m);
                auto toast = set_status_toast(m,
                    (row.arg == "*" ? std::string{"subagents"} : row.arg) + ": automatic model");
                return Cmd::batch(std::move(save), std::move(toast));
            }
            return Cmd::none();
        },
        [&](SettingsListEditOpen& e) -> Cmd {
            auto* o = m.ui.panel.get<pn::SettingsList>();
            if (!o || o->input_active) return Cmd::none();
            // No concern has an editor form; `a` is the one-line starter
            // prompt, `e` a no-op.
            if (e.add)
                return reenter(m, Msg{SettingsListAddStart{}});
            return Cmd::none();
        },
        [&](SettingsListAddStart) -> Cmd {
            auto* o = m.ui.panel.get<pn::SettingsList>();
            if (!o) return Cmd::none();
            // Add is only meaningful for the file/config-backed concerns.
            if (o->concern != se::Category::Commands
                && o->concern != se::Category::Agents)
                return Cmd::none();
            o->input_active = true;
            o->input.clear();
            o->cursor = 0;
            return Cmd::none();
        },
        [&](SettingsListChar& e) -> Cmd {
            auto* o = m.ui.panel.get<pn::SettingsList>();
            if (!o || !o->input_active) return Cmd::none();
            const std::string utf8 = ui::utf8_encode(e.ch);
            o->input.insert(static_cast<std::size_t>(o->cursor), utf8);
            o->cursor += static_cast<int>(utf8.size());
            return Cmd::none();
        },
        [&](SettingsListPaste& e) -> Cmd {
            auto* o = m.ui.panel.get<pn::SettingsList>();
            if (!o || !o->input_active) return Cmd::none();
            // The add-prompt is a single line (a new file's name). Flatten any newlines/tabs
            // in the paste to spaces so a multi-line clipboard can't smuggle
            // a line break into the one-line field or split the arg vector.
            std::string clean;
            clean.reserve(e.text.size());
            for (char c : e.text)
                clean += (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
            o->input.insert(static_cast<std::size_t>(o->cursor), clean);
            o->cursor += static_cast<int>(clean.size());
            return Cmd::none();
        },
        [&](SettingsSearchInput& e) -> Cmd {
            auto* o = m.ui.panel.get<pn::SettingsList>();
            if (!o || o->concern != se::Category::General) return Cmd::none();
            if (o->query.empty() && e.ch == U' ') return Cmd::none();   // no leading space
            o->query += ui::utf8_encode(e.ch);
            o->index = 0;                  // best match first
            m.ui.settings_list_scroll.y = 0;
            return Cmd::none();
        },
        [&](SettingsSearchClear) -> Cmd {
            auto* o = m.ui.panel.get<pn::SettingsList>();
            if (!o) return Cmd::none();
            o->query.clear();
            o->index = first_actionable(se::items_for(m, o->concern), 0, +1);
            m.ui.settings_list_scroll.y = 0;
            return Cmd::none();
        },
        [&](SettingsSearchBackspace) -> Cmd {
            auto* o = m.ui.panel.get<pn::SettingsList>();
            if (!o || o->query.empty()) return Cmd::none();
            o->query.erase(static_cast<std::size_t>(
                ui::utf8_prev(o->query, static_cast<int>(o->query.size()))));
            // Back to the hub rows once the search is blank: land on the
            // first one you can act on.
            if (!se::is_search(*o)) o->query.clear();
            o->index = o->query.empty()
                ? first_actionable(se::items_for(m, o->concern), 0, +1) : 0;
            m.ui.settings_list_scroll.y = 0;
            return Cmd::none();
        },
        [&](SettingsListBackspace) -> Cmd {
            auto* o = m.ui.panel.get<pn::SettingsList>();
            if (!o || !o->input_active || o->cursor <= 0)
                return Cmd::none();
            int p = ui::utf8_prev(o->input, o->cursor);
            o->input.erase(static_cast<std::size_t>(p),
                           static_cast<std::size_t>(o->cursor - p));
            o->cursor = p;
            return Cmd::none();
        },
        [&](SettingsListDelete) -> Cmd {
            auto* o = m.ui.panel.get<pn::SettingsList>();
            if (!o || !o->input_active
                || o->cursor >= static_cast<int>(o->input.size()))
                return Cmd::none();
            const int q = ui::utf8_next(o->input, o->cursor);
            o->input.erase(static_cast<std::size_t>(o->cursor),
                           static_cast<std::size_t>(q - o->cursor));
            return Cmd::none();
        },
        [&](SettingsListCursor& e) -> Cmd {
            auto* o = m.ui.panel.get<pn::SettingsList>();
            if (!o || !o->input_active) return Cmd::none();
            using To = SettingsListCursor::To;
            switch (e.to) {
                case To::Left:  o->cursor = ui::utf8_prev(o->input, o->cursor); break;
                case To::Right: o->cursor = ui::utf8_next(o->input, o->cursor); break;
                case To::Home:  o->cursor = 0; break;
                case To::End:   o->cursor = static_cast<int>(o->input.size()); break;
            }
            return Cmd::none();
        },
        [&](SettingsListCancelInput) -> Cmd {
            auto* o = m.ui.panel.get<pn::SettingsList>();
            if (!o) return Cmd::none();
            o->input_active = false;
            o->input.clear();
            o->cursor = 0;
            return Cmd::none();
        },
        [&](SettingsListSubmitInput) -> Cmd {
            auto* o = m.ui.panel.get<pn::SettingsList>();
            if (!o || !o->input_active) return Cmd::none();
            const std::string line = o->input;
            const se::Category concern = o->concern;
            o->input_active = false;
            o->input.clear();
            o->cursor = 0;
            if (line.empty()) return Cmd::none();   // empty = cancel
            // The create writes a starter file, so it is
            // an effect; SettingsAddDone below picks up its answer.
            return cmdf::settings_add(concern, line);
        },
        [&](SettingsAddDone& d) -> Cmd {
            std::string message = std::move(d.message);
            // Make it usable now: a new command file reaches the Model through
            // a library reload. Agents are scanned per task-tool call, so
            // they are already live.
            Cmd reload = Cmd::none();
            if (d.ok && d.concern == se::Category::Commands) {
                reload = cmdf::load_library();
            }
            // Re-clamp the (possibly grown) list to the top of the new row.
            if (auto* oo = m.ui.panel.get<pn::SettingsList>()) {
                const int cnt =
                    static_cast<int>(se::items_for(m, oo->concern).size());
                oo->index = std::clamp(oo->index, 0, std::max(0, cnt - 1));
            }
            return Cmd::batch(std::move(reload), set_status_toast(m, message));
        },
    }, sm);
}

} // namespace jibe::app::detail
