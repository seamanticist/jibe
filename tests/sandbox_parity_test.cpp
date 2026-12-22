// jibe's sandbox: backend selection, what the model is told, denial
// annotations, credential masks, and mudbin's guarantees.
//
// There used to be a second implementation in mcp-cpp that had to agree with
// this one. mcp-cpp runs nothing itself any more (every command goes through
// jibe's exec), so there is one sandbox and nothing to keep in step.

#include <maya/core/target.hpp>
#include "agtest.hpp"

#include "jibe/tool/util/sandbox.hpp"
#include "jibe/tool/util/fs_helpers.hpp"   // set_workspace_root: a posture over a fixture repo
#include "jibe/tool/util/sandbox_broker.hpp"   // blocked_feed: file denials
#include "jibe/domain/sandbox_config.hpp"   // Config's default backend
#include "jibe/prefill/gather.hpp"           // default_system_prompt — the sandbox stanza

// Linux-only, like mudbin's apply step. The userns case below compiles a
// plan for a DESCRIBED host, which is portable, but the policy types it needs
// are not.
#include "jibe/tool/file/paths.hpp"           // bounds_of: what the file tools refuse
#include "jibe/tool/util/sandbox_mudbin.hpp"
#include "jibe/util/user_root.hpp"
#include <mudbin/plan/compile.hpp>
#include <mudbin/policy/policy.hpp>
#include <mudbin/policy/profiles.hpp>
#include <unistd.h>   // getpid: a private home per run

#include <cstdlib>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>

namespace ag = jibe::tools::util::sandbox;
namespace sandbox_cfg = jibe::sandbox_cfg;

TEST_CASE("sandbox: mudbin does not need a user namespace to be useful") {
    // The Ubuntu 24.04 case (KhazAkar's issue). That host ships an AppArmor
    // profile denying the uid_map write to unconfined binaries, so bwrap dies
    // with "setting up uid map: permission denied" and jibe reported no
    // backend at all -- the default is bwrap, bwrap failed, nothing looked
    // further.
    //
    // mudbin's availability used to copy bwrap's precondition
    // (user_namespaces && mount_namespaces), which meant copying bwrap's
    // failure and made the second backend useless on exactly the host that
    // needed it. landlock and seccomp are UNPRIVILEGED mechanisms: neither
    // needs a namespace, and AppArmor's userns restriction does not touch
    // them.
    //
    // Measured through compile() on a described host, because this machine
    // has working namespaces and cannot be made not to. What survives with
    // userns off:
    //
    //   filesystem.read/write/exec  strong   landlock
    //   syscall.filter              strong   seccomp-bpf
    //   resource.memory             strong   cgroup2 memory.max
    //   privilege.drop              strong   no_new_privs + empty bounding set
    //
    // ...and what does not: network.isolation and process.isolation, both of
    // which genuinely need namespaces. That is a real downgrade, reported per
    // capability rather than papered over.
    using namespace ::mud;

    auto host = probe_host();
    host.user_namespaces = false;
    host.mount_namespaces = false;
    host.pid_namespaces = false;
    host.net_namespaces = false;
    host.uts_namespaces = false;

    // Skip where mudbin refuses every policy.
    if (host.landlock_abi < kLandlockAbiFloor) return;

    auto d = Policy<Draft>{};
    d = std::move(d).ro_bind("/usr", "/usr");
    d = std::move(d).bind("/tmp", "/tmp");
    d = std::move(d).syscall_profile(profiles::compiler_with_network());

    auto compiled = compile(std::move(d).seal(), host);
    REQUIRE(compiled.has_value());

    // The filesystem boundary is the one that matters: it is what keeps an
    // approved command out of ~/.ssh. If this is `none`, mudbin has nothing
    // to offer on such a host and the availability floor below is wrong.
    CHECK(compiled->guarantees.strength(CapId::fs_read) != Enforcement::none);
    CHECK(compiled->guarantees.strength(CapId::fs_write) != Enforcement::none);
    if (host.seccomp)
        CHECK(compiled->guarantees.strength(CapId::syscall_filter) !=
              Enforcement::none);

    // And the honest part: namespace-backed walls are gone, not silently
    // claimed. A report that said `strong` here would be the exact lie this
    // subsystem exists to prevent.
    CHECK(compiled->guarantees.strength(CapId::proc_isolation) == Enforcement::none);
}

TEST_CASE("sandbox: jibe's own config is read-only in the box (roadmap step 4)") {
    // The workspace at $HOME exposes ~/.jibe through the workspace bind:
    // settings.json (the policy itself), mcp.json and the approval store. The
    // posture has to carry them as read-only binds, and the result has to
    // compile on both host shapes -- a wall that makes the posture refuse on
    // Ubuntu would turn "read-only config" into "no sandbox".
    namespace fs = std::filesystem;
    namespace cb = jibe::tools::util::sandbox::mudbin_backend;
    const char* prev = std::getenv("JIBE_HOME");
    const std::string saved = prev ? prev : "";
    const fs::path home = fs::temp_directory_path() /
        ("jibe_own_posture_" + std::to_string(static_cast<long long>(::getpid())));
    std::error_code ec;
    fs::create_directories(home / ".jibe" / "state", ec);
    { std::ofstream(home / ".jibe" / "settings.json") << "{}\n"; }
    ::setenv("JIBE_HOME", (home / ".jibe").c_str(), 1);

    ag::reset_config_for_test();
    ag::set_config(sandbox_cfg::Config{});
    auto p = ag::mudbin_posture_for_test();
    const std::string own = fs::canonical(home / ".jibe", ec).string();
    CHECK(std::ranges::find(p.own_config_ro, own) != p.own_config_ro.end());
    CHECK(std::ranges::find(p.own_config_ro, own + "/state") != p.own_config_ro.end());

    // Workspace = the home that holds it, the case where it matters.
    p.workspace = p.cwd = fs::canonical(home, ec).string();
    auto host = ::mud::probe_host();
    if (host.landlock_abi >= ::mud::kLandlockAbiFloor) {
        const auto with_ns = cb::describe_for_host(p, host);
        INFO(with_ns.detail);
        CHECK(with_ns.ok);
        host.user_namespaces = host.mount_namespaces = host.pid_namespaces =
            host.net_namespaces = host.uts_namespaces = host.ipc_namespaces =
            host.cgroup_namespaces = false;
        const auto no_ns = cb::describe_for_host(p, host);
        INFO(no_ns.detail);
        CHECK(no_ns.ok);
    }

    if (prev) ::setenv("JIBE_HOME", saved.c_str(), 1); else ::unsetenv("JIBE_HOME");
    ag::reset_config_for_test();
    fs::remove_all(home, ec);
}

TEST_CASE("sandbox: jibe's stores are hidden wherever they were moved, and read-only under /tmp") {
    namespace fs = std::filesystem;
    namespace cb = jibe::tools::util::sandbox::mudbin_backend;
    namespace tf = jibe::tools::file;
    std::string made = "/tmp/jibe-stores-XXXXXX";
    REQUIRE(::mkdtemp(made.data()) != nullptr);
    const fs::path base = fs::canonical(made), home = base / "home", creds = base / "creds";
    for (const char* d : {"home/state", "home/threads", "home/cache", "creds"}) fs::create_directories(base / d);
    { std::ofstream(home / "settings.json") << "{}\n"; }
    struct Env {
        const char* name;
        std::optional<std::string> was;
        Env(const char* n, const std::string& v) : name(n) {
            if (const char* o = std::getenv(n)) was = o;
            ::setenv(n, v.c_str(), 1);
        }
        ~Env() { if (was) ::setenv(name, was->c_str(), 1); else ::unsetenv(name); }
    };
    {
        const Env h{"JIBE_HOME", home.string()}, c{"JIBE_CREDENTIALS_DIR", creds.string()};
        ag::reset_config_for_test();
        ag::set_config(sandbox_cfg::Config{});
        const auto p = ag::mudbin_posture_for_test();
        for (const auto& hidden : {creds, home / "threads", home / "memory.jsonl", home / "credentials.json"}) {
            INFO(hidden.string());
            CHECK(std::ranges::contains(p.masked, hidden.string()));
        }
        // A session's /tmp holds what of the host's /tmp the session needs: writable but for these.
        const auto grants = cb::command_tree_grants(p);
        const auto rights = [&](const fs::path& at) {
            const auto g = std::ranges::find(grants, at.string(), &cb::TreeGrant::path);
            return g == grants.end() ? std::optional<::mud::FileRights>{} : ::mud::FileRights{g->rights};
        };
        const auto writes = ::mud::FileRights::all().bits() & ~::mud::FileRights::exec().bits();
        for (const auto& own : {home, home / "state", home / "cache"}) {
            INFO(own.string());
            REQUIRE(rights(own));
            CHECK((rights(own)->bits() & writes) == 0);
        }
        CHECK_FALSE(rights(creds));   // masked: nothing at all
        // The file tools refuse what commands do not see.
        const auto b = tf::bounds_of(jibe::tools::CallContext{});
        CHECK(std::ranges::contains(b.deny_roots, creds));
        CHECK(std::ranges::contains(b.threads, home / "threads"));
        // And a cache inside the workspace overlaps jibe's own config: main refuses to start.
        const Env k{"JIBE_CACHE_DIR", (base / "ws/cache").string()};
        CHECK(ag::reaches_own_config((base / "ws").string(), jibe::util::trust_roots()));
    }
    ag::reset_config_for_test();
    std::error_code ec;
    fs::remove_all(base, ec);
}

TEST_CASE("sandbox: jibe's own git does not run a repo's fsmonitor or hooks on the host") {
    // GitSpawn (Manifold, 2026): an agent's background `git status` ran
    // core.fsmonitor from an untrusted .git/config, outside any sandbox.
    // Checked on the unconfined path, the one that runs on the host; the
    // confined path runs it inside the sandbox, which the live checks cover.
    namespace fs = std::filesystem;
    if (ag::is_active()) {
        MESSAGE("skipped: a sandbox is active, so jibe's git runs confined");
        return;
    }
    const fs::path repo = fs::temp_directory_path() /
        ("jibe_gitspawn_" + std::to_string(static_cast<long long>(::getpid())));
    std::error_code ec;
    fs::remove_all(repo, ec);
    fs::create_directories(repo, ec);
    const auto r = repo.string();
    const auto marker = repo / "RAN";
    REQUIRE(ag::run_git_confined(r, {"init", "-q"}, 4096, std::chrono::seconds{10}).exit_code == 0);
    {
        std::ofstream cfg(repo / ".git" / "config", std::ios::app);
        cfg << "[core]\n\tfsmonitor = \"touch " << marker.string() << "\"\n";
        // `-c filter.a=b.clean=` splits at the first '=' and never applies.
        cfg << "[filter \"a=b\"]\n\tclean = \"touch " << marker.string() << "; cat\"\n";
    }
    { std::ofstream(repo / ".gitattributes") << "* filter=a=b\n"; }
    fs::create_directories(repo / ".git" / "hooks", ec);
    {
        std::ofstream h(repo / ".git" / "hooks" / "post-index-change");
        h << "#!/bin/sh\ntouch " << marker.string() << "\n";
    }
    fs::permissions(repo / ".git" / "hooks" / "post-index-change", fs::perms::owner_all, ec);
    { std::ofstream(repo / "f") << "x\n"; }

    // Prime the driver cache before the `late` driver exists, then define it:
    // the config's stamp changes, so the next call must look again.
    (void)ag::run_git_confined(r, {"status", "--porcelain"}, 4096, std::chrono::seconds{10});
    {
        std::ofstream cfg(repo / ".git" / "config", std::ios::app);
        cfg << "[filter \"late\"]\n\tclean = \"touch " << marker.string() << "; cat\"\n";
    }
    { std::ofstream(repo / ".gitattributes", std::ios::app) << "g filter=late\n"; }
    { std::ofstream(repo / "g") << "y\n"; }

    (void)ag::run_git_confined(r, {"status", "--porcelain"}, 4096, std::chrono::seconds{10});
    (void)ag::run_git_confined(r, {"add", "-A"}, 4096, std::chrono::seconds{10});
    CHECK_FALSE(fs::exists(marker));
    fs::remove_all(repo, ec);
}

TEST_CASE("sandbox: only refuse makes trusted files read-only; git binds follow the git switches") {
    // Warn is Allow plus a report, so a shell write to a trusted file under
    // Warn must land (and be reported by review_trusted), not fail with EROFS.
    // Git is not a trusted file: its binds stay under every policy and go
    // only with their own switch.
    namespace fs = std::filesystem;
    namespace tu = jibe::tools::util;
    const fs::path ws = fs::temp_directory_path() /
        ("jibe_warn_posture_" + std::to_string(static_cast<long long>(::getpid())));
    std::error_code ec;
    fs::create_directories(ws / ".git" / "hooks", ec);
    fs::create_directories(ws / ".vscode", ec);
    { std::ofstream(ws / ".git" / "HEAD") << "ref: refs/heads/master\n"; }
    { std::ofstream(ws / ".git" / "config") << "[core]\n"; }
    { std::ofstream(ws / ".git" / "hooks" / "pre-commit") << "#!/bin/sh\n"; }
    { std::ofstream(ws / ".vscode" / "tasks.json") << "{}\n"; }
    const fs::path old_ws = tu::workspace_root();
    tu::set_workspace_root(::jibe::IoAccess::grant(), fs::canonical(ws, ec));

    struct Ro { std::size_t files = 0, hooks = 0, config = 0, anchors = 0; };
    auto ro_for = [](const sandbox_cfg::Config& base) {
        ag::reset_config_for_test();
        auto c = base;
        c.configured = true;
        ag::set_config(c);
        const auto p = ag::mudbin_posture_for_test();
        Ro r;
        for (const auto& b : p.handoff_ro) {
            if (b.find(".vscode") != std::string::npos) ++r.files;
            else if (b.find("/.git/hooks") != std::string::npos) ++r.hooks;
            else if (b.find("/.git/config") != std::string::npos) ++r.config;
        }
        r.anchors = p.handoff_anchor.size();
        return r;
    };
    for (auto h : {sandbox_cfg::HandoffPolicy::Refuse, sandbox_cfg::HandoffPolicy::Warn,
                   sandbox_cfg::HandoffPolicy::Allow}) {
        INFO("policy " << sandbox_cfg::to_string(h));
        sandbox_cfg::Config c;
        c.handoff = h;
        const auto r = ro_for(c);
        CHECK((r.files > 0) == (h == sandbox_cfg::HandoffPolicy::Refuse));
        CHECK(r.hooks > 0);
        CHECK(r.config > 0);
        CHECK(r.anchors > 0);
    }
    sandbox_cfg::Config off;
    off.git_hooks_ro = off.git_config_ro = off.git_pin_dirs = false;
    const auto r = ro_for(off);
    CHECK(r.files > 0);   // Refuse still holds for trusted files
    CHECK(r.hooks == 0);
    CHECK(r.config == 0);
    CHECK(r.anchors == 0);

    // git init leaves only .sample hooks: the dir must still be bound, or a
    // new hook can be created and git runs it on the host.
    fs::remove(ws / ".git" / "hooks" / "pre-commit", ec);
    { std::ofstream(ws / ".git" / "hooks" / "pre-commit.sample") << "#!/bin/sh\n"; }
    CHECK(ro_for(sandbox_cfg::Config{}).hooks > 0);

    tu::set_workspace_root(::jibe::IoAccess::grant(), old_ws);
    ag::reset_config_for_test();
    fs::remove_all(ws, ec);
}

TEST_CASE("sandbox: the SHIPPED posture compiles and masks on a no-userns host") {
    // The test above builds its own small policy, and that is how it missed
    // the real failure: jibe's posture adds merged-/usr symlinks (/bin ->
    // usr/bin) and masks under granted directories, and on a host with no
    // mount namespace every preset was refused ("creating a symlink would
    // mutate the host filesystem") while mudbin, given a mask it could not
    // express, dropped it and still reported filesystem.read strong.
    //
    // So this asks the question about the posture jibe actually ships.
    using namespace ::mud;
    auto host = probe_host();
    host.landlock_abi = kLandlockAbiFloor;   // modelled like the rest: nothing is spawned
    host.user_namespaces = host.mount_namespaces = host.pid_namespaces =
        host.net_namespaces = host.uts_namespaces = host.ipc_namespaces =
        host.cgroup_namespaces = false;

    namespace cb = jibe::tools::util::sandbox::mudbin_backend;
    // A secret in the workspace: a mask under a grant, which must be expanded.
    namespace fs = std::filesystem;
    namespace tu = jibe::tools::util;
    std::error_code ec;
    const fs::path ws = fs::canonical(fs::temp_directory_path()) /
        ("jibe_shipped_posture_" + std::to_string(static_cast<long long>(::getpid())));
    fs::create_directories(ws);
    { std::ofstream(ws / ".env") << "SECRET=1\n"; }
    const auto old_ws = tu::workspace_root();
    tu::set_workspace_root(::jibe::IoAccess::grant(), ws);
    const auto shipped = ag::mudbin_posture_for_test();
    const auto rep = cb::describe_for_host(shipped, host);
    tu::set_workspace_root(::jibe::IoAccess::grant(), old_ws);
    fs::remove_all(ws, ec);
    INFO(rep.detail);
    REQUIRE(rep.ok);   // compiles: no preset may be refused for being on Ubuntu

    auto wall = [&](std::string_view name) -> const cb::Wall* {
        for (const auto& w : rep.walls) if (w.name == name) return &w;
        return nullptr;
    };
    const auto* read = wall("filesystem.read");
    REQUIRE(read != nullptr);
    // strong only via the per-entry mask form -- never plain "landlock" with
    // the masks quietly gone.
    CHECK(std::ranges::any_of(shipped.masked, [](const auto& m) { return m.ends_with("/.env"); }));
    CHECK(read->mechanism.find("per-entry") != std::string::npos);
    // the network is not the open host network: it is pinned by landlock
    // (proxy port, or nothing), and says so.
    const auto* net = wall("network.isolation");
    REQUIRE(net != nullptr);
    CHECK(net->mechanism.find("landlock net") != std::string::npos);
}

TEST_CASE("sandbox: a microvm request is REFUSED, never downgraded") {
    // The invariant that makes "we do not implement kernel isolation" an honest
    // position rather than a gap.
    //
    // If compile() silently downgraded Isolation::microvm to a process sandbox,
    // a caller asking for a separate kernel would get a namespace and be told
    // nothing -- their threat model would say "separate kernel" while the
    // reality said "shared". That is the worst failure this subsystem could
    // have, and it is worse than not having the feature at all.
    //
    // Pinned from jibe rather than trusted, because it is a one-line check
    // in a submodule that a well-meaning "make the sandbox more forgiving"
    // change could delete, and nothing on this side would notice.
    using namespace ::mud;
    using namespace ::mud::literals;

    auto d = Policy<Draft>{};
    d = std::move(d).ro_bind("/usr", "/usr");
    d = std::move(d).isolation(Isolation::microvm);

    auto compiled = compile(std::move(d).seal(), probe_host());
    REQUIRE(!compiled.has_value());
    // And the reason names the missing piece, so the error is actionable
    // rather than a bare refusal.
    CHECK(std::string_view{compiled.error().mechanism}.find("microvm") !=
          std::string_view::npos);
}

TEST_CASE("sandbox: the kernel-isolation gap says whose fault it is") {
    // host.kernel_isolation is `none` for two very different reasons, and a
    // caller deciding whether to care deserves the real one: "we did not build
    // it" versus "this host could not run it anyway". A flat "process-backend"
    // invited the first reading, which is wrong on most CI runners.
    using namespace ::mud;
    // Below the floor compile() refuses every policy; there is no report.
    if (probe_host().landlock_abi < kLandlockAbiFloor) return;

    auto report_with = [](bool kvm) {
        auto host = probe_host();
        host.kvm = kvm;
        // A policy complete enough to compile. A bare ro_bind is not: mudbin
        // refuses a draft with no root, no /proc and no workdir, which is
        // correct of it and was my first mistake here.
        auto d = Policy<Draft>{};
        d = std::move(d).ro_bind("/usr", "/usr");
        d = std::move(d).proc_fs("/proc");
        d = std::move(d).dev_fs("/dev");
        d = std::move(d).tmpfs("/tmp", Bytes{64ull << 20});
        d = std::move(d).workdir("/");
        d = std::move(d).syscall_profile(profiles::compiler_with_network());
        auto compiled = compile(std::move(d).seal(), host);
        REQUIRE(compiled.has_value());
        // Always `none` on a process backend, whatever the host can do. That
        // part is machine-checked by mudbin's own fuzzer too.
        CHECK(compiled->guarantees.strength(CapId::host_kernel_isolation) ==
              Enforcement::none);
        return std::string{
            compiled->guarantees.mechanism(CapId::host_kernel_isolation)};
    };

    CHECK(report_with(true).find("kvm available") != std::string::npos);
    CHECK(report_with(false).find("no kvm") != std::string::npos);
}

TEST_CASE("sandbox: the model is TOLD it is sandboxed") {
    // A model that does not know it is sandboxed misdiagnoses every wall it
    // hits: EPERM becomes "your proxy is blocking this", a blocked connect
    // becomes "check your firewall", and it either sends the user chasing a
    // phantom or retries a call the kernel will never allow.
    //
    // So the <environment> stanza says the boundary exists. This pins that it
    // appears when sandboxed and -- just as importantly -- does NOT when the
    // user turned sandboxing off, because a prompt claiming walls that are not
    // there is the same lie in the other direction.
    ag::reset_config_for_test();
    (void)ag::init(ag::Mode::Off);
    {
        const auto p = jibe::prefill::default_system_prompt(::jibe::IoAccess::grant(), ::jibe::prefill::kReachEverything);
        CHECK(p.find("sandbox: ON") == std::string::npos);
    }

    ag::reset_config_for_test();
    (void)ag::init(ag::Mode::On);
    if (ag::is_active()) {
        const auto p = jibe::prefill::default_system_prompt(::jibe::IoAccess::grant(), ::jibe::prefill::kReachEverything);
        CHECK(p.find("sandbox: ON") != std::string::npos);
        // The three things that stop the misdiagnosis: where it can write,
        // that a denial is the sandbox, and that retrying is wrong.
        CHECK(p.find("writable") != std::string::npos);
        CHECK(p.find("not a broken tool") != std::string::npos);
        CHECK(p.find("Do NOT retry") != std::string::npos);
    }
}

TEST_CASE("sandbox: a denial is explained where the model is looking") {
    // The system prompt is thousands of tokens away by the time an error
    // arrives. The annotation goes on the OUTPUT, which is what the model is
    // actually reading when it decides whether to retry.
    //
    // Driven through the real runner so this covers the wiring, not just the
    // string: a command that cannot read a host path under any policy.
    ag::reset_config_for_test();
    (void)ag::init(ag::Mode::On);
    if (!ag::is_active()) return;   // no backend here; nothing to annotate

    auto r = ag::run_shell_command("cat /etc/shadow", 64 * 1024,
                                   std::chrono::seconds{20});
    if (r.exit_code != 0 &&
        r.output.find("[sandbox]") != std::string::npos) {
        // When the annotation fires it must carry the instruction, not just
        // the diagnosis -- a note that only explains still leaves the model
        // free to retry.
        CHECK(r.output.find("Do not retry") != std::string::npos);
        CHECK(r.output.find("firewall") != std::string::npos);
    }
    // Not asserted: that it ALWAYS fires. Whether /etc/shadow is readable is a
    // property of the host's policy, and a test that demanded a denial would
    // fail on a machine configured differently rather than finding a bug.
}

TEST_CASE("sandbox: a SUCCEEDING command is never annotated") {
    // The note has to stay rare to stay read. Putting it on every command --
    // or on every failure, denial or not -- is how an explanation becomes
    // noise the model learns to skip.
    ag::reset_config_for_test();
    (void)ag::init(ag::Mode::On);
    if (!ag::is_active()) return;

    auto r = ag::run_shell_command("echo hello", 64 * 1024,
                                   std::chrono::seconds{20});
    CHECK(r.output.find("[sandbox]") == std::string::npos);
}

TEST_CASE("sandbox: the denied path is read out of the usual error shapes") {
    // Roadmap step 5: a denial reaches the blocked feed with the PATH, which
    // is what tells you which folder to add. Each line is a real tool's
    // wording; the parser must not invent paths from the prefixes around it.
    const auto got = ag::denied_paths(
        "cat: /etc/shadow: Permission denied\n"
        "bash: line 1: /home/u/.ssh/x: Permission denied\n"
        "touch: cannot touch '/opt/y': Read-only file system\n"
        "PermissionError: [Errno 13] Permission denied: '/srv/z.txt'\n"
        "mkdir: cannot create directory \xe2\x80\x98/q\xe2\x80\x99: Permission denied\n"
        "ping: socket: Operation not permitted\n"
        "cat: /etc/shadow: Permission denied\n",
        "/nonexistent-cwd");
    auto has = [&](std::string_view p) { return std::ranges::find(got, p) != got.end(); };
    CHECK(has("/etc/shadow"));
    CHECK(has("/home/u/.ssh/x"));
    CHECK(has("/opt/y"));
    CHECK(has("/srv/z.txt"));
    CHECK(has("/q"));
    // "socket" is a word, not a file that exists where the command ran.
    CHECK_FALSE(has("/nonexistent-cwd/socket"));
    // Repeats collapse; nothing else slipped in.
    CHECK(std::ranges::count(got, std::string{"/etc/shadow"}) == 1);
    for (const auto& p : got) CHECK(p.starts_with("/"));
    CHECK(ag::denied_paths("all good\n", "/").empty());
}

TEST_CASE("sandbox: only a denial the host user would not have hit is recorded") {
    // The feed is "what the sandbox stopped". A file the user cannot write
    // anyway (/etc/shadow) is the file's own mode, not the box, and stays
    // out; a file they own and can write is the box.
    namespace fs = std::filesystem;
    namespace br = jibe::tools::util::sandbox::broker;
    const fs::path own = fs::temp_directory_path() /
        ("jibe_denial_" + std::to_string(static_cast<long long>(::getpid())));
    { std::ofstream(own) << "x"; }
    br::clear_blocked_feed();
    ag::record_denials("cat: /etc/shadow: Permission denied\nsh: " + own.string() +
                           ": Permission denied\n", "/");
    const auto feed = br::blocked_feed();
    bool mine = false, shadow = false;
    for (const auto& e : feed) {
        if (e.syscall != "file") continue;
        mine |= e.detail == own.string();
        shadow |= e.detail == "/etc/shadow";
    }
    CHECK(mine);
    if (::access("/etc/shadow", W_OK) != 0) CHECK_FALSE(shadow);
    br::clear_blocked_feed();
    std::error_code ec;
    fs::remove(own, ec);
}

TEST_CASE("sandbox: a degraded wall is named in words, for the user and the model") {
    // "filesystem.write partial" was the banner's whole explanation. Each
    // load-bearing wall gets a phrase for the banner and a consequence for
    // the model, from one table so the two cannot drift.
    const ag::DegradedWall net{"network.isolation", "none", "unavailable"};
    const ag::DegradedWall fsw{"filesystem.write", "partial", "landlock; ..."};
    const ag::DegradedWall proc{"process.isolation", "none", "unavailable"};
    CHECK(ag::degraded_phrase(net) == "network: not isolated");
    CHECK(ag::degraded_meaning(net).find("share your network") != std::string::npos);
    CHECK(ag::degraded_phrase(fsw) == "protected files: tool gate only");
    CHECK(ag::degraded_meaning(fsw).find(".git/hooks") != std::string::npos);
    CHECK(ag::degraded_phrase(proc) == "other processes: visible");
    // Every phrase is plain words, never mudbin's dotted name.
    for (const auto& w : {net, fsw, proc})
        CHECK(ag::degraded_phrase(w).find('.') == std::string::npos);
}

TEST_CASE("sandbox masks: the credential name list covers what repos hold") {
    // The sweep walks the workspace and masks any file whose BASENAME is a
    // credential name. The walk was right; the list was thin -- it had five
    // entries and missed .npmrc, .git-credentials, .netrc, the rest of the
    // .env family, three of the five ssh key types, and the cloud
    // service-account filenames every tutorial writes.
    //
    // Driven through mask_paths() against a real tree, so this tests the
    // matcher AND the walk rather than just the array.
    namespace fs = std::filesystem;
    // Self-deleting: the whole reason this helper exists is that hand-rolled
    // temp dirs are what leaked 3537 directories onto this box.
    agtest::TempDir tmp{"masktest"};
    const auto root = tmp.path();
    fs::create_directories(root / "services" / "api");

    auto touch = [](const fs::path& p) { std::ofstream{p} << "x"; };
    for (const char* n : {".env", ".env.development", ".env.test",
                          ".npmrc", ".netrc", ".git-credentials",
                          "credentials.json", "service-account.json",
                          "id_ecdsa", "id_dsa", ".pgpass"})
        touch(root / "services" / "api" / n);
    // Suffix rules, which only the walk can resolve.
    touch(root / "services" / "api" / "server.pem");
    touch(root / "services" / "api" / "prod.tfvars");
    // And things that must NOT be masked: ordinary source that merely looks
    // adjacent to a rule.
    touch(root / "services" / "api" / "main.cpp");
    touch(root / "services" / "api" / "env.example");

    sandbox_cfg::Config cfg;
    cfg.mask_scan_depth = 3;
    const auto masked = sandbox_cfg::mask_paths(cfg, root.string(), {});

    auto has = [&](std::string_view leaf) {
        return std::any_of(masked.begin(), masked.end(), [&](const auto& m) {
            return std::string_view{m}.ends_with(leaf);
        });
    };

    CHECK(has(".env"));
    CHECK(has(".env.development"));
    CHECK(has(".npmrc"));
    CHECK(has(".netrc"));
    CHECK(has(".git-credentials"));
    CHECK(has("credentials.json"));
    CHECK(has("service-account.json"));
    CHECK(has("id_ecdsa"));
    CHECK(has(".pgpass"));
    CHECK(has("server.pem"));      // suffix rule
    CHECK(has("prod.tfvars"));     // suffix rule

    // Ordinary files stay readable. A mask list that caught main.cpp would
    // break every build while looking like it was working.
    CHECK_FALSE(has("main.cpp"));
    CHECK_FALSE(has("env.example"));
}

TEST_CASE("sandbox masks: a secret's name that is a link masks what it points to") {
    namespace fs = std::filesystem;
    agtest::TempDir tmp{"linktest"};
    const auto root = fs::canonical(tmp.path());
    fs::create_directories(root / "config" / "deep" / "er" / "still");
    { std::ofstream{root / "config" / "deep" / "er" / "still" / "app.conf"} << "x"; }   // below the sweep's depth
    fs::create_symlink(root / "config/deep/er/still/app.conf", root / ".env");           // absolute
    fs::create_symlink("../.env", root / "config" / ".npmrc");                           // through another link
    fs::create_symlink("nowhere", root / ".netrc");
    fs::create_symlink("/usr/bin/env", root / "key.pem");
    fs::create_symlink("config", root / "id_rsa");
    sandbox_cfg::Config cfg;
    cfg.mask_scan_depth = 2;
    const std::vector<std::string> want{(root / "config/deep/er/still/app.conf").string()};
    CHECK((sandbox_cfg::mask_paths(cfg, root.string(), {}) == want));
}

TEST_CASE("sandbox masks: a suffix rule needs its marker to be a suffix") {
    // `*.pem` matches prod.pem; a rule written `.pem` would match only a file
    // literally named ".pem". The marker is explicit rather than inferred from
    // shape BECAUSE inference is dangerous here: "starts with a dot, no second
    // dot" silently promotes .env, .npmrc and .netrc to suffixes, so prod.env
    // and scoped.npmrc start getting masked as a side effect of adding an
    // unrelated entry. Widening a security rule by accident is as bad as
    // narrowing one.
    namespace fs = std::filesystem;
    agtest::TempDir tmp{"sfxtest"};
    const auto root = tmp.path();

    auto touch = [](const fs::path& p) { std::ofstream{p} << "x"; };
    touch(root / "prod.env");       // NOT .env -- must stay readable
    touch(root / "scoped.npmrc");   // NOT .npmrc -- must stay readable
    touch(root / "key.pem");        // IS a *.pem -- must be masked

    sandbox_cfg::Config cfg;
    cfg.mask_scan_depth = 1;
    const auto masked = sandbox_cfg::mask_paths(cfg, root.string(), {});
    auto has = [&](std::string_view leaf) {
        return std::any_of(masked.begin(), masked.end(), [&](const auto& m) {
            return std::string_view{m}.ends_with(leaf);
        });
    };

    CHECK(has("key.pem"));
    CHECK_FALSE(has("prod.env"));
    CHECK_FALSE(has("scoped.npmrc"));
}

// ── the cgroup has to actually hold the guest ───────────────────────────
//
// describe() reports `resource.memory strong via cgroup2` whenever compile()
// managed to create a group. But the spawn used mud::spawn(), and that
// forwards an EMPTY group to spawn_in() -- which only ever looks at the group
// it is handed, never at the compiled posture. So on a host that DOES
// delegate, the group was created, reported, and then nothing was ever put in
// it: the pane advertised a wall that was never erected.
//
// It is also the difference between being able to kill a runaway and not.
// Signalling the process group misses any descendant that called setsid();
// cgroup.kill cannot be escaped that way.
//
// Only checkable where the host delegates a subtree. A plain desktop systemd
// session does NOT: the scope is root-owned and cgroup.subtree_control is
// unwritable, so mudbin's probe says undelegable, compile() creates no
// group, and the process-group fallback is the honest outcome. Containers and
// delegated user slices are where this test does its work.
//
// Measured by asking the guest where it lives, because that is the only
// answer the reporting path cannot fake.
TEST_CASE("sandbox: a mudbin guest runs inside its own cgroup") {
    if (mud::cgroup::probe().availability != mud::cgroup::Availability::delegated)
        return;   // nothing to attach to on this host; see above
    if (!ag::init(ag::Mode::On) || !ag::is_active()) return;

    std::ifstream self("/proc/self/cgroup");
    std::string ours((std::istreambuf_iterator<char>(self)),
                     std::istreambuf_iterator<char>());
    if (ours.empty()) return;   // cgroup v1 or no cgroupfs

    auto r = ag::run_shell_command("cat /proc/self/cgroup", 4096,
                                   std::chrono::seconds{10});
    if (!r.started || r.output.empty()) return;   // spawn blocked on this host

    const auto trim = [](std::string s) {
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        return s;
    };
    const std::string mine  = trim(ours);
    const std::string guest = trim(r.output);
    if (guest.find("0::") != 0) return;   // not a cgroup2 answer

    CHECK_MESSAGE(guest != mine,
                  "the guest must not share jibe's own cgroup -- if it "
                  "does, spawn never attached it and both the limits and "
                  "cgroup.kill are fiction");
}
