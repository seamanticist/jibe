// SPDX-License-Identifier: MIT
// The harness's own Landlock rules, as data. Every command jibe spawns nests
// inside the harness's domain and can only lose rights, so the harness holds
// a superset of every command grant plus what jibe itself reads and writes.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace jibe::session {

// Landlock filesystem access rights (ABI 11), numbered as the kernel numbers them.
namespace access {
inline constexpr std::uint64_t kExecute     = 1ull << 0;
inline constexpr std::uint64_t kWriteFile   = 1ull << 1;
inline constexpr std::uint64_t kReadFile    = 1ull << 2;
inline constexpr std::uint64_t kReadDir     = 1ull << 3;
inline constexpr std::uint64_t kRemoveDir   = 1ull << 4;
inline constexpr std::uint64_t kRemoveFile  = 1ull << 5;
inline constexpr std::uint64_t kMakeChar    = 1ull << 6;
inline constexpr std::uint64_t kMakeDir     = 1ull << 7;
inline constexpr std::uint64_t kMakeReg     = 1ull << 8;
inline constexpr std::uint64_t kMakeSock    = 1ull << 9;
inline constexpr std::uint64_t kMakeFifo    = 1ull << 10;
inline constexpr std::uint64_t kMakeBlock   = 1ull << 11;
inline constexpr std::uint64_t kMakeSym     = 1ull << 12;
inline constexpr std::uint64_t kRefer       = 1ull << 13;
inline constexpr std::uint64_t kTruncate    = 1ull << 14;
inline constexpr std::uint64_t kIoctlDev    = 1ull << 15;
inline constexpr std::uint64_t kResolveUnix = 1ull << 16;

inline constexpr std::uint64_t kAll      = (1ull << 17) - 1;   // every right the ruleset handles
inline constexpr std::uint64_t kRead     = kReadFile | kReadDir;
inline constexpr std::uint64_t kReadExec = kRead | kExecute;
// The rights Landlock accepts on a rule for a file that is not a directory.
inline constexpr std::uint64_t kFileOnly = kExecute | kWriteFile | kReadFile | kTruncate | kIoctlDev
                                         | kResolveUnix;
}  // namespace access

// mud::FileRights bits -> Landlock rights, exactly as mudbin compiles them
// (its to_landlock), so a command's grant maps onto the same kernel rights.
[[nodiscard]] constexpr std::uint64_t from_mud(std::uint32_t r) noexcept {
    using namespace access;
    std::uint64_t out = 0;
    if (r & (1u << 3))  out |= kExecute;
    if (r & (1u << 2))  out |= kWriteFile;
    if (r & (1u << 0))  out |= kReadFile | kResolveUnix;
    if (r & (1u << 1))  out |= kReadDir;
    if (r & (1u << 7))  out |= kRemoveDir;
    if (r & (1u << 6))  out |= kRemoveFile;
    if (r & (1u << 5))  out |= kMakeDir;
    if (r & (1u << 4))  out |= kMakeReg;
    if (r & (1u << 8))  out |= kMakeSym;
    if (r & (1u << 9))  out |= kMakeChar | kMakeSock | kMakeFifo | kMakeBlock;
    if (r & (1u << 10)) out |= kRefer;
    if (r & (1u << 11)) out |= kTruncate;
    if (r & (1u << 12)) out |= kIoctlDev;
    return out;
}

struct Rule {
    std::string path;            // absolute
    std::uint64_t access{0};     // access:: bits
    friend bool operator==(const Rule&, const Rule&) = default;
};

// What the harness reaches, gathered from the host by confine().
struct Reach {
    std::vector<Rule> commands;                     // every command grant, already from_mud()
    std::filesystem::path home;
    std::filesystem::path workspace;
    std::vector<std::filesystem::path> own;         // jibe's stores: ~/.jibe, moved stores, cache, logs
    std::vector<std::filesystem::path> project;     // project .jibe, enclosing repo, its git common dir
    std::vector<std::filesystem::path> instructions;// CLAUDE.md / AGENTS.md files, skill and command dirs
    std::filesystem::path cgroup;                   // the delegated cgroup per-command groups live in
    std::filesystem::path wayland_socket;           // clipboard
    std::vector<std::filesystem::path> editor;      // the user's editor_paths
};

// Paths under $HOME the built-in editors use. Config is read-only (an editor
// runs it as code); swap, undo and history state are writable.
struct EditorPath {
    const char* under_home;
    bool writable;
};
inline constexpr EditorPath kEditorPaths[] = {
    // vim
    {"/.vimrc", false}, {"/.vim", false}, {"/.config/vim", false},
    {"/.local/state/vim", true}, {"/.cache/vim", true},
    // nvim (plugin managers install into its data dir and rewrite lazy.nvim's lockfile in place)
    {"/.config/nvim", false}, {"/.config/nvim/lazy-lock.json", true}, {"/.local/share/nvim", true},
    {"/.local/state/nvim", true}, {"/.cache/nvim", true},
    // zed (its CLI talks to a running zed through a socket in its data dir)
    {"/.config/zed", false}, {"/.local/share/zed", true}, {"/.cache/zed", true},
    // emacs
    {"/.emacs", false}, {"/.emacs.el", false}, {"/.emacs.d", false}, {"/.config/emacs", false},
};

// The rules, one per path, rights joined, sorted by path.
[[nodiscard]] std::vector<Rule> harness_rules(const Reach& r);

// What `rules` allow at `path` in the view they were made for: Landlock joins
// every rule on the walk up, so this is the union over `path` and its ancestors.
[[nodiscard]] std::uint64_t reach_at(const std::vector<Rule>& rules, const std::filesystem::path& path);

// One of a command tree's own grants (mudbin_backend::TreeGrant, rights from_mud()ed).
struct TreeGrant {
    std::string path;        // in the tree's view
    std::uint64_t access{0};
    std::string source;      // a bind's source in the harness's view, else empty
    friend bool operator==(const TreeGrant&, const TreeGrant&) = default;
};
// The harness's rules inside a command tree, where none of its own rules is on
// the walk up: each grant of the tree, a bind's met with what `harness` allows
// at its source, so the tree never widens the harness.
[[nodiscard]] std::vector<Rule> tree_rules(const std::vector<Rule>& harness, const std::vector<TreeGrant>& tree);

}  // namespace jibe::session
