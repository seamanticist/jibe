// url_parse_test.cpp — util::parse_url and util::parse_num.
//
// parse_url replaced eight hand-rolled URL splitters. Each case below is a
// shape at least one of them got wrong (see url.hpp's header comment).
#include <string>

#include "agentty/util/parse_num.hpp"
#include "agentty/util/url.hpp"
#include "agtest.hpp"

using agentty::util::parse_url;
using agentty::util::parse_num;
using agentty::util::parse_port;
using agentty::util::env_num;
using agentty::util::SchemePolicy;
using agentty::util::UrlError;

TEST_CASE("parse_url: the plain shapes") {
    auto u = parse_url("https://api.example.com/v1/chat?x=1#frag");
    REQUIRE(u);
    CHECK(u->scheme == "https");
    CHECK(u->tls());
    CHECK(u->host == "api.example.com");
    CHECK(u->port == 443);
    CHECK_FALSE(u->port_explicit);
    CHECK(u->path == "/v1/chat?x=1");   // fragment never goes on the wire

    u = parse_url("http://localhost:8080");
    REQUIRE(u);
    CHECK_FALSE(u->tls());
    CHECK(u->port == 8080);
    CHECK(u->path == "/");
    CHECK(u->authority() == "localhost:8080");

    u = parse_url("HTTPS://API.Example.COM");
    REQUIRE(u);
    CHECK(u->host == "api.example.com");   // scheme and host are case-insensitive
}

TEST_CASE("parse_url: ports are 1..65535 and nothing else") {
    CHECK(parse_url("https://h:70000/").error() == UrlError::BadPort);   // used to wrap to 4464
    CHECK(parse_url("https://h:0/").error() == UrlError::BadPort);
    CHECK(parse_url("https://h:443abc/").error() == UrlError::BadPort);  // stoi read 443
    CHECK(parse_url("https://h:/").error() == UrlError::BadPort);
    CHECK(parse_url("https://h:+443/").error() == UrlError::BadPort);
    CHECK(parse_url("https://h:65535/")->port == 65535);
}

TEST_CASE("parse_url: IPv6 literals keep their colons") {
    auto u = parse_url("http://[::1]:8080/mcp");
    REQUIRE(u);
    CHECK(u->ipv6);
    CHECK(u->host == "::1");   // used to be "["
    CHECK(u->port == 8080);
    CHECK(u->authority() == "[::1]:8080");

    u = parse_url("https://[fe80::1%25eth0]/");
    REQUIRE(u);
    CHECK(u->host == "fe80::1%25eth0");
    CHECK(u->port == 443);

    CHECK(parse_url("https://[::1/").error() == UrlError::BadHost);
    CHECK(parse_url("https://[::1]x/").error() == UrlError::BadHost);
    CHECK(parse_url("https://[zz::1]/").error() == UrlError::BadHost);
}

TEST_CASE("parse_url: refused shapes say why") {
    CHECK(parse_url("ftp://h/").error() == UrlError::UnsupportedScheme);
    CHECK(parse_url("h/x").error() == UrlError::UnsupportedScheme);
    CHECK(parse_url("http://h/", SchemePolicy::HttpsOnly).error() == UrlError::UnsupportedScheme);
    CHECK(parse_url("https://user:pw@h/").error() == UrlError::Userinfo);
    CHECK(parse_url("https://evil.com:443@127.0.0.1/").error() == UrlError::Userinfo);
    CHECK(parse_url("https:///x").error() == UrlError::EmptyHost);
    CHECK(parse_url("https://:443/").error() == UrlError::EmptyHost);
    CHECK(parse_url("https://bad host/").error() == UrlError::BadHost);
    CHECK(parse_url("https://h\\x/").error() == UrlError::BadHost);
}

TEST_CASE("parse_url: a query with no path is a query, not part of the host") {
    auto u = parse_url("https://h?x=1");
    REQUIRE(u);
    CHECK(u->host == "h");
    CHECK(u->path == "/?x=1");
}

TEST_CASE("parse_num: whole-string, locale-free, never throws") {
    CHECK(parse_num<int>("42") == 42);
    CHECK(parse_num<int>("  -7 ") == -7);
    CHECK_FALSE(parse_num<int>("7abc"));
    CHECK_FALSE(parse_num<int>("1e3"));
    CHECK_FALSE(parse_num<int>("99999999999"));
    CHECK_FALSE(parse_num<unsigned>("-1"));
    CHECK(parse_num<double>("0.25") == 0.25);
    CHECK(parse_num<double>("1e-3") == 1e-3);
    CHECK_FALSE(parse_num<double>("0,25"));   // never a locale's decimal comma
    CHECK_FALSE(parse_num<double>("nan"));
    CHECK_FALSE(parse_num<double>("inf"));
    CHECK_FALSE(parse_num<double>("1.5x"));
    CHECK(parse_num<std::uint64_t>("deadBEEF", 16) == 0xdeadbeefull);
    CHECK(parse_port("8080") == 8080);
    CHECK_FALSE(parse_port("70000"));
}

TEST_CASE("env_num: default when unset or junk, clamp when out of range") {
    const char* k = "AGENTTY_TEST_ENV_NUM";
#if defined(_WIN32)
    _putenv_s(k, "");
#else
    unsetenv(k);
#endif
    CHECK(env_num<int>(k, 5, 1, 10) == 5);
#if defined(_WIN32)
    _putenv_s(k, "junk");
#else
    setenv(k, "junk", 1);
#endif
    CHECK(env_num<int>(k, 5, 1, 10) == 5);
#if defined(_WIN32)
    _putenv_s(k, "99");
#else
    setenv(k, "99", 1);
#endif
    CHECK(env_num<int>(k, 5, 1, 10) == 10);
#if defined(_WIN32)
    _putenv_s(k, "");
#else
    unsetenv(k);
#endif
}
