// SPDX-License-Identifier: MIT
// The jibe session: confinement of the whole harness, not only its commands.
//
//   P0  the process the user started: builds the session, waits, cleans up
//   P1  mudbin's shepherd, pid 1 of the session's pid namespace
//   P2  jibe again (pid 2): the harness, under its own Landlock domain
//
// The session's mount namespace gives the harness a private /proc and /tmp and
// binds the trust pins read-only, once, before any Landlock. It also builds each
// command's exact view (a detached tree, fd 3 and 4) while it can still mount;
// P2 cannot, so every command copies and enters that tree instead.
#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "jibe/util/instance.hpp"

namespace jibe::session {

// The environment variable that marks the harness, holding the session id.
inline constexpr const char* kEnvVar = ::jibe::util::kSessionEnv;

// The session's /tmp as P0 made it, handed to P2 in an environment variable. Commands share it
// and see it at /tmp only: `hidden`, the folder holding every session's, is covered.
struct TmpClaim {
    std::uint64_t dev{0}, ino{0};
    std::string hidden;
    friend bool operator==(const TmpClaim&, const TmpClaim&) = default;
};
inline constexpr const char* kTmpEnvVar = "JIBE_SESSION_TMP";
[[nodiscard]] std::string to_env(const TmpClaim& c);
[[nodiscard]] std::optional<TmpClaim> from_env(std::string_view s);

// jibe never runs with its workspace at or above $HOME: that workspace would
// hold the user's credentials and jibe's own config.
[[nodiscard]] bool at_or_above_home(const std::filesystem::path& workspace,
                                    const std::filesystem::path& home);

// The nearest directory at or above `from` holding a .git (a dir, or a
// worktree's file), unless that is at or above $HOME (a dotfiles repo).
[[nodiscard]] std::filesystem::path enclosing_repo(const std::filesystem::path& from);

// True in P2: the session marker is set and this is the session's first guest.
[[nodiscard]] inline bool inside() noexcept { return ::jibe::util::in_session(); }

// P0: start the session running `argv` again and return the exit status jibe
// should exit with. Needs the workspace root and the sandbox config installed.
// `run_output` is `jibe run -o FILE`: the harness writes into its shell output folder
// and P0 puts the result at FILE, which may be anywhere the user can write.
[[nodiscard]] int launch(char** argv, const std::string& run_output = {});

// P2: check that /tmp is the one P0 made, then put the harness under its Landlock domain. Call before anything probes
// the sandbox host (mudbin must see that mounts are refused here).
[[nodiscard]] std::expected<void, std::string> confine();

}  // namespace jibe::session
