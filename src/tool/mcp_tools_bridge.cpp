// mcp_tools_bridge.cpp: see mcp_tools_bridge.hpp.
//
// What is left of the mcp-cpp bridge until 5c.2/5c.3: the file tools' path
// bounds (mcp-cpp's Bounds over jibe's workspace, read roots and sandbox
// grants), the gated write, and the per-run cleanup of tool state.

#include "jibe/tool/mcp_tools_bridge.hpp"
#include "jibe/tool/shell/tool.hpp"   // stop_jobs_of
#include "jibe/tool/file/seen.hpp"

#include "jibe/domain/sandbox_config.hpp"   // kAlwaysMaskedNames: files the read tools refuse
#include "jibe/tool/registry.hpp"
#include "jibe/tool/util/gated_files.hpp"   // every file-tool write is gated
#include "jibe/tool/util/fs_helpers.hpp"
#include "jibe/tool/util/sandbox.hpp"
#include "jibe/util/home_dir.hpp"

#include <mcp/tools/host.hpp>
#include <mcp/tools/toolset.hpp>
#include <mcp/tools/util/fs_helpers.hpp>
#include <maya/runtime.hpp>

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace jibe::tools {

namespace {

namespace mt = ::mcp::tools;

// ── Result → ExecResult decode ─────────────────────────────────────────
//   Map an mcp cap::Result back into jibe's ExecResult. On error wrap
//   the text in a ToolError; on success carry text + (decoded) FileChange.
//   mcp's FileChange has no hunks (host recomputes), so feed before/after
//   through diff::compute to rebuild the full FileChange the diff-review
//   UI consumes.

ToolError decode_tool_error(std::string text) {
    using K = ErrorKind;
    static constexpr std::array kinds = {
        std::pair{"invalid args", K::InvalidArgs},
        std::pair{"not found", K::NotFound},
        std::pair{"not a file", K::NotAFile},
        std::pair{"not a directory", K::NotADirectory},
        std::pair{"too large", K::TooLarge},
        std::pair{"binary", K::Binary},
        std::pair{"ambiguous", K::Ambiguous},
        std::pair{"no match", K::NoMatch},
        std::pair{"invalid regex", K::InvalidRegex},
        std::pair{"network", K::Network},
        std::pair{"spawn failed", K::Spawn},
        std::pair{"subprocess failed", K::Subprocess},
        std::pair{"io", K::Io},
        std::pair{"out of workspace", K::OutOfWorkspace},
        std::pair{"denied", K::Denied},
        std::pair{"unknown", K::Unknown},
    };
    for (const auto& [label, kind] : kinds) {
        const std::string prefix = "[" + std::string{label} + "] ";
        if (text.starts_with(prefix))
            return ToolError{kind, text.substr(prefix.size())};
    }
    return ToolError::unknown(std::move(text));
}

// The mcp-cpp tools' memory between calls (read cache, file snapshots,
// background processes, repo graphs), under one maya::guarded. The workspace
// root and read roots are jibe's (main sets one, the skills scanner adds
// the other); they are copied in on every access, so there is one source of
// truth and nothing to mirror.
//
// The tools hand us a function to run on the state. Its shape is the
// library's (a std::function<void(ToolState&)> that may capture anything),
// so it goes through guarded::with_foreign, the one jaal entry that runs a
// borrowed callback under a lock. Sound because mcp-cpp holds no locks and
// starts nothing (its concurrency allowlist is empty), and every with() body
// in it only reads and writes ToolState (process.cpp, repomap.cpp, fs.cpp,
// call_state.hpp); one that blocked would trip held_top() at the wait.
//
// Lock order: the state is a LEAF. StateAccess::with is mcp-cpp's virtual,
// called from inside a tool body with a signature it fixes, so it can't be
// handed a capability; it re-states one here, the single reviewed root for
// mcp-cpp's state callback (tests/lint/allowlist.txt). Sound because the
// callers are mcp-cpp tool code, which holds no lock of ours (every jibe
// lock body is a captureless function over its own value and can't reach a
// tool body), and stop_tool_sessions_*, which take an unlocked cap.
//
// Nothing in ToolState can block or lock when destroyed under this lock: a
// process entry is a shared_ptr<const Proc>, and the last reference to a
// Session only runs Session::stop() (an atomic and an eventfd write; see
// JaalSession in tool/util/exec.cpp). So erasing an entry inside with() is
// safe even when it drops the session.
using StateFn = std::function<void(mt::ToolState&)>;

// The sandbox's own path grants, for the native file tools (#152). "Also
// readable" and "Also writable" reached shell commands but not `read`,
// `grep` or `edit`, so a path the user had opened up was refused by the
// very tools the model is told to prefer. The masks come along so a grant
// of ~ never hands the file tools ~/.ssh: the same kAlwaysMasked list and
// user deny list the sandbox applies after every grant. Each entry is
// passed as written and canonicalised (a symlinked ~/.ssh), since the gate
// compares without touching the disk. Applies whether or not the sandbox
// is on: the lists are the user's statement of what jibe may reach.
namespace {
struct SandboxGrants {
    std::vector<std::filesystem::path> read, write, deny;
};

[[nodiscard]] SandboxGrants sandbox_grants_for(const sandbox_cfg::Config& cfg,
                                               const std::string& ws,
                                               const std::string& home) {
    namespace fs = std::filesystem;
    SandboxGrants g;
    auto canon = [](const std::string& p) {
        std::error_code ec;
        auto c = fs::weakly_canonical(fs::path{p}, ec);
        return ec || c.empty() ? fs::path{p}.lexically_normal() : c;
    };
    auto grant = [&](const std::vector<std::string>& in, std::vector<fs::path>& out) {
        for (const auto& raw : in) {
            const auto abs = sandbox_cfg::resolve_user_path(raw, ws, home);
            if (abs.empty()) continue;
            auto c = canon(abs);
            // A grant of `/` would turn the deny list into the only wall.
            if (c == c.root_path()) continue;
            if (std::find(out.begin(), out.end(), c) == out.end()) out.push_back(std::move(c));
        }
    };
    grant(cfg.read_paths, g.read);
    grant(cfg.write_paths, g.write);
    auto deny = [&](const std::string& abs) {
        if (abs.empty()) return;
        fs::path as_written = fs::path{abs}.lexically_normal();
        fs::path c = canon(abs);
        g.deny.push_back(as_written);
        if (c != as_written) g.deny.push_back(std::move(c));
    };
    if (!home.empty())
        for (const char* m : sandbox_cfg::kAlwaysMasked) deny(home + m);
    for (const auto& raw : cfg.deny_paths) deny(sandbox_cfg::resolve_user_path(raw, ws, home));
    return g;
}

// Memoised on what it is computed from: GuardedToolState::with runs on every
// state access, several per tool call, and the config is sealed at startup.
// Plain strings throughout, so the memo is a sendable value.
[[nodiscard]] SandboxGrants sandbox_grants(const std::string& ws) {
    struct Memo {
        std::vector<std::string> read_in, write_in, deny_in;
        std::string ws;
        bool filled = false;
        std::vector<std::string> read, write, deny;
    };
    static maya::snapshot<Memo> memo;
    const auto cfg = util::sandbox::config_snapshot();
    auto paths = [](const std::vector<std::string>& v) {
        return std::vector<std::filesystem::path>(v.begin(), v.end());
    };
    if (const auto m = memo.load(); m->filled && m->ws == ws && m->read_in == cfg->read_paths
        && m->write_in == cfg->write_paths && m->deny_in == cfg->deny_paths)
        return SandboxGrants{paths(m->read), paths(m->write), paths(m->deny)};
    const std::string home = ::jibe::util::home_dir_or_empty().string();
    auto g = sandbox_grants_for(*cfg, ws, home);
    auto strings = [](const std::vector<std::filesystem::path>& v) {
        std::vector<std::string> out;
        for (const auto& p : v) out.push_back(p.string());
        return out;
    };
    memo.store(Memo{cfg->read_paths, cfg->write_paths, cfg->deny_paths, ws, true,
                    strings(g.read), strings(g.write), strings(g.deny)});
    return g;
}
}  // namespace

class GuardedToolState final : public mt::StateAccess {
  public:
    explicit GuardedToolState(std::filesystem::path home) {
        maya::thread_root([&](const maya::unlocked& cap) {
            st_.with(cap, [](mt::ToolState& s, std::filesystem::path h) {
                s.home = std::move(h);
                // jibe's own way to widen the boundary, for the refusal text.
                s.widen_hint = "Restart jibe in a parent directory or pass "
                               "--workspace <dir> to widen the scope.";
                // The native read tools refuse what the sandbox masks for
                // commands (.env, keys, tokens), like zed's private_files.
                for (const char* n : sandbox_cfg::kAlwaysMaskedNames)
                    s.private_names.emplace_back(n);
            }, std::move(home));
        });
    }
    void with(const StateFn& f) override {
        auto ws    = util::workspace_root();
        auto roots = util::read_roots_now();
        auto grants = sandbox_grants(ws.string());
        for (auto& r : grants.read)
            if (std::find(roots.begin(), roots.end(), r) == roots.end()) roots.push_back(std::move(r));
        // One hold: the scope fields and the body see each other atomically.
        auto body = [&](mt::ToolState& s) {
            s.workspace_root = std::move(ws);
            s.read_roots     = std::move(roots);
            s.write_roots    = std::move(grants.write);
            s.deny_roots     = std::move(grants.deny);
            f(s);
        };
        maya::thread_root([&](const maya::unlocked& cap) { st_.with_foreign(cap, body); });
    }
  private:
    maya::guarded<mt::ToolState> st_;
};

// The file tools' host state (bounds, private names, sandbox grants) and gated
// file IO, made on first use and kept for the process (until 5c.2 ports Bounds).
struct HostKeepAlive {
    std::shared_ptr<mt::StateAccess> state;
    std::shared_ptr<mt::FileSystem>  files;
};
HostKeepAlive& keep_alive() {
    static HostKeepAlive k{std::make_shared<GuardedToolState>(::jibe::util::home_dir_or_empty()),
                           std::make_shared<util::GatedFiles>()};
    return k;
}

// mcp-cpp's own bounds(call) (src/tools/call_state.hpp), over the same state.
std::expected<mt::util::Bounds, ToolError> bounds_of(const CallContext& ctx) {
    auto& ka = keep_alive();
    if (!ka.state || !ka.files) return std::unexpected(ToolError::io("the file tools are not set up yet"));
    mt::util::Bounds b;
    ka.state->with([&](mt::ToolState& s) {
        b.workspace = s.workspace_root;
        b.read_roots = s.read_roots;
        b.home = s.home;
        b.widen_hint = s.widen_hint;
        b.private_names = s.private_names;
        b.extra_roots = s.write_roots;
        b.deny_roots = s.deny_roots;
    });
    if (!ctx.workspace.empty()) b.workspace = ctx.workspace;
    auto out = mt::util::bounds_from(*ka.files, b.workspace, std::move(b.read_roots), std::move(b.home));
    out.widen_hint = std::move(b.widen_hint);
    out.private_names = std::move(b.private_names);
    out.extra_roots = std::move(b.extra_roots);
    out.deny_roots = std::move(b.deny_roots);
    for (const auto& r : ctx.extra_roots)
        if (!r.empty()) out.extra_roots.push_back(mt::util::canonical_root(*ka.files, r));
    if (!ctx.project.empty()) out.project = mt::util::canonical_root(*ka.files, ctx.project);
    return out;
}

}  // namespace

std::expected<ToolPath, ToolError> tool_path(std::string_view raw, const CallContext& ctx, PathUse use,
                                             std::string_view tool) {
    auto b = bounds_of(ctx);
    if (!b) return std::unexpected(std::move(b.error()));
    auto tidy = mt::util::tidy_model_path(*keep_alive().files, *b, std::string{raw});
    auto wp = use == PathUse::Read ? mt::util::make_readable_path_checked(tidy.path, tool, *b)
                                   : mt::util::make_workspace_path_checked(tidy.path, tool, *b);
    if (!wp) return std::unexpected(decode_tool_error(wp.error().render()));
    return ToolPath{wp->path(), static_cast<std::size_t>(std::max(0, tidy.line_from)),
                    static_cast<std::size_t>(std::max(0, tidy.line_to))};
}

std::string write_file_gated(const std::filesystem::path& p, std::string_view bytes) {
    auto& files = keep_alive().files;
    if (!files) return "the file tools are not set up yet";
    return files->write_atomic(p, bytes);
}

// The cap is the caller's proof it holds no lock: GuardedToolState::with
// roots its own, and the state is a leaf.
void stop_tool_sessions_of_run(const maya::unlocked& cap, std::string conversation,
                               std::string reader) {
    shell::stop_jobs_of(cap, conversation, reader);
    file::forget_seen_of_run(cap, conversation, reader);
    if (!keep_alive().state) return;
    mt::stop_sessions(*keep_alive().state, [&](const mt::state::Owner& o) {
        return o.conversation == conversation && o.reader == reader;
    });
}

void stop_tool_sessions_of_conversation(const maya::unlocked& cap, std::string conversation) {
    file::forget_seen_of_conversation(cap, conversation);
    if (!keep_alive().state) return;
    mt::stop_sessions(*keep_alive().state, [&](const mt::state::Owner& o) {
        return o.conversation == conversation;
    });
}

} // namespace jibe::tools
