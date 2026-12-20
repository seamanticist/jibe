// SPDX-License-Identifier: MIT
#pragma once
// web_fetch and web_search. The run functions take the transport so tests can script replies;
// the definitions bind jibe's HTTPS client (web/http.hpp) and the live search settings.

#include "jibe/tool/registry.hpp"
#include "jibe/tool/web/http.hpp"
#include "jibe/tool/web/services.hpp"

#include <nlohmann/json.hpp>

namespace jibe::tools::web {

// One web_fetch call. Repeat GETs come from a process-wide cache of 32 pages; `jina` false
// never renders through r.jina.ai.
[[nodiscard]] ExecResult fetch(const maya::unlocked& cap, Send send, const nlohmann::json& args, bool jina);

// One web_search call: the plan's services in order, first to answer wins.
[[nodiscard]] ExecResult search(Send send, const WebSearchPlan& plan, const nlohmann::json& args);

[[nodiscard]] const ToolDef& fetch_def();
[[nodiscard]] const ToolDef& search_def();

}  // namespace jibe::tools::web
