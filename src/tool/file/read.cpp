// SPDX-License-Identifier: MIT
// The read tool: see the header.

#include "jibe/tool/file/read.hpp"

#include "jibe/tool/block_lookup.hpp"
#include "jibe/tool/blocks/file.hpp"
#include "jibe/tool/file/args.hpp"
#include "jibe/tool/file/outline.hpp"
#include "jibe/tool/file/output.hpp"
#include "jibe/tool/file/seen.hpp"
#include "jibe/tool/mcp_tools_bridge.hpp"   // tool_path
#include "jibe/tool/util/fs_helpers.hpp"     // is_binary_file
#include "jibe/tool/util/utf8.hpp"           // is_valid_utf8
#include "jibe/util/image_dims.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace jibe::tools::file {
namespace {

namespace fs = std::filesystem;
namespace blk = blocks::read;
using json = nlohmann::json;

consteval std::string_view arg_text(std::string_view key) {
    return blocks::text_of(blk::kArgs, key).text;
}

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

ToolError missing_file(const fs::path& p, std::string_view shown) {
    std::string near;
    std::error_code ec;
    const std::string want = lower(p.filename().string()), stem = lower(p.stem().string());
    int n = 0;
    for (auto it = fs::directory_iterator(p.parent_path(), ec); !ec && it != fs::directory_iterator() && n < 5;
         it.increment(ec)) {
        const std::string name = it->path().filename().string(), low = lower(name);
        if (low == want || lower(it->path().stem().string()) == stem
            || (want.size() >= 4 && low.find(stem) != std::string::npos))
            near += (n++ ? ", " : "") + name;
    }
    std::string text = std::string{shown} + " does not exist";
    if (!near.empty()) text += ". Similar names in " + p.parent_path().string() + ": " + near;
    return ToolError::not_found(text + ".");
}

std::expected<fs::file_status, ToolError> status_of(const fs::path& p, std::string_view shown) {
    std::error_code ec;
    const auto st = fs::status(p, ec);
    // Only "no such file" means absent; any other failure (a directory we may not search) is not an answer.
    if (ec && ec != std::errc::no_such_file_or_directory && ec != std::errc::not_a_directory)
        return std::unexpected(ToolError::io("cannot access " + std::string{shown} + ": " + ec.message()));
    return st;
}

std::expected<std::string, ToolError> read_bounded(const fs::path& p, std::string_view shown, std::size_t limit) {
    std::ifstream in{p, std::ios::binary};
    if (!in) return std::unexpected(ToolError::io("cannot open " + std::string{shown}));
    std::string out;
    std::string buf(std::size_t{1} << 16, '\0');
    while (in.read(buf.data(), static_cast<std::streamsize>(buf.size())) || in.gcount() > 0) {
        out.append(buf.data(), static_cast<std::size_t>(in.gcount()));
        // Checked while reading: the file may have grown since its size was taken.
        if (out.size() > limit)
            return std::unexpected(ToolError::too_large(std::string{shown} + " is over " + kib(limit) + "."));
    }
    if (in.bad()) return std::unexpected(ToolError::io("cannot read " + std::string{shown}));
    return out;
}

namespace {

ToolOutput listing(const fs::path& p, std::string_view shown) {
    std::vector<std::pair<bool, std::string>> entries;   // (not a directory, name): directories first
    std::error_code ec;
    for (auto it = fs::directory_iterator(p, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::error_code dec;
        entries.emplace_back(!it->is_directory(dec), it->path().filename().string());
    }
    std::ranges::sort(entries);
    std::string out = std::string{shown} + " is a directory. Its entries:\n";
    for (std::size_t i = 0; i < entries.size() && i < 200; ++i)
        out += "  " + entries[i].second + (entries[i].first ? "" : "/") + "\n";
    if (entries.size() > 200) out += "  ... " + std::to_string(entries.size() - 200) + " more\n";
    return text_output(out + "Read a file by its full path.");
}

// `path:10-20` and `path#L10-L20` name the file before the suffix, when the path resolved to it with lines.
std::string_view without_line_suffix(std::string_view raw, const ToolPath& t) {
    if (t.line_from == 0) return raw;
    const auto colon = raw.rfind(':'), hash = raw.rfind("#L");
    constexpr auto npos = std::string_view::npos;
    const auto at = colon == npos ? hash : hash == npos ? colon : std::max(colon, hash);
    return at == npos ? raw : raw.substr(0, at);
}

std::string outline_text(std::string_view shown, std::string_view text, std::span<const Definition> defs) {
    return std::string{shown} + " is " + kib(text.size()) + " and " + decimal(line_count(text))
           + " lines, so this is its outline: definitions with their first line number. Pass start_line and "
             "end_line, or symbol, to read code.\n"
           + render(defs);
}

// The first line a tail of `tail` lines starts at, in a file of `total` lines.
std::size_t tail_start(std::size_t total, std::size_t tail) { return total > tail ? total - tail + 1 : 1; }

// The shown lines with what goes before them, or why there are none.
ExecResult finish(std::string_view shown, std::string head, std::expected<Shown, Failure> lines) {
    if (!lines) return std::unexpected(tool_error(std::move(lines.error())));
    if (lines->total == 0) return text_output("[" + std::string{shown} + " is empty]\n");
    // The note goes first: the footer stays the last line, where the wire and the card look for it.
    if (!util::is_valid_utf8(lines->body)) head = std::string{kNotUtf8Note} + head;
    return text_output(std::move(head) + lines->body);
}

// A file too large to hold: read by streaming, ranges only.
ExecResult streamed(const fs::path& p, std::string_view shown, std::uintmax_t size, const ReadArgs& a,
                    std::size_t first, std::size_t last, bool ranged) {
    if (!a.symbol.empty() && !ranged)
        return std::unexpected(ToolError::too_large(std::string{shown} + " is " + kib(size)
                                                    + ", too large to look up a definition in; pass start_line and "
                                                      "end_line."));
    if (util::is_binary_file(p))
        return std::unexpected(ToolError::binary(std::string{shown} + " is a binary file (" + std::to_string(size)
                                                 + " bytes), not text."));
    std::ifstream in{p, std::ios::binary};
    if (!in) return std::unexpected(ToolError::io("cannot open " + std::string{shown}));
    if (a.tail) {
        first = tail_start(count_lines(in), a.tail);
        last = 0;
        in.clear();
        in.seekg(0);
    }
    return finish(shown, {}, select_stream(in, first, last));
}

ExecResult run(const maya::unlocked& cap, const ReadArgs& a, const CallContext& ctx) {
    auto target = tool_path(a.path, ctx, PathUse::Read, kReadName);
    if (!target) return std::unexpected(std::move(target.error()));
    const fs::path& p = target->path;
    const std::string_view shown = without_line_suffix(a.path, *target);

    std::size_t first = a.start_line, last = a.end_line;
    bool ranged = first || last || a.tail;
    if (!ranged && target->line_from) {   // `file:10-20`
        first = target->line_from;
        last = target->line_to;
        ranged = true;
    }

    const auto st = status_of(p, shown);
    if (!st) return std::unexpected(st.error());
    if (!fs::exists(*st)) return std::unexpected(missing_file(p, shown));
    if (fs::is_directory(*st)) return listing(p, shown);
    if (!fs::is_regular_file(*st)) return std::unexpected(ToolError::not_a_file(std::string{shown} + " is not a regular file"));
    std::error_code ec;
    const std::uintmax_t size = fs::file_size(p, ec);
    if (ec) return std::unexpected(ToolError::io("cannot read " + std::string{shown} + ": " + ec.message()));

    std::string magic(16, '\0');
    {
        std::ifstream in{p, std::ios::binary};
        if (!in) return std::unexpected(ToolError::io("cannot open " + std::string{shown}));
        in.read(magic.data(), static_cast<std::streamsize>(magic.size()));
        magic.resize(static_cast<std::size_t>(in.gcount()));
    }
    if (const char* mime = ::jibe::util::image_media_type(magic)) {
        if (size > kMaxImageBytes)
            return std::unexpected(ToolError::too_large(std::string{shown} + " is an image of " + kib(size)
                                                        + "; images over " + kib(kMaxImageBytes) + " are not sent."));
        auto bytes = read_bounded(p, shown, kMaxImageBytes);
        if (!bytes) return std::unexpected(std::move(bytes.error()));
        ToolOutput out;
        out.text = "[image " + std::string{shown} + ", " + mime + ", " + kib(bytes->size())
                   + "] attached to this result; if you can see images it is shown above.";
        out.images.emplace_back(mime, *std::move(bytes));
        return out;
    }
    if (size > kHoldAtMost) return streamed(p, shown, size, a, first, last, ranged);

    auto bytes = read_bounded(p, shown, kHoldAtMost);
    if (!bytes) return std::unexpected(std::move(bytes.error()));
    const std::string& text = *bytes;
    // Any NUL, like edit: a file read shows must be one edit can change.
    if (text.find('\0') != std::string::npos)
        return std::unexpected(ToolError::binary(std::string{shown} + " is a binary file (" + std::to_string(text.size())
                                                 + " bytes), not text."));
    if (a.tail) {
        first = tail_start(line_count(without_bom(text)), a.tail);
        last = 0;
    }
    std::string head;   // said before the lines: the symbol's range, or why it was not looked up
    const auto lang = lang_of(p.string());
    if (!a.symbol.empty() && ranged) {
        head = "`symbol` is ignored when a range is given.\n";
    } else if (!a.symbol.empty()) {
        if (!lang)
            return std::unexpected(ToolError::not_found("`symbol` needs a source file read can parse; " + std::string{shown}
                                                        + " is not one. Pass start_line and end_line."));
        const auto defs = definitions(text, *lang);
        if (!defs)
            return std::unexpected(ToolError::too_large(std::string{shown} + " could not be parsed within read's "
                                                        "budget; pass start_line and end_line."));
        const auto hits = find(*defs, a.symbol);
        if (hits.empty())
            return std::unexpected(ToolError::not_found("no definition named `" + a.symbol + "` in " + std::string{shown}));
        first = hits[0].first;
        last = hits[0].last;
        head = "`" + a.symbol + "` is defined at lines " + decimal(first) + "-" + decimal(last);
        for (std::size_t i = 1; i < hits.size() && i < 6; ++i)
            head += (i == 1 ? "; also at line " : ", line ") + decimal(hits[i].first);
        head += "\n";
    } else if (!ranged && text.size() > kOutlineAbove && lang) {
        if (const auto defs = definitions(text, *lang); defs && !defs->empty())
            return text_output(outline_text(shown, text, *defs));
    }
    auto lines = select(text, first, last);
    // Any successful read shows current content: write's guard counts it as seen.
    if (lines) mark_seen(cap, ctx, p, text);
    return finish(shown, std::move(head), std::move(lines));
}

}  // namespace

std::size_t count_lines(std::istream& in) {
    std::size_t n = 0;
    char back = '\n';
    std::string buf(std::size_t{1} << 16, '\0');
    while (in.read(buf.data(), static_cast<std::streamsize>(buf.size())) || in.gcount() > 0) {
        const auto got = static_cast<std::size_t>(in.gcount());
        n += static_cast<std::size_t>(std::count(buf.data(), buf.data() + got, '\n'));
        back = buf[got - 1];
    }
    return n + (back != '\n');
}

std::expected<Shown, Failure> select_stream(std::istream& in, std::size_t first, std::size_t last, Caps caps) {
    if (first == 0) first = 1;
    if (last != 0 && last < first) last = first;
    Window w{first, caps};
    bool open = true;
    std::size_t n = 1, len = 0;
    char back = 0;
    std::string head;   // the current line's first bytes: enough to show it or cut it
    auto wanted = [&] { return open && n >= first && (last == 0 || n <= last); };
    auto end_line = [&](bool newline) {
        if (wanted()) {
            const std::size_t length = len - (back == '\r' ? 1 : 0);
            if (head.size() > length) head.resize(length);
            open = w.take(n, head, length, len + (newline ? 1 : 0));
        }
        ++n;
        len = 0;
        back = 0;
        head.clear();
    };
    std::string buf(std::size_t{1} << 16, '\0');
    bool start = true;
    while (in.read(buf.data(), static_cast<std::streamsize>(buf.size())) || in.gcount() > 0) {
        std::string_view chunk{buf.data(), static_cast<std::size_t>(in.gcount())};
        // Like select: a leading BOM is not shown (the first chunk holds all three bytes when the file does).
        if (start) chunk = without_bom(chunk);
        start = false;
        while (!chunk.empty()) {
            const std::size_t nl = chunk.find('\n');
            const std::string_view part = chunk.substr(0, nl == std::string_view::npos ? chunk.size() : nl);
            if (wanted() && head.size() <= kLineCut) head.append(part.substr(0, kLineCut + 1 - head.size()));
            len += part.size();
            if (!part.empty()) back = part.back();
            if (nl == std::string_view::npos) break;
            end_line(true);
            chunk.remove_prefix(nl + 1);
        }
    }
    if (len > 0) end_line(false);
    const std::size_t total = n - 1;
    if (total == 0) return Shown{1, 0, 0, {}};
    if (first > total) return std::unexpected(past_end(first, total));
    return std::move(w).finish(total);
}

const ToolDef& read_def() {
    static const ToolDef d = native_def(
        kReadName, blk::kDescription,
        {
            {"type", "object"},
            {"properties", {
                {"path", {{"type", "string"}, {"description", arg_text("path")}}},
                {"start_line", {{"type", "integer"}, {"description", arg_text("start_line")}}},
                {"end_line", {{"type", "integer"}, {"description", arg_text("end_line")}}},
                {"symbol", {{"type", "string"}, {"description", arg_text("symbol")}}},
                {"description", {{"type", "string"}, {"description", arg_text("description")}}},
            }},
            {"required", {"path"}},
        },
        [](const maya::unlocked& cap, const json& args, const CallContext& ctx) -> ExecResult {
            auto a = parse_read(args);
            if (!a) return std::unexpected(tool_error(std::move(a.error())));
            return run(cap, a->args, ctx);
        });
    return d;
}

}  // namespace jibe::tools::file
