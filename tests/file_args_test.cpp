// file_args_test -- what a read / edit / write call means once decoded
// (jibe/tool/file/args.hpp). Matching and line windows are checked at compile
// time in src/tool/file/laws.cpp.
#include "agtest.hpp"

#include "jibe/tool/file/args.hpp"
#include "jibe/tool/file/lines.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>

using json = nlohmann::json;
namespace f = jibe::tools::file;

namespace {

template <class R>
auto ok(R r) {
    REQUIRE_MESSAGE(r.has_value(), (r ? std::string{} : r.error().text));
    return *std::move(r);
}

template <class R>
std::string refused(R r) {
    REQUIRE_FALSE(r.has_value());
    CHECK((r.error().kind == f::Failure::Kind::InvalidArgs));
    return r.error().text;
}

bool has(const std::vector<std::string>& v, std::string_view s) {
    return std::ranges::find(v, s) != v.end();
}

}  // namespace

TEST_CASE("read args: path and range") {
    auto r = ok(f::parse_read({{"path", "a.cpp"}, {"start_line", 10}, {"end_line", 20}}));
    CHECK((r.args == f::ReadArgs{"a.cpp", 10, 20, ""}));
    CHECK(r.repairs.empty());
    CHECK((ok(f::parse_read({{"path", "a.cpp"}, {"symbol", "main"}})).args.symbol == "main"));
}

TEST_CASE("read args: offset/limit and numeric strings") {
    auto r = ok(f::parse_read({{"file_path", "a"}, {"offset", "5"}, {"limit", 10}}));
    CHECK((r.args == f::ReadArgs{"a", 5, 14, ""}));
    CHECK(has(r.repairs, "path:file_path"));
    CHECK(has(r.repairs, "start_line:offset"));
    CHECK(has(r.repairs, "end_line:limit"));
    // A limit without an offset counts from the top; below 1 is no bound.
    CHECK((ok(f::parse_read({{"path", "a"}, {"limit", 3}})).args == f::ReadArgs{"a", 0, 3, ""}));
    CHECK((ok(f::parse_read({{"path", "a"}, {"start_line", -4}})).args.start_line == 0));
    // A negative start is the end of the file; a limit beside it adds nothing.
    auto tail = ok(f::parse_read({{"path", "a"}, {"offset", -50}, {"limit", 10}}));
    CHECK((tail.args == f::ReadArgs{"a", 0, 0, "", 50}));
    CHECK(has(tail.repairs, "offset:tail"));
    CHECK((ok(f::parse_read({{"path", "a"}, {"start_line", "-3"}})).args.tail == 3));
    CHECK((refused(f::parse_read({{"path", "a"}, {"start_line", -2.5}})) == "`start_line` must be a line number"));
}

TEST_CASE("read args: refusals name the argument") {
    CHECK((refused(f::parse_read(json::object())).starts_with("`path` is required")));
    CHECK((refused(f::parse_read({{"path", ""}})).starts_with("`path` is required")));
    CHECK((refused(f::parse_read({{"path", "a"}, {"start_line", "ten"}})) == "`start_line` must be a line number"));
    CHECK((refused(f::parse_read({{"path", "a"}, {"end_line", 2.5}})) == "`end_line` must be a line number"));
    CHECK((refused(f::parse_read(json::array())) == "arguments must be a JSON object"));
}

TEST_CASE("edit args: the schema's own shape") {
    auto r = ok(f::parse_edit({{"path", "a"}, {"edits", {{{"old_text", "x"}, {"new_text", "y"}}}}}));
    REQUIRE((r.args.edits.size() == 1));
    CHECK((r.args.edits[0] == f::Edit{"x", "y", false}));
    CHECK(r.repairs.empty());
}

TEST_CASE("edit args: repairs open models need") {
    // edits sent as a JSON string (ollama#15645, vllm#46924)
    auto s = ok(f::parse_edit({{"path", "a"}, {"edits", R"([{"old_text":"x","new_text":"y"}])"}}));
    CHECK((s.args.edits.at(0) == f::Edit{"x", "y", false}));
    CHECK(has(s.repairs, "edits:stringified"));
    // one item sent flat, in another harness's spelling
    auto flat = ok(f::parse_edit({{"file_path", "a"}, {"old_string", "x"}, {"new_string", "y"}, {"replace_all", "true"}}));
    CHECK((flat.args.edits.at(0) == f::Edit{"x", "y", true}));
    CHECK(has(flat.repairs, "edits:flat"));
    CHECK(has(flat.repairs, "old_text:old_string"));
    // one item as an object; camelCase keys
    auto one = ok(f::parse_edit({{"path", "a"}, {"edits", {{"oldText", "x"}, {"newText", "y"}}}}));
    CHECK((one.args.edits.at(0) == f::Edit{"x", "y", false}));
    CHECK(has(one.repairs, "edits:object"));
    // an item sent as a JSON string
    auto item = ok(f::parse_edit({{"path", "a"}, {"edits", {R"({"old_text":"x","new_text":"y"})"}}}));
    CHECK(has(item.repairs, "edits[0]:stringified"));
}

TEST_CASE("edit args: refusals say what to send") {
    CHECK((refused(f::parse_edit({{"path", "a"}, {"edits", json::array()}}))
           == "`edits` is empty: pass at least one {old_text, new_text} item."));
    CHECK((refused(f::parse_edit({{"path", "a"}})) == "`edits` is required: a list of {old_text, new_text} items"));
    CHECK((refused(f::parse_edit({{"path", "a"}, {"edits", 3}})) == "`edits` must be a list of {old_text, new_text} items"));
    CHECK((refused(f::parse_edit({{"path", "a"}, {"edits", {{{"new_text", "y"}}}}}))
           == "edits[0] has no old_text. To insert, include a neighbouring line in old_text and repeat it in new_text."));
    CHECK((refused(f::parse_edit({{"path", "a"}, {"edits", {{{"old_text", "y"}}}}}))
           == "edits[0] has no new_text; \"\" deletes old_text."));
    CHECK((refused(f::parse_edit({{"path", "a"}, {"edits", {{{"old_text", 1}, {"new_text", "y"}}}}}))
           == "edits[0]: old_text and new_text must be strings"));
    CHECK((refused(f::parse_edit({{"path", "a"}, {"edits", {"not json"}}}))
           == "edits[0] must be an object with old_text and new_text"));
}

TEST_CASE("edit args: a flat call is refused in its own terms") {
    CHECK((refused(f::parse_edit({{"path", "a"}, {"new_text", "y"}})).starts_with("`old_text` is required. To insert")));
    CHECK((refused(f::parse_edit({{"path", "a"}, {"old_string", "y"}})) == "`new_text` is required; \"\" deletes old_text."));
    CHECK((refused(f::parse_edit({{"path", "a"}, {"old_text", 1}, {"new_text", "y"}}))
           == "old_text and new_text must be strings"));
}

TEST_CASE("edit args: deletion and flat keys beside an empty edits") {
    auto del = ok(f::parse_edit({{"path", "a"}, {"old_string", "x"}, {"new_string", ""}}));
    CHECK((del.args.edits.at(0) == f::Edit{"x", "", false}));
    for (const json& empty : {json::array(), json("[]")}) {
        auto r = ok(f::parse_edit({{"path", "a"}, {"edits", empty}, {"old_text", "x"}, {"new_text", "y"}}));
        CHECK((r.args.edits.at(0) == f::Edit{"x", "y", false}));
        CHECK(has(r.repairs, "edits:flat"));
    }
}

TEST_CASE("edit args: replace_all, regex, expected_replacements") {
    auto item = [](json extra) {
        json e = {{"old_text", "x"}, {"new_text", "y"}};
        e.update(extra);
        return f::parse_edit({{"path", "a"}, {"edits", json::array({e})}});
    };
    CHECK((ok(item({{"replace_all", 1}})).args.edits.at(0).replace_all));
    CHECK_FALSE((ok(item({{"replace_all", "0"}})).args.edits.at(0).replace_all));
    // replace_all wins over replaceAll, whichever comes first in the object
    CHECK((ok(item({{"replaceAll", false}, {"replace_all", true}})).args.edits.at(0).replace_all));
    CHECK(has(ok(item({{"replaceAll", true}})).repairs, "replace_all:replaceAll"));
    CHECK((refused(item({{"replace_all", "yes"}})) == "edits[0]: replace_all must be true or false"));
    // regex: refused when asked for, ignored when off
    CHECK((refused(item({{"regex", true}})).starts_with("edits[0]: regex is not supported")));
    CHECK((refused(item({{"regex", "on"}})).starts_with("edits[0]: regex is not supported")));
    CHECK((ok(item({{"regex", false}})).args.edits.at(0) == f::Edit{"x", "y", false}));
    // expected_replacements: a count of 1 or more
    auto counted = ok(item({{"expected_replacements", "3"}}));
    CHECK((counted.args.edits.at(0) == f::Edit{"x", "y", false, 3}));
    CHECK(has(counted.repairs, "edits[0]:expected_replacements"));
    CHECK((refused(item({{"expected_replacements", 0}})) == "edits[0]: expected_replacements must be a whole number, 1 or more"));
    CHECK((refused(item({{"expected_replacements", 1.5}})).starts_with("edits[0]: expected_replacements")));
}

TEST_CASE("write args: content, empty content, aliases") {
    CHECK((ok(f::parse_write({{"path", "a"}, {"content", "x"}})).args == f::WriteArgs{"a", "x"}));
    CHECK((ok(f::parse_write({{"path", "a"}, {"content", ""}})).args == f::WriteArgs{"a", ""}));
    auto r = ok(f::parse_write({{"file_path", "a"}, {"file_text", "x"}}));
    CHECK((r.args == f::WriteArgs{"a", "x"}));
    CHECK(has(r.repairs, "content:file_text"));
    CHECK((refused(f::parse_write({{"path", "a"}})).starts_with("`content` is required")));
    CHECK((refused(f::parse_write({{"path", "a"}, {"content", {{"k", 1}}}})) == "`content` must be a string"));
}

TEST_CASE("read window: the real caps") {
    std::string lines;
    for (int i = 0; i < 2001; ++i) lines += "x\n";
    auto s = f::select(lines, 0, 0);
    REQUIRE(s.has_value());
    CHECK((s->last == f::kMaxLines));
    CHECK(s->body.ends_with("[lines 1-2000 of 2001; start_line=2001 continues]\n"));
    // 60 KB: lines of 1000 bytes stop at 60.
    std::string wide;
    for (int i = 0; i < 100; ++i) wide += std::string(999, 'y') + "\n";
    auto w = f::select(wide, 0, 0);
    REQUIRE(w.has_value());
    CHECK((w->last == 60));
}
