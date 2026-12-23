// SPDX-License-Identifier: MIT
// Secrets followed by identity: see the header.

#include "jibe/tool/util/held_secrets.hpp"

#include "jibe/util/logx.hpp"

#include <maya/runtime.hpp>

#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <format>
#include <utility>

namespace jibe::tools::util {

namespace fs = std::filesystem;

namespace {

[[nodiscard]] bool same_file(const struct ::stat& a, ::dev_t dev, ::ino_t ino) {
    return a.st_dev == dev && a.st_ino == ino;
}

// Where the handle's name is now; nullopt once that name is gone.
[[nodiscard]] std::optional<std::string> path_of(const ::mud::OwnedFd& fd, ::dev_t dev, ::ino_t ino) {
    std::error_code ec;
    auto p = fs::read_symlink("/proc/self/fd/" + std::to_string(fd.get()), ec);
    if (ec) return std::nullopt;
    // A removed name reads "<path> (deleted)", which may also be a real file's name: ask the path.
    struct ::stat st{};
    if (::lstat(p.c_str(), &st) == 0) return same_file(st, dev, ino) ? std::optional{std::move(p).string()} : std::nullopt;
    // Only an absent name is gone. In a folder we may not enter (chmod 000) it is still there,
    // for whoever opens the folder again.
    if (errno == ENOENT || errno == ENOTDIR) return std::nullopt;
    return std::move(p).string();
}

[[nodiscard]] ::mud::OwnedFd open_handle(const fs::path& p) {
    return ::mud::OwnedFd{::open(p.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC)};
}

// Adds `path`'s identity and that of every folder above it. Each step starts from the folder just
// opened, so what is added really lies above the file. False: it ended at another file.
[[nodiscard]] bool add_nodes(const fs::path& path, ::dev_t dev, ::ino_t ino, std::vector<::mud::FileId>& out) {
    ::mud::OwnedFd at{::open("/", O_PATH | O_DIRECTORY | O_CLOEXEC)};
    struct ::stat st{};
    if (!at.valid() || ::fstat(at.get(), &st) != 0) return false;
    out.push_back({st.st_dev, st.st_ino});
    for (const auto& part : path.relative_path()) {
        ::mud::OwnedFd next{::openat(at.get(), part.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC)};
        // A closed folder (chmod 000): nothing below it can be listed for a command either.
        if (!next.valid()) return errno == EACCES;
        if (::fstat(next.get(), &st) != 0) return false;
        out.push_back({st.st_dev, st.st_ino});
        at = std::move(next);
    }
    return same_file(st, dev, ino);
}

// Where one name of the file is now, its nodes added. Another command may be moving it: look again.
enum class Look : std::uint8_t { found, gone, moving };
[[nodiscard]] Look look(const ::mud::OwnedFd& fd, ::dev_t dev, ::ino_t ino, Followed& out) {
    for (int tries = 0; tries < 16; ++tries) {
        auto p = path_of(fd, dev, ino);
        if (!p) return Look::gone;
        std::vector<::mud::FileId> nodes;
        if (!add_nodes(*p, dev, ino, nodes)) continue;
        out.nodes.insert(out.nodes.end(), nodes.begin(), nodes.end());
        out.paths.push_back(std::move(*p));
        return Look::found;
    }
    return Look::moving;
}

}  // namespace

std::size_t HeldSecrets::handles() const {
    std::size_t n = 0;
    for (const auto& f : files_) n += f.names.size();
    return n;
}

HeldSecrets::File* HeldSecrets::find(const struct ::stat& st) {
    const auto it = std::ranges::find_if(files_, [&](const File& f) { return same_file(st, f.dev, f.ino); });
    return it == files_.end() ? nullptr : &*it;
}

bool HeldSecrets::holds(const fs::path& path) const {
    struct ::stat st{};
    return ::stat(path.c_str(), &st) == 0
        && std::ranges::any_of(files_, [&](const File& f) { return same_file(st, f.dev, f.ino); });
}

void HeldSecrets::hold(const fs::path& path) {
    auto fd = open_handle(path);
    struct ::stat st{};
    if (!fd.valid()) {   // not there, or closed to us: nothing to follow
        missed_ = missed_ || (errno != ENOENT && errno != ENOTDIR && errno != EACCES);
        return;
    }
    if (::fstat(fd.get(), &st) != 0) { missed_ = true; return; }
    if (find(st)) return;
    if (handles() >= max_) {
        AGT_LOG(Tool, Warn, "sandbox.secret.unheld", "path={} reason=too-many", path.string());
        missed_ = true;
        return;
    }
    File f{.dev = st.st_dev, .ino = st.st_ino};
    f.names.push_back(std::move(fd));
    files_.push_back(std::move(f));
}

bool HeldSecrets::find_links(File& f, const fs::path& workspace) {
    std::vector<std::string> known;
    for (const auto& n : f.names)
        if (auto p = path_of(n, f.dev, f.ino)) known.push_back(std::move(*p));
    bool saw_all = true;
    std::error_code ec;
    fs::recursive_directory_iterator it{workspace, fs::directory_options::skip_permission_denied, ec};
    for (; !ec && it != fs::recursive_directory_iterator{}; it.increment(ec)) {
        std::error_code type_ec;
        if (it->is_symlink(type_ec)) continue;
        if (it->is_directory(type_ec)) {
            saw_all = saw_all && ::access(it->path().c_str(), R_OK | X_OK) == 0;
            continue;
        }
        if (!it->is_regular_file(type_ec)) continue;
        struct ::stat st{};
        if (::lstat(it->path().c_str(), &st) != 0 || !same_file(st, f.dev, f.ino)) continue;
        if (std::ranges::contains(known, it->path().string())) continue;
        if (handles() >= max_) { missed_ = true; break; }
        if (auto fd = open_handle(it->path()); fd.valid()) f.names.push_back(std::move(fd));
        else missed_ = missed_ || errno != ENOENT;
    }
    return saw_all && !ec;
}

std::expected<Followed, std::string> HeldSecrets::follow(const fs::path& workspace,
                                                         const std::vector<std::string>& named) {
    missed_ = false;
    bool moving = false;
    for (const auto& n : named) hold(n);

    Followed out{.paths = named, .nodes = {}};
    std::erase_if(files_, [&](File& f) {
        struct ::stat st{};
        if (::fstat(f.names.front().get(), &st) != 0 || st.st_nlink == 0) return true;   // the file is gone
        const auto live = [&] {
            return static_cast<std::size_t>(std::ranges::count_if(
                f.names, [&](const auto& n) { return path_of(n, f.dev, f.ino).has_value(); }));
        };
        const std::size_t known = live();
        // A directory's link count counts its subdirectories, and it cannot be hard-linked.
        if (S_ISREG(st.st_mode) && known < st.st_nlink && (f.walked_links != st.st_nlink || f.walked_known != known)) {
            // A folder that could not be entered may hold the missing name: look again next time.
            const bool saw_all = find_links(f, workspace);
            f.walked_links = saw_all ? st.st_nlink : 0;
            f.walked_known = live();
        }
        // Keep one handle even if its name is gone: it is what identifies the file.
        for (std::size_t i = f.names.size(); i-- > 0;) {
            switch (look(f.names[i], f.dev, f.ino, out)) {
                case Look::found: break;
                case Look::moving: moving = true; break;
                case Look::gone:
                    if (f.names.size() > 1) f.names.erase(f.names.begin() + static_cast<std::ptrdiff_t>(i));
                    else out.nodes.push_back({f.dev, f.ino});
                    break;
            }
        }
        return false;
    });
    if (missed_)
        return std::unexpected(std::format("more secret files appeared since this session started than jibe can follow ({})",
                                           handles()));
    if (moving) return std::unexpected("a secret file is being moved again and again by another command");
    const auto unique = [](auto& v) {
        std::ranges::sort(v);
        v.erase(std::ranges::unique(v).begin(), v.end());
    };
    unique(out.paths);
    unique(out.nodes);
    return out;
}

namespace {
// Half of what this process may open at most: the rest of jibe needs files too.
std::size_t handle_limit() {
    struct ::rlimit r{};
    if (::getrlimit(RLIMIT_NOFILE, &r) != 0 || r.rlim_cur == RLIM_INFINITY) return HeldSecrets::kMaxHandles;
    return std::min<std::size_t>(HeldSecrets::kMaxHandles, r.rlim_cur / 2);
}
maya::cell<HeldSecrets>& held() {
    static maya::cell<HeldSecrets> h{std::in_place, handle_limit()};
    return h;
}
}  // namespace

std::expected<Followed, std::string> follow_secrets(const fs::path& workspace, const std::vector<std::string>& named) {
    return held().with([](HeldSecrets& h, std::string ws, std::vector<std::string> n) { return h.follow(ws, n); },
                       workspace.string(), named);
}

bool is_held_secret(const fs::path& path) {
    return held().read([](const HeldSecrets& h, std::string p) { return h.holds(p); }, path.string());
}

}  // namespace jibe::tools::util
