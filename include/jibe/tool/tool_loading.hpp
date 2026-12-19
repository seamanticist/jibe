#pragma once
// jibe::tools::tool_loading — the live MCP tool-loading setting and the
// tool_search tool (#98).
//
// Same shape as web_search_policy: the setting is persisted with the rest of
// settings.json and edited in the TUI, but read on turn workers (TUI, `jibe
// run`, subagents, ACP), so it lives in one process-wide slot.

#include <concepts>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

#include "jibe/domain/prefill_config.hpp"
#include "jibe/domain/search_scope.hpp"
#include "jibe/mcp/plugin_model.hpp"
#include "jibe/provider/provider.hpp"
#include "jibe/tool/registry.hpp"
#include "jibe/tool/tool_plan.hpp"
#include "jibe/util/io.hpp"

namespace jibe::tools::tool_loading {

// Load the setting from settings.json unless one is already installed.
void seed(Io io);
[[nodiscard]] plan::Loading current();
void install(plan::Loading l);

// The TUI's effective tool states (Settings -> Wire Tools), so the Plugins
// pane plans as a fresh TUI thread would. The turn itself passes its own.
void install_tui_tools(const prefill::ToolSelection& t);

// JIBE_WIRE_TOOL_PROFILE (alias JIBE_TOOL_PROFILE): pins the wire tool profile
// on every path (TUI, ACP, `jibe run`, subagents) for the session. "auto" or
// unset pins nothing; `invalid` holds a value that names no profile, so a
// caller can say so. Never written to settings. Read on each call, so the
// headless paths need no init; the TUI keeps a read-once copy for its pure
// reducers (prefill::wire_pin), as it does for JIBE_PREFILL_PROFILE.
struct WireToolPin {
    std::optional<prefill::WireToolProfile> pinned;
    std::string invalid;
};
[[nodiscard]] WireToolPin wire_tool_pin();
[[nodiscard]] WireToolPin parse_wire_tool_pin(const char* primary, const char* alias);

// The profile a path without the TUI (ACP, `jibe run`, subagents) uses when
// nothing pins one: core for a model the catalog calls weak at tools, a
// window <= 64k, a server you run, or a model <= 32B by its id; else full.
[[nodiscard]] prefill::WireToolProfile headless_wire_tool_profile(const provider::Selection& sel,
                                                                  std::size_t context_window,
                                                                  std::string_view model);

// The tool_search ToolDef. Searches the live catalog when called, within the
// call's CallContext::search_scope when it has one.
[[nodiscard]] const ToolDef& search_tool();

// tool_search's body. With a scope, searches only `scope->on_demand`; a
// select: name that resolves to one of `scope->loaded` is reported as already
// loaded instead. Without one (no plan behind the call: mcp-serve, or a call
// run with no turn in flight), every usable tool outside the core.
[[nodiscard]] ExecResult run_search(const std::vector<ToolDef>& catalog,
                                    const std::optional<SearchScope>& scope,
                                    const nlohmann::json& args);

// What a provider + model can take. `anthropic` picks deferred references;
// `context_window` 0 = unknown. `model` decides whether on-demand loading is
// used at all: a small model that won't search gets everything that fits.
// The tool states are the headless path's (pin, else
// headless_wire_tool_profile); the TUI replaces them with its own.
[[nodiscard]] plan::Limits limits_for(const provider::Selection& sel,
                                      std::size_t context_window,
                                      std::string_view model = {});

// The one entry point every request builder uses: plan the tools for this
// turn and append them to `out` as wire specs.
//
//   catalog   the selected tools (live catalog, after any per-caller filter)
//   loaded    tools::plan::loaded_in(thread)
//
// Returns the plan so the caller can log it and the UI can show counts. The
// caller keeps the Catalog that `pool` points into alive for the call.
struct Request {
    std::vector<const ToolDef*> pool;          // the tools this caller may use
    plan::Loaded loaded;
    plan::Limits limits;
    plan::Loading mode = plan::Loading::Auto;
    // Each server's handshake instructions, shown in tool_search's
    // description next to that server (mcp::mcp_server_instructions()).
    std::vector<std::pair<std::string, std::string>> server_instructions;
};
plan::Plan plan_into(const Request& r, std::vector<provider::ToolSpec>& out);

// What a planned request lets the model reach, as the prefill text sees it:
// the natives the plan offers (loaded or on demand; tool_search reaches the
// latter, an Off one is in neither) and whether it put tool_search on the wire. The prompt is
// composed from this after planning, so it names only tools the request can
// carry. Natives the table does not list share its `other` switch.
[[nodiscard]] prefill::Reach reach_of(const std::vector<const ToolDef*>& pool,
                                      const plan::Plan& plan);

// The pool a caller would hand plan_into: every tool in `catalog` that the
// settings do not withhold and `keep` accepts. Prompt and plan both use it.
// A template, not std::function_ref: libc++ and MSVC's STL lack it, and the
// release (Alpine, clang 22 on libstdc++ 15) and Windows builds use them.
template <std::predicate<const ToolDef&> Keep>
[[nodiscard]] std::vector<const ToolDef*> pool_of(const std::vector<ToolDef>& catalog, Keep keep) {
    std::vector<const ToolDef*> pool;
    for (const auto& t : catalog)
        if (!withheld_by_policy(t) && keep(t)) pool.push_back(&t);
    return pool;
}

// Fill the Plugins pane's view of loading (#98): counts, cost, and which
// tools are on demand, as a fresh thread on the ACTIVE provider would see
// them. Runs the same planner the request builders do.
void annotate(mcp::PluginModel& m);

} // namespace jibe::tools::tool_loading
