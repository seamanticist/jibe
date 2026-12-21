// SPDX-License-Identifier: MIT
// jibe::util::instance_tag — a name for this jibe that no other running jibe shares.
#pragma once

#include <cstdlib>
#include <string>

#include <unistd.h>

namespace jibe::util {

// Set by a session's launcher (P0) for its harness: the session id, "<P0 pid>-<nonce>".
inline constexpr const char* kSessionEnv = "JIBE_SESSION";

// True in a session's harness (pid 2 of the session's pid namespace).
[[nodiscard]] inline bool in_session() noexcept {
    const char* s = std::getenv(kSessionEnv);
    return s && *s && ::getpid() == 2 && ::getppid() == 1;
}

// The pid, or in a session the session id: every session's harness is pid 2,
// so files named by pid would be shared between concurrent sessions.
[[nodiscard]] inline std::string instance_tag() {
    if (in_session()) return std::getenv(kSessionEnv);
    return std::to_string(::getpid());
}

}  // namespace jibe::util
