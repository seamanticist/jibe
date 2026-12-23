// SPDX-License-Identifier: MIT
// `rm` and `mv` of a hidden secret, done for the command.
//
// The mask that hides a late secret (held_secrets.hpp) is a mount in the command's view, and the
// kernel refuses to remove or rename a mount point there. jibe's view has no mount on it, so jibe
// makes the call: when, and only when, one side is such a secret, both sides are in the workspace's
// own mount, and the other side is no mount (a pin, a startup mask), which the kernel would only
// protect in the command's view. Every other call goes on to the kernel unchanged.
//
// The path is read from the command's memory, which it can change meanwhile. That decides nothing:
// jibe acts on its own copy, inside the tree the command runs in, where the read-only mounts hold.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "mudbin/core/fd.hpp"

namespace jibe::tools::util {

// A remove or rename as the command asked for it: registers only, paths still in its memory.
struct MoveCall {
    struct At {
        int dir{};
        std::uint64_t path{};
        friend bool operator==(const At&, const At&) = default;
    };
    At from;
    std::optional<At> to;   // none: a remove
    unsigned flags{};       // renameat2's
    friend bool operator==(const MoveCall&, const MoveCall&) = default;
};
// nullopt: one that is always the kernel's (a folder is removed when empty, so it hides nothing).
[[nodiscard]] std::optional<MoveCall> move_call(std::uint32_t nr, const std::uint64_t args[6]);
// The calls it reads, for the seccomp filter to hand over.
[[nodiscard]] std::span<const std::uint32_t> move_syscalls();

// One name, held by its folder.
struct NameInTree {
    ::mud::OwnedFd folder;
    std::string name;
};
struct SecretMove {
    NameInTree from;
    std::optional<NameInTree> to;
    unsigned flags{};
    [[nodiscard]] int run() const;   // 0 or an errno
};
// The move to make for thread `pid`, or nullopt: the kernel's business.
[[nodiscard]] std::optional<SecretMove> secret_move(const MoveCall& call, std::uint32_t pid, int tree,
                                                    const std::string& workspace);

}  // namespace jibe::tools::util
