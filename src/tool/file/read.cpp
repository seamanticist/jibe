// SPDX-License-Identifier: MIT
// The read tool: see the header.

#include "jibe/tool/file/read.hpp"

#include "jibe/tool/block_lookup.hpp"
#include "jibe/tool/blocks/file.hpp"
#include "jibe/tool/file/args.hpp"
#include "jibe/tool/file/outline.hpp"
#include "jibe/tool/mcp_tools_bridge.hpp"   // readable_path
#include "jibe/tool/spec.hpp"
#include "jibe/tool/util/fs_helpers.hpp"     // is_binary_file
#include "jibe/tool/util/utf8.hpp"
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

ToolError tool_error(Failure f) {
    switch (f.kind) {
        case Failure::Kind::InvalidArgs: return ToolError::invalid_args(std::move(f.text));
        case Failure::Kind::NoMatch:     return ToolError::no_match(std::move(f.text));
        case Failure::Kind::Ambiguous:   return ToolError::ambiguous(std::move(f.text));
    }
    std::terminate();
}

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

ToolOutput text_output(const std::string& text) {
    ToolOutput out;
    out.text = util::sanitize_utf8(text);
    return out;
}

// A missing file, with up to five names in its directory that look like the one asked for.
ToolError missing(const fs::path& p, std::string_view shown) {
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

std::string read_all(std::istream& in) {
    in.clear();
    in.seekg(0);
    return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

std::string kib(std::uintmax_t bytes) { return std::to_string(bytes / 1024) + " KB"; }

std::string outline_text(std::string_view shown, std::string_view text, std::span<const Definition> defs) {
    return std::string{shown} + " is " + kib(text.size()) + " and " + decimal(line_count(text))
           + " lines, so this is its outline: definitions with their first line number. Pass start_line and "
             "end_line, or symbol, to read code.\n"
           + render(defs);
}

ExecResult run(const ReadArgs& a, const CallContext& ctx) {
    auto target = readable_path(a.path, ctx);
    if (!target) return std::unexpected(std::move(target.error()));
    const fs::path& p = target->path;
    const std::string_view shown = a.path;

    std::size_t first = a.start_line, last = a.end_line;
    bool ranged = first || last || a.tail;
    if (!ranged && target->line_from) {   // `file:10-20`
        first = target->line_from;
        last = target->line_to;
        ranged = true;
    }

    std::error_code ec;
    const auto st = fs::status(p, ec);
    if (!fs::exists(st)) return std::unexpected(missing(p, shown));
    if (fs::is_directory(st)) return listing(p, shown);
    if (!fs::is_regular_file(st)) return std::unexpected(ToolError::not_a_file(std::string{shown} + " is not a regular file"));
    const std::uintmax_t size = fs::file_size(p, ec);
    std::ifstream in{p, std::ios::binary};
    if (ec || !in) return std::unexpected(ToolError::io("cannot open " + std::string{shown}));

    char magic[16]{};
    in.read(magic, sizeof magic);
    if (const char* mime = ::jibe::util::image_media_type({magic, static_cast<std::size_t>(in.gcount())})) {
        if (size > kMaxImageBytes)
            return std::unexpected(ToolError::too_large(std::string{shown} + " is an image of " + kib(size)
                                                        + "; images over 8 MB are not sent."));
        ToolOutput out;
        out.text = "[image " + std::string{shown} + ", " + mime + ", " + kib(size)
                   + "] attached to this result; if you can see images it is shown above.";
        out.images.emplace_back(mime, read_all(in));
        return out;
    }
    if (util::is_binary_file(p))
        return std::unexpected(ToolError::binary(std::string{shown} + " is a binary file (" + std::to_string(size)
                                                 + " bytes), not text."));

    std::string head;   // the symbol's line range, said before its lines
    std::expected<Shown, Failure> lines = std::unexpected(Failure{});
    if (size > kHoldAtMost) {
        if (!a.symbol.empty() && !ranged)
            return std::unexpected(ToolError::too_large(std::string{shown} + " is " + kib(size)
                                                        + ", too large to look up a definition in; pass start_line "
                                                          "and end_line."));
        if (a.tail) {
            in.clear();
            in.seekg(0);
            const std::size_t total = count_lines(in);
            first = total > a.tail ? total - a.tail + 1 : 1;
            last = 0;
        }
        in.clear();
        in.seekg(0);
        lines = select_stream(in, first, last);
    } else {
        const std::string text = read_all(in);
        if (a.tail) {
            const std::size_t total = line_count(text);
            first = total > a.tail ? total - a.tail + 1 : 1;
            last = 0;
        }
        const auto lang = lang_of(p.string());
        if (!a.symbol.empty() && !ranged) {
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
        } else if (!ranged && a.symbol.empty() && text.size() > kOutlineAbove && lang) {
            if (const auto defs = definitions(text, *lang); defs && !defs->empty())
                return text_output(outline_text(shown, text, *defs));
        }
        lines = select(text, first, last);
    }
    if (!lines) return std::unexpected(tool_error(std::move(lines.error())));
    if (lines->total == 0) return text_output("[" + std::string{shown} + " is empty]\n");
    return text_output(head + lines->body);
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
    while (in.read(buf.data(), static_cast<std::streamsize>(buf.size())) || in.gcount() > 0) {
        std::string_view chunk{buf.data(), static_cast<std::size_t>(in.gcount())};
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
    static const ToolDef d = [] {
        ToolDef t;
        t.name.value = std::string{kReadName};
        t.description = std::string{blk::kDescription};
        t.input_schema = {
            {"type", "object"},
            {"properties", {
                {"path", {{"type", "string"}, {"description", arg_text("path")}}},
                {"start_line", {{"type", "integer"}, {"description", arg_text("start_line")}}},
                {"end_line", {{"type", "integer"}, {"description", arg_text("end_line")}}},
                {"symbol", {{"type", "string"}, {"description", arg_text("symbol")}}},
                {"description", {{"type", "string"}, {"description", arg_text("description")}}},
            }},
            {"required", {"path"}},
        };
        t.origin = ToolOrigin::Native;
        if (const auto* sp = spec::lookup(kReadName)) {
            t.effects               = sp->effects;
            t.scheduling_effects    = spec::sched_effects(*sp);
            t.eager_input_streaming = sp->eager_input_streaming;
            t.max_output_chars      = sp->max_output_chars;
            t.timeout               = std::chrono::duration_cast<std::chrono::milliseconds>(sp->max_seconds);
        }
        t.output_truncation = OutputTruncation::Head;
        t.execute = [](const maya::unlocked&, const json& args, const CallContext& ctx) -> ExecResult {
            auto a = parse_read(args);
            if (!a) return std::unexpected(tool_error(std::move(a.error())));
            return run(a->args, ctx);
        };
        return t;
    }();
    return d;
}

}  // namespace jibe::tools::file
