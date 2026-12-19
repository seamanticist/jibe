// wire_fragmentation_test — tool arguments survive any legal framing.
//
// A streaming protocol may deliver a tool call's arguments as incremental
// fragments, as one authoritative snapshot, or as both; which one you get is
// a property of the SERVER. The decoded arguments must be identical either
// way. This file checks unseen()'s algebra and the chat-completions dialect.

#include <map>
#include <string>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include "agtest.hpp"

#include "xibe/provider/openai/transport.hpp"
#include "xibe/provider/wire/streamed.hpp"
#include "xibe/runtime/msg.hpp"

using namespace xibe;
using json = nlohmann::json;

template <class Leaf>
static const Leaf* leaf(const Msg& m) {
    const Leaf* found = nullptr;
    std::visit([&](const auto& domain) {
        std::visit([&](const auto& l) {
            if constexpr (std::is_same_v<std::decay_t<decltype(l)>, Leaf>)
                found = &l;
        }, domain);
    }, m);
    return found;
}

// ── unseen()'s algebra ───────────────────────────────────────────────────

TEST_CASE("unseen: a snapshot after fragments adds nothing") {
    std::string have;
    CHECK(provider::wire::unseen(have, "{\"a\":", false) == "{\"a\":");
    CHECK(provider::wire::unseen(have, "1}", false) == "1}");
    CHECK(provider::wire::unseen(have, "{\"a\":1}", true).empty());
    CHECK(have == "{\"a\":1}");
}

TEST_CASE("unseen: a snapshot with no fragments yields all of it, once") {
    std::string have;
    CHECK(provider::wire::unseen(have, "{\"a\":1}", true) == "{\"a\":1}");
    CHECK(provider::wire::unseen(have, "{\"a\":1}", true).empty());
}

TEST_CASE("unseen: a snapshot extending fragments yields only the tail") {
    std::string have;
    CHECK(provider::wire::unseen(have, "{\"a\":", false) == "{\"a\":");
    CHECK(provider::wire::unseen(have, "{\"a\":1}", true) == "1}");
    CHECK(have == "{\"a\":1}");
}

TEST_CASE("unseen: a shorter snapshot never retracts emitted bytes") {
    std::string have;
    CHECK(provider::wire::unseen(have, "{\"a\":1}", false) == "{\"a\":1}");
    CHECK(provider::wire::unseen(have, "{\"a\":", true).empty());
    CHECK(have == "{\"a\":1}");
}

// ── The chat-completions dialect ─────────────────────────────────────────
//
// The same duality exists on /chat/completions: `delta.tool_calls[].function
// .arguments` normally carries FRAGMENTS, but a coalescing proxy may repeat
// the COMPLETE arguments in successive chunks. Blind concatenation turns that
// into `{"a":1}{"a":1}` — unparseable, and it fails as "invalid args".

static std::string decode_chat_args(const std::vector<std::string>& chunks) {
    std::string bytes;
    for (const auto& c : chunks) bytes += "data: " + c + "\n\n";
    bytes += "data: [DONE]\n\n";
    std::string out;
    for (const auto& m : provider::openai::parse_sse_for_test(bytes, {"grep"}))
        if (auto* d = leaf<StreamToolUseDelta>(m)) out += d->partial_json;
    return out;
}

TEST_CASE("chat: coalesced tool arguments are not concatenated") {
    const std::string args = R"({"pattern":"x"})";
    const std::string esc  = json(args).dump();
    // A proxy that repeats the full arguments in every chunk.
    std::vector<std::string> sse = {
        R"({"choices":[{"delta":{"tool_calls":[{"index":0,"id":"call_1",)"
        R"("function":{"name":"grep","arguments":)" + esc + "}}]}}]}",
        R"({"choices":[{"delta":{"tool_calls":[{"index":0,)"
        R"("function":{"arguments":)" + esc + "}}]}}]}",
        R"({"choices":[{"delta":{},"finish_reason":"tool_calls"}]})",
    };
    CHECK(decode_chat_args(sse) == args);
}

TEST_CASE("chat: genuine fragments still assemble") {
    std::vector<std::string> sse = {
        R"({"choices":[{"delta":{"tool_calls":[{"index":0,"id":"call_1",)"
        R"("function":{"name":"grep","arguments":"{\"pattern\":"}}]}}]})",
        R"({"choices":[{"delta":{"tool_calls":[{"index":0,)"
        R"("function":{"arguments":"\"x\"}"}}]}}]})",
        R"({"choices":[{"delta":{},"finish_reason":"tool_calls"}]})",
    };
    CHECK(decode_chat_args(sse) == R"({"pattern":"x"})");
}
