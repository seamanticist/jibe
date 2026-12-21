// SPDX-License-Identifier: MIT
// P0: builds the session, waits for the harness, removes its /tmp.

#include "jibe/session/session.hpp"

#include "jibe/dirs/dirs.hpp"
#include "jibe/tool/util/fs_helpers.hpp"
#include "jibe/tool/util/sandbox.hpp"
#include "jibe/tool/util/sandbox_mudbin.hpp"
#include "jibe/util/self_exe.hpp"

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

// The session's /tmp lives with the project's other state, one per session.
fs::path tmp_base() {
    fs::path anchor = ::jibe::dirs::project_anchor();
    if (anchor.empty()) anchor = ::jibe::tools::util::workspace_root();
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

bool inside() noexcept {
    const char* v = std::getenv(kEnvVar);
    return v && *v && ::getpid() == 2 && ::getppid() == 1;
}

int launch(char** argv) {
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
    for (const auto& e : fs::directory_iterator(base, ec))
        if (stale(e.path().filename().string())) remove_tree(e.path());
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
    spec.workspace = ::jibe::tools::util::workspace_root().string();
    spec.cwd = fs::current_path(ec).string();
    if (ec || spec.cwd.empty()) spec.cwd = spec.workspace;
    // The pins inside the workspace, as each command used to bind them.
    const auto posture = sb::session_posture();
    const auto in_ws = [&](const std::string& p) { return p.starts_with(spec.workspace + "/"); };
    for (const auto& a : posture.handoff_anchor) if (in_ws(a)) spec.anchors.push_back(a);
    for (const auto& r : posture.handoff_ro) if (in_ws(r)) spec.pins_ro.push_back(r);

    std::vector<std::string> env_store;
    for (char** e = environ; e && *e; ++e)
        if (!std::string_view{*e}.starts_with(std::string{kEnvVar} + "=")) env_store.emplace_back(*e);
    env_store.push_back(std::string{kEnvVar} + "=" + id);
    std::vector<const char*> envp;
    for (const auto& s : env_store) envp.push_back(s.c_str());
    envp.push_back(nullptr);

    const std::string program = ::jibe::util::self_exe_path().string();
    std::fflush(nullptr);
    const auto started = mb::spawn_session(spec, program.c_str(), argv, envp.data());
    if (started.pid < 0 || started.pidfd < 0) {
        std::fprintf(stderr, "jibe: %s\n", started.error.empty() ? "no pidfd for the session" : started.error.c_str());
        remove_tree(tmp);
        return 2;
    }

    // P0 only waits. A signal sent to P0 goes to the shepherd, which hands it to the harness.
    int wake[2] = {-1, -1};
    if (::pipe2(wake, O_CLOEXEC | O_NONBLOCK) == 0) g_wake_fd = wake[1];
    struct sigaction fwd{};
    fwd.sa_sigaction = on_forwarded;
    fwd.sa_flags = SA_RESTART | SA_SIGINFO;
    if (g_wake_fd < 0) fwd.sa_handler = SIG_IGN, fwd.sa_flags = 0;
    for (int s : {SIGINT, SIGQUIT, SIGTERM, SIGHUP}) ::sigaction(s, &fwd, nullptr);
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
    remove_tree(tmp);
    return si.si_code == CLD_EXITED ? si.si_status : 128 + si.si_status;
}

}  // namespace jibe::session
