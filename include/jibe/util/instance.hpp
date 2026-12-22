// SPDX-License-Identifier: MIT
// jibe::util::instance_tag — a name for this jibe that no other running jibe shares.
#pragma once

#include <cstdlib>
#include <string>
#include <string_view>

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

// Could instance_tag() have named this? "<pid>", or "<pid>-<16 hex digits>". Says nothing about
// whether that jibe still runs: pids come back after a reboot, so only a folder's lock tells.
[[nodiscard]] constexpr bool is_instance_name(std::string_view s) noexcept {
    const auto dash = s.find('-');
    const auto pid = s.substr(0, dash);
    if (pid.empty() || pid.size() > 10 || pid.front() == '0'
        || pid.find_first_not_of("0123456789") != std::string_view::npos) return false;
    if (dash == std::string_view::npos) return true;
    const auto nonce = s.substr(dash + 1);
    return nonce.size() == 16 && nonce.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}
// evidence: witnesses
static_assert(is_instance_name("1") && is_instance_name("4194304") && is_instance_name("2342-324532bd7b7227dd"));
static_assert(!is_instance_name("") && !is_instance_name("0") && !is_instance_name("-1") && !is_instance_name("12a")
              && !is_instance_name("12-") && !is_instance_name("12-0123") && !is_instance_name("2024-photos")
              && !is_instance_name("12-0123456789ABCDEF") && !is_instance_name("12-0123456789abcdef0")
              && !is_instance_name("99999999999") && !is_instance_name(".."));

}  // namespace jibe::util
