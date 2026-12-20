#pragma once
// The task tool: a subagent with its own context window, run by the loop in src/tool/task.cpp.
// Also the agent roles (built-in and .jibe/agents/*.md) that `jibe run --agent` validates against.

#include "jibe/tool/one_shot.hpp"
#include "jibe/tool/registry.hpp"
#include "jibe/util/io.hpp"

#include <string>
#include <vector>

namespace jibe::tools {

// One task call's request, parsed from its arguments.
struct SubagentRequest {
    std::string prompt;
    std::string agent_type;   // "explorer" | "reviewer" | ... | "general" | a user-defined role
    // Continue an earlier subagent (its report named this id); empty = new run.
    std::string session_id;
    // Model for a NEW run (exact id from the catalogue); empty = configured choice for the role.
    std::string model;
};

[[nodiscard]] const ToolDef& task_def();

// Headless one-shot (`jibe run`): see jibe/tool/one_shot.hpp.

// True iff `name` resolves to a real agent role — a built-in (explorer,
// reviewer, tester, coder, general) or a user-defined one from
// .jibe/agents/*.md. Exists so `jibe run --agent X` can REJECT a
// typo instead of silently running as `general`: resolve_agent_type()
// falls back on purpose (a model naming a role that doesn't exist should
// still get work done), but for a human at a CLI that fallback turns a
// typo into the wrong agent with no warning.
[[nodiscard]] bool is_known_agent_type(std::string_view name);

// Comma-separated list of the valid names, for that error message.
[[nodiscard]] std::string known_agent_types();

// Names of the subagent types defined in a project .jibe/agents/. Reads
// the disk, so it runs on a worker (read_library).
[[nodiscard]] std::vector<std::string> project_agent_names();

} // namespace jibe::tools
