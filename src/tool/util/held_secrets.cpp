// SPDX-License-Identifier: MIT
// Secrets followed by identity: see the header.

#include "jibe/tool/util/held_secrets.hpp"

#include "jibe/tool/util/sandbox_mudbin.hpp"   // open_in_tree
#include "jibe/util/closed_folders.hpp"
#include "jibe/util/logx.hpp"

#include <maya/runtime.hpp>

#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <format>
#include <optional>
#include <utility>

#include "mudbin/plan/masker.hpp"

namespace jibe::tools::util {

namespace fs = std::filesystem;

namespace {

[[nodiscard]] FileId id_of(const struct ::stat& st) { return {st.st_dev, st.st_ino}; }

[[nodiscard]] std::optional<FileId> id_at(const fs::path& p) {
    struct ::stat st{};
    return ::lstat(p.c_str(), &st) == 0 ? std::optional{id_of(st)} : std::nullopt;
}

// Where the handle's name is now; nullopt once that name is gone.
[[nodiscard]] std::optional<std::string> path_of(const ::mud::OwnedFd& fd, FileId id) {
    std::error_code ec;
    auto p = fs::read_symlink("/proc/self/fd/" + std::to_string(fd.get()), ec);
    if (ec) return std::nullopt;
    // A removed name reads "<path> (deleted)", which may also be a real file's name: ask the path.
    if (const auto now = id_at(p)) return *now == id ? std::optional{std::move(p).string()} : std::nullopt;
    // Only an absent name is gone. In a folder we may not enter (chmod 000) it is still there,
    // for whoever opens the folder again.
    if (errno == ENOENT || errno == ENOTDIR) return std::nullopt;
    return std::move(p).string();
}

[[nodiscard]] ::mud::OwnedFd open_handle(const fs::path& p) {
    return ::mud::OwnedFd{::open(p.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC)};
}

[[nodiscard]] bool under_mask(int tree, const fs::path& path) {
    for (auto p = path.parent_path(); p.has_relative_path(); p = p.parent_path()) {
        const ::mud::OwnedFd fd{sandbox::mudbin_backend::open_in_tree(tree, p.string())};
        if (fd.valid()) return is_mask(fd.get());   // the deepest folder we can still open
    }
    return false;
}

// One name of a secret, in one tree.
[[nodiscard]] Cover cover_in_tree(::mud::Masker& masker, int tree, const std::string& path, FileId id) {
    const auto open = [&] { return ::mud::OwnedFd{sandbox::mudbin_backend::open_in_tree(tree, path)}; };
    const auto fd = open();
    if (!fd.valid()) {
        if (errno == EACCES) return under_mask(tree, path) ? Cover::already : Cover::closed;
        const bool nothing = errno == ENOENT || errno == ENOTDIR;
        if (id_at(path) != id) return Cover::moving;
        return nothing ? Cover::absent : Cover::failed;
    }
    if (is_mask(fd.get())) return Cover::already;
    struct ::stat st{};
    if (::fstat(fd.get(), &st) != 0) return Cover::failed;
    if (id_of(st) != id) return Cover::moving;
    if (const auto put = masker.mask(fd.borrow()); !put) {
        if (put.error().sys_errno == ENOENT) return Cover::moving;   // deleted meanwhile, as tests do with their keys
        AGT_LOG(Tool, Warn, "sandbox.secret.unmasked", "path={} {} ({})", path, put.error().mechanism,
                std::strerror(put.error().sys_errno));
        return Cover::failed;
    }
    const auto now = open();
    return now.valid() && is_mask(now.get()) ? Cover::now : Cover::moving;
}

}  // namespace

std::size_t HeldSecrets::handles() const {
    std::size_t n = 0;
    for (const auto& f : files_) n += f.names.size();
    return n;
}

bool HeldSecrets::holds(const fs::path& path) const {
    struct ::stat st{};
    return ::stat(path.c_str(), &st) == 0 && std::ranges::contains(files_, id_of(st), &File::id);
}

bool HeldSecrets::holds_name(FileId folder, std::string_view name) const {
    return std::ranges::any_of(files_, [&](const File& f) {
        return std::ranges::any_of(f.names, [&](const Name& n) {
            const auto p = path_of(n.fd, f.id);
            if (!p || fs::path{*p}.filename() != name) return false;
            return id_at(fs::path{*p}.parent_path()) == folder;
        });
    });
}

void HeldSecrets::hold(const fs::path& path) {
    auto fd = open_handle(path);
    struct ::stat st{};
    if (!fd.valid()) {   // not there, or closed to us: nothing to follow
        missed_ = missed_ || (errno != ENOENT && errno != ENOTDIR && errno != EACCES);
        return;
    }
    if (::fstat(fd.get(), &st) != 0) { missed_ = true; return; }
    if (std::ranges::contains(files_, id_of(st), &File::id)) return;
    if (handles() >= max_) {
        AGT_LOG(Tool, Warn, "sandbox.secret.unheld", "path={} reason=too-many", path.string());
        missed_ = true;
        return;
    }
    File f{.id = id_of(st)};
    f.names.push_back({.fd = std::move(fd)});
    files_.push_back(std::move(f));
}

bool HeldSecrets::find_links(File& f, const fs::path& workspace) {
    std::vector<std::string> known;
    for (const auto& n : f.names)
        if (auto p = path_of(n.fd, f.id)) known.push_back(std::move(*p));
    bool saw_all = true;
    std::error_code ec;
    fs::recursive_directory_iterator it{workspace, fs::directory_options::skip_permission_denied, ec};
    for (; !ec && it != fs::recursive_directory_iterator{}; it.increment(ec)) {
        std::error_code type_ec;
        if (it->is_symlink(type_ec)) continue;
        if (it->is_directory(type_ec)) {
            saw_all = saw_all && ::faccessat(AT_FDCWD, it->path().c_str(), R_OK | X_OK, AT_EACCESS) == 0;
            continue;
        }
        if (!it->is_regular_file(type_ec)) continue;
        if (id_at(it->path()) != f.id) continue;
        if (std::ranges::contains(known, it->path().string())) continue;
        if (handles() >= max_) { missed_ = true; break; }
        if (auto fd = open_handle(it->path()); fd.valid()) f.names.push_back({.fd = std::move(fd)});
        else missed_ = missed_ || errno != ENOENT;
    }
    return saw_all && !ec;
}

std::expected<void, std::string> HeldSecrets::hide(const fs::path& workspace, const std::vector<std::string>& named,
                                                   CoverName cover) {
    missed_ = false;
    for (const auto& n : named) hold(n);

    // A command that is still running may rename or link while the masks go on. Once every name has
    // one it can do neither, so a look that covers nothing new is the last.
    constexpr int kLooks = 16;
    for (int look = 0; look < kLooks; ++look) {
        bool again = false;
        std::optional<std::string> error;
        std::erase_if(files_, [&](File& f) {
            struct ::stat st{};
            if (::fstat(f.names.front().fd.get(), &st) != 0 || st.st_nlink == 0) return true;   // the file is gone
            const auto live = [&] {
                return static_cast<std::size_t>(
                    std::ranges::count_if(f.names, [&](const Name& n) { return path_of(n.fd, f.id).has_value(); }));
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
                const auto path = path_of(f.names[i].fd, f.id);
                if (!path) {
                    if (f.names.size() > 1) f.names.erase(f.names.begin() + static_cast<std::ptrdiff_t>(i));
                    continue;
                }
                const Cover c = cover(*path, f.id);
                switch (c) {
                    case Cover::already: f.names[i].covered = true; break;
                    case Cover::now: f.names[i].covered = again = true; break;
                    case Cover::moving: again = true; break;
                    case Cover::absent: break;
                    // A folder closed after the mask was put: the mask is still there.
                    case Cover::closed:
                        if (!f.names[i].covered) error = std::format("jibe may not enter the folder of the secret file '{}'", *path);
                        break;
                    case Cover::failed: error = std::format("the secret file '{}' could not be hidden", *path); break;
                }
            }
            return false;
        });
        if (missed_)
            return std::unexpected(std::format("more secret files appeared since this session started than jibe can follow ({})",
                                               handles()));
        if (error) return std::unexpected(std::move(*error));
        if (!again) return {};
    }
    return std::unexpected("a secret file is being moved or linked again and again by another command");
}

namespace {
// Half of what this process may open at most: the rest of jibe needs files too.
std::size_t handle_limit() {
    struct ::rlimit r{};
    if (::getrlimit(RLIMIT_NOFILE, &r) != 0 || r.rlim_cur == RLIM_INFINITY) return HeldSecrets::kMaxHandles;
    return std::min<std::size_t>(HeldSecrets::kMaxHandles, r.rlim_cur / 2);
}
struct Held {
    HeldSecrets files{handle_limit()};
    ::mud::Masker masker{::mud::OwnedFd{}};
};
maya::cell<Held>& held() {
    static maya::cell<Held> h;
    return h;
}
}  // namespace

bool is_mask(int fd) {
    struct statx sx{};
    return ::statx(fd, "", AT_EMPTY_PATH, STATX_TYPE | STATX_SIZE | STATX_MTIME, &sx) == 0
        && (sx.stx_attributes & STATX_ATTR_MOUNT_ROOT) && sx.stx_mtime.tv_sec == 0
        && (S_ISDIR(sx.stx_mode) || (S_ISREG(sx.stx_mode) && sx.stx_size == 0));
}

void adopt_masker(::mud::OwnedFd socket) {
    held().with([](Held& h, int fd) { h.masker = ::mud::Masker{::mud::OwnedFd{fd}}; }, socket.release());
}

std::expected<void, std::string> hide_secrets(const fs::path& workspace, const std::vector<std::string>& named,
                                              const std::vector<int>& trees) {
    const ::jibe::util::LookIntoClosed look;
    return held().with(
        [](Held& h, std::string ws, std::vector<std::string> n, std::vector<int> ts) {
            return h.files.hide(ws, n, [&](const std::string& p, FileId id) {
                Cover worst = Cover::already;
                for (const int t : ts) worst = std::max(worst, cover_in_tree(h.masker, t, p, id));
                return worst;
            });
        },
        workspace.string(), named, trees);
}

bool any_held_secret() {
    return held().read([](const Held& h) { return !h.files.empty(); });
}

bool is_held_secret(const fs::path& path) {
    return held().read([](const Held& h, std::string p) { return h.files.holds(p); }, path.string());
}

bool is_held_name(int folder, const std::string& name) {
    struct ::stat st{};
    if (::fstat(folder, &st) != 0) return false;
    return held().read([](const Held& h, FileId f, std::string n) { return h.files.holds_name(f, n); }, id_of(st), name);
}

}  // namespace jibe::tools::util
