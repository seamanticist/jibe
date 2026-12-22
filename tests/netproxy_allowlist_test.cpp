// The sandbox proxy's host allowlist: the pure name matcher, pinned case by
// case. The proxy enforces it on the name the guest ASKED for, before it
// resolves anything, so every rule here is the whole rule -- there is no DNS
// step behind it that could rescue a wrong match.
#include "agtest.hpp"

#include "jibe/tool/util/sandbox_netproxy.hpp"

#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <string>
#include <thread>
#include <vector>

namespace np = jibe::tools::util::sandbox::netproxy;

TEST_CASE("netproxy: an empty allowlist narrows nothing") {
    const std::vector<std::string> none;
    CHECK(np::host_allowed("github.com", none));
    CHECK(np::host_allowed("anything.example", none));
    // literals too: with no list the ADDRESS filter is the only rule, and it
    // runs after this one.
    CHECK(np::host_allowed("1.1.1.1", none));
}

TEST_CASE("netproxy: exact entries match exactly that name") {
    const std::vector<std::string> l{"github.com"};
    CHECK(np::host_allowed("github.com", l));
    CHECK(np::host_allowed("GitHub.COM", l));           // DNS is case-blind
    CHECK(np::host_allowed("github.com.", l));          // FQDN trailing dot
    CHECK_FALSE(np::host_allowed("api.github.com", l)); // no implied subdomains
    CHECK_FALSE(np::host_allowed("github.com.evil.io", l));
    CHECK_FALSE(np::host_allowed("evilgithub.com", l));
    CHECK_FALSE(np::host_allowed("", l));
}

TEST_CASE("netproxy: *.x matches strictly under x, not x, not lookalikes") {
    const std::vector<std::string> l{"*.githubusercontent.com"};
    CHECK(np::host_allowed("raw.githubusercontent.com", l));
    CHECK(np::host_allowed("a.b.githubusercontent.com", l));
    CHECK(np::host_allowed("RAW.GithubUserContent.com", l));
    // the apex is NOT included: say both if you mean both.
    CHECK_FALSE(np::host_allowed("githubusercontent.com", l));
    // the leading dot is what makes it a label boundary.
    CHECK_FALSE(np::host_allowed("evilgithubusercontent.com", l));
    CHECK_FALSE(np::host_allowed("githubusercontent.com.evil.io", l));
}

TEST_CASE("netproxy: IP literals are refused whenever a list is set") {
    // an allowlist of NAMES cannot vouch for an address, and letting literals
    // through would make every name rule bypassable with `curl 140.82.x.x`.
    const std::vector<std::string> l{"github.com", "*.github.com"};
    CHECK_FALSE(np::host_allowed("140.82.112.3", l));
    CHECK_FALSE(np::host_allowed("2606:50c0:8000::153", l));
    CHECK_FALSE(np::host_allowed("[2606:50c0:8000::153]", l));
    CHECK_FALSE(np::host_allowed("127.0.0.1", l));
    // even when someone lists one: the entry is a name rule, and a literal
    // host never takes the name path.
    const std::vector<std::string> lit{"1.1.1.1"};
    CHECK_FALSE(np::host_allowed("1.1.1.1", lit));
}

TEST_CASE("netproxy: several entries are a union") {
    const std::vector<std::string> l{"github.com", "*.github.com", "registry.npmjs.org", "pypi.org."};
    CHECK(np::host_allowed("github.com", l));
    CHECK(np::host_allowed("api.github.com", l));
    CHECK(np::host_allowed("registry.npmjs.org", l));
    CHECK(np::host_allowed("pypi.org", l));             // trailing dot on the entry
    CHECK_FALSE(np::host_allowed("npmjs.org", l));
    CHECK_FALSE(np::host_allowed("files.pythonhosted.org", l));
}

// ── normalize_host_entry: what the settings pane accepts, and as what ─────

namespace {
std::string norm(std::string_view s) { return np::normalize_host_entry(s).value; }
bool rejected(std::string_view s) {
    const auto e = np::normalize_host_entry(s);
    return e.value.empty() && !e.why.empty();
}
}  // namespace

TEST_CASE("netproxy: pasted URLs and common spellings are trimmed to the host") {
    CHECK(norm("github.com") == "github.com");
    CHECK(norm("  GitHub.COM  ") == "github.com");
    CHECK(norm("https://github.com/seamanticist/jibe?tab=readme#x") == "github.com");
    CHECK(norm("http://user:pw@registry.npmjs.org:8080/pkg") == "registry.npmjs.org");
    CHECK(norm("github.com:443") == "github.com");
    CHECK(norm("github.com.") == "github.com");
    // the curl / no_proxy spelling of "any subdomain".
    CHECK(norm(".github.com") == "*.github.com");
    CHECK(norm("*.GitHub.com") == "*.github.com");
    CHECK(norm("xn--bcher-kva.example") == "xn--bcher-kva.example");   // punycode is a name
}

TEST_CASE("netproxy: entries that cannot mean a host are rejected, with a reason") {
    CHECK(rejected(""));
    CHECK(rejected("   "));
    CHECK(rejected("*"));                     // would allow everything
    CHECK(rejected("*.com"));                 // a whole TLD
    CHECK(rejected("api.*.github.com"));      // wildcard not leftmost
    CHECK(rejected("git*hub.com"));
    CHECK(rejected("140.82.112.3"));          // addresses are never allowlisted
    CHECK(rejected("https://140.82.112.3/"));
    CHECK(rejected("[2606:50c0::153]"));
    CHECK(rejected("2606:50c0::153"));
    CHECK(rejected("github .com"));
    CHECK(rejected("github..com"));
    CHECK(rejected("github.com:http"));
    CHECK(rejected("https://"));
    CHECK(rejected("gith\xc3\xbc" "b.com"));      // raw UTF-8: punycode it first
    CHECK(rejected(std::string(260, 'a') + ".com"));
}

TEST_CASE("netproxy: a normalised entry matches what the raw one meant") {
    // the round trip the pane relies on: accept raw -> store canonical ->
    // the proxy matches the host the user had in mind.
    for (const char* raw : {"https://GitHub.com/x", "github.com:443", "github.com."}) {
        const std::vector<std::string> l{norm(raw)};
        CHECK(np::host_allowed("github.com", l));
        CHECK_FALSE(np::host_allowed("api.github.com", l));
    }
    const std::vector<std::string> w{norm(".github.com")};
    CHECK(np::host_allowed("api.github.com", w));
    CHECK_FALSE(np::host_allowed("github.com", w));
}

// ── the live proxy: requests larger than its read buffer ────────────────────

namespace {

// The proxy accepts on whatever listener it is given; an abstract Unix socket
// needs no TCP port, which a Landlock port policy (jibe's own `ports` mode)
// would refuse to bind. The refused address below is rejected before any dial.
struct Live {
    np::Proxy proxy;
    sockaddr_un addr{};
    socklen_t len = 0;
    Live() {
        static int n = 0;
        const std::string name = "jibe-netproxy-test-" + std::to_string(::getpid()) + "-" + std::to_string(++n);
        addr.sun_family = AF_UNIX;
        name.copy(addr.sun_path + 1, sizeof addr.sun_path - 2);   // sun_path[0] = 0: abstract
        len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + name.size());
        const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        ::bind(fd, reinterpret_cast<sockaddr*>(&addr), len);
        ::listen(fd, 8);
        proxy.start(fd);
    }
    // A client socket that fails rather than waits forever; -1 if the proxy is gone.
    [[nodiscard]] int dial() const {
        const int c = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (::connect(c, reinterpret_cast<const sockaddr*>(&addr), len) != 0) { ::close(c); return -1; }
        const timeval tv{30, 0};
        ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        ::setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        return c;
    }
};

// Sends `head` + `body_bytes` of payload from a thread, then reads until the
// proxy ends the connection. true = it ended it (EOF or reset), false = the
// 30 s hang guard fired.
bool send_and_drain(const Live& l, const std::string& head, std::size_t body_bytes) {
    const int c = l.dial();
    if (c < 0) return false;
    std::thread writer([c, msg = head + std::string(body_bytes, 'x')] {
        std::size_t off = 0;
        while (off < msg.size()) {
            const ssize_t w = ::send(c, msg.data() + off, msg.size() - off, MSG_NOSIGNAL);
            if (w <= 0) break;   // the proxy answered and closed: the rest is moot
            off += static_cast<std::size_t>(w);
        }
    });
    char buf[4096];
    bool ended = false;
    for (;;) {
        const ssize_t n = ::recv(c, buf, sizeof buf, 0);
        if (n > 0) continue;
        ended = n == 0 || errno != EAGAIN;
        break;
    }
    ::shutdown(c, SHUT_RDWR);
    writer.join();
    ::close(c);
    return ended;
}

}  // namespace

TEST_CASE("netproxy: a full read buffer is backpressure, not a hangup") {
    // The relay used to treat more than 64 KiB of pending client bytes as the
    // client hanging up: it closed with bytes unread and the kernel reset the
    // connection, so every HTTPS request body past 64 KiB failed.
    int sv[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, sv) == 0);
    const std::size_t total = 1u << 20;
    std::thread writer([w = sv[1], total] {
        const std::string msg(total, 'x');
        std::size_t off = 0;
        while (off < msg.size()) {
            pollfd p{w, POLLOUT, 0};
            ::poll(&p, 1, -1);
            const ssize_t n = ::send(w, msg.data() + off, msg.size() - off, MSG_NOSIGNAL);
            if (n > 0) off += static_cast<std::size_t>(n);
        }
        ::shutdown(w, SHUT_WR);
    });
    // Wait until more than the cap is pending, so the first read hits it.
    for (int pending = 0; pending <= 64 * 1024;) {
        pollfd p{sv[0], POLLIN, 0};
        ::poll(&p, 1, -1);
        ::ioctl(sv[0], FIONREAD, &pending);
    }
    std::string in;
    CHECK(np::read_available(sv[0], in, 64 * 1024));
    CHECK(in.size() == 64 * 1024);
    // Drained cap by cap, everything arrives; false only at the writer's EOF.
    std::size_t got = in.size();
    for (;;) {
        in.clear();
        pollfd p{sv[0], POLLIN, 0};
        ::poll(&p, 1, -1);
        const bool open = np::read_available(sv[0], in, 64 * 1024);
        got += in.size();
        if (!open) break;
    }
    CHECK(got == total);
    writer.join();
    ::close(sv[0]);
    ::close(sv[1]);
}

TEST_CASE("netproxy: a head that does not fit the buffer is closed, not spun on") {
    Live l;
    CHECK(send_and_drain(l, "GET http://example.invalid/" + std::string(70 * 1024, 'a'), 0));
    CHECK(l.proxy.refused() == 0);
}

TEST_CASE("netproxy: a name is looked up, and refused on the address it has") {
    Live l;
    CHECK(send_and_drain(l, "CONNECT localhost:443 HTTP/1.1\r\n\r\n", 0));
    CHECK(l.proxy.refused() == 1);
}

TEST_CASE("netproxy: a SOCKS greeting is answered before the request that came with it") {
    Live l;
    const int c = l.dial();
    REQUIRE(c >= 0);
    // no-auth greeting, then CONNECT 127.0.0.1:443, in one write
    const std::string ask("\x05\x01\x00" "\x05\x01\x00\x01\x7f\x00\x00\x01\x01\xbb", 13);
    REQUIRE(::send(c, ask.data(), ask.size(), MSG_NOSIGNAL) == 13);
    std::string got;
    char b[64];
    for (ssize_t n; (n = ::recv(c, b, sizeof b, 0)) > 0;) got.append(b, static_cast<std::size_t>(n));
    ::close(c);
    CHECK(got == std::string("\x05\x00" "\x05\x02\x00\x01\x00\x00\x00\x00\x00\x00", 12));
}

// The relay, over socket pairs: `client` and `server` are the far ends.

namespace {
struct Pair {
    np::Relay relay;
    ::mud::OwnedFd client, server;
    Pair() {
        const auto join = [](::mud::OwnedFd& ours, ::mud::OwnedFd& far) {
            int sv[2];
            REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, sv) == 0);
            ours = ::mud::OwnedFd{sv[0]};
            far = ::mud::OwnedFd{sv[1]};
        };
        join(relay.client, client);
        join(relay.up, server);
    }
    // What the proxy's loop does, without waiting: one step with whatever is ready.
    bool step() {
        pollfd p[2] = {{relay.client.get(), relay.client_events(), 0}, {relay.up.get(), relay.up_events(), 0}};
        for (auto& x : p) if (x.events == 0) x.fd = -1;
        ::poll(p, 2, 0);
        return relay.step(p[0].revents, p[1].revents);
    }
};
// Everything readable now; `open` turns false at the end of the stream.
std::string drain(const ::mud::OwnedFd& fd, bool& open) {
    std::string got;
    open = np::read_available(fd.get(), got, std::size_t{1} << 30);
    return got;
}
}  // namespace

TEST_CASE("netproxy: a client that stops reading loses nothing and holds up nobody") {
    // The relay used to wait for it inside the loop every connection shares, then drop it.
    Pair p;
    std::string sent, got;
    const std::string chunk(8192, 'z');
    for (bool full = false; !full;) {   // the server sends until every buffer on the way is full
        full = true;
        for (ssize_t n; (n = ::send(p.server.get(), chunk.data(), chunk.size(), MSG_NOSIGNAL)) > 0; full = false)
            sent.append(chunk, 0, static_cast<std::size_t>(n));
        while (p.step()) full = false;
    }
    CHECK(p.relay.to_client.size() == np::Relay::kBuffer);
    CHECK(p.relay.up_events() == 0);   // backpressure: the server is not read, and not polled
    CHECK_FALSE(p.relay.finished());

    p.server.reset();
    bool open = true;
    while (open) {
        got += drain(p.client, open);
        p.step();
    }
    CHECK(got == sent);
}

TEST_CASE("netproxy: each direction of a connection ends on its own") {
    Pair p;
    bool open = true;
    REQUIRE(::send(p.client.get(), "ask", 3, MSG_NOSIGNAL) == 3);
    ::shutdown(p.client.get(), SHUT_WR);
    while (p.step()) {}
    CHECK(drain(p.server, open) == "ask");
    CHECK_FALSE(open);                  // the server hears that the client is done
    CHECK(p.relay.half_closed());
    CHECK_FALSE(p.relay.finished());    // and can still answer

    REQUIRE(::send(p.server.get(), "answer", 6, MSG_NOSIGNAL) == 6);
    p.server.reset();
    while (p.step()) {}
    CHECK(drain(p.client, open) == "answer");
    CHECK_FALSE(open);
    CHECK(p.relay.finished());
}

TEST_CASE("netproxy: the redirected network's resolver is resolv.conf's first nameserver") {
    // systemd-resolved's stub file, as Arch ships it
    CHECK(np::first_nameserver("# managed by systemd-resolved\n\nnameserver 127.0.0.53\noptions edns0 trust-ad\nsearch .\n")
          == "127.0.0.53");
    CHECK(np::first_nameserver("nameserver\t1.1.1.1 # comment\nnameserver 8.8.8.8\n") == "1.1.1.1");
    CHECK(np::first_nameserver("  nameserver 2606:4700:4700::1111\r\n") == "2606:4700:4700::1111");
    // a zone is only meaningful on the host's links: skip to the next one
    CHECK(np::first_nameserver("nameserver fe80::1%wlan0\nnameserver 9.9.9.9") == "9.9.9.9");
    CHECK(np::first_nameserver("nameservers 1.1.1.1\n#nameserver 2.2.2.2\nsearch lan\n").empty());
    CHECK(np::first_nameserver("").empty());
}
