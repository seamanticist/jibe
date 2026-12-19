#pragma once
// mcp_tools_backends — the jibe-side HostServices backends for the
// host-coupled tool SHELLS that mcp-cpp's toolset owns (remember/forget/
// wipe, todo, skill, task).
//
//   mcp-cpp owns each tool's protocol surface; jibe supplies the work via
//   injected backends. install_host_backends() constructs the adapters
//   (MemoryStore over the JSONL store, SkillResolver over the Agent-Skills
//   engine, SubagentRunner over the subagent loop) and installs them into the HostServices the bridge passes
//   to make_provider(). A tool whose backend is null isn't advertised.

#include <mcp/tools/host.hpp>

#include "jibe/tool/one_shot.hpp"
#include "jibe/util/io.hpp"

#include <string>
#include <vector>

namespace jibe::tools {

// Populate svc.memory / svc.skills / svc.subagent with the
// jibe backends. Leaves svc.todo null (the mcp todo shell needs no host
// state) and svc.http untouched (the bridge installs the HttpClient).
void install_host_backends(::mcp::tools::HostServices& svc);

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
