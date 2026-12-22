// SPDX-License-Identifier: MIT
// The shell tool: see the header.

#include "jibe/tool/shell/tool.hpp"

#include "jibe/runtime/app/update/stream_args.hpp"   // canonify_tool_args
#include "jibe/tool/block_lookup.hpp"
#include "jibe/tool/blocks/shell.hpp"
#include "jibe/tool/shell/args.hpp"
#include "jibe/tool/shell/guard.hpp"
#include "jibe/tool/shell/result.hpp"
#include "jibe/tool/spec.hpp"
#include "jibe/tool/util/exec.hpp"
#include "jibe/tool/util/fs_helpers.hpp"
#include "jibe/tool/util/handoff_gate.hpp"
#include "jibe/tool/util/sandbox.hpp"
#include "jibe/tool/util/utf8.hpp"
#include "jibe/util/user_root.hpp"
#include "jibe/util/held_dir.hpp"
#include "jibe/util/instance.hpp"

#include <maya/runtime.hpp>

#include <charconv>
#include <csignal>
#include <fcntl.h>
#include <fstream>
#include <limits>
#include <optional>

namespace jibe::tools::shell {
namespace {

namespace fs = std::filesystem;
namespace blk = blocks::shell;
using clock = std::chrono::steady_clock;
using json = nlohmann::json;

consteval std::string_view arg_text(std::string_view key) {
    return blocks::text_of(blk::kArgs, key).text;
}

// ── the job table ───────────────────────────────────────────────────────────

struct Owner {
    std::string conversation;
    std::string reader;   // a subagent run; empty for the main conversation
    friend bool operator==(const Owner&, const Owner&) = default;
};

struct Job {
    Owner owner;
    int id = 0;
    std::string command;
    fs::path log;
    std::shared_ptr<util::Session> session;
};

}  // namespace
}  // namespace jibe::tools::shell
// Sendable: a table body only moves the session handle, never calls it, so
// no second lock is reached from inside one (the session locks on its own).
MAYA_SENDABLE(jibe::tools::shell::Owner);
MAYA_SENDABLE(jibe::tools::shell::Job);
namespace jibe::tools::shell {
namespace {

struct Table {
    std::vector<Job> jobs;
    std::vector<std::pair<Owner, int>> last_id;
    unsigned long long files = 0;   // output files made by this process
};

maya::guarded<Table>& table() {
    static maya::guarded<Table> t;
    return t;
}

// The next job number for `owner`, 1 up.
int next_id(Table& t, const Owner& owner) {
    for (auto& [o, n] : t.last_id)
        if (o == owner) return ++n;
    t.last_id.emplace_back(owner, 1);
    return 1;
}

std::vector<Job> jobs_of(const maya::unlocked& cap, const Owner& owner) {
    return table().with(cap, [](const Table& t, const Owner& o) {
        std::vector<Job> out;
        for (const auto& j : t.jobs)
            if (j.owner == o) out.push_back(j);
        return out;
    }, owner);
}

std::string list_jobs(const std::vector<Job>& jobs) {
    if (jobs.empty()) return "no jobs";
    std::string out;
    for (const auto& j : jobs) {
        std::string cmd = j.command.substr(0, j.command.find('\n'));
        if (cmd.size() > 60) cmd = cmd.substr(0, util::safe_utf8_cut(cmd, 57)) + "...";
        out += "job " + std::to_string(j.id) + ": " + cmd
             + (j.session->running() ? " (running)" : " (ended)") + "\n";
    }
    out.pop_back();
    return out;
}

// ── output files ────────────────────────────────────────────────────────────

// The output directory, made readable to the read tools once; the dirs of
// jibe processes that are gone are removed. Not from inside a session: other
// jibe's pids are invisible there, so the session's launcher sweeps instead.
const fs::path& output_dir() {
    static const fs::path dir = [] {
        fs::path d = ::jibe::util::shell_output_dir();
        if (d.empty()) return d;
        if (!::jibe::util::in_session()) {
            static const auto held = ::jibe::util::hold_dir(AT_FDCWD, d.c_str());
            if (const auto all = ::jibe::util::open_private_dir(::jibe::util::user_cache_dir(), "shell"))
                ::jibe::util::sweep_held_dirs(*all, [](std::string_view name) {
                    int pid = 0;
                    const auto [end, err] = std::from_chars(name.data(), name.data() + name.size(), pid);
                    return err == std::errc{} && end == name.data() + name.size() && pid > 0
                        && ::kill(pid, 0) != 0 && errno == ESRCH;
                });
        }
        util::allow_read_root(IoAccess::grant(), d);
        return d;
    }();
    return dir;
}

// The first `n` bytes of `p`: the output, without the trailer a session
// appends after it.
std::string read_prefix(const fs::path& p, std::size_t n) {
    std::ifstream in{p, std::ios::binary};
    std::string s(n, '\0');
    in.read(s.data(), static_cast<std::streamsize>(n));
    s.resize(static_cast<std::size_t>(std::max<std::streamsize>(0, in.gcount())));
    return s;
}

std::string read_all(const fs::path& p) {
    std::error_code ec;
    const auto n = fs::file_size(p, ec);
    return ec ? std::string{} : read_prefix(p, static_cast<std::size_t>(n));
}

std::string clean(std::string raw) {
    return util::strip_terminal_controls(util::to_valid_utf8(std::move(raw)));
}

std::string with_status(std::string text, const std::string& status) {
    if (status.empty()) return text;
    if (!text.empty() && text.back() != '\n') text += '\n';
    return text + status;
}

// Read until the session has ended and its pipe closed, or `rounds` waits.
std::optional<util::Session::Read> drain(util::Session& s, std::size_t& total, int rounds) {
    for (int i = 0; i < rounds; ++i) {
        auto r = s.read(std::chrono::milliseconds{200}, std::numeric_limits<std::size_t>::max());
        total += r.output.size() + r.dropped;
        if (r.outcome && r.eof) return r;
    }
    return std::nullopt;
}

// ── stop ────────────────────────────────────────────────────────────────────

ExecResult stop_job(const maya::unlocked& cap, const Owner& owner, int id, std::size_t cap_bytes) {
    auto job = table().with(cap, [](Table& t, const Owner& o, int n) -> std::optional<Job> {
        for (auto it = t.jobs.begin(); it != t.jobs.end(); ++it)
            if (it->owner == o && it->id == n) {
                Job j = std::move(*it);
                t.jobs.erase(it);
                return j;
            }
        return std::nullopt;
    }, owner, id);
    if (!job)
        return std::unexpected(ToolError::invalid_args(
            "no job " + std::to_string(id) + "; " + list_jobs(jobs_of(cap, owner))));
    job->session->stop();
    std::size_t total = 0;
    (void)drain(*job->session, total, 50);
    // The log ends with the status line the session appended.
    ToolOutput o;
    o.text = cut(clean(read_all(job->log)), cap_bytes, job->log.string());
    return o;
}

// ── run ─────────────────────────────────────────────────────────────────────

util::Exec& exec() {
    static const std::shared_ptr<util::Exec> e = util::make_exec();
    return *e;
}

ExecResult run(const maya::unlocked& cap, const Run& a, const CallContext& ctx) {
    const fs::path project = ctx.project.empty() ? util::project_root() : fs::path{ctx.project};
    fs::path cwd = project;
    if (!a.cd.empty()) {
        const fs::path d{a.cd};
        cwd = d.is_absolute() ? d : project / d;
        std::error_code ec;
        if (!fs::is_directory(cwd, ec))
            return std::unexpected(ToolError::not_a_directory("`cd`: no directory " + cwd.string()));
    }
    if (auto why = refusal(a.command)) return std::unexpected(ToolError::denied(std::move(*why)));
    if (auto v = util::handoff::check_git_command(a.command, kName); !v.allowed)
        return std::unexpected(ToolError::denied(std::move(v.reason)));

    const Owner owner{ctx.conversation, ctx.reader};
    if (a.background) {
        std::size_t running = 0;
        const auto mine = jobs_of(cap, owner);
        for (const auto& j : mine) running += j.session->running() ? 1 : 0;
        if (running >= kMaxRunningJobs)
            return std::unexpected(ToolError::denied(
                std::to_string(running) + " jobs are running already:\n" + list_jobs(mine)));
    }

    const fs::path& dir = output_dir();
    if (dir.empty()) return std::unexpected(ToolError::io("no directory for command output"));
    const auto n = table().with(cap, [](Table& t) { return ++t.files; });
    const fs::path log = dir / (std::to_string(n) + ".log");

    const auto ws = ctx.workspace.empty() ? util::workspace_root().string() : ctx.workspace;
    const auto before = util::handoff::snapshot_trusted(ws);

    util::ExecRequest req;
    req.program = "/bin/sh";
    req.args = {"-c", a.command};
    req.cwd = cwd.string();
    for (const auto& [k, v] : kEnv) req.env.emplace_back(std::string{k}, std::string{v});
    req.max_output_bytes = 1u << 20;
    req.log = log;
    req.leftover_grace = std::chrono::seconds{1};
    req.log_trailer = [command = a.command](const util::ExecOutcome& o, std::chrono::milliseconds elapsed,
                                            bool leftovers) {
        auto s = status_line({.command = command, .outcome = o, .elapsed = elapsed,
                              .children_stopped = leftovers});
        return "\n" + (s.empty() ? std::string{"[exit 0]"} : s) + "\n";
    };

    const auto merged = ctx.merged_stop();
    util::CallScope scope;
    scope.stop = merged->get_token();
    scope.extra_roots = ctx.extra_roots;
    scope.trusted = before.empty() ? nullptr : &before;

    const auto t0 = clock::now();
    auto started = exec().start(scope, req);
    if (!started) return std::unexpected(ToolError::spawn("did not start: " + started.error()));
    std::shared_ptr<util::Session> session = std::move(*started);

    // Wait for the end, the timeout or a cancel; stream the tail meanwhile.
    const auto deadline = t0 + (a.background ? std::chrono::seconds{0} : a.timeout);
    std::size_t total = 0;
    std::string tail;
    std::optional<util::ExecOutcome> outcome;
    bool leftovers = false;
    while (!outcome) {
        if (ctx.cancelled()) {
            session->stop();
            (void)drain(*session, total, 50);
            outcome = util::Cancelled{};
            break;
        }
        if (clock::now() >= deadline) break;
        auto r = session->read(std::chrono::milliseconds{100}, std::numeric_limits<std::size_t>::max());
        total += r.output.size() + r.dropped;
        if (!r.output.empty() && ctx.progress) {
            tail += r.output;
            if (tail.size() > 2 * util::kProgressKeep) tail.erase(0, tail.size() - util::kProgressKeep);
            ctx.emit(clean(std::string{util::progress_tail(tail)}));
        }
        if (r.outcome && r.eof) {
            outcome = r.outcome;
            leftovers = r.leftovers_killed;
        }
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - t0);

    const std::string out = clean(read_prefix(log, total));
    const std::size_t cap_bytes = inline_cap(ctx.context_window);
    ToolOutput o;
    std::string status;
    if (outcome) {
        status = status_line({.command = a.command, .outcome = outcome, .elapsed = elapsed,
                              .no_output = out.empty(), .children_stopped = leftovers});
        if (out.size() <= cap_bytes) {
            std::error_code ec;
            fs::remove(log, ec);
        }
    } else {
        const int id = table().with(cap, [](Table& t, Job j) {
            j.id = next_id(t, j.owner);
            t.jobs.push_back(j);
            return j.id;
        }, Job{owner, 0, a.command, log, session});
        status = status_line({.command = a.command, .job = id, .log = log.string()});
    }
    o.text = with_status(cut(out, cap_bytes, log.string()), status);

    if (!before.empty())
        (void)util::handoff::review_trusted(before, a.command, o.git_undoable);
    // A failure the sandbox may have caused is recorded and said so.
    const auto* exited = outcome ? std::get_if<util::Exited>(&*outcome) : nullptr;
    if (exited && exited->code != 0 && util::sandbox::is_active()
        && util::sandbox::looks_like_denial(out)) {
        util::sandbox::record_denials(out, cwd.string());
        o.text += util::sandbox::denial_note();
    }
    return o;
}

}  // namespace

const ToolDef& def() {
    static const ToolDef d = [] {
        ToolDef t;
        t.name.value = std::string{kName};
        t.description = std::string{blk::kDescription};
        t.input_schema = {
            {"type", "object"},
            {"properties", {
                {"command", {{"type", "string"}, {"description", arg_text("command")}}},
                {"description", {{"type", "string"}, {"description", arg_text("description")}}},
                {"timeout", {{"type", "number"}, {"description", arg_text("timeout")}}},
                {"background", {{"type", "boolean"}, {"description", arg_text("background")}}},
                {"stop", {{"type", "integer"}, {"description", arg_text("stop")}}},
            }},
        };
        if (const auto* sp = spec::lookup(kName)) {
            t.effects               = sp->effects;
            t.scheduling_effects    = sp->effects;
            t.eager_input_streaming = sp->eager_input_streaming;
        }
        // Above the largest inline cut plus its notes, so the dispatcher never cuts again.
        t.max_output_chars = static_cast<int>(inline_cap(0)) + 4'000;
        t.output_truncation = OutputTruncation::HeadTail;
        t.timeout = std::chrono::milliseconds{0};   // the tool keeps its own clock
        t.execute = [](const maya::unlocked& cap, const json& args_in, const CallContext& ctx) -> ExecResult {
            json args = args_in;
            (void)::jibe::app::detail::canonify_tool_args(kName, args);
            auto a = parse(args);
            if (!a) return std::unexpected(ToolError::invalid_args(std::move(a.error())));
            return std::visit(detail::Arms{
                [&](const Stop& s) {
                    return stop_job(cap, Owner{ctx.conversation, ctx.reader}, s.job,
                                    inline_cap(ctx.context_window));
                },
                [&](const Run& r) { return run(cap, r, ctx); },
            }, *a);
        };
        return t;
    }();
    return d;
}

void stop_jobs_of(const maya::unlocked& cap, std::string_view conversation, std::string_view reader) {
    // Out of the table under the lock; stopped outside it.
    auto gone = table().with(cap, [](Table& t, std::string c, std::string r) {
        std::vector<Job> out;
        std::erase_if(t.jobs, [&](Job& j) {
            if (j.owner.conversation != c || j.owner.reader != r) return false;
            out.push_back(std::move(j));
            return true;
        });
        return out;
    }, std::string{conversation}, std::string{reader});
    for (auto& j : gone) j.session->stop();
}

}  // namespace jibe::tools::shell
