// proactive_deferred_test — the DEFERRED same-turn grounding reducer path.
//
// The proactive pre-turn RAG "retrieve-then-launch" design: when the
// synchronous hedge in submit_message misses (a large/slow corpus whose
// dense query-embed round-trip can't clear the small budget), submit_message
// leaves the phase in Streaming{ctx} (so the status-bar spinner is live — the
// UI never feels hung) and HOLDS the stream launch behind an isolated
// retrieval task. When that lands it dispatches ProactiveContextReady, whose
// reducer arm (stream.cpp) must:
//
//   1. inject the <retrieved-context> block into THIS turn, right before the
//      trailing empty assistant placeholder (wire order:
//      User(question) → User(context) → Assistant(reply)),
//   2. NOT freeze the live placeholder (only the inserted context msg),
//   3. clear the "retrieving context…" status,
//   4. return a non-none Cmd (the held-back launch_stream), and
//   5. DROP a stale arrival if the user cancelled to Idle meanwhile.
//
// This drives the REAL stream_update reducer with stub deps (no provider I/O;
// the returned launch Cmd is inspected, never executed).

#include <optional>
#include <string>
#include <vector>

#include "agtest.hpp"

#include "xibe/domain/retrieved_context.hpp"
#include "xibe/runtime/app/deps.hpp"
#include "xibe/runtime/app/update/internal.hpp"
#include "xibe/runtime/model.hpp"
#include "xibe/runtime/msg.hpp"

using xibe::Model;
using xibe::Message;
using xibe::Role;
using xibe::ThreadId;
using xibe::ModelId;
namespace phase = xibe::phase;
namespace msg   = xibe::msg;
namespace store = xibe::store;
namespace provider = xibe::provider;

static int g_checks = 0;

// A Model shaped exactly as submit_message leaves it on a hedge MISS: the
// user turn + trailing empty assistant placeholder, phase Streaming, and the
// "retrieving context…" status sticky.
static Model make_deferred_model() {
    Model m;
    m.d.current.id = ThreadId{"deferred"};
    m.d.model_id   = ModelId{"claude-opus-4-5"};

    Message user;
    user.role = Role::User;
    user.text = "how does the retry backoff work in the http client";
    m.d.current.messages.push_back(std::move(user));

    Message placeholder;   // the live assistant tail submit_message pushes
    placeholder.role = Role::Assistant;
    m.d.current.messages.push_back(std::move(placeholder));

    phase::Active ctx;
    ctx.awaiting_retrieval = m.s.retrieval_seq = 7;
    m.s.phase        = phase::Streaming{std::move(ctx)};
    m.s.status       = "retrieving context\xE2\x80\xA6";
    m.s.status_until = {};
    return m;
}

TEST_CASE("proactive deferred") {
    // Stub deps — launch_stream (built inside the handler) reads deps() and
    // walks the tool registry; it must not touch the network. The returned
    // Cmd is inspected, never run.
    xibe::app::install_deps(xibe::app::Deps{
        .stream        = [](const maya::unlocked&, provider::Request, provider::EventSink) {},
        .save_thread   = [](const xibe::Thread&) {},
        .delete_thread = [](const xibe::ThreadId&) {},
        .load_threads  = [] { return std::vector<xibe::Thread>{}; },
        .load_thread   = [](const ThreadId&) { return std::optional<xibe::Thread>{}; },
        .load_settings = [] { return store::Settings{}; },
        .save_settings = [](const store::Settings&) {},
        .new_thread_id = [] { return ThreadId{"stub"}; },
        .title_from    = [](std::string_view) { return std::string{}; },
        .auth          = {},
    });

    const std::string block =
        "<retrieved-context>\n[docs:http/retry.md:12]\nexponential backoff "
        "with full jitter, capped at 30s\n</retrieved-context>";

    // ── 1. Happy path: a real block injects same-turn + launches ────────
    {
        Model m = make_deferred_model();
        const std::size_t before = m.d.current.messages.size();

        auto [m2, cmd] = ::xibe::app::detail::step(xibe::app::detail::stream_update, std::move(m), msg::StreamMsg{xibe::ProactiveContextReady{block, 0.82, 7}});

        auto& msgs = m2.d.current.messages;
        check(msgs.size() == before + 1,
              "deferred: block inserted as one new message");

        // Order must be User(question) → User(context) → Assistant(placeholder)
        check(msgs.size() >= 3, "deferred: at least 3 messages");
        const auto& ctx = msgs[msgs.size() - 2];
        const auto& tail = msgs.back();
        check(ctx.role == Role::User && ctx.is_proactive_context(),
              "deferred: context msg is a proactive User message");
        check(ctx.text.find("retrieved-context") != std::string::npos,
              "deferred: context msg carries the retrieved block");
        check(ctx.proactive && ctx.proactive->confidence
           && *ctx.proactive->confidence > 0.81
           && *ctx.proactive->confidence < 0.83,
              "deferred: retrieval confidence threaded onto the message");
        check(tail.role == Role::Assistant && tail.text.empty(),
              "deferred: trailing placeholder preserved (live tail)");

        // The live placeholder must NOT be frozen (its stream reveal would be
        // sealed). frozen_through counts the frozen prefix; it must stop
        // before the placeholder.
        check(m2.ui.frozen_through < msgs.size(),
              "deferred: placeholder left unfrozen");
        check(m2.ui.frozen_through == msgs.size() - 1,
              "deferred: frozen prefix covers the inserted context msg");

        // Status cleared; a launch Cmd was issued.
        check(m2.s.status.empty(),
              "deferred: 'retrieving context…' status cleared");
        check(!cmd.is_none(),
              "deferred: a stream-launch Cmd is returned");
        // Phase still active (launch_stream needs the live ctx).
        check(!m2.s.is_idle(), "deferred: phase stays active for launch");
    }

    // ── 2. Empty block (retrieval cleared no confidence bar) still ──────
    //    launches the turn — just with no context injected.
    {
        Model m = make_deferred_model();
        const std::size_t before = m.d.current.messages.size();

        auto [m2, cmd] = ::xibe::app::detail::step(xibe::app::detail::stream_update, std::move(m), msg::StreamMsg{xibe::ProactiveContextReady{std::string{}, -1.0, 7}});

        check(m2.d.current.messages.size() == before,
              "deferred(empty): no message injected");
        check(m2.s.status.empty(),
              "deferred(empty): status cleared");
        check(!cmd.is_none(),
              "deferred(empty): stream still launches (no grounding, no hang)");
    }

    // ── 3. Stale arrival after cancel: user hit Esc → Idle while the ────
    //    retrieval was in flight. The block must be DROPPED, no launch.
    {
        Model m = make_deferred_model();
        m.s.phase = phase::Idle{};   // user cancelled
        const std::size_t before = m.d.current.messages.size();

        auto [m2, cmd] = ::xibe::app::detail::step(xibe::app::detail::stream_update, std::move(m), msg::StreamMsg{xibe::ProactiveContextReady{block, 0.5, 7}});

        check(m2.d.current.messages.size() == before,
              "deferred(stale): no injection after cancel-to-Idle");
        check(cmd.is_none(),
              "deferred(stale): no stream launched after cancel");
        check(m2.s.is_idle(),
              "deferred(stale): phase stays Idle");
    }

    // ── 4. Stale arrival into a NEWER turn: Esc, then a new submit, then the
    //    first retrieval lands. It must not ground or launch the new turn.
    {
        Model m = make_deferred_model();
        auto* c = xibe::active_ctx(m.s.phase);
        c->awaiting_retrieval = m.s.retrieval_seq = 8;   // the newer turn
        const std::size_t before = m.d.current.messages.size();

        auto [m2, cmd] = ::xibe::app::detail::step(xibe::app::detail::stream_update, std::move(m), msg::StreamMsg{xibe::ProactiveContextReady{block, 0.9, 7}});

        check(m2.d.current.messages.size() == before,
              "deferred(old id): no injection into the newer turn");
        check(cmd.is_none(),
              "deferred(old id): no second launch");
        check(xibe::active_ctx(m2.s.phase)->awaiting_retrieval == 8,
              "deferred(old id): newer turn still waits for its own result");
    }

    // ── 5. A duplicate delivery launches once.
    {
        Model m = make_deferred_model();
        auto [m2, cmd] = ::xibe::app::detail::step(xibe::app::detail::stream_update, std::move(m), msg::StreamMsg{xibe::ProactiveContextReady{std::string{}, -1.0, 7}});
        check(!cmd.is_none(), "deferred(dup): first delivery launches");
        auto [m3, cmd2] = ::xibe::app::detail::step(xibe::app::detail::stream_update, std::move(m2), msg::StreamMsg{xibe::ProactiveContextReady{std::string{}, -1.0, 7}});
        check(cmd2.is_none(), "deferred(dup): second delivery is dropped");
    }
}

// The wording half of the proactive gate: questions pass, tasks for the tools
// and short messages do not (their words often occur in the docs anyway).
TEST_CASE("proactive gate: wording") {
    using xibe::app::detail::wants_proactive_retrieval;
    for (const char* q : {"how do I pick a prefill profile",
                          "where are embeddings cached outside the index lock",
                          "what does XIBE_RAG_PROACTIVE_BYTES do",
                          "why does the sandbox block my proxy"})
        check(wants_proactive_retrieval(q), std::string{"asks: "} + q);
    for (const char* q : {"list the files inside ./", "show me the git log",
                          "now find me any docs page whose lines start with links",
                          "fix the failing test", "search the repo for TODO comments",
                          "please fix the failing test", "can you list the files here",
                          "ok so just revert that change", "fix the na\xC3\xAFve bug now",
                          "hi", ""})
        check(!wants_proactive_retrieval(q), std::string{"skips: "} + q);
    // A question whose script has no spaces is still words.
    check(wants_proactive_retrieval("\xE5\xA6\x82\xE4\xBD\x95\xE9\x85\x8D\xE7\xBD\xAE"),
          "asks: a CJK question counts its ideographs");
    check(wants_proactive_retrieval("can I pick a prefill profile per thread"),
          "asks: 'can I' is a question, not a task");
}

// The proactive dedup reads the thread: only blocks still on its wire count,
// so a compaction lets a summarised passage come back and a new thread is clean.
TEST_CASE("proactive dedup: seen keys come from the thread's wire") {
    namespace rc = xibe::retrieved_context;
    using xibe::app::detail::proactive_seen_keys;
    const std::vector<rc::Passage> ps{{rc::Source::docs, "a.md", 3, "alpha\n"},
                                      {rc::Source::skill, "b", 0, "beta\n"}};
    xibe::Thread t;
    xibe::Message q; q.role = xibe::Role::User; q.text = "why alpha";
    xibe::Message ctx; ctx.role = xibe::Role::User;
    ctx.proactive = xibe::Message::ProactiveContext{.confidence = 0.9, .expanded = false};
    ctx.text = rc::render(ps);
    t.messages = {q, ctx};
    const auto seen = proactive_seen_keys(t);
    check(seen.size() == 2 && seen.contains("docs:a.md:3") && seen.contains("skill:b:0"),
          "dedup: both passages of the block on the wire are seen");
    check(proactive_seen_keys(xibe::Thread{}).empty(), "dedup: a new thread starts clean");
    xibe::Thread::CompactionRecord rec;
    rec.up_to_index = 2;
    rec.summary = "summary";
    t.compactions.push_back(rec);
    t.messages.push_back(q);
    check(proactive_seen_keys(t).empty(), "dedup: a compacted block is off the wire again");
}
