// headless_run_test: `jibe run`'s agent loop (src/tool/headless.cpp), driven
// through run_one_shot with a scripted stream seam and no network.
//
//   A. tool-only to the turn cap: TurnLimit, and a final tool-free completion
//      is asked for, so the answer is never turn-1 narration.
//   B. prose at the end: Ok, and the text is exactly that prose.
//   C. the wrap-up nudge reaches the model before the cap.
//   D. an authless provider stream (local, native OAuth) runs.
//   E. a silently empty completion is retried.
//   G. a permanent error is attempted once: ProviderError.
//   H. interleaved tool-call deltas are assembled by call id.
//   I. a reply cut off at the output limit is recovered once, not fatal.
//   K. an accepted non-idempotent request is never replayed.
//   N. a self-reported failure is Failed, not Ok.
//   P. every request of one run shares one session key.
//   Q. `question` is never offered (nobody can answer), and --no-network drops net tools.

#include <algorithm>
#include <atomic>
#include <functional>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <unistd.h>   // getpid

#include <nlohmann/json.hpp>

#include "jibe/provider/provider.hpp"
#include "jibe/provider/selection.hpp"
#include "jibe/provider/stream_epilogue.hpp"
#include "jibe/runtime/msg.hpp"
#include "jibe/tool/headless.hpp"
#include "jibe/tool/one_shot.hpp"
#include "agtest_cap.hpp"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace jibe;
using Status = tools::OneShotResult::Status;

namespace {

int g_checks = 0;
int g_fails  = 0;

void check(bool ok, const std::string& what) {
    ++g_checks;
    if (ok) std::printf("ok:   %s\n", what.c_str());
    else  { std::printf("FAIL: %s\n", what.c_str()); ++g_fails; }
}

bool has(const std::string& hay, std::string_view needle) {
    return hay.find(needle) != std::string::npos;
}

// `script(turn, req, sink)` decides what each completion emits.
using Script = std::function<void(int turn, const provider::Request&, const provider::EventSink&)>;

void install_scripted_stream(Script script, bool with_auth = true) {
    auto counter = std::make_shared<std::atomic<int>>(0);
    tools::headless::Config cfg;
    if (with_auth) cfg.auth = auth::ApiKeyHeader{"sk-test-not-real"};
    cfg.model = "test-model";
    cfg.stream = [counter, script](const maya::unlocked&, provider::Request req,
                                   provider::EventSink sink) {
        const int turn = counter->fetch_add(1);
        provider::StreamResult result;
        provider::EventSink recording = [&](Msg m) {
            if (auto* sm = std::get_if<msg::StreamMsg>(&m)) {
                std::visit([&](const auto& e) {
                    using T = std::decay_t<decltype(e)>;
                    if constexpr (std::same_as<T, StreamFinished>) {
                        result.end = provider::StreamEnd::AlreadyTerminated;
                        result.stop = e.stop_reason;
                    } else if constexpr (std::same_as<T, StreamError>) {
                        result.end = provider::StreamEnd::TransportError;
                        result.error = e.message;
                        result.retry_after = e.retry_after;
                        result.http_status = e.http_status;
                        result.non_replayable = e.non_replayable;
                    }
                }, *sm);
            }
            sink(std::move(m));
        };
        script(turn, req, recording);
        return result;
    };
    tools::headless::install(std::move(cfg));
}

void emit_text(const provider::EventSink& sink, const std::string& t) {
    sink(Msg{msg::StreamMsg{StreamTextDelta{t}}});
}
void emit_tool_call(const provider::EventSink& sink, const std::string& id,
                    const std::string& name, const json& jargs) {
    sink(Msg{msg::StreamMsg{StreamToolUseStart{ToolCallId{id}, ToolName{name}}}});
    sink(Msg{msg::StreamMsg{StreamToolUseDelta{ToolCallId{id}, jargs.dump()}}});
    sink(Msg{msg::StreamMsg{StreamToolUseEnd{ToolCallId{id}}}});
}
void emit_finish(const provider::EventSink& sink, StopReason r = StopReason::EndTurn) {
    sink(Msg{msg::StreamMsg{StreamFinished{r}}});
}

// A read of a missing file: harmless, and a different path each turn so the
// loop guard (the same call failing again and again) stays out of the way.
void emit_probe_read(const provider::EventSink& sink, int turn) {
    emit_tool_call(sink, "t" + std::to_string(turn), "read",
                   json{{"path", "no_such_file_" + std::to_string(turn) + ".txt"}});
    emit_finish(sink, StopReason::ToolUse);
}

bool req_has(const provider::Request& req, std::string_view text) {
    for (const auto& m : req.messages)
        if (m.role == Role::User && has(m.text, text)) return true;
    return false;
}

tools::OneShotResult run(std::string prompt, int max_turns = 6, bool no_network = false) {
    tools::OneShotOptions o;
    o.prompt = std::move(prompt);
    o.max_turns = max_turns;
    o.no_network = no_network;
    return tools::run_one_shot(agtest::cap(), o);
}

} // namespace

int main() {
    // An empty working directory: the probe reads resolve against it.
    {
        std::error_code ec;
        const auto dir = fs::temp_directory_path(ec) / ("jibe-headless-test-" + std::to_string(::getpid()));
        fs::create_directories(dir, ec);
        if (!ec) fs::current_path(dir, ec);
    }
    // Not Anthropic: only that provider reads OAuth tokens from disk per request.
    {
        provider::Selection sel;
        sel.kind = provider::Kind::OpenAI;
        provider::select(::jibe::IoAccess::grant(), sel);
    }

    // A. Tool-only to the cap.
    {
        auto final_had_tools = std::make_shared<std::atomic<int>>(-1);
        install_scripted_stream([final_had_tools](int turn, const provider::Request& req,
                                                  const provider::EventSink& sink) {
            if (req_has(req, "budget is used up")) {
                final_had_tools->store(static_cast<int>(req.tools.size()));
                emit_text(sink, "FINAL: nothing found");
                emit_finish(sink);
                return;
            }
            if (turn == 0) emit_text(sink, "I'll start by mapping the codebase.");
            emit_probe_read(sink, turn);
        });
        const auto out = run("explore everything", 4);
        check(out.status == Status::TurnLimit, "A: tool-only to the cap ends as TurnLimit");
        check(final_had_tools->load() == 0, "A: the forced final completion carries no tools");
        check(!has(out.text, "I'll start by mapping"), "A: turn-1 narration is not the answer");
    }

    // B. Prose at the end.
    {
        install_scripted_stream([](int turn, const provider::Request&, const provider::EventSink& sink) {
            if (turn < 2) { emit_probe_read(sink, turn); return; }
            emit_text(sink, "The answer is 42.");
            emit_finish(sink);
        });
        const auto out = run("find the answer");
        check(out.ok(), "B: a final prose answer is Ok");
        check(out.text == "The answer is 42.", "B: the answer is exactly the last prose");
        check(out.turns == 3 && out.tool_calls == 2, "B: turns and tool calls are counted");
    }

    // C. The wrap-up nudge arrives before the cap.
    {
        auto saw_nudge = std::make_shared<std::atomic<bool>>(false);
        install_scripted_stream([saw_nudge](int turn, const provider::Request& req,
                                            const provider::EventSink& sink) {
            if (req_has(req, "almost out of turn budget")) saw_nudge->store(true);
            emit_probe_read(sink, turn);
        });
        (void)run("keep exploring", 4);
        check(saw_nudge->load(), "C: a wrap-up nudge is delivered before the turn cap");
    }

    // D. Authless provider streams run.
    {
        install_scripted_stream([](int, const provider::Request& req, const provider::EventSink& sink) {
            check(auth::is_empty(req.auth), "D: an authless provider gets an empty header");
            emit_text(sink, "AUTHLESS_OK");
            emit_finish(sink);
        }, /*with_auth=*/false);
        const auto out = run("answer");
        check(out.ok() && out.text == "AUTHLESS_OK", "D: the run completes without request auth");
    }

    // E. An empty completion is retried.
    {
        install_scripted_stream([](int turn, const provider::Request&, const provider::EventSink& sink) {
            if (turn > 0) emit_text(sink, "RECOVERED");
            emit_finish(sink);
        });
        const auto out = run("recover from a dropped response");
        check(out.ok() && out.text == "RECOVERED", "E: a silently empty completion is retried");
    }

    // G. A permanent error is attempted once.
    {
        auto calls = std::make_shared<std::atomic<int>>(0);
        install_scripted_stream([calls](int, const provider::Request&, const provider::EventSink& sink) {
            calls->fetch_add(1);
            StreamError e{.message = "invalid request payload"};
            e.http_status = 400;
            sink(Msg{msg::StreamMsg{std::move(e)}});
        });
        const auto out = run("bad request");
        check(out.status == Status::ProviderError, "G: a permanent error ends as ProviderError");
        check(calls->load() == 1, "G: a permanent error is attempted exactly once");
    }

    // H. Interleaved tool-call deltas are assembled by id.
    {
        auto assembled = std::make_shared<std::atomic<bool>>(false);
        install_scripted_stream([assembled](int turn, const provider::Request& req,
                                            const provider::EventSink& sink) {
            if (turn == 0) {
                auto ev = [&](auto e) { sink(Msg{msg::StreamMsg{std::move(e)}}); };
                ev(StreamToolUseStart{ToolCallId{"a"}, ToolName{"read"}});
                ev(StreamToolUseStart{ToolCallId{"b"}, ToolName{"read"}});
                ev(StreamToolUseDelta{ToolCallId{"a"}, "{\"path\":\"alpha"});
                ev(StreamToolUseDelta{ToolCallId{"b"}, "{\"path\":\"beta"});
                ev(StreamToolUseDelta{ToolCallId{"a"}, ".txt\"}"});
                ev(StreamToolUseEnd{ToolCallId{"a"}});
                ev(StreamToolUseDelta{ToolCallId{"b"}, ".txt\"}"});
                ev(StreamToolUseEnd{ToolCallId{"b"}});
                emit_finish(sink, StopReason::ToolUse);
                return;
            }
            for (const auto& m : req.messages)
                if (m.role == Role::Assistant && m.tool_calls.size() == 2)
                    assembled->store(m.tool_calls[0].args.value("path", "") == "alpha.txt"
                                     && m.tool_calls[1].args.value("path", "") == "beta.txt");
            emit_text(sink, "done");
            emit_finish(sink);
        });
        (void)run("two reads at once");
        check(assembled->load(), "H: each call keeps its own argument stream");
    }

    // I. A reply cut off at the output limit is recovered.
    {
        auto told = std::make_shared<std::atomic<bool>>(false);
        install_scripted_stream([told](int turn, const provider::Request& req,
                                       const provider::EventSink& sink) {
            if (turn == 0) {
                emit_text(sink, "a very long reply that never ends");
                emit_finish(sink, StopReason::MaxTokens);
                return;
            }
            if (req_has(req, "cut off at the output limit")) told->store(true);
            emit_text(sink, "short answer");
            emit_finish(sink);
        });
        const auto out = run("write a lot");
        check(told->load(), "I: the model is told its reply was cut off");
        check(out.ok() && out.text == "short answer", "I: the run recovers and answers");
    }

    // K. A non-idempotent request is never replayed.
    {
        auto calls = std::make_shared<std::atomic<int>>(0);
        install_scripted_stream([calls](int, const provider::Request&, const provider::EventSink& sink) {
            calls->fetch_add(1);
            sink(Msg{msg::StreamMsg{StreamError{.message = "connection reset", .non_replayable = true}}});
        });
        const auto out = run("once only");
        check(!out.ok() && calls->load() == 1, "K: an accepted request is not replayed");
    }

    // N. A self-reported failure is Failed.
    {
        install_scripted_stream([](int, const provider::Request&, const provider::EventSink& sink) {
            emit_text(sink, "**Task NOT completed**: the file does not exist.");
            emit_finish(sink);
        });
        const auto out = run("do the impossible");
        check(out.status == Status::Failed, "N: a self-reported failure is not Ok");
        check(has(out.text, "NOT completed"), "N: the model's own words are still on stdout");
    }

    // P. One session key for the whole run.
    {
        auto keys = std::make_shared<std::vector<std::string>>();
        install_scripted_stream([keys](int turn, const provider::Request& req,
                                       const provider::EventSink& sink) {
            keys->push_back(req.session_key);
            if (turn < 2) { emit_probe_read(sink, turn); return; }
            emit_text(sink, "ok");
            emit_finish(sink);
        });
        (void)run("three turns");
        bool same = keys->size() == 3 && !(*keys)[0].empty();
        for (const auto& k : *keys) same = same && k == (*keys)[0];
        check(same, "P: every request of one run shares one session key");
    }

    // Q. The tool list: no question, and no net tools with --no-network.
    {
        auto seen = std::make_shared<std::vector<std::string>>();
        install_scripted_stream([seen](int, const provider::Request& req, const provider::EventSink& sink) {
            seen->clear();
            for (const auto& t : req.tools) seen->push_back(t.name);
            emit_text(sink, "ok");
            emit_finish(sink);
        });
        (void)run("tools?", 6, /*no_network=*/true);
        const auto listed = [&](std::string_view n) {
            return std::find(seen->begin(), seen->end(), n) != seen->end();
        };
        check(listed("read") && listed("shell"), "Q: the working tools are offered");
        check(!listed("question"), "Q: question is never offered to a headless run");
        check(!listed("web_fetch"), "Q: --no-network drops the net tools");
    }

    std::printf("\n%d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
