// SPDX-License-Identifier: MIT
// A folder that belongs to one running jibe: see the header.

#include "jibe/util/held_dir.hpp"

#include <cerrno>
#include <cstring>
#include <format>
#include <memory>
#include <utility>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace jibe::util {

namespace fs = std::filesystem;

namespace {

constexpr int kDirFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;

struct CloseDir {
    void operator()(DIR* d) const noexcept { ::closedir(d); }
};
using Listing = std::unique_ptr<DIR, CloseDir>;

// `dir`'s entries, over a descriptor of their own (reading moves its offset).
[[nodiscard]] Listing list(int dir) {
    ::mud::OwnedFd fd{::openat(dir, ".", kDirFlags)};
    if (!fd.valid()) return {};
    Listing d{::fdopendir(fd.get())};
    if (d) (void)fd.release();
    return d;
}

// The next entry that is not . or .., or nullptr.
[[nodiscard]] const char* next(const Listing& d) {
    while (const dirent* e = ::readdir(d.get()))
        if (std::strcmp(e->d_name, ".") != 0 && std::strcmp(e->d_name, "..") != 0) return e->d_name;
    return nullptr;
}

}  // namespace

std::expected<::mud::OwnedFd, std::string> open_private_dir(const fs::path& trusted, const fs::path& below) {
    std::error_code ec;
    fs::create_directories(trusted, ec);
    ::mud::OwnedFd at{::open(trusted.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    fs::path walked = trusted;
    if (!at.valid()) return std::unexpected(std::format("{}: {}", walked.string(), std::strerror(errno)));
    for (const auto& part : below) {
        walked /= part;
        if (::mkdirat(at.get(), part.c_str(), 0700) != 0 && errno != EEXIST)
            return std::unexpected(std::format("{}: {}", walked.string(), std::strerror(errno)));
        ::mud::OwnedFd in{::openat(at.get(), part.c_str(), kDirFlags)};
        if (!in.valid())
            return std::unexpected(std::format("{}: {}", walked.string(),
                                               errno == ELOOP || errno == ENOTDIR ? "not a folder, or a link to one"
                                                                                  : std::strerror(errno)));
        struct ::stat st{};
        if (::fstat(in.get(), &st) != 0 || st.st_uid != ::geteuid())
            return std::unexpected(std::format("{}: it belongs to another user", walked.string()));
        if ((st.st_mode & 07777) != 0700 && ::fchmod(in.get(), 0700) != 0)
            return std::unexpected(std::format("{}: {}", walked.string(), std::strerror(errno)));
        at = std::move(in);
    }
    return at;
}

fs::path path_of(const ::mud::OwnedFd& dir) {
    std::error_code ec;
    return fs::read_symlink("/proc/self/fd/" + std::to_string(dir.get()), ec);
}

bool empty_dir(int dir) {
    // Subfolders are moved up into `dir` instead of descended into, so neither the stack
    // nor the open files grow with the depth.
    unsigned long moved = 0;
    for (bool progress = true; progress;) {
        progress = false;
        const Listing top = list(dir);
        if (!top) return false;
        while (const char* name = next(top)) {
            if (::unlinkat(dir, name, 0) == 0) { progress = true; continue; }
            (void)::fchmodat(dir, name, 0700, AT_SYMLINK_NOFOLLOW);   // a read-only one (a Go module cache)
            const ::mud::OwnedFd sub{::openat(dir, name, kDirFlags)};
            if (!sub.valid()) continue;
            if (const Listing inner = list(sub.get()))
                while (const char* child = next(inner)) {
                    if (::unlinkat(sub.get(), child, 0) == 0) continue;
                    (void)::fchmodat(sub.get(), child, 0700, AT_SYMLINK_NOFOLLOW);
                    std::string up;
                    do up = std::format(".up-{}", moved++);
                    while (::renameat2(sub.get(), child, dir, up.c_str(), RENAME_NOREPLACE) != 0 && errno == EEXIST);
                }
            if (::unlinkat(dir, name, AT_REMOVEDIR) == 0) progress = true;
        }
    }
    const Listing left = list(dir);
    return left && next(left) == nullptr;
}

::mud::OwnedFd hold_dir(int at, const char* name) {
    ::mud::OwnedFd dir{::openat(at, name, kDirFlags)};
    if (!dir.valid()) return dir;
    while (::flock(dir.get(), LOCK_SH) != 0 && errno == EINTR) {}   // no locks here: no sweep gets one either
    struct ::stat st{};
    // A sweep that had the lock first has removed the folder.
    return ::fstat(dir.get(), &st) == 0 && st.st_nlink > 0 ? std::move(dir) : ::mud::OwnedFd{};
}

std::expected<HeldDir, std::string> HeldDir::create(const ::mud::OwnedFd& parent, std::string name) {
    // A sweep may take the folder between mkdir and the lock: then it is gone, and we make it again.
    for (int tries = 0; tries < 8; ++tries) {
        if (::mkdirat(parent.get(), name.c_str(), 0700) != 0)
            return std::unexpected(std::format("{}: {}", (path_of(parent) / name).string(), std::strerror(errno)));
        ::mud::OwnedFd self = hold_dir(parent.get(), name.c_str());
        if (!self.valid()) continue;
        ::mud::OwnedFd up{::fcntl(parent.get(), F_DUPFD_CLOEXEC, 0)};
        if (!up.valid()) return std::unexpected(std::string{std::strerror(errno)});
        return HeldDir{std::move(up), std::move(self), std::move(name)};
    }
    return std::unexpected(std::format("{}: it keeps disappearing", (path_of(parent) / name).string()));
}

HeldDir::~HeldDir() {
    if (!self_.valid()) return;   // moved from
    (void)empty_dir(self_.get());
    // Not an entry that took its name since: rmdir only takes an empty folder, never a link.
    (void)::unlinkat(parent_.get(), name_.c_str(), AT_REMOVEDIR);
}

void sweep_held_dirs(const ::mud::OwnedFd& parent, bool (*abandoned)(std::string_view)) {
    std::vector<std::string> names;
    if (const Listing d = list(parent.get()))
        while (const char* name = next(d))
            if (abandoned(name)) names.emplace_back(name);
    for (const auto& name : names) {
        const ::mud::OwnedFd dir{::openat(parent.get(), name.c_str(), kDirFlags)};
        if (!dir.valid() || ::flock(dir.get(), LOCK_EX | LOCK_NB) != 0) continue;
        (void)empty_dir(dir.get());
        (void)::unlinkat(parent.get(), name.c_str(), AT_REMOVEDIR);
    }
}

}  // namespace jibe::util
