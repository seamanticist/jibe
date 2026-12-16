// xibe::tools::tool_loading — see tool_loading.hpp.

#include "xibe/tool/tool_loading.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "xibe/domain/catalog.hpp"
#include "xibe/io/persistence.hpp"
#include "xibe/mcp/client.hpp"
#include "xibe/domain/prefill_config.hpp"   // Reach, kSearchTool
#include "xibe/provider/selection.hpp"
#include <mcp/tools/block_lookup.hpp>
#include "xibe/tool/blocks/tool_search.hpp"
#include "xibe/tool/subagent.hpp"
#include "xibe/util/snapshot.hpp"
#include "xibe/util/dbglog.hpp"
#include "xibe/util/logx.hpp"

namespace xibe::tools::tool_loading {

namespace {

namespace search_blk = blocks::tool_search;

consteval std::string_view search_text(std::string_view key) {
    return ::mcp::tools::blocks::text_of(search_blk::kArgs, key).text;
}

util::AtomicSnapshot<plan::Loading>& slot() {
    static util::AtomicSnapshot<plan::Loading> s;
    return s;
}

// The TUI's tool states, published with the loading mode: the Plugins pane
// (annotate) shows what a fresh TUI thread would send.
util::AtomicSnapshot<prefill::ToolSelection>& tui_tools_slot() {
    static util::AtomicSnapshot<prefill::ToolSelection> s;
    return s;
}

// What one search returns by default, and at most.
constexpr std::size_t kDefaultHits = 5;
constexpr std::size_t kMaxHits = 20;

} // namespace

ExecResult run_search(const std::vector<ToolDef>& catalog,
                      const std::optional<SearchScope>& scope,
                      const nlohmann::json& args) {
    std::string query;
    if (args.is_object() && args.contains("query") && args["query"].is_string())
        query = args["query"].get<std::string>();
    if (query.empty())
        return std::unexpected(ToolError::invalid_args(
            "query is required: words describing the task, or select:<name>[,<name>]"));
    std::size_t k = kDefaultHits;
    if (args.is_object() && args.contains("limit") && args["limit"].is_number_integer())
        k = static_cast<std::size_t>(std::clamp<long long>(args["limit"].get<long long>(),
                                                           1, static_cast<long long>(kMaxHits)));

    auto usable = [](const ToolDef& t) {
        return t.advertise && t.skipped.empty() && !withheld_by_policy(t)
            && t.name.value != plan::kSearchToolName;
    };
    auto pick = [&](const std::vector<std::string>& names) {
        const std::unordered_set<std::string_view> want(names.begin(), names.end());
        std::vector<ToolDef> out;
        for (const auto& t : catalog)
            if (want.contains(t.name.value) && usable(t)) out.push_back(t);
        return out;
    };
    std::vector<ToolDef> searchable;
    if (scope) {
        // Only what this request left on demand: never a tool the turn
        // filtered out, and never one the model can already call.
        searchable = pick(scope->on_demand);
    } else {
        // No plan behind this call (mcp-serve, or a call run with no turn in
        // flight): the whole catalog, minus the core tools every plan loads.
        for (const auto& t : catalog)
            if (usable(t) && !(t.origin == ToolOrigin::Native && plan::is_core(t.name.value)))
                searchable.push_back(t);
    }
    const std::size_t n_searchable = searchable.size();

    // select: resolves each name against the loaded tools too, so a loaded
    // `read` beats an on-demand `mcp__fs__read`, and is reported, not loaded.
    std::vector<plan::Hit> hits;
    std::vector<std::string> already;
    if (scope && query.starts_with("select:")) {
        const std::size_t n_on_demand = searchable.size();
        for (auto& t : pick(scope->loaded)) searchable.push_back(std::move(t));
        for (const auto& h : plan::search(searchable, query, k)) {
            if (static_cast<std::size_t>(h.tool - searchable.data()) < n_on_demand)
                hits.push_back(h);
            else
                already.push_back(h.tool->name.value);
        }
    } else {
        hits = plan::search(searchable, query, k);
    }
    // A miss logs ok=1 like a hit; the count is what tells them apart.
    AGT_LOG(Tool, Debug, "tool_search.result", "hits={} already={} searchable={} scoped={}",
            hits.size(), already.size(), n_searchable, scope ? 1 : 0);

    ToolOutput out;
    // No `loaded:` marker for these: this result loads nothing for them.
    std::string already_note;
    if (!already.empty()) {
        already_note = "Already loaded, call directly:";
        for (const auto& n : already) already_note += " " + n;
        already_note += ".";
    }
    if (hits.empty()) {
        if (!already_note.empty()) {
            out.text = std::move(already_note);
            return out;
        }
        out.text = "No tools matched \"" + query + "\". Try other words, the server's "
                   "name, or select:<exact_name>. " + std::to_string(n_searchable)
                 + " tools are searchable.";
        return out;
    }
    // Header, then one `loaded:` line per hit. That marker is what the thread
    // reads back (plan::loaded_in) to keep these tools on the wire, and what
    // the Anthropic wire turns into tool_reference blocks. Each hit carries
    // its schema too, so a wire that can't load tools mid-turn still lets the
    // model call it right away by name.
    out.text = std::to_string(hits.size()) + (hits.size() == 1 ? " tool" : " tools")
             + " loaded for this conversation. Call them by name.\n";
    if (!already_note.empty()) out.text += already_note + "\n";
    for (const auto& h : hits) {
        const auto& t = *h.tool;
        std::string desc = t.description;
        if (const auto nl = desc.find('\n'); nl != std::string::npos) desc.resize(nl);
        if (desc.size() > 200) desc = desc.substr(0, 197) + "...";
        out.text += std::string{plan::kLoadedMarker} + t.name.value + " - " + desc + "\n";
        out.text += "  schema: "
                  + (t.input_schema.is_null() ? std::string{"{}"} : t.input_schema.dump()) + "\n";
    }
    return out;
}

void seed(Io io) {
    if (slot().load()) return;
    plan::Loading l = plan::Loading::Auto;
    try {
        const auto s = persistence::load_settings(io);
        l = plan::loading_from(s.tool_loading);
    } catch (const std::exception& e) {
        util::dbglog("tool_loading.seed", e.what());
    } catch (...) {
        util::dbglog("tool_loading.seed", "non-std exception");
    }
    (void)slot().store_if_empty(std::move(l));
}

plan::Loading current() {
    const auto s = slot().load();
    return s ? *s : plan::Loading::Auto;
}

void install(plan::Loading l) { slot().store(std::move(l)); }

void install_tui_tools(const prefill::ToolSelection& t) { tui_tools_slot().store(t); }

WireToolPin parse_wire_tool_pin(const char* primary, const char* alias) {
    const char* v = primary && primary[0] ? primary : alias;
    if (!v || !v[0] || std::string_view{v} == "auto") return {};
    if (const auto w = prefill::parse_wire_tool_profile(v)) return {*w, {}};
    return {std::nullopt, std::string{v}};
}

WireToolPin wire_tool_pin() {
    return parse_wire_tool_pin(std::getenv("XIBE_WIRE_TOOL_PROFILE"), std::getenv("XIBE_TOOL_PROFILE"));
}

prefill::WireToolProfile headless_wire_tool_profile(const provider::Selection& sel,
                                                    std::size_t context_window,
                                                    std::string_view model) {
    using W = prefill::WireToolProfile;
    // A model the catalog already calls weak at tools.
    if (!model.empty() && is_weak_model(model)) return W::Core;
    // A small window: 14k of schemas is a real share of 32k, and these are
    // the servers small models run on.
    if (context_window > 0 && context_window <= 65'536) return W::Core;
    // A server you run (llama.cpp, Ollama, vLLM, LM Studio on this box or
    // the LAN). The model there is almost always small, the prefill is paid
    // on your own GPU, and the compact system prompt already applies to
    // exactly this set (provider::runs_locally).
    if (provider::runs_locally(sel)) return W::Core;
    // Known size, small: <= 32B total parameters.
    if (!model.empty()) {
        const int b = ModelCapabilities::from_id(model).params_b;
        if (b > 0 && b <= 32) return W::Core;
    }
    return W::Full;
}

const ToolDef& search_tool() {
    static const ToolDef def = [] {
        ToolDef d;
        d.name.value = std::string{plan::kSearchToolName};
        d.description = std::string{search_blk::kDescription};
        d.input_schema = {
            {"type", "object"},
            {"properties", {
                {"query", {{"type", "string"},
                           {"description", search_text("query")}}},
                {"limit", {{"type", "integer"},
                           {"description", search_text("limit")}}},
            }},
            {"required", {"query"}},
        };
        d.origin = ToolOrigin::Mcp;      // not native: the planner adds it
        d.origin_id = "catalog";
        d.effects = EffectSet{};         // pure: reads the catalog only
        d.scheduling_effects = d.effects;
        d.max_output_chars = 30'000;
        d.output_truncation = OutputTruncation::Head;
        d.timeout = std::chrono::milliseconds{10'000};
        d.execute = [](const maya::unlocked&, const nlohmann::json& args,
                       const CallContext& ctx) -> ExecResult {
            const Catalog cat = wire_tools();
            return run_search(*cat, ctx.search_scope, args);
        };
        return d;
    }();
    return def;
}

plan::Limits limits_for(const provider::Selection& sel, std::size_t context_window,
                        std::string_view model) {
    plan::Limits l;
    l.context_window = context_window;
    // Small local models don't search for tools reliably; give them what
    // fits instead. The same family list that hides footgun tools from them.
    l.search_capable = model.empty() || !is_weak_model(model);
    // A headless path (ACP, `xibe run`, subagents) has no Prefill pane: the
    // pin, else what suits the model. The TUI overwrites this with its own.
    const auto w = wire_tool_pin().pinned.value_or(headless_wire_tool_profile(sel, context_window, model));
    l.natives = prefill::wire_tools(w).value_or(l.natives);
    if (sel.kind == provider::Kind::Anthropic) {
        // Anthropic takes deferred tools (up to 10,000) and expands
        // tool_reference blocks itself. Measured on the subscription
        // endpoint too: 124 tools, defer_loading and tool_reference all 200.
        l.discovery = plan::Discovery::DeferredReferences;
        l.max_tools = 0;
    } else {
        // OpenAI chat and Gemini reject >128 tools; OpenAI-compatible servers
        // copy that shape, and no model picks well past it anyway.
        l.discovery = plan::Discovery::ClientSide;
        l.max_tools = 128;
    }
    // XIBE_MCP_TOOL_BUDGET still works: it overrides the per-request cap
    // on loaded tools (0 = no cap). Unparsable or negative keeps the default.
    if (const char* e = std::getenv("XIBE_MCP_TOOL_BUDGET"); e && e[0]) {
        char* end = nullptr;
        const long v = std::strtol(e, &end, 10);
        if (end && *end == '\0' && v >= 0) l.max_tools = static_cast<std::size_t>(v);
    }
    return l;
}

plan::Plan plan_into(const Request& r, std::vector<provider::ToolSpec>& out) {
    // The planner works on a flat catalog. Build it from the caller's pool
    // (already filtered by policy and per-caller rules) plus tool_search.
    // A tool whose schema would fail the whole request never goes out.
    std::vector<ToolDef> flat;
    flat.reserve(r.pool.size());
    std::string skipped_note;
    for (const auto* t : r.pool) {
        if (!t || t->name.value == plan::kSearchToolName) continue;
        // An Off native is not offered at all, whatever pool the caller built.
        if (t->origin == ToolOrigin::Native && !r.limits.natives.enabled(t->name.value)) continue;
        if (!t->skipped.empty()) {
            // Say so, so the model can explain a missing tool instead of
            // guessing (Claude Code does the same).
            if (skipped_note.size() < 1'500)
                skipped_note += "\n- " + t->origin_id + "/" + (t->origin_tool.empty() ? t->name.value : t->origin_tool)
                              + ": " + t->skipped;
            continue;
        }
        flat.push_back(*t);
    }
    ToolDef search = search_tool();
    // A model that can't search well gets everything it can take up front,
    // the way Claude Code and Codex gate tool search on the model. A native
    // the profile puts on demand is the exception: tool_search rides for it
    // anyway, so plugins follow the loading setting like on any model.
    bool natives_on_demand = r.limits.natives.other == prefill::ToolState::OnDemand;
    for (prefill::ToolState s : r.limits.natives.state)
        natives_on_demand = natives_on_demand || s == prefill::ToolState::OnDemand;
    const plan::Loading mode = (r.limits.search_capable || natives_on_demand)
                                   ? r.mode : plan::Loading::All;
    auto p = plan::make_plan(flat, r.loaded, &search, mode, r.limits);
    // Skipped tools are named for the model so it can explain a missing
    // tool: on tool_search when it's there, else on the first plugin tool.
    bool skipped_said = false;
    if (p.search) {
        // Say what can be found, by server, with the server's own
        // instructions, so the model knows WHEN to search instead of saying a
        // capability is missing. Sorted and stable, so the bytes only change
        // when the servers do.
        //
        // Nothing here depends on what is loaded right now. Listing only the
        // still-unloaded tools rewrote this description every time tool_search
        // loaded one, and every tool after it in the list missed the prompt
        // cache (#144's leftover). The counts and names are of what the
        // servers and the tool states OFFER; selecting one already loaded
        // costs nothing.
        std::map<std::string, std::size_t> by_server;
        for (const auto& t : flat)
            if (t.advertise) ++by_server[t.origin_id];
        std::map<std::string, std::string> notes;
        for (auto& [srv, text] : r.server_instructions) notes[srv] = text;
        std::string list;
        for (const auto& [srv, n] : by_server) {
            if (srv.empty()) continue;
            list += "\n- " + srv + " (" + std::to_string(n) + (n == 1 ? " tool)" : " tools)");
            if (auto it = notes.find(srv); it != notes.end()) list += ": " + it->second;
        }
        if (!list.empty())
            search.description += "\n\n" + std::format(search_blk::kServers, list);
        // Name the built-in tools the profile puts on demand, so a small model
        // knows `test`, `git_diff` or `web_fetch` exist and can load one with
        // select:<name> instead of concluding the capability is missing. By
        // state, not by what is loaded now, so the bytes stay put mid-thread.
        {
            std::string natives;
            for (const auto& t : flat)
                if (t.origin == ToolOrigin::Native && t.advertise
                    && r.limits.natives.state_of(t.name.value) == prefill::ToolState::OnDemand
                    && t.name.value != plan::kSearchToolName) {
                    if (!natives.empty()) natives += ", ";
                    natives += t.name.value;
                }
            if (!natives.empty())
                search.description += "\n\n" + std::format(search_blk::kNatives, natives);
        }
        if (!skipped_note.empty()) {
            search.description += "\n\n" + std::format(search_blk::kSkipped, skipped_note);
            skipped_said = true;
        }
        for (auto& w : p.wire)
            if (w.tool && w.tool->name.value == plan::kSearchToolName) w.tool = &search;
    }
    for (const auto& w : p.wire) {
        const auto& t = *w.tool;
        std::string desc = t.description;
        if (!skipped_said && !skipped_note.empty() && t.origin == ToolOrigin::Mcp) {
            desc += "\n\n" + std::format(search_blk::kSkippedOnPlugin, skipped_note);
            skipped_said = true;
        }
        out.push_back({t.name.value, std::move(desc), t.input_schema,
                       t.eager_input_streaming, w.deferred});
    }
    // The Placement pointers point into `flat`; don't hand them back.
    for (auto& w : p.wire) w.tool = nullptr;
    return p;
}

void annotate(mcp::PluginModel& m) {
    const plan::Loading mode = current();
    m.loading = std::string{plan::to_string(mode)};

    // The model a new thread would run, for its window.
    std::size_t window = 0;
    if (const auto cfg = subagent::current(); cfg.installed && !cfg.model.empty()) {
        for (const auto& mi : cfg.candidates)
            if (mi.id.value == cfg.model && mi.context_window > 0) {
                window = static_cast<std::size_t>(mi.context_window);
                break;
            }
        if (window == 0)
            window = static_cast<std::size_t>(std::max(0, catalog_context_window_for(cfg.model)));
    }
    m.context_window = window;

    const Catalog cat = wire_tools();
    // A fresh TUI thread: its tool states, and none of the natives it turns off.
    const auto tui = tui_tools_slot().load();
    Request r;
    for (const auto& t : *cat)
        if (!withheld_by_policy(t)
            && !(tui && t.origin == ToolOrigin::Native && !tui->enabled(t.name.value)))
            r.pool.push_back(&t);
    std::string model_id;
    if (const auto cfg = subagent::current(); cfg.installed) model_id = cfg.model;
    r.limits = limits_for(provider::active(), window, model_id);
    if (tui) r.limits.natives = *tui;
    r.mode = mode;
    std::vector<provider::ToolSpec> specs;
    const auto p = plan_into(r, specs);

    // Which (server, tool) pairs ride the wire, keyed by the ToolDef's own
    // origin: the wire name may be shortened and hashed, the origin isn't.
    // Deferred specs are tracked apart from full ones: both reach the model,
    // but only one of them costs schema tokens up front.
    std::unordered_set<std::string> on_wire_names, deferred_names;
    for (const auto& s : specs)
        (s.defer_loading ? deferred_names : on_wire_names).insert(s.name);
    std::unordered_set<std::string> on_wire;          // "server\0tool"
    std::unordered_set<std::string> deferred;         // "server\0tool"
    std::unordered_map<std::string, std::string> skipped;
    for (const auto& t : *cat) {
        if (t.origin != ToolOrigin::Mcp || t.origin_tool.empty()) continue;
        const std::string key = t.origin_id + '\0' + t.origin_tool;
        if (!t.skipped.empty()) skipped[key] = t.skipped;
        else if (on_wire_names.contains(t.name.value)) on_wire.insert(key);
        else if (deferred_names.contains(t.name.value)) deferred.insert(key);
    }
    m.loaded_count = 0;
    m.on_demand_count = 0;
    m.cap = {};
    for (auto& srv : m.servers) {
        if (srv.disabled || !srv.connected || srv.passthrough) continue;
        for (auto& t : srv.tools) {
            if (!t.enabled) continue;
            const std::string key = srv.name + '\0' + t.name;
            if (auto it = skipped.find(key); it != skipped.end()) {
                t.skipped = it->second;
                ++m.cap.skipped_by_schema;
                continue;
            }
            t.on_demand = !on_wire.contains(key);
            (t.on_demand ? m.on_demand_count : m.loaded_count) += 1;
            if (deferred.contains(key)) ++m.cap.deferred;
            // capped_by_provider means exactly one thing: the cap put tools
            // off the wire even though the setting was "load all". That is
            // the only case where a tool the user asked for was refused.
            else if (t.on_demand && p.capped_by_provider)
                ++m.cap.skipped_by_budget;
        }
    }
    m.schema_tokens = p.schema_tokens;
    m.capped_by_provider = p.capped_by_provider;
    m.cap.max_tools = r.limits.max_tools;
}

static_assert(plan::kSearchToolName == prefill::kSearchTool);

// What the plan offers, loaded or on demand; the pool only says which names are natives.
prefill::Reach reach_of(const std::vector<const ToolDef*>& pool, const plan::Plan& plan) {
    std::unordered_set<std::string_view> offered;
    for (const auto& n : plan.scope.loaded) offered.insert(n);
    for (const auto& n : plan.scope.on_demand) offered.insert(n);
    prefill::Reach r;
    for (const ToolDef* t : pool)
        if (t->origin == ToolOrigin::Native && offered.contains(t->name.value))
            r.natives.set_tool(t->name.value, true);
    r.search = plan.search;
    r.any = !offered.empty();
    return r;
}


} // namespace xibe::tools::tool_loading
