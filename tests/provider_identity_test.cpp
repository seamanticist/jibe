// provider_identity_test — a provider's IDENTITY must survive an endpoint
// override, and every registry row must have a reachable model catalog.
//
// ── Why this test exists ─────────────────────────────────────────────────
//
// `Selection` carries two orthogonal facts: WHICH provider this is, and WHERE
// to dial it. They used to be collapsed — identity was re-derived on every
// query by comparing `openai_endpoint.label` against a literal:
//
//     bool is_kimi() const { return is_oauth_native() && label == "kimi"; }
//
// but the custom-host flow OVERWRITES that label with the user's base URL. So
// configuring a custom provider against an OAuth endpoint silently destroyed
// its identity: list_models_for fell past every arm to the generic /v1/models
// fetch, and the picker came up empty with no error.
//
// The fix resolves the registry row ONCE and reads identity off it. These
// tests pin that property: mutate the endpoint however you like, the row (and
// therefore the catalog mechanism) stays put.

#include <string>

#include "agtest.hpp"

#include "xibe/provider/registry.hpp"
#include "xibe/provider/selection.hpp"

using namespace xibe;
using namespace xibe::provider;

TEST_CASE("provider identity survives an endpoint override") {
    auto sel = parse_selection("kimi");
    CHECK(sel.provider_id() == "kimi");
    CHECK(sel.is_kimi());

    // The user points the same provider at their own base URL. This is what
    // the custom-host modal does: host, port and LABEL are all replaced.
    sel.openai_endpoint.host  = "kimi.internal.corp";
    sel.openai_endpoint.label = "kimi.internal.corp";

    // Identity is a property of the ROW, not of the display string — so the
    // catalog still routes to Kimi's own fetcher rather than degrading to
    // the generic /v1/models GET that returns nothing.
    CHECK(sel.provider_id() == "kimi");
    CHECK(sel.is_kimi());
}

TEST_CASE("identity is by registry id, never by display label") {
    // A genuinely unknown custom host has no registry identity at all, and
    // must not be mistaken for one of the OAuth-native backends.
    Selection unknown;
    unknown.kind = Kind::OpenAI;
    unknown.openai_endpoint.label = "not-a-provider.example";
    CHECK(unknown.provider_id().empty());
    CHECK_FALSE(unknown.is_kimi());
    CHECK_FALSE(unknown.is_oauth_native());
}

TEST_CASE("parse_selection carries the row for every registry provider") {
    // The property that makes identity survive: every id the registry knows
    // round-trips through parse_selection back to itself.
    for (const auto& p : providers()) {
        INFO("provider = " << std::string{p.id});
        const auto sel = parse_selection(p.id);
        CHECK(sel.provider_id() == p.id);
    }
}

TEST_CASE("the oauth-native backends are identified by id") {
    for (const char* id : {"kimi"}) {
        INFO("provider = " << id);
        const auto sel = parse_selection(id);
        CHECK(sel.provider_id() == id);
        CHECK(sel.is_oauth_native());
    }
}

TEST_CASE("an Anthropic selection carries its row") {
    // Anthropic never populates openai_endpoint, so its label keeps the struct
    // default — "openai". Deriving identity from that label would resolve the
    // WRONG row; carrying it cannot.
    const auto sel = parse_selection("anthropic");
    CHECK(sel.kind == Kind::Anthropic);
    CHECK(sel.provider_id() == "anthropic");
    CHECK_FALSE(sel.is_oauth_native());
}

TEST_CASE("a custom host naming a known provider adopts its row") {
    // A custom-host spec has no registry row, so it used to get the GENERIC
    // OpenAI defaults — /v1/models instead of the row's own models path — and
    // the picker came up empty with no error.
    for (const char* spec : {"api.kimi.com",
                             "api.kimi.com:443",
                             "https://api.kimi.com"}) {
        INFO("spec = " << spec);
        const auto sel = parse_selection(spec);
        CHECK(sel.provider_id() == "kimi");
        CHECK(sel.is_kimi());
        CHECK(sel.is_oauth_native());
        // The endpoint columns come from the row, so the catalog fetch hits
        // the row's models path rather than the generic /v1/models.
        CHECK(sel.openai_endpoint.models_path == "/coding/v1/models");
    }
}

TEST_CASE("a genuinely custom host keeps the endpoint the user typed") {
    // Adoption must NOT capture unrelated hosts: a real custom endpoint keeps
    // its own paths and gains no false identity.
    const auto sel = parse_selection("llm.internal.corp:8000");
    CHECK(sel.provider_id().empty());
    CHECK_FALSE(sel.is_oauth_native());
    CHECK(sel.openai_endpoint.host == "llm.internal.corp");
    CHECK(sel.openai_endpoint.port == 8000);
    CHECK(sel.openai_endpoint.models_path == "/v1/models");
}

// ── Routing: the registry row IS the routing decision ────────────────────
//
// long_lived_slot reads sel.row->route — one field, no derivation. The
// registry's routing_consistent() static_assert already proves the table
// coherent at compile time; these pin the RUNTIME face of the same
// contract: what dispatch actually sees for each id, and that a row-less
// (genuinely custom) selection falls to the per-call path.
#include "xibe/provider/dispatch.hpp"

TEST_CASE("routing: every long-lived provider maps to its unique slot") {
    auto slot_of = [](const char* spec) {
        return provider::long_lived_slot(provider::parse_selection(spec));
    };
    CHECK(slot_of("anthropic") == provider::RouteSlot::Anthropic);
    CHECK(slot_of("kimi")      == provider::RouteSlot::Kimi);
    // Per-call rows have no slot: served by the generic compat transport.
    CHECK(slot_of("groq")      == provider::RouteSlot::None);
    CHECK(slot_of("ollama")    == provider::RouteSlot::None);
    // A genuinely custom host has no row at all → per-call by construction.
    CHECK(slot_of("http://my-llama-box:8080/v1")
          == provider::RouteSlot::None);
}

TEST_CASE("routing: slot identity survives an endpoint override") {
    // The custom-host bug class this design retires: a custom spec naming a
    // known provider's host adopts its ROW — and with the row comes the
    // route slot, so it is served by the same long-lived transport (same
    // OAuth session), not silently degraded to the generic per-call path.
    auto sel = provider::parse_selection("https://api.kimi.com");
    CHECK(provider::long_lived_slot(sel) == provider::RouteSlot::Kimi);
}

TEST_CASE("routing: slot tags match the dispatch.turn route vocabulary") {
    // slot_tag feeds the `route=` field of the dispatch.turn log line; the
    // troubleshooting docs grep for these exact strings.
    CHECK(provider::slot_tag(provider::RouteSlot::Anthropic) == "anthropic-messages");
    CHECK(provider::slot_tag(provider::RouteSlot::Kimi)      == "kimi");
}

#include "xibe/provider/auth_state.hpp"
#include "xibe/store/store.hpp"

TEST_CASE("signed_in: a saved custom host counts, even with no key") {
    store::Settings s;
    auth::AuthView v;
    const std::string tls   = "https://pod-8888.proxy.runpod.net/v1";
    const std::string local = "http://127.0.0.1:8080/v1";
    CHECK_FALSE(provider::signed_in(tls, s, v));     // never added
    s.provider_keys[tls]   = "";                     // keyless remote host
    s.provider_keys[local] = "";                     // keyless local host
    CHECK(provider::signed_in(tls, s, v));
    CHECK(provider::signed_in(local, s, v));
    s.provider_keys[tls] = "sk-x";
    CHECK(provider::signed_in(tls, s, v));
}

TEST_CASE("signed_in: hosted presets still need a real key") {
    store::Settings s;
    auth::AuthView v;
    s.provider_keys["groq"] = "";
    CHECK_FALSE(provider::signed_in("groq", s, v));
    s.provider_keys["groq"] = "gsk-x";
    CHECK(provider::signed_in("groq", s, v));
    // An empty id is Anthropic, never a custom host.
    CHECK_FALSE(provider::signed_in("", s, v));
}
