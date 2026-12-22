// The sandbox's filtered outbound network. See the header for why.
#include <maya/core/target.hpp>
#include "jibe/tool/util/sandbox_netproxy.hpp"

#include "jibe/util/background.hpp"
#include "jibe/util/logx.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

namespace jibe::tools::util::sandbox::netproxy {

namespace {

// ── the address filter ───────────────────────────────────────────────────
//
// Written over the PARSED bytes rather than the string: a textual check is
// how "127.1", "0x7f.1", "::ffff:127.0.0.1" and "2130706433" get through.
// inet_pton does the parsing, so every spelling of an address lands on the
// same four (or sixteen) bytes.

bool v4_blocked(const unsigned char b[4]) noexcept {
    // 0.0.0.0/8 — "this network". not a destination, and 0.0.0.0 itself
    // means "the local host" to connect(2).
    if (b[0] == 0) return true;
    // 127/8 — the host's own loopback. THE finding.
    if (b[0] == 127) return true;
    // 10/8, 172.16/12, 192.168/16 — RFC1918. the LAN.
    if (b[0] == 10) return true;
    if (b[0] == 172 && (b[1] & 0xf0) == 16) return true;
    if (b[0] == 192 && b[1] == 168) return true;
    // 169.254/16 — link-local, and with it 169.254.169.254: the cloud
    // metadata endpoint that hands out instance credentials.
    if (b[0] == 169 && b[1] == 254) return true;
    // 100.64/10 — CGNAT, which is also Tailscale's range. A tailnet is a
    // private network with a different name.
    if (b[0] == 100 && (b[1] & 0xc0) == 64) return true;
    // 192.0.0/24 (IETF protocol assignments), 192.0.2/24, 198.51.100/24,
    // 203.0.113/24 (documentation), 198.18/15 (benchmarking).
    if (b[0] == 192 && b[1] == 0 && b[2] == 0) return true;
    if (b[0] == 192 && b[1] == 0 && b[2] == 2) return true;
    if (b[0] == 198 && b[1] == 51 && b[2] == 100) return true;
    if (b[0] == 203 && b[1] == 0 && b[2] == 113) return true;
    if (b[0] == 198 && (b[1] & 0xfe) == 18) return true;
    // 224/4 multicast and 240/4 reserved: not unicast destinations.
    if ((b[0] & 0xf0) == 224) return true;
    if ((b[0] & 0xf0) == 240) return true;
    return false;
}

bool v6_blocked(const unsigned char b[16]) noexcept {
    // ::/128 (unspecified) and ::1/128 (loopback).
    bool all_zero_but_last = true;
    for (int i = 0; i < 15; ++i)
        if (b[i] != 0) { all_zero_but_last = false; break; }
    if (all_zero_but_last && (b[15] == 0 || b[15] == 1)) return true;
    // v4-mapped (::ffff:a.b.c.d) and v4-compatible: apply the v4 rules, or
    // ::ffff:127.0.0.1 walks straight through an IPv6-only check.
    bool v4_mapped = true;
    for (int i = 0; i < 10; ++i)
        if (b[i] != 0) { v4_mapped = false; break; }
    if (v4_mapped && ((b[10] == 0xff && b[11] == 0xff) || (b[10] == 0 && b[11] == 0))) {
        unsigned char v4[4] = {b[12], b[13], b[14], b[15]};
        return v4_blocked(v4);
    }
    // fc00::/7 — unique local, the IPv6 LAN.
    if ((b[0] & 0xfe) == 0xfc) return true;
    // fe80::/10 — link-local.
    if (b[0] == 0xfe && (b[1] & 0xc0) == 0x80) return true;
    // ff00::/8 — multicast.
    if (b[0] == 0xff) return true;
    // 2002::/16 (6to4) and 2001::/32 (Teredo) tunnel to v4 addresses we
    // cannot see from here, so they can carry a connection to the LAN.
    if (b[0] == 0x20 && b[1] == 0x02) return true;
    if (b[0] == 0x20 && b[1] == 0x01 && b[2] == 0 && b[3] == 0) return true;
    return false;
}

}  // namespace

bool is_blocked_address(std::string_view addr) noexcept {
    // A string_view is not nul-terminated; inet_pton needs a C string.
    char buf[64];
    if (addr.empty() || addr.size() >= sizeof buf) return true;
    std::memcpy(buf, addr.data(), addr.size());
    buf[addr.size()] = '\0';

    unsigned char v6[16];
    if (::inet_pton(AF_INET6, buf, v6) == 1) return v6_blocked(v6);
    unsigned char v4[4];
    if (::inet_pton(AF_INET, buf, v4) == 1) return v4_blocked(v4);
    // Not an address at all. Refuse: every caller here has already resolved,
    // so an unparseable string is a bug, and a bug must fail closed.
    return true;
}

namespace hostmatch {

bool ascii_ieq(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        auto lo = [](char c) { return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c; };
        if (lo(a[i]) != lo(b[i])) return false;
    }
    return true;
}

// "1.2.3.4" or anything with a ':' (IPv6, possibly bracketed). A name has a
// letter in its last label; an IPv4 literal is digits and dots only.
bool looks_like_ip_literal(std::string_view h) noexcept {
    if (h.find(':') != std::string_view::npos) return true;
    if (h.empty()) return false;
    for (char c : h)
        if (!((c >= '0' && c <= '9') || c == '.')) return false;
    return true;
}

}  // namespace hostmatch

HostEntry normalize_host_entry(std::string_view raw) {
    auto trim = [](std::string_view s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
        return s;
    };
    std::string_view s = trim(raw);
    if (s.empty()) return {{}, "empty"};
    // A pasted URL: keep the authority, drop scheme, userinfo, path, query.
    if (auto at = s.find("://"); at != std::string_view::npos) s.remove_prefix(at + 3);
    if (auto at = s.find_first_of("/?#"); at != std::string_view::npos) s = s.substr(0, at);
    if (auto at = s.rfind('@'); at != std::string_view::npos) s.remove_prefix(at + 1);
    if (s.empty()) return {{}, "no host name in that"};
    // IPv6 literal (bracketed, or bare with colons) -- before the port strip,
    // which would otherwise chop it at its first colon.
    if (s.front() == '[' || std::count(s.begin(), s.end(), ':') > 1)
        return {{}, "an IP address \xc2\xb7 names only"};
    if (auto at = s.rfind(':'); at != std::string_view::npos) {
        const auto port = s.substr(at + 1);
        if (port.empty() || port.find_first_not_of("0123456789") != std::string_view::npos)
            return {{}, "not a host name"};
        s = s.substr(0, at);   // the list is names; ports are Access's job
    }
    if (!s.empty() && s.back() == '.') s.remove_suffix(1);
    std::string v;
    v.reserve(s.size() + 1);
    if (!s.empty() && s.front() == '.') v = "*";   // ".github.com" == "*.github.com"
    for (char c : s) v.push_back((c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c);

    if (v == "*" || v == "*.") return {{}, "allows everything \xc2\xb7 leave the list empty"};
    const bool wild = v.starts_with("*.");
    const std::string_view name = wild ? std::string_view{v}.substr(2) : std::string_view{v};
    if (name.empty()) return {{}, "not a host name"};
    if (name.find('*') != std::string_view::npos)
        return {{}, "wildcard must lead, as in *.example.com"};
    for (char c : name)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.'))
            return {{}, "not a host name"};
    if (name.size() > 253 || name.front() == '.' || name.back() == '.' ||
        name.find("..") != std::string_view::npos)
        return {{}, "not a host name"};
    if (hostmatch::looks_like_ip_literal(name))
        return {{}, "an IP address \xc2\xb7 names only"};
    // "*.com": one label after the wildcard is a whole TLD.
    if (wild && name.find('.') == std::string_view::npos)
        return {{}, "a whole top-level domain \xc2\xb7 too broad"};
    return {std::move(v), {}};
}

bool host_allowed(std::string_view host, const std::vector<std::string>& allow) noexcept {
    if (allow.empty()) return true;
    if (!host.empty() && host.back() == '.') host.remove_suffix(1);
    if (host.empty() || hostmatch::looks_like_ip_literal(host)) return false;
    for (std::string_view e : allow) {
        // entries arrive canonical (Proxy::start normalises the list once),
        // but the trailing dot is cheap to be lenient about for direct callers.
        if (!e.empty() && e.back() == '.') e.remove_suffix(1);
        if (e.starts_with("*.")) {
            const std::string_view suffix = e.substr(1);   // ".example.com"
            // strictly UNDER: a.example.com yes, example.com no, and
            // badexample.com no (the leading dot is what makes it a label).
            if (host.size() > suffix.size() &&
                hostmatch::ascii_ieq(host.substr(host.size() - suffix.size()), suffix))
                return true;
        } else if (hostmatch::ascii_ieq(host, e)) {
            return true;
        }
    }
    return false;
}

}  // namespace jibe::tools::util::sandbox::netproxy

// ── the parsers ─────────────────────────────────────────────────────────
//
// Outside the platform #if: these touch no descriptors and no platform
// headers, so they build (and are fuzzed) everywhere. Every length is checked
// against the buffer before it is used -- the guest chooses these bytes.
namespace jibe::tools::util::sandbox::netproxy {

namespace parse_detail {

// A hostname's hard limit (RFC 1035: 255 octets including the length bytes).
// Enforced in the parsers rather than left to the resolver: a 4 KB "host"
// is not a destination, and refusing it here keeps a silly string out of
// getaddrinfo and out of the log line that reports the refusal.
inline constexpr std::size_t kMaxHostLen = 255;

// A 16-bit big-endian read. The caller has already bounds-checked `at`.
[[nodiscard]] inline std::uint16_t be16(std::string_view s, std::size_t at) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<unsigned char>(s[at]) << 8) | static_cast<unsigned char>(s[at + 1]));
}

// An address literal from its wire bytes, in presentation form. Hand-rolled
// rather than inet_ntop so the parsers stay free of platform headers.
[[nodiscard]] inline std::string v4_text(std::string_view b, std::size_t at) {
    std::string out;
    for (int i = 0; i < 4; ++i) {
        if (i) out += '.';
        out += std::to_string(static_cast<unsigned char>(b[at + std::size_t(i)]));
    }
    return out;
}

[[nodiscard]] inline std::string v6_text(std::string_view b, std::size_t at) {
    // The full, uncompressed form. getaddrinfo accepts it, and "correct but
    // verbose" beats a hand-written :: compressor with an off-by-one in it.
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    for (int g = 0; g < 8; ++g) {
        if (g) out += ':';
        const auto hi = static_cast<unsigned char>(b[at + std::size_t(g) * 2]);
        const auto lo = static_cast<unsigned char>(b[at + std::size_t(g) * 2 + 1]);
        out += kHex[hi >> 4];
        out += kHex[hi & 0xf];
        out += kHex[lo >> 4];
        out += kHex[lo & 0xf];
    }
    return out;
}

// A port from decimal digits, refusing anything that is not exactly a port.
// strtoul would take "80abc", "+80", " 80", and wrap on overflow.
[[nodiscard]] inline bool parse_port(std::string_view s, std::uint16_t& out) noexcept {
    if (s.empty() || s.size() > 5) return false;
    std::uint32_t v = 0;
    for (char ch : s) {
        if (ch < '0' || ch > '9') return false;
        v = v * 10 + static_cast<std::uint32_t>(ch - '0');
        if (v > 65535) return false;
    }
    if (v == 0) return false;   // port 0 is not a destination
    out = static_cast<std::uint16_t>(v);
    return true;
}

}  // namespace parse_detail

Socks5Greeting parse_socks5_greeting(std::string_view in) noexcept {
    Socks5Greeting g;
    if (in.size() < 2) { g.need_more = true; return g; }
    if (static_cast<unsigned char>(in[0]) != 0x05) return g;   // not SOCKS5
    const std::size_t n = static_cast<unsigned char>(in[1]);
    if (in.size() < 2 + n) { g.need_more = true; return g; }
    for (std::size_t i = 0; i < n; ++i)
        if (static_cast<unsigned char>(in[2 + i]) == 0x00) g.no_auth = true;
    g.consumed = 2 + n;
    g.ok = true;
    return g;
}

Socks5Request parse_socks5_request(std::string_view in) {
    using namespace parse_detail;
    Socks5Request r;
    // 05 CMD 00 ATYP + at least one address byte + 2 port bytes
    if (in.size() < 7) { r.target.need_more = true; return r; }
    if (static_cast<unsigned char>(in[0]) != 0x05) return r;
    r.cmd  = static_cast<std::uint8_t>(in[1]);
    r.atyp = static_cast<std::uint8_t>(in[3]);

    std::size_t port_at = 0;
    if (r.atyp == 0x01) {            // IPv4: 4 bytes
        if (in.size() < 4 + 4 + 2) { r.target.need_more = true; return r; }
        r.target.host = v4_text(in, 4);
        port_at = 8;
    } else if (r.atyp == 0x03) {     // name: a length byte, then that many
        const std::size_t len = static_cast<unsigned char>(in[4]);
        if (in.size() < 5 + len + 2) { r.target.need_more = true; return r; }
        if (len == 0) return r;      // an empty host is not a destination
        r.target.host.assign(in.substr(5, len));
        // A "name" with a NUL or a slash in it is not a name. Refuse rather
        // than hand it to the resolver.
        if (r.target.host.find('\0') != std::string::npos
            || r.target.host.find('/') != std::string::npos)
            return r;
        // SOCKS5 caps a name at 255 by its length byte, so this is belt and
        // braces -- but the HTTP side has no such cap, and both go to the
        // same resolver.
        if (r.target.host.size() > kMaxHostLen) return r;
        port_at = 5 + len;
    } else if (r.atyp == 0x04) {     // IPv6: 16 bytes
        if (in.size() < 4 + 16 + 2) { r.target.need_more = true; return r; }
        r.target.host = v6_text(in, 4);
        port_at = 20;
    } else {
        return r;                    // unknown address type
    }

    r.target.port = be16(in, port_at);
    if (r.target.port == 0) return r;
    r.consumed = port_at + 2;
    r.target.ok = true;
    return r;
}

HttpRequest parse_http_request(std::string_view head) {
    using namespace parse_detail;
    HttpRequest h;
    // "METHOD SP TARGET SP VERSION"; only the first two fields matter here.
    const auto sp1 = head.find(' ');
    if (sp1 == std::string_view::npos) {
        h.target.need_more = head.size() < 8192;
        return h;
    }
    const std::string_view method = head.substr(0, sp1);
    const auto sp2 = head.find(' ', sp1 + 1);
    if (sp2 == std::string_view::npos) {
        h.target.need_more = head.size() < 8192;
        return h;
    }
    const std::string_view target = head.substr(sp1 + 1, sp2 - sp1 - 1);
    if (method.empty() || target.empty()) return h;

    std::string_view authority;
    if (method == "CONNECT") {
        h.connect = true;
        authority = target;          // authority-form: host:port, port required
    } else {
        // absolute-form: scheme://host[:port]/path
        const auto scheme = target.find("://");
        if (scheme == std::string_view::npos) return h;
        const auto start = scheme + 3;
        if (start >= target.size()) return h;
        const auto slash = target.find('/', start);
        authority = target.substr(start, slash == std::string_view::npos
                                             ? std::string_view::npos
                                             : slash - start);
        // userinfo@host is legal; the host is the part that matters.
        if (const auto at = authority.rfind('@'); at != std::string_view::npos)
            authority = authority.substr(at + 1);
    }
    if (authority.empty()) return h;

    if (authority.front() == '[') {
        // a bracketed IPv6 literal, with any port outside the brackets
        const auto close = authority.find(']');
        if (close == std::string_view::npos) return h;
        h.target.host.assign(authority.substr(1, close - 1));
        const auto rest = authority.substr(close + 1);
        if (rest.empty()) {
            if (h.connect) return h;   // CONNECT needs an explicit port
            h.target.port = 80;
        } else if (rest.front() == ':') {
            if (!parse_port(rest.substr(1), h.target.port)) return h;
        } else {
            return h;
        }
    } else {
        const auto colon = authority.rfind(':');
        if (colon == std::string_view::npos) {
            if (h.connect) return h;
            h.target.host.assign(authority);
            h.target.port = 80;
        } else {
            h.target.host.assign(authority.substr(0, colon));
            if (!parse_port(authority.substr(colon + 1), h.target.port)) return h;
        }
    }
    if (h.target.host.empty() || h.target.host.find('\0') != std::string::npos)
        return h;
    if (h.target.host.size() > parse_detail::kMaxHostLen) return h;
    h.target.ok = true;
    return h;
}

std::string first_nameserver(std::string_view conf) {
    while (!conf.empty()) {
        const auto nl = conf.find('\n');
        std::string_view line = conf.substr(0, nl);
        conf = nl == std::string_view::npos ? std::string_view{} : conf.substr(nl + 1);
        const auto word_end = [](std::string_view s) { return s.find_first_of(" \t\r"); };
        const auto skip_ws = [](std::string_view s) {
            const auto p = s.find_first_not_of(" \t");
            return p == std::string_view::npos ? std::string_view{} : s.substr(p);
        };
        line = skip_ws(line);
        if (!line.starts_with("nameserver") || line.size() <= 10 || (line[10] != ' ' && line[10] != '\t'))
            continue;
        line = skip_ws(line.substr(10));
        line = line.substr(0, word_end(line));
        // an IPv6 literal may carry a zone (fe80::1%eth0): the zone is not portable to us
        if (!line.empty() && line.find('%') == std::string_view::npos) return std::string{line};
    }
    return {};
}

}  // namespace jibe::tools::util::sandbox::netproxy

#if defined(JIBE_NETPROXY_PARSERS_ONLY)

// The parsers above are the whole file when JIBE_NETPROXY_PARSERS_ONLY is
// set (the fuzz harness) or when this is not Linux. A Proxy still has to
// LINK, so it exists and refuses to start.
namespace jibe::tools::util::sandbox::netproxy {
Proxy::~Proxy() = default;
bool Proxy::start(int, std::vector<std::string>) { return false; }
bool Proxy::start_redirected(Redirected, std::vector<std::uint16_t>, const std::string&) { return false; }
void Proxy::stop(const maya::unlocked&) noexcept {}
bool Proxy::running() const noexcept { return false; }
std::uint64_t Proxy::refused() const noexcept { return 0; }
std::uint64_t Proxy::served() const noexcept { return 0; }
}  // namespace jibe::tools::util::sandbox::netproxy

#else

namespace jibe::tools::util::sandbox::netproxy {

bool read_available(int fd, std::string& in, std::size_t cap) {
    char buf[16 * 1024];
    while (in.size() < cap) {
        const std::size_t want = std::min(sizeof buf, cap - in.size());
        const ssize_t n = ::read(fd, buf, want);
        if (n > 0) {
            in.append(buf, static_cast<std::size_t>(n));
            continue;
        }
        if (n == 0) return false;                     // orderly close
        if (errno == EINTR) continue;
        return errno == EAGAIN || errno == EWOULDBLOCK;
    }
    return true;
}

namespace {

using Clock = std::chrono::steady_clock;

// How long a client waits before it hears that its host cannot be reached (name lookup included).
constexpr auto kDialTimeout = std::chrono::seconds{30};
// How long one address may take while the name has another to try.
constexpr auto kAttemptTimeout = std::chrono::seconds{5};
// How long a connection with one side finished may stay silent.
constexpr auto kHalfClosedTimeout = std::chrono::minutes{5};
// getaddrinfo() cannot be cancelled, so a dead resolver costs at most this many threads.
constexpr int kMaxLookups = 8;

struct Address {
    sockaddr_storage ss{};
    socklen_t len{0};
};
static_assert(std::is_trivially_copyable_v<Address>);   // it crosses a socketpair as bytes
using Answer = std::array<Address, 16>;

// getaddrinfo() into `out`; returns how many addresses it found.
std::size_t resolve(const std::string& host, std::uint16_t port, int flags, Answer& out) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = flags;
    addrinfo* res = nullptr;
    if (::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0) return 0;
    std::size_t n = 0;
    for (addrinfo* a = res; a && n < out.size(); a = a->ai_next) {
        if ((a->ai_family != AF_INET && a->ai_family != AF_INET6) || a->ai_addrlen > sizeof out[n].ss) continue;
        std::memcpy(&out[n].ss, a->ai_addr, a->ai_addrlen);
        out[n++].len = a->ai_addrlen;
    }
    ::freeaddrinfo(res);
    return n;
}

// Shared between the accept loop and the owner, so every field is atomic:
// co_owned<T> requires Sync, which is the type system asking "is this safe
// from all of them at once" rather than taking a promise.
struct ProxyState {
    // FIRST, so aggregate init `ProxyState{hosts, ...}` sets them: a constructor
    // would make this a non-aggregate jaal can no longer see inside.
    const std::vector<std::string> allow_hosts;
    // the redirected network (start_redirected): the ports a connection may
    // have been going to, and the host resolver every DNS query goes to.
    const std::vector<std::uint16_t> allow_ports;
    const bool redirected;
    const sockaddr_storage resolver;   // ss_family 0: no resolver, DNS is dropped
    const socklen_t resolver_len;
    std::atomic<int> listen_fd{-1};
    std::atomic<int> listen6_fd{-1};
    std::atomic<int> dns_fd{-1};
    std::atomic<int> dns6_fd{-1};
    std::atomic<int> lookups{0};       // lookup jobs still running, abandoned ones included
    std::atomic<bool> live{false};
    std::atomic<std::uint64_t> refused{0};
    std::atomic<std::uint64_t> served{0};
    // allow_hosts is CONST, fixed at construction: the worker reads it on
    // every CONNECT with no lock, which is only sound because nothing can
    // write it. (jaal's Sync check is what said so -- a plain field failed.)
};
using State = ::maya::co_owned<ProxyState>;

// Look `host` up on a thread of its own. The answer arrives as one message on the returned
// socket, so the loop polls it like any other; EOF without a message is a failed lookup.
::mud::OwnedFd start_lookup(const State& st, const std::string& host, std::uint16_t port) {
    int sv[2];
    if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0) return {};
    st->lookups.fetch_add(1, std::memory_order_relaxed);
    ::jibe::util::run_isolated_detached("sandbox.netproxy.lookup",
        [](std::stop_token, State state, std::string name, std::uint16_t p, int out) {
            const ::mud::OwnedFd reply{out};
            Answer found{};
            if (const std::size_t n = resolve(name, p, 0, found); n > 0)
                (void)::send(reply.get(), found.data(), n * sizeof(Address), MSG_NOSIGNAL);
            state->lookups.fetch_sub(1, std::memory_order_relaxed);
        },
        st, host, port, sv[1]);
    return ::mud::OwnedFd{sv[0]};
}

// ── one connection, as a state machine ──────────────────────────────────
//
// ONE poll drives every connection, the listeners and DNS, so nothing in here may
// block: a dead host, a slow lookup or a client that stops reading costs only its own
// connection. A thread each would isolate them too, at a thread per fetch and a
// stop/join path for every one.
struct Conn {
    enum class Phase : std::uint8_t {
        greet,      // SOCKS5: reading the method list
        request,    // reading the SOCKS5 request / the HTTP head
        resolve,    // waiting for the name's addresses
        connect,    // waiting for one address to answer
        relay,      // both sides open, moving bytes
        done,
    };
    enum class Kind : std::uint8_t {
        unknown,     // nothing read yet
        socks,
        tunnel,      // HTTP CONNECT
        forward,     // absolute-form HTTP: the head goes upstream too
        redirected,  // no protocol: the destination came with the socket
    };

    Relay io;        // until `relay`, io.to_up holds what the client has sent
    Phase phase{Phase::greet};
    Kind kind{Kind::unknown};
    std::string host;
    std::uint16_t port{0};
    ::mud::OwnedFd lookup;
    std::vector<Address> addresses;   // filtered; next_address is the first not yet tried
    std::size_t next_address{0};
    Clock::time_point deadline{}, attempt_deadline{};
    int client_at{-1}, up_at{-1}, lookup_at{-1};   // this tick's poll slots, -1 for none

    [[nodiscard]] bool dialling() const { return phase == Phase::resolve || phase == Phase::connect; }
    [[nodiscard]] bool reading_head() const { return phase == Phase::greet || phase == Phase::request; }
    void close() {
        io = Relay{};
        lookup.reset();
        phase = Phase::done;
    }
};

void set_nonblocking(int fd) {
    const int fl = ::fcntl(fd, F_GETFL, 0);
    if (fl >= 0) ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

// Tell the client `reply`, after anything already queued for it, and end the connection.
void conn_end(Conn& c, std::string_view reply) {
    c.io.to_client += reply;
    c.io.write_client();
    c.close();
}

enum class Failure : std::uint8_t { refused, unreachable };   // by the sandbox; by the network

void conn_fail(Conn& c, Failure why, ProxyState& st) {
    const bool refused = why == Failure::refused;
    if (refused) st.refused.fetch_add(1, std::memory_order_relaxed);
    switch (c.kind) {
        case Conn::Kind::socks: {
            // 0x02 = not allowed by ruleset, 0x05 = connection refused.
            const char rep[10] = {'\x05', refused ? '\x02' : '\x05', '\x00', '\x01', 0, 0, 0, 0, 0, 0};
            return conn_end(c, {rep, sizeof rep});
        }
        case Conn::Kind::tunnel:
        case Conn::Kind::forward:
            return conn_end(c, refused
                ? "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n"
                  "X-Jibe-Sandbox: host or address refused by the sandbox proxy\r\n\r\n"
                : "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\n\r\n");
        case Conn::Kind::unknown:
        case Conn::Kind::redirected: return conn_end(c, {});
    }
}

// Start connecting to the next address that accepts an attempt.
void conn_dial_next(Conn& c, ProxyState& st, Clock::time_point now) {
    while (c.next_address < c.addresses.size()) {
        const Address& a = c.addresses[c.next_address++];
        ::mud::OwnedFd s{::socket(a.ss.ss_family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0)};
        if (!s.valid()) continue;
        if (::connect(s.get(), reinterpret_cast<const sockaddr*>(&a.ss), a.len) != 0 && errno != EINPROGRESS) continue;
        c.io.up = std::move(s);
        c.phase = Conn::Phase::connect;
        c.attempt_deadline = c.next_address < c.addresses.size() ? std::min(now + kAttemptTimeout, c.deadline) : c.deadline;
        return;
    }
    conn_fail(c, Failure::unreachable, st);
}

// The addresses of c.host are known: drop the ones the guest may not reach, dial the rest.
// The dial uses the SAME sockaddr the filter checked, so there is no window
// in which a second lookup could return a different answer.
void conn_resolved(Conn& c, std::span<const Address> found, ProxyState& st, Clock::time_point now) {
    c.lookup.reset();
    for (const Address& a : found) {
        char txt[INET6_ADDRSTRLEN]{};
        const void* src = a.ss.ss_family == AF_INET
            ? static_cast<const void*>(&reinterpret_cast<const sockaddr_in*>(&a.ss)->sin_addr)
            : static_cast<const void*>(&reinterpret_cast<const sockaddr_in6*>(&a.ss)->sin6_addr);
        if (!::inet_ntop(a.ss.ss_family, src, txt, sizeof txt)) continue;
        if (is_blocked_address(txt))
            AGT_LOG(Tool, Warn, "sandbox.proxy.refused", "host={} addr={} port={}", c.host, txt, c.port);
        else
            c.addresses.push_back(a);
    }
    if (c.addresses.empty() && !found.empty()) return conn_fail(c, Failure::refused, st);
    conn_dial_next(c, st, now);
}

void conn_dial(Conn& c, std::string host, std::uint16_t port, ProxyState& st, Clock::time_point now) {
    c.host = std::move(host);
    c.port = port;
    c.deadline = now + kDialTimeout;
    // An address needs no lookup, so it never waits for one.
    Answer literal{};
    if (const std::size_t n = resolve(c.host, port, AI_NUMERICHOST, literal); n > 0)
        return conn_resolved(c, std::span{literal}.first(n), st, now);
    c.phase = Conn::Phase::resolve;
}

// Read the client's request as far as the bytes it has sent allow.
void conn_read_head(Conn& c, ProxyState& st, Clock::time_point now) {
    std::string& in = c.io.to_up;
    if (c.kind == Conn::Kind::unknown) {
        if (in.empty()) return;
        if (static_cast<unsigned char>(in[0]) == 0x05) {
            c.kind = Conn::Kind::socks;
        } else {
            c.kind = Conn::Kind::forward;        // until the head says CONNECT
            c.phase = Conn::Phase::request;      // HTTP has no greeting
        }
    }

    if (c.phase == Conn::Phase::greet) {
        const auto g = parse_socks5_greeting(in);
        if (g.need_more) return;
        if (!g.ok || !g.no_auth) return conn_end(c, "\x05\xff");   // no acceptable method
        c.io.to_client.append("\x05\x00", 2);
        in.erase(0, g.consumed);
        c.phase = Conn::Phase::request;
    }

    Target target;
    if (c.kind == Conn::Kind::socks) {
        auto r = parse_socks5_request(in);
        if (r.target.need_more) return;
        const auto fail = [&](char code) {
            const char rep[10] = {'\x05', code, '\x00', '\x01', 0, 0, 0, 0, 0, 0};
            conn_end(c, {rep, sizeof rep});
        };
        if (!r.target.ok) return fail('\x08');   // address type / malformed
        if (r.cmd != 0x01) return fail('\x07');  // CONNECT only
        // Drop the request itself: everything after it is the client's
        // own payload, and relaying the request bytes upstream corrupts
        // the stream (TLS fails with a version error).
        in.erase(0, r.consumed);
        target = std::move(r.target);
    } else {
        auto h = parse_http_request(in);
        if (h.target.need_more) return;
        if (!h.target.ok) return conn_end(c, "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n");
        if (h.connect) {
            // The tunnel starts after the whole head, which may arrive in pieces.
            const auto end = in.find("\r\n\r\n");
            if (end == std::string::npos) return;
            in.erase(0, end + 4);
            c.kind = Conn::Kind::tunnel;
        }
        target = std::move(h.target);
    }

    // The NAME allowlist first, on the name the guest asked for: the address
    // filter in conn_resolved still runs after it, so an allowed name that
    // resolves to 10.0.0.1 is refused all the same.
    if (!host_allowed(target.host, st.allow_hosts)) {
        AGT_LOG(Tool, Warn, "sandbox.proxy.refused", "host={} port={} reason=not-allowlisted",
                target.host, target.port);
        return conn_fail(c, Failure::refused, st);
    }
    conn_dial(c, std::move(target.host), target.port, st, now);
}

// The dial's own events: a lookup's answer, an address that answered, or time running out.
void conn_step_dial(Conn& c, short lookup_ev, short up_ev, const State& st, Clock::time_point now) {
    if (now >= c.deadline) return conn_fail(c, Failure::unreachable, *st);
    if (c.phase == Conn::Phase::resolve) {
        if (!c.lookup.valid()) {
            if (st->lookups.load(std::memory_order_relaxed) < kMaxLookups) c.lookup = start_lookup(st, c.host, c.port);
        } else if (lookup_ev != 0) {
            Answer found{};
            const ssize_t n = ::recv(c.lookup.get(), found.data(), sizeof found, 0);
            conn_resolved(c, std::span{found}.first(n > 0 ? static_cast<std::size_t>(n) / sizeof(Address) : 0), *st, now);
        }
        return;
    }
    if (up_ev == 0) {
        if (now >= c.attempt_deadline) conn_dial_next(c, *st, now);
        return;
    }
    int err = 0;
    socklen_t len = sizeof err;
    if (::getsockopt(c.io.up.get(), SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err != 0) return conn_dial_next(c, *st, now);
    switch (c.kind) {
        case Conn::Kind::socks: c.io.to_client.append("\x05\x00\x00\x01\x00\x00\x00\x00\x00\x00", 10); break;
        case Conn::Kind::tunnel: c.io.to_client += "HTTP/1.1 200 Connection established\r\n\r\n"; break;
        case Conn::Kind::unknown:
        case Conn::Kind::forward:
        case Conn::Kind::redirected: break;
    }
    c.phase = Conn::Phase::relay;
}

void conn_step(Conn& c, short client_ev, short up_ev, short lookup_ev, const State& st, Clock::time_point now) {
    if (c.phase == Conn::Phase::done) return;
    if (c.phase != Conn::Phase::relay) {
        c.io.read_client(client_ev);
        if (c.reading_head()) {
            conn_read_head(c, *st, now);
            // A client that hung up before finishing its request has nothing more to
            // say; one whose head does not fit the buffer never will.
            if (c.reading_head() && (!c.io.client_open || c.io.to_up.size() >= Relay::kBuffer)) return c.close();
        }
        if (c.dialling()) conn_step_dial(c, lookup_ev, up_ev, st, now);
        if (c.phase == Conn::Phase::done) return;
        if (c.phase != Conn::Phase::relay) return c.io.write_client();   // the SOCKS greeting's answer
        up_ev = 0;   // it belonged to the connect
    }
    if (c.io.step(client_ev, up_ev) || !c.io.half_closed()) c.deadline = now + kHalfClosedTimeout;
    if (c.io.finished() || now >= c.deadline) c.close();
}

// A connection to the host's resolver, made directly: it is usually on the
// host's loopback (systemd-resolved's stub), which the address filter refuses.
int dial_resolver_udp(const ProxyState& st) {
    if (st.resolver.ss_family == 0) return -1;
    const int s = ::socket(st.resolver.ss_family, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (s < 0) return -1;
    if (::connect(s, reinterpret_cast<const sockaddr*>(&st.resolver), st.resolver_len) == 0) return s;
    ::close(s);
    return -1;
}

// A redirected connection: where it was going decides it. DNS goes to the
// host resolver; anything else must be an allowed port on a public address,
// dialled with the same filter as the proxy's.
void conn_open_redirected(Conn& c, bool six, ProxyState& st, Clock::time_point now) {
    c.kind = Conn::Kind::redirected;
    sockaddr_in6 orig{};   // large enough for either family; the port sits at the same offset
    socklen_t len = sizeof orig;
    if (::getsockopt(c.io.client.get(), six ? SOL_IPV6 : SOL_IP, 80 /* (IP6T_)SO_ORIGINAL_DST */, &orig, &len) != 0)
        return c.close();
    char ip[INET6_ADDRSTRLEN] = {};
    const void* src = six ? static_cast<const void*>(&orig.sin6_addr)
                          : static_cast<const void*>(&reinterpret_cast<const sockaddr_in*>(&orig)->sin_addr);
    ::inet_ntop(six ? AF_INET6 : AF_INET, src, ip, sizeof ip);
    const std::uint16_t port = ntohs(orig.sin6_port);
    if (std::find(st.allow_ports.begin(), st.allow_ports.end(), port) == st.allow_ports.end()) {
        AGT_LOG(Tool, Warn, "sandbox.proxy.refused", "addr={} port={} reason=port-not-allowed", ip, port);
        return conn_fail(c, Failure::refused, st);
    }
    if (port != 53) return conn_dial(c, ip, port, st, now);
    c.deadline = now + kDialTimeout;
    if (st.resolver.ss_family != 0) c.addresses.push_back({st.resolver, st.resolver_len});
    conn_dial_next(c, st, now);
}

// One DNS query waiting for the resolver: its reply goes back through `via`
// to `from`, as if the server the guest asked had answered.
struct DnsQuery {
    int up{-1};
    int via{-1};
    sockaddr_storage from{};
    socklen_t from_len{};
    Clock::time_point deadline{};
    int at{-1};   // this tick's poll slot
};

// Non-blocking write of everything the socket takes; the rest stays queued. false = it takes no more, ever.
bool flush(int fd, std::string& out) {
    std::size_t off = 0;
    bool open = true;
    while (off < out.size()) {
        const ssize_t w = ::send(fd, out.data() + off, out.size() - off, MSG_NOSIGNAL);
        if (w > 0) { off += static_cast<std::size_t>(w); continue; }
        if (w < 0 && errno == EINTR) continue;
        open = w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
        break;
    }
    out.erase(0, off);
    return open;
}

}  // namespace

short Relay::client_events() const noexcept {
    return static_cast<short>((client_open && to_up.size() < kBuffer ? POLLIN : 0) | (to_client.empty() ? 0 : POLLOUT));
}

short Relay::up_events() const noexcept {
    return static_cast<short>((up_open && to_client.size() < kBuffer ? POLLIN : 0) | (to_up.empty() ? 0 : POLLOUT));
}

void Relay::read_client(short events) {
    if (client_open && (events & (POLLIN | POLLHUP | POLLERR))) client_open = read_available(client.get(), to_up, kBuffer);
}

void Relay::write_client() {
    if (!flush(client.get(), to_client)) client_gone_ = true;
}

bool Relay::step(short client_ev, short up_ev) {
    const auto queued = [&] { return to_up.size() + to_client.size(); };
    const auto before = queued();
    read_client(client_ev);
    if (up_open && (up_ev & (POLLIN | POLLHUP | POLLERR))) up_open = read_available(up.get(), to_client, kBuffer);
    const auto filled = queued();
    if (!flush(up.get(), to_up)) {   // the server reads no more; its answer may still be coming
        to_up.clear();
        client_open = false;
    }
    write_client();
    if (!client_open && to_up.empty() && !std::exchange(up_shut_, true)) ::shutdown(up.get(), SHUT_WR);
    if (!up_open && to_client.empty() && !std::exchange(client_shut_, true)) ::shutdown(client.get(), SHUT_WR);
    return filled != before || queued() != filled;
}

struct Proxy::Impl {
    // ProxyState holds atomics, so it is built in place from its fields.
    template <class... A>
    explicit Impl(A&&... fields) : st(::maya::co_owned<ProxyState>::make(std::forward<A>(fields)...)) {}
    ::maya::co_owned<ProxyState> st;
    ::jibe::util::WorkerGroup group{"sandbox.netproxy"};

    // Closing the listener wakes the poll at once; the rest close with it.
    void close_sockets() noexcept {
        for (auto* a : {&st->listen_fd, &st->listen6_fd, &st->dns_fd, &st->dns6_fd}) {
            const int fd = a->exchange(-1, std::memory_order_relaxed);
            if (fd < 0) continue;
            ::shutdown(fd, SHUT_RDWR);
            ::close(fd);
        }
    }
};

Proxy::~Proxy() {
    // The group joins in its own destructor, which is the barrier that makes
    // the connection jobs' use of ProxyState safe. stop(cap) is the explicit
    // path; this is the backstop for an owner that forgot.
    if (impl_) impl_->close_sockets();
    delete impl_;
    impl_ = nullptr;
}

bool Proxy::start(int listen_fd, std::vector<std::string> allow_hosts) {
    if (listen_fd < 0) return false;
    if (impl_) { ::close(listen_fd); return false; }
    // Canonicalise ONCE, through the same normaliser the settings pane uses:
    // a hand-edited settings.json entry ("https://GitHub.com/", ".npmjs.org")
    // means what it would have meant typed into the pane.
    //
    // FAIL CLOSED on a list that normalises to nothing: the user asked for a
    // restriction, and every entry being invalid must not silently widen it
    // to "any host". A placeholder no name can match keeps the list non-empty.
    std::vector<std::string> canon;
    for (const auto& raw : allow_hosts) {
        auto ne = normalize_host_entry(raw);
        if (!ne.value.empty()) canon.push_back(std::move(ne.value));
        else AGT_LOG(Tool, Warn, "sandbox.proxy.bad_host_entry", "entry={} why={}", raw, ne.why);
    }
    if (!allow_hosts.empty() && canon.empty()) canon.emplace_back("invalid.");
    impl_ = new Impl{std::move(canon), std::vector<std::uint16_t>{}, false, sockaddr_storage{}, socklen_t{0}};
    // The listener arrives BLOCKING: mudbin's setup creates it without
    // SOCK_NONBLOCK, and the accept loop below drains it until EAGAIN. On a
    // blocking listener that second accept4 never returns, so the proxy
    // stalls after its first connection and every later request times out.
    // (Found exactly that way.)
    set_nonblocking(listen_fd);
    impl_->st->listen_fd.store(listen_fd, std::memory_order_relaxed);
    impl_->st->live.store(true, std::memory_order_relaxed);
    run();
    return true;
}

bool Proxy::start_redirected(Redirected fds, std::vector<std::uint16_t> allow_ports, const std::string& resolver) {
    const int all[4] = {fds.tcp4, fds.tcp6, fds.dns4, fds.dns6};
    if (fds.tcp4 < 0 || impl_) {
        for (int fd : all) if (fd >= 0) ::close(fd);
        return false;
    }
    sockaddr_storage ss{};
    socklen_t len = 0;
    if (auto* a4 = reinterpret_cast<sockaddr_in*>(&ss); ::inet_pton(AF_INET, resolver.c_str(), &a4->sin_addr) == 1) {
        a4->sin_family = AF_INET;
        a4->sin_port = htons(53);
        len = sizeof *a4;
    } else if (auto* a6 = reinterpret_cast<sockaddr_in6*>(&ss); ::inet_pton(AF_INET6, resolver.c_str(), &a6->sin6_addr) == 1) {
        a6->sin6_family = AF_INET6;
        a6->sin6_port = htons(53);
        len = sizeof *a6;
    } else {
        AGT_LOG(Tool, Warn, "sandbox.proxy.no_resolver", "resolver={}", resolver);
        ss = {};
    }
    impl_ = new Impl{std::vector<std::string>{}, std::move(allow_ports), true, ss, len};
    for (int fd : all) if (fd >= 0) set_nonblocking(fd);
    impl_->st->listen_fd.store(fds.tcp4, std::memory_order_relaxed);
    impl_->st->listen6_fd.store(fds.tcp6, std::memory_order_relaxed);
    impl_->st->dns_fd.store(fds.dns4, std::memory_order_relaxed);
    impl_->st->dns6_fd.store(fds.dns6, std::memory_order_relaxed);
    impl_->st->live.store(true, std::memory_order_relaxed);
    run();
    return true;
}

void Proxy::run() {
    // ONE job, and ONE poll inside it, covering the listener and every live
    // connection. See the Conn comment: a blocking handler per connection
    // made `npm install` serialise its fetches behind each other.
    impl_->group.post(
        [](const maya::unlocked&, std::stop_token stop, ::maya::co_owned<ProxyState> st) {
            std::vector<Conn> conns;
            std::vector<DnsQuery> queries;
            std::vector<pollfd> fds;
            const auto watch = [&](int fd, short events) {
                fds.push_back(pollfd{fd, events, 0});
                return static_cast<int>(fds.size()) - 1;
            };
            // What poll said about a slot; one opened since the poll (-1) has heard nothing.
            const auto events_at = [&](int slot) -> short {
                return slot < 0 ? short{0} : fds[static_cast<std::size_t>(slot)].revents;
            };
            while (!stop.stop_requested()) {
                const int lfd = st->listen_fd.load(std::memory_order_relaxed);
                if (lfd < 0) break;
                const int l6 = st->listen6_fd.load(std::memory_order_relaxed);
                const int d4 = st->dns_fd.load(std::memory_order_relaxed);
                const int d6 = st->dns6_fd.load(std::memory_order_relaxed);

                fds.clear();
                const int lfd_at = watch(lfd, POLLIN);
                const int l6_at = l6 >= 0 ? watch(l6, POLLIN) : -1;
                const int d4_at = d4 >= 0 ? watch(d4, POLLIN) : -1;
                const int d6_at = d6 >= 0 ? watch(d6, POLLIN) : -1;
                for (auto& q : queries) q.at = watch(q.up, POLLIN);
                for (auto& c : conns) {
                    // A socket with nothing to wait for is left out: poll reports a hangup
                    // even when asked for nothing, and the loop would spin on it.
                    const short cev = c.io.client_events();
                    const short uev = c.phase == Conn::Phase::connect ? short{POLLOUT}
                                    : c.phase == Conn::Phase::relay ? c.io.up_events() : short{0};
                    c.client_at = cev != 0 ? watch(c.io.client.get(), cev) : -1;
                    c.up_at = uev != 0 ? watch(c.io.up.get(), uev) : -1;
                    c.lookup_at = c.lookup.valid() ? watch(c.lookup.get(), POLLIN) : -1;
                }

                // The timeout is also how often deadlines and a stop request are looked at.
                if (::poll(fds.data(), fds.size(), 300) < 0) {
                    if (errno == EINTR) continue;
                    break;
                }
                const auto now = Clock::now();

                // The listeners first, so a new connection does not wait a
                // tick behind the existing ones.
                if (events_at(lfd_at) & (POLLERR | POLLNVAL)) break;
                for (const auto& [l, at] : {std::pair{lfd, lfd_at}, std::pair{l6, l6_at}}) {
                    if (!(events_at(at) & POLLIN)) continue;
                    for (;;) {
                        ::mud::OwnedFd client{::accept4(l, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK)};
                        if (!client.valid()) break;   // EAGAIN: drained
                        st->served.fetch_add(1, std::memory_order_relaxed);
                        if (conns.size() >= 256) continue;   // a cap, not a policy
                        Conn& nc = conns.emplace_back();
                        nc.io.client = std::move(client);
                        if (st->redirected) conn_open_redirected(nc, l == l6, *st, now);
                    }
                }

                // DNS: each query goes to the host resolver on its own socket,
                // and its reply back through the socket it came in on.
                for (const auto& [d, at] : {std::pair{d4, d4_at}, std::pair{d6, d6_at}}) {
                    if (!(events_at(at) & POLLIN)) continue;
                    for (;;) {
                        char q[4096];
                        DnsQuery dq;
                        dq.via = d;
                        dq.from_len = sizeof dq.from;
                        const ssize_t n = ::recvfrom(d, q, sizeof q, 0, reinterpret_cast<sockaddr*>(&dq.from), &dq.from_len);
                        if (n <= 0) break;   // EAGAIN: drained
                        if (queries.size() >= 256) continue;   // a cap, not a policy
                        dq.up = dial_resolver_udp(*st);
                        if (dq.up < 0) continue;
                        if (::send(dq.up, q, static_cast<std::size_t>(n), 0) != n) {
                            ::close(dq.up);
                            continue;
                        }
                        dq.deadline = now + std::chrono::seconds{5};
                        queries.push_back(dq);
                    }
                }
                for (auto& q : queries) {
                    if (events_at(q.at) != 0) {
                        char a[65536];
                        const ssize_t n = ::recv(q.up, a, sizeof a, 0);
                        if (n > 0)
                            (void)::sendto(q.via, a, static_cast<std::size_t>(n), 0,
                                           reinterpret_cast<const sockaddr*>(&q.from), q.from_len);
                        q.deadline = now;   // answered (or failed): done
                    }
                    if (now >= q.deadline) { ::close(q.up); q.up = -1; }
                }
                std::erase_if(queries, [](const DnsQuery& q) { return q.up < 0; });

                for (auto& c : conns)
                    conn_step(c, events_at(c.client_at), events_at(c.up_at), events_at(c.lookup_at), st, now);
                std::erase_if(conns, [](const Conn& c) { return c.phase == Conn::Phase::done; });
            }
            for (auto& q : queries) ::close(q.up);
            st->live.store(false, std::memory_order_relaxed);
        },
        impl_->st);
}

void Proxy::stop(const maya::unlocked& cap) noexcept {
    if (!impl_) return;
    // Closing the listener wakes the accept poll immediately, rather than
    // waiting out its 300 ms tick.
    impl_->close_sockets();
    impl_->group.stop(cap);
    impl_->st->live.store(false, std::memory_order_relaxed);
}

bool Proxy::running() const noexcept {
    return impl_ && impl_->st->live.load(std::memory_order_relaxed);
}
std::uint64_t Proxy::refused() const noexcept {
    return impl_ ? impl_->st->refused.load(std::memory_order_relaxed) : 0;
}
std::uint64_t Proxy::served() const noexcept {
    return impl_ ? impl_->st->served.load(std::memory_order_relaxed) : 0;
}

}  // namespace jibe::tools::util::sandbox::netproxy

#endif  // !JIBE_NETPROXY_PARSERS_ONLY
