// fork_update — reducer for forking a thread.
//
// Forking ESCAPES a full context window. It branches the current thread
// into a brand-new one (new id, forked_from = parent) that starts FRESH
// with near-zero context — NOT a copy or a summary of the parent. The
// parent's full transcript is exported to a Markdown file under
// ~/.jibe/threads, and the fork is seeded with a single synthetic
// `fork_note` message (Role::User) that:
//   • tells the MODEL where that transcript lives, to be read ON DEMAND
//     with the `read` tool only when earlier context is actually needed;
//   • renders as a visible "\u2443 Forked" event card so the fresh thread is
//     not a blank screen.
// This is the entire fork mechanism: no summarization, no verbatim copy,
// no up-front token cost — just a pointer the agent can follow lazily.
//
// The original thread is saved and left completely untouched — a fork is
// non-destructive by construction.

#include "jibe/runtime/app/update/internal.hpp"
#include "jibe/runtime/app/update.hpp"
#include "jibe/runtime/app/deps.hpp"
#include "jibe/runtime/app/cmd_factory.hpp"

#include <chrono>
#include <utility>

#include <maya/core/overload.hpp>

#include "jibe/runtime/panel/common.hpp"
#include "jibe/store/store.hpp"
#include "jibe/io/persistence.hpp"
#include "jibe/tool/skills.hpp"
#include "jibe/provider/selection.hpp"   // prewarm_active_provider

namespace pn = jibe::ui::panel;

namespace jibe::app::detail {

using maya::overload;

Cmd fork_update(Model& m, msg::ForkMsg fm) {
    return std::visit(overload{
        [&](ForkThread&) -> Cmd {
            if (m.d.current.messages.empty())
                return set_status_toast(m, "nothing to fork yet");
            if (!m.s.is_idle() || m.s.compacting || m.s.thread_loading)
                return set_status_toast(m, "cannot fork while the agent is working");

            // 1. Persist the parent untouched, and 2. write its transcript
            //    to a clean, readable file the fork can READ ON DEMAND. That
            //    is the whole point of forking: the new thread starts EMPTY
            //    and the model pulls earlier context from disk only if it
            //    needs it. The write runs on a worker; the fork is built when
            //    ForkTranscriptWritten comes back.
            return Cmd::batch(save_current_whole(m),
                              cmd::write_fork_transcript(m.d.current));
        },
        [&](ForkTranscriptWritten& e) -> Cmd {
            // The user may have moved on while the transcript was written
            // (switched thread, started a turn, forked twice). Only fork the
            // thread that asked, and only while it is still safe to.
            if (m.d.current.id.value != e.parent_id) return Cmd::none();
            if (m.d.current.messages.empty()) return Cmd::none();
            if (!m.s.is_idle() || m.s.compacting || m.s.thread_loading)
                return Cmd::none();
            const std::string& parent_id = e.parent_id;
            const std::string& transcript = e.path;

            // 3. Build the fork: a FRESH, EMPTY thread with provenance.
            //    No messages carried over.
            Thread fork;
            fork.id = persistence::new_id();
            fork.forked_from = parent_id;
            fork.workspace = m.d.current.workspace.empty() ? m.env.cwd
                                                           : m.d.current.workspace;
            fork.created_at = fork.updated_at = m.wall_now();
            fork.title = m.d.current.title.rfind("Fork: ", 0) == 0
                             ? m.d.current.title
                             : ("Fork: " + (m.d.current.title.empty()
                                                ? std::string{"conversation"}
                                                : m.d.current.title));
            // A fork is named after its parent; auto-titling would swap that
            // for a name made from the fork note. Left off.
            fork.auto_title_ok = false;

            // 4. Seed the fork note: a synthetic Role::User message that
            //    (a) tells the MODEL the prior context exists and how to
            //    reach it, and (b) renders as a visible "\u2443 Forked" card so
            //    the fresh thread isn't a blank screen. It is a USER (not
            //    System) message on purpose: some transports DROP mid-thread
            //    System messages, so a System note could silently
            //    vanish and the model would never learn the transcript
            //    exists. A User message survives every provider path. The
            //    `fork_note`/`fork_transcript` flags give it a quiet card
            //    identity and keep every "newest real user turn" scan
            //    (routing / history / loop-break) from mistaking it
            //    for the user's prompt — see conversation.hpp.
            {
                Message note;
                note.role = Role::User;
                note.fork_note = true;
                if (!transcript.empty()) {
                    note.fork_transcript = transcript;
                    note.text =
                        "This conversation is a fork of an earlier one. Its "
                        "full transcript is saved at:\n  " + transcript +
                        "\nRead it with the `read` tool (or grep it) ONLY if "
                        "you need earlier context — don't read it "
                        "pre-emptively. The fork starts fresh precisely to "
                        "reclaim the context window; pull just the slice you "
                        "need.";
                } else {
                    // Transcript write failed (rare: disk/permissions). Still
                    // seed the card so the thread isn't blank and the model
                    // knows it's a fork, just without a readable pointer.
                    note.text =
                        "This conversation is a fork of an earlier one, "
                        "started fresh to reclaim the context window. The "
                        "prior transcript could not be exported to disk, so "
                        "earlier context isn't retrievable — ask the user if "
                        "you need it.";
                }
                fork.messages.push_back(std::move(note));
            }

            // 5. Switch to the fork — a fresh empty thread, so the render is
            //    trivially cheap (nothing to re-emit). rehydrate_frozen on
            //    an ~empty thread is a no-op; reset_inline paints the clean
            //    composer.
            m.ui.view_cache.clear();
            m.d.current = std::move(fork);
            m.d.saved_fps.clear();
            restore_todo_from_thread(m);
            m.s.reset_usage_for_thread(last_reported_prompt(m.d.current));
            Cmd save_fork = save_current(m);
            m.ui.panel.close<pn::ThreadList>();
            rehydrate_frozen(m);
            m.ui.needs_warmup_render = !m.ui.frozen.empty();

            auto toast = set_status_toast(
                m, "forked \xc2\xb7 fresh context \xc2\xb7 prior transcript readable on demand",
                std::chrono::seconds{5});
            // The fork's first turn hits the network fresh, and the idle TTL
            // has usually evicted the launch-time socket — so warm it, as an
            // effect alongside the save.
            return Cmd::batch(std::move(save_fork),
                              cmd::prewarm_provider(m),
                              std::move(toast), cmd::swap_content_inline(m.d.ui().scrollback));
        },
    }, fm);
}

} // namespace jibe::app::detail
