// SPDX-License-Identifier: MIT
// Secrets that appear mid-session: followed by identity, hidden by a mount.
//
// The tree every command runs in carries a mask for each secret that existed when the session
// started. For a later one jibe asks the session's masker (mud::Masker) to put a mask there,
// before each command starts; commands already running get it too. Nothing beside the secret changes.
//
// A command can rename or hard-link a secret before it is hidden, so jibe holds an O_PATH handle on
// each such file: it cannot read through it, and the kernel keeps its path up to date. A hard link
// is a name the handle does not follow, but the link count tells that one exists, and only then is
// the workspace walked to find it. When a secret cannot be hidden, no command runs.
//
// Not covered: what a command read, opened or copied before the mask, a copy made outside the
// sandbox, and a secret renamed before this jibe started.
#pragma once

#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "mudbin/core/fd.hpp"

namespace jibe::tools::util {

struct FileId {
    ::dev_t dev{};
    ::ino_t ino{};
    friend bool operator==(const FileId&, const FileId&) = default;
};

// What became of one name of a secret in a command tree; over several trees the worst, which is last.
enum class Cover : std::uint8_t {
    already,   // a mask is there, or over a folder above it
    absent,    // no command sees this path
    now,       // jibe just had one put there
    moving,    // another file is there by now: look again
    closed,    // in a folder that jibe may not enter
    failed,    // the masker refused or is gone
};

class HeldSecrets {
  public:
    static constexpr std::size_t kMaxHandles = 4096;
    using CoverName = std::function_ref<Cover(const std::string& path, FileId)>;

    explicit HeldSecrets(std::size_t max_handles = kMaxHandles) : max_(max_handles) {}

    // Covers every name of each file ever named, until a whole look finds nothing left to cover.
    [[nodiscard]] std::expected<void, std::string> hide(const std::filesystem::path& workspace,
                                                        const std::vector<std::string>& named, CoverName cover);
    // Is this path (links followed) one of the held files?
    [[nodiscard]] bool holds(const std::filesystem::path& path) const;
    // Is `name` in this folder one of theirs?
    [[nodiscard]] bool empty() const { return files_.empty(); }
    [[nodiscard]] bool holds_name(FileId folder, std::string_view name) const;

  private:
    struct Name {
        ::mud::OwnedFd fd;
        bool covered{false};
    };
    struct File {
        FileId id;
        std::vector<Name> names;         // never empty; one per hard link known
        ::nlink_t walked_links{0};       // the last walk's view: skip it while these
        std::size_t walked_known{0};     // two have not changed
    };
    [[nodiscard]] std::size_t handles() const;
    void hold(const std::filesystem::path& path);
    bool find_links(File& f, const std::filesystem::path& workspace);   // false: a folder was closed to us

    std::vector<File> files_;
    std::size_t max_;
    bool missed_{false};   // this look found a name it could not hold
};

// -- This process's, from any thread --

// The session's masker (its socket), once, at startup.
void adopt_masker(::mud::OwnedFd socket);
// Hides them in each of these command trees (mudbin_backend::open_in_tree).
[[nodiscard]] std::expected<void, std::string> hide_secrets(const std::filesystem::path& workspace,
                                                            const std::vector<std::string>& named,
                                                            const std::vector<int>& trees);
[[nodiscard]] bool any_held_secret();
[[nodiscard]] bool is_held_secret(const std::filesystem::path& path);
[[nodiscard]] bool is_held_name(int folder, const std::string& name);
// Is this descriptor a mask: an empty file or folder, dated 1970, that is a mount?
[[nodiscard]] bool is_mask(int fd);

}  // namespace jibe::tools::util
