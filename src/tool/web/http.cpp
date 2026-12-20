// SPDX-License-Identifier: MIT
// The web tools' transport: see the header.

#include "jibe/tool/web/http.hpp"

#include "jibe/io/http.hpp"
#include "jibe/util/url.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace jibe::tools::web {
namespace {

constexpr int kMaxRedirects = 5;

}  // namespace

bool host_blocked(std::string_view host) {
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
    // such embedded v4 and is left to pass - we don't blanket-block v6.
    if (h.find(':') != std::string::npos
        && (h.starts_with("::ffff:") || h.starts_with("::"))) {
        auto last_colon = h.rfind(':');
        std::string tail = h.substr(last_colon + 1);
        if (tail.find('.') != std::string::npos) {
            h = tail;   // ::ffff:127.0.0.1 -> "127.0.0.1"
        } else {
            // ::ffff:7f00:0001 - last two hex groups encode the v4.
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

namespace {

struct Parsed { std::string host; uint16_t port = 443; std::string path = "/"; bool ok = false; bool ipv6 = false; };

// TLS-only. util::parse_url keeps IPv6 literals intact (host_blocked
// sees "::1", not "["), refuses userinfo, and range-checks the port.
Parsed parse(std::string_view url) {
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

std::string resolve_redirect(const Parsed& base, std::string_view loc) {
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

}  // namespace

HttpResponse send(const HttpRequest& in) {
    HttpResponse out;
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
        // link-local/metadata targets - the authoritative backstop.
        req.ssrf_guard = true;
        for (const auto& [k, v] : headers) req.headers.push_back({k, v});

        http::Timeouts tos{
            .connect = std::chrono::milliseconds(10'000),
            .total   = std::chrono::milliseconds(30'000),
        };
        auto r = http::default_client(::jibe::IoAccess::grant()).send(req, tos);
        if (!r) {
            // A 4xx/5xx arrives as HttpError::Status - surface it as a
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

}  // namespace jibe::tools::web
