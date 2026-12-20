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
    CHECK((refused(f::parse_edit({{"path", "a"}, {"edits", {{{"new_text", "y"}}}}})) == "edits[0] has no old_text"));
    CHECK((refused(f::parse_edit({{"path", "a"}, {"edits", {{{"old_text", "y"}}}}})) == "edits[0] has no new_text"));
    CHECK((refused(f::parse_edit({{"path", "a"}, {"edits", {{{"old_text", 1}, {"new_text", "y"}}}}}))
           == "edits[0]: old_text and new_text must be strings"));
    CHECK((refused(f::parse_edit({{"path", "a"}, {"edits", {"not json"}}}))
           == "edits[0] must be an object with old_text and new_text"));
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
