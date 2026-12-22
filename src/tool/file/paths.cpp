// SPDX-License-Identifier: MIT
// The file tools' reach: see the header.

#include "jibe/tool/file/paths.hpp"

#include "jibe/domain/sandbox_config.hpp"
#include "jibe/tool/memory.hpp"
#include "jibe/tool/util/fs_helpers.hpp"
#include "jibe/tool/util/handoff_gate.hpp"
#include "jibe/tool/util/sandbox.hpp"
#include "jibe/tool/util/held_secrets.hpp"
#include "jibe/util/home_dir.hpp"
#include "jibe/util/instance.hpp"
#include "jibe/util/user_root.hpp"

#include <maya/runtime.hpp>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>

namespace jibe::tools::file {

bool at_or_under(const fs::path& child, const fs::path& parent) {
    if (parent.empty()) return false;
    auto p = parent.begin();
    for (auto c = child.begin(); p != parent.end(); ++p, ++c)
        if (c == child.end() || *c != *p) return false;
    return true;
}

fs::path absolute_in(std::string_view path, const Bounds& b) {
    std::string expanded;
    if (!b.home.empty() && !path.empty() && path.front() == '~' && (path.size() == 1 || path[1] == '/')) {
        expanded = b.home.string();
        expanded.append(path.substr(1));
        path = expanded;
    }
    fs::path p{path};
    if (!p.is_absolute()) p = b.project / p;
    return p.lexically_normal();
}

namespace {

// Symlinks resolved; a target that does not exist yet keeps its name under its
// canonical parent. nullopt when not even the parent resolves: callers refuse.
std::optional<fs::path> canonical_of(const fs::path& p) {
    std::error_code ec;
    auto c = fs::weakly_canonical(p, ec);
    if (!ec && !c.empty()) return c;
    const auto parent = fs::weakly_canonical(p.parent_path(), ec);
    if (ec || parent.empty()) return std::nullopt;
    return parent / p.filename();
}

// The mount `p` is on, or the one it would be created on. nullopt when nobody can say.
std::optional<std::uint64_t> mount_of(fs::path p) {
    struct statx sx{};
    while (::statx(AT_FDCWD, p.c_str(), AT_SYMLINK_NOFOLLOW, STATX_MNT_ID, &sx) != 0) {
        if (errno != ENOENT || !p.has_relative_path()) return std::nullopt;
        p = p.parent_path();
    }
    return sx.stx_mask & STATX_MNT_ID ? std::optional<std::uint64_t>{sx.stx_mnt_id} : std::nullopt;
}

// In the session's /tmp, and not in something of the host's bound back into it (jibe's own
// home, when that is under the host's /tmp).
bool in_session_tmp(const fs::path& c, const fs::path& tmp) {
    if (!at_or_under(c, tmp)) return false;
    const auto own = mount_of(tmp);
    return own && mount_of(c) == own;
}

bool under_any(const fs::path& c, const std::vector<fs::path>& roots) {
    return std::ranges::any_of(roots, [&](const fs::path& r) { return at_or_under(c, r); });
}

std::string widen_hint() {
    return "Restart jibe in a parent directory or pass --workspace <dir> to widen the scope.";
}

// `canon`: where `p` leads, when that is known.
ToolError outside(std::string_view tool, const fs::path& p, const std::optional<fs::path>& canon, const Bounds& b,
                  PathUse use) {
    const bool leads_away = canon && *canon != p.lexically_normal();
    std::string msg = std::string{tool} + " refused: '" + p.string()
                    + (leads_away ? "' leads to '" + canon->string() + "', which" : "'") + " is outside the workspace '"
                    + b.workspace.string() + "'";
    std::vector<fs::path> also = b.write_roots;
    if (use == PathUse::Read) also.insert(also.begin(), b.read_roots.begin(), b.read_roots.end());
    if (!b.tmp.empty()) also.push_back(b.tmp);
    if (also.empty()) return ToolError::out_of_workspace(msg + ". " + widen_hint());
    msg += use == PathUse::Read ? " and every readable directory. Also readable:"
                                : " and every writable directory. Also writable:";
    for (const auto& r : also) msg += " " + r.string() + ";";
    msg.back() = '.';
    return ToolError::out_of_workspace(msg + " Use one of these directories exactly. " + widen_hint());
}

} // namespace

std::expected<ToolPath, ToolError> resolve(std::string_view raw, const Bounds& b, PathUse use,
                                           std::string_view tool) {
    const std::string_view s = unquote(raw);
    if (s.empty()) return std::unexpected(ToolError::invalid_args("path is empty"));
    ToolPath out{absolute_in(s, b)};
    std::error_code ec;
    if (!fs::exists(out.path, ec))
        if (const auto suffix = line_suffix(s, [&](std::string_view base) {
                std::error_code e;
                return fs::exists(absolute_in(base, b), e);
            }))
            out = ToolPath{absolute_in(suffix->base, b), suffix->from, suffix->to};

    const auto canon = canonical_of(out.path);
    const auto private_name = [](const fs::path& p) { return sandbox_cfg::is_masked_name(p.filename().string()); };
    // A write may create a private file (an .env template), but not replace one:
    // its refusal of an unseen file quotes the file's first lines.
    const bool shows_content = use != PathUse::Write || fs::exists(out.path, ec);
    // What .env links to is masked for commands under its own name: the same list decides here.
    const auto masked = [&] {
        const auto list = sandbox_cfg::mask_paths(*util::sandbox::config_snapshot(), b.workspace.string(), b.home.string());
        return canon && std::ranges::contains(list, canon->string());
    };
    if (shows_content && (private_name(out.path) || (canon && private_name(*canon))
                          || util::is_held_secret(out.path) || masked()))
        return std::unexpected(ToolError::denied(
            std::string{tool} + " refused: '" + std::string{s}
            + "' is on the private files list (secrets such as .env, keys and certificates). "
              "Ask the user for the value you need instead."));

    if (!canon) return std::unexpected(outside(tool, out.path, canon, b, use));
    const bool opened = use == PathUse::Read && std::ranges::contains(b.read_roots, *canon);
    if (under_any(*canon, b.deny_roots) || (under_any(*canon, b.threads) && !opened))
        return std::unexpected(ToolError::denied(
            std::string{tool} + " refused: '" + out.path.string()
            + "' is masked (credentials and paths the sandbox hides from commands). "
              "Ask the user for the value you need instead."));
    if (at_or_under(*canon, b.workspace)) return out;
    if (under_any(*canon, b.write_roots) || under_any(*canon, b.memory) || in_session_tmp(*canon, b.tmp)
        || (use == PathUse::Read && under_any(*canon, b.read_roots)))
        return out;
    return std::unexpected(outside(tool, out.path, canon, b, use));
}

namespace {

// The sandbox's read, write and deny paths as file-tool roots, resolved against
// the workspace and home. A root of `/` is dropped: it would grant everything.
struct Grants {
    std::vector<fs::path> read, write, deny;
};

Grants grants_for(const sandbox_cfg::Config& cfg, const std::string& ws, const std::string& home) {
    Grants g;
    const auto canon = [](const std::string& p) {
        std::error_code ec;
        auto c = fs::weakly_canonical(fs::path{p}, ec);
        return ec || c.empty() ? fs::path{p}.lexically_normal() : c;
    };
    const auto grant = [&](const std::vector<std::string>& in, std::vector<fs::path>& out) {
        for (const auto& raw : in) {
            const auto abs = sandbox_cfg::resolve_user_path(raw, ws, home);
            if (abs.empty()) continue;
            auto c = canon(abs);
            if (c == c.root_path()) continue;
            if (std::ranges::find(out, c) == out.end()) out.push_back(std::move(c));
        }
    };
    grant(cfg.read_paths, g.read);
    grant(cfg.write_paths, g.write);
    // A deny entry as written and canonical: a symlinked ~/.ssh is caught either way.
    const auto deny = [&](const std::string& abs) {
        if (abs.empty()) return;
        fs::path as_written = fs::path{abs}.lexically_normal();
        fs::path c = canon(abs);
        g.deny.push_back(as_written);
        if (c != as_written) g.deny.push_back(std::move(c));
    };
    if (!home.empty())
        for (const char* m : sandbox_cfg::kAlwaysMasked) deny(home + m);
    for (const auto& s : ::jibe::util::hidden_stores().secrets) deny(s.string());
    for (const auto& raw : cfg.deny_paths) deny(sandbox_cfg::resolve_user_path(raw, ws, home));
    return g;
}

// grants_for canonicalises every path: memoised on its inputs, rebuilt when the
// sandbox config or the workspace changes.
Grants grants(const std::string& ws, const std::string& home) {
    struct Memo {
        std::vector<std::string> read_in, write_in, deny_in;
        ::jibe::util::HiddenStores stores;
        std::string ws, home;
        bool filled = false;
        std::vector<std::string> read, write, deny;
    };
    static maya::snapshot<Memo> memo;
    const auto cfg = util::sandbox::config_snapshot();
    const auto paths = [](const std::vector<std::string>& v) { return std::vector<fs::path>(v.begin(), v.end()); };
    auto stores = ::jibe::util::hidden_stores();
    if (const auto m = memo.load(); m->filled && m->stores == stores && m->ws == ws && m->home == home
        && m->read_in == cfg->read_paths && m->write_in == cfg->write_paths && m->deny_in == cfg->deny_paths)
        return Grants{paths(m->read), paths(m->write), paths(m->deny)};
    auto g = grants_for(*cfg, ws, home);
    const auto strings = [](const std::vector<fs::path>& v) {
        std::vector<std::string> out;
        for (const auto& p : v) out.push_back(p.string());
        return out;
    };
    memo.store(Memo{cfg->read_paths, cfg->write_paths, cfg->deny_paths, std::move(stores), ws, home, true,
                    strings(g.read), strings(g.write), strings(g.deny)});
    return g;
}

fs::path canonical_or_same(const fs::path& p) {
    std::error_code ec;
    auto c = fs::weakly_canonical(p, ec);
    return ec || c.empty() ? p : c;
}

} // namespace

Bounds bounds_of(const CallContext& ctx) {
    Bounds b;
    b.workspace = ctx.workspace.empty() ? util::workspace_root() : canonical_or_same(fs::path{ctx.workspace});
    b.project = ctx.project.empty() ? util::project_root() : canonical_or_same(fs::path{ctx.project});
    if (!at_or_under(b.project, b.workspace)) b.project = b.workspace;
    b.home = ::jibe::util::home_dir_or_empty();
    auto g = grants(b.workspace.string(), b.home.string());
    b.read_roots = util::read_roots_now();
    for (auto& r : g.read)
        if (std::ranges::find(b.read_roots, r) == b.read_roots.end()) b.read_roots.push_back(std::move(r));
    b.write_roots = std::move(g.write);
    for (const auto& r : ctx.extra_roots)
        if (!r.empty()) b.write_roots.push_back(canonical_or_same(fs::path{r}));
    b.deny_roots = std::move(g.deny);
    b.threads = ::jibe::util::hidden_stores().threads;
    // Outside a session /tmp is the host's, shared with every other program.
    if (::jibe::util::in_session()) b.tmp = "/tmp";
    // Auto memory lives at the project anchor, which may sit above the workspace
    // (`cd src && jibe`): its two locations are granted, nothing else there.
    b.memory = memory::granted_paths();
    return b;
}

std::string write_file_gated(const fs::path& p, std::string_view bytes) {
    if (auto v = util::handoff::check(p.string(), "write"); !v.allowed) return v.reason;
    return util::write_file(p, bytes);
}

} // namespace jibe::tools::file
