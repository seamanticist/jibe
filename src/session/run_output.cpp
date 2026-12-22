// SPDX-License-Identifier: MIT
// `jibe run -o FILE`: see the header.

#include "jibe/session/run_output.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <format>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace jibe::session {

namespace fs = std::filesystem;

std::expected<RunOutput, std::string> RunOutput::open(const fs::path& file) {
    std::error_code ec;
    const fs::path abs = fs::absolute(file, ec).lexically_normal();
    if (ec || !abs.has_filename()) return std::unexpected(std::format("{}: not a file name", file.string()));
    fs::create_directories(abs.parent_path(), ec);
    ::mud::OwnedFd dir{::open(abs.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (!dir.valid()) return std::unexpected(std::format("{}: {}", abs.parent_path().string(), std::strerror(errno)));
    return RunOutput{std::move(dir), abs};
}

std::expected<void, std::string> RunOutput::write(std::string_view body) const {
    const std::string leaf = file_.filename().string();
    const auto fail = [&] { return std::unexpected(std::format("{}: {}", file_.string(), std::strerror(errno))); };
    struct ::stat was{};
    const bool keep = ::fstatat(dir_.get(), leaf.c_str(), &was, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(was.st_mode);

    const std::string tmp = std::format("{}.tmp.{}", leaf, ::getpid());
    (void)::unlinkat(dir_.get(), tmp.c_str(), 0);
    const ::mud::OwnedFd out{::openat(dir_.get(), tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600)};
    if (!out.valid()) return fail();
    bool ok = !keep || ::fchmod(out.get(), was.st_mode & 0777) == 0;
    while (ok && !body.empty()) {
        const ssize_t n = ::write(out.get(), body.data(), body.size());
        if (n < 0 && errno == EINTR) continue;
        ok = n > 0;
        if (ok) body.remove_prefix(static_cast<std::size_t>(n));
    }
    if (!ok || ::renameat(dir_.get(), tmp.c_str(), dir_.get(), leaf.c_str()) != 0) {
        const auto e = fail();
        (void)::unlinkat(dir_.get(), tmp.c_str(), 0);
        return e;
    }
    struct ::stat opened{}, now{};
    if (::fstat(dir_.get(), &opened) != 0 || ::stat(file_.parent_path().c_str(), &now) != 0
        || opened.st_dev != now.st_dev || opened.st_ino != now.st_ino)
        return std::unexpected(std::format("{}: its folder was moved or replaced during the run; the result is where the "
                                           "folder went", file_.string()));
    return {};
}

std::optional<std::string> read_plain_file(int dir, const char* name) {
    const ::mud::OwnedFd fd{::openat(dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)};
    struct ::stat st{};
    if (!fd.valid() || ::fstat(fd.get(), &st) != 0 || !S_ISREG(st.st_mode)) return std::nullopt;
    std::string out;
    char buf[1 << 16];
    for (;;) {
        const ssize_t n = ::read(fd.get(), buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return std::nullopt;
        if (n == 0) return out;
        out.append(buf, static_cast<std::size_t>(n));
    }
}

}  // namespace jibe::session
