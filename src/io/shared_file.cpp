// src/io/shared_file.cpp — see include/jibe/io/shared_file.hpp

#include <maya/core/target.hpp>
#include "jibe/io/shared_file.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <functional>
#include <set>
#include <string>

#include "jibe/util/logx.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace jibe::persistence {

namespace fs = std::filesystem;

namespace {

// Log a degrade ONCE per file: a lock that can't be taken now can't be taken
// on the next save either, and a line per save would bury the log.
// A snapshot, not a lock: this runs inside a lane's body.
bool first_failure_for(const std::string& path) {
    static maya::snapshot<std::set<std::string>> seen;
    if (seen.load()->count(path)) return false;
    const auto after = seen.update([](const std::set<std::string>& s, const std::string& p) {
        auto out = s;
        out.insert(p);
        return out;
    }, path);
    return after->count(path) == 1;
}

// A temp name no other writer can pick: pid + a process-wide counter. Same
// directory as the target, so the rename stays on one filesystem.
fs::path temp_for(const fs::path& target) {
    static maya::snapshot<unsigned long long> seq{0ull};
    const auto n = *seq.update([](const unsigned long long& v) { return v + 1; });
    const unsigned long pid = static_cast<unsigned long>(::getpid());
    fs::path t = target;
    t += ".tmp." + std::to_string(pid) + "." + std::to_string(n);
    return t;
}

bool write_all(int fd, const char* p, std::size_t n) {
    while (n > 0) {
        const ssize_t w = ::write(fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return false;
        p += w;
        n -= static_cast<std::size_t>(w);
    }
    return true;
}

bool sync_fd(int fd) {
    return ::fdatasync(fd) == 0;
}

void sync_dir(const fs::path& dir) {
    if (dir.empty()) return;
    const int d = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (d >= 0) { (void)::fsync(d); ::close(d); }
}

int open_new(const fs::path& p, unsigned mode, bool append) {
    const int flags = O_WRONLY | O_CREAT | O_CLOEXEC | (append ? O_APPEND : O_EXCL);
    int fd;
    do { fd = ::open(p.c_str(), flags, static_cast<mode_t>(mode)); }
    while (fd < 0 && errno == EINTR);
    return fd;
}

void close_fd(int fd) {
    ::close(fd);
}

bool publish(const fs::path& tmp, const fs::path& target) {
    return ::rename(tmp.c_str(), target.c_str()) == 0;
}

}  // namespace

namespace detail {
std::optional<maya::platform::native_file_lock> acquire_cross(const std::string& t) {
    auto got = maya::platform::acquire_within<maya::platform::native_file_lock>(t, kSharedFileWait);
    if (got && *got) return std::move(**got);
    if (first_failure_for(t)) {
        if (got)
            AGT_LOG(Persist, Warn, "shared_file.busy",
                    "file={} another jibe held its lock past {} ms; going on "
                    "with the in-process guarantee only",
                    t, kSharedFileWait.count());
        else
            AGT_LOG(Persist, Warn, "shared_file.degraded",
                    "file={} err={} — in-process guarantee only; a second "
                    "jibe instance can interleave on this file",
                    t, got.error().what);
    }
    return std::nullopt;
}
}  // namespace detail

FileLocks::FileLocks(std::vector<fs::path> files) {
    std::vector<std::string> keys;
    for (auto& f : files)
        if (!f.empty()) keys.push_back(f.lexically_normal().string());
    std::ranges::sort(keys);
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    for (const auto& k : keys) {
        if (auto l = detail::acquire_cross(k)) held_.push_back(std::move(*l));
        else all_ = false;
    }
}

bool write_atomic(Io, const fs::path& target, std::string_view bytes, WriteOptions o) {
    std::error_code ec;
    if (const auto dir = target.parent_path(); !dir.empty()) fs::create_directories(dir, ec);

    unsigned mode = o.mode;
    if (o.keep_mode) {
        struct stat st{};
        if (::stat(target.c_str(), &st) == 0) mode = st.st_mode & 07777;
    }

    const fs::path tmp = temp_for(target);
    const int fd = open_new(tmp, mode, /*append=*/false);
    if (fd < 0) return false;
    // O_CREAT's mode is masked by the umask; a kept mode must be exact.
    if (o.keep_mode) (void)::fchmod(fd, static_cast<mode_t>(mode));

    bool ok = write_all(fd, bytes.data(), bytes.size());
    if (ok && o.durability == Durability::Durable) ok = sync_fd(fd);
    close_fd(fd);
    if (ok) ok = publish(tmp, target);
    if (!ok) {
        fs::remove(tmp, ec);
        return false;
    }
    if (o.durability == Durability::Durable) sync_dir(target.parent_path());
    return true;
}

bool append_atomic(Io, const fs::path& target, std::string_view bytes,
                   Durability d, unsigned mode) {
    std::error_code ec;
    if (const auto dir = target.parent_path(); !dir.empty()) fs::create_directories(dir, ec);
    const int fd = open_new(target, mode, /*append=*/true);
    if (fd < 0) return false;
    bool ok = write_all(fd, bytes.data(), bytes.size());
    if (ok && d == Durability::Durable) ok = sync_fd(fd);
    close_fd(fd);
    return ok;
}

Lane& small_files_lane() {
    static Lane l;
    return l;
}

LaneOf<lock_levels::cred_file>& cred_lane(const fs::path& file) {
    // Fixed slots, chosen by the file name: no allocation, no lock to find
    // one (this runs inside other lock bodies). The same file always maps to
    // the same slot, which is all correctness needs; distinct files almost
    // always land apart, so one provider's refresh rarely waits on another's.
    static std::array<LaneOf<lock_levels::cred_file>, 16> lanes;
    return lanes[std::hash<std::string>{}(file.filename().string()) % lanes.size()];
}

std::optional<std::string> peek_file(const fs::path& p) { return read_file(IoAccess::grant(), p); }

namespace detail {
bool write_in_section(const std::string& target, const std::string& bytes, WriteOptions o) {
    return write_atomic(IoAccess::grant(), target, bytes, o);
}
bool append_in_section(const std::string& target, const std::string& bytes, Durability d,
                       unsigned mode) {
    return append_atomic(IoAccess::grant(), target, bytes, d, mode);
}
bool create_in_section(const std::string& target, const std::string& bytes, unsigned mode) {
    return create_exclusive(IoAccess::grant(), target, bytes, mode);
}
}  // namespace detail

bool create_exclusive(Io io, const fs::path& target, std::string_view bytes, unsigned mode) {
    std::error_code ec;
    if (const auto dir = target.parent_path(); !dir.empty()) fs::create_directories(dir, ec);
    const fs::path tmp = temp_for(target);
    const int fd = open_new(tmp, mode, /*append=*/false);
    if (fd < 0) return false;
    bool ok = write_all(fd, bytes.data(), bytes.size()) && sync_fd(fd);
    close_fd(fd);
    if (ok) {
        ok = ::link(tmp.c_str(), target.c_str()) == 0;
        // FAT, some FUSE and SMB mounts have no hard links. Fall back to an
        // exclusive create of the target itself: still first-wins, and only a
        // crash mid-write (a torn file) is possible, not two winners.
        if (!ok && (errno == EPERM || errno == ENOTSUP || errno == EOPNOTSUPP
                    || errno == ENOSYS || errno == EMLINK)) {
            const int t = open_new(target, mode, /*append=*/false);
            if (t >= 0) {
                ok = write_all(t, bytes.data(), bytes.size()) && sync_fd(t);
                close_fd(t);
                if (!ok) fs::remove(target, ec);
            }
        }
    }
    fs::remove(tmp, ec);
    if (ok) sync_dir(target.parent_path());
    (void)io;
    return ok;
}

std::optional<std::uint64_t> append_record(Io, const fs::path& target, std::string_view bytes,
                                           Durability d) {
    std::error_code ec;
    if (const auto dir = target.parent_path(); !dir.empty()) fs::create_directories(dir, ec);
    const int fd = open_new(target, 0644, /*append=*/true);
    if (fd < 0) return std::nullopt;
    bool ok = write_all(fd, bytes.data(), bytes.size());
    if (ok && d == Durability::Durable) ok = sync_fd(fd);
    const off_t end = ok ? ::lseek(fd, 0, SEEK_CUR) : -1;
    close_fd(fd);
    if (!ok || end < static_cast<long long>(bytes.size())) return std::nullopt;
    return static_cast<std::uint64_t>(end) - bytes.size();
}

std::optional<std::string> read_file(Io, const fs::path& p) {
    FILE* f = std::fopen(p.c_str(), "rb");
    if (!f) {
        if (errno != ENOENT)
            AGT_LOG(Persist, Debug, "shared_file.read", "file={} err={}",
                    p.string(), std::strerror(errno));
        return std::nullopt;
    }
    std::string out;
    char buf[1 << 16];
    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) out.append(buf, n);
    const bool bad = std::ferror(f) != 0;
    std::fclose(f);
    if (bad) return std::nullopt;
    return out;
}

}  // namespace jibe::persistence
