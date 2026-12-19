#pragma once
// jibe::tools::util — the ONE place jibe runs another program.
//
// Tools ask (Exec below); jaal supplies the primitive (maya::platform::
// posix_process, whose exit is a handle a reactor watches). This is the piece
// in between: the policy.
//
// WHY THIS FILE EXISTS AT ALL
//
// There used to be two poll loops — one in mcp-cpp, one here — and they
// drifted. One grew an absolute wall-clock ceiling, the other kept only an
// idle one, and because jibe installed ITS runner into mcp-cpp whenever
// the sandbox was on, the configuration that shipped was the one without the
// ceiling. A command that never stopped printing was never reaped. The bug
// was not in either loop; it was in there being two.
//
// So there is one, it is here, and the things that used to be duplicated are
// now split by WHO KNOWS THEM:
//
//   jaal     how to spawn, how to wait, how an exit becomes readable.
//            Platform facts, one conformance suite, several backends.
//   here     how long to wait, what to do when that runs out, how much
//            output to keep. Policy, which differs per caller and belongs
//            to the app that has the user.
//   tools    nothing. They state intent and read bytes.
//
// THE TWO CLOCKS, which is the whole reason policy is interesting:
//
//   idle  bounds SILENCE. Reset by every byte, so a build that keeps
//         printing is never cut off however long it runs. This is the one
//         that catches a hang.
//   wall  bounds TOTAL TIME and never resets. This is the one that catches
//         a runaway that stays chatty — which the idle clock structurally
//         cannot, because output is exactly what keeps it alive.
//
// Neither alone is enough and that is not a tuning question, it is what the
// two measure. Tonight's bug was having only the first.

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace jibe::tools::util {

namespace handoff { struct TrustedSnapshot; }

/// What a run needs from the tool call it serves.
struct CallScope {
    /// Live output, the tail a card shows, valid UTF-8. Empty: nobody watches.
    std::function<void(std::string_view)> progress;
    /// The call's cancel (Esc, a newer turn, shutdown).
    std::stop_token stop;
    /// More roots the program may write, besides the workspace.
    std::vector<std::string> extra_roots;
    /// The workspace snapshot the dispatcher took for this call, reused by
    /// the sandbox. Alive for the whole call; null when none was taken.
    const handoff::TrustedSnapshot* trusted = nullptr;
};


// How a run ended: one arm per outcome, each with only what it means.
struct Exited {
    int code = 0;
    friend constexpr bool operator==(const Exited&, const Exited&) = default;
};
struct Signalled {
    int signal = 0;
    friend constexpr bool operator==(const Signalled&, const Signalled&) = default;
};
struct NotStarted {
    std::string reason;
    friend bool operator==(const NotStarted&, const NotStarted&) = default;
};
/// Which budget ran out: idle means it hung, wall means it wanted longer.
struct TimedOut {
    enum class Clock : std::uint8_t { idle, wall };
    Clock which = Clock::idle;
    friend constexpr bool operator==(const TimedOut&, const TimedOut&) = default;
};
/// The call was cancelled.
struct Cancelled {
    friend constexpr bool operator==(Cancelled, Cancelled) = default;
};
/// stop_when fired: the caller had what it needed.
struct StoppedEarly {
    friend constexpr bool operator==(StoppedEarly, StoppedEarly) = default;
};
using ExecOutcome = std::variant<Exited, Signalled, NotStarted, TimedOut, Cancelled, StoppedEarly>;

/// A program to run, and what the caller will wait for.
struct ExecRequest {
    std::string              program;   ///< argv[0]
    std::vector<std::string> args;
    std::string              cwd;       ///< empty: ours
    std::vector<std::pair<std::string, std::string>> env;   ///< layered on ours
    /// Budgets (see THE TWO CLOCKS). nullopt: ExecDefaults. Sessions keep
    /// none: whoever polls one owns its clock.
    std::optional<std::chrono::seconds> idle;
    std::optional<std::chrono::seconds> wall;
    /// run(): bytes kept in the result. start(): bytes the read window holds.
    std::optional<std::size_t> max_output_bytes;
    /// run() only: given the output so far, true stops it as done early.
    std::function<bool(std::string_view)> stop_when;
    /// start() only: every byte is also appended to this file, created 0600
    /// (it must not exist; a symlink is refused). Empty: no file.
    std::filesystem::path log;
    /// start() only: once the program has exited, how long a child it left
    /// behind may keep the output open before the whole tree is killed.
    /// nullopt: until stop(). Set, the exit is published only after that.
    std::optional<std::chrono::milliseconds> leftover_grace;
    /// start() only: text appended to `log` once, after the last byte of
    /// output. Called on the session's own thread.
    std::function<std::string(const ExecOutcome&, std::chrono::milliseconds elapsed,
                              bool leftovers_killed)> log_trailer;
};

struct RunResult {
    std::string output;          ///< stdout+stderr interleaved, valid UTF-8
    ExecOutcome outcome;
    bool        truncated = false;   ///< the output hit max_output_bytes
    std::chrono::milliseconds elapsed{0};

    [[nodiscard]] bool ok() const noexcept {
        const auto* e = std::get_if<Exited>(&outcome);
        return e && e->code == 0;
    }
};

/// A program that outlives the call which started it. The session owns the
/// process, its output and the read cursor; a holder keeps only the handle.
/// read(), running() and stop() are safe from any thread at once; two reads
/// never return the same byte. Dropping the last handle stops the program.
class Session {
  public:
    virtual ~Session() = default;

    struct Read {
        std::string output;          ///< new since the last read, at most `max` (the newest)
        std::size_t dropped = 0;     ///< bytes no read will return (scrolled out or over `max`)
        bool        running = true;
        /// The pipe closed. Not the same as !running: a child the program
        /// left behind can hold the pipe open after it exits.
        bool        eof = false;
        std::optional<ExecOutcome> outcome;   ///< set once reaped
        /// Children it left holding the output were killed (leftover_grace or stop()).
        bool        leftovers_killed = false;
        std::chrono::seconds uptime{0};
    };

    /// Wait up to `wait` for new output or the end, then take what is new.
    [[nodiscard]] virtual Read read(std::chrono::milliseconds wait, std::size_t max) = 0;
    /// Never blocks and takes no output.
    [[nodiscard]] virtual bool running() = 0;
    /// SIGTERM, then SIGKILL after a grace. Returns at once; idempotent.
    virtual void stop() noexcept = 0;
    /// ExecRequest::log when one was asked for and opened; empty otherwise.
    [[nodiscard]] virtual std::filesystem::path log() const = 0;
};

class Exec {
  public:
    Exec() = default;
    Exec(const Exec&) = delete;
    Exec& operator=(const Exec&) = delete;
    virtual ~Exec() = default;

    /// Run to completion, streaming to scope.progress and stopping on scope.stop.
    [[nodiscard]] virtual RunResult run(const CallScope& scope, const ExecRequest& req) = 0;
    /// Start and come back for it later. Confined like run().
    [[nodiscard]] virtual std::expected<std::shared_ptr<Session>, std::string>
    start(const CallScope& scope, const ExecRequest& req) = 0;
};

/// Defaults applied when a request leaves a budget unset.
///
/// Generous on purpose. A ceiling that fires on real work teaches people to
/// raise it everywhere, and a limit everyone disables is not a limit. The
/// wall default is derived from the idle one rather than fixed, so a caller
/// that asks for a long silence implicitly asks for a long run.
///
/// `$JIBE_TOOL_HARD_TIMEOUT_SECS` overrides the wall default for the
/// process (0 disables the wall clock entirely). A ceiling nobody can raise
/// is its own kind of broken: the one session where a legitimate job needs
/// forty minutes should not need a rebuild.
struct ExecDefaults {
    std::chrono::seconds idle{120};
    /// wall = idle × this, floored at `wall_floor`.
    int                  wall_multiple = 20;
    std::chrono::seconds wall_floor{600};
    std::size_t          max_output_bytes = 8u * 1024u * 1024u;
    /// SIGTERM, then this long, then SIGKILL. Long enough for a shell to
    /// flush and reap its own children; short enough not to look hung.
    std::chrono::milliseconds kill_grace{2000};
};

/// Build jibe's exec capability.
///
/// Sandboxed when a sandbox is active. Two ways in, one way to watch:
/// mudbin clones with namespace flags, installs a seccomp filter and enters
/// a cgroup -- none of which is expressible as "fork then exec this argv" --
/// so it spawns, and jaal adopts the pid and pidfd it hands back. Everything
/// after that line is identical whichever way the child started, including
/// the conformance suite that pins the exit semantics.
///
/// The seccomp broker, when the policy delegates syscalls, is serviced in
/// the SAME reactor wait as output and exit. The kernel blocks the guest
/// until someone answers a brokered call, so an unpolled listener is a hang
/// rather than a weaker wall -- and a wait that already covers three kinds
/// of readiness is the reason not to grow a thread for it.
[[nodiscard]] std::shared_ptr<Exec>
make_exec(ExecDefaults defaults = {});

/// Run fn(0..n-1) on a maya::scope, the caller taking share 0; every share
/// is joined before it returns. The fan-out behind the libraries' splitters.
void scope_fan_out(std::size_t n, const std::function<void(std::size_t)>& fn);

// ── run_child: the one supervise loop ───────────────────────────────────────────
//
// Everything jibe runs to completion goes through here: tool commands,
// git for checkpoints, the keyring helpers, sandbox probes, hooks. jaal
// spawns (or adopts what the sandbox spawned) and makes the exit a handle;
// this loop is the policy around it: two clocks, SIGTERM then SIGKILL,
// output cap, progress, cancel, the seccomp broker.

/// A child the sandbox started, for run_child to adopt. The sandbox gets the
/// write end of one pipe for stdout+stderr and hands back the rest.
struct AdoptedChild {
    int pid = -1;
    int pidfd = -1;
    int supervisor_fd = -1;                 ///< seccomp listener, -1 if none
    std::function<bool()> service_broker;   ///< answer one notification
    std::function<bool()> kill_tree;        ///< cgroup.kill; false = fall back
    /// Resources the sandbox must keep alive for the child's whole life: the
    /// filtered network proxy owns the listening socket in the guest's netns,
    /// and dropping it closes that socket under the guest.
    std::shared_ptr<void> keepalive;
    bool leads_own_group = true;
    std::string error;                      ///< non-empty = it never started
};

struct ChildRun {
    /// argv[0] is the program; no shell unless argv says so.
    std::vector<std::string> argv;
    /// Windows: the command line verbatim (cmd.exe /S /C "..."), instead
    /// of quoting argv. Ignored elsewhere.
    std::string windows_command_line;
    std::string cwd;                                          ///< empty = ours
    std::vector<std::pair<std::string, std::string>> env;     ///< layered on ours
    /// Bytes written to the child's stdin, then closed. Empty = /dev/null.
    std::string stdin_data;
    /// Keep stderr apart in ChildResult::err instead of merging it into
    /// output. Off by default (one stream, the order a terminal shows).
    bool split_stderr = false;

    std::chrono::milliseconds idle{120'000};   ///< silence budget; 0 = none
    std::chrono::milliseconds wall{0};         ///< ceiling from spawn; 0 = none
    std::chrono::milliseconds kill_grace{2000};
    std::size_t max_output_bytes = 30'000;

    /// Whole buffer so far, at most every ~80 ms and once at the end.
    std::function<void(std::string_view)> on_progress;
    /// Polled each wake (at least every 100 ms); true stops the child.
    std::function<bool()> stop_requested;
    /// Given the output so far; true stops the child as "done early".
    std::function<bool(std::string_view)> stop_when;
    /// Spawn inside a sandbox instead: receives the write ends of the output
    /// pipes (err_fd == out_fd unless split_stderr) and the read end of the
    /// stdin pipe (-1 = /dev/null), returns what it started.
    std::function<AdoptedChild(int out_fd, int err_fd, int in_fd)> spawn_adopted;
};

struct ChildResult {
    bool started = false;
    std::string start_error;
    std::string output;               ///< stdout+stderr, raw bytes
    std::string err;                  ///< stderr, only with split_stderr
    bool truncated = false;
    /// How it ended. Exactly one of these describes it.
    bool exited = false;   int exit_code = 0;     ///< ran and returned
    bool signalled = false; int signal = 0;       ///< killed (by us or the OS)
    bool timed_out_idle = false;
    bool timed_out_wall = false;
    bool cancelled = false;
    bool stopped_early = false;
    std::chrono::milliseconds elapsed{0};
};

[[nodiscard]] ChildResult run_child(const ChildRun& run);

/// How many shares are worth making: the hardware threads.
[[nodiscard]] std::size_t fan_out_width() noexcept;

}  // namespace jibe::tools::util
