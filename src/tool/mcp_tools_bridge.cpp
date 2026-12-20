// mcp_tools_bridge.cpp — see mcp_tools_bridge.hpp.
//
// Adapts mcp-cpp's make_provider() toolset into jibe ToolDefs. The
// provider owns each Tier-1 tool's implementation; this file owns the
// thin re-wrap: build a ToolDef per advertised tool, dispatch execute()
// into the provider, and read the typed effects and
// FileChanges on its Result back into jibe's ToolOutput.

#include "jibe/tool/mcp_tools_bridge.hpp"
#include "jibe/tool/mcp_exec.hpp"
#include "jibe/tool/shell/tool.hpp"   // stop_jobs_of   // the host's one way to run a program, as mcp-cpp asks
#include "jibe/tool/file/seen.hpp"
#include "jibe/tool/memory_store.hpp"
#include "jibe/tool/task.hpp"

#include "jibe/diff/diff.hpp"
#include "jibe/domain/sandbox_config.hpp"   // kAlwaysMaskedNames: files the read tools refuse
#include "jibe/io/http.hpp"
#include "jibe/tool/registry.hpp"   // tools::progress::emit
#include "jibe/tool/web_search_plan.hpp"     // web_search: which services, in order
#include "jibe/tool/web_search_policy.hpp"   // web_search: Settings → Web Search
#include "jibe/runtime/app/update/stream_args.hpp"  // canonify_tool_args (`cmd`→`command`)
#include "jibe/tool/spec.hpp"       // spec catalog — effects authority
#include "jibe/tool/util/disk_files.hpp"
#include "jibe/tool/util/gated_files.hpp"   // every file-tool write is gated
#include "jibe/tool/util/fs_helpers.hpp"
#include "jibe/util/home_dir.hpp"   // jibe workspace_root()
#include "jibe/util/url.hpp"

#include <mcp/tools/toolset.hpp>
#include <mcp/tools/host.hpp>
#include <maya/runtime.hpp>

#include <cstdlib>   // std::getenv
#include <mcp/tools/util/fs_helpers.hpp>
#include "jibe/tool/util/sandbox.hpp"
#include "jibe/tool/util/handoff_gate.hpp"
#include <mcp/cap/capability.hpp>
#include <mcp/cap/local.hpp>
#include <mcp/codec.hpp>

#include <algorithm>
#include <array>
#include <cctype>    // std::isalnum — env-name validation in the sandbox hook
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace jibe::tools {

namespace {

namespace mt = ::mcp::tools;

// ── HttpClient adapter ─────────────────────────────────────────────────
//   mcp's web tools call HttpClient::send(HttpRequest{url, ...}) and expect
//   the client to handle TLS + redirect-following + 4xx/5xx delivery as a
//   response (not a transport error). jibe's http::Client returns 4xx/5xx
//   as HttpError::Status and does NOT auto-follow redirects, so this adapter
//   parses the URL, follows 3xx manually, and maps status errors back into
//   an mcp HttpResponse the tool can read.

struct JibeHttpClient final : mt::HttpClient {
    static constexpr int kMaxRedirects = 5;

    // SSRF guard applied to EVERY hop (initial URL AND each redirect target).
    // mcp-cpp's web shell validates only the first URL it's handed; because
    // this adapter follows 3xx itself, a public URL that redirects to
    // 169.254.169.254 (cloud metadata), 127.0.0.1, or an RFC1918 host would
    // otherwise sail straight through. Mirrors mcp's is_blocked_host: folds
    // the many legal IPv4 spellings (decimal/hex/octal/short-form) to a
    // dotted quad before range-checking, plus loopback/link-local/ULA IPv6.
    static bool host_blocked(std::string_view host) {
        if (host.size() >= 2 && host.front() == '[' && host.back() == ']')
            host = host.substr(1, host.size() - 2);
        std::string h{host};
        for (char& c : h) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (h.empty()) return true;
        if (h == "localhost" || h.ends_with(".localhost")) return true;
        if (h == "metadata" || h == "metadata.google.internal") return true;
        if (h == "0") return true;
        if (h == "::1" || h == "::") return true;
        if (h.starts_with("fc") || h.starts_with("fd")) return true;   // ULA
        if (h.starts_with("fe8") || h.starts_with("fe9")
            || h.starts_with("fea") || h.starts_with("feb")) return true; // link-local

        // IPv4-mapped / -compatible IPv6 (::ffff:127.0.0.1, ::ffff:a9fe:a9fe,
        // ::127.0.0.1) resolve to the embedded IPv4 and are a classic SSRF
        // filter bypass: the prefix checks above miss them and the dotted-quad
        // parser below rejects them (they contain ':'). If an IPv6 literal
        // carries a trailing IPv4 (dotted, or the last two hex groups of a
        // ::ffff: mapping), fold it to dotted form and let the IPv4 range
        // check below decide. A genuine public IPv6 (2606:4700::1111) has no
        // such embedded v4 and is left to pass — we don't blanket-block v6.
        if (h.find(':') != std::string::npos
            && (h.starts_with("::ffff:") || h.starts_with("::"))) {
            auto last_colon = h.rfind(':');
            std::string tail = h.substr(last_colon + 1);
            if (tail.find('.') != std::string::npos) {
                h = tail;   // ::ffff:127.0.0.1 → "127.0.0.1"
            } else {
                // ::ffff:7f00:0001 — last two hex groups encode the v4.
                auto prev_colon = (last_colon == 0) ? std::string::npos
                                                    : h.rfind(':', last_colon - 1);
                std::string g_hi = (prev_colon != std::string::npos)
                                       ? h.substr(prev_colon + 1, last_colon - prev_colon - 1)
                                       : std::string{};
                auto hex4 = [](const std::string& g, unsigned& v) -> bool {
                    if (g.empty() || g.size() > 4) return false;
                    v = 0;
                    for (char ch : g) {
                        unsigned d;
                        if (ch >= '0' && ch <= '9') d = static_cast<unsigned>(ch - '0');
                        else if (ch >= 'a' && ch <= 'f') d = static_cast<unsigned>(ch - 'a' + 10);
                        else return false;
                        v = v * 16 + d;
                    }
                    return true;
                };
                unsigned hi, lo;
                if (h.starts_with("::ffff:") && !g_hi.empty()
                    && hex4(g_hi, hi) && hex4(tail, lo)) {
                    h = std::to_string((hi >> 8) & 0xff) + "." + std::to_string(hi & 0xff)
                      + "." + std::to_string((lo >> 8) & 0xff) + "." + std::to_string(lo & 0xff);
                }
            }
        }

        // Fold the IPv4 spellings inet_aton/getaddrinfo accept into one u32.
        auto parse_part = [](std::string_view p, unsigned long& v) -> bool {
            if (p.empty()) return false;
            int base = 10;
            if (p.size() >= 2 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
                base = 16; p.remove_prefix(2);
                if (p.empty()) return false;
            } else if (p.size() >= 2 && p[0] == '0') { base = 8; p.remove_prefix(1); }
            v = 0;
            for (char ch : p) {
                unsigned dig;
                if (ch >= '0' && ch <= '9') dig = static_cast<unsigned>(ch - '0');
                else if (base == 16 && ch >= 'a' && ch <= 'f') dig = static_cast<unsigned>(ch - 'a' + 10);
                else return false;
                if (dig >= static_cast<unsigned>(base)) return false;
                v = v * static_cast<unsigned long>(base) + dig;
                if (v > 0xffffffffUL) return false;
            }
            return true;
        };
        std::vector<unsigned long> parts;
        std::size_t start = 0;
        bool numeric = true;
        for (std::size_t i = 0; i <= h.size() && numeric; ++i) {
            if (i == h.size() || h[i] == '.') {
                unsigned long v;
                if (!parse_part(std::string_view{h}.substr(start, i - start), v)) { numeric = false; break; }
                parts.push_back(v);
                start = i + 1;
            }
        }
        if (numeric && !parts.empty() && parts.size() <= 4) {
            std::uint32_t ip = 0;
            bool ok = true;
            switch (parts.size()) {
                case 1: ip = static_cast<std::uint32_t>(parts[0]); break;
                case 2: if (parts[0] > 0xff || parts[1] > 0xffffff) { ok = false; break; }
                        ip = static_cast<std::uint32_t>((parts[0] << 24) | parts[1]); break;
                case 3: if (parts[0] > 0xff || parts[1] > 0xff || parts[2] > 0xffff) { ok = false; break; }
                        ip = static_cast<std::uint32_t>((parts[0] << 24) | (parts[1] << 16) | parts[2]); break;
                case 4: if (parts[0] > 0xff || parts[1] > 0xff || parts[2] > 0xff || parts[3] > 0xff) { ok = false; break; }
                        ip = static_cast<std::uint32_t>((parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3]); break;
            }
            if (ok) {
                unsigned a = (ip >> 24) & 0xff, b = (ip >> 16) & 0xff;
                if (a == 127 || a == 0 || a == 10) return true;
                if (a == 169 && b == 254) return true;
                if (a == 172 && b >= 16 && b <= 31) return true;
                if (a == 192 && b == 168) return true;
                if (a == 100 && b >= 64 && b <= 127) return true;
                if (a >= 224) return true;
                return false;   // numeric but public
            }
        }
        return false;
    }

    struct Parsed { std::string host; uint16_t port = 443; std::string path = "/"; bool ok = false; bool ipv6 = false; };

    // TLS-only. util::parse_url keeps IPv6 literals intact (host_blocked
    // sees "::1", not "["), refuses userinfo, and range-checks the port.
    static Parsed parse(std::string_view url) {
        Parsed out;
        auto u = ::jibe::util::parse_url(url, ::jibe::util::SchemePolicy::HttpsOnly);
        if (!u) return out;
        out.host = std::move(u->host);
        out.port = u->port;
        out.path = std::move(u->path);
        out.ipv6 = u->ipv6;
        out.ok   = true;
        return out;
    }

    static std::string resolve_redirect(const Parsed& base, std::string_view loc) {
        while (!loc.empty() && (loc.front() == ' ' || loc.front() == '\t')) loc.remove_prefix(1);
        while (!loc.empty() && (loc.back() == ' ' || loc.back() == '\t')) loc.remove_suffix(1);
        if (loc.empty()) return {};
        if (loc.starts_with("https://")) return std::string{loc};
        if (loc.starts_with("http://")) return {};   // TLS-only
        if (loc.starts_with("//")) return "https:" + std::string{loc};
        std::string out = "https://" + (base.ipv6 ? "[" + base.host + "]" : base.host);
        if (base.port != 443) out += ":" + std::to_string(base.port);
        if (loc.starts_with("/")) { out += std::string{loc}; return out; }
        auto last = base.path.rfind('/');
        out += (last == std::string::npos) ? std::string{"/"} : base.path.substr(0, last + 1);
        out += std::string{loc};
        return out;
    }

    mt::HttpResponse send(const mt::HttpRequest& in) override {
        mt::HttpResponse out;
        std::string url = in.url;
        std::vector<std::string> visited;
        // Per-hop request state: a redirect may downgrade the method and must
        // not carry credentials to a different origin (curl / fetch spec).
        std::string method = in.method;
        std::string body   = in.body;
        std::vector<std::pair<std::string, std::string>> headers = in.headers;
        std::string origin;   // host:port of the FIRST hop

        for (int hop = 0; hop <= kMaxRedirects; ++hop) {
            auto p = parse(url);
            if (!p.ok) { out.status = 0; out.error = "could not parse url: " + url; return out; }
            if (host_blocked(p.host)) {
                out.status = 0;
                out.error  = "blocked host (SSRF guard): " + p.host;
                return out;
            }
            std::string here = p.host + ":" + std::to_string(p.port);
            for (char& c : here) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (hop == 0) origin = here;
            else if (here != origin)
                std::erase_if(headers, [](const auto& kv) {
                    std::string k = kv.first;
                    for (char& c : k) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    return k == "authorization" || k == "cookie" || k == "proxy-authorization"
                        || k == "x-api-key" || k == "api-key";
                });

            http::Request req;
            req.method = (method == "POST") ? http::HttpMethod::Post
                       : (method == "HEAD") ? http::HttpMethod::Head
                                            : http::HttpMethod::Get;
            req.host = p.host;
            req.port = p.port;
            req.path = p.path;
            req.body = body;
            // Defense in depth: host_blocked() above rejects obvious internal
            // NAMES/literals fast, but a public hostname can DNS-rebind to an
            // internal IP that the name check can't see. ssrf_guard re-checks
            // the RESOLVED sockaddr at dial time and refuses loopback/private/
            // link-local/metadata targets — the authoritative backstop.
            req.ssrf_guard = true;
            for (const auto& [k, v] : headers) req.headers.push_back({k, v});

            http::Timeouts tos{
                .connect = std::chrono::milliseconds(10'000),
                .total   = std::chrono::milliseconds(30'000),
            };
            auto r = http::default_client(::jibe::IoAccess::grant()).send(req, tos);
            if (!r) {
                // A 4xx/5xx arrives as HttpError::Status — surface it as a
                // real HttpResponse so the web tools can report the code.
                if (r.error().kind == http::HttpErrorKind::Status
                    && r.error().http_status > 0) {
                    out.status = r.error().http_status;
                    return out;
                }
                out.status = 0;
                out.error  = r.error().render();
                return out;
            }

            // Manual redirect following (jibe's client doesn't auto-follow).
            if (r->status >= 300 && r->status < 400 && method != "HEAD") {
                std::string loc;
                for (const auto& h : r->headers)
                    if (h.name == "location") { loc = h.value; break; }
                if (!loc.empty()) {
                    visited.push_back(url);
                    auto nxt = resolve_redirect(p, loc);
                    if (nxt.empty()
                        || std::find(visited.begin(), visited.end(), nxt) != visited.end()) {
                        out.status = r->status;   // give the tool what we have
                        out.body   = std::move(r->body);
                        for (const auto& h : r->headers) out.headers.push_back({h.name, h.value});
                        return out;
                    }
                    // 301/302/303 turn a POST into a body-less GET (what every
                    // browser and curl -L do); 307/308 keep method and body.
                    if (method == "POST" && (r->status == 301 || r->status == 302 || r->status == 303)) {
                        method = "GET";
                        body.clear();
                        std::erase_if(headers, [](const auto& kv) {
                            std::string k = kv.first;
                            for (char& c : k) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                            return k == "content-type" || k == "content-length";
                        });
                    }
                    url = std::move(nxt);
                    continue;
                }
            }

            out.status = r->status;
            out.body   = std::move(r->body);
            for (const auto& h : r->headers) out.headers.push_back({h.name, h.value});
            return out;
        }
        out.status = 0;
        out.error  = "too many redirects";
        return out;
    }
};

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

ExecResult decode_result(const std::string& tool_name, ::mcp::cap::Result r) {
    if (r.is_error)
        return std::unexpected(decode_tool_error(std::move(r.text)));

    ToolOutput out;
    out.text = std::move(r.text);

    // Strip mcp-cpp's output-budget truncation marker before it reaches the
    // UI — but ONLY for file-mutating tools, where it's both noise and safe to
    // drop. The dispatcher (apply_output_budget) appends a line like
    //   "[... N chars elided — output exceeded tool's budget; refine your
    //    request to see more ...]"
    // to bound the WIRE payload. For edit/write/apply_patch/replace the text
    // is a human-readable diff/confirmation AND the COMPLETE change is carried
    // structurally (r.changes below, before/after), so the marker is
    // redundant for the model and actively wrong in the review card (it was
    // rendering a grey "refine your request" line under the diff). For
    // read/grep/bash the marker is left intact — there the model genuinely
    // needs to know output was clipped so it can page/refine.
    {
        const bool mutating =
            tool_name == "edit" || tool_name == "write" ||
            tool_name == "apply_patch" || tool_name == "replace";
        if (mutating) {
            if (auto m = out.text.rfind("[... "); m != std::string::npos) {
                const auto tail = std::string_view{out.text}.substr(m);
                if (tail.find("chars elided") != std::string_view::npos &&
                    tail.find("...]") != std::string_view::npos) {
                    while (m > 0 &&
                           (out.text[m - 1] == '\n' || out.text[m - 1] == ' '))
                        --m;
                    out.text.resize(m);
                }
            }
        }
    }

    // Every file the tool changed, with path/before/after; rebuild the
    // structured hunks the diff-review needs. out.change stays the first for
    // any single-file consumer.
    for (const auto& ch : r.changes) {
        FileChange fc = diff::compute(ch.path, ch.before, ch.after);
        fc.original_contents = ch.before;
        fc.new_contents      = ch.after;
        out.changes.push_back(std::move(fc));
    }
    if (!out.changes.empty()) out.change = out.changes.front();

    // Images the tool surfaced (read on an image file), raw bytes. They
    // become image blocks in this call's tool_result for a vision model; a
    // non-vision model just sees the [image ...] note in out.text, and the
    // wire layer drops them for models that can't see.
    for (auto& im : r.images)
        out.images.push_back(ImageContent{std::move(im.media_type), std::move(im.bytes)});

    (void)tool_name;
    return out;
}

// mcp-cpp's effect set in jibe's terms. Spelled out per tag, so a tag
// added on either side is a compile error here rather than a silent bit
// mismatch.
[[nodiscard]] EffectSet from_mcp(::mcp::cap::EffectSet m) noexcept {
    using ME = ::mcp::cap::Effect;
    EffectSet e;
    if (m.has(ME::ReadFs))  e |= EffectSet{Effect::ReadFs};
    if (m.has(ME::WriteFs)) e |= EffectSet{Effect::WriteFs};
    if (m.has(ME::Net))     e |= EffectSet{Effect::Net};
    if (m.has(ME::Exec))    e |= EffectSet{Effect::Exec};
    return e;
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

// -- MemoryStore (until 5c.1 drops remember/forget/wipe_memory) --
//   Backs remember / forget / wipe. The shell owns the schema + dedup/pin/
//   tag/supersede surface; this maps its requests onto jibe::tools::
//   memory free functions. Scope vocabulary is ["project","user"] so the
//   shell defaults to project (the safer default, matching the native
//   remember tool) and accepts "user" for cross-project facts.
// Drift guard for the parallel result structs bridged in append() below.
// jibe::tools::memory::AppendResult and mcp::tools::MemoryAppendResult carry
// identical fields in identical order; the bridge copies them one by one. If a
// field is added/removed on either side their sizes diverge and this trips at
// compile time — a reminder to update BOTH structs and the mapping. (The
// designated-init mapping below separately guards renames/removals.)
static_assert(sizeof(memory::AppendResult) == sizeof(mt::MemoryAppendResult),
              "AppendResult / MemoryAppendResult drifted — update both structs "
              "and the field mapping in JibeMemoryStore::append()");

// Lock order: mcp-cpp's MemoryStore interface hands these methods no Call, so
// the tool worker's capability can't ride the context to them. Each method
// re-states it at this one boundary (`mem_root`, tests/lint/allowlist.txt):
// they are called only by mcp-cpp's memory tool from a tool body on a tool
// worker, which holds no jibe lock, and they take only the memory store
// lane (ranked below every leaf) and its file IO.
template <class F>
auto mem_root(F&& f) -> decltype(maya::thread_root(std::forward<F>(f))) {
    return maya::thread_root(std::forward<F>(f));
}

class JibeMemoryStore final : public mt::MemoryStore {
public:
    // scopes()[0] is the DEFAULT scope the shell uses when the model omits
    // `scope`. We only advertise "project" (and only make it the default)
    // when project storage is actually WRITABLE here. In a workspace whose
    // root is "/" or otherwise unwritable, path_for(Project) is empty and a
    // project append would fail — so offering "project" as the default made
    // the model's very first remember() call fail every time, forcing a
    // retry with scope="user". Dropping the unavailable scope from the
    // vocabulary makes the default "user", which always succeeds, WITHOUT
    // silently promoting an explicit project fact to user scope (append()
    // still refuses an explicit unavailable-project write — no cross-
    // workspace memory bleed).
    std::vector<std::string> scopes() const override {
        if (!memory::path_for(memory::Scope::Project).empty())
            return {"project", "user"};   // project writable → normal order
        return {"user"};                   // project unavailable → user is default
    }

    mt::MemoryAppendResult append(const mt::MemoryAppendRequest& req) override {
        auto scope = memory::parse_scope(req.scope);
        if (!scope)
            return mt::MemoryAppendResult{.error = "unknown scope '" + req.scope + "'"};

        // Smart scope: the shell defaults an omitted `scope` to scopes()[0]
        // ("project" when writable), so a fact that's plainly about the HUMAN
        // — "my name is…", "I use fish" — lands in project by default and then
        // bleeds into every repo. suggest_scope() reads the fact text; on a
        // CONFIDENT user signal against a project write we correct it and say
        // so in the note. We only ever redirect project→user this way (never
        // the reverse, and never when project was genuinely intended for a
        // codebase fact): the risk is one-directional — a personal fact
        // escaping into shared project memory is the harm; a project fact in
        // user memory is merely narrow. An UNAVAILABLE user scope is left
        // alone (append's own guard handles reachability).
        std::string smart_note;
        if (*scope == memory::Scope::Project) {
            const auto hint = memory::suggest_scope(req.text);
            if (hint.confident() && hint.scope == memory::Scope::User
                && !memory::path_for(memory::Scope::User).empty()) {
                *scope = memory::Scope::User;
                smart_note = "scope→user (" + hint.reason + ")";
            }
        }

        memory::AppendOptions opts;
        opts.pinned        = req.pinned;
        opts.tags          = req.tags;
        opts.supersedes_id = req.supersedes_id;
        const auto r = mem_root([&](const maya::unlocked& cap) {
            return memory::append(cap, *scope, req.text, opts);
        });

        // Bridge the jibe result onto the mcp result. Named designated
        // initialisers so a renamed/removed field is a compile error rather
        // than a silent miscopy; the static_assert above catches size drift.
        std::string note = r.note;
        if (!smart_note.empty())
            note = note.empty() ? smart_note : (smart_note + "; " + note);
        return mt::MemoryAppendResult{
            .id      = r.id,
            .error   = r.error,
            .note    = note,
            .rolled  = r.rolled,
            .deduped = r.deduped,
        };
    }

    std::size_t forget_by_id(const std::string& id) override {
        return mem_root([&](const maya::unlocked& cap) { return memory::forget_by_id(cap, id); });
    }
    std::size_t forget_by_substring(const std::string& needle) override {
        return forget_by_substring_in(needle, {}).value_or(0);
    }
    std::vector<mt::MemoryRecord> preview_forget(const std::string& needle) override {
        return preview_forget_in(needle, {}).value_or(std::vector<mt::MemoryRecord>{});
    }
    // Case-insensitive; `scope` empty = both. An unknown scope is nullopt.
    std::optional<std::size_t>
    forget_by_substring_in(const std::string& needle, const std::string& scope) override {
        std::optional<memory::Scope> only;
        if (!scope.empty()) { only = memory::parse_scope(scope); if (!only) return std::nullopt; }
        return mem_root([&](const maya::unlocked& cap) { return memory::forget_by_substring(cap, needle, only); });
    }
    std::optional<std::vector<mt::MemoryRecord>>
    preview_forget_in(const std::string& needle, const std::string& scope) override {
        std::optional<memory::Scope> only;
        if (!scope.empty()) { only = memory::parse_scope(scope); if (!only) return std::nullopt; }
        std::vector<mt::MemoryRecord> out;
        for (const auto& r : mem_root([&](const maya::unlocked& cap) { return memory::preview_forget_by_substring(cap, needle, only); })) {
            mt::MemoryRecord m;
            m.id     = r.id;
            m.text   = r.text;
            m.scope  = std::string{memory::to_string(r.scope)};
            m.pinned = r.pinned;
            m.tags   = r.tags;
            m.ts     = r.ts;
            m.hits   = r.hits;
            out.push_back(std::move(m));
        }
        return out;
    }

    std::optional<std::size_t> preview_wipe(const std::string& scope) override {
        auto s = memory::parse_scope(scope);
        if (!s || memory::path_for(*s).empty()) return std::nullopt;
        return mem_root([&](const maya::unlocked& cap) { return memory::load_all(cap, *s).size(); });
    }

    std::optional<std::size_t> wipe(const std::string& scope) override {
        auto s = memory::parse_scope(scope);
        if (!s) return std::nullopt;
        return mem_root([&](const maya::unlocked& cap) { return memory::wipe(cap, *s); });
    }
};


// Process-lifetime keep-alive for the provider: the ToolDef::execute
// closures capture a shared_ptr to it, but we also park it here so its
// HostServices adapters (incl. the HttpClient) outlive every closure.
struct ProviderKeepAlive {
    std::shared_ptr<::mcp::cap::CapabilityProvider> provider;
    std::shared_ptr<mt::HttpClient>                 http;
    std::shared_ptr<mt::Exec>                       exec;
    std::shared_ptr<mt::StateAccess>                state;
    std::shared_ptr<mt::FileSystem>                 files;
};
ProviderKeepAlive& keep_alive() { static ProviderKeepAlive k; return k; }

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

std::vector<ToolDef> build_mcp_tool_defs() {
    auto& ka = keep_alive();
    ka.http = std::make_shared<JibeHttpClient>();
    // Running another program is a capability the HOST supplies, exactly
    // like the HttpClient above: mcp-cpp states what it wants and we do it,
    // over jaal's process + reactor. One implementation, in one place, with
    // the idle-vs-wall policy that the two old poll loops disagreed about.
    ka.exec = make_mcp_exec(util::make_exec());
    // Parallel scans too: mcp-cpp owns no threads, so its grep / structural
    ka.state = std::make_shared<GuardedToolState>(::jibe::util::home_dir_or_empty());

    mt::HostServices svc;
    svc.http = ka.http;
    svc.exec = ka.exec;
    // Every file the tools touch: mcp-cpp does no IO itself, the host does.
    svc.files = std::make_shared<util::GatedFiles>();
    ka.files = svc.files;
    // search / repo map fan out on maya::scope.
    svc.split = make_mcp_splitter();
    svc.state    = ka.state;
    svc.memory   = std::make_shared<JibeMemoryStore>();

    mt::ToolsetConfig cfg;   // all Tier-1 families on by default
    // JIBE_NO_TRANSFORMS=1 sheds the transform/aggregate/structured-data
    // family (extract/aggregate/replace/read_filter/json_query) — ~5 KB of
    // schema off every request — for a minimal or latency-sensitive profile,
    // WITHOUT losing grep/read/edit. Mirrors JIBE_NO_HOOKS's convention.
    if (const char* v = std::getenv("JIBE_NO_TRANSFORMS");
        v && v[0] && v[0] != '0' && v[0] != 'f' && v[0] != 'F' && v[0] != 'n' && v[0] != 'N')
        cfg.transforms = false;
    // JIBE_NO_JINA=1 stops web_fetch re-rendering SPA shells via r.jina.ai.
    if (const char* v = std::getenv("JIBE_NO_JINA"); v && v[0] && v[0] != '0')
        cfg.jina = false;
    auto provider = mt::make_provider(svc, cfg, "local");
    ka.provider = provider;

    std::vector<ToolDef> defs;
    for (const auto& spec : provider->list()) {
        // jibe's own shell, file, web, task and skill tools replace these.
        if (spec.name == "shell" || spec.name.starts_with("process_") || spec.name == "read"
            || spec.name == "edit" || spec.name == "write" || spec.name == "web_fetch"
            || spec.name == "web_search" || spec.name == "task" || spec.name == "skill")
            continue;
        ToolDef def;
        def.name        = ToolName{spec.name};
        def.description  = spec.description.has_value() ? *spec.description : std::string{};
        def.input_schema = ::mcp::to_json(spec.inputSchema);
        // jibe's wire name for the card title is `description`; mcp-cpp's tools
        // call it display_description. Renamed here and mapped back per call.
        bool renames_description = false;
        if (auto p = def.input_schema.find("properties");
            p != def.input_schema.end() && p->is_object() && p->contains("display_description")
            && !p->contains("description")) {
            (*p)["description"] = std::move((*p)["display_description"]);
            p->erase("display_description");
            if (auto r = def.input_schema.find("required"); r != def.input_schema.end() && r->is_array())
                for (auto& k : *r)
                    if (k == "display_description") k = "description";
            renames_description = true;
        }
        def.origin = ToolOrigin::Native;
        // Effects: jibe's spec catalog is the AUTHORITY for built-in
        // tools — the permission policy reads ToolDef::effects, the parallel
        // scheduler reads spec::lookup()->effects, and the catalog's
        // compile-time proofs (only_known_exec_tools, no_writefs_and_exec_
        // combo, readonly_invariants) are stated against it. mcp-cpp's
        // effects_for_builtin table had drifted (remember/forget/wipe were
        // "pure" there — no prompt despite writing memory.jsonl — and task
        // lacked Exec despite a subagent being able to run bash), which
        // split the gate from the scheduler. Prefer the catalog; the mcp
        // table only covers tools the catalog doesn't know.
        if (const auto* sp = tools::spec::lookup(spec.name)) {
            def.effects                = sp->effects;
            def.scheduling_effects     = tools::spec::sched_effects(*sp);
            def.eager_input_streaming  = sp->eager_input_streaming;
            def.max_output_chars       = sp->max_output_chars;
            def.timeout                = std::chrono::duration_cast<std::chrono::milliseconds>(sp->max_seconds);
            using NativeTrunc = tools::spec::ToolSpec::TruncStrategy;
            def.output_truncation = sp->trunc_strategy == NativeTrunc::Head
                ? OutputTruncation::Head
                : sp->trunc_strategy == NativeTrunc::Tail
                    ? OutputTruncation::Tail
                    : OutputTruncation::HeadTail;
        } else if (const auto fx = mt::effects_for_builtin(spec.name)) {
            def.effects = from_mcp(*fx);
            def.scheduling_effects = def.effects;
        } else {
            // Not a built-in: treat as a writer, like the scheduler does.
            def.effects = EffectSet{Effect::WriteFs};
            def.scheduling_effects = def.effects;
        }

        std::string tool_name = spec.name;
        def.execute = [provider, tool_name, renames_description](const maya::unlocked& cap,
                                            const nlohmann::json& args_in,
                                            const CallContext& ctx) -> ExecResult {
            // Canonify alias keys HERE, at the dispatch boundary.
            //
            // PR #66 canonified at every stream-parse site, which fixes the
            // reported bug (a `cmd`-shaped call failing the required-field
            // guard) but leaves the property depending on where the args came
            // from. Any path that does not pass through those parsers --
            // a replayed thread, a tool call injected by the ACP client, a
            // future transport -- reaches this lambda with `cmd` set and
            // `command` absent, and mcp-cpp's ArgReader has NO alias table
            // (it is str(key)/require_str(key), nothing more), so the
            // executor reads an empty command and runs it.
            //
            // Doing it at the single point every path funnels through makes
            // the invariant "the executor always sees `command`" hold by
            // construction rather than by having remembered to call it at N
            // call sites. The parse-site calls stay: the permission card, the
            // live output panel and the shell-detour check all read
            // tc.args["command"] BEFORE dispatch, so they need the canonical
            // key too. This is the backstop, not a replacement.
            nlohmann::json args = args_in;
            (void)::jibe::app::detail::canonify_tool_args(tool_name, args);
            if (renames_description)
                if (auto d = args.find("description"); d != args.end()) {
                    args["display_description"] = std::move(*d);
                    args.erase("description");
                }

            // Settings → Web Search. The wire seam already keeps web_search
            // off the request when it is disabled; this is the backstop for
            // every call that did not come from one — a replayed thread, a
            // tool call an ACP client injects, a model that remembers the
            // tool from earlier in the session. Read per call, so a pane edit
            // reaches the next search with no catalog rebuild.
            if (tool_name == "web_search") {
                const auto policy = tools::web_search_policy::current();
                if (web_search_cfg::mode(policy) == web_search_cfg::Mode::Off)
                    return std::unexpected(ToolError::denied(
                        "web_search is turned off (Settings \xe2\x86\x92 Web "
                        "Search). Answer from what you already know, or ask "
                        "the user to turn it back on."));
                args = web_search_cfg::rewrite_args(policy, std::move(args));
            }

            // TRUST HANDOFF GATE. Before the bytes land, not after.
            //
            // This is the enforcement half of the Sandbox pane's "Agent writes
            // host-executed files" row, which until now persisted a policy
            // that nothing read. It sits here rather than inside the sandbox
            // because the sandbox is the wrong altitude: writing
            // .vscode/tasks.json is an ordinary write to a path the agent is
            // allowed to write, and the escape happens later, outside, when
            // VS Code runs it. No mount namespace sees that.
            //
            // All four authoring tools, not just `write`: `edit` can add a
            // credential helper to an existing .git/config, `apply_patch` can
            // do it in a diff, and `move` can walk an inert file into a
            // trusted name -- which is the Cursor 3.0.0 bug (a .git directory
            // under another name) in reverse. Gating only `write` would leave
            // three doors open and read as covered.
            if (tool_name == "write" || tool_name == "edit" ||
                tool_name == "apply_patch" || tool_name == "move") {
                // `move` names its target `destination`; the rest use `path`
                // or `file_path`. Checking the DESTINATION is the point for a
                // move -- the source being inert is exactly the attack.
                for (const char* key : {"destination", "path", "file_path"}) {
                    auto it = args.find(key);
                    if (it == args.end() || !it->is_string()) continue;
                    auto v = tools::util::handoff::check(
                        it->get_ref<const std::string&>(), tool_name);
                    if (!v.allowed)
                        return std::unexpected(
                            ToolError::denied(std::move(v.reason)));
                    break;   // one path per call; first key present wins
                }
            }
            // Removing jibe's own config, or moving it aside, resets the
            // policy in it to the shipped default. GatedFiles refuses that at
            // the syscall too; this is where the model gets the reason.
            if (tool_name == "remove" || tool_name == "move") {
                const char* key = tool_name == "move" ? "source" : "path";
                if (auto it = args.find(key); it != args.end() && it->is_string()) {
                    auto v = tools::util::handoff::check_own_removal(
                        it->get_ref<const std::string&>(), tool_name);
                    if (!v.allowed)
                        return std::unexpected(ToolError::denied(std::move(v.reason)));
                }
            }

            // SHELL-PATH DETECTION. The gate above needs a path argument, and
            // `shell` has none -- it hands over an opaque string, which is how
            // `cat > .vscode/tasks.json` walked past a policy that correctly
            // knew the path was dangerous.
            //
            // Parsing the command was rejected (grammar arms race; see
            // docs/design/shell-write-gate.md and the long note in
            // handoff_gate.hpp). So instead: observe the FILESYSTEM. Snapshot
            // the trusted-shape paths, run the call, compare. No quoting trick
            // evades it because it never looks at the command.
            //
            // Detection, not prevention: by the time we can compare, the bytes
            // are written. Refusing afterwards would be theatre -- the honest
            // outcome is a loud, attributable event on the feed the Sandbox
            // pane already renders. A read-only bind is the prevention half
            // and needs a mount namespace, so it cannot be the only answer on
            // the hardened hosts mudbin exists to serve.
            const bool watchable = tool_name == "test" || tool_name == "diagnostics";
            // Guarded git commands, refused before the command runs. Text-level
            // by design: a guard on intent, while the read-only git binds are
            // the wall (see git_command_matches).
            if (watchable)
                if (auto c = args.find("command"); c != args.end() && c->is_string())
                    if (auto v = tools::util::handoff::check_git_command(
                            c->get_ref<const std::string&>(), tool_name);
                        !v.allowed)
                        return std::unexpected(ToolError::denied(std::move(v.reason)));
            // The git_* tools, as the command line they amount to: `git_branch
            // action=create` is `git branch create`, enough for a list entry like
            // `git branch` or `git stash` to match. Read-only tools match nothing
            // a list would sensibly hold, so they are checked the same way.
            if (tool_name.starts_with("git_")) {
                std::string line = "git " + std::string{tool_name.substr(4)};
                std::ranges::replace(line, '_', '-');
                if (auto a = args.find("action"); a != args.end() && a->is_string())
                    line += " " + a->get<std::string>();
                if (auto v = tools::util::handoff::check_git_command(line, tool_name); !v.allowed)
                    return std::unexpected(ToolError::denied(std::move(v.reason)));
            }
            tools::util::handoff::TrustedSnapshot before;
            if (watchable)
                before = tools::util::handoff::snapshot_trusted(
                    ctx.workspace.empty() ? tools::util::workspace_root().string()
                                          : ctx.workspace);

            // The call's context rides along: mcp-cpp hands `host` back to
            // jibe's Exec / SkillResolver / SubagentRunner untouched. The
            // snapshot goes with it so the sandbox doesn't walk again.
            const HostCall host{&ctx, watchable && !before.empty() ? &before : nullptr};
            ::mcp::cap::Request req{tool_name, args};
            req.progress = ctx.progress;
            req.conversation = ctx.conversation;
            req.reader   = ctx.reader;
            // What this request can reach, so the shell's tips never send the
            // model to a tool its plan left out. No plan: say nothing (all).
            if (ctx.search_scope) {
                std::vector<std::string> reach = ctx.search_scope->loaded;
                reach.insert(reach.end(), ctx.search_scope->on_demand.begin(),
                             ctx.search_scope->on_demand.end());
                req.reachable_tools = std::move(reach);
            }
            req.host     = &host;
            req.scope_workspace   = ctx.workspace;
            req.scope_extra_roots = ctx.extra_roots;
            req.scope_project     = ctx.project;
            const auto merged = ctx.merged_stop();
            req.stop      = merged->get_token();
            req.cancelled = [&ctx] { return ctx.cancelled(); };
            // Write lanes are taken by the dispatcher, around this whole call
            // (tool.hpp, write_lanes.hpp), not here.
            auto r = provider->execute(req);

            std::vector<std::string> git_undoable;
            if (watchable && !before.empty()) {
                // Name the command, not the tool: "shell" tells a user nothing
                // about what happened. This is the one place the opaque string
                // earns its keep -- explaining after the fact, never deciding.
                std::string who = tool_name;
                if (auto c = args.find("command");
                    c != args.end() && c->is_string())
                    who = c->get_ref<const std::string&>();
                (void)tools::util::handoff::review_trusted(before, who, git_undoable);
            }

            // test runs through Exec, not run_shell_command, so the denial
            // note has to be added here or the model never sees it.
            if (tool_name == "test" && tools::util::sandbox::is_active()
                && r.text.find("failed with exit code ") != std::string::npos
                && tools::util::sandbox::looks_like_denial(r.text)) {
                // Relative names in the output are relative to where it ran.
                std::string cwd = ctx.workspace.empty()
                    ? tools::util::workspace_root().string() : ctx.workspace;
                if (auto c = args.find("cd"); c != args.end() && c->is_string()) {
                    const std::filesystem::path d{c->get_ref<const std::string&>()};
                    cwd = (d.is_absolute() ? d : std::filesystem::path{cwd} / d).string();
                }
                tools::util::sandbox::record_denials(r.text, cwd);
                r.text += tools::util::sandbox::denial_note();
            }

            auto out = decode_result(tool_name, std::move(r));
            if (out) {
                out->git_undoable = std::move(git_undoable);
                // What an mcp-cpp writer left is content the agent has seen: a write after apply_patch is not refused (D5, until 5c).
                if (out->change && !out->change->path.empty())
                    file::mark_seen(cap, ctx, out->change->path, out->change->new_contents);
                for (const auto& c : out->changes)
                    if (!c.path.empty()) file::mark_seen(cap, ctx, c.path, c.new_contents);
            }
            return out;
        };
        defs.push_back(std::move(def));
    }

    // Reorder to jibe's recall-bias layout: the direct working tools
    // first (edit ahead of write — the cheapest nudge against whole-file
    // rewrites), the host-coupled tools (memory/task/skill) last
    // so the model's strong first-listed bias stays on read/edit/bash. The
    // provider lists host-coupled shells first (registration order), so
    // without this the working tools sink to the bottom of the wire payload.
    static const std::vector<std::string_view> kOrder = {
        "read", "edit", "apply_patch", "write", "move", "remove",
        "grep", "glob", "list_dir",
        "search_structural",
        "extract", "aggregate", "read_filter", "replace",
        "json_query",
        "outline", "repo_map",
        "todo", "web_fetch", "web_search", "find_definition",
        "diagnostics", "test",
        "git_status", "git_diff", "git_log", "git_show", "git_blame", "git_commit",
        "git_branch", "git_stash", "git_rebase", "git_cherry_pick",
        "remember", "forget", "wipe_memory", "task", "skill",
    };
    auto rank = [](std::string_view n) -> std::size_t {
        for (std::size_t i = 0; i < kOrder.size(); ++i)
            if (kOrder[i] == n) return i;
        return kOrder.size();   // unknown → after the known set, stable
    };
    std::stable_sort(defs.begin(), defs.end(),
        [&](const ToolDef& a, const ToolDef& b) {
            return rank(a.name.value) < rank(b.name.value);
        });
    return defs;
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
