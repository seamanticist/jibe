// headless.cpp: `jibe run`, one prompt through the agent loop with no UI, and the
// --events jsonl stream a harness reads on stderr.

#include "jibe/tool/headless.hpp"
#include "jibe/tool/one_shot.hpp"

#include "jibe/runtime/app/update/stream_args.hpp"  // canonify_tool_args (`cmd` -> `command`)
#include "jibe/runtime/app/wire_audit.hpp"
#include "jibe/tool/hooks.hpp"
#include "jibe/tool/file/seen.hpp"           // forget_seen_of_run
#include "jibe/tool/shell/tool.hpp"          // stop_jobs_of
#include "jibe/tool/registry.hpp"
#include "jibe/tool/skills.hpp"
#include "jibe/tool/spec.hpp"
#include "jibe/tool/tool.hpp"
#include "jibe/tool/util/call_leak.hpp"
#include "jibe/tool/util/fs_helpers.hpp"
#include "jibe/tool/util/partial_json.hpp"
#include "jibe/tool/wire.hpp"

#include "jibe/io/persistence.hpp"
#include "jibe/prefill/policy.hpp"
#include "jibe/provider/anthropic/provider.hpp"
#include "jibe/provider/credentials.hpp"
#include "jibe/provider/error_class.hpp"
#include "jibe/provider/parallel_fanout.hpp"
#include "jibe/provider/provider.hpp"
#include "jibe/provider/selection.hpp"
#include "jibe/provider/wire.hpp"

#include "jibe/util/dbglog.hpp"
#include "jibe/util/logx.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

namespace jibe::tools {

namespace {

using json = nlohmann::json;

// --events jsonl: one JSON object per line on stderr (stdout keeps the answer), e.g.
//   {"ev":"tool","seq":3,"tool":"read","ms":12,"ok":true,"args_sha":"a3f1c09d"}
// Arguments are hashed, not printed: a repeat detector needs identity, not paths or commands.
[[nodiscard]] bool events_on() {
    static const bool on = [] {
        if (const char* e = std::getenv("JIBE_EVENTS"); e && std::string_view{e} == "jsonl")
            return true;
        const char* v = std::getenv("JIBE_TRACE_TOOLS");   // older spelling
        return v && v[0] && v[0] != '0' && v[0] != 'f' && v[0] != 'F' && v[0] != 'n' && v[0] != 'N';
    }();
    return on;
}

// FNV-1a over the argument JSON: stable across runs, not reversible.
[[nodiscard]] std::string args_digest(std::string_view args) {
    std::uint32_t h = 2166136261u;
    for (unsigned char c : args) { h ^= c; h *= 16777619u; }
    char buf[9];
    std::snprintf(buf, sizeof(buf), "%08x", h);
    return std::string{buf};
}

// A diagnostic stream must never take down the run it describes.
void emit_event(json j) noexcept {
    if (!events_on()) return;
    try {
        static std::atomic<unsigned long long> seq{0};
        j["seq"] = seq.fetch_add(1, std::memory_order_relaxed);
        const std::string line = j.dump(-1, ' ', false, json::error_handler_t::replace);
        std::fprintf(stderr, "%s\n", line.c_str());
    } catch (...) {}   // totality-exception: out of memory formatting a diagnostic line
}

void emit_tool_event(std::string_view tool, long long ms, bool ok,
                     std::string_view err, std::string_view args) noexcept {
    if (!events_on()) return;
    try {
        json j{{"ev", "tool"}, {"tool", tool}, {"ms", ms}, {"ok", ok}, {"args_sha", args_digest(args)}};
        if (!ok && !err.empty()) j["err"] = err;
        emit_event(std::move(j));
    } catch (...) {}   // totality-exception: as above
}

// Reasoning and answer text as it streams, one event per paragraph or ~2 KiB.
class TextEvents {
public:
    explicit TextEvents(bool on, int turn) : on_(on), turn_(turn) {}
    TextEvents(const TextEvents&) = delete;
    TextEvents& operator=(const TextEvents&) = delete;
    ~TextEvents() { flush(); }
    void reasoning(std::string_view s) { add(Kind::Reasoning, s); }
    void text(std::string_view s)      { add(Kind::Text, s); }
    void flush() noexcept {
        if (!on_ || buf_.empty()) return;
        try {
            emit_event({{"ev", kind_ == Kind::Reasoning ? "reasoning" : "text"},
                        {"turn", turn_}, {"text", buf_}});
        } catch (...) {}   // totality-exception: as above
        buf_.clear();
    }
private:
    enum class Kind { Reasoning, Text };
    void add(Kind k, std::string_view s) {
        if (!on_ || s.empty()) return;
        if (k != kind_) { flush(); kind_ = k; }
        buf_ += s;
        if (buf_.size() >= 2048 || buf_.find('\n') != std::string::npos) flush();
    }
    bool on_;
    int turn_;
    Kind kind_ = Kind::Text;
    std::string buf_;
};

// What one run did, and the options that shape it.
struct RunStats {
    std::string model;          // wire id of the last request
    int  max_turns = 0;         // --max-turns; 0 = headless::kMaxTurns
    std::optional<std::chrono::steady_clock::time_point> deadline;   // --timeout
    bool no_network = false;    // drop net tools, refuse them if called
    std::optional<Effort> effort;
    bool events = false;
    std::vector<Message> history;   // --resume: earlier conversation
    Thread final_thread;
    int  turns = 0;
    int  tool_calls = 0;
    int  tool_errors = 0;
    long long input_tokens = 0;
    long long output_tokens = 0;
    long long last_input_tokens = 0;
    long long context_window = 0;
    bool context_full = false;
    bool cancelled = false;
    bool deadline_hit = false;
    bool budget_exhausted = false;
    bool doomed = false;
    // 1 = the same call kept failing, 2 = kept repeating a call that works,
    // 3 = commands could not start in this environment. 0 = not doomed.
    int  doom_kind = 0;
    std::string doom_detail;
    bool clean_finish = false;  // the run ended on a final prose answer
    std::string last_error;     // provider/stream error, if the run ended on one
    std::string answer;         // the model's final text
};

// Whether the run may use a tool: for the list the model sees and again when it calls one.
// `question` has nobody to answer it here.
bool tool_allowed(const ToolDef& t, const RunStats& st) {
    if (t.name.value == "question") return false;
    if (st.no_network) {
        EffectSet eff = t.effects;
        if (const auto* sp = spec::lookup(t.name.value)) eff = sp->effects;
        if (eff.has(Effect::Net)) return false;
    }
    return true;
}

// Did the model's own answer say it failed? Conservative: only unambiguous
// verdicts near the start, so narration of a fixed failure doesn't trip it.
[[nodiscard]] bool self_reported_failure(const std::string& report) {
    constexpr std::size_t kVerdictWindow = 400;
    std::string flat;
    for (char c : std::string_view{report}.substr(0, std::min(report.size(), kVerdictWindow)))
        if (c != '*' && c != '_' && c != '`')
            flat.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    static constexpr std::string_view kVerdicts[] = {
        "task not completed", "task was not completed", "not completed", "task incomplete",
        "i was unable to complete", "unable to complete the task", "i could not complete",
        "could not complete the task", "no files were created or modified", "made zero edits",
        "zero edits", "i made no changes", "no changes were made", "i did not make any changes",
    };
    for (auto v : kVerdicts)
        if (flat.find(v) != std::string::npos) return true;
    return false;
}

// One completion: build the request, stream it, settle the assistant message
// into `thread`. `no_tools` sends none, for the forced final answer.
provider::StreamResult run_one_completion(Thread& thread, const headless::Config& cfg,
                                          const CallContext& ctx, RunStats& st,
                                          bool& cutoff_window_full, bool no_tools) {
    provider::Request req;
    // A picker-only `[1m]` marker would send an entitlement-gated beta header.
    req.model = jibe::wire_model_id(cfg.model);
    if (st.effort) {
        const auto caps = resolved_caps(req.model);
        req.effort = std::string(effort_wire_for(*st.effort, caps));
        req.show_reasoning = !req.effort.empty();
        req.no_reasoning   = *st.effort == Effort::None;
        req.reasoning_off  = caps.reasoning_off;
    }
    // --events wants reasoning a model produces without --effort (deepseek-r1);
    // on Anthropic reasoning exists only with effort on.
    if (st.events && provider::active().kind != provider::Kind::Anthropic)
        req.show_reasoning = true;
    // 0 is not "unknown" downstream: Ollama reads it as its tiny default num_ctx.
    req.context_window = jibe::catalog_context_window_for(req.model);

    // Live credential, as the main turn does; the installed one is the fallback
    // for transports that own their tokens (resolve returns empty there).
    {
        const auto sel = provider::active();
        const std::string pid = sel.kind == provider::Kind::OpenAI
            ? sel.openai_endpoint.label : std::string{provider::default_provider_id()};
        auth::AuthHeader live = provider::credentials::resolve(IoAccess::grant(), pid);
        const bool live_real = !auth::bearer_token(live).empty()
            || std::holds_alternative<auth::BearerHeader>(live);
        auth::AuthHeader use = live_real ? std::move(live) : cfg.auth;
        req.auth = sel.kind == provider::Kind::Anthropic
            ? auth::fresh_auth_header(IoAccess::grant(), ctx.capability(), use)
            : std::move(use);
    }
    // A big `write` streams as tool-call JSON: keep room for it, capped at 32k.
    req.max_tokens = std::clamp(jibe::max_output_tokens_for(req.model), 8192, 32768);
    // A small served window (vLLM 4096) 400s a request whose max_tokens alone fills it.
    if (req.context_window > 0)
        req.max_tokens = std::min(req.max_tokens, std::max(256, req.context_window / 4));
    req.messages = thread.messages;
    {
        const auto audit = app::cmd::audit_wire(req.messages);
        AGT_LOG(Model, Debug, "wire.shape",
                "loop=headless messages={} tool_calls={} tool_results={} images={} last_role={} defects={}",
                audit.message_count, audit.tool_call_count, audit.tool_result_count,
                audit.image_part_count, audit.last_role == Role::User ? "user" : "assistant",
                audit.defects.size());
        for (const auto& d : audit.defects)
            AGT_LOG(Model, Warn, "wire.defect", "loop=headless kind={} message_index={} detail={}",
                    app::cmd::describe(d.kind), d.message_index, d.detail.empty() ? "-" : d.detail);
    }
    req.cancel = std::make_shared<http::CancelToken>();
    // One cache lane and gateway affinity for the whole run.
    req.session_key  = "run:" + ctx.conversation;
    req.affinity_key = ctx.conversation;

    const Catalog cat = wire_tools();
    const auto pool = wire::pool_of(*cat, [&](const ToolDef& t) { return tool_allowed(t, st); });
    if (!no_tools) req.tools = wire::to_specs(pool);
    // The prompt names only what the request carries; the final answer carries nothing.
    req.system_prompt = prefill::system_prompt_for(IoAccess::grant(), provider::active(),
                                                   no_tools ? prefill::Reach{} : wire::reach_of(pool));

    Message asst;
    asst.role = Role::Assistant;
    asst.served_model = ModelId{req.model};
    StopReason stop = StopReason::Unspecified;
    // Usage can arrive more than once per request, each cumulative: keep the biggest.
    long long req_in = 0, req_out = 0, req_cached = 0;
    const std::string req_model = req.model;
    const auto req_started = std::chrono::steady_clock::now();
    st.model = req.model;
    std::unordered_map<std::string, std::string> tool_json;
    // An error streamed inside a 200 instead of a finish_reason; folded into the result below.
    std::string stream_error;

    auto find_tool = [&](const ToolCallId& id) -> ToolUse* {
        auto it = std::find_if(asst.tool_calls.begin(), asst.tool_calls.end(),
                               [&](const ToolUse& tc) { return tc.id == id; });
        return it == asst.tool_calls.end() ? nullptr : &*it;
    };

    TextEvents text_events(st.events, st.turns + 1);
    auto sink = [&](Msg m) {
        auto* sm = std::get_if<msg::StreamMsg>(&m);
        if (!sm) return;
        std::visit([&](auto&& e) {
            using T = std::decay_t<decltype(e)>;
            if constexpr (std::same_as<T, StreamTextDelta>) {
                asst.text += e.text;
                text_events.text(e.text);
            } else if constexpr (std::same_as<T, StreamThinkingDelta>) {
                text_events.reasoning(e.text);
            } else if constexpr (std::same_as<T, StreamToolUseStart>) {
                ToolUse tc;
                tc.id   = e.id;
                tc.name = e.name;
                // Absent arguments are an empty object; only a failed parse leaves null.
                tc.args   = json::object();
                tc.status = ToolUse::Pending{std::chrono::steady_clock::now()};
                asst.tool_calls.push_back(std::move(tc));
                tool_json[e.id.value].clear();
            } else if constexpr (std::same_as<T, StreamToolUseDelta>) {
                tool_json[e.id.value] += e.partial_json;
            } else if constexpr (std::same_as<T, StreamToolUseSnapshot>) {
                tool_json[e.id.value] = e.json;   // whole args each time
            } else if constexpr (std::same_as<T, StreamObservedToolResult>) {
                // An external agent already ran this call: settle it so it isn't run twice.
                if (ToolUse* tc = find_tool(e.id)) {
                    const auto now = std::chrono::steady_clock::now();
                    std::string out = std::move(e.output);
                    if (out.empty())
                        out = e.failed ? "External agent tool failed." : "Executed by external agent.";
                    if (e.failed) tc->settle_failed(now, std::move(out));
                    else          tc->settle_done(now, std::move(out));
                }
            } else if constexpr (std::same_as<T, StreamToolUseEnd>) {
                ToolUse* tc = find_tool(e.id);
                auto json_it = tool_json.find(e.id.value);
                const std::string partial = json_it == tool_json.end() ? std::string{} : json_it->second;
                const bool blank = partial.find_first_not_of(" \t\r\n") == std::string::npos;
                if (tc && !blank) {
                    try {
                        tc->args = json::parse(partial);
                    } catch (...) {   // totality-exception: nlohmann parse of model output
                        // Close a truncated object, never when the cut landed inside a
                        // string: that would run a tool with a half-written body.
                        tc->args = nullptr;
                        tc->args_streaming = partial;
                        if (!util::ended_inside_string(partial)) {
                            try {
                                tc->args = json::parse(util::close_partial_json(partial));
                                tc->args_streaming.clear();
                                ::jibe::util::dbglog("headless.tool_args.repaired", partial);
                            } catch (...) {   // totality-exception: as above
                                ::jibe::util::dbglog("headless.tool_args.parse", partial);
                            }
                        } else {
                            ::jibe::util::dbglog("headless.tool_args.mid_string", partial);
                        }
                    }
                    if (tc) (void)::jibe::app::detail::canonify_tool_args(tc->name.value, tc->args);
                }
                tool_json.erase(e.id.value);
            } else if constexpr (std::same_as<T, StreamFinished>) {
                stop = e.stop_reason;
            } else if constexpr (std::same_as<T, StreamUsage>) {
                const long long in = static_cast<long long>(e.input_tokens)
                    + e.cache_read_input_tokens + e.cache_creation_input_tokens;
                req_in  = std::max(req_in, in);
                req_out = std::max(req_out, static_cast<long long>(e.output_tokens));
                req_cached = std::max(req_cached, static_cast<long long>(e.cache_read_input_tokens));
            } else if constexpr (std::same_as<T, StreamError>) {
                if (stream_error.empty()) stream_error = e.message;   // first error wins
            }
        }, *sm);
    };

    // Each cancel source trips the stream the instant it fires.
    provider::StreamResult result;
    auto cancel = req.cancel;
    using StopCb = std::stop_callback<std::function<void()>>;
    std::vector<std::unique_ptr<StopCb>> stop_cbs;
    const auto trip = std::function<void()>{[cancel] { cancel->cancel(); }};
    for (const auto& t : ctx.cancel)
        stop_cbs.push_back(std::make_unique<StopCb>(t, trip));
    if (ctx.cancelled()) cancel->cancel();
    // Splits leaked parallel calls even when the seam bypasses dispatch.
    provider::ParallelFanout fan{sink};
    const auto fan_sink = fan.sink();
    if (cfg.stream) {
        result = cfg.stream(ctx.capability(), std::move(req), fan_sink);
    } else {
        provider::anthropic::AnthropicProvider p;
        result = p.stream(ctx.capability(), std::move(req), fan_sink);
    }
    fan.finish();
    // The callbacks capture `cancel`: deregister before a late stop can trip it.
    stop_cbs.clear();
    text_events.flush();
    if (st.events)
        emit_event({{"ev", "usage"}, {"turn", st.turns + 1}, {"model", req_model},
                    {"in", req_in}, {"cached", req_cached}, {"out", req_out},
                    {"ms", std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - req_started).count()}});
    st.input_tokens  += req_in;
    st.output_tokens += req_out;
    if (req_in > 0) st.last_input_tokens = req_in;
    st.context_window = req.context_window;

    if (result.ok() && !stream_error.empty())
        result = provider::StreamResult::failed(stream_error);
    // An empty close is a transient failure; a cut-off turn is not a final answer.
    if (result.ok() && asst.text.empty() && asst.tool_calls.empty())
        result = provider::StreamResult::failed("provider returned an empty completion");
    if (result.ok() && (result.stop == StopReason::MaxTokens || stop == StopReason::MaxTokens)) {
        // Either the reply hit max_tokens, or prompt + reply filled the window
        // (llama.cpp reports both as "length").
        const long long used = req_in + req_out;
        const bool window_full = req.context_window > 0 && req_out < req.max_tokens
            && used >= static_cast<long long>(req.context_window) * 95 / 100;
        if (window_full) st.context_full = true;
        result = provider::StreamResult::failed(
            window_full
                ? "context window full: " + std::to_string(used) + " of "
                      + std::to_string(req.context_window) + " tokens used, reply cut off"
                : "reply cut off at the " + std::to_string(req.max_tokens) + "-token output limit");
        result.stop = StopReason::MaxTokens;
        cutoff_window_full = window_full;
    }

    thread.messages.push_back(std::move(asst));
    return result;
}

// The agent loop. Returns whether the run failed; `st` carries what happened.
bool run_loop(const CallContext& ctx, const std::string& prompt, RunStats& st) {
    const auto cfg = headless::current();
    Thread thread;
    thread.messages = st.history;
    {
        Message user;
        user.role = Role::User;
        user.text = prompt;
        thread.messages.push_back(std::move(user));
    }

    bool is_error = false;
    int turns = 0;
    std::string last_error;
    // Transient stream failures are retried with backoff; any success resets the count.
    constexpr int kMaxStreamRetries = 3;
    int stream_failures = 0;
    int cutoffs = 0;   // consecutive output-limit cut-offs (recovered, max 2)
    bool cutoff_window_full = false;
    bool deadline_hit = false;
    // The same call failing (nudge at 3, stop at 4), or succeeding with identical
    // args (nudge at 3, stop at 6), is a loop, not a strategy.
    std::unordered_map<std::string, int> failed_calls;
    std::unordered_map<std::string, int> repeated_ok_calls;
    bool doomed = false;
    enum class DoomWhy { None, Failing, Repeating, Environment };
    DoomWhy doom_why = DoomWhy::None;
    std::string doom_detail;
    int spawn_failures = 0;     // consecutive calls the environment could not start
    bool hook_stopped = false;  // a hook said continue:false
    bool wrapup_nudged = false;
    const int max_turns = st.max_turns > 0 ? st.max_turns : headless::kMaxTurns;
    const auto past_deadline = [&](std::chrono::steady_clock::duration lead) {
        return st.deadline && std::chrono::steady_clock::now() + lead >= *st.deadline;
    };

    while (turns < max_turns && !doomed && !hook_stopped) {
        if (past_deadline({})) { deadline_hit = true; break; }
        ++turns;
        st.turns = turns - 1;   // completed so far
        if (st.events) emit_event({{"ev", "turn"}, {"turn", turns}});

        // Near the end of the budget (turns or time), ask for the final answer
        // so the run doesn't end mid-tool-call with nothing to show.
        const int wrapup_lead = max_turns >= 48 ? 3 : 1;
        if (!wrapup_nudged && (turns >= max_turns - wrapup_lead || past_deadline(std::chrono::minutes(2)))
            && thread.messages.back().role != Role::User) {
            Message nudge;
            nudge.role = Role::User;
            nudge.text =
                "You are almost out of turn budget. Finish or abandon the step you are on - "
                "do not start anything new - then write your FINAL answer as a plain text "
                "message, complete and self-contained, using everything you have gathered. "
                "If you did not complete the task, say so plainly and state exactly what remains.";
            thread.messages.push_back(std::move(nudge));
            wrapup_nudged = true;
        }

        const provider::StreamResult stream_result =
            run_one_completion(thread, cfg, ctx, st, cutoff_window_full, /*no_tools=*/false);

        if (!stream_result.ok()) {
            const std::string err = stream_result.error.value_or("stream failed");
            last_error = err;
            if (provider::is_context_overflow(err)) st.context_full = true;
            const auto error_class = stream_result.cancelled()
                ? provider::ErrorClass::Cancelled
                : provider::classify_stream_error(err, stream_result.http_status);
            const bool retryable = !stream_result.non_replayable
                && (err == "provider returned an empty completion"
                    || error_class == provider::ErrorClass::Transient
                    || error_class == provider::ErrorClass::RateLimit);
            // A partial message can hold unpaired tool calls: never replay it.
            if (thread.messages.back().role == Role::Assistant) thread.messages.pop_back();
            // Cut off at the output limit: the turn is lost, the run is not. A full
            // context window is different: nothing smaller fits.
            if (stream_result.stop == StopReason::MaxTokens && !cutoff_window_full
                && !ctx.cancelled() && ++cutoffs <= 2) {
                Message note;
                note.role = Role::User;
                note.text =
                    "Your previous reply was cut off at the output limit and was discarded, "
                    "including any tool call in it. Redo that step in smaller pieces: split a "
                    "large `write` into a short `write` plus `edit`s, send fewer edits per call, "
                    "and keep prose short.";
                thread.messages.push_back(std::move(note));
                last_error.clear();
                continue;
            }
            if (stream_result.stop == StopReason::MaxTokens && cutoffs > 2) break;
            if (!retryable || error_class == provider::ErrorClass::Cancelled || ctx.cancelled()) {
                is_error = true;
                break;
            }
            if (++stream_failures > kMaxStreamRetries) break;
            // A Retry-After of hours is a quota, not a burst limit: retrying can't help.
            if (stream_result.retry_after
                && stream_result.retry_after->count() > provider::kRetryAfterTerminalSeconds)
                break;
            constexpr auto kMaxRetryAfter = std::chrono::seconds{30};
            const auto wait = stream_result.retry_after
                ? std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::min(*stream_result.retry_after, kMaxRetryAfter))
                : provider::backoff_with_jitter(error_class, stream_failures - 1);
            if (ctx.wait(wait)) {
                st.cancelled  = true;
                st.turns      = turns;
                st.last_error = err;
                return true;
            }
            --turns;
            continue;
        }
        stream_failures = 0;
        cutoffs = 0;
        last_error.clear();

        Message& asst = thread.messages.back();
        bool ran_a_tool = false;
        // Read-only calls of one turn run side by side up front; the serial pass
        // below takes each result where it would have executed it. Skipped when
        // PreToolUse hooks exist: a hook must see a call before it runs.
        std::vector<std::optional<ExecResult>> prefetched(asst.tool_calls.size());
        std::vector<long long> prefetched_ms(asst.tool_calls.size(), 0);
        {
            std::vector<std::size_t> idx;
            for (std::size_t k = 0; k < asst.tool_calls.size(); ++k) {
                const auto& tc = asst.tool_calls[k];
                if (tc.is_terminal() || tc.args.is_null()) continue;
                const auto def = tools::find(tc.name.value);
                if (!def || !tool_allowed(*def, st)) continue;
                EffectSet eff = def->effects;
                if (const auto* sp = spec::lookup(tc.name.value)) eff = sp->effects;
                if (eff.has(Effect::WriteFs) || eff.has(Effect::Exec) || eff.has(Effect::Net)) continue;
                idx.push_back(k);
            }
            if (idx.size() >= 2 && !ctx.cancelled()
                && hooks::pre_tool_matchers(IoAccess::grant()).empty()) {
                const auto skills_now = skills::active_in(::jibe::visible_text(thread));
                constexpr std::size_t kMaxParallel = 8;
                const auto owner = std::this_thread::get_id();
                const maya::unlocked& owner_cap = ctx.capability();
                maya::parallel_for(owner_cap, idx.size(), std::min(idx.size(), kMaxParallel),
                    [&](std::size_t j) {
                        const std::size_t k = idx[j];
                        const auto& tc = asst.tool_calls[k];
                        CallContext tool_ctx = ctx;
                        tool_ctx.active_skills = skills_now;
                        const auto run = [&](const maya::unlocked& cap) {
                            const auto t0 = std::chrono::steady_clock::now();
                            prefetched[k] = tool::DynamicDispatch::execute(cap, tc.name.value, tc.args, tool_ctx);
                            prefetched_ms[k] = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0).count();
                        };
                        // One share runs on this thread, which holds the capability;
                        // a helper thread holds no lock and takes a root.
                        if (std::this_thread::get_id() == owner) run(owner_cap);
                        else maya::thread_root(run);
                    });
            }
        }
        const auto now = std::chrono::steady_clock::now();
        for (auto& tc : asst.tool_calls) {
            if (ctx.cancelled()) {
                is_error = true;
                last_error = "cancelled before local tool execution";
                st.cancelled = true;
                doomed = true;
                break;
            }
            if (tc.is_terminal()) continue;   // settled by an external agent
            ran_a_tool = true;   // even a refused call is a round trip the model learns from
            if (tc.args.is_null()) {
                ++st.tool_calls; ++st.tool_errors;
                std::string why = "tool args failed to parse - re-emit the call with complete, valid JSON arguments";
                if (auto hint = util::raw_call_wrapper_hint(tc.args_streaming); !hint.empty())
                    why += ". " + hint;
                std::string{}.swap(tc.args_streaming);
                tc.status = ToolUse::Failed{now, now, std::move(why)};
                emit_tool_event(tc.name.value, 0, false, "bad arguments", {});
                continue;
            }
            if (const auto def = tools::find(tc.name.value); def && !tool_allowed(*def, st)) {
                ++st.tool_calls; ++st.tool_errors;
                tc.status = ToolUse::Failed{now, now, "tool '" + tc.name.value + "' is not available in this run"};
                emit_tool_event(tc.name.value, 0, false, "not allowed in this run", tc.args.dump());
                continue;
            }
            // PreToolUse hooks: nobody can answer a prompt here, so "ask" denies.
            std::string hook_context;
            {
                using P = hooks::PreToolDecision::Permission;
                auto pre = hooks::run_pre_tool(tc.name.value, tc.args, tc.id.value);
                if (pre.updated_args) tc.args = std::move(*pre.updated_args);
                hook_context = std::move(pre.additional_context);
                if (pre.stop) hook_stopped = true;
                if (pre.permission == P::Deny || pre.permission == P::Ask) {
                    ++st.tool_calls; ++st.tool_errors;
                    tc.status = ToolUse::Failed{now, now, pre.permission == P::Deny
                        ? "blocked by PreToolUse hook: " + pre.reason
                        : "a PreToolUse hook asked for confirmation, and nobody can answer in this run"
                              + (pre.reason.empty() ? "" : ": " + pre.reason)};
                    emit_tool_event(tc.name.value, 0, false, "blocked by hook", tc.args.dump());
                    continue;
                }
            }
            const auto t_start = std::chrono::steady_clock::now();
            const std::size_t call_index = static_cast<std::size_t>(&tc - asst.tool_calls.data());
            CallContext tool_ctx = ctx;
            tool_ctx.active_skills = skills::active_in(::jibe::visible_text(thread));
            const bool was_prefetched = prefetched[call_index].has_value();
            auto res = was_prefetched
                ? std::move(*prefetched[call_index])
                : tool::DynamicDispatch::execute(ctx.capability(), tc.name.value, tc.args, tool_ctx);
            const auto t_ms = was_prefetched ? prefetched_ms[call_index]
                : std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t_start).count();
            const std::string err_text = res ? std::string{"-"}
                : std::string{to_string(res.error().kind)} + ": " + res.error().detail;
            AGT_LOGL(Tool, res ? ::jibe::logx::Level::Debug : ::jibe::logx::Level::Warn,
                     "tool.exec", "name={} ms={} ok={} err={} args={}",
                     tc.name.value, t_ms, res ? 1 : 0, err_text, ::jibe::logx::body(tc.args.dump()));
            emit_tool_event(tc.name.value, t_ms, static_cast<bool>(res),
                            res ? std::string_view{} : std::string_view{err_text}, tc.args.dump());
            ++st.tool_calls;
            if (!res) ++st.tool_errors;
            {   // PostToolUse: may replace the output or add to it.
                auto post = hooks::run_post_tool(tc.name.value, tc.args,
                                                 res ? res->text : res.error().detail,
                                                 !res, tc.id.value, {}, t_ms);
                if (res && post.updated_output) res->text = std::move(*post.updated_output);
                if (!post.additional_context.empty()) {
                    if (!hook_context.empty()) hook_context += "\n";
                    hook_context += post.additional_context;
                }
                if (post.stop) hook_stopped = true;
            }
            if (!hook_context.empty()) {
                if (res) res->text += "\n\n[hook] " + hook_context;
                else res.error().detail += "\n\n[hook] " + hook_context;
            }
            const std::string key = tc.name.value + '\0' + tc.args.dump();
            if (res) {
                tc.status = ToolUse::Done{now, now, provider::wire::cap_tool_result(
                    res->text, provider::wire::kToolResultFullBudget)};
                failed_calls.erase(key);
                spawn_failures = 0;
                const int ok_n = ++repeated_ok_calls[key];
                if (ok_n == 3)
                    tc.status = ToolUse::Done{now, now, std::string{tc.output()}
                        + "\n\n[jibe loop guard] You have made this exact call 3 times and got the "
                          "same result. If the task is done, stop calling tools and write your final "
                          "answer now; otherwise do something different."};
                if (ok_n >= 6) { doomed = true; doom_why = DoomWhy::Repeating; }
            } else {
                std::string why = res.error().render();
                // A command the environment could not start is not the model looping.
                if (res.error().kind == ErrorKind::Spawn) {
                    if (++spawn_failures >= 3) {
                        doomed = true;
                        doom_why = DoomWhy::Environment;
                        doom_detail = res.error().detail;
                    }
                } else {
                    spawn_failures = 0;
                    const int n = ++failed_calls[key];
                    if (n == 3)
                        why += "\n\n[jibe loop guard] This exact call has now failed 3 times in a row. "
                               "Do not repeat it: change the arguments, try a different approach, or "
                               "if the task is already done, stop and write your final answer.";
                    if (n >= 4) { doomed = true; doom_why = DoomWhy::Failing; }
                }
                repeated_ok_calls.erase(key);
                tc.status = ToolUse::Failed{now, now, std::move(why)};
            }
        }

        if (!ran_a_tool) break;   // final text answer
    }

    // Out of budget mid-work (turns, clock, unrecoverable cut-off, loop guard):
    // one last completion with no tools turns what the run learned into an
    // answer. Not after a cancel, a hook stop, or a failing provider.
    const bool ended_without_prose = thread.messages.back().role != Role::Assistant
        || thread.messages.back().text.empty();
    const bool ended_on_cutoff = cutoffs > 2;
    bool forced_answer = false;
    if (ended_without_prose && !hook_stopped && !ctx.cancelled()
        && (last_error.empty() || ended_on_cutoff)
        && (turns >= max_turns || deadline_hit || ended_on_cutoff || doomed)) {
        // Settle calls the last turn left without a result, so the request is well-formed.
        if (thread.messages.back().role == Role::Assistant)
            for (auto& tc : thread.messages.back().tool_calls)
                if (!tc.is_terminal()) {
                    const auto now = std::chrono::steady_clock::now();
                    tc.status = ToolUse::Failed{now, now, "not run: the run's budget ran out"};
                }
        Message ask;
        ask.role = Role::User;
        ask.text =
            "Your budget is used up and tools are no longer available. Write your FINAL answer "
            "now, as plain text, from what you already know: what you changed (files) or found "
            "(file:line), what you verified, and exactly what is left undone and why.";
        thread.messages.push_back(std::move(ask));
        bool cwf = false;
        forced_answer = true;
        const auto fin = run_one_completion(thread, cfg, ctx, st, cwf, /*no_tools=*/true);
        if (!fin.ok() && thread.messages.back().role == Role::Assistant) thread.messages.pop_back();
        if (fin.ok() && ended_on_cutoff) last_error.clear();
    }

    // The answer is the last assistant turn's text, never an earlier narration
    // resurrected from a run that ended on tool calls.
    const bool clean_finish = thread.messages.back().role == Role::Assistant
        && !thread.messages.back().text.empty();
    st.turns            = turns;
    // A forced answer is still a run that ran out: the script must know.
    st.deadline_hit     = deadline_hit && (forced_answer || !clean_finish);
    st.budget_exhausted = turns >= max_turns && (forced_answer || !clean_finish);
    st.doomed           = doomed;
    st.doom_kind        = static_cast<int>(doom_why);
    st.doom_detail      = doom_detail;
    st.clean_finish     = clean_finish;
    st.last_error       = last_error;
    if (ctx.cancelled()) st.cancelled = true;
    st.answer = clean_finish ? thread.messages.back().text : std::string{};
    st.final_thread = std::move(thread);

    if (!last_error.empty() || doomed || st.budget_exhausted || st.deadline_hit) is_error = true;
    if (!is_error && self_reported_failure(st.answer)) is_error = true;
    return is_error;
}

} // namespace

std::string_view status_name(OneShotResult::Status s) noexcept {
    using S = OneShotResult::Status;
    switch (s) {
        case S::Ok:            return "ok";
        case S::Failed:        return "failed";
        case S::TurnLimit:     return "turn_limit";
        case S::Timeout:       return "timeout";
        case S::ProviderError: return "provider_error";
        case S::Cancelled:     return "cancelled";
        case S::Unavailable:   return "unavailable";
        case S::NotFound:      return "not_found";
        case S::ContextFull:   return "context_full";
    }
    return "failed";
}

OneShotResult run_one_shot(const maya::unlocked& cap, const OneShotOptions& opts) {
    using S = OneShotResult::Status;
    const auto t0 = std::chrono::steady_clock::now();
    OneShotResult out;

    const auto cfg = headless::current();
    if (!cfg.installed || cfg.model.empty() || (!cfg.stream && auth::is_empty(cfg.auth))) {
        out.status = S::Unavailable;
        out.error  = !cfg.installed ? "the provider seam was not installed"
                   : cfg.model.empty() ? "no model is selected for the active provider"
                   : "no provider stream or fallback Anthropic credential is configured";
        return out;
    }

    // Driven from main(), not via DynamicDispatch: carry the capability by hand.
    CallContext ctx;
    ctx.cap.set(std::addressof(cap));
    if (opts.cancel.stop_possible()) ctx.cancel.push_back(opts.cancel);

    RunStats st;
    st.max_turns  = opts.max_turns;
    st.deadline = std::chrono::steady_clock::now()
                + (opts.timeout.count() > 0 ? opts.timeout : std::chrono::seconds{headless::kDefaultWall});
    st.no_network = opts.no_network;
    st.events     = opts.events;
    if (!opts.effort.empty()) st.effort = effort_from_wire(opts.effort);

    // --resume: continue a saved thread. "last" is the newest one.
    Thread prior;
    if (!opts.resume.empty()) {
        const Io io = IoAccess::grant();
        std::optional<Thread> got;
        if (opts.resume == "last") {
            auto all = persistence::load_all_threads(io, cap);
            auto newest = std::max_element(all.begin(), all.end(),
                [](const Thread& a, const Thread& b) { return a.updated_at < b.updated_at; });
            if (newest != all.end()) got = persistence::load_thread_by_id(io, cap, newest->id);
        } else if (is_safe_file_id(opts.resume)) {
            got = persistence::load_thread_by_id(io, cap, ThreadId{opts.resume});
        }
        if (!got) {
            out.status = S::NotFound;
            out.error  = opts.resume == "last" ? "no saved thread to resume"
                                                : "no thread with id " + opts.resume;
            return out;
        }
        prior = std::move(*got);
        st.history = prior.messages;
        std::vector<std::string> transcripts;
        for (const auto& msg : prior.messages)
            if (msg.fork_note && !msg.fork_transcript.empty())
                transcripts.push_back(msg.fork_transcript);
        if (!transcripts.empty())
            ::jibe::tools::util::allow_fork_transcripts(IoAccess::grant(), persistence::threads_dir(),
                                                        transcripts);
    }

    // One id for the run: the gateway session id (#118) and the saved thread's id.
    const bool fresh = prior.id.value.empty();
    if (fresh) prior.id = persistence::new_id();
    ctx.conversation = prior.id.value;

    // Jobs the run started end with it, and what its reads saw is forgotten.
    struct EndRunSessions {
        const maya::unlocked& cap;
        std::string conversation;
        ~EndRunSessions() {
            shell::stop_jobs_of(cap, conversation, {});
            file::forget_seen_of_run(cap, conversation, {});
        }
    } const end_run_sessions{cap, ctx.conversation};

    const bool is_error = run_loop(ctx, opts.prompt, st);

    // Save so it can be resumed or opened in the TUI; a run that never reached
    // the model has nothing new to keep.
    if ((opts.save || !opts.resume.empty())
        && st.final_thread.messages.size() > st.history.size() + 1) {
        Thread t = std::move(prior);
        if (fresh) {
            t.title      = persistence::title_from_first_message(opts.prompt);
            t.created_at = std::chrono::system_clock::now();
        }
        t.messages   = std::move(st.final_thread.messages);
        t.updated_at = std::chrono::system_clock::now();
        persistence::save_thread(IoAccess::grant(), cap, t);
        out.thread_id = t.id.value;
    }

    out.model             = st.model;
    out.turns             = st.turns;
    out.tool_calls        = st.tool_calls;
    out.tool_errors       = st.tool_errors;
    out.input_tokens      = st.input_tokens;
    out.output_tokens     = st.output_tokens;
    out.last_input_tokens = st.last_input_tokens;
    out.context_window    = st.context_window;
    out.text              = st.answer;
    out.duration_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - t0).count();

    // Most specific cause first: a cancel shows up as an error too.
    if (st.cancelled || opts.cancel.stop_requested()) {
        out.status = S::Cancelled;
        out.error  = "cancelled";
    } else if (st.deadline_hit) {
        out.status = S::Timeout;
        out.error  = "hit the time limit before finishing";
    } else if (st.context_full) {
        out.status = S::ContextFull;
        out.error  = "context window full";
        if (st.context_window > 0)
            out.error += " (" + std::to_string(st.context_window) + " tokens"
                       + (st.last_input_tokens > 0
                              ? ", last prompt " + std::to_string(st.last_input_tokens) : std::string{})
                       + ")";
        if (!st.last_error.empty() && !st.last_error.starts_with("context window full"))
            out.error += ": " + st.last_error;
        out.error += ". give the model a bigger context, or a smaller task";
    } else if (!st.last_error.empty()) {
        out.status = S::ProviderError;
        out.error  = st.last_error;
    } else if (st.budget_exhausted) {
        out.status = S::TurnLimit;
        out.error  = "hit the turn limit (" + std::to_string(st.turns) + ") before finishing";
    } else if (st.doomed && st.doom_kind == 2 && st.clean_finish) {
        // Done, then kept re-verifying until stopped, then answered: a clumsy exit, not a failure.
        out.status = S::Ok;
    } else if (st.doomed && st.doom_kind == 3) {
        out.status = S::Failed;
        out.error  = "commands could not be started in this environment"
                   + (st.doom_detail.empty() ? std::string{} : ": " + st.doom_detail);
    } else if (st.doomed && st.doom_kind == 2) {
        out.status = S::Failed;
        out.error  = "kept repeating the same tool call without answering";
    } else if (st.doomed) {
        out.status = S::Failed;
        out.error  = "the same tool call kept failing after a warning";
    } else if (is_error) {
        out.status = S::Failed;
        out.error  = "the model said it did not finish the task (after " + std::to_string(st.turns)
                   + " turns, " + std::to_string(st.tool_errors) + " of "
                   + std::to_string(st.tool_calls) + " tool calls failed); its last message is on stdout";
    } else if (out.text.empty()) {
        out.status = S::Failed;
        out.error  = "finished without a text answer";
    }
    return out;
}

}  // namespace jibe::tools
