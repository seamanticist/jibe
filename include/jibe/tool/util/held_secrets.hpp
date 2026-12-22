// SPDX-License-Identifier: MIT
// Secrets followed by identity, not by name.
//
// A secret that appears mid-session is denied by path, and a command may rename it to
// a path nobody denies. Landlock still refuses it to that command, but the next one is
// compiled from names. So jibe holds an O_PATH handle on each such file: it cannot read
// through it, and the kernel keeps its current path up to date across renames and moves
// of its parents. A hard link is a name the handle does not follow, but the link count
// tells that one exists, and only then is the workspace walked to find it.
//
// Not covered: a command already running when the secret appears, a copy made outside
// the sandbox, and a secret renamed before this jibe started.
#pragma once

#include <sys/stat.h>

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "mudbin/core/fd.hpp"

namespace jibe::tools::util {

class HeldSecrets {
  public:
    static constexpr std::size_t kMaxFiles = 256;   // open handles; past it a file is denied by name only

    // Every path to deny now: `named`, and wherever the files ever named are today.
    [[nodiscard]] std::vector<std::string> follow(const std::filesystem::path& workspace,
                                                  const std::vector<std::string>& named);
    // Is this path (links followed) one of the held files?
    [[nodiscard]] bool holds(const std::filesystem::path& path) const;

  private:
    struct File {
        ::dev_t dev{};
        ::ino_t ino{};
        std::vector<::mud::OwnedFd> names;   // never empty; one per hard link known
        ::nlink_t walked_links{0};           // the last walk's view: skip it while these
        std::size_t walked_known{0};         // two have not changed
    };
    [[nodiscard]] File* find(const struct ::stat& st);
    void hold(const std::filesystem::path& path);
    bool find_links(File& f, const std::filesystem::path& workspace);   // false: a folder was closed to us

    std::vector<File> files_;
};

// This process's held secrets, from any thread.
[[nodiscard]] std::vector<std::string> follow_secrets(const std::filesystem::path& workspace,
                                                      const std::vector<std::string>& named);
[[nodiscard]] bool is_held_secret(const std::filesystem::path& path);

}  // namespace jibe::tools::util
