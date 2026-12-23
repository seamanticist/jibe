// SPDX-License-Identifier: MIT
// P2: gathers what the harness reaches and puts it under its Landlock domain.

#include "jibe/session/rules.hpp"
#include "jibe/session/session.hpp"

#include "jibe/config/inventory.hpp"
#include "jibe/dirs/dirs.hpp"
#include "jibe/domain/sandbox_config.hpp"
#include "jibe/prefill/user_files.hpp"
#include "jibe/tool/util/fs_helpers.hpp"
#include "jibe/tool/util/sandbox.hpp"
#include "jibe/tool/util/sandbox_mudbin.hpp"
#include "jibe/util/home_dir.hpp"
#include "jibe/util/logx.hpp"
#include "jibe/util/user_root.hpp"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include <fcntl.h>
#if __has_include(<linux/landlock.h>)
#include <linux/landlock.h>   // only to check ll:: below; never required
#endif
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace jibe::session {

namespace fs = std::filesystem;
namespace sb = ::jibe::tools::util::sandbox;
namespace mb = sb::mudbin_backend;

namespace {

// The Landlock ABI, spelled here as mudbin does: build hosts (CI) can carry
// kernel headers older than ABI 12, while the kernel jibe runs on cannot.
namespace ll {
constexpr long kCreateRuleset = 444, kAddRule = 445, kRestrictSelf = 446;   // every Linux arch
constexpr int kRulePathBeneath = 1, kRuleNamespace = 3, kRuleCapability = 4;   // ABI 12: 3, 4
constexpr std::uint64_t kScopeAbstractUnixSocket = 1ull << 0, kScopeSignal = 1ull << 1;   // ABI 6
constexpr std::uint64_t kPermNamespaceUse = 1ull << 0, kPermCapabilityUse = 1ull << 1;   // ABI 12
constexpr std::uint32_t kRestrictTsync = 1u << 3;          // ABI 8
constexpr std::uint32_t kRestrictNoNewPrivs = 1u << 4;     // ABI 11
struct RulesetAttr {
    std::uint64_t handled_access_fs;
    std::uint64_t handled_access_net;
    std::uint64_t scoped;
    std::uint64_t quiet_access_fs;
    std::uint64_t quiet_access_net;
    std::uint64_t quiet_scoped;
    std::uint64_t handled_permissions;
};
struct [[gnu::packed]] PathBeneathAttr {
    std::uint64_t allowed_access;
    std::int32_t parent_fd;
};
// landlock_namespace_attr and landlock_capability_attr share this shape.
struct PermAttr {
    std::uint64_t permissions;
    std::uint64_t allowed;
    std::uint64_t quiet;
};
// evidence: witnesses (the kernel's layouts: seven u64s; a packed u64 + s32; three u64s)
static_assert(sizeof(RulesetAttr) == 56 && sizeof(PathBeneathAttr) == 12 && sizeof(PermAttr) == 24);
}  // namespace ll

// A path_beneath rule on `fd`, cut to what a non-directory accepts. -1 with errno on failure.
long add_beneath(int rs, int fd, std::uint64_t access) {
    struct stat st{};
    const bool dir = ::fstat(fd, &st) == 0 && S_ISDIR(st.st_mode);
    ll::PathBeneathAttr pb{};
    pb.allowed_access = dir ? access : (access & access::kFileOnly);
    pb.parent_fd = fd;
    long rc = pb.allowed_access == 0 ? 0 : ::syscall(ll::kAddRule, rs, ll::kRulePathBeneath, &pb, 0u);
    if (rc < 0 && errno == EINVAL && !dir) {
        // A kernel that keeps RESOLVE_UNIX to directories: the file keeps the rest.
        pb.allowed_access &= ~access::kResolveUnix;
        rc = pb.allowed_access == 0 ? 0 : ::syscall(ll::kAddRule, rs, ll::kRulePathBeneath, &pb, 0u);
    }
    return rc;
}

// Where the build host's headers are new enough, they must agree.
#ifdef LANDLOCK_PERMISSION_NAMESPACE_USE
static_assert(ll::kRestrictTsync == LANDLOCK_RESTRICT_SELF_TSYNC
              && ll::kRestrictNoNewPrivs == LANDLOCK_RESTRICT_SELF_NO_NEW_PRIVS
              && ll::kScopeAbstractUnixSocket == LANDLOCK_SCOPE_ABSTRACT_UNIX_SOCKET
              && ll::kScopeSignal == LANDLOCK_SCOPE_SIGNAL
              && ll::kRulePathBeneath == LANDLOCK_RULE_PATH_BENEATH
              && ll::kRuleNamespace == LANDLOCK_RULE_NAMESPACE
              && ll::kRuleCapability == LANDLOCK_RULE_CAPABILITY
              && ll::kPermNamespaceUse == LANDLOCK_PERMISSION_NAMESPACE_USE
              && ll::kPermCapabilityUse == LANDLOCK_PERMISSION_CAPABILITY_USE
              && sizeof(ll::RulesetAttr) == sizeof(landlock_ruleset_attr)
              && offsetof(landlock_ruleset_attr, handled_permissions) == offsetof(ll::RulesetAttr, handled_permissions)
              && sizeof(ll::PathBeneathAttr) == sizeof(landlock_path_beneath_attr)
              && sizeof(ll::PermAttr) == sizeof(landlock_namespace_attr)
              && sizeof(ll::PermAttr) == sizeof(landlock_capability_attr)
              && access::kResolveUnix == LANDLOCK_ACCESS_FS_RESOLVE_UNIX
              && access::kIoctlDev == LANDLOCK_ACCESS_FS_IOCTL_DEV);
#endif

// A worktree's .git file names its git dir, and that dir's `commondir` the shared one.
// The file is the repo's to write, so each must look like a git dir and sit below $HOME's level.
std::vector<fs::path> git_dirs_outside(const fs::path& repo) {
    std::vector<fs::path> out;
    std::error_code ec;
    const fs::path dotgit = repo / ".git";
    if (!fs::is_regular_file(dotgit, ec)) return out;
    const auto is_git_dir = [&](const fs::path& d) {
        std::error_code e;
        return fs::is_regular_file(d / "HEAD", e) && !at_or_above_home(d, ::jibe::util::home_dir_or_empty());
    };
    std::ifstream f(dotgit);
    std::string line;
    if (!std::getline(f, line) || !line.starts_with("gitdir: ")) return out;
    fs::path gitdir{line.substr(8)};
    if (gitdir.is_relative()) gitdir = repo / gitdir;
    gitdir = gitdir.lexically_normal();
    if (!is_git_dir(gitdir)) return out;
    out.push_back(gitdir);
    std::ifstream c(gitdir / "commondir");
    if (std::string common; std::getline(c, common) && !common.empty()) {
        fs::path cd{common};
        cd = (cd.is_relative() ? gitdir / cd : cd).lexically_normal();
        if (is_git_dir(cd) && fs::is_directory(cd / "objects", ec)) out.push_back(cd);
    }
    return out;
}

// mudbin creates each command's cgroup beside its "mud-main" leaf, under the
// cgroup that delegates to us.
fs::path delegated_cgroup() {
    std::ifstream f("/proc/self/cgroup");
    std::string line;
    while (std::getline(f, line)) {
        if (!line.starts_with("0::/")) continue;
        fs::path p = fs::path{"/sys/fs/cgroup"} / line.substr(4);
        if (p.filename() == "mud-main") p = p.parent_path();
        return p;
    }
    return {};
}

Reach gather() {
    Reach r;
    const fs::path home = ::jibe::util::home_dir_or_empty();
    r.home = home;
    r.workspace = ::jibe::tools::util::workspace_root();

    const fs::path repo = enclosing_repo(r.workspace);
    const bool repo_ok = !repo.empty();
    for (const auto& g : sb::command_reach(repo_ok ? repo.string() : std::string{}))
        r.commands.push_back({g.path, from_mud(g.rights)});

    // jibe's stores, wherever an environment variable moved them, and its log.
    r.own.push_back(::jibe::util::user_root());
    for (auto& t : ::jibe::util::trust_roots()) r.own.push_back(std::move(t));
    namespace inv = ::jibe::config;
    for (const auto* spec : {&inv::kThreadsSpec, &inv::kCacheSpec, &inv::kLogsSpec,
                             &inv::kCredentialsSpec, &inv::kStateSpec})
        if (auto d = ::jibe::dirs::resolve_dry(*spec)) r.own.push_back(d->path);
    if (const auto lf = ::jibe::logx::log_file(); !lf.empty())
        r.own.push_back(fs::path{std::string{lf}}.parent_path());

    // The project's .jibe ($JIBE_PROJECT_DIR or the anchor), never ~/.jibe's folder.
    if (auto d = ::jibe::dirs::resolve_dry(::jibe::dirs::Spec{.root = ::jibe::dirs::Root::Project, .leaf = "cache"});
        d && !d->root.empty() && !at_or_above_home(d->root.parent_path(), home))
        r.project.push_back(d->root);
    if (repo_ok) {
        r.project.push_back(repo);
        for (auto& d : git_dirs_outside(repo)) r.project.push_back(std::move(d));
    }

    r.instructions.push_back(::jibe::prefill::resolve_user_claude_md());
    if (!home.empty()) {
        for (const char* p : {"/.claude/CLAUDE.md", "/CLAUDE.md", "/.agents/AGENTS.md", "/.agents/skills",
                              "/.agents/commands", "/.claude/skills", "/.claude/commands"})
            r.instructions.push_back(home.string() + p);
    }
    if (const char* c = std::getenv("CLAUDE_CONFIG_DIR"); c && *c)
        for (const char* p : {"/skills", "/commands", "/projects"}) r.instructions.push_back(std::string{c} + p);
    // Claude Code's transcripts, for importing a thread from it.
    if (!home.empty()) r.instructions.push_back(home / ".claude/projects");

    r.cgroup = delegated_cgroup();
    const char* rt = std::getenv("XDG_RUNTIME_DIR");
    if (const char* w = std::getenv("WAYLAND_DISPLAY"); w && *w)
        r.wayland_socket = *w == '/' ? fs::path{w} : (rt && *rt ? fs::path{rt} / w : fs::path{});

    const auto cfg = sb::config();
    for (const auto& raw : cfg.editor_paths)
        if (auto a = sandbox_cfg::resolve_user_path(raw, r.workspace.string(), home.string()); !a.empty())
            r.editor.emplace_back(std::move(a));
    return r;
}

}  // namespace

fs::path enclosing_repo(const fs::path& from) {
    std::error_code ec;
    for (fs::path p = from; !p.empty(); p = p.parent_path()) {
        if (fs::exists(fs::symlink_status(p / ".git", ec)))
            return at_or_above_home(p, ::jibe::util::home_dir_or_empty()) ? fs::path{} : p;
        if (p == p.parent_path()) break;
    }
    return {};
}

namespace {
// /tmp must be the folder P0 made, not one a link sent the mount to, and the folder of every
// session's /tmp must be covered. Checked before anything trusts either.
std::expected<void, std::string> check_tmp() {
    const char* env = std::getenv(kTmpEnvVar);
    const auto claim = from_env(env ? env : "");
    if (!claim) return std::unexpected("the launcher did not say which /tmp it made");
    struct ::stat st{};
    if (::stat("/tmp", &st) != 0 || st.st_dev != claim->dev || st.st_ino != claim->ino)
        return std::unexpected("/tmp is not the folder the launcher made");
    struct statx sx{};
    if (::statx(AT_FDCWD, claim->hidden.c_str(), AT_SYMLINK_NOFOLLOW, STATX_TYPE, &sx) != 0)
        return errno == ENOENT ? std::expected<void, std::string>{}   // under the host's /tmp: covered already
                               : std::unexpected(std::format("{}: {}", claim->hidden, std::strerror(errno)));
    if (!(sx.stx_attributes & STATX_ATTR_MOUNT_ROOT))
        return std::unexpected(std::format("{} is not covered", claim->hidden));
    return {};
}
}  // namespace

std::expected<void, std::string> confine() {
    if (auto ok = check_tmp(); !ok) return ok;
    // Each path is opened (following symlinks) and the rule binds to the inode
    // it resolves to: /etc/resolv.conf's grant lands on systemd-resolved's stub.
    const auto rules = harness_rules(gather());
    // The harness creates no namespace itself, and uses two capabilities: see command_setup_needs.
    const auto needs = sb::command_setup_needs();

    ll::RulesetAttr attr{};
    attr.handled_access_fs = access::kAll;
    attr.scoped = ll::kScopeAbstractUnixSocket | ll::kScopeSignal;
    attr.handled_permissions = ll::kPermNamespaceUse | ll::kPermCapabilityUse;
    const int rs = static_cast<int>(::syscall(ll::kCreateRuleset, &attr, sizeof attr, 0u));
    if (rs < 0) return std::unexpected(std::format("landlock_create_ruleset: {}", std::strerror(errno)));

    for (const auto& r : rules) {
        const int fd = ::open(r.path.c_str(), O_PATH | O_CLOEXEC);
        if (fd < 0) continue;   // absent on this host: nothing to grant
        const long rc = add_beneath(rs, fd, r.access);
        const int err = errno;
        ::close(fd);
        if (rc < 0) {
            ::close(rs);
            return std::unexpected(std::format("landlock_add_rule {}: {}", r.path, std::strerror(err)));
        }
    }

    // Inside a command tree none of the rules above is on the walk up: anchor its own.
    const fs::path ws = ::jibe::tools::util::workspace_root();
    const fs::path repo = enclosing_repo(ws);
    for (std::size_t k = 0; k < mb::kCommandTrees; ++k) {
        const int tree = mb::command_tree_fd(k);
        if (tree < 0 || (k == 1 && repo.empty())) continue;
        std::vector<TreeGrant> grants;
        for (auto& g : mb::command_tree_grants(sb::session_posture(k == 0 ? ws.string() : repo.string())))
            grants.push_back({std::move(g.path), from_mud(g.rights), std::move(g.source)});
        for (const auto& r : tree_rules(rules, grants)) {
            const int fd = mb::open_in_tree(tree, r.path);
            if (fd < 0) continue;   // an optional mount that is not there
            const long rc = add_beneath(rs, fd, r.access);
            const int err = errno;
            ::close(fd);
            if (rc < 0) {
                ::close(rs);
                return std::unexpected(std::format("landlock_add_rule (tree {}) {}: {}", k, r.path, std::strerror(err)));
            }
        }
    }

    const ll::PermAttr perms[] = {{ll::kPermNamespaceUse, needs.namespaces, 0},
                                  {ll::kPermCapabilityUse, needs.caps, 0}};
    const int perm_rules[] = {ll::kRuleNamespace, ll::kRuleCapability};
    for (int i = 0; i < 2; ++i) {
        if (perms[i].allowed == 0) continue;   // the kernel refuses an empty rule; none allowed
        if (::syscall(ll::kAddRule, rs, perm_rules[i], &perms[i], 0u) < 0) {
            const int err = errno;
            ::close(rs);
            return std::unexpected(std::format("landlock_add_rule (namespaces/capabilities): {}", std::strerror(err)));
        }
    }

    // Every thread, and no_new_privs only if the domain took (ABI 8 and 11).
    const long rc = ::syscall(ll::kRestrictSelf, rs, ll::kRestrictTsync | ll::kRestrictNoNewPrivs);
    const int err = errno;
    ::close(rs);
    if (rc < 0) return std::unexpected(std::format("landlock_restrict_self: {}", std::strerror(err)));
    return {};
}

}  // namespace jibe::session
