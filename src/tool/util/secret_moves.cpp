// SPDX-License-Identifier: MIT
#include "jibe/tool/util/secret_moves.hpp"

#include "jibe/tool/util/held_secrets.hpp"
#include "jibe/tool/util/sandbox_mudbin.hpp"   // open_in_tree

#include <fcntl.h>
#include <linux/openat2.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <filesystem>
#include <string_view>
#include <utility>

namespace jibe::tools::util {

namespace fs = std::filesystem;

std::optional<MoveCall> move_call(std::uint32_t nr, const std::uint64_t args[6]) {
    const auto fd = [&](int i) { return static_cast<int>(static_cast<std::uint32_t>(args[i])); };
    const auto flags = [&](int i) { return static_cast<unsigned>(static_cast<std::uint32_t>(args[i])); };
    switch (nr) {
#ifdef SYS_unlink
        case SYS_unlink: return MoveCall{{AT_FDCWD, args[0]}, {}, 0};
        case SYS_rename: return MoveCall{{AT_FDCWD, args[0]}, MoveCall::At{AT_FDCWD, args[1]}, 0};
#endif
        case SYS_unlinkat: return flags(2) == 0 ? std::optional{MoveCall{{fd(0), args[1]}, {}, 0}} : std::nullopt;
#ifdef SYS_renameat
        case SYS_renameat: return MoveCall{{fd(0), args[1]}, MoveCall::At{fd(2), args[3]}, 0};
#endif
        case SYS_renameat2: return MoveCall{{fd(0), args[1]}, MoveCall::At{fd(2), args[3]}, flags(4)};
        default: return std::nullopt;
    }
}

std::span<const std::uint32_t> move_syscalls() {
    static constexpr std::uint32_t kCalls[] = {
#ifdef SYS_unlink
        SYS_unlink, SYS_rename,
#endif
#ifdef SYS_renameat
        SYS_renameat,
#endif
        SYS_unlinkat, SYS_renameat2,
    };
    return kCalls;
}

namespace {

// A string of the command's. Read page by page: the page after its end may not exist.
[[nodiscard]] std::optional<std::string> read_path(std::uint32_t pid, std::uint64_t at) {
    constexpr std::uint64_t kPage = 4096;
    std::string out;
    std::array<char, kPage> buf;
    while (out.size() < PATH_MAX) {
        const std::size_t want = kPage - at % kPage;
        const ::iovec mine{buf.data(), want}, theirs{reinterpret_cast<void*>(static_cast<std::uintptr_t>(at)), want};
        if (::process_vm_readv(static_cast<::pid_t>(pid), &mine, 1, &theirs, 1, 0) != static_cast<::ssize_t>(want))
            return std::nullopt;
        const std::string_view got{buf.data(), want};
        const auto end = got.find('\0');
        out += got.substr(0, end);
        if (end != std::string_view::npos) return out.size() < PATH_MAX ? std::optional{std::move(out)} : std::nullopt;
        at += want;
    }
    return std::nullopt;
}

// The folder in the tree and the last name. Links on the way lead where they lead for the command:
// its root is the tree's.
[[nodiscard]] std::optional<NameInTree> name_in_tree(std::uint32_t pid, MoveCall::At at, int tree) {
    const auto path = read_path(pid, at.path);
    if (!path || path->empty()) return std::nullopt;
    fs::path p{*path};
    if (p.is_relative()) {
        const std::string proc = "/proc/" + std::to_string(pid);
        std::error_code ec;
        const auto base = fs::read_symlink(at.dir == AT_FDCWD ? proc + "/cwd" : proc + "/fd/" + std::to_string(at.dir), ec);
        if (ec || base.is_relative()) return std::nullopt;
        p = base / p;
    }
    std::string name = p.filename().string();
    if (name.empty() || name == "." || name == "..") return std::nullopt;
    ::open_how how{};
    how.flags = O_PATH | O_DIRECTORY | O_CLOEXEC;
    how.resolve = RESOLVE_IN_ROOT | RESOLVE_NO_MAGICLINKS;
    ::mud::OwnedFd folder{static_cast<int>(::syscall(SYS_openat2, tree, p.parent_path().c_str(), &how, sizeof how))};
    if (!folder.valid()) return std::nullopt;
    return NameInTree{std::move(folder), std::move(name)};
}

// What is there now, as far as the move goes. A mount stays one: commands cannot move or remove it.
enum class What : std::uint8_t { ordinary, secret, other_mount };
[[nodiscard]] What what_is(const NameInTree& n) {
    const ::mud::OwnedFd fd{::openat(n.folder.get(), n.name.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC)};
    struct statx sx{};
    if (!fd.valid()) return errno == ENOENT ? What::ordinary : What::other_mount;
    if (::statx(fd.get(), "", AT_EMPTY_PATH, STATX_TYPE, &sx) != 0) return What::other_mount;
    if (!(sx.stx_attributes & STATX_ATTR_MOUNT_ROOT)) return What::ordinary;
    return is_mask(fd.get()) && is_held_name(n.folder.get(), n.name) ? What::secret : What::other_mount;
}

[[nodiscard]] std::optional<std::uint64_t> mount_of(int fd) {
    struct statx sx{};
    if (::statx(fd, "", AT_EMPTY_PATH, STATX_MNT_ID, &sx) != 0 || !(sx.stx_mask & STATX_MNT_ID)) return std::nullopt;
    return sx.stx_mnt_id;
}

}  // namespace

std::optional<SecretMove> secret_move(const MoveCall& call, std::uint32_t pid, int tree, const std::string& workspace) {
    if (!any_held_secret()) return std::nullopt;
    auto from = name_in_tree(pid, call.from, tree);
    if (!from) return std::nullopt;
    std::optional<NameInTree> to;
    if (call.to && !(to = name_in_tree(pid, *call.to, tree))) return std::nullopt;
    const What a = what_is(*from), b = to ? what_is(*to) : What::ordinary;
    if (a == What::other_mount || b == What::other_mount || (a != What::secret && b != What::secret)) return std::nullopt;
    const ::mud::OwnedFd ws{sandbox::mudbin_backend::open_in_tree(tree, workspace)};
    const auto home = ws.valid() ? mount_of(ws.get()) : std::nullopt;
    if (!home || mount_of(from->folder.get()) != home || (to && mount_of(to->folder.get()) != home)) return std::nullopt;
    return SecretMove{std::move(*from), std::move(to), call.flags};
}

int SecretMove::run() const {
    const long rc = to ? ::syscall(SYS_renameat2, from.folder.get(), from.name.c_str(), to->folder.get(),
                                   to->name.c_str(), flags)
                       : ::unlinkat(from.folder.get(), from.name.c_str(), 0);
    return rc == 0 ? 0 : errno;
}

}  // namespace jibe::tools::util
