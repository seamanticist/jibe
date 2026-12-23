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
// Between here and the command's start another command can rename things again, so the
// identities of the file and of every folder above it go along (Followed::nodes): no rule
// that lets a command read may land on one. When a secret cannot be followed, no command runs.
//
// Not covered: a command already running when the secret appears, a copy made outside
// the sandbox, and a secret renamed before this jibe started.
#pragma once

#include <sys/stat.h>

#include <cstddef>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "mudbin/core/fd.hpp"
#include "mudbin/core/file_id.hpp"

namespace jibe::tools::util {

struct Followed {
    std::vector<std::string> paths;       // to deny now: what was named, and where those files are today
    std::vector<::mud::FileId> nodes;     // those files and every folder above them
};

class HeldSecrets {
  public:
    static constexpr std::size_t kMaxHandles = 4096;

    explicit HeldSecrets(std::size_t max_handles = kMaxHandles) : max_(max_handles) {}

    // The files ever named, as they are now. An error when one of them cannot be followed.
    [[nodiscard]] std::expected<Followed, std::string> follow(const std::filesystem::path& workspace,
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
    [[nodiscard]] std::size_t handles() const;
    void hold(const std::filesystem::path& path);
    bool find_links(File& f, const std::filesystem::path& workspace);   // false: a folder was closed to us

    std::vector<File> files_;
    std::size_t max_;
    bool missed_{false};   // this look found a name it could not hold
};

// This process's held secrets, from any thread.
[[nodiscard]] std::expected<Followed, std::string> follow_secrets(const std::filesystem::path& workspace,
                                                                  const std::vector<std::string>& named);
[[nodiscard]] bool is_held_secret(const std::filesystem::path& path);

}  // namespace jibe::tools::util
