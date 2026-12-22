// SPDX-License-Identifier: MIT
// P0: builds the session, waits for the harness, removes its folders.

#include "jibe/session/run_output.hpp"
#include "jibe/session/session.hpp"

#include "jibe/config/inventory.hpp"
#include "jibe/dirs/dirs.hpp"
#include "jibe/util/logx.hpp"
#include "jibe/tool/util/fs_helpers.hpp"
#include "jibe/tool/util/sandbox.hpp"
#include "jibe/tool/util/sandbox_mudbin.hpp"
#include "jibe/util/held_dir.hpp"
#include "jibe/util/self_exe.hpp"
#include "jibe/util/home_dir.hpp"
#include "jibe/util/user_root.hpp"

#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace jibe::session {

namespace fs = std::filesystem;
namespace sb = ::jibe::tools::util::sandbox;
namespace mb = sb::mudbin_backend;

namespace {

fs::path canonical_or_normal(const fs::path& p) {
    std::error_code ec;
    auto c = fs::weakly_canonical(p, ec);
    return ec || c.empty() ? p.lexically_normal() : c;
}

// What the harness needs that lives under the host's /tmp (tests, CI): the
// private /tmp would hide it, so the session binds it back. Outermost first.
std::vector<std::string> under_tmp(const std::string& workspace, const fs::path& repo,
                                   const std::string& program) {
    std::vector<fs::path> c{workspace, repo, ::jibe::util::user_root(), fs::path{program}.parent_path()};
    for (auto& t : ::jibe::util::trust_roots()) c.push_back(std::move(t));
    namespace inv = ::jibe::config;
    for (const auto* spec : {&inv::kThreadsSpec, &inv::kCacheSpec, &inv::kLogsSpec,
                             &inv::kCredentialsSpec, &inv::kStateSpec})
        if (auto d = ::jibe::dirs::resolve_dry(*spec)) c.push_back(d->path);
    if (const auto lf = ::jibe::logx::log_file(); !lf.empty()) c.push_back(fs::path{std::string{lf}}.parent_path());
    std::vector<std::string> paths;
    for (const auto& p : c) {
        const auto n = canonical_or_normal(p).string();
        if (n.starts_with("/tmp/")) paths.push_back(n);
    }
    std::ranges::sort(paths);
    std::vector<std::string> out;
    for (auto& p : paths)
        if (out.empty() || (p != out.back() && !p.starts_with(out.back() + "/"))) out.push_back(std::move(p));
    return out;
}

// Where every session's /tmp lives: the user's cache folder, which no default scope shows to
// commands. Not the workspace: a command, or a cloned repo, can put a link there. Not ~/.jibe:
// the harness writes all of it. Empty when no candidate is clear of the workspace.
fs::path cache_home(const std::string& workspace, const fs::path& repo) {
    std::vector<fs::path> candidates;
    if (const char* x = std::getenv("XDG_CACHE_HOME"); x && *x == '/') candidates.emplace_back(x);
    if (const auto home = ::jibe::util::home_dir_or_empty(); !home.empty()) candidates.push_back(home / ".cache");
    for (const auto& c : candidates)
        if (!sb::reaches_own_config(workspace, {c / "jibe"})
            && (repo.empty() || !sb::reaches_own_config(repo.string(), {c / "jibe"})))
            return c;
    return {};
}

// A session's folder ("<P0 pid>-<nonce>") whose P0 is gone. The lock on it has the last word.
bool abandoned(std::string_view name) {
    int pid = 0;
    const auto dash = name.find('-');
    if (dash == std::string_view::npos || name.size() != dash + 17
        || name.find_first_not_of("0123456789abcdef", dash + 1) != std::string_view::npos) return false;
    const auto [end, err] = std::from_chars(name.data(), name.data() + dash, pid);
    if (err != std::errc{} || end != name.data() + dash || pid <= 0) return false;
    return ::kill(pid, 0) != 0 && errno == ESRCH;
}

// A signal for P0 wakes the wait loop through this pipe (set before the handler).
int g_wake_fd = -1;
extern "C" void on_forwarded(int sig, siginfo_t* info, void*) {
    // The terminal's ^C, ^\ and hangup (SI_KERNEL) already reached the
    // harness, which shares P0's process group; only a kill(2) aimed at P0 is passed on.
    if (info && info->si_code == SI_KERNEL) return;
    const auto b = static_cast<unsigned char>(sig);
    [[maybe_unused]] const auto n = ::write(g_wake_fd, &b, 1);
}

// The shepherd (pid 1 of the session) as P0 sees it: the outer child's only child.
pid_t shepherd_of(pid_t outer) {
    std::ifstream f(std::format("/proc/{}/task/{}/children", outer, outer));
    long pid = 0;
    return (f >> pid) ? static_cast<pid_t>(pid) : -1;
}

}  // namespace

bool at_or_above_home(const fs::path& workspace, const fs::path& home) {
    if (workspace.empty() || home.empty()) return false;
    const auto rel = canonical_or_normal(home).lexically_relative(canonical_or_normal(workspace));
    return !rel.empty() && *rel.begin() != "..";
}

std::string to_env(const TmpClaim& c) { return std::format("{}:{}:{}", c.dev, c.ino, c.hidden); }

std::optional<TmpClaim> from_env(std::string_view s) {
    TmpClaim c;
    for (std::uint64_t* out : {&c.dev, &c.ino}) {
        const auto [end, err] = std::from_chars(s.data(), s.data() + s.size(), *out);
        if (err != std::errc{} || end == s.data() + s.size() || *end != ':') return std::nullopt;
        s.remove_prefix(static_cast<std::size_t>(end - s.data()) + 1);
    }
    if (!s.starts_with('/')) return std::nullopt;
    c.hidden = s;
    return c;
}

int launch(char** argv, const std::string& run_output) {
    if (const auto why = mb::session_unavailable(); !why.empty()) {
        std::fprintf(stderr, "jibe: cannot confine this session: %s.\n"
                             "jibe: run it from a plain terminal, or pass --sandbox off to run unconfined.\n",
                     why.c_str());
        return 2;
    }

    const std::string workspace = ::jibe::tools::util::workspace_root().string();
    const fs::path repo = enclosing_repo(workspace);
    // Before anything of the session runs: see run_output.hpp.
    std::optional<RunOutput> output;
    if (!run_output.empty()) {
        auto o = RunOutput::open(run_output);
        if (!o) {
            std::fprintf(stderr, "jibe run: can't write %s\n", o.error().c_str());
            return 2;
        }
        output.emplace(std::move(*o));
    }

    const auto refuse = [](const std::string& why) {
        std::fprintf(stderr, "jibe: cannot create the session's folders: %s\n", why.c_str());
        return 2;
    };
    const fs::path cache = cache_home(workspace, repo);
    if (cache.empty()) return refuse("the cache folder is inside the workspace, or there is no home folder");
    const auto tmps = ::jibe::util::open_private_dir(cache, fs::path{"jibe"} / "tmp");
    if (!tmps) return refuse(tmps.error());
    const auto shells = ::jibe::util::open_private_dir(::jibe::util::user_cache_dir(), "shell");
    if (!shells) return refuse(shells.error());
    ::jibe::util::sweep_held_dirs(*tmps, abandoned);
    ::jibe::util::sweep_held_dirs(*shells, abandoned);
    std::uint64_t nonce = 0;
    if (::getrandom(&nonce, sizeof nonce, 0) != static_cast<ssize_t>(sizeof nonce)) nonce = 0;
    const std::string id = std::format("{}-{:016x}", ::getpid(), nonce);
    const auto tmp = ::jibe::util::HeldDir::create(*tmps, id);
    if (!tmp) return refuse(tmp.error());
    const auto shell = ::jibe::util::HeldDir::create(*shells, id);
    if (!shell) return refuse(shell.error());
    struct ::stat tmp_st{};
    if (::fstat(tmp->fd(), &tmp_st) != 0) return refuse(std::strerror(errno));
    const TmpClaim claim{.dev = tmp_st.st_dev, .ino = tmp_st.st_ino, .hidden = ::jibe::util::path_of(*tmps).string()};

    std::error_code ec;
    mb::SessionSpec spec;
    spec.tmp_dir = tmp->path().string();
    spec.hide = claim.hidden;
    spec.cwd = fs::current_path(ec).string();
    if (ec || spec.cwd.empty()) spec.cwd = workspace;
    // The pins inside the enclosing repo (it can sit above the workspace: `cd src && jibe`).
    const std::string root = repo.empty() || fs::path{workspace} == repo ? workspace : repo.string();
    const auto posture = sb::session_posture(root);
    const auto inside_root = [&](const std::string& p) { return p.starts_with(root + "/"); };
    for (const auto& a : posture.handoff_anchor) if (inside_root(a)) spec.anchors.push_back(a);
    for (const auto& r : posture.handoff_ro) if (inside_root(r)) spec.pins_ro.push_back(r);
    const std::string program = ::jibe::util::self_exe_path().string();
    spec.rebind = under_tmp(workspace, repo, program);
    spec.delegate = sb::command_setup_needs();
    // The commands' trees: the workspace's, and the repo's for jibe's own git when it sits above.
    if (root == workspace) {
        spec.trees.push_back(posture);
    } else {
        spec.trees.push_back(sb::session_posture(workspace));
        spec.trees.push_back(posture);
    }
    // A posture built here names P0's shell output dir; the commands read the harness's.
    {
        const std::string mine = ::jibe::util::shell_output_dir().string();
        for (auto& t : spec.trees)
            for (auto& r : t.read_paths)
                if (r == mine) r = (fs::path{mine}.parent_path() / id).string();
        (void)::unlinkat(shells->get(), std::to_string(::getpid()).c_str(), AT_REMOVEDIR);
    }

    // `run -o FILE`: the harness writes into its shell output folder, which commands can
    // only read (it may not reach FILE's), and P0 puts the result at FILE once it exits.
    constexpr const char* kRunOutput = "run-output";
    std::vector<char*> args;
    std::string out_arg = (::jibe::util::user_cache_dir() / "shell" / id / kRunOutput).string();
    for (int i = 0; argv[i]; ++i) {
        args.push_back(argv[i]);
        const std::string_view a{argv[i]};
        if (!run_output.empty() && (a == "-o" || a == "--output") && argv[i + 1] && run_output == argv[i + 1]) {
            args.push_back(out_arg.data());
            ++i;
        }
    }
    args.push_back(nullptr);

    std::vector<std::string> env_store;
    for (char** e = environ; e && *e; ++e) {
        const std::string_view kv{*e};
        if (!kv.starts_with(std::string{kEnvVar} + "=") && !kv.starts_with(std::string{kTmpEnvVar} + "=")
            && !kv.starts_with("TMPDIR=")) env_store.emplace_back(kv);
    }
    env_store.push_back(std::string{kEnvVar} + "=" + id);
    env_store.push_back(std::string{kTmpEnvVar} + "=" + to_env(claim));
    env_store.emplace_back("TMPDIR=/tmp");   // the session's own; a TMPDIR elsewhere is out of the harness's reach
    std::vector<const char*> envp;
    for (const auto& s : env_store) envp.push_back(s.c_str());
    envp.push_back(nullptr);

    // P0 only waits. A signal sent to P0 goes to the shepherd, which hands it to
    // the harness. Installed first, so no signal finds P0 between spawn and wait.
    int wake[2] = {-1, -1};
    if (::pipe2(wake, O_CLOEXEC | O_NONBLOCK) == 0) g_wake_fd = wake[1];
    struct sigaction fwd{};
    if (g_wake_fd >= 0) {
        fwd.sa_sigaction = on_forwarded;
        fwd.sa_flags = SA_RESTART | SA_SIGINFO;
    } else {
        fwd.sa_handler = SIG_IGN;
    }
    for (int s : {SIGINT, SIGQUIT, SIGTERM, SIGHUP}) ::sigaction(s, &fwd, nullptr);

    std::fflush(nullptr);
    const auto started = mb::spawn_session(spec, program.c_str(), args.data(), envp.data());
    if (started.pid < 0 || started.pidfd < 0) {
        std::fprintf(stderr, "jibe: %s\n", started.error.empty() ? "no pidfd for the session" : started.error.c_str());
        return 2;
    }
    pollfd fds[2] = {{started.pidfd, POLLIN, 0}, {wake[0], POLLIN, 0}};
    for (;;) {
        if (::poll(fds, wake[0] >= 0 ? 2 : 1, -1) < 0 && errno != EINTR) break;
        if (fds[0].revents & POLLIN) break;
        unsigned char sig = 0;
        if (wake[0] >= 0 && ::read(wake[0], &sig, 1) == 1) {
            if (const pid_t s = shepherd_of(started.pid); s > 0) ::kill(s, sig);
            else ::kill(started.pid, SIGKILL);
        }
    }
    siginfo_t si{};
    while (::waitid(P_PIDFD, static_cast<id_t>(started.pidfd), &si, WEXITED) < 0 && errno == EINTR) {}
    ::close(started.pidfd);
    for (int fd : wake) if (fd >= 0) ::close(fd);
    int code = si.si_code == CLD_EXITED ? si.si_status : 128 + si.si_status;
    if (output)
        if (const auto body = read_plain_file(shell->fd(), kRunOutput))
            if (const auto w = output->write(*body); !w) {
                std::fprintf(stderr, "jibe run: can't write %s\n", w.error().c_str());
                if (code == 0) code = 1;
            }
    return code;
}

}  // namespace jibe::session
