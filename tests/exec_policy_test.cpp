// exec_policy_test — the two clocks, pinned.
//
// ── WHY ──────────────────────────────────────────────────────────────────
//
// This session began with a command that ran forever. The timeout was an
// IDLE watchdog, reset by every byte, so anything that kept printing kept
// itself alive; past the output cap the reader discarded what it read, so
// memory didn't bound it either. One `yes` left a spinning process and a
// stuck worker for the rest of the session.
//
// The fix is not a bigger number. Silence and total runtime are different
// questions and need separate clocks:
//
//   idle  reset by output. Catches a HANG. Cannot catch a chatty runaway,
//         because output is precisely what keeps it alive.
//   wall  never reset. Catches the runaway. Must be generous, or it fires
//         on the long builds that are the normal case.
//
// Both, or neither works. That is the property these checks exist to keep,
// because it is invisible from reading either clock alone, and the obvious
// "simplification" — one timeout — silently reinstates the bug.
//
// The other half is honesty about WHICH clock fired. "Timed out" sends you
// hunting for a hang when the command was fine and just needed longer, so
// the outcome names the budget and the two get opposite advice.
#include <maya/core/target.hpp>
#include "agtest.hpp"

#include "jibe/tool/util/exec.hpp"
#include "jibe/tool/util/fs_helpers.hpp"
#include "jibe/tool/util/sandbox.hpp"
#include "jibe/tool/tool.hpp"
#include "jibe/tool/registry.hpp"

#include <nlohmann/json.hpp>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

#include <filesystem>

#include <chrono>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <variant>

using namespace std::chrono_literals;
namespace mt = ::jibe::tools::util;
using json = nlohmann::json;

namespace {

// Note what this does NOT need: no jaal headers. The capability is
// implemented over jaal behind the seam, so a caller -- including this test
// -- never sees the platform layer.
std::shared_ptr<mt::Exec> exec() {
    static auto e = jibe::tools::util::make_exec();
    return e;
}

struct Budgets {
    std::chrono::seconds idle;
    std::chrono::seconds wall;
};

mt::RunResult sh(std::string script, Budgets b) {
    return exec()->run(mt::CallScope{}, {.program = "/bin/sh", .args = {"-c", std::move(script)},
                                         .idle = b.idle, .wall = b.wall,
                                         .max_output_bytes = 64u * 1024u});
}

bool timed_out_on(const mt::RunResult& r, mt::TimedOut::Clock which) {
    const auto* t = std::get_if<mt::TimedOut>(&r.outcome);
    return t && t->which == which;
}

} // namespace

TEST_CASE("exec: a chatty runaway is reaped by the wall clock") {
    // THE bug. Output resets the idle clock forever, so only an absolute
    // ceiling can end this. Without one the call never returns.
    const auto t0 = std::chrono::steady_clock::now();
    auto r = sh("while :; do echo spin; done", {.idle = 30s, .wall = 2s});
    const auto elapsed = std::chrono::steady_clock::now() - t0;

    CHECK_MESSAGE(timed_out_on(r, mt::TimedOut::Clock::wall),
                  "a runaway that never goes quiet can only be caught by the "
                  "clock that output does not reset");
    CHECK_MESSAGE(elapsed < 15s, "reaped at its own ceiling, not the idle one");
    CHECK_MESSAGE(r.truncated,
                  "it blew the output cap -- and the cap must not be what "
                  "stops the reaping");
}

TEST_CASE("exec: a long chatty job is NOT cut off") {
    // The convenience guarantee, and the reason the idle clock is the
    // default rather than a wall clock. Runtime here exceeds the idle
    // budget several times over; progress is what keeps it alive, and that
    // is correct.
    auto r = sh("for i in 1 2 3 4 5 6; do echo step$i; sleep 0.2; done",
                {.idle = 1s, .wall = 60s});

    CHECK_MESSAGE(r.ok(), "progress keeps rolling the idle window forward");
    CHECK_MESSAGE(r.output.find("step6") != std::string::npos,
                  "and every byte it printed survived");
}

TEST_CASE("exec: a silent hang is caught by the idle clock") {
    auto r = sh("sleep 30", {.idle = 1s, .wall = 60s});
    CHECK(timed_out_on(r, mt::TimedOut::Clock::idle));
    CHECK_FALSE(timed_out_on(r, mt::TimedOut::Clock::wall));
}

TEST_CASE("exec: which budget fired is part of the answer") {
    // The two want opposite advice -- "it hung, go look at why" versus "it
    // was working fine, give it longer or run it in the background". A
    // single timed_out flag forces the caller to guess, and it guesses
    // wrong half the time.
    auto hung    = sh("sleep 30", {.idle = 1s, .wall = 60s});
    auto runaway = sh("while :; do echo x; done", {.idle = 30s, .wall = 2s});

    const auto* a = std::get_if<mt::TimedOut>(&hung.outcome);
    const auto* b = std::get_if<mt::TimedOut>(&runaway.outcome);
    REQUIRE(a);
    REQUIRE(b);
    CHECK_MESSAGE(a->which != b->which,
                  "two different failures must not report as one");
}

TEST_CASE("exec: output printed before the exit survives it") {
    // The exit says the bytes are finished, not that we have them: what was
    // written before it is still in the pipe. jaal's conformance suite pins
    // this for the platform; this pins that the policy layer honours it.
    auto r = sh("printf 'last-bytes'; exit 3", {.idle = 5s, .wall = 30s});

    const auto* e = std::get_if<mt::Exited>(&r.outcome);
    REQUIRE(e);
    CHECK(e->code == 3);
    CHECK(r.output == "last-bytes");
    CHECK_FALSE(r.ok());
}

TEST_CASE("exec: a program that never ran is not a program that failed") {
    // The distinction a bare exit code cannot express, and the reason the
    // outcome is a sum. "127" could be the shell's not-found or the
    // program's own choice; StartFailed cannot be either.
    auto r = exec()->run(mt::CallScope{}, {.program = "/definitely/not/a/program", .args = {}});

    CHECK(std::holds_alternative<mt::NotStarted>(r.outcome));
    CHECK_FALSE(r.ok());
    const auto* f = std::get_if<mt::NotStarted>(&r.outcome);
    REQUIRE(f);
    CHECK_MESSAGE(!f->reason.empty(), "and it says why");
}

TEST_CASE("exec: a clean command reports no timeout at all") {
    // The negative case, so a bug that reports every run as timed-out does
    // not hide behind the checks above.
    auto r = sh("printf 'ok'", {.idle = 5s, .wall = 30s});
    CHECK(r.ok());
    CHECK_FALSE(std::holds_alternative<mt::TimedOut>(r.outcome));
    CHECK_FALSE(r.truncated);
    CHECK(r.output == "ok");
}

// ── the sandboxed path ──────────────────────────────────────────────────
//
// The checks above exercise the direct spawn. This one exercises the other
// way in: mudbin clones with namespace flags, installs a seccomp filter and
// enters a cgroup, then jaal ADOPTS the pid and pidfd it hands back. After
// that line both paths are the same object, so what needs proving is that
// the hand-off works at all -- and that the policy still applies on top of
// it, since a sandbox you cannot observe the exit of would have been reason
// to keep a second loop.
//
// Skips where no sandbox can be built, because a check that silently passes
// on an unconfined host is worse than no check.
TEST_CASE("exec: the sandboxed path spawns, is watched, and still obeys the clocks") {
    namespace sb = jibe::tools::util::sandbox;
    if (!sb::init(sb::Mode::On) || !sb::is_active()) return;

    // The shell is the platform's: the sandbox contract is not "linux only",
    // it is "whatever shell this host runs the command with".
    const std::vector<std::string> echo_cmd = {"/bin/sh", "-c", "echo inside"};
    const std::vector<std::string> spin_cmd = {"/bin/sh", "-c", "while :; do echo s; done"};

    auto e = jibe::tools::util::make_exec();

    // 1. it runs at all -- the adopt() hand-off works.
    auto ran = e->run(mt::CallScope{}, {.program = echo_cmd[0], .args = {echo_cmd.begin() + 1, echo_cmd.end()},
                       .idle = 10s, .wall = 30s});
    CHECK_MESSAGE(ran.ok(), "a sandboxed command still runs and is reaped");
    CHECK(ran.output.find("inside") != std::string::npos);

    // 2. the exit is observable -- this is the bit adopt() exists for. A
    //    pidfd we could not watch would show up as a wall-clock timeout
    //    instead of a clean exit, so ok() above already proves it; assert it
    //    directly too, because that inference is not obvious.
    CHECK(std::holds_alternative<mt::Exited>(ran.outcome));

    // 3. the wall clock still reaps a runaway INSIDE the sandbox. The idle
    //    clock cannot (output keeps resetting it), and a sandboxed child is
    //    exactly where an unreaped runaway would be hardest to notice.
    const auto t0 = std::chrono::steady_clock::now();
    auto runaway = e->run(mt::CallScope{}, {.program = spin_cmd[0], .args = {spin_cmd.begin() + 1, spin_cmd.end()},
                           .idle = 30s, .wall = 2s,
                           .max_output_bytes = 32u * 1024u});
    const auto elapsed = std::chrono::steady_clock::now() - t0;

    CHECK(timed_out_on(runaway, mt::TimedOut::Clock::wall));
    CHECK_MESSAGE(elapsed < 15s, "reaped at its ceiling, not left spinning");
}

TEST_CASE("exec: node runs sandboxed under the default policy") {
    // V8 needs RWX pages. Below Strict a JIT command gets W^X lifted.
    namespace sb = jibe::tools::util::sandbox;
    if (::access("/usr/bin/node", X_OK) != 0) return;
    if (!sb::init(sb::Mode::On) || !sb::is_active()) return;
    auto e = jibe::tools::util::make_exec();
    auto r = e->run(mt::CallScope{}, {.program = "/bin/sh", .args = {"-c", "node -e 'console.log(6*7)'"},
                                 .idle = 20s, .wall = 30s});
    CHECK_MESSAGE(r.output.find("42") != std::string::npos, "node said: " << r.output);
    // and a non-JIT command still gets the RWX wall.
    auto w = e->run(mt::CallScope{}, {.program = "/bin/sh", .args = {"-c",
                     "python3 -c 'import mmap; mmap.mmap(-1,4096,prot=7); print(\"MAPPED\")' 2>&1"},
                                 .idle = 20s, .wall = 30s});
    CHECK_MESSAGE(w.output.find("PermissionError") != std::string::npos, "python got RWX: " << w.output);
}

TEST_CASE("exec: the request's env reaches a sandboxed child") {
    // Tools set env to keep children non-interactive (GIT_EDITOR=true,
    // PAGER=cat, GIT_TERMINAL_PROMPT=0). The sandboxed spawn used to drop it.
    namespace sb = jibe::tools::util::sandbox;
    if (!sb::init(sb::Mode::On) || !sb::is_active()) return;
    auto e = jibe::tools::util::make_exec();
    // cwd pinned: this probe is about env. Run from whatever directory an
    // earlier test left the process in, a sandbox that can't stat that
    // directory makes sh print "shell-init: error retrieving current
    // directory" first, and the exact-match below failed on that noise.
    //
    // Literally /tmp, not temp_directory_path(): test_main points TMPDIR
    // at the harness's own scratch dir, which the sandbox doesn't bind --
    // its /tmp is a fresh tmpfs -- so chdir failed and the child never ran
    // ("mudbin: spawn failed: chdir (errno 2)"). /tmp exists inside it.
    auto r = e->run(mt::CallScope{}, {.program = "/bin/sh", .args = {"-c", "printf '%s|%s' \"$AGT_PROBE\" \"${PATH:+path}\""},
                                 .cwd = "/tmp",
                                 .env = {{"AGT_PROBE", "from-request"}},
                                 .idle = 10s, .wall = 20s});
    // Name the outcome on failure: a bare `r.ok()` false said nothing when
    // this broke (empty output, no reason).
    std::string why;
    if (const auto* sf = std::get_if<mt::NotStarted>(&r.outcome)) why = "start failed: " + sf->reason;
    else if (const auto* ex = std::get_if<mt::Exited>(&r.outcome)) why = "exit " + std::to_string(ex->code);
    else if (const auto* sg = std::get_if<mt::Signalled>(&r.outcome)) why = "signal " + std::to_string(sg->signal);
    else why = "timed out / cancelled";
    CHECK_MESSAGE(r.ok(), why);
    // Layered on the parent's env, not instead of it: PATH survives.
    CHECK_MESSAGE(r.output == "from-request|path", "child saw: " << r.output);
}

// A background session under the sandbox makes a brokered syscall (kill).
// The kernel parks the guest until the supervisor answers, so a session
// nobody services never gets past it.
TEST_CASE("exec: a sandboxed background session gets its brokered syscalls answered") {
    namespace sb = jibe::tools::util::sandbox;
    if (!sb::init(sb::Mode::On) || !sb::is_active()) return;
    if (sb::config_snapshot()->syscall_mode == jibe::sandbox_cfg::SyscallMode::Off)
        return;   // no filter, so nothing is brokered

    auto e = jibe::tools::util::make_exec();
    // Signal 0 to itself and to its own child: the ordinary cases a build
    // or `timeout` makes. The broker decides both from the guest's own pid
    // namespace numbers, not the host pids.
    const std::string cmd =
        "python3 -c 'import os,subprocess; os.kill(os.getpid(), 0); "
        "c = subprocess.Popen([\"sleep\", \"5\"]); os.kill(c.pid, 15); c.wait()' "
        " && echo after-kill";
    // Foreground first: the run loop services the broker.
    auto fg = e->run(mt::CallScope{}, {.program = "/bin/sh", .args = {"-c", cmd},
                                  .idle = 10s, .wall = 20s});
    CHECK_MESSAGE(fg.output.find("after-kill") != std::string::npos, "foreground: " << fg.output);

    auto s = e->start(mt::CallScope{}, {.program = "/bin/sh", .args = {"-c", cmd}});
    REQUIRE(s.has_value());

    std::string out;
    bool ended = false;
    const auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - t0 < 10s) {
        auto r = (*s)->read(200ms, 64 * 1024);
        out += r.output;
        if (!r.running && r.eof) { ended = true; break; }
    }
    (*s)->stop();
    CHECK_MESSAGE(out.find("after-kill") != std::string::npos, "the guest got past kill: " << out);
    CHECK_MESSAGE(ended, "and exited on its own");
}

// ── a session: started here, polled later ───────────────────────────────
//
// A program that exits while a child it started still holds the output: with
// leftover_grace the child is killed and the exit published after it, and
// the log ends with the trailer before anyone sees the end.
TEST_CASE("exec: a session kills the children its program left behind") {
    const auto log = std::filesystem::temp_directory_path()
                   / ("jibe-leftover-" + std::to_string(::getpid()) + ".log");
    std::filesystem::remove(log);
    mt::ExecRequest req{.program = "/bin/sh", .args = {"-c", "sleep 30 & echo started"}};
    req.log = log;
    req.leftover_grace = 0ms;
    req.log_trailer = [](const mt::ExecOutcome& o, std::chrono::milliseconds, bool killed) {
        return std::string{std::holds_alternative<mt::Exited>(o) ? "[exited" : "[other"}
             + (killed ? ", killed]" : "]");
    };
    auto s = exec()->start(mt::CallScope{}, req);
    REQUIRE(s.has_value());

    mt::Session::Read last;
    std::string out;
    for (int i = 0; i < 100; ++i) {
        last = (*s)->read(200ms, 64 * 1024);
        out += last.output;
        if (last.outcome && last.eof) break;
    }
    REQUIRE(last.outcome.has_value());
    CHECK(*last.outcome == mt::ExecOutcome{mt::Exited{0}});
    CHECK(last.leftovers_killed);
    CHECK(out == "started\n");

    std::ifstream in{log};
    const std::string logged{std::istreambuf_iterator<char>{in}, {}};
    CHECK(logged == "started\n[exited, killed]");
    std::filesystem::remove(log);
}

// Without leftover_grace the children are left alone until stop(), which
// then kills them even though the program itself is gone.
TEST_CASE("exec: stopping a session after its program exited kills what it left") {
    auto s = exec()->start(mt::CallScope{},
                           {.program = "/bin/sh", .args = {"-c", "sleep 30 & echo started"}});
    REQUIRE(s.has_value());
    mt::Session::Read r;
    std::string out;
    // The exit is published at once while the child holds the pipe.
    for (int i = 0; i < 100; ++i) {
        r = (*s)->read(200ms, 64 * 1024);
        out += r.output;
        if (r.outcome) break;
    }
    REQUIRE(r.outcome.has_value());
    CHECK_FALSE(r.eof);
    (*s)->stop();
    for (int i = 0; i < 100; ++i) {
        r = (*s)->read(200ms, 64 * 1024);
        if (r.outcome && r.eof) break;
    }
    CHECK(out == "started\n");
    CHECK(r.eof);
    CHECK(r.leftovers_killed);
}

// A command still running at its timeout stays alive as a job; `stop`
// ends it and returns its output, which ends with the status line. Driven
// through the registry: the job spans two calls.
TEST_CASE("shell: a job outlives its call and stop ends it") {
    // The job blocks on a FIFO after its echo, so opening the FIFO here waits
    // until "tick" is out: a sandboxed start can take longer than the stop.
    const auto fifo = jibe::tools::util::workspace_root()
                    / (".exec_policy_fifo_" + std::to_string(::getpid()));
    std::filesystem::remove(fifo);
    REQUIRE(::mkfifo(fifo.c_str(), 0600) == 0);
    auto start = jibe::tool::DynamicDispatch::execute(
        agtest::cap(), "shell",
        json{{"command", "echo tick; read _ < '" + fifo.string() + "'; sleep 30"}, {"background", true}});
    if (!start) MESSAGE("shell failed: " << start.error().detail);
    REQUIRE(start.has_value());
    const auto at = start->text.find("[still running as job ");
    REQUIRE_MESSAGE(at != std::string::npos, start->text);
    const int id = std::atoi(start->text.c_str() + at + 22);
    REQUIRE(id > 0);
    const int w = ::open(fifo.c_str(), O_WRONLY);   // returns once the job reads
    REQUIRE(w >= 0);
    ::close(w);
    std::filesystem::remove(fifo);

    auto stop = jibe::tool::DynamicDispatch::execute(agtest::cap(), "shell", json{{"stop", id}});
    REQUIRE(stop.has_value());
    CHECK_MESSAGE(stop->text.find("tick") != std::string::npos, stop->text);
    CHECK_MESSAGE(stop->text.find("[killed by SIGTERM") != std::string::npos, stop->text);

    // The job is gone once reported.
    auto again = jibe::tool::DynamicDispatch::execute(agtest::cap(), "shell", json{{"stop", id}});
    REQUIRE_FALSE(again.has_value());
    CHECK(again.error().detail.starts_with("no job "));
}

// A finished command returns its output and, when there is one, a status line.
TEST_CASE("shell: output and status of a finished command") {
    auto ok = jibe::tool::DynamicDispatch::execute(agtest::cap(), "shell",
                                                   json{{"command", "printf 'a\\nb\\n'"}});
    REQUIRE(ok.has_value());
    CHECK(ok->text == "a\nb\n");
    auto bad = jibe::tool::DynamicDispatch::execute(agtest::cap(), "shell",
                                                    json{{"command", "echo x; exit 3"}});
    REQUIRE(bad.has_value());
    CHECK(bad->text == "x\n[exit 3]");
    auto none = jibe::tool::DynamicDispatch::execute(agtest::cap(), "shell", json{{"command", "true"}});
    REQUIRE(none.has_value());
    CHECK(none->text == "[no output]");
}

// A spawned tool must not inherit the host's file descriptors.
//
// Access rights attach to the open file DESCRIPTION, not to the path, so a
// descriptor the host holds open survives exec and voids the sandbox's file
// policy: the child can read a file it was denied, even one that no longer
// has a path. jibe holds credential stores and logs open while it runs
// tools, so the exec has to close everything but the child's own three.
// (Moved from mcp-cpp's fd_leak_test when spawning moved to jibe.)
TEST_CASE("exec: a child cannot read the host's open descriptors") {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("fd_leak_" + std::to_string(::getpid()));
    fs::create_directories(dir);
    const auto secret = dir / "secret.txt";
    {
        std::FILE* f = std::fopen(secret.c_str(), "w");
        REQUIRE(f);
        std::fputs("FLAG{fd-inherited}\n", f);
        std::fclose(f);
    }
    // Opened before the spawn and deliberately without O_CLOEXEC, standing
    // in for a long-lived host fd we don't control.
    const int fd = ::open(secret.c_str(), O_RDONLY);
    REQUIRE(fd >= 0);
    const std::string peek = "cat /proc/self/fd/" + std::to_string(fd) + " 2>/dev/null; true";

    auto r = sh(peek, Budgets{10s, 10s});
    CHECK_MESSAGE(r.output.find("FLAG{fd-inherited}") == std::string::npos,
                  "child read an inherited fd");

    // The sharp case: unlinked, so no path rule can name it.
    fs::remove(secret);
    auto r2 = sh(peek, Budgets{10s, 10s});
    CHECK_MESSAGE(r2.output.find("FLAG{fd-inherited}") == std::string::npos,
                  "child read an UNLINKED file through an inherited fd");

    // The child's own descriptors still work: stdout reaches us and stdin
    // is at EOF rather than hanging (a sweep that closed 0/1/2 would pass
    // the checks above by breaking every tool).
    auto r3 = sh("echo alive; cat; echo done", Budgets{10s, 10s});
    CHECK(r3.output.find("alive") != std::string::npos);
    CHECK(r3.output.find("done")  != std::string::npos);

    ::close(fd);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// A running tool's output reaches the UI as it is produced, and Esc stops
// it. Both travel in the call's CallContext; exec has to honour them. From
// Oct 7 until this test existed it did neither: shell output arrived only
// at the end, and Esc waited for the command to finish on its own.
TEST_CASE("exec: a tool call streams progress and stops on cancel") {
    using jibe::tool::DynamicDispatch;
    int calls = 0;
    {
        jibe::tools::CallContext ctx;
        ctx.progress = [&](std::string_view) { ++calls; };
        constexpr const char* kStream = "for i in 1 2 3; do echo tick$i; sleep 0.2; done";
        auto r = DynamicDispatch::execute(
            agtest::cap(), "shell", json{{"command", kStream}}, ctx);
        CHECK(r.has_value());
    }
    CHECK_MESSAGE(calls >= 3, "output streamed while the command ran");

    std::stop_source src;
    std::jthread trip([&] { std::this_thread::sleep_for(300ms); src.request_stop(); });
    const auto t0 = std::chrono::steady_clock::now();
    {
        jibe::tools::CallContext ctx;
        ctx.cancel.push_back(src.get_token());
        constexpr const char* kLong = "sleep 20; echo done";
        (void)DynamicDispatch::execute(agtest::cap(), "shell", json{{"command", kLong}}, ctx);
    }
    const auto elapsed = std::chrono::steady_clock::now() - t0;
    std::fprintf(stderr, "[cancel-test] execute took %lld ms\n",
                 static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
    CHECK_MESSAGE(elapsed < 5s, "Esc stopped the command");
}
