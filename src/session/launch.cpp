// SPDX-License-Identifier: MIT
// P0: builds the session, waits for the harness, removes its /tmp.

#include "jibe/session/session.hpp"

#include "jibe/config/inventory.hpp"
#include "jibe/dirs/dirs.hpp"
#include "jibe/io/shared_file.hpp"
#include "jibe/util/logx.hpp"
#include "jibe/tool/util/fs_helpers.hpp"
#include "jibe/tool/util/sandbox.hpp"
#include "jibe/tool/util/sandbox_mudbin.hpp"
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

// The session's /tmp lives with the project's other state, one per session.
// Never in jibe's own home: an unmarked folder's anchor can be ~ (its .jibe).
fs::path tmp_base() {
    fs::path anchor = ::jibe::dirs::project_anchor();
    if (anchor.empty() || at_or_above_home(anchor, ::jibe::util::home_dir_or_empty()))
        anchor = ::jibe::tools::util::workspace_root();
    return anchor / ".jibe" / "tmp";
}

// A directory left by a session whose P0 is gone (a crash, a SIGKILL).
bool stale(std::string_view name) {
    int pid = 0;
    const auto dash = name.find('-');
    if (dash == std::string_view::npos) return false;
    const auto [end, err] = std::from_chars(name.data(), name.data() + dash, pid);
    if (err != std::errc{} || end != name.data() + dash || pid <= 0) return false;
    return ::kill(pid, 0) != 0 && errno == ESRCH;
}

// Read-only directories (a Go module cache) defeat remove_all: make them writable first.
void remove_tree(const fs::path& p) {
    std::error_code ec;
    if (fs::remove_all(p, ec) != static_cast<std::uintmax_t>(-1) && !ec) return;
    for (auto it = fs::recursive_directory_iterator(p, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator{}; it.increment(ec))
        if (it->is_directory(ec) && !it->is_symlink(ec))
            fs::permissions(it->path(), fs::perms::owner_all, fs::perm_options::add, ec);
    fs::permissions(p, fs::perms::owner_all, fs::perm_options::add, ec);
    fs::remove_all(p, ec);
}

// Sessions' per-instance dirs whose launcher is gone (only P0 sees every jibe's pid).
void sweep(const fs::path& dir) {
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (stale(e.path().filename().string())) remove_tree(e.path());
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

int launch(char** argv, const std::string& run_output) {
    if (const auto why = mb::session_unavailable(); !why.empty()) {
        std::fprintf(stderr, "jibe: cannot confine this session: %s.\n"
                             "jibe: run it from a plain terminal, or pass --sandbox off to run unconfined.\n",
                     why.c_str());
        return 2;
    }

    const fs::path base = tmp_base();
    std::error_code ec;
    fs::create_directories(base, ec);
    ::jibe::dirs::ensure_self_ignored(base.parent_path());
    const fs::path shell_dirs = ::jibe::util::user_cache_dir() / "shell";
    sweep(base);
    sweep(shell_dirs);
    std::uint64_t nonce = 0;
    if (::getrandom(&nonce, sizeof nonce, 0) != static_cast<ssize_t>(sizeof nonce)) nonce = 0;
    const std::string id = std::format("{}-{:016x}", ::getpid(), nonce);
    const fs::path tmp = base / id;
    if (::mkdir(tmp.c_str(), 0700) != 0) {
        std::fprintf(stderr, "jibe: cannot create the session's /tmp at %s: %s\n",
                     tmp.c_str(), std::strerror(errno));
        return 2;
    }

    mb::SessionSpec spec;
    spec.tmp_dir = tmp.string();
    const std::string workspace = ::jibe::tools::util::workspace_root().string();
    spec.cwd = fs::current_path(ec).string();
    if (ec || spec.cwd.empty()) spec.cwd = workspace;
    // The pins inside the enclosing repo (it can sit above the workspace: `cd src && jibe`).
    const fs::path repo = enclosing_repo(workspace);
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
        const fs::path mine = shell_dirs / std::to_string(::getpid()), harness = shell_dirs / id;
        fs::create_directories(harness, ec);
        ::chmod(harness.c_str(), S_IRWXU);
        for (auto& t : spec.trees)
            for (auto& r : t.read_paths)
                if (fs::path{r} == mine) r = harness.string();
    }

    // `run -o FILE`: the harness writes into the session's /tmp (it may not
    // reach FILE's folder), and P0 moves the result there once it exits.
    constexpr const char* kRunOutput = "/tmp/.jibe-run-output";
    std::vector<char*> args;
    std::string out_arg = kRunOutput;
    for (int i = 0; argv[i]; ++i) {
        args.push_back(argv[i]);
        const std::string_view a{argv[i]};
        if (!run_output.empty() && (a == "-o" || a == "--output") && argv[i + 1] && run_output == argv[i + 1]) {
            args.push_back(out_arg.data());
            ++i;
        }
    }
    args.push_back(nullptr);
    const fs::path out_target = run_output.empty() ? fs::path{} : fs::absolute(run_output, ec);

    std::vector<std::string> env_store;
    for (char** e = environ; e && *e; ++e) {
        const std::string_view kv{*e};
        if (!kv.starts_with(std::string{kEnvVar} + "=") && !kv.starts_with("TMPDIR=")) env_store.emplace_back(kv);
    }
    env_store.push_back(std::string{kEnvVar} + "=" + id);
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
        remove_tree(tmp);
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
    if (!out_target.empty())
        if (const auto body = persistence::peek_file(tmp / fs::path{kRunOutput}.filename())) {
            if (!persistence::detail::write_in_section(out_target.string(), *body,
                    {.durability = persistence::Durability::Atomic, .keep_mode = true})) {
                std::fprintf(stderr, "jibe run: can't write %s\n", out_target.c_str());
                if (code == 0) code = 1;
            }
        }
    remove_tree(tmp);
    remove_tree(shell_dirs / id);
    remove_tree(shell_dirs / std::to_string(::getpid()));   // made by session_posture() above
    return code;
}

}  // namespace jibe::session
