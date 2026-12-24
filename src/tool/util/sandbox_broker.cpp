// The syscall supervisor's decision policy. Scalars only — see the header for
// why that constraint is structural rather than a simplification.

#include <maya/core/target.hpp>
#include "jibe/tool/util/sandbox_broker.hpp"

#include <maya/runtime.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <signal.h>
#include <fcntl.h>          // open  (reading /proc/<pid>/...)
#include <unistd.h>         // read, close
#include <dirent.h>         // opendir/readdir  (/proc/<pid>/task)
#include <cstdio>           // snprintf
#include <cstdlib>          // strtol
#include <cstring>
#include <vector>

namespace jibe::tools::util::sandbox::broker {

namespace {


// ptrace(2) requests we are willing to reason about. The rest are denied, not
// because each is dangerous but because a supervisor that allows requests it
// has not thought about is not a policy.
//
// PTRACE_TRACEME is the interesting case: it is how a child ASKS to be traced
// by its own parent, which is exactly what `strace prog` and a debugger-under-
// test do. It grants the tracer no new authority -- the child is volunteering.
[[nodiscard]] const char* ptrace_request_name(std::uint64_t req) {
    switch (req) {
        case PTRACE_TRACEME:     return "TRACEME";
        case PTRACE_ATTACH:      return "ATTACH";
        case PTRACE_SEIZE:       return "SEIZE";
        case PTRACE_PEEKDATA:    return "PEEKDATA";
        case PTRACE_POKEDATA:    return "POKEDATA";
        case PTRACE_CONT:        return "CONT";
        case PTRACE_DETACH:      return "DETACH";
        case PTRACE_GETREGSET:   return "GETREGSET";
        case PTRACE_SETOPTIONS:  return "SETOPTIONS";
        default:                 return "?";
    }
}

[[nodiscard]] std::string signal_name(std::uint64_t sig) {
    switch (sig) {
        case 0:        return "0";        // existence probe, sends nothing
        case SIGTERM:  return "SIGTERM";
        case SIGKILL:  return "SIGKILL";
        case SIGINT:   return "SIGINT";
        case SIGHUP:   return "SIGHUP";
        case SIGUSR1:  return "SIGUSR1";
        case SIGUSR2:  return "SIGUSR2";
        case SIGCHLD:  return "SIGCHLD";
        case SIGSTOP:  return "SIGSTOP";
        case SIGCONT:  return "SIGCONT";
        default:       return std::to_string(sig);
    }
}

// Is `target` a descendant of the requester, where `target` is a pid as the REQUESTER sees it?
// For ptrace: a debugger attaching to its own child.
//
// The numbers are not in one space: a command has a pid namespace of its own, `requester_host_pid`
// is ours. So walk /proc/<pid>/task/<tid>/children down from the requester, in our numbers, and
// ask each one what it is called in there (NSpid's last field).
//
// Fails CLOSED at every step: an unreadable proc file, a missing NSpid line, or a walk that
// exceeds its bound all mean "not a descendant". Bounded because a command could fork a deep tree
// and make jibe do the work, inside the poll loop the command is blocked on.
[[nodiscard]] bool is_descendant_of(std::uint32_t requester_host_pid,
                                    std::int32_t  target_ns_pid) noexcept {
    if (target_ns_pid <= 0 || requester_host_pid == 0) return false;

    constexpr int kMaxVisit = 4096;    // generous for a build, bounded for a bomb

    // Read a whole small proc file. Returns empty on any failure.
    const auto slurp = [](const char* path) -> std::string {
        const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) return {};
        std::string out;
        char buf[4096];
        for (;;) {
            const auto n = ::read(fd, buf, sizeof buf);
            if (n <= 0) break;
            out.append(buf, static_cast<std::size_t>(n));
            if (out.size() > 64 * 1024) break;     // a children list this big is a bomb
        }
        ::close(fd);
        return out;
    };

    // The pid `host_pid` has in its INNERMOST namespace, from NSpid. A kernel
    // without NSpid (pre-4.1) reports nothing, and we fail closed.
    const auto ns_pid_of = [&](std::uint32_t host_pid) -> std::int32_t {
        char path[64];
        std::snprintf(path, sizeof path, "/proc/%u/status", host_pid);
        const std::string st = slurp(path);
        const auto at = st.find("\nNSpid:");
        if (at == std::string::npos) return -1;
        const auto eol = st.find('\n', at + 1);
        const std::string line = st.substr(at + 1, eol - at - 1);
        // "NSpid:\t<outer>\t<...>\t<innermost>" -- take the LAST field.
        const auto sp = line.find_last_of(" \t");
        if (sp == std::string::npos) return -1;
        return static_cast<std::int32_t>(std::strtol(line.c_str() + sp + 1,
                                                     nullptr, 10));
    };

    // Walk the requester's descendants, breadth-first, and ask each one what
    // pid it thinks it has. Comparing in the GUEST's number space is what
    // makes this correct regardless of how many namespaces are nested.
    std::vector<std::uint32_t> frontier{requester_host_pid};
    int visited = 0;
    while (!frontier.empty() && visited < kMaxVisit) {
        const std::uint32_t pid = frontier.back();
        frontier.pop_back();
        ++visited;

        if (pid != requester_host_pid && ns_pid_of(pid) == target_ns_pid)
            return true;

        // Children are per-THREAD, so every task of this process contributes.
        char tdir[64];
        std::snprintf(tdir, sizeof tdir, "/proc/%u/task", pid);
        DIR* d = ::opendir(tdir);
        if (!d) continue;
        while (const dirent* e = ::readdir(d)) {
            if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
            char cpath[320];
            std::snprintf(cpath, sizeof cpath, "/proc/%u/task/%s/children",
                          pid, e->d_name);
            const std::string kids = slurp(cpath);
            const char* p = kids.c_str();
            while (*p) {
                while (*p == ' ' || *p == '\n') ++p;
                if (!*p) break;
                char* end = nullptr;
                const long v = std::strtol(p, &end, 10);
                if (end == p) break;
                if (v > 0) frontier.push_back(static_cast<std::uint32_t>(v));
                p = end;
            }
        }
        ::closedir(d);
    }
    return false;
}

// A process's status text; empty when it cannot be read or is absurdly long.
[[nodiscard]] std::string status_of(const std::string& who) noexcept {
    const int fd = ::open(("/proc/" + who + "/status").c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    std::string st;
    char buf[4096];
    for (;;) {
        const auto n = ::read(fd, buf, sizeof buf);
        if (n == 0) break;
        if (n < 0 || st.size() > 64 * 1024) { st.clear(); break; }
        st.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fd);
    return st;
}

// The requester's pid as IT sees it (innermost space), or -1.
[[nodiscard]] std::int32_t own_pid_of(std::uint32_t host_pid) noexcept {
    const std::string st = status_of(std::to_string(host_pid));
    if (spaces_in(st) == 0) return -1;
    const auto at = st.find("\nNSpid:");
    const std::string line = st.substr(at + 1, st.find('\n', at + 1) - at - 1);
    return static_cast<std::int32_t>(std::strtol(line.c_str() + line.find_last_of(" \t") + 1, nullptr, 10));
}

// Is the requester in a process space inside ours? A process never changes its space, so this
// cannot go stale before the kernel acts. Unknown counts as no.
[[nodiscard]] bool in_own_space(std::uint32_t host_pid) noexcept {
    const int ours = spaces_in(status_of("self"));
    return host_pid != 0 && ours > 0 && spaces_in(status_of(std::to_string(host_pid))) > ours;
}

}  // namespace

namespace {

// The blocked-activity feed's storage.
//
// `maya::snapshot<T>` rather than a raw std::mutex or a guarded<T>: the feed is
// a small value replaced whole on every denial and copied out by the reader, so
// a lock-free immutable value fits exactly -- no rank, no capability, and
// `record()` (called from the broker's supervisor thread) never has to prove
// what it holds. "Forgot the lock" stays unrepresentable: the only writes are
// `update()`, which builds a NEW vector from the old one.
//
// Function-local static so initialisation order cannot bite: the first denial
// can arrive from a worker thread during startup, and a file-scope global would
// be a race with its own constructor.
maya::snapshot<std::vector<Event>>& feed() {
    static maya::snapshot<std::vector<Event>> f;
    return f;
}

// How many distinct events to keep.
//
// Bounded because a guest hammering a denied syscall in a loop would otherwise
// grow this without limit -- a denial of service the supervisor inflicts on its
// own host. 64 is chosen for the READER, not for memory: a pane showing more
// than a screenful of denials has stopped communicating, and the coalescing
// below means 64 distinct events covers far more than 64 syscalls.
constexpr std::size_t kMaxEvents = 64;

}  // namespace

void record(const Event& ev) {
    // Allows are not blocked activity. The broker logs both -- the log is a
    // trace -- but a feed that lists every permitted syscall is an strace, and
    // the one denial that matters would drown in it.
    if (ev.allowed) return;

    (void)feed().update([](const std::vector<Event>& old, const Event& in) {
        std::vector<Event> events = old;
        // Coalesce an identical repeat. Checked against the LAST event only,
        // not the whole feed: a build that alternates two denied calls should
        // show both interleaved rather than two counters, because the order is
        // the information -- it tells you what the toolchain was doing.
        if (!events.empty()) {
            auto& last = events.back();
            if (last.syscall == in.syscall &&
                last.detail == in.detail) {
                // Saturate rather than wrap. A count that rolls over to 0 would
                // read as "this never happened", which is the worst possible
                // lie for an audit surface to tell.
                if (last.count < UINT32_MAX) ++last.count;
                return events;
            }
        }

        Event incoming = in;
        incoming.count = 1;
        events.push_back(std::move(incoming));

        // Drop the OLDEST when full, keeping the newest. A guest trying to
        // flush evidence of an early denial has to push 64 DISTINCT denials
        // through, every one of which is itself recorded -- so the attempt is
        // louder than the thing it would hide.
        if (events.size() > kMaxEvents) events.erase(events.begin());
        return events;
    }, ev);
}

std::vector<Event> blocked_feed() {
    // A copy, deliberately: the caller is on another thread. The snapshot
    // value is immutable, so copying it out needs no lock at all.
    return feed().get();
}

void clear_blocked_feed() {
    feed().store({});
}

std::vector<std::uint32_t> brokered_syscalls() {
#if defined(SYS_ptrace) && defined(SYS_kill)
    // Exactly two, and the shortness of this list is the design.
    //
    // A syscall belongs here only if ALL of:
    //   - a scalar argument carries the decision (no pointer, no TOCTOU)
    //   - a flat deny is genuinely wrong sometimes (so brokering buys
    //     compatibility, not just a log line)
    //   - a flat allow is genuinely wrong sometimes (so there is a decision
    //     to make at all)
    //
    // ptrace and kill meet all three. Nothing involving a path does, because
    // the path is a pointer; those belong in landlock. Nothing involving
    // sockets does yet either -- socket() is scalar-decidable and mudbin even
    // ships a helper, but the network namespace already gives a stronger,
    // race-free answer, and two mechanisms for one boundary is how they drift.
    return {static_cast<std::uint32_t>(SYS_ptrace),
            static_cast<std::uint32_t>(SYS_kill)};
#else
    return {};
#endif
}

Verdict decide(std::uint32_t nr, const std::uint64_t args[6],
               std::uint32_t guest_pid, std::uint32_t guest_pgid,
               Event* out_event) {
    auto record = [&](const char* sc, std::string detail, bool allowed) {
        if (out_event) {
            out_event->syscall = sc;
            out_event->detail = std::move(detail);
            out_event->allowed = allowed;
        }
        return allowed ? Verdict::Allow : Verdict::Deny;
    };

#if defined(SYS_ptrace) && defined(SYS_kill)
    if (nr == static_cast<std::uint32_t>(SYS_ptrace)) {
        const std::uint64_t request = args[0];
        const auto target = static_cast<std::uint32_t>(args[1]);
        const char* rname = ptrace_request_name(request);
        std::string detail = std::string{rname} +
                             " pid=" + std::to_string(target);

        // An unknown request is denied REGARDLESS of target.
        //
        // Checked before the target rules, and that order is the fix for a bug
        // this file shipped: the target check came first, so an unrecognised
        // request aimed at our own group was allowed. There are ~40 ptrace
        // requests, several of them (PTRACE_SETREGS, PTRACE_POKEUSER) are how
        // you rewrite a traced process's execution, and "it is one of ours" is
        // not a reason to permit an operation nobody reasoned about. A
        // supervisor that allows requests it does not understand is not a
        // policy.
        if (std::string_view{rname} == "?")
            return record("ptrace", std::move(detail), false);

        // TRACEME: the caller volunteers to be traced by its own parent. No
        // new authority over anything else, and it is how `strace prog` works
        // from the inside. Allowed.
        if (request == PTRACE_TRACEME)
            return record("ptrace", std::move(detail), true);

        // Everything else names a TARGET, and the target is a scalar, so this
        // is exactly the shape brokering is sound for.
        //
        // Allowed only inside our own process group. A debugger attaching to
        // its own child is ordinary; reaching outside the group is the shape of
        // an escape -- and pid 1 inside a pid namespace is the sandbox's own
        // init, which is a container-escape primitive rather than a debugging
        // step.
        //
        // Deliberately NOT "same pid namespace": we cannot ask the kernel that
        // from a register value, and guessing would be the kind of almost-right
        // check this file exists to avoid. The process group is something we
        // know for certain because we set it.
        if (target == 0 || target == guest_pid)
            return record("ptrace", std::move(detail), true);
        if (guest_pgid != 0 && target == guest_pgid)
            return record("ptrace", std::move(detail), true);
        if (const auto me = own_pid_of(guest_pid); me > 0 && static_cast<std::int32_t>(target) == me)
            return record("ptrace", std::move(detail), true);
        // ...and a DESCENDANT, which is the ordinary debugger case the
        // paragraph above describes ("a debugger attaching to its own child").
        // Equality alone could never express it: a child's pid is neither the
        // leader's pid nor the pgid.
        if (is_descendant_of(guest_pid, static_cast<std::int32_t>(target)))
            return record("ptrace", std::move(detail), true);
        return record("ptrace", std::move(detail), false);
    }

    if (nr == static_cast<std::uint32_t>(SYS_kill)) {
        // kill(pid, sig). Both scalars; the kernel reads the low 32 bits, as here.
        const auto target = static_cast<std::int32_t>(args[0]);
        std::string detail = signal_name(args[1]) + " pid=" + std::to_string(target);
        return record("kill", std::move(detail), may_signal(target, in_own_space(guest_pid)));
    }
#else
    (void)nr; (void)args; (void)guest_pid; (void)guest_pgid;
#endif

    // A syscall we asked to broker and then did not handle. Denying is the only
    // safe default -- allowing would mean the brokered list and this function
    // can drift apart silently, in the permissive direction.
    return record("?", "unhandled brokered syscall", false);
}

}  // namespace jibe::tools::util::sandbox::broker
