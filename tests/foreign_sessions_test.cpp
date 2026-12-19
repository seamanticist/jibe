// foreign_sessions_test.cpp — reading Claude Code sessions.
//
// Fixtures are trimmed copies of real session lines, including Claude Code's
// split assistant lines and rewinds.

#include "xibe/foreign/sessions.hpp"
#include "xibe/provider/anthropic/transport.hpp"
#include "xibe/provider/openai/transport.hpp"
#include "xibe/provider/provider.hpp"

#include "agtest.hpp"

#include <nlohmann/json.hpp>

#include <set>
#include <string>

using namespace xibe;
namespace fg = xibe::foreign;

namespace {

std::string lines(std::initializer_list<const char*> ls) {
    std::string s;
    for (auto l : ls) { s += l; s += '\n'; }
    return s;
}

}  // namespace

TEST_CASE("claude: chain from the newest leaf, tools mapped, sidechains out") {
    const std::string text = lines({
        R"({"type":"queue-operation","operation":"enqueue","sessionId":"cc-1"})",
        R"({"parentUuid":null,"isSidechain":false,"type":"user","message":{"role":"user","content":"read the readme"},"uuid":"u1","timestamp":"2026-08-01T19:13:19.621Z","cwd":"/home/me/proj","sessionId":"cc-1","entrypoint":"cli"})",
        R"({"parentUuid":"u1","isSidechain":false,"type":"assistant","message":{"id":"msg_1","role":"assistant","model":"claude-opus-4-7","content":[{"type":"thinking","thinking":"Let me look.","signature":"sig-secret"}]},"uuid":"a1","timestamp":"2026-08-01T19:13:20.000Z","cwd":"/home/me/proj","sessionId":"cc-1"})",
        R"({"parentUuid":"a1","isSidechain":false,"type":"assistant","message":{"id":"msg_1","role":"assistant","model":"claude-opus-4-7","content":[{"type":"tool_use","id":"toolu_1","name":"Read","input":{"file_path":"/home/me/proj/README.md"}}],"usage":{"input_tokens":10,"output_tokens":20,"cache_read_input_tokens":300}},"uuid":"a2","timestamp":"2026-08-01T19:13:21.000Z","sessionId":"cc-1"})",
        R"({"parentUuid":"a2","isSidechain":false,"type":"user","message":{"role":"user","content":[{"type":"tool_result","tool_use_id":"toolu_1","content":"# Proj\nhello"}]},"uuid":"u2","timestamp":"2026-08-01T19:13:22.000Z","sessionId":"cc-1"})",
        R"({"parentUuid":"u2","isSidechain":true,"type":"assistant","message":{"id":"msg_side","role":"assistant","content":[{"type":"text","text":"subagent noise"}]},"uuid":"s1","sessionId":"cc-1"})",
        R"({"parentUuid":"u2","isSidechain":false,"type":"assistant","message":{"id":"msg_2","role":"assistant","model":"claude-opus-4-7","content":[{"type":"text","text":"Rewound answer"}]},"uuid":"a3old","timestamp":"2026-08-01T19:13:23.000Z","sessionId":"cc-1"})",
        R"({"parentUuid":"u2","isSidechain":false,"type":"assistant","message":{"id":"msg_3","role":"assistant","model":"claude-opus-4-7","content":[{"type":"text","text":"It says hello."},{"type":"tool_use","id":"toolu_2","name":"Edit","input":{"file_path":"/home/me/proj/README.md","old_string":"hello","new_string":"hi"}}]},"uuid":"a3","timestamp":"2026-08-01T19:13:24.000Z","sessionId":"cc-1"})",
        R"({"parentUuid":"a3","isSidechain":false,"type":"user","message":{"role":"user","content":[{"type":"tool_result","tool_use_id":"toolu_2","content":"ok","is_error":true}]},"uuid":"u3","timestamp":"2026-08-01T19:13:25.000Z","sessionId":"cc-1"})",
        R"({"type":"summary","summary":"Readme tweak","leafUuid":"u3"})",
    });
    const fg::Parsed p = fg::parse_claude(text);
    CHECK(p.session_id == "cc-1");
    CHECK(p.cwd == "/home/me/proj");
    CHECK(p.title == "Readme tweak");
    CHECK(!p.skip);

    REQUIRE(p.messages.size() == 3);
    CHECK(p.messages[0].text == "read the readme");

    const Message& a1 = p.messages[1];
    CHECK(a1.thinking == "Let me look.", "the split lines of one reply join up");
    CHECK(a1.thinking_signature.empty(), "signatures are dropped");
    REQUIRE(a1.tool_calls.size() == 1);
    CHECK(a1.tool_calls[0].name.value == "read");
    CHECK(a1.tool_calls[0].args["path"] == "/home/me/proj/README.md");
    CHECK(a1.tool_calls[0].output() == "# Proj\nhello");
    REQUIRE(a1.telemetry.has_value());
    CHECK(a1.telemetry->cache_read == 300);

    const Message& a3 = p.messages[2];
    CHECK(a3.text == "It says hello.", "the rewound branch is gone");
    REQUIRE(a3.tool_calls.size() == 1);
    CHECK(a3.tool_calls[0].name.value == "edit");
    CHECK(a3.tool_calls[0].args["edits"][0]["new_text"] == "hi");
    CHECK(a3.tool_calls[0].is_failed());
    for (const auto& m : p.messages) CHECK(m.text != "subagent noise");
}

TEST_CASE("claude: SDK runs are not the user's sessions") {
    const std::string text = lines({
        R"({"parentUuid":null,"type":"user","message":{"role":"user","content":"x"},"uuid":"u1","sessionId":"cc-2","entrypoint":"sdk-ts","cwd":"/p"})",
    });
    CHECK(fg::parse_claude(text).skip);
}

TEST_CASE("claude: a compact summary becomes a record") {
    const std::string text = lines({
        R"({"parentUuid":null,"type":"user","message":{"role":"user","content":"one"},"uuid":"u1","sessionId":"cc-3","cwd":"/p","entrypoint":"cli"})",
        R"({"parentUuid":"u1","type":"assistant","message":{"id":"m1","role":"assistant","content":[{"type":"text","text":"first"}]},"uuid":"a1","sessionId":"cc-3"})",
        R"({"parentUuid":"a1","type":"user","isCompactSummary":true,"message":{"role":"user","content":"Summary: asked one, answered first."},"uuid":"u2","sessionId":"cc-3"})",
        R"({"parentUuid":"u2","type":"user","message":{"role":"user","content":"two"},"uuid":"u3","sessionId":"cc-3"})",
    });
    const fg::Parsed p = fg::parse_claude(text);
    CHECK(p.messages.size() == 3);
    REQUIRE(p.compactions.size() == 1);
    CHECK(p.compactions[0].up_to_index == 2);
}

TEST_CASE("continuing: an imported session is a valid request on every dialect") {
    // A Claude Code session with a tool round and signed thinking, then one
    // turn typed in xibe.
    const std::string text = lines({
        R"({"parentUuid":null,"isSidechain":false,"type":"user","message":{"role":"user","content":"status?"},"uuid":"u1","timestamp":"2026-07-27T13:00:01.000Z","cwd":"/p","sessionId":"w1","entrypoint":"cli"})",
        R"({"parentUuid":"u1","isSidechain":false,"type":"assistant","message":{"id":"m1","role":"assistant","content":[{"type":"thinking","thinking":"check git","signature":"sig-secret"},{"type":"tool_use","id":"toolu_A","name":"Bash","input":{"command":"git status"}}]},"uuid":"a1","timestamp":"2026-07-27T13:00:02.000Z","sessionId":"w1"})",
        R"({"parentUuid":"a1","isSidechain":false,"type":"user","message":{"role":"user","content":[{"type":"tool_result","tool_use_id":"toolu_A","content":"clean"}]},"uuid":"u2","timestamp":"2026-07-27T13:00:03.000Z","sessionId":"w1"})",
        R"({"parentUuid":"u2","isSidechain":false,"type":"assistant","message":{"id":"m2","role":"assistant","content":[{"type":"text","text":"Clean tree."}]},"uuid":"a2","timestamp":"2026-07-27T13:00:04.000Z","sessionId":"w1"})",
    });
    Thread t = fg::to_thread(fg::Source::ClaudeCode, fg::parse_claude(text), "/x.jsonl", 1, 1);
    Message next; next.role = Role::User; next.text = "now run the tests";
    t.messages.push_back(next);

    // Anthropic Messages: every tool_use is answered by a tool_result.
    {
        const auto j = nlohmann::json::parse(xibe::provider::anthropic::messages_json_string(t));
        std::set<std::string> uses, results;
        for (const auto& m : j)
            for (const auto& b : m.value("content", nlohmann::json::array())) {
                if (b.value("type", "") == "tool_use") uses.insert(b.value("id", ""));
                if (b.value("type", "") == "tool_result") results.insert(b.value("tool_use_id", ""));
                CHECK(b.value("type", "") != "thinking", "no unsigned thinking replayed");
            }
        CHECK(!uses.empty());
        CHECK(uses == results, "anthropic: calls and results pair up");
        CHECK(j.back()["role"] == "user");
    }
    // OpenAI Chat: each tool_call id has a tool message.
    {
        const auto arr = xibe::provider::openai::build_messages(t);
        std::set<std::string> calls, answered;
        for (const auto& m : arr) {
            if (m.contains("tool_calls"))
                for (const auto& c : m["tool_calls"]) calls.insert(c.value("id", ""));
            if (m.value("role", "") == "tool") answered.insert(m.value("tool_call_id", ""));
        }
        CHECK(!calls.empty());
        CHECK(calls == answered, "chat: calls and results pair up");
    }
}

TEST_CASE("to_thread: stable id, provenance, summary, never auto-retitled") {
    fg::Parsed p;
    p.session_id = "019f-a";
    p.cwd = "/home/me/proj";
    Message u; u.role = Role::User; u.text = "fix the build please";
    Message a; a.role = Role::Assistant; a.text = "done";
    p.messages = {u, a};
    const Thread t = fg::to_thread(fg::Source::ClaudeCode, p, "/x/s.jsonl", 123, 456);
    CHECK(t.id == fg::thread_id_for(fg::Source::ClaudeCode, "019f-a"));
    CHECK(t.id.value.size() == 16);
    CHECK(t.id != fg::thread_id_for(fg::Source::ClaudeCode, "019f-b"), "sessions don't collide");
    REQUIRE(t.imported.has_value());
    CHECK(t.imported->source == "claude");
    CHECK(t.imported->size == 123);
    CHECK(t.imported->messages == 2);
    CHECK(t.workspace == "/home/me/proj");
    CHECK(t.title == "fix the build please");
    CHECK(t.message_count == 2);
    CHECK(t.auto_titled, "an imported thread keeps the name it had");
}
