// SPDX-License-Identifier: MIT
#pragma once
// Tool block: what a model is told about `shell`, as sent. Registered in
// src/tool/shell/tool.cpp. No logic in this file.

#include "jibe/tool/blocks/block.hpp"

#include <string_view>

namespace jibe::tools::blocks::shell {

inline constexpr std::string_view kDescription = R"md(Runs a command with /bin/sh -c and returns its output, stdout and stderr together. Write POSIX sh. Each call is a new process that starts in the project root: a `cd`, a variable or a function does not carry over to the next call. Nothing is interactive: stdin is empty and pagers, editors and prompts are turned off. A command still running at its timeout keeps running as a job; the result gives the job number and the file its output goes to, and the file ends with the exit status when the job ends. Long output is cut in the middle; the whole of it is in the file named in the result.)md";

inline constexpr ArgText kArgs[] = {
    {"command", R"md(The command line.)md"},
    {"description", R"md(A few words on what it does, shown to the user, e.g. "Run the tests".)md"},
    {"timeout", R"md(Seconds to wait before the command becomes a job (default 120, max 600).)md"},
    {"background", R"md(Start the command as a job and return at once, for servers, watchers and long builds.)md"},
    {"stop", R"md(A job number: stop the job and return the end of its output, or say how it ended.)md"},
};

} // namespace jibe::tools::blocks::shell
