// The Wayland clipboard through wl-clipboard. See include/jibe/io/clipboard.hpp.

#include "jibe/io/clipboard.hpp"
#include "jibe/util/logx.hpp"
#include "jibe/tool/util/exec.hpp"   // run_child

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace jibe {

namespace {

constexpr std::array<std::string_view, 4> kImageTypes{"image/png", "image/jpeg", "image/webp", "image/gif"};
constexpr std::array<std::string_view, 5> kTextTypes{"text/plain;charset=utf-8", "text/plain", "UTF8_STRING",
                                                     "STRING", "TEXT"};
constexpr std::string_view kUriList = "text/uri-list";

bool wayland_session() {
    const char* w = std::getenv("WAYLAND_DISPLAY");
    return w && *w;
}

tools::util::ChildResult wl_paste(std::vector<std::string> args, std::size_t cap) {
    tools::util::ChildRun run;
    run.argv = {"wl-paste"};
    run.argv.insert(run.argv.end(), args.begin(), args.end());
    run.split_stderr     = true;
    run.idle             = std::chrono::seconds{5};
    run.wall             = std::chrono::seconds{30};
    run.max_output_bytes = cap;
    return tools::util::run_child(run);
}

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string percent_decode(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            const int hi = hex_digit(s[i + 1]), lo = hex_digit(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>(hi * 16 + lo));
                i += 2;
                continue;
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

std::string quote_if_needed(std::string p) {
    if (p.find_first_of(" \t\n'\"") == std::string::npos) return p;
    std::string out = "'";
    for (const char c : p) out += c == '\'' ? std::string{"'\\''"} : std::string(1, c);
    return out + "'";
}

} // namespace

std::optional<std::string> pick_clipboard_type(std::string_view types) {
    std::vector<std::string_view> offered;
    while (!types.empty()) {
        const auto nl = types.find('\n');
        auto line = types.substr(0, nl);
        types = nl == std::string_view::npos ? std::string_view{} : types.substr(nl + 1);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
        if (!line.empty()) offered.push_back(line);
    }
    const auto has = [&](std::string_view t) { return std::ranges::find(offered, t) != offered.end(); };
    for (const auto t : kImageTypes) if (has(t)) return std::string{t};
    if (has(kUriList)) return std::string{kUriList};
    for (const auto t : kTextTypes) if (has(t)) return std::string{t};
    return std::nullopt;
}

std::string uri_list_paths(std::string_view uri_list) {
    constexpr std::string_view kFile = "file://";
    std::string out;
    while (!uri_list.empty()) {
        const auto nl = uri_list.find('\n');
        auto line = uri_list.substr(0, nl);
        uri_list = nl == std::string_view::npos ? std::string_view{} : uri_list.substr(nl + 1);
        while (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        // RFC 2483: '#' starts a comment line.
        if (line.empty() || line.front() == '#' || !line.starts_with(kFile)) continue;
        line.remove_prefix(kFile.size());
        // file://host/path: only the local host (empty or "localhost") names a path here.
        const auto slash = line.find('/');
        if (slash == std::string_view::npos) continue;
        const auto host = line.substr(0, slash);
        if (!host.empty() && host != "localhost") continue;
        if (!out.empty()) out += ' ';
        out += quote_if_needed(percent_decode(line.substr(slash)));
    }
    return out;
}

ClipboardContents read_clipboard() {
    ClipboardContents out;
    const auto miss = [&](ClipboardMiss m, std::string why) {
        out.miss  = m;
        out.error = std::move(why);
        AGT_LOG(Ui, Info, "clipboard.read.none", "miss={} why={}", static_cast<int>(m), out.error);
        return out;
    };
    if (!wayland_session()) return miss(ClipboardMiss::NoRoute, "no Wayland session (WAYLAND_DISPLAY is unset)");

    auto list = wl_paste({"--list-types"}, 64 * 1024);
    if (!list.started || (list.exited && list.exit_code == 127))
        return miss(ClipboardMiss::NoRoute, "wl-paste not found: install wl-clipboard");
    // wl-paste exits 1 with "Nothing is copied" (or "No selection") on an empty clipboard.
    if (!list.exited || list.exit_code != 0) {
        if (list.err.find("Nothing is copied") != std::string::npos || list.err.find("No selection") != std::string::npos)
            return miss(ClipboardMiss::Empty, "nothing is copied");
        return miss(ClipboardMiss::NoRoute, "wl-paste failed: " + list.err.substr(0, list.err.find('\n')));
    }
    const auto type = pick_clipboard_type(list.output);
    if (!type) return miss(ClipboardMiss::Empty, "nothing pasteable is copied");

    auto got = wl_paste({"--no-newline", "--type", *type}, kClipboardMaxBytes);
    if (got.truncated) return miss(ClipboardMiss::TooBig, "over " + std::to_string(kClipboardMaxBytes >> 20) + " MB");
    if (!got.exited || got.exit_code != 0)
        return miss(ClipboardMiss::NoRoute, "wl-paste failed: " + got.err.substr(0, got.err.find('\n')));
    if (got.output.empty()) return miss(ClipboardMiss::Empty, "nothing is copied");

    ClipboardItem item;
    item.mime = *type;
    if (type->starts_with("image/")) {
        item.kind  = ClipboardItem::Kind::Image;
        item.bytes = std::move(got.output);
    } else if (*type == kUriList) {
        item.bytes   = uri_list_paths(got.output);
        item.literal = true;
        if (item.bytes.empty()) return miss(ClipboardMiss::Empty, "the copied files are not local");
    } else {
        item.bytes = std::move(got.output);
    }
    AGT_LOG(Ui, Info, "clipboard.read", "type={} bytes={}", item.mime, item.bytes.size());
    out.items.push_back(std::move(item));
    return out;
}

bool write_clipboard_text(std::string_view text, std::string* error_out) {
    const auto fail = [&](std::string msg) {
        AGT_LOG(Ui, Warn, "clipboard.write.failed", "why={}", msg);
        if (error_out) *error_out = std::move(msg);
        return false;
    };
    if (!wayland_session()) return fail("no Wayland session (WAYLAND_DISPLAY is unset)");
    // wl-copy forks to serve the selection; its stderr goes to /dev/null so the
    // forked server doesn't hold our pipe open.
    tools::util::ChildRun run;
    run.argv       = {"/bin/sh", "-c", "exec wl-copy 2>/dev/null"};
    run.stdin_data = std::string{text};
    run.idle       = std::chrono::seconds{10};
    run.wall       = std::chrono::seconds{30};
    run.max_output_bytes = 4096;
    const auto c = tools::util::run_child(run);
    if (c.started && c.exited && c.exit_code == 0) return true;
    if (c.exited && c.exit_code == 127) return fail("wl-copy not found: install wl-clipboard");
    return fail("wl-copy failed");
}

} // namespace jibe
