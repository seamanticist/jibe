// read_library — the on-disk half of xibe::Library. Runs on a worker.

#include "xibe/runtime/library.hpp"

#include "xibe/tool/hooks.hpp"
#include "xibe/tool/mcp_tools_backends.hpp"   // project_agent_names

namespace xibe {

Library read_library(Io io) {
    Library l;
    l.skills          = tools::skills::all(io);
    l.skills_catalog  = tools::skills::catalog_stats(io);   // cached: no 2nd walk
    l.shadowed        = tools::skills::shadowed(io);
    l.skill_approvals = tools::skills::load_approvals(io);
    l.commands        = tools::commands::all(io);
    l.hooks_file      = tools::hooks::active_file(io);
    l.hooks_pending   = !l.hooks_file.empty() && tools::hooks::pending_approval(io);
    l.hooks_files     = tools::hooks::files(io);
    l.hooks_pre_tool  = tools::hooks::pre_tool_matchers(io);
    try { l.project_agents = tools::project_agent_names(); } catch (...) {}
    l.loaded          = true;
    return l;
}

}  // namespace xibe
