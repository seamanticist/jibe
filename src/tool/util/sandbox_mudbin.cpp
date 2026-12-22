// jibe::tools::util::sandbox — the mudbin backend: how every shell
// command jibe runs gets its sandbox.
//
// This is where a Posture (what sandbox.cpp decided from the user's config)
// becomes a mudbin policy, gets compiled against THIS host, and is spawned:
// spawn_argv / spawn_shell run the shell tool, diagnostics, git and hooks.
//
// What it builds, per host:
//   - with namespaces: a fresh mount tree (masks are empty mounts), a private
//     netns whose only route out is jibe's proxy, a pid namespace.
//   - without them (Ubuntu 24.04's AppArmor default): landlock alone. Masks
//     become per-entry rules, read-only paths inside the workspace likewise,
//     and Full network becomes a host-loopback proxy that landlock pins the
//     command to. mudbin refuses rather than drops anything it cannot say.
//   - everywhere: seccomp-bpf allowlist, cgroup2 caps, a syscall broker, and
//     a guarantee report so `describe_state()` can say WHICH walls are up
//     rather than the word "active".
//
// WHAT MUST NOT DIVERGE: the read set. kSystemReadRoots, kEtcReadable and
// kHomeToolSubdirs live in sandbox.cpp and are consumed here by reference --
// NOT restated. A previous backend restated them by hand and ended up granting
// read on `/`, which handed ~/.ssh and ~/.aws to any approved bash call while
// still reporting "sandbox: active". One list.
#include <maya/core/target.hpp>
#include "jibe/tool/util/sandbox_mudbin.hpp"
#include "jibe/domain/sandbox_config.hpp"   // env_allowed
#include "jibe/tool/util/held_secrets.hpp"
#include "jibe/tool/util/sandbox_broker.hpp"
#include "jibe/util/instance.hpp"   // in_session: commands enter the session's tree
#include "jibe/util/logx.hpp"   // AGT_LOG — the broker audit trail

#include <maya/runtime.hpp>   // maya::snapshot: the recent host probe

// `build_policy()` below is the one description of the boundary; mudbin
// compiles it against this host and reports what it could actually enforce.

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "mudbin/plan/compile.hpp"
#include "mudbin/policy/policy.hpp"
#include "mudbin/policy/profiles.hpp"

#include "mudbin/policy/profiles_i386.hpp"
#include <arpa/inet.h>
#include <netinet/in.h>
#include "mudbin/broker/notify.hpp"
#include "mudbin/plan/spawn.hpp"
#include <sys/syscall.h>   // SYS_kill: an i386 kill maps onto it

namespace jibe::tools::util::sandbox::mudbin_backend {

namespace {

using namespace ::mud;
using namespace ::mud::literals;

// Where the guest's proxy listens, inside its OWN network namespace.
//
// A FIXED port, chosen by us rather than the kernel: the guest's environment
// (http_proxy and friends) has to name the address before exec, and the
// namespace does not exist until setup runs. Nothing can collide with it --
// a fresh namespace has no other sockets at all.
constexpr std::uint16_t kProxyPort = 3128;   // the squid port, for familiarity

// The memory THROTTLE to apply when the user configured no hard cap.
//
// WHY A DEFAULT IS POSSIBLE HERE AND NOT FOR memory.max. A hard cap has to be
// right: too low and a legitimate `cargo build` is OOM-killed, which looks
// like jibe breaking the build, and there is no number that fits both an
// 8 GB laptop and a 128 GB workstation. memory.high is different in kind --
// crossing it puts the guest under reclaim pressure, so the pathological case
// crawls while a normal build that briefly peaks is merely slowed. Nothing
// dies, so a wrong guess costs throughput rather than correctness.
//
// 75% of total RAM: high enough that no real build notices (a link step
// peaking at 12 GB on a 32 GB box is under it), low enough that the host
// keeps a quarter of its memory for the editor, the browser and jibe
// itself. Derived from the machine rather than hardcoded, because that is the
// part the original "no number works for someone else's laptop" objection
// got right.
//
// 0 = could not read the machine's memory, so apply nothing.
[[nodiscard]] std::uint64_t default_memory_high_bytes() noexcept {
    const long pages = ::sysconf(_SC_PHYS_PAGES);
    const long page_size = ::sysconf(_SC_PAGESIZE);
    if (pages <= 0 || page_size <= 0) return 0;
    const auto total = static_cast<std::uint64_t>(pages) * static_cast<std::uint64_t>(page_size);
    // Below ~2 GB the arithmetic stops being a kindness: leave it alone and
    // let the OOM killer's score (oom_score_adj=500, set below) do the work.
    if (total < (2ull << 30)) return 0;
    return total / 4 * 3;
}

}  // namespace

// What the guest inherits from jibe's own environment. Two layers:
//
//   1. a hard DENYLIST that nothing overrides -- not env_keep, not
//      EnvScope::Host -- for what is either a door out of the box or a
//      credential jibe itself holds:
//   - session and desktop sockets: dbus (systemd-run, secret service),
//     wayland/X11 (keystrokes, screenshots), the ssh/gpg agents, tmux, kitty
//     and hyprland control sockets. most also point at a path the box can't
//     see, but the address alone leaks host layout, and an abstract socket
//     needs no path at all.
//   - provider keys jibe uses to talk to the model. a command the agent
//     runs has no business with the key that pays for the agent.
//
//   2. the user's EnvScope ALLOWLIST (sandbox_cfg::env_allowed). An allowlist
//     because a denylist of secrets is never complete (BUNKER, NOSTR_*_KEY,
//     whatever the next CLI invents); its Toolchain tier carries the build
//     variables (CC, LDFLAGS, VIRTUAL_ENV, CMAKE_*, npm_config_*) so the
//     allowlist does not break the build it is guarding.
bool box_env_keeps(std::string_view key, int env_scope,
                   std::span<const std::string> keep, std::string_view value) noexcept {
    static constexpr std::string_view kDrop[] = {
        "DBUS_SESSION_BUS_ADDRESS", "DBUS_SYSTEM_BUS_ADDRESS",
        "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "DISPLAY", "XAUTHORITY",
        "SSH_AUTH_SOCK", "SSH_AGENT_PID", "GPG_AGENT_INFO",
        "TMUX", "TMUX_PANE", "KITTY_LISTEN_ON", "KITTY_PUBLIC_KEY", "KITTY_WINDOW_ID",
        "HYPRLAND_INSTANCE_SIGNATURE", "SWAYSOCK", "I3SOCK", "NIRI_SOCKET",
        "XDG_SESSION_COOKIE", "GNOME_KEYRING_CONTROL", "KDE_SESSION_UID",
        "AT_SPI_BUS_ADDRESS", "PULSE_SERVER", "PIPEWIRE_REMOTE",
        "ANTHROPIC_API_KEY", "ANTHROPIC_AUTH_TOKEN", "CLAUDE_CODE_OAUTH_TOKEN",
        "OPENAI_API_KEY", "JIBE_API_KEY",
        "JIBE_SESSION", "JIBE_SESSION_TMP",   // jibe's own harness; a jibe run as a command is not one
    };
    for (auto d : kDrop)
        if (key == d) return false;
    // Every *_API_KEY jibe's provider registry reads (GROQ_API_KEY,
    // GEMINI_API_KEY, ...). Matched by suffix so a new provider is covered.
    if (key.size() > 8 && key.ends_with("_API_KEY")) return false;
    namespace cfg = ::jibe::sandbox_cfg;
    return cfg::env_allowed(static_cast<cfg::EnvScope>(env_scope), key, keep, value);
}


namespace {

// The own_config_ro entries a writable bind reaches: under the workspace (when
// it is writable) or a write path, or containing one. Component-wise, so
// ~/.jibe-old is not under ~/.jibe. `host_tmp`: /tmp is the session's, with what it needs of the
// host's bound back in, so stores moved under /tmp are there and writable.
[[nodiscard]] std::vector<std::string> own_config_exposed(const Posture& p, bool host_tmp) {
    namespace fs = std::filesystem;
    auto norm = [](const std::string& s) {
        fs::path p = fs::path{s}.lexically_normal();
        return p.has_filename() ? p : p.parent_path();
    };
    auto nested = [&](const std::string& a, const std::string& b) {   // a within b
        const fs::path pa = norm(a), pb = norm(b);
        return std::mismatch(pb.begin(), pb.end(), pa.begin(), pa.end()).first == pb.end();
    };
    std::vector<std::string> writable = p.write_paths;
    if (!p.workspace.empty() && !p.workspace_read_only) writable.push_back(p.workspace);
    if (host_tmp) writable.emplace_back("/tmp");
    std::vector<std::string> out;
    for (const auto& r : p.own_config_ro)
        for (const auto& w : writable)
            if (!w.empty() && (nested(r, w) || nested(w, r))) { out.push_back(r); break; }
    return out;
}

// Where a command's /proc and /tmp come from: its own fresh mounts, or (a
// session's command tree) binds of the session's, shared by every command.
enum class Pseudo : bool { fresh, session };

// Can this process dial IPv6 at all: a route to a public address exists. A
// connected UDP socket sends nothing; it only asks the routing table.
[[nodiscard]] bool host_dials_ipv6() {
    const int s = ::socket(AF_INET6, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return false;
    sockaddr_in6 a{};
    a.sin6_family = AF_INET6;
    a.sin6_port = htons(53);
    ::inet_pton(AF_INET6, "2001:4860:4860::8888", &a.sin6_addr);
    const bool ok = ::connect(s, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0;
    ::close(s);
    return ok;
}

// A command entering its session's tree: the masks that tree does not carry
// (secrets that appeared after it was built), denied by Landlock instead.
struct TreeEntry {
    std::vector<std::string> unmasked;
};

[[nodiscard]] int tree_for(const std::string& workspace);
[[nodiscard]] const std::vector<std::string>& pins_of(int tree);
[[nodiscard]] bool unmasked_in_tree(int tree, const std::string& path);

// The end of a refusal that only a new session lifts. The model reads it, so it says what to do.
constexpr const char* kRestart =
    "No command can run until the user restarts jibe. Do not retry or work around it: tell the user what happened "
    "and ask them to quit jibe and start it again.";

// Build the sealed policy that mirrors build_bwrap_argv()'s posture.
//
// Order matters exactly as it does for bwrap: the workspace bind goes LAST so
// that a workspace living under /tmp is not shadowed by the /tmp tmpfs mounted
// for it. mudbin's mount plan is applied in declaration order for the same
// reason bubblewrap's is.
[[nodiscard]] Policy<Sealed> build_policy(const Posture& p, std::uint16_t host_proxy_port = 0,
                                          Pseudo pseudo = Pseudo::fresh,
                                          const TreeEntry* entry = nullptr) {
    auto d = Policy<Draft>{};

    // ── the read set, from the SHARED lists ───────────────────────────────
    for (const auto& root : p.system_read_roots) {
        // /usr and /bin must exist for a shell to run at all; the rest are
        // best-effort, matching --ro-bind-try.
        if (root == "/usr" || root == "/bin")
            d = std::move(d).ro_bind(root, root);
        else
            d = std::move(d).bind_try(root, root);
    }
    // merged-/usr aliases, as the host has them (Posture::system_links)
    for (const auto& [link, target] : p.system_links)
        d = std::move(d).symlink(target, link);
    // Optional binds of host paths that don't exist are dropped HERE, not
    // left to mudbin: each absent one failed its bind, then fell through to
    // a /proc/self/mountinfo walk for the remount -- 19 walks per command on
    // a stock desktop (no ~/.nvm, /etc/gitconfig, ...). One lstat each in
    // the parent is far cheaper and the result is identical.
    const auto present = [](const std::string& s) {
        std::error_code ec;
        return std::filesystem::exists(std::filesystem::symlink_status(s, ec));
    };
    for (const auto& f : p.etc_readable) if (present(f)) d = std::move(d).bind_try(f, f);
    for (const auto& h : p.home_tool_dirs) if (present(h)) d = std::move(d).bind_try(h, h);
    // Extra grants from the pane. read_paths are read-only; write_paths are
    // separate because granting write is a different decision from granting
    // read, and one combined list would make the dangerous one the easy one.
    for (const auto& r : p.read_paths) if (present(r)) d = std::move(d).bind_try(r, r);
    // write_paths are bound after the /tmp tmpfs below, like the workspace:
    // one under /tmp would otherwise be covered by it.

    // ── secrets, masked with MOUNTS ──────────────────────────────────────
    //
    // A mount, not a landlock deny, and that distinction cost me an
    // afternoon. landlock has no negative rule: add_rule() with zero rights
    // is ENOMSG (measured on abi 10), and omitting the rule means the path
    // INHERITS its ancestor's grant. So "bind $HOME, deny $HOME/.aws" is not
    // expressible in landlock at all -- I wrote it, watched the rule reach
    // the plan, and read the credentials anyway.
    //
    // What DOES work is making the path not be the file: bind something empty
    // over it. tmpfs for a directory, an empty file for a file. The guest
    // sees an empty ~/.aws rather than a denied one, which is also the better
    // failure mode -- a tool that reads it gets no credentials instead of an
    // EACCES it might report as a bug.
    //
    // bind_try semantics: a secret the user does not have is not an error,
    // and mask() is optional by default for exactly that reason.
    for (const auto& m : p.masked) d = std::move(d).mask(m);

    // ── pseudo-filesystems ───────────────────────────────────────────
    // A fresh procfs shows only our own pid namespace. dev_fs binds the handful
    // of device nodes a program needs rather than mounting devtmpfs, so
    // /dev/mem and friends are ABSENT rather than present-and-denied.
    switch (pseudo) {
        case Pseudo::fresh: d = std::move(d).proc_fs("/proc"); break;
        case Pseudo::session: d = std::move(d).bind("/proc", "/proc"); break;
    }
    d = std::move(d).dev_fs("/dev");

    // ── /tmp, then the workspace ───────────────────────────────────────
    // A tmpfs so nothing leaks into the host /tmp, and SIZED: mudbin enforces
    // it as a mount option, so a runaway build hits ENOSPC inside the sandbox
    // instead of filling the host's memory. bwrap cannot express this.
    switch (pseudo) {
        case Pseudo::fresh: d = std::move(d).tmpfs("/tmp", Bytes{512ull << 20}); break;   // outside a session only
        case Pseudo::session: d = std::move(d).bind("/tmp", "/tmp"); break;
    }
    for (const auto& w : p.write_paths) {
        d = std::move(d).bind_try(w, w, false);
        // Same ordering rule as the workspace below: masks under a fresh
        // bind have to be applied again or the bind uncovers them.
        for (const auto& m : p.masked)
            if (m.starts_with(w)) d = std::move(d).mask(m);
    }
    if (!p.workspace.empty()) {
        // Read-only (Role::RagPeer) is NOT a read-only bind HERE: the masks
        // and handoff binds below need mount points created inside the
        // workspace, which EROFS refuses. It is bound rw now and remounted
        // read-only at the very end of this function, once everything inside
        // it exists -- the recursive remount carries the inner mounts too.
        d = std::move(d).bind(p.workspace, p.workspace);
        d = std::move(d).workdir(p.cwd.empty() ? p.workspace : p.cwd);

        // Re-apply any mask that lives INSIDE the workspace, because the bind
        // above just remounted over it.
        //
        // This is an ordering bug I shipped and then measured: the masks are
        // applied above, the workspace bind lands here, and a bind of
        // the workspace root covers every mount underneath it. So
        // `<workspace>/.env` was masked and then un-masked one line later,
        // and a planted .env came back readable IN FULL under both backends.
        // Every table-level check passed the whole time -- the mask really
        // was in the policy, it just lost a race with a later mount.
        //
        // Order is the only fix: a mask must come after every bind that could
        // cover it. The $HOME masks are unaffected (nothing rebinds $HOME),
        // which is why ~/.ssh was safe and .env was not.
        for (const auto& m : p.masked) {
            if (m.starts_with(p.workspace)) d = std::move(d).mask(m);
        }

        // Anchors next: a writable self-bind of each git dir (and, under the
        // strict postures, each nested repo root) makes it a mount point, so
        // `mv .git elsewhere` fails with EBUSY instead of carrying the
        // read-only binds below off with it. Before those binds, or this one
        // would cover them.
        for (const auto& a : p.handoff_anchor)
            if (a.starts_with(p.workspace) && a != p.workspace)
                d = std::move(d).bind_try(a, a, /*ro=*/false);

        // Then the handoff binds, for exactly the same ordering reason: a
        // read-only bind of <workspace>/.vscode/tasks.json is covered by the
        // workspace bind above, so it has to come after. Same bug shape as
        // the masks, same fix.
        //
        // bind_try with ro=true: TRY because a path the repo does not have is
        // not an error (most repos have no .vscode), and RO because the guest
        // must still READ these -- git reads its own config on every
        // invocation. A write gets EROFS, which is a truthful error rather
        // than the confusing EACCES a permission denial would give.
        //
        // This is prevention; detection (handoff::snapshot_trusted) runs
        // regardless, because this wall needs a mount namespace and is simply
        // absent on a host that denies unprivileged userns.
        for (const auto& ro : p.handoff_ro) {
            if (ro.starts_with(p.workspace))
                d = std::move(d).bind_try(ro, ro, /*ro=*/true);
        }

        // Masks go last, after every bind. build_mudbin_posture already
        // keeps masked paths out of handoff_ro; this makes the order itself
        // safe too, so no later bind can uncover a mask again.
        //
        // A read-only workspace (Role::RagPeer) is one more bind of the
        // workspace onto itself, read-only, AFTER everything that needed to
        // create mount points in it. It sits on top, so the masks are applied
        // again over it. Mount-implied rights JOIN at a path, so without a
        // mount namespace that bind alone would leave the earlier rw grant in
        // force; the explicit grant below is the landlock half: caller grants
        // MEET the mount plan, so the workspace is read+exec there too.
        if (p.workspace_read_only) {
            d = std::move(d).ro_bind(p.workspace, p.workspace);
            // A meet keeps only what the caller named, so name a read-only
            // world. Nothing writable that could be an ANCESTOR of the
            // workspace (it often lives under /tmp or $HOME): landlock rights
            // add up down the tree, and one writable ancestor would undo the
            // read-only grant. /dev keeps write for /dev/null.
            d = std::move(d).grant("/", FileRights::exec());
            d = std::move(d).grant("/dev", FileRights::all());
        }
        if (p.workspace_read_only || !p.handoff_ro.empty() || !p.handoff_anchor.empty())
            for (const auto& m : p.masked)
                if (m.starts_with(p.workspace)) d = std::move(d).mask(m);
    }

    // jibe's own config, read-only, over whichever writable bind exposed
    // it (the workspace at $HOME, or a write path). After the workspace block
    // because a write path can be the workspace's parent, and then its masks
    // again: the masked memory and credential files live INSIDE ~/.jibe,
    // and this bind just covered their masks.
    for (const auto& r : own_config_exposed(p, pseudo == Pseudo::session)) {
        d = std::move(d).bind_try(r, r, /*ro=*/true);
        for (const auto& m : p.masked)
            if (m == r || m.starts_with(r + "/")) d = std::move(d).mask(m);
    }

    // ── network ─────────────────────────────────────────────────────────
    //
    // Three modes:
    //
    //   Full  the guest may reach the internet, but through its OWN network
    //         namespace and a loopback proxy this process serves. It used to
    //         mean "share jibe's namespace", which is not a boundary at
    //         all: the sandbox audit's one High finding was that a command
    //         the agent ran could reach the host's own loopback services and
    //         the whole LAN. Now the kernel gives the box no route off its
    //         own loopback, and sandbox_netproxy decides what each connection
    //         may dial (no host loopback, no RFC1918, no link-local metadata,
    //         no CGNAT/tailnet). `strong`.
    //   None  no grant at all, so mudbin leaves the netns empty. `strong`.
    //   Ports its own namespace too, but transparent: every TCP connection
    //         and DNS query is redirected to this process, which dials the
    //         original destination when its port is allowed and the address
    //         is public (the same filter as Full), and sends DNS to the host's
    //         resolver. Any tool works without proxy settings (ssh, git).
    //         Landlock still enforces the port list at the guest's connect().
    //         It used to share the host's namespace, which let a command
    //         reach host loopback services and read /proc/net.
    switch (p.net_mode) {
        case 1: break;  // None
        case 2:
            for (auto port : p.allow_ports) d = std::move(d).connect("", port);
            d = std::move(d).redirected_netns(host_dials_ipv6());
            break;
        default:
            d = std::move(d).connect("", 0).proxied_netns(kProxyPort);
            if (host_proxy_port)
                d = std::move(d).host_proxy_fallback(host_proxy_port);
            break;  // Full
    }

    // ── process hardening ──────────────────────────────────────────────
    // new_session: the child cannot steal the controlling tty (bwrap's
    //   --new-session, and why TIOCSTI injection is unreachable).
    // die_with_parent: no detached zombies if jibe dies.
    d = std::move(d).new_session();
    d = std::move(d).die_with_parent();

    // ── the walls bwrap is given none of ────────────────────────────
    //
    // The syscall filter, plus any brokered calls.
    //
    // Built as one SyscallPolicy and applied ONCE, because a draft does not
    // expose its syscall policy for amendment -- `syscall_profile()` replaces
    // wholesale. So the notify rules have to be layered on here, before the
    // policy is handed over, rather than added afterwards.
    SyscallPolicy sp = [&] {
        switch (p.syscall_mode) {
            // Off is everything(), NOT "no profile": a default-constructed
            // SyscallPolicy is kill-by-default with no rules, which compiles to
            // a sandbox that kills the guest at execve. mudbin refuses it
            // outright, and the settings pane's live preview caught that the
            // first time it ran.
            case 0: return SyscallPolicy::everything();
            // Strict is compiler() when there is no network, so a shell can
            // still exec. with_filesystem() has no execve and killed every
            // command. With network on it needs the socket calls.
            case 2: return p.net_mode == 1 ? profiles::compiler()
                                           : profiles::compiler_with_network();
            default: return profiles::compiler_with_network();
        }
    }();

    // The profiles always deny RWX mappings. With the filter off, add that
    // one rule when W^X is on.
    //
    // And on STRICT only, make it real: PR_SET_MDWE denies the
    // mmap(W)->mprotect(X) transition, which the argument rule cannot see
    // (measured: that sequence succeeded with the arg rule alone). It is
    // gated on Strict because it breaks every JIT -- node/V8 will not start
    // under it -- and Balanced has to run a normal toolchain. Hardened and
    // Airgapped already accept a build failing over an unusual syscall, so
    // this is the same trade they were chosen for.
    if (p.wx_protect && p.syscall_mode == 2 /* Strict */)
        d = std::move(d).deny_write_execute();
#if (MAYA_CPU_X86_64 || MAYA_CPU_ARM64)
#if MAYA_CPU_X86_64
    constexpr mud::SysNr kMmap = 9, kMprotect = 10;
#else
    constexpr mud::SysNr kMmap = 222, kMprotect = 226;
#endif
    constexpr std::uint64_t kProtWriteExec = 0x2 | 0x4;
    if (p.syscall_mode == 0 && p.wx_protect) {
        sp.deny_arg_all(kMmap, 2, kProtWriteExec, mud::SysAction::errno_, 1);
        sp.deny_arg_all(kMprotect, 2, kProtWriteExec, mud::SysAction::errno_, 1);
    }
    // W^X off: lift the profile's rule too, or node/V8 can't start.
    if (p.syscall_mode != 0 && !p.wx_protect) {
        sp.drop_arg_rules(kMmap, 2);
        sp.drop_arg_rules(kMprotect, 2);
    }
#endif

    // Brokered syscalls: decided at runtime by a supervisor rather than by the
    // filter. Layered on AFTER the profile, because the profile sets a flat
    // action for these and brokering has to win.
    //
    // Only when the caller actually wired a supervisor. A policy that brokers
    // with nobody listening HANGS the guest -- the kernel blocks the thread
    // until someone answers -- so this is gated on `p.broker` rather than being
    // unconditional. Getting that backwards turns a hardening feature into a
    // deadlock on every ptrace.
    //
    // Also skipped under syscall_mode Off: everything() is "no filter", and
    // adding notify rules to it would mean brokering on a sandbox the user
    // asked not to filter at all.
    //
    // Linux-only: brokering is built on seccomp user-notify, which macOS has
    // no equivalent of. Compiled out rather than no-op'd at runtime, so a
    // future reader does not have to work out whether `p.broker` means
    // something different on darwin -- there, it means nothing at all, and the
    // guarantee report says `syscall.filter: none` to match.
    if (p.broker && p.syscall_mode != 0) {
        for (auto nr : broker::brokered_syscalls()) sp.notify(nr);
    }

    // Ptys (pexpect, script, a REPL under test) only in a session's tree, whose /dev/pts is
    // private, and not under Strict. Commands never hold an fd to the user's terminal.
    [[maybe_unused]] const bool ptys = entry && p.syscall_mode == 1 /* Balanced */;
#if MAYA_CPU_X86_64
    if (ptys) ::mud::profiles::add_private_ptys(sp, 16 /* ioctl */);
#elif MAYA_CPU_ARM64
    if (ptys) ::mud::profiles::add_private_ptys(sp, 29 /* ioctl */);
#endif

    // socket(): only the address families real tools use. AF_NETLINK reads
    // the host's routes, links and addresses (the host netns is shared under
    // Full), and AF_VSOCK reaches a hypervisor -- neither is something a
    // build or a test needs. The family is arg 0, a 32-bit int.
#if (MAYA_CPU_X86_64 || MAYA_CPU_ARM64)
    if (p.syscall_mode != 0) {
        static constexpr std::uint32_t kFamilies[] = {
            1,   // AF_UNIX
            2,   // AF_INET
            10,  // AF_INET6
        };
#if MAYA_CPU_X86_64
        constexpr mud::SysNr kSocket = 41;
#else
        constexpr mud::SysNr kSocket = 198;
#endif
        sp.allow_arg32_only(kSocket, 0 /* family */,
                            std::span<const std::uint32_t>{kFamilies},
                            mud::SysAction::errno_, 97 /* EAFNOSUPPORT */);
    }
#endif
#if MAYA_CPU_X86_64
    // 32-bit programs get mudbin's i386 profile, which allows the same calls
    // as the native one by name (mudbin's x86_audit checks). It is a second
    // filter, chosen by the call's audit arch, so native numbers are never
    // read as i386 ones.
    auto compat = p.syscall_mode == 0 ? SyscallPolicy::everything()
        : (p.syscall_mode == 2 && p.net_mode == 1
            ? profiles_i386::compiler() : profiles_i386::compiler_with_network());
    // the same W^X switch as the native profile above, in both directions
    if (p.syscall_mode == 0 && p.wx_protect) {
        compat.deny(90 /* old mmap: prot is behind a pointer */, 38 /* ENOSYS */);
        for (auto nr : {192u /* mmap2 */, 125u /* mprotect */})
            compat.deny_arg_all(nr, 2, kProtWriteExec, mud::SysAction::errno_, 1);
    }
    if (p.syscall_mode != 0 && !p.wx_protect)
        for (auto nr : {192u /* mmap2 */, 125u /* mprotect */}) compat.drop_arg_rules(nr, 2);
    if (p.syscall_mode != 0) profiles_i386::add_socket_families(compat);
    // kill goes to the same broker as the native one. The broker reads the
    // call's audit arch and maps i386 kill (37) onto the native decision.
    if (p.broker && p.syscall_mode != 0) compat.notify(37 /* kill */);
    if (ptys) ::mud::profiles::add_private_ptys(compat, 54 /* ioctl */);
    d = std::move(d).syscall_profile_i386(std::move(compat));
#endif
    d = std::move(d).syscall_profile(std::move(sp));

    // Resource caps. cgroup2 when the host delegates, rlimit as a backstop;
    // the report distinguishes the two rather than claiming both.
    if (p.memory_bytes) d = std::move(d).memory(Bytes{p.memory_bytes});
    else if (const std::uint64_t high = default_memory_high_bytes(); high)
        // No hard cap configured. A throttle still is safe to default,
        // because it cannot kill a build -- see default_memory_high_bytes.
        d = std::move(d).memory_high(Bytes{high});
    if (p.max_processes) d = std::move(d).processes(p.max_processes);
    if (p.cpu_percent) d = std::move(d).cpu_percent(p.cpu_percent);
    else
        // No quota configured. A WEIGHT is still safe to default: it changes
        // nothing on an idle machine (the guest gets every core), and under
        // contention the guest loses to anything at the default 100 -- your
        // editor, your browser, jibe itself. So a 12-way build can no
        // longer make the desktop unusable, without ever slowing a build that
        // is the only thing running. A quota could not make that trade.
        d = std::move(d).cpu_weight(25);
    // Descriptors: a separate lever from processes, because a runaway that
    // leaks fds exhausts the host's file table without ever forking.
    if (p.max_open_files) d = std::move(d).open_files(p.max_open_files);
    // Two different ceilings, deliberately both available. cpu_time bounds
    // total compute, so a process that sleeps forever is untouched; wall_clock
    // bounds elapsed time, so one that blocks forever is not. Neither
    // subsumes the other, and the tool layer's own timeout is a third thing
    // (it can be ignored by a child that traps SIGTERM -- these cannot).
    if (p.cpu_secs)
        d = std::move(d).cpu_time(Nanos{std::uint64_t{p.cpu_secs} * 1'000'000'000ull});
    if (p.wall_clock_secs)
        d = std::move(d).wall_clock(Nanos{std::uint64_t{p.wall_clock_secs} * 1'000'000'000ull});

    // Hostname. Not containment -- the guest cannot escalate either way -- but
    // the real host name leaks into build output, test snapshots and anything
    // that shells out to `hostname`, which makes those non-reproducible and
    // mildly fingerprintable. mudbin already defaults its PolicyData to
    // "sandbox"; this is the row that lets a user keep the real one when a
    // build genuinely depends on it. mudbin defaults to "sandbox", so off
    // has to clear it; an empty name skips sethostname and the new UTS
    // namespace keeps the host's own name.
    d = std::move(d).hostname(p.fake_hostname ? "sandbox" : "");

    // When the OOM killer has to pick, it should pick the sandboxed build,
    // not the user's editor or jibe itself. Balanced has no memory cap, so
    // this is the one thing standing between a runaway build and the desktop.
    d = std::move(d).oom_score_adj(500);

    // mudbin closes inherited fds unless told not to.
    if (!p.close_inherited_fds) d = std::move(d).unsafe_inherit_fds();

    // The mounts above then describe the tree for Landlock and the report only.
    if (entry) {
        for (const auto& m : entry->unmasked) d = std::move(d).deny(m);
        d = std::move(d).enter_tree();
    }

    return std::move(d).seal();
}

// execvp's lookup, done before the spawn: mudbin's guest calls execve. A
// name with a slash is a path already; anything not found stays as given,
// so the guest's execve reports the real error. Linux-only: the macOS
// backend spawns through posix_spawnp, which searches PATH itself.
std::string resolve_on_path(const std::string& name) {
    if (name.empty() || name.find('/') != std::string::npos) return name;
    const char* path = std::getenv("PATH");
    std::string_view rest = (path && *path) ? path : "/usr/local/bin:/usr/bin:/bin";
    while (true) {
        const auto colon = rest.find(':');
        std::string dir{rest.substr(0, colon)};
        if (dir.empty()) dir = ".";
        std::string full = dir + "/" + name;
        if (::access(full.c_str(), X_OK) == 0) return full;
        if (colon == std::string_view::npos) break;
        rest.remove_prefix(colon + 1);
    }
    return name;
}

}  // namespace

// The host's sandbox capabilities. Probed once (it forks), then reused: they
// don't change while jibe runs, and the Sandbox pane asks on every key.
const ::mud::HostCapabilities& host() {
    static const ::mud::HostCapabilities h = ::mud::probe_host();
    return h;
}
std::uint32_t landlock_abi() { return host().landlock_abi; }

namespace {
maya::snapshot<std::optional<::mud::HostCapabilities>>& preview_pin() {
    static maya::snapshot<std::optional<::mud::HostCapabilities>> pin;
    return pin;
}
}  // namespace
::mud::HostCapabilities preview_host() {
    if (auto p = preview_pin().load(); *p) return **p;
    return host();
}
void pin_host_for_preview(const ::mud::HostCapabilities& caps) {
    preview_pin().store(std::optional<::mud::HostCapabilities>{caps});
}

namespace {
maya::snapshot<std::uint64_t>& host_probes() {
    static maya::snapshot<std::uint64_t> n;
    return n;
}
// probe_host(), at most once per kHostReprobe. Lock-free read side.
::mud::HostCapabilities recent_host() {
    constexpr auto kHostReprobe = std::chrono::seconds{5};
    struct Probed {
        std::chrono::steady_clock::time_point at{};
        ::mud::HostCapabilities caps{};
    };
    static maya::snapshot<Probed> cache;
    const auto now = std::chrono::steady_clock::now();
    if (auto cur = cache.load(); cur->at.time_since_epoch().count() != 0 && now - cur->at < kHostReprobe)
        return cur->caps;
    (void)host_probes().update([](const std::uint64_t& n) { return n + 1; });
    Probed next{now, ::mud::probe_host()};
    auto caps = next.caps;
    cache.store(std::move(next));
    return caps;
}
}  // namespace
std::uint64_t host_probes_for_test() noexcept { return *host_probes().load(); }


bool available() {
    // mudbin's probe_host() forks and attempts the uid_map write rather than
    // reading sysctls -- so this is a faithful predictor of spawn(), not a
    // guess about the kernel's feature list.
    //
    // Not gated on user namespaces: on a host that denies them (Ubuntu 24.04's
    // AppArmor default, most containers) landlock and seccomp still build the
    // filesystem and syscall walls, and the wall report names what is lost.
    //
    // Gated on mudbin's Landlock floor instead: below it compile() refuses
    // every policy, so "available" would be a promise no spawn keeps.
    return mudbin_backend::host().landlock_abi >= ::mud::kLandlockAbiFloor;
}
// describe_state() (sandbox.cpp) names this floor and its kernel in words.
static_assert(::mud::kLandlockAbiFloor == 12, "update the Landlock floor in describe_state()");

Report describe(const Posture& p) { return describe_for_host(p, host()); }

Report describe_for_host(const Posture& p, const ::mud::HostCapabilities& h) {
    Report r;
    // model what spawn_argv will do on THIS host: with no netns, Full
    // network runs through a host-loopback proxy pinned by landlock. the port
    // only exists at spawn time; any nonzero value compiles the same plan
    // shape, so the report describes the real boundary.
    const bool host_proxy = p.net_mode == 0 /* Full */ && !h.net_namespaces;
    // In a session commands enter the session's tree; describe that plan.
    const TreeEntry entry;
    const std::uint16_t port = host_proxy ? kProxyPort : 0;
    auto sealed = ::jibe::util::in_session() ? build_policy(p, port, Pseudo::session, &entry)
                                             : build_policy(p, port);
    auto compiled = compile(sealed, h);
    if (!compiled) {
        r.ok = false;
        r.detail = std::string{compiled.error().mechanism};
        return r;
    }
    r.ok = true;
    for (int i = 0; i < static_cast<int>(CapId::count_); ++i) {
        auto id = static_cast<CapId>(i);
        auto s = compiled->guarantees.strength(id);
        Wall w;
        w.name = ::mud::cap_name(id);
        w.strength = s == Enforcement::strong    ? "strong"
                     : s == Enforcement::partial ? "partial"
                                                 : "none";
        // The receipt. mudbin already knows this; not copying it out was the
        // difference between "the sandbox is active" and "filesystem.read is
        // strong via landlock abi 10", and only the second is checkable.
        w.mechanism = compiled->guarantees.mechanism(id);
        r.walls.push_back(std::move(w));
    }
    return r;
}

SpawnResult spawn_argv(const Posture& p, const std::vector<std::string>& argv_in,
                       int stdout_fd, int stderr_fd,
                       const std::vector<std::pair<std::string, std::string>>& env,
                       int stdin_fd) {
    SpawnResult out;

    if (argv_in.empty()) {
        out.start_error = "mudbin: empty argv";
        return out;
    }

    // ── No network namespace: the proxy moves to the host's loopback ──
    //
    // Full network is "through jibe's proxy, nowhere else". With a netns
    // the kernel gives the box no other route. Without one (Ubuntu 24.04's
    // AppArmor default) the box shares the host stack, and the guest used to
    // get the host network unfiltered: no RFC1918 refusal, no metadata
    // refusal, no allowlist. So start the SAME proxy on a kernel-chosen
    // host loopback port and let mudbin pin the guest to that one port with
    // landlock (TCP; UDP too on abi 10+). Fail closed if the listener cannot
    // be opened: no proxy means no network, never open network.
    const auto host_now = recent_host();
    std::shared_ptr<netproxy::Proxy> host_proxy;
    std::uint16_t host_proxy_port = 0;
    if (p.net_mode == 0 /* Full */ && !host_now.net_namespaces) {
        const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof a;
        if (fd < 0 || ::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0
            || ::listen(fd, 128) != 0
            || ::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len) != 0) {
            if (fd >= 0) ::close(fd);
            out.start_error = "sandbox: no network namespace on this host, and the "
                              "host-side proxy could not start; refusing to run with "
                              "the network open";
            return out;
        }
        host_proxy_port = ntohs(a.sin_port);
        host_proxy = std::make_shared<netproxy::Proxy>();
        if (!host_proxy->start(fd, p.allow_hosts)) {
            out.start_error = "sandbox: host-side proxy failed to start; refusing to "
                              "run with the network open";
            return out;
        }
    }

    // In a session every command enters the tree the session built for its
    // workspace, and there is no other way in: the harness itself sees the host.
    int tree = -1;
    TreeEntry entry;
    if (::jibe::util::in_session()) {
        tree = tree_for(p.workspace);
        if (tree < 0) {
            out.start_error = "sandbox: the session built no command tree for " + p.workspace;
            return out;
        }
        // Deleted from outside (a cache cleaner): it stays mounted, and nothing can be created in it.
        if (struct stat st{}; ::stat("/tmp", &st) == 0 && st.st_nlink == 0) {
            out.start_error = std::string{"sandbox: this session's /tmp folder was deleted from outside. "} + kRestart;
            return out;
        }
        // Nobody here can put the mount back. Running on would let a command plant settings or
        // hooks that the user's own git, outside the sandbox, then executes.
        if (const auto lost = lost_pin(tree, pins_of(tree))) {
            AGT_LOG(Tool, Warn, "sandbox.pin.lost", "path={}", *lost);
            out.start_error = "sandbox: '" + *lost + "' was replaced or deleted from outside this session (`git config` "
                              "in another terminal does that), so it is no longer write-protected here. " + kRestart;
            return out;
        }
        for (const auto& m : p.masked)
            if (unmasked_in_tree(tree, m)) entry.unmasked.push_back(m);
        // Those are denied by path, so a command can rename one: follow the file itself.
        entry.unmasked = ::jibe::tools::util::follow_secrets(p.workspace, entry.unmasked);
    }
    // Outside a session a host without mount namespaces denies every mask by path.
    const auto standalone = [&] {
        auto followed = p;
        followed.masked = ::jibe::tools::util::follow_secrets(p.workspace, p.masked);
        return build_policy(followed, host_proxy_port);
    };
    auto sealed = tree >= 0 ? build_policy(p, host_proxy_port, Pseudo::session, &entry) : standalone();
    // A recent probe, not a fresh one per command: probe_host() forks six
    // throwaway children (userns, mount/net ns, user-notif, cgroup) and was
    // ~15% of every sandboxed `true`. Re-probed every few seconds, so a
    // kernel or cgroup change still reaches the next command promptly; a
    // spawn that then fails on a stale yes is reported, not silent.
    auto compiled = compile(sealed, host_now);
    if (!compiled) {
        out.start_error = "mudbin: compile failed: " + std::string{compiled.error().mechanism};
        return out;
    }

    // "No network" is a promise the user chose (the pane's None, the locked
    // posture, `run --no-network`). mudbin keeps it with an empty netns, or
    // without one by handling landlock's TCP+UDP rights and granting none
    // (abi 10+). On a host that can do neither, compile() succeeds but
    // reports network.isolation below strong, and the guest would keep some
    // of the host's network. Refuse instead -- fail closed, and say why.
    if (p.net_mode == 1 /* None */
        && compiled->guarantees.strength(CapId::net_isolation) != Enforcement::strong) {
        out.start_error =
            "sandbox: network is set to None but this host can't fully isolate it "
            "(no network namespace, and landlock is too old to block both TCP and "
            "UDP -- needs kernel 6.15+); refusing to run with the network open";
        return out;
    }

    // The caller's argv reaches the child exactly as given. No `sh -c`
    // here: a commit message with quotes or a `$` in it must not be
    // re-parsed on the way in, which is the whole reason the argv form
    // exists beside the shell one.
    std::vector<const char*> argv;
    argv.reserve(argv_in.size() + 1);
    for (const auto& a : argv_in) argv.push_back(a.c_str());
    argv.push_back(nullptr);
    // mudbin calls execve, which does no PATH lookup, so a bare "git" came
    // back as exit 127. Resolve it here, in the parent, the way execvp would.
    const std::string program = resolve_on_path(argv_in.front());
    // The request's env, layered on a FILTERED copy of ours, as a ready envp:
    // the child can't build one (it may not allocate). Always built here --
    // a null envp would hand the guest jibe's whole environ.
    std::vector<std::string> env_store;
    std::vector<const char*> envp;
    {
        for (char** e = ::environ; e && *e; ++e) {
            const std::string_view kv{*e};
            const auto key = kv.substr(0, kv.find('='));
            if (!box_env_keeps(key, p.env_scope, p.env_keep,
                               key.size() < kv.size() ? kv.substr(key.size() + 1)
                                                      : std::string_view{}))
                continue;
            bool overridden = false;
            for (const auto& [k, v] : env) if (k == key) { overridden = true; break; }
            if (!overridden) env_store.emplace_back(kv);
        }
        for (const auto& [k, v] : env) env_store.push_back(k + "=" + v);
        for (const auto& [k, v] : p.extra_env) {
            bool overridden = false;
            for (const auto& [rk, rv] : env) if (rk == k) { overridden = true; break; }
            if (!overridden) env_store.push_back(k + "=" + v);
        }
        // The guest's route off its own loopback. Every spelling is set
        // because the toolchain is not consistent: curl reads
        // http_proxy/https_proxy and ALL_PROXY, git reads http_proxy,
        // npm/pip/cargo want the uppercase forms, go reads HTTP(S)_PROXY.
        // One address under all of them, so no tool bypasses the proxy just
        // by not being asked.
        //
        // No NO_PROXY for localhost: inside the box localhost IS the proxy,
        // and an exemption there would break the connection rather than open
        // a hole, because nothing else is listening in that namespace.
        //
        // Full only: under Ports every connection is redirected to jibe without
        // the guest's help, and nothing listens for an explicit proxy.
        if (p.net_mode == 0 /* Full */) {
            const std::string addr = "http://127.0.0.1:"
                + std::to_string(host_proxy_port ? host_proxy_port : kProxyPort);
            for (const char* k : {"http_proxy", "https_proxy", "HTTP_PROXY",
                                  "HTTPS_PROXY", "ALL_PROXY", "all_proxy"}) {
                bool have = false;
                for (const auto& [ek, ev] : env) if (ek == k) { have = true; break; }
                if (!have) env_store.push_back(std::string{k} + "=" + addr);
            }
        }
        envp.reserve(env_store.size() + 1);
        for (const auto& s : env_store) envp.push_back(s.c_str());
        envp.push_back(nullptr);
    }
    Command cmd{program.c_str(), argv.data(), envp.data()};
    // stdin from /dev/null explicitly rather than inherited -- a guest that can
    // read the user's terminal can prompt them, and nothing a tool runs should.
    // A caller with something to feed it (a hook's payload) passes a pipe.
    cmd.stdin_fd = stdin_fd >= 0 ? stdin_fd : Command::kDevNull;
    cmd.stdout_fd = stdout_fd;
    cmd.stderr_fd = stderr_fd;
    cmd.tree_fd = tree;

    // Hold the compiled posture for as long as the guest runs. It OWNS the
    // cgroup: letting it die closes the handle and rmdirs the group, which
    // would both drop the limits and lose the only reliable way to kill the
    // tree. shared_ptr because the kill hook below outlives this function.
    using Compiled = std::remove_reference_t<decltype(*compiled)>;
    auto held = std::make_shared<Compiled>(std::move(*compiled));

    // spawn_in, NOT spawn. spawn() forwards an EMPTY group, and spawn_in only
    // ever looks at the group it is handed -- never at the compiled posture --
    // so the plain call left the guest in no cgroup at all. describe() was
    // meanwhile reporting `resource.memory strong via cgroup2` off the same
    // compile, so the pane advertised a wall that was never erected. One call,
    // two things fixed: the limits now bind, and the group exists to kill.
    auto spawned = spawn_in(held->plan, cmd, held->cgroup);
    if (!spawned) {
        out.start_error = "mudbin: spawn failed: " + std::string{spawned.error().mechanism} +
                          " (errno " + std::to_string(spawned.error().sys_errno) + ")";
        return out;
    }

    out.started = true;
    out.pid = spawned->pid;
    out.pidfd = spawned->pidfd;

    // The guest's outbound network, filtered.
    //
    // mudbin put the box in its own network namespace and opened one
    // listener on its loopback; from here we accept on that descriptor and
    // decide what each connection may dial. Without this the box has no
    // route anywhere, so a failure to start is fail-CLOSED (the guest's
    // connections are refused) rather than fail-open.
    //
    // Lifetime rides in the closure the same way the broker's listener does:
    // SpawnResult is copyable and a Proxy is not, so the shared_ptr is what
    // makes "the proxy dies when the command's result does" true without the
    // runner having to know it exists.
    if (spawned->proxy_listen_fd >= 0 && spawned->dns_fd >= 0) {
        // Ports: the redirected network. DNS goes to the resolver the host uses.
        std::string resolver;
        if (std::ifstream f{"/etc/resolv.conf"}; f)
            resolver = netproxy::first_nameserver(std::string{std::istreambuf_iterator<char>{f}, {}});
        auto proxy = std::make_shared<netproxy::Proxy>();
        if (proxy->start_redirected({spawned->proxy_listen_fd, spawned->proxy6_listen_fd, spawned->dns_fd,
                                     spawned->dns6_fd},
                                    p.allow_ports, resolver)) {
            AGT_LOG(Tool, Debug, "sandbox.proxy.up", "redirected pid={} resolver={} ipv6={}", spawned->pid,
                    resolver, spawned->proxy6_listen_fd >= 0);
            out.net_proxy = std::move(proxy);
        } else {
            AGT_LOG(Tool, Warn, "sandbox.proxy.start_failed", "redirected pid={}", spawned->pid);
        }
    } else if (spawned->proxy_listen_fd >= 0) {
        auto proxy = std::make_shared<netproxy::Proxy>();
        if (proxy->start(spawned->proxy_listen_fd, p.allow_hosts)) {
            AGT_LOG(Tool, Debug, "sandbox.proxy.up", "port={} pid={} netns={}",
                    spawned->proxy_port, spawned->pid, spawned->proxy_netns_ino);
            out.net_proxy = std::move(proxy);
        } else {
            AGT_LOG(Tool, Warn, "sandbox.proxy.start_failed", "pid={}", spawned->pid);
        }
    } else if (host_proxy) {
        // the host-loopback fallback, started before the spawn so the port
        // existed for the guest's env and mudbin's landlock rule.
        AGT_LOG(Tool, Debug, "sandbox.proxy.up", "host-loopback port={} pid={}",
                host_proxy_port, spawned->pid);
        out.net_proxy = std::move(host_proxy);
    }

    // Killing the tree, when the kernel gives us the means (cgroup.kill,
    // 5.14+). Left empty otherwise so the runner keeps its process-group
    // fallback rather than believing a kill that did nothing.
    if (held->cgroup.valid() && held->cgroup.kill_supported()) {
        out.kill_tree = [held]() -> bool { return held->cgroup.kill().has_value(); };
    }

    // The seccomp listener, when the policy brokers syscalls.
    //
    // mudbin hands the listener to the CALLER, and the caller must answer
    // every notification: the kernel blocks the guest thread until someone
    // responds, so an unpolled listener is a hang rather than a weaker wall.
    // The subprocess runner polls `supervisor_fd` alongside the output pipe and
    // calls `service_broker` when it is readable.
    if (spawned->notify_fd >= 0) {
        out.supervisor_fd = spawned->notify_fd;

        // The listener lives in the closure, by shared_ptr, because
        // SpawnResult is copyable and a Listener is not. It closes when the
        // last copy of the callback dies, which is the right lifetime: the
        // runner drops the callback when the command ends.
        auto listener = std::make_shared<::mud::broker::Listener>(
            ::mud::OwnedFd{spawned->notify_fd});
        // The guest's own pid doubles as its process group: mudbin calls
        // setsid() (new_session), so the child leads its own group and every
        // descendant inherits it. That is what makes "inside my own group" a
        // decidable question from a scalar.
        const std::uint32_t guest_pid = static_cast<std::uint32_t>(spawned->pid);

        out.service_broker = [listener, guest_pid]() -> bool {
            auto req = listener->next();
            if (!req) return false;   // guest gone, or the fd closed

            broker::Event ev;
            // i386 numbers mean different calls. The only i386 notify rule is
            // kill (37), so it is mapped to the native kill; anything else
            // from that ABI is refused rather than misread.
            constexpr std::uint32_t kAuditArchI386 = 0x40000003u;
            auto nr = req->nr;
            bool foreign = false;
            if (req->arch == kAuditArchI386) {
#if defined(SYS_kill)
                if (nr == 37) nr = static_cast<::mud::SysNr>(SYS_kill);
                else foreign = true;
#else
                foreign = true;
#endif
            }
            const auto verdict = foreign
                ? broker::Verdict::Deny
                : broker::decide(nr, req->args, req->pid, guest_pid, &ev);

            // THE CHECK EVERY IMPLEMENTATION GETS WRONG, done immediately
            // before responding.
            //
            // A notification id can be reused once its thread is gone. If the
            // guest thread died between `next()` and here, responding would
            // answer a DIFFERENT syscall than the one we judged -- the kernel
            // offers no other way to close that race, which is why
            // seccomp_unotify(2) documents the ID_VALID ioctl as mandatory
            // rather than advisory.
            //
            // Returning true (not false) on a dead notification: the listener
            // itself is still fine, only this request is stale. Tearing down
            // the supervisor here would strand every later brokered call.
            if (!listener->still_valid(*req)) {
                AGT_LOG(Tool, Debug, "sandbox.broker",
                        "notification went stale before the response; dropped");
                return true;
            }

            const auto decision = verdict == broker::Verdict::Allow
                                      ? ::mud::broker::Decision::allow_it()
                                      : ::mud::broker::Decision::deny_it(EPERM);

            // Logged at every outcome, because this is the audit trail that
            // makes the sandbox teachable. "your build failed" says nothing;
            // "cargo tried ptrace ATTACH pid=1 and was denied" says what the
            // toolchain does and what to allow if you disagree.
            AGT_LOG(Tool, Info, "sandbox.broker", "{} {} {}",
                    ev.syscall, ev.detail, ev.allowed ? "allowed" : "DENIED");

            // And into the feed the settings pane reads. record() ignores
            // allows, so this is the denial path only -- the log is the trace,
            // the feed is the security surface.
            //
            // Called from a tool WORKER thread; the feed takes a lock for
            // exactly this reason.
            broker::record(ev);

            if (!listener->respond(*req, decision)) {
                // Responding failed, which usually means the guest died while
                // we were deciding. Not an error worth tearing down for; the
                // next next() will report the listener finished.
                AGT_LOG(Tool, Debug, "sandbox.broker", "respond failed");
            }
            return true;
        };
    }
    return out;
}

// The shell form is the argv form with a shell in front of it. Pipes,
// redirects and globs are part of what a shell tool is for, so this is a
// genuine convenience rather than a second implementation -- there is one
// spawn path and it is above.
SpawnResult spawn_shell(const Posture& p, const std::string& shell_cmd, int stdout_fd,
                        int stderr_fd, int stdin_fd) {
    return spawn_argv(p, {"/bin/sh", "-c", shell_cmd}, stdout_fd, stderr_fd, {}, stdin_fd);
}

std::vector<Grant> command_grants(const Posture& p) {
    // Full network adds no filesystem grant, so the proxy port is irrelevant here.
    const auto sealed = build_policy(p);
    std::vector<Grant> out;
    for (const auto& g : sealed.data().mounts.implied_authority().grants())
        if (!g.rights.is_nothing()) out.push_back({g.path, g.rights.bits()});
    for (const auto& g : sealed.data().fs.grants())
        if (!g.rights.is_nothing()) out.push_back({g.path, g.rights.bits()});
    return out;
}

SetupNeeds command_setup_needs(const Posture& p) {
    // Uncached: recent_host() would keep this pre-confinement probe for later
    // commands. Mounts off, as after confinement. Cgroups off: compile() would
    // create one, and attaching to it needs nothing more (abi12_probe).
    auto h = ::mud::probe_host();
    h.mount_namespaces = false;
    h.cgroups = ::mud::cgroup::Availability::absent;
    // The posture is sealed at startup (set_config), so one network mode serves the whole session.
    // Commands in a session enter their tree: no mounts of their own, a copy and a setns.
    const TreeEntry entry;
    const std::uint16_t port = p.net_mode == 0 && !h.net_namespaces ? 1 : 0;
    const auto sealed = build_policy(p, port, Pseudo::session, &entry);
    const auto compiled = compile(sealed, h);
    if (!compiled) return {};   // this host refuses the posture: no command will spawn
    const auto n = ::mud::setup_needs(compiled->plan);
    return SetupNeeds{n.namespaces.bits(), n.caps.bits()};
}

std::string session_unavailable() {
    const auto& h = host();
    if (h.landlock_abi < ::mud::kLandlockAbiFloor)
        return h.landlock_abi == 0
            ? "Landlock is unavailable here (it needs Linux 7.4, and a sandbox such as jibe's own shell blocks it)"
            : "Landlock ABI 12 is missing (needs Linux 7.4 or later)";
    if (!h.user_namespaces) return "unprivileged user namespaces are disabled on this host";
    if (!h.pid_namespaces) return "pid namespaces are unavailable";
    if (!h.mount_namespaces)
        return "mounts are refused here (is jibe running inside another sandbox, such as jibe's own shell?)";
    return {};
}

SessionStart spawn_session(const SessionSpec& s, const char* program, const char* const* argv,
                           const char* const* envp) {
    SessionStart out;
    // The tree: the host's whole tree, its own /proc listing only what the
    // harness may trace, a private /tmp, and the trust pins read-only.
    auto d = Policy<Draft>{};
    d = std::move(d).dev_bind("/", "/");
    d = std::move(d).proc_fs("/proc", ProcView::ptraceable);
    d = std::move(d).bind(s.tmp_dir, "/tmp");
    for (const auto& p : s.rebind) d = std::move(d).bind_try(p, p, /*ro=*/false);
    for (const auto& a : s.anchors) d = std::move(d).bind_try(a, a, /*ro=*/false);
    for (const auto& r : s.pins_ro) d = std::move(d).bind_try(r, r, /*ro=*/true);
    // After /tmp is bound from inside it. The command trees are built from this view, so no
    // scope or extra path shows another session's /tmp; confine() checks that it took.
    d = std::move(d).mask(s.hide);
    // The harness keeps the host network and every syscall; its own Landlock
    // domain (session::confine) and each command's mudbin plan are the walls.
    d = std::move(d).connect("", 0).unix_sockets();
    d = std::move(d).syscall_profile(SyscallPolicy::everything());
    d = std::move(d).syscall_profile_i386(SyscallPolicy::everything());
    d = std::move(d).allow_fork().allow_exec();
    // The harness creates its commands' namespaces; the session's layer allows exactly that.
    d = std::move(d).delegate(::mud::NsTypes{s.delegate.namespaces}, ::mud::Caps{s.delegate.caps});
    // Each command's exact view, built here where mounting still works.
    if (s.trees.size() > kCommandTrees) {
        out.error = "cannot plan the session: too many command trees";
        return out;
    }
    for (std::size_t k = 0; k < s.trees.size(); ++k)
        d = std::move(d).command_tree(build_policy(s.trees[k], 0, Pseudo::session),
                                      kCommandTreeFd + static_cast<int>(k));
    d = std::move(d).workdir(s.cwd);
    d = std::move(d).die_with_parent();
    const auto sealed = std::move(d).seal();

    // Only user, mount and pid namespaces; no seccomp and no cgroup of its own.
    auto h = host();
    h.net_namespaces = h.uts_namespaces = h.ipc_namespaces = h.cgroup_namespaces = false;
    h.seccomp = h.seccomp_user_notif = false;
    h.cgroups = ::mud::cgroup::Availability::absent;
    h.cgroup_memory = h.cgroup_pids = h.cgroup_cpu = false;
    auto compiled = compile(sealed, h);
    if (!compiled) {
        out.error = "cannot plan the session: " + std::string{compiled.error().mechanism};
        return out;
    }
    Command cmd{program, argv, envp};   // stdio is inherited: the harness owns the terminal
    auto spawned = spawn(compiled->plan, cmd);
    if (!spawned) {
        out.error = "cannot start the session: " + std::string{spawned.error().mechanism}
                  + " (" + std::strerror(spawned.error().sys_errno) + ")";
        return out;
    }
    out.pid = spawned->pid;
    out.pidfd = spawned->pidfd;
    return out;
}

namespace {
// Written once by adopt_command_trees, before P2 starts a thread; read-only after.
struct AdoptedTree {
    ::mud::OwnedFd fd;
    std::filesystem::path root;       // the workspace the session built it for
    std::vector<std::string> pins;    // mounts in it when the session started
};
std::array<AdoptedTree, kCommandTrees>& command_trees() {
    static std::array<AdoptedTree, kCommandTrees> trees;
    return trees;
}

[[nodiscard]] bool is_mount_in_tree(int tree, const std::string& path) {
    const ::mud::OwnedFd fd{open_in_tree(tree, path)};
    struct statx sx{};
    return fd.valid() && ::statx(fd.get(), "", AT_EMPTY_PATH, STATX_TYPE, &sx) == 0
        && (sx.stx_attributes & STATX_ATTR_MOUNT_ROOT);
}

// The root of a detached mount tree: a mount root that is in no mount
// namespace this process can list.
bool is_detached_tree(int fd) {
    struct statx sx{};
    if (::statx(fd, "", AT_EMPTY_PATH, STATX_TYPE | STATX_MNT_ID, &sx) != 0) return false;
    if (!S_ISDIR(sx.stx_mode) || !(sx.stx_mask & STATX_MNT_ID) || !(sx.stx_attributes & STATX_ATTR_MOUNT_ROOT))
        return false;
    std::ifstream f("/proc/self/mountinfo");
    if (!f) return false;
    for (std::string line; std::getline(f, line);) {
        std::uint64_t id = 0;
        const auto [end, ec] = std::from_chars(line.data(), line.data() + line.size(), id);
        if (ec == std::errc{} && id == sx.stx_mnt_id) return false;
    }
    return true;
}
}  // namespace

void adopt_command_trees(const Posture& workspace, const Posture* repo) {
    const Posture* const from[kCommandTrees] = {&workspace,
                                                repo && repo->workspace != workspace.workspace ? repo : nullptr};
    for (std::size_t k = 0; k < kCommandTrees; ++k) {
        const int fd = kCommandTreeFd + static_cast<int>(k);
        if (!from[k] || ::fcntl(fd, F_SETFD, FD_CLOEXEC) != 0 || !is_detached_tree(fd)) continue;
        AdoptedTree t{::mud::OwnedFd{fd}, std::filesystem::path{from[k]->workspace}.lexically_normal(), {}};
        // Only what is a mount now: a repo made later never had one, and must not count as lost.
        for (const auto* paths : {&from[k]->handoff_ro, &from[k]->handoff_anchor})
            for (const auto& p : *paths)
                if (is_mount_in_tree(fd, p)) t.pins.push_back(p);
        command_trees()[k] = std::move(t);
    }
}

std::optional<std::string> lost_pin(int tree, const std::vector<std::string>& pins) {
    const auto it = std::ranges::find_if_not(pins, [&](const std::string& p) { return is_mount_in_tree(tree, p); });
    return it == pins.end() ? std::nullopt : std::optional{*it};
}

int command_tree_fd(std::size_t slot) {
    return slot < kCommandTrees ? command_trees()[slot].fd.get() : -1;
}

int open_in_tree(int tree, const std::string& path) {
    const auto rel = path.find_first_not_of('/');
    if (rel == std::string::npos) return ::fcntl(tree, F_DUPFD_CLOEXEC, 0);
    constexpr long kOpenat2 = 437;   // every Linux arch
    constexpr std::uint64_t kResolveBeneath = 0x08, kResolveNoMagiclinks = 0x02;
    struct OpenHow { std::uint64_t flags, mode, resolve; };
    const OpenHow how{O_PATH | O_CLOEXEC | O_NOFOLLOW, 0, kResolveBeneath | kResolveNoMagiclinks};
    return static_cast<int>(::syscall(kOpenat2, tree, path.c_str() + rel, &how, sizeof how));
}

namespace {
// The tree built for `workspace`: its own slot, else the workspace's when it lies within.
[[nodiscard]] int tree_for(const std::string& workspace) {
    const auto w = std::filesystem::path{workspace}.lexically_normal();
    const auto within = [&](const std::filesystem::path& root) {
        return !root.empty() && std::mismatch(root.begin(), root.end(), w.begin(), w.end()).first == root.end();
    };
    const auto& t = command_trees();
    if (t[1].fd.valid() && t[1].root == w) return t[1].fd.get();
    if (t[0].fd.valid() && within(t[0].root)) return t[0].fd.get();
    return -1;
}

[[nodiscard]] const std::vector<std::string>& pins_of(int tree) {
    static const std::vector<std::string> none;
    for (const auto& t : command_trees())
        if (t.fd.valid() && t.fd.get() == tree) return t.pins;
    return none;
}

// Something at a masked path that is not the tree's own mask (a mount root with mudbin's
// stamp: times 0, an empty file or a directory), so it appeared later. Unknown counts as yes.
[[nodiscard]] bool unmasked_in_tree(int tree, const std::string& path) {
    const int fd = open_in_tree(tree, path);
    if (fd < 0) return errno != ENOENT && errno != ENOTDIR;
    struct statx sx{};
    const bool ok = ::statx(fd, "", AT_EMPTY_PATH, STATX_TYPE | STATX_SIZE | STATX_MTIME, &sx) == 0;
    ::close(fd);
    const bool mask = ok && (sx.stx_attributes & STATX_ATTR_MOUNT_ROOT) && sx.stx_mtime.tv_sec == 0
        && (S_ISDIR(sx.stx_mode) || (S_ISREG(sx.stx_mode) && sx.stx_size == 0));
    return !mask;
}
}  // namespace

std::vector<TreeGrant> command_tree_grants(const Posture& p) {
    std::vector<TreeGrant> out;
    for (auto& g : build_policy(p, 0, Pseudo::session).data().mounts.tree_grants())
        out.push_back({std::move(g.path), g.rights.bits(), std::move(g.source)});
    return out;
}


}  // namespace jibe::tools::util::sandbox::mudbin_backend

