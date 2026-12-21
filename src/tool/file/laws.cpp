// SPDX-License-Identifier: MIT
// Laws of the file tools' pure core (jibe/tool/file/lines.hpp, match.hpp).

#include "jibe/tool/file/lines.hpp"
#include "jibe/tool/file/match.hpp"
#include "jibe/tool/file/outline.hpp"
#include "jibe/tool/file/paths.hpp"
#include "jibe/tool/block_laws.hpp"
#include "jibe/util/image_dims.hpp"

#include <array>
#include <string>
#include <string_view>

namespace jibe::tools::file {
namespace {

using namespace std::string_view_literals;
using K = Failure::Kind;

constexpr std::string repeat(std::string_view s, std::size_t n) {
    std::string out;
    out.reserve(s.size() * n);
    for (std::size_t i = 0; i < n; ++i) out += s;
    return out;
}

constexpr std::string body_of(std::string_view text, std::size_t first = 0, std::size_t last = 0) {
    auto s = select(text, first, last);
    return s ? s->body : "error: " + s.error().text;
}

constexpr std::string edited(std::string_view text, std::initializer_list<Edit> edits) {
    auto a = apply_edits(text, std::span<const Edit>{edits.begin(), edits.size()});
    return a ? a->text : "error: " + a.error().text;
}

constexpr Failure refusal(std::string_view text, std::initializer_list<Edit> edits) {
    auto a = apply_edits(text, std::span<const Edit>{edits.begin(), edits.size()});
    return a ? Failure{K::InvalidArgs, "applied"} : a.error();
}

// -- lines --

// Counting: a last line without a newline counts; "" has none.
// evidence: witnesses
static_assert(line_count("") == 0);
static_assert(line_count("a") == 1);
static_assert(line_count("a\n") == 1);
static_assert(line_count("a\nb") == 2);
static_assert(line_count("\n\n") == 2);

// Numbering is six columns, then a tab; wider numbers keep every digit.
// evidence: witnesses (0, 1, max width, past it)
static_assert(line_prefix(0) == "     0\t");
static_assert(line_prefix(1) == "     1\t");
static_assert(line_prefix(999999) == "999999\t");
static_assert(line_prefix(1234567) == "1234567\t");

// A whole read, numbers taken off, is the file (lines in a CRLF file lose their CR).
// evidence: witnesses (empty, no final newline, blank lines, digits and tabs in the text)
static_assert(unnumber(body_of("")) == "");
static_assert(unnumber(body_of("a\nb\n")) == "a\nb\n");
static_assert(unnumber(body_of("a\nb")) == "a\nb\n");
static_assert(unnumber(body_of("\n\nx\n")) == "\n\nx\n");
static_assert(unnumber(body_of("12\tx\n\tindented\n")) == "12\tx\n\tindented\n");
static_assert(unnumber(body_of("a\r\nb\r\n")) == "a\nb\n");

// A range says where it sits; more to come says where to continue.
// evidence: witnesses
static_assert(body_of("a\nb\nc\n", 2, 2) == "     2\tb\n[lines 2-2 of 3; start_line=3 continues]\n");
static_assert(body_of("a\nb\nc\n", 2, 0) == "     2\tb\n     3\tc\n[lines 2-3 of 3]\n");
static_assert(body_of("a\nb\nc\n", 3, 1) == "     3\tc\n[lines 3-3 of 3]\n");
static_assert(body_of("a\nb\nc\n", 1, 99) == "     1\ta\n     2\tb\n     3\tc\n");
// A leading BOM is not shown and is no line of its own; one inside the text is content.
// evidence: witnesses (BOM then text, BOM alone, BOM on line 2)
static_assert(body_of("\xEF\xBB\xBF" "a\n") == "     1\ta\n");
static_assert(select("\xEF\xBB\xBF", 0, 0)->total == 0);
static_assert(body_of("a\n\xEF\xBB\xBF" "b\n") == "     1\ta\n     2\t\xEF\xBB\xBF" "b\n");
static_assert(body_of("a\n", 2, 0) == "error: start_line 2 is past the end: the file has 1 lines");

// Over the caps: whole lines only, at least one, then where to continue. Read's own caps
// (2000 lines, 60 KB) are past the constexpr budget; file_args_test checks them at run time.
// evidence: small model (Caps{3 lines, 12 bytes})
constexpr Caps kSmall{3, 12};
static_assert(select("a\nb\nc\nd\n", 0, 0, kSmall)->body
              == "     1\ta\n     2\tb\n     3\tc\n[lines 1-3 of 4; start_line=4 continues]\n");
static_assert(select("aaaaa\nbbbbb\nc\n", 0, 0, kSmall)->last == 2);
static_assert(select("aaaaa\nbbbbb\nc\n", 3, 0, kSmall)->body == "     3\tc\n[lines 3-3 of 3]\n");
static_assert(select(repeat("z", 40) + "\nx\n", 0, 0, kSmall)->last == 1);
// A long line is cut on a character boundary.
// evidence: witnesses
static_assert(blocks::laws::valid_utf8(body_of(repeat("\xe2\x82\xac", kLineCut))));
static_assert(body_of(repeat("x", kLineCut + 5)) == "     1\t" + repeat("x", kLineCut) + " [line cut: 5 more bytes]\n");

// -- matching --

// An edit and its inverse cancel when each text is unique where it is applied.
// evidence: witnesses (start, middle, end of file, multi-line, CRLF file)
constexpr std::array<std::array<std::string_view, 3>, 5> kInverse{{
    {"one\ntwo\nthree\n", "one", "uno"},
    {"one\ntwo\nthree\n", "two\n", "deux\nzwei\n"},
    {"one\ntwo\nthree", "three", "drei"},
    {"a {\n  b;\n}\n", "a {\n  b;", "a {\n  c;\n  d;"},
    {"x\r\ny\r\nz\r\n", "y\nz", "why\nzed"},
}};
constexpr bool inverse_cancels() {
    for (const auto& [text, o, n] : kInverse)
        if (edited(edited(text, {{std::string{o}, std::string{n}}}), {{std::string{n}, std::string{o}}}) != text)
            return false;
    return true;
}
static_assert(inverse_cancels());

// All or nothing: a failing edit leaves no partial text, whichever edit fails.
// proof: by construction (apply returns either the whole result or a Failure)
static_assert(refusal("a\nb\n", {{"a", "A"}, {"zzz", "Z"}}).kind == K::NoMatch);
static_assert(refusal("a\nb\n", {{"a", "A"}, {"zzz", "Z"}}).text.ends_with("None of the 2 edits were applied."));

// Edits see the text the earlier ones left.
// evidence: witnesses
static_assert(edited("a\n", {{"a", "b"}, {"b", "c"}}) == "c\n");

// Twice is ambiguous and names the lines; replace_all takes every one.
// evidence: witnesses
static_assert(refusal("x\ny\nx\n", {{"x", "z"}}).kind == K::Ambiguous);
static_assert(refusal("x\ny\nx\n", {{"x", "z"}}).text
              == "old_text occurs 2 times, at lines 1, 3; add surrounding lines to make it unique, or "
                 "set replace_all.");
static_assert(edited("x\ny\nx\n", {{"x", "z", true}}) == "z\ny\nz\n");
// Occurrences do not overlap.
static_assert(edited("aaaa", {{"aa", "b", true}}) == "bb");

// expected_replacements: exactly that many, all replaced; any other count is refused with it.
// evidence: witnesses (fewer, equal, more; one)
static_assert(edited("x\ny\nx\n", {{"x", "z", false, 2}}) == "z\ny\nz\n");
static_assert(edited("x\ny\n", {{"y", "z", false, 1}}) == "x\nz\n");
static_assert(refusal("x\ny\nx\n", {{"x", "z", false, 3}}).text
              == "old_text occurs 2 times, at lines 1, 3, but expected_replacements is 3.");
static_assert(refusal("x\ny\n", {{"y", "z", true, 2}}).text
              == "old_text occurs 1 time, at line 2, but expected_replacements is 2.");

// Hints quote the file as the caller read it, not as the earlier edits of the call left it.
// evidence: witnesses (lines shifted by an earlier edit; a count the earlier edits changed)
static_assert(refusal("a\nb\nc\nkey = 1;\n", {{"a", "a\nn1\nn2"}, {"key = 2;", "x"}}).text
              == "edits[1]: old_text was not found.\nClosest lines in the file:\n     2\tb\n     3\tc\n"
                 "     4\tkey = 1;\n\nNone of the 2 edits were applied.");
static_assert(refusal("x\ny\nx\n", {{"y", "y\nq\nq"}, {"x", "z"}}).text.starts_with(
    "edits[1]: old_text occurs 2 times, at lines 1, 3;"));
static_assert(refusal("x\ny\n", {{"y", "x"}, {"x", "z"}}).text.starts_with(
    "edits[1]: old_text occurs 2 times, once the earlier edits are applied;"));

// Not found: say so, and show the closest lines when there are any.
// evidence: witnesses
static_assert(refusal("int f() {\n  return 1;\n}\n", {{"  return 2;", "x"}}).text
              == "old_text was not found.\nClosest lines in the file:\n     1\tint f() {\n"
                 "     2\t  return 1;\n     3\t}\n");
static_assert(refusal("alpha\n", {{"zzzz", "x"}}).text == "old_text was not found.");
// A numbered old_text is compared without its numbers.
static_assert(refusal("int f() {\n  return 1;\n}\n", {{"     2\t  return 2;", "x"}}).text
              == refusal("int f() {\n  return 1;\n}\n", {{"  return 2;", "x"}}).text);
// With no shared line, the most similar line wins, not the first similar one.
static_assert(refusal("value = compute(a);\nx\ny\nz\nvalue = compute(a, b);\n", {{"value = compute(a, b, c);", "v"}})
                  .text.ends_with("     5\tvalue = compute(a, b);\n"));

// Empty edits and an empty old_text are refused as arguments.
// evidence: witnesses
static_assert(refusal("a", {}).kind == K::InvalidArgs);
static_assert(refusal("a", {{"", "b"}}).kind == K::InvalidArgs);

// Unchanged: found, nothing to do.
// evidence: witnesses
static_assert(apply_edits("a\n", std::array{Edit{"a", "a"}})->how == std::vector{How::Unchanged});
// Each edit reports how many places it replaced.
static_assert(apply_edits("x\ny\nx\n", std::array{Edit{"x", "z", true}, Edit{"y", "w"}})->count == std::vector<std::size_t>{2, 1});
static_assert(apply_edits("a\n", std::array{Edit{"a", "a"}})->text == "a\n");

// Read's line numbers in old_text are taken off only when the text as sent is not found.
// evidence: witnesses
static_assert(edited("a\nb\n", {{"     2\tb", "     2\tc"}}) == "a\nc\n");
static_assert(apply_edits("a\nb\n", std::array{Edit{"     2\tb", "c"}})->how == std::vector{How::Unnumbered});
static_assert(edited("1\tb\n", {{"1\tb", "2"}}) == "2\n");
// new_text loses its numbers too, also when only some lines carry them.
static_assert(edited("a\nb\n", {{"     1\ta\n     2\tb", "     1\ta\nnew\n     2\tb"}}) == "a\nnew\nb\n");
// Only read's own format counts: six columns, then consecutive numbers. `3\t` in a tab-separated file is data.
// evidence: witnesses (short width, unpadded, wide numbers, gaps, a blank line between)
static_assert(refusal("apple\nbanana\n", {{"3\tapple", "x"}}).kind == K::NoMatch);
static_assert(numbered("     3\tx") && numbered("1234567\tx") && !numbered("3\tx") && !numbered("    3\tx"));
static_assert(!numbered(" 1234567\tx") && !numbered("     x"));
static_assert(numbered("     2\ta\n     3\tb") && !numbered("     2\ta\n     4\tb") && !numbered("     3\ta\n     2\tb"));
static_assert(numbered("     2\ta\n\n     4\tb"));

// A CRLF file stays CRLF whatever line breaks the edit uses.
// evidence: witnesses
static_assert(edited("a\r\nb\r\n", {{"a\nb", "c\nd"}}) == "c\r\nd\r\n");
static_assert(edited("a\r\nb\r\n", {{"a\r\nb", "c\r\nd"}}) == "c\r\nd\r\n");
static_assert(!crlf("a\nb\r\nc\n") && crlf("a\r\nb\r\nc\n") && !crlf("no newline"));

// -- images --

// An image is known by its first bytes, whatever the file is called.
// evidence: witnesses (each format, each too short by one byte, text)
static_assert(std::string_view{::jibe::util::image_media_type("\x89PNG\r\n\x1a\n")} == "image/png");
static_assert(std::string_view{::jibe::util::image_media_type("\xff\xd8\xff")} == "image/jpeg");
static_assert(std::string_view{::jibe::util::image_media_type("GIF89a")} == "image/gif");
static_assert(std::string_view{::jibe::util::image_media_type("RIFF\0\0\0\0WEBP"sv)} == "image/webp");
static_assert(!::jibe::util::image_media_type("\x89PNG\r\n\x1a") && !::jibe::util::image_media_type("\xff\xd8")
              && !::jibe::util::image_media_type("GIF89") && !::jibe::util::image_media_type("RIFF\0\0\0\0WEB"sv)
              && !::jibe::util::image_media_type("hello"));

// -- outline --

// Extensions name a language; anything else has no outline.
// evidence: witnesses (one per language, a path with dots in a directory, no extension, a dotfile)
static_assert(lang_of("a/b.cpp") == Lang::Cpp && lang_of("x.h") == Lang::Cpp && lang_of("m.c") == Lang::C);
static_assert(lang_of("s.py") == Lang::Python && lang_of("l.rs") == Lang::Rust && lang_of("g.go") == Lang::Go);
static_assert(lang_of("t.ts") == Lang::TypeScript && lang_of("v.tsx") == Lang::Tsx && lang_of("j.mjs") == Lang::JavaScript);
static_assert(lang_of("i.lua") == Lang::Lua && lang_of("b.sh") == Lang::Bash && lang_of("README.md") == Lang::Markdown);
static_assert(!lang_of("v1.2/Makefile") && !lang_of(".bashrc") && !lang_of("data.json"));

// Headings: level from the hashes, none inside a fence, `#tag` is not one.
// evidence: witnesses
constexpr std::string_view kDoc = "# Top\ntext\n## Sub \n```sh\n# not a heading\n```\n#tag\n### Deep\n";
static_assert(headings(kDoc).size() == 3);
static_assert(headings(kDoc)[0] == Definition{1, 1, 0, "Top", "# Top"});
static_assert(headings(kDoc)[1] == Definition{3, 3, 1, "Sub", "## Sub"});
static_assert(headings(kDoc)[2] == Definition{8, 8, 2, "Deep", "### Deep"});

// The outline: one `[L<n>] head` per definition, two spaces per depth, then how many more.
// evidence: witnesses
constexpr std::array<Definition, 3> defs() {
    return {{{1, 9, 0, "Widget", "class Widget {"},
             {3, 5, 1, "Widget::draw", "void draw() const {"},
             {12, 14, 0, "main", "int main() {"}}};
}
static_assert(render(defs()) == "[L1] class Widget {\n  [L3] void draw() const {\n[L12] int main() {\n");
static_assert(render(defs(), 1) == "[L1] class Widget {\n... 2 more definitions\n");
static_assert(render(std::span<const Definition>{}) == "");

// A symbol by its exact name, else by the last part of a qualified name.
// evidence: witnesses
static_assert(find(defs(), "main").size() == 1 && find(defs(), "main")[0].first == 12);
static_assert(find(defs(), "draw").size() == 1 && find(defs(), "draw")[0].first == 3);
static_assert(find(defs(), "Widget.draw").size() == 1);
static_assert(find(defs(), "Widget::draw")[0].name == "Widget::draw");
static_assert(find(defs(), "nope").empty() && find(defs(), "").empty());

// ── paths: what a model's path string means ─────────────────────────────

// evidence: witnesses (each quote kind, unmatched, whitespace, empty, one char)
static_assert(unquote(" `src/a.cpp` ") == "src/a.cpp");
static_assert(unquote("\"a b.txt\"") == "a b.txt" && unquote("'x'") == "x");
static_assert(unquote("\"a.txt'") == "\"a.txt'" && unquote("\t\n") == "" && unquote("\"") == "\"");

// Bases a witness treats as existing files.
constexpr auto any_base = [](std::string_view) { return true; };
constexpr auto a_cpp = [](std::string_view b) { return b == "a.cpp"; };
constexpr std::optional<LineSuffix> sfx(std::string_view raw) { return line_suffix(raw, a_cpp); }

// evidence: witnesses (every accepted spelling, then each rejected class)
static_assert(sfx("a.cpp:12") == LineSuffix{"a.cpp", 12, 0});
static_assert(sfx("a.cpp:3-9") == LineSuffix{"a.cpp", 3, 9});
static_assert(sfx("a.cpp:3,9") == LineSuffix{"a.cpp", 3, 9});
static_assert(sfx("a.cpp#L3-L9") == LineSuffix{"a.cpp", 3, 9});
static_assert(sfx("a.cpp#l7") == LineSuffix{"a.cpp", 7, 0});
static_assert(sfx("a.cpp#7") == LineSuffix{"a.cpp", 7, 0});
static_assert(sfx("a.cpp:12:5") == LineSuffix{"a.cpp", 12, 0});   // line:column: `a.cpp:12` is no file
static_assert(line_suffix("a.cpp:12:5", any_base) == LineSuffix{"a.cpp:12", 5, 0});   // rightmost accepted
static_assert(sfx("a.cpp:9-3") == LineSuffix{"a.cpp", 9, 0});     // backwards: one line
static_assert(!sfx("a.cpp") && !sfx("a.cpp:") && !line_suffix(":12", any_base));
static_assert(!sfx("a.cpp:0") && !sfx("a.cpp:x") && !sfx("a.cpp:3-") && !sfx("a.cpp:3-9x"));
static_assert(!sfx("b.cpp:3"));                                      // base not accepted
static_assert(!sfx("a.cpp:99999999999999999999999"));               // overflow

}  // namespace
}  // namespace jibe::tools::file
