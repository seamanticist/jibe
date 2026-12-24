// The syscall supervisor's decision policy.
//
// Unit-testable because `decide()` is pure: scalars in, verdict out, no I/O and
// no guest memory. That is the whole reason it is shaped that way -- the
// interesting cases are "attach to pid 1" and "signal outside the group", and
// arranging those against a real kernel would mean staging a real escape
// attempt. Here they are three lines each.
//
// What this canNOT check is that the supervisor is wired, polled, and answers
// in time. A policy that decides perfectly and is never asked is a hang. That
// is sandbox_live_check's job (cases 9-11), and the two together are what make
// brokering safe to ship.

#include <maya/core/target.hpp>
#include <doctest/doctest.h>

// Linux-only, because the thing under test is. Brokering is built on seccomp
// user-notify, and the cases below are written in terms of PTRACE_* request
// numbers from <sys/ptrace.h> -- darwin's ptrace is a different interface with
// PT_* constants and no PTRACE_TRACEME at all, so this TU does not compile
// there.
//
// This guard was added when macOS became a real sandbox target: before that
// the file was simply never built on a mac and the breakage was invisible.
// Guarded rather than ported, because there is no macOS broker to test -- the
// seatbelt backend reports `syscall.filter: none` precisely because the
// mechanism does not exist on this platform.

#include "jibe/tool/util/sandbox_broker.hpp"
#include "jibe/tool/util/secret_moves.hpp"

#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>   // RENAME_EXCHANGE
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace br = jibe::tools::util::sandbox::broker;

namespace {

// Our guest: pid 4242, leading its own process group (mudbin calls setsid, so
// the child leads a group and every descendant inherits it -- that is what
// makes "inside my own group" decidable from a register value).
constexpr std::uint32_t kGuest = 4242;
constexpr std::uint32_t kGroup = 4242;

br::Verdict ptrace_call(std::uint64_t request, std::uint64_t target,
                        br::Event* ev = nullptr) {
    const std::uint64_t args[6] = {request, target, 0, 0, 0, 0};
    br::Event local;
    return br::decide(static_cast<std::uint32_t>(SYS_ptrace), args, kGuest,
                      kGroup, ev ? ev : &local);
}

br::Verdict kill_call(std::int64_t target, std::uint64_t sig,
                      br::Event* ev = nullptr) {
    const std::uint64_t args[6] = {static_cast<std::uint64_t>(target), sig,
                                   0, 0, 0, 0};
    br::Event local;
    return br::decide(static_cast<std::uint32_t>(SYS_kill), args, kGuest,
                      kGroup, ev ? ev : &local);
}

}  // namespace

TEST_CASE("broker: removes and renames are read from their registers") {
    using jibe::tools::util::move_call, jibe::tools::util::MoveCall;
    const std::uint64_t at_cwd = static_cast<std::uint32_t>(AT_FDCWD);
    const std::uint64_t args[6] = {at_cwd, 0x1000, 7, 0x2000, RENAME_EXCHANGE, 0};
    CHECK((move_call(SYS_renameat2, args) == MoveCall{{AT_FDCWD, 0x1000}, MoveCall::At{7, 0x2000}, RENAME_EXCHANGE}));
    // A null path is the kernel's to refuse: it never turns a rename into a remove.
    const std::uint64_t null_to[6] = {at_cwd, 0x1000, at_cwd, 0, 0, 0};
    CHECK((move_call(SYS_renameat2, null_to) == MoveCall{{AT_FDCWD, 0x1000}, MoveCall::At{AT_FDCWD, 0}, 0}));
    const std::uint64_t remove[6] = {5, 0x1000, 0, 0, 0, 0};
    CHECK((move_call(SYS_unlinkat, remove) == MoveCall{{5, 0x1000}, {}, 0}));
    const std::uint64_t folder[6] = {5, 0x1000, AT_REMOVEDIR, 0, 0, 0};
    CHECK_FALSE(move_call(SYS_unlinkat, folder));
    for (const auto nr : br::brokered_syscalls()) CHECK_FALSE(move_call(nr, args));
    for (const auto nr : jibe::tools::util::move_syscalls()) CHECK((nr == SYS_unlinkat || move_call(nr, args)));
}

TEST_CASE("broker: only scalar-decidable syscalls are brokered") {
    // The list is short BY DESIGN, and this pins why. A syscall belongs there
    // only if a scalar carries the decision -- anything taking a path is a
    // pointer, and reading guest memory then approving the call is the TOCTOU
    // bug the kernel documentation warns about. Those rules belong in landlock,
    // which the kernel enforces with no race.
    const auto list = br::brokered_syscalls();
    REQUIRE(list.size() == 2);
    CHECK(list[0] == static_cast<std::uint32_t>(SYS_ptrace));
    CHECK(list[1] == static_cast<std::uint32_t>(SYS_kill));
}

TEST_CASE("broker: PTRACE_TRACEME is allowed") {
    // The child volunteering to be traced by its own parent. It grants no
    // authority over anything else, and it is how `strace prog` works from the
    // inside -- the compiler profile KILLS ptrace, so without brokering every
    // debugger and every strace-under-test dies outright.
    br::Event ev;
    CHECK(ptrace_call(PTRACE_TRACEME, 0, &ev) == br::Verdict::Allow);
    CHECK(ev.allowed);
    CHECK(ev.syscall == "ptrace");
    // The audit line names the request, because "ptrace denied" is useless and
    // "ptrace TRACEME allowed" is actionable.
    CHECK(ev.detail.find("TRACEME") != std::string::npos);
}

TEST_CASE("broker: attaching outside our own group is denied") {
    // pid 1 inside a pid namespace is the sandbox's own init: attaching to it
    // is a container-escape primitive, not a debugging step. The target is a
    // SCALAR, which is exactly why this is soundly decidable -- no guest memory
    // is read, so there is no window to race.
    br::Event ev;
    CHECK(ptrace_call(PTRACE_ATTACH, 1, &ev) == br::Verdict::Deny);
    CHECK(!ev.allowed);
    CHECK(ev.detail.find("ATTACH") != std::string::npos);
    CHECK(ev.detail.find("pid=1") != std::string::npos);

    // An unrelated pid, likewise.
    CHECK(ptrace_call(PTRACE_ATTACH, 99999) == br::Verdict::Deny);
    CHECK(ptrace_call(PTRACE_SEIZE, 99999) == br::Verdict::Deny);
}

TEST_CASE("broker: attaching within our own group is allowed") {
    // A debugger attaching to its own child is ordinary. `cargo test` under
    // gdb, a test suite that straces a helper it spawned.
    CHECK(ptrace_call(PTRACE_ATTACH, kGuest) == br::Verdict::Allow);
    CHECK(ptrace_call(PTRACE_ATTACH, kGroup) == br::Verdict::Allow);
    // Target 0 means "self" for the requests that accept it.
    CHECK(ptrace_call(PTRACE_ATTACH, 0) == br::Verdict::Allow);
}

TEST_CASE("broker: who has a process space of its own is read from NSpid") {
    CHECK(br::spaces_in("Name:\tx\nNSpid:\t4242\nNSpgid:\t1\n") == 1);
    CHECK(br::spaces_in("Name:\tx\nNSpid:\t4242\t7\nNSpgid:\t1\t1\n") == 2);
    CHECK(br::spaces_in("Name:\tx\nNSpid:\t4242\t7\t2\n") == 3);
    // Unknown, cut off or not numbers: no answer, which denies.
    CHECK(br::spaces_in("") == 0);
    CHECK(br::spaces_in("Name:\tx\nPid:\t7\n") == 0);
    CHECK(br::spaces_in("Name:\tx\nNSpid:\t4242\t7") == 0);
    CHECK(br::spaces_in("Name:\tx\nNSpid:\t4242\t-7\n") == 0);
    // A program names itself: the name is escaped by the kernel, and only a line's start counts.
    CHECK(br::spaces_in("Name:\tNSpid: 1 2\nNSpid:\t4242\n") == 1);
}

TEST_CASE("broker: nothing in jibe's own process space can be signalled") {
    // The asker is this very process: were it a command, its numbers would be jibe's.
    const auto from = [](std::uint32_t asker, std::int64_t target, std::uint64_t sig) {
        const std::uint64_t args[6] = {static_cast<std::uint64_t>(target), sig, 0, 0, 0, 0};
        br::Event ev;
        const auto v = br::decide(static_cast<std::uint32_t>(SYS_kill), args, asker, asker, &ev);
        CHECK(ev.allowed == (v == br::Verdict::Allow));
        return v;
    };
    const auto self = static_cast<std::uint32_t>(::getpid());
    for (const std::uint32_t asker : {self, 0u, 0xffffffffu})
        for (const std::int64_t target : {std::int64_t{self}, -std::int64_t{self}, std::int64_t{0}, std::int64_t{1},
                                          std::int64_t{-1}, std::int64_t{::getppid()}, std::int64_t{INT32_MIN}})
            for (const std::uint64_t sig : {std::uint64_t{SIGTERM}, std::uint64_t{0}})
                CHECK(from(asker, target, sig) == br::Verdict::Deny);
    CHECK(kill_call(1, SIGKILL) == br::Verdict::Deny);
}

TEST_CASE("broker: an unhandled brokered syscall is denied") {
    // The fail-safe direction. If brokered_syscalls() ever grows an entry that
    // decide() does not handle, the two have drifted -- and the default must be
    // deny, because the alternative is a silent widening that no test would
    // notice.
    const std::uint64_t args[6] = {0, 0, 0, 0, 0, 0};
    br::Event ev;
    // SYS_getpid is never brokered, so this stands in for "a number decide()
    // has no case for".
    CHECK(br::decide(static_cast<std::uint32_t>(SYS_getpid), args, kGuest,
                     kGroup, &ev) == br::Verdict::Deny);
    CHECK(!ev.allowed);
}

TEST_CASE("broker: an unknown ptrace request is denied") {
    // Not because each unknown request is dangerous, but because a supervisor
    // that allows requests it has not reasoned about is not a policy. There are
    // ~40 ptrace requests and several (PTRACE_SETREGS, PTRACE_POKEUSER) rewrite
    // a traced process's execution.
    //
    // Checked with a target INSIDE our own group, because that is where the
    // first version of this policy was wrong: the target rule ran before the
    // request rule, so an unrecognised request aimed at our own child was
    // allowed. "It is one of ours" is not a reason to permit an operation
    // nobody reasoned about.
    CHECK(ptrace_call(0xdead, kGuest) == br::Verdict::Deny);
}

TEST_CASE("broker feed: only denials are recorded") {
    // The broker logs both outcomes -- the log is a trace -- but the FEED is a
    // security surface. A feed listing every permitted syscall is an strace,
    // and the one denial that matters would drown in it.
    br::clear_blocked_feed();

    br::Event allowed{"ptrace", "TRACEME pid=0", true, 1};
    br::Event denied{"ptrace", "ATTACH pid=1", false, 1};
    br::record(allowed);
    br::record(denied);

    const auto feed = br::blocked_feed();
    REQUIRE(feed.size() == 1);
    CHECK(feed[0].detail == "ATTACH pid=1");
    CHECK(!feed[0].allowed);
}

TEST_CASE("broker feed: identical repeats coalesce into a count") {
    // A loop hammering one denied call should be one readable line, not 4096.
    // The count is also the information: a stray call and a loop are different
    // problems and "× 4096" is what distinguishes them.
    br::clear_blocked_feed();

    br::Event ev{"ptrace", "ATTACH pid=1", false, 1};
    for (int i = 0; i < 500; ++i) br::record(ev);

    const auto feed = br::blocked_feed();
    REQUIRE(feed.size() == 1);
    CHECK(feed[0].count == 500);
}

TEST_CASE("broker feed: interleaved denials stay separate") {
    // Coalescing is against the LAST event only, not the whole feed. A build
    // alternating two denied calls should show both interleaved rather than two
    // counters, because the ORDER is the information -- it says what the
    // toolchain was doing.
    br::clear_blocked_feed();

    br::Event a{"ptrace", "ATTACH pid=1", false, 1};
    br::Event b{"kill", "SIGKILL pid=1", false, 1};
    br::record(a);
    br::record(b);
    br::record(a);

    const auto feed = br::blocked_feed();
    REQUIRE(feed.size() == 3);
    CHECK(feed[0].syscall == "ptrace");
    CHECK(feed[1].syscall == "kill");
    CHECK(feed[2].syscall == "ptrace");
}

TEST_CASE("broker feed: the feed is bounded") {
    // Unbounded growth would be a denial of service the supervisor inflicts on
    // its own host: a guest need only hammer DISTINCT denied calls in a loop.
    br::clear_blocked_feed();

    for (int i = 0; i < 500; ++i) {
        // Distinct details, so coalescing cannot hide the growth -- this is the
        // adversarial shape, not the friendly one.
        br::Event ev{"kill", "SIGKILL pid=" + std::to_string(1000 + i), false, 1};
        br::record(ev);
    }

    const auto feed = br::blocked_feed();
    CHECK(feed.size() <= 64);

    // And the NEWEST survived. Dropping the oldest is deliberate: a guest
    // trying to flush evidence of an early denial has to push 64 distinct
    // denials through, every one of which is itself recorded -- so the attempt
    // is louder than the thing it would hide.
    REQUIRE(!feed.empty());
    CHECK(feed.back().detail == "SIGKILL pid=1499");
}

TEST_CASE("broker feed: concurrent writers do not corrupt it") {
    // The feed is written from tool WORKER threads and read from the reducer
    // thread, which is the one genuinely cross-thread surface in the sandbox
    // layer. Under TSan this case is the one that would catch an unlocked
    // version; without it, a torn std::string would show up as garbage detail.
    br::clear_blocked_feed();

    std::vector<std::thread> writers;
    for (int t = 0; t < 4; ++t) {
        writers.emplace_back([t] {
            for (int i = 0; i < 200; ++i) {
                br::Event ev{"kill",
                             "SIGKILL pid=" + std::to_string(t * 1000 + i),
                             false, 1};
                br::record(ev);
            }
        });
    }
    // A reader racing them, because a snapshot taken mid-write is exactly the
    // shape that breaks if blocked_feed() handed back a reference.
    std::atomic<bool> stop{false};
    std::thread reader([&] {
        while (!stop.load(std::memory_order_relaxed)) {
            for (const auto& e : br::blocked_feed()) {
                // Touch the heap members so a torn string is dereferenced.
                CHECK(!e.syscall.empty());
                CHECK(!e.detail.empty());
            }
        }
    });

    for (auto& w : writers) w.join();
    stop.store(true, std::memory_order_relaxed);
    reader.join();

    CHECK(br::blocked_feed().size() <= 64);
}

