// SPDX-License-Identifier: MIT
// The harness's Landlock rules: see the header.

#include "jibe/session/rules.hpp"

#include "mudbin/policy/filesystem.hpp"

#include <algorithm>
#include <map>

namespace jibe::session {

namespace {

using mud::FileRights;
// evidence: witnesses (every FileRights constructor mudbin's plans use, and the empty set)
static_assert(from_mud(FileRights::all().bits()) == access::kAll);
static_assert(from_mud(FileRights::exec().bits()) == (access::kReadExec | access::kResolveUnix));
static_assert(from_mud(FileRights::read().bits()) == (access::kRead | access::kResolveUnix));
static_assert((from_mud(FileRights::write().bits()) & access::kExecute) == 0);
static_assert(from_mud(FileRights::nothing().bits()) == 0);

}  // namespace

std::vector<Rule> harness_rules(const Reach& r) {
    using namespace access;
    std::map<std::string, std::uint64_t> m;
    const auto add = [&](const std::filesystem::path& p, std::uint64_t a) {
        if (!p.empty() && p.is_absolute() && a != 0) m[p.lexically_normal().string()] |= a;
    };
    for (const auto& c : r.commands) add(c.path, c.access);
    add(r.workspace, kAll);
    for (const auto& p : r.own) add(p, kAll);
    for (const auto& p : r.project) add(p, kAll);
    for (const auto& p : r.instructions) add(p, kRead);
    for (const auto& p : r.editor) add(p, kReadExec);
    add(r.cgroup, kAll);
    add(r.wayland_socket, kResolveUnix);

    // The host the harness itself needs: the toolchain, its config (TLS roots,
    // name service), a terminal, its own /proc and private /tmp.
    for (const char* p : {"/usr", "/bin", "/sbin", "/lib", "/lib64", "/lib32", "/opt"}) add(p, kReadExec);
    add("/etc", kRead);
    add("/run/systemd/resolve", kRead | kResolveUnix);   // nss-resolve and its stub resolv.conf
    add("/run/nscd", kRead | kResolveUnix);
    add("/sys", kRead);
    add("/sys/fs/cgroup", kRead);
    add("/dev", kAll);
    add("/proc", kAll);
    add("/tmp", kAll);
    if (!r.home.empty()) {
        // git treats an unreadable global config as fatal, and jibe's own git reads it.
        add(r.home / ".gitconfig", kRead);
        add(r.home / ".config/git", kRead);
        for (const auto& e : kEditorPaths)
            add(r.home.string() + e.under_home, e.writable ? kAll : kReadExec);
    }

    std::vector<Rule> out;
    out.reserve(m.size());
    for (auto& [path, a] : m) out.push_back({path, a});
    return out;
}

}  // namespace jibe::session
