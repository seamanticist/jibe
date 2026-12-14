// xibe/util/url.hpp — the ONE parser for the http(s) URLs xibe dials.
//
// There used to be eight hand-rolled copies (auth, MCP HTTP transport, MCP
// OAuth, the tools bridge, Copilot, embeddings, ...). Each split the authority
// at the FIRST ':' and read the port with std::stoi/stoul, so between them:
//
//   * "https://h:70000/" became port 4464 in one copy (uint16 wrap, no range
//     check) and port 0 was accepted;
//   * "h:443abc" and "h:443@evil" parsed as port 443 (sto* stop at junk);
//   * an IPv6 literal "[::1]:8080" became host "[" in five of them;
//   * "https://h?x=1" put the query inside the host name.
//
// parse_url fixes all of these in one place and reports WHY a URL was refused.
// Header-only and allocation-light: it runs on config load and per request.
#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include "xibe/util/parse_num.hpp"

namespace xibe::util {

struct Url {
    std::string   scheme;              // "http" | "https" (lowercased)
    std::string   host;                // lowercased; IPv6 literal WITHOUT brackets
    std::uint16_t port = 0;            // explicit, else the scheme default
    bool          port_explicit = false;
    bool          ipv6 = false;        // host is an IPv6 literal
    std::string   path = "/";          // path + "?query"; fragment dropped; starts with '/'

    [[nodiscard]] bool tls() const noexcept { return scheme == "https"; }

    // The host as it appears in a URL or Host header: brackets back on an
    // IPv6 literal, ":port" only when one was written.
    [[nodiscard]] std::string authority() const {
        std::string a = ipv6 ? "[" + host + "]" : host;
        if (port_explicit) a += ":" + std::to_string(port);
        return a;
    }
};

enum class UrlError : std::uint8_t {
    UnsupportedScheme,   // not http:// or https:// (or not the one required)
    Userinfo,            // "user:pass@host": credentials don't belong in a URL we dial
    EmptyHost,
    BadHost,             // control chars, spaces, unbalanced IPv6 brackets, ...
    BadPort,             // not 1..65535, or junk after the digits
};

[[nodiscard]] constexpr std::string_view describe(UrlError e) noexcept {
    switch (e) {
        case UrlError::UnsupportedScheme: return "unsupported scheme (expected http:// or https://)";
        case UrlError::Userinfo:          return "credentials in the URL are not supported";
        case UrlError::EmptyHost:         return "empty host";
        case UrlError::BadHost:           return "malformed host";
        case UrlError::BadPort:           return "port must be a number from 1 to 65535";
    }
    return "malformed URL";
}

enum class SchemePolicy : std::uint8_t { HttpOrHttps, HttpsOnly };

namespace url_detail {

[[nodiscard]] constexpr char lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

[[nodiscard]] constexpr bool istarts_with(std::string_view s, std::string_view p) noexcept {
    if (s.size() < p.size()) return false;
    for (std::size_t i = 0; i < p.size(); ++i)
        if (lower(s[i]) != p[i]) return false;
    return true;
}

// reg-name / IPv4: unreserved + pct-encoded + the sub-delims a hostname can
// actually carry. Anything else (space, control, '\', '<', ...) is refused
// rather than handed to DNS, SNI and the Host header.
[[nodiscard]] constexpr bool host_char(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
        || c == '-' || c == '.' || c == '_' || c == '~' || c == '%';
}

[[nodiscard]] constexpr bool ipv6_char(char c) noexcept {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')
        || c == ':' || c == '.';
}

}  // namespace url_detail

[[nodiscard]] inline std::expected<Url, UrlError>
parse_url(std::string_view s, SchemePolicy policy = SchemePolicy::HttpOrHttps) {
    using namespace url_detail;
    Url u;
    if (istarts_with(s, "https://")) {
        u.scheme = "https"; u.port = 443; s.remove_prefix(8);
    } else if (policy == SchemePolicy::HttpOrHttps && istarts_with(s, "http://")) {
        u.scheme = "http";  u.port = 80;  s.remove_prefix(7);
    } else {
        return std::unexpected(UrlError::UnsupportedScheme);
    }

    // The authority ends at the first '/', '?' or '#'.
    const auto auth_end = s.find_first_of("/?#");
    std::string_view authority = s.substr(0, auth_end);
    std::string_view rest = auth_end == std::string_view::npos ? std::string_view{} : s.substr(auth_end);

    if (authority.find('@') != std::string_view::npos)
        return std::unexpected(UrlError::Userinfo);

    std::string_view host;
    std::string_view port_text;
    bool has_port = false;
    if (!authority.empty() && authority.front() == '[') {
        const auto close = authority.find(']');
        if (close == std::string_view::npos) return std::unexpected(UrlError::BadHost);
        host = authority.substr(1, close - 1);
        const auto after = authority.substr(close + 1);
        if (!after.empty()) {
            if (after.front() != ':') return std::unexpected(UrlError::BadHost);
            port_text = after.substr(1);
            has_port = true;
        }
        u.ipv6 = true;
        // Address part: hex, ':' and '.'; after '%' a zone id, which is an
        // interface NAME ("%25eth0"), so ordinary host characters.
        bool in_zone = false;
        for (char c : host) {
            if (c == '%') in_zone = true;
            if (!(in_zone ? host_char(c) : ipv6_char(c))) return std::unexpected(UrlError::BadHost);
        }
    } else {
        const auto colon = authority.find(':');
        host = authority.substr(0, colon);
        if (colon != std::string_view::npos) {
            port_text = authority.substr(colon + 1);
            has_port = true;
        }
        for (char c : host)
            if (!host_char(c)) return std::unexpected(UrlError::BadHost);
    }
    if (host.empty()) return std::unexpected(UrlError::EmptyHost);

    if (has_port) {
        const auto p = parse_port(port_text);
        if (!p || port_text.empty() || port_text.front() == '+' || port_text.front() == ' ')
            return std::unexpected(UrlError::BadPort);
        u.port = *p;
        u.port_explicit = true;
    }

    u.host.reserve(host.size());
    for (char c : host) u.host.push_back(lower(c));

    // Path + query; the fragment never goes on the wire.
    if (const auto hash = rest.find('#'); hash != std::string_view::npos) rest = rest.substr(0, hash);
    if (rest.empty())              u.path = "/";
    else if (rest.front() == '?')  u.path = "/" + std::string{rest};
    else                           u.path = std::string{rest};
    return u;
}

}  // namespace xibe::util
