// SPDX-License-Identifier: MIT
// jibe's Exec as mcp-cpp's: see the header.

#include "jibe/tool/mcp_exec.hpp"

#include "jibe/tool/host_call.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <filesystem>
#include <format>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace jibe::tools {
namespace {

namespace mt = ::mcp::tools;

// ── the outcome equivalence, by witnesses ───────────────────────────────────

// mt's arms have no ==; compare them through their fields.
constexpr bool same(const mt::ExecOutcome& a, const mt::ExecOutcome& b) {
    if (a.index() != b.index()) return false;
    if (const auto* x = std::get_if<mt::Exited>(&a)) return x->code == std::get_if<mt::Exited>(&b)->code;
    if (const auto* x = std::get_if<mt::Signalled>(&a))
        return x->signal == std::get_if<mt::Signalled>(&b)->signal;
    if (const auto* x = std::get_if<mt::StartFailed>(&a))
        return x->reason == std::get_if<mt::StartFailed>(&b)->reason;
    if (const auto* x = std::get_if<mt::TimedOut>(&a))
        return x->which == std::get_if<mt::TimedOut>(&b)->which;
    return true;   // Cancelled, StoppedEarly: one value each
}

constexpr bool round_trips_jibe() {
    using namespace equiv;
    const util::ExecOutcome xs[] = {
        util::Exited{0}, util::Exited{1}, util::Exited{-1}, util::Exited{INT_MIN}, util::Exited{INT_MAX},
        util::Signalled{0}, util::Signalled{9}, util::Signalled{-1}, util::Signalled{INT_MIN}, util::Signalled{INT_MAX},
        util::NotStarted{""}, util::NotStarted{"no reactor"},
        util::TimedOut{util::TimedOut::Clock::idle}, util::TimedOut{util::TimedOut::Clock::wall},
        util::Cancelled{}, util::StoppedEarly{},
    };
    for (const auto& x : xs)
        if (mcp_exec_outcome_to_exec_outcome(exec_outcome_to_mcp_exec_outcome(x)) != x) return false;
    return true;
}

constexpr bool round_trips_mcp() {
    using namespace equiv;
    const mt::ExecOutcome ys[] = {
        mt::Exited{0}, mt::Exited{1}, mt::Exited{-1}, mt::Exited{INT_MIN}, mt::Exited{INT_MAX},
        mt::Signalled{0}, mt::Signalled{9}, mt::Signalled{-1}, mt::Signalled{INT_MIN}, mt::Signalled{INT_MAX},
        mt::StartFailed{""}, mt::StartFailed{"no reactor"},
        mt::TimedOut{mt::TimedOut::budget::idle}, mt::TimedOut{mt::TimedOut::budget::wall},
        mt::Cancelled{}, mt::StoppedEarly{},
    };
    for (const auto& y : ys)
        if (!same(exec_outcome_to_mcp_exec_outcome(mcp_exec_outcome_to_exec_outcome(y)), y)) return false;
    return true;
}

// evidence: witnesses (every arm; ints at 0, 1, -1, min, max)
static_assert(round_trips_jibe());
// evidence: witnesses (every arm; ints at 0, 1, -1, min, max)
static_assert(round_trips_mcp());

// ── the adapter ─────────────────────────────────────────────────────────────

util::CallScope scope_of(const mt::Call& call) {
    util::CallScope s;
    s.progress = call.progress;
    s.stop     = call.stop;
    for (const auto& r : call.scope_extra_roots) s.extra_roots.push_back(r.string());
    s.trusted = host_call(call.host).trusted;
    return s;
}

// keep_full_log as mcp-cpp's process tools expect it: a 0600 file in
// $TMPDIR/jibe-proc-<uid>/ (0700, owner-checked), at most 32 kept and none
// older than a day, pruned whenever one opens. Empty when the directory
// can't be trusted.
std::filesystem::path legacy_log_path() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto base = fs::temp_directory_path(ec);
    if (ec || base.empty()) return {};
    const auto dir = base / std::format("jibe-proc-{}", ::getuid());
    ::mkdir(dir.c_str(), 0700);
    struct stat st{};
    // Refuse a directory someone else planted (or a symlink to one).
    if (::lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid()) return {};
    ::chmod(dir.c_str(), 0700);

    std::vector<std::pair<fs::file_time_type, fs::path>> logs;
    const auto now = fs::file_time_type::clock::now();
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        if (it->path().extension() != ".log") continue;
        const auto t = fs::last_write_time(it->path(), ec);
        if (ec) { ec.clear(); continue; }
        if (now - t > std::chrono::hours{24}) fs::remove(it->path(), ec);
        else logs.emplace_back(t, it->path());
    }
    std::ranges::sort(logs, [](const auto& a, const auto& b) { return a.first > b.first; });
    for (std::size_t i = 31; i < logs.size(); ++i) fs::remove(logs[i].second, ec);

    // Unique without shared state: pid + a clock tick, and the next suffix
    // when that name exists. The session's O_EXCL open settles a race.
    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    for (int attempt = 0; attempt < 8; ++attempt) {
        auto p = dir / std::format("{}-{:x}-{}.log", ::getpid(), tick, attempt);
        if (!fs::exists(p, ec)) return p;
    }
    return {};
}

util::ExecRequest request_of(const mt::ExecRequest& r) {
    util::ExecRequest q;
    q.program          = r.program.exe;
    q.args             = r.program.args;
    q.cwd              = r.cwd.value_or(std::string{});
    q.env              = r.env;
    q.idle             = r.budgets.idle;
    q.wall             = r.budgets.wall;
    q.max_output_bytes = r.max_output_bytes;
    q.stop_when        = r.stop_when;
    if (r.keep_full_log) q.log = legacy_log_path();
    return q;
}

class McpSession final : public mt::Session {
  public:
    explicit McpSession(std::shared_ptr<util::Session> s) : s_(std::move(s)) {}

    [[nodiscard]] Read read(std::chrono::milliseconds wait, std::size_t max) override {
        auto r = s_->read(wait, max);
        Read out;
        out.output  = std::move(r.output);
        out.dropped = r.dropped;
        out.running = r.running;
        out.eof     = r.eof;
        if (r.outcome) out.outcome = equiv::exec_outcome_to_mcp_exec_outcome(*r.outcome);
        out.uptime  = r.uptime;
        return out;
    }
    [[nodiscard]] bool running() override { return s_->running(); }
    void stop() noexcept override { s_->stop(); }
    [[nodiscard]] std::string log_path() const override { return s_->log().string(); }

  private:
    std::shared_ptr<util::Session> s_;
};

class McpExec final : public mt::Exec {
  public:
    explicit McpExec(std::shared_ptr<util::Exec> e) : e_(std::move(e)) {}

    [[nodiscard]] mt::ExecResult run(const mt::Call& call, const mt::ExecRequest& req) override {
        auto r = e_->run(scope_of(call), request_of(req));
        mt::ExecResult out;
        out.output    = std::move(r.output);
        out.outcome   = equiv::exec_outcome_to_mcp_exec_outcome(r.outcome);
        out.truncated = r.truncated;
        out.elapsed   = r.elapsed;
        return out;
    }

    [[nodiscard]] std::expected<std::shared_ptr<mt::Session>, std::string>
    start(const mt::Call& call, const mt::ExecRequest& req) override {
        return e_->start(scope_of(call), request_of(req))
            .transform([](std::shared_ptr<util::Session> s) -> std::shared_ptr<mt::Session> {
                return std::make_shared<McpSession>(std::move(s));
            });
    }

    // A process group is not a tree: a descendant that calls setsid() leaves it.
    [[nodiscard]] bool stops_whole_tree() const noexcept override { return false; }

  private:
    std::shared_ptr<util::Exec> e_;
};

}  // namespace

std::shared_ptr<mt::Exec> make_mcp_exec(std::shared_ptr<util::Exec> exec) {
    return std::make_shared<McpExec>(std::move(exec));
}

mt::Splitter make_mcp_splitter() {
    return mt::Splitter{util::scope_fan_out, util::fan_out_width()};
}

}  // namespace jibe::tools
