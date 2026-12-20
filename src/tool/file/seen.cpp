// SPDX-License-Identifier: MIT
// The seen table: see the header.

#include "jibe/tool/file/seen.hpp"

#include "jibe/tool/util/fs_helpers.hpp"   // content_fnv1a

#include <maya/runtime.hpp>

#include <string>
#include <vector>

namespace jibe::tools::file {
namespace {

struct Entry {
    std::string conversation;
    std::string reader;
    std::string path;   // canonical
    std::uint64_t hash = 0;
};

}  // namespace
}  // namespace jibe::tools::file
MAYA_SENDABLE(jibe::tools::file::Entry);
namespace jibe::tools::file {
namespace {

maya::guarded<std::vector<Entry>>& table() {
    static maya::guarded<std::vector<Entry>> t;
    return t;
}

std::string key_of(const std::filesystem::path& p) {
    std::error_code ec;
    auto c = std::filesystem::weakly_canonical(p, ec);
    return (ec ? p.lexically_normal() : c).string();
}

}  // namespace

std::uint64_t content_hash(std::string_view bytes) noexcept { return util::content_fnv1a(bytes); }

void mark_seen(const maya::unlocked& cap, const CallContext& ctx, const std::filesystem::path& path,
               std::string_view bytes) {
    table().with(cap, [](std::vector<Entry>& t, Entry e) {
        for (auto& x : t)
            if (x.conversation == e.conversation && x.reader == e.reader && x.path == e.path) {
                x.hash = e.hash;
                return;
            }
        t.push_back(std::move(e));
    }, Entry{ctx.conversation, ctx.reader, key_of(path), content_hash(bytes)});
}

std::optional<std::uint64_t> seen_hash(const maya::unlocked& cap, const CallContext& ctx,
                                       const std::filesystem::path& path) {
    return table().with(cap, [](const std::vector<Entry>& t, Entry want) -> std::optional<std::uint64_t> {
        for (const auto& x : t)
            if (x.conversation == want.conversation && x.reader == want.reader && x.path == want.path)
                return x.hash;
        return std::nullopt;
    }, Entry{ctx.conversation, ctx.reader, key_of(path), 0});
}

void forget_seen_of_run(const maya::unlocked& cap, std::string_view conversation, std::string_view reader) {
    table().with(cap, [](std::vector<Entry>& t, std::string c, std::string r) {
        std::erase_if(t, [&](const Entry& x) { return x.conversation == c && x.reader == r; });
    }, std::string{conversation}, std::string{reader});
}

void forget_seen_of_conversation(const maya::unlocked& cap, std::string_view conversation) {
    table().with(cap, [](std::vector<Entry>& t, std::string c) {
        std::erase_if(t, [&](const Entry& x) { return x.conversation == c; });
    }, std::string{conversation});
}

}  // namespace jibe::tools::file
