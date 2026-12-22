// SPDX-License-Identifier: MIT
// A folder that belongs to one running jibe: created and locked together, emptied and
// removed when its owner goes. Every step works on descriptors and follows no link, since
// what is inside was written by commands.
#pragma once

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

#include "mudbin/core/fd.hpp"

namespace jibe::util {

// `below` (relative) under `trusted`, each missing part created. `trusted` may contain links,
// they are the user's; `below` may not. Every part of `below` is ours and private (0700).
[[nodiscard]] std::expected<::mud::OwnedFd, std::string> open_private_dir(const std::filesystem::path& trusted,
                                                                          const std::filesystem::path& below);
// Where a descriptor's folder is now, links resolved.
[[nodiscard]] std::filesystem::path path_of(const ::mud::OwnedFd& dir);

// Remove everything in `dir`. The depth of the content does not matter. False = something is left.
bool empty_dir(int dir);

// Lock an existing folder until the descriptor closes. Invalid when there is no such folder
// (any more). The lock is what tells another jibe that a folder is in use: a pid means
// nothing across containers.
[[nodiscard]] ::mud::OwnedFd hold_dir(int at, const char* name);

class HeldDir {
  public:
    // A new folder `name` in `parent`, held for as long as this object lives.
    [[nodiscard]] static std::expected<HeldDir, std::string> create(const ::mud::OwnedFd& parent, std::string name);

    HeldDir(HeldDir&&) noexcept = default;
    HeldDir& operator=(HeldDir&&) = delete;
    ~HeldDir();

    [[nodiscard]] int fd() const { return self_.get(); }
    [[nodiscard]] std::filesystem::path path() const { return path_of(self_); }

  private:
    HeldDir(::mud::OwnedFd parent, ::mud::OwnedFd self, std::string name)
        : parent_(std::move(parent)), self_(std::move(self)), name_(std::move(name)) {}
    ::mud::OwnedFd parent_, self_;   // the lock is on self_
    std::string name_;
};

// Remove the folders in `parent` that `abandoned` names and nobody holds. One whose lock cannot
// be asked for (a network home) stays.
void sweep_held_dirs(const ::mud::OwnedFd& parent, bool (*abandoned)(std::string_view name));

}  // namespace jibe::util
