// SPDX-License-Identifier: MIT
#pragma once
// The shell tool: runs a command, keeps what outlives its timeout as a job.
// Text in blocks/shell.hpp; arguments in shell/args.hpp; the cut and the
// status line in shell/result.hpp.

#include "jibe/tool/registry.hpp"

#include <string_view>

namespace jibe::tools::shell {

inline constexpr std::string_view kName = "shell";
/// Running jobs one agent may hold; a background start past it is refused.
inline constexpr std::size_t kMaxRunningJobs = 8;

[[nodiscard]] const ToolDef& def();

/// Stop the jobs one agent started (a subagent run that ended). Never blocks.
void stop_jobs_of(const maya::unlocked&, std::string_view conversation, std::string_view reader);

}  // namespace jibe::tools::shell
