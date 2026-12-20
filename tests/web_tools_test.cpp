// web_fetch / web_search through a scripted transport (no network): SSRF refusal,
// HTML-to-text extraction, jina opt-in, cache, paging, charsets, the search
// fallback chain and domain filters. Ported from mcp-cpp's tests/web_tools_test.cpp.
// The fetch cache is process-wide, so every case uses its own hosts.

#include "agtest.hpp"

#include "jibe/tool/web/http.hpp"
#include "jibe/tool/tool.hpp"
#include "jibe/tool/web/tools.hpp"

#include <nlohmann/json.hpp>

#include <string>
#include <utility>
#include <vector>

using namespace jibe::tools;
using web::HttpRequest;
using web::HttpResponse;
using json = nlohmann::json;

namespace {

// Replies keyed on a URL substring; records every URL asked for.
struct FakeHttp {
    std::vector<std::pair<std::string, HttpResponse>> rules;
    std::vector<std::string> seen_urls;

    HttpResponse operator()(const HttpRequest& req) {
        seen_urls.push_back(req.url);
        for (auto& [needle, resp] : rules)
            if (req.url.find(needle) != std::string::npos) return resp;
        HttpResponse r;
        r.error = "no rule for " + req.url;
        return r;
    }
};

HttpResponse html_resp(std::string body) {
    HttpResponse r;
    r.status = 200;
    r.headers.push_back({"content-type", "text/html; charset=utf-8"});
    r.body = std::move(body);
    return r;
}

// The text of a call's result, ok or not.
std::pair<bool, std::string> fetch(FakeHttp& http, const json& args, bool jina = true) {
    auto r = web::fetch(agtest::cap(), http, args, jina);
    return r ? std::pair{true, r->text} : std::pair{false, r.error().detail};
}

std::pair<bool, std::string> search(FakeHttp& http, const json& args) {
    auto r = web::search(http, web::default_web_search_plan(), args);
    return r ? std::pair{true, r->text} : std::pair{false, r.error().detail};
}

bool refused_as_internal(const std::pair<bool, std::string>& r) {
    return !r.first && (r.second.find("SSRF") != std::string::npos || r.second.find("loopback") != std::string::npos
                        || r.second.find("private") != std::string::npos);
}

}  // namespace

TEST_CASE("web_fetch: HTML to text keeps links and drops navigation") {
    FakeHttp http;
    http.rules.push_back({"clean.test",
        html_resp("<html><head><title>T</title></head><body>"
                  "<main><h1>Hello World</h1>"
                  "<p>This is a reasonably long paragraph of real prose so that "
                  "the nav-line filter keeps it, and it contains a "
                  "<a href=\"https://dest.test/x\">link text</a> in the middle "
                  "of the sentence which should survive extraction.</p>"
                  "<nav>Home About Pricing Contact</nav></main></body></html>")});
    const auto r = fetch(http, {{"url", "https://clean.test/page"}});
    REQUIRE(r.first);
    CHECK(r.second.find("Hello World") != std::string::npos);
    CHECK(r.second.find("[link text](https://dest.test/x)") != std::string::npos);
    CHECK(r.second.find("Home About") == std::string::npos);
}

TEST_CASE("web_fetch: internal hosts are refused in every spelling, public ones are not") {
    FakeHttp http;
    for (const char* u : {"https://127.0.0.1/secret",
                          "https://2130706433/",     // 127.0.0.1 as 32-bit decimal
                          "https://0x7f000001/",     // hex
                          "https://017700000001/",   // octal
                          "https://127.1/",          // short A.D form
                          "https://0x7f.0.0.1/",     // mixed radix per part
                          "https://2852039166/",     // 169.254.169.254, cloud metadata
                          "https://192.168.1.1/"}) {
        INFO(u);
        CHECK(refused_as_internal(fetch(http, {{"url", u}})));
    }
    CHECK(http.seen_urls.empty());
    CHECK_FALSE(refused_as_internal(fetch(http, {{"url", "https://8.8.8.8/"}})));
    CHECK_FALSE(fetch(http, {{"url", "http://plain.test"}}).first);
}

TEST_CASE("web_fetch: a JavaScript-only page goes to r.jina.ai only when asked, never with a token") {
    std::string shell = "<html><body><div id=\"root\"></div>";
    for (int i = 0; i < 10; ++i) shell += "<script src=\"/a" + std::to_string(i) + ".js\"></script>";
    shell += "</body></html>";
    FakeHttp http;
    http.rules.push_back({"r.jina.ai", [] { HttpResponse r; r.status = 200; r.body = std::string(3000, 'J'); return r; }()});
    http.rules.push_back({"spa.test", html_resp(shell)});

    auto r = fetch(http, {{"url", "https://spa.test/app"}});
    CHECK(r.first);
    CHECK(r.second.find("need JavaScript") != std::string::npos);
    for (const auto& u : http.seen_urls) CHECK(u.find("jina") == std::string::npos);

    r = fetch(http, {{"url", "https://spa.test/app2"}, {"render", "jina"}});
    CHECK(r.second.find("via r.jina.ai") != std::string::npos);

    http.seen_urls.clear();
    r = fetch(http, {{"url", "https://spa.test/cb?access_token=abc"}, {"render", "jina"}});
    CHECK(r.second.find("refused") != std::string::npos);
    for (const auto& u : http.seen_urls) CHECK(u.find("jina") == std::string::npos);

    // JIBE_NO_JINA turns rendering off even when asked.
    http.seen_urls.clear();
    r = fetch(http, {{"url", "https://spa.test/app3"}, {"render", "jina"}}, /*jina=*/false);
    for (const auto& u : http.seen_urls) CHECK(u.find("jina") == std::string::npos);
}

TEST_CASE("web_fetch: paging, the cache and legacy charsets") {
    FakeHttp http;
    HttpResponse big;
    big.status = 200;
    big.headers.push_back({"content-type", "text/plain"});
    big.body = std::string(5000, 'a') + std::string(5000, 'b');
    http.rules.push_back({"big.test", big});
    HttpResponse latin;
    latin.status = 200;
    latin.headers.push_back({"content-type", "text/plain; charset=ISO-8859-1"});
    latin.body = "caf\xE9 \x93quoted\x94";
    http.rules.push_back({"latin.test", latin});

    const auto r1 = fetch(http, {{"url", "https://big.test/doc"}, {"max_chars", 6000}});
    CHECK(r1.second.find("pass start_char=6000") != std::string::npos);
    CHECK(r1.second.find("of 10000") != std::string::npos);
    const auto r2 = fetch(http, {{"url", "https://big.test/doc"}, {"max_chars", 6000}, {"start_char", 6000}});
    CHECK(r2.second.find("cached") != std::string::npos);
    CHECK(http.seen_urls.size() == 1);
    CHECK(r2.second.find("bbbb") != std::string::npos);
    CHECK(r2.second.find("aaaa") == std::string::npos);

    // A page longer than the default keeps its paging footer after the dispatcher's cut, and an
    // oversized max_chars is clamped to what that cut lets through.
    HttpResponse huge;
    huge.status = 200;
    huge.headers.push_back({"content-type", "text/plain"});
    huge.body = std::string(150'000, 'h');
    http.rules.push_back({"huge.test", huge});
    const auto& def = web::fetch_def();
    for (const json& extra : {json::object(), json{{"max_chars", 200'000}}}) {
        json args = {{"url", "https://huge.test/doc"}};
        args.update(extra);
        const auto r = fetch(http, args);
        const auto cut = jibe::tool::detail::apply_output_budget(r.second, def.max_output_chars,
                                                                  def.output_truncation);
        CHECK(cut.find("pass start_char=64000 for more]") != std::string::npos);
    }

    const auto r3 = fetch(http, {{"url", "https://latin.test/"}});
    CHECK(r3.second.find("caf\xC3\xA9") != std::string::npos);
    CHECK(r3.second.find("\xE2\x80\x9Cquoted\xE2\x80\x9D") != std::string::npos);   // cp1252 quotes

    // Credentials bypass the cache; a stringified headers object is read too.
    const auto before = http.seen_urls.size();
    (void)fetch(http, {{"url", "https://big.test/doc"}, {"headers", json{{"Authorization", "Bearer x"}}}});
    (void)fetch(http, {{"url", "https://big.test/doc"}, {"headers", R"({"Cookie": "a=b"})"}});
    CHECK(http.seen_urls.size() == before + 2);
}

TEST_CASE("web_search: the first service that answers is used") {
    FakeHttp http;
    http.rules.push_back({"search.brave.com",
        html_resp("<div class=\"snippet svelte-x\">"
                  "<a href=\"https://result.test/page\" class=\"l1\">x</a>"
                  "<div class=\"title svelte-y\">Result Title</div>"
                  "<div class=\"generic-snippet svelte-z\">A useful snippet.</div>"
                  "</div>")});
    const auto r = search(http, {{"query", "test query"}});
    REQUIRE(r.first);
    CHECK(r.second.find("[via Brave Free]") != std::string::npos);
    CHECK(r.second.find("Result Title") != std::string::npos);
    CHECK(r.second.find("https://result.test/page") != std::string::npos);
    CHECK_FALSE(search(http, json::object()).first);   // query is required
}

TEST_CASE("web_search: allowed and blocked domains filter by host suffix") {
    FakeHttp http;
    std::string page;
    for (const char* u : {"https://docs.python.org/3/a", "https://evil-python.org/b",
                          "https://www.python.org/c", "https://spam.test/d"})
        page += std::string("<div class=\"snippet svelte-x\"><a href=\"") + u + "\" class=\"l1\">x</a>"
                "<div class=\"title svelte-y\">T " + u + "</div>"
                "<div class=\"generic-snippet svelte-z\">s</div></div>";
    http.rules.push_back({"search.brave.com", html_resp(page)});

    const auto r = search(http, {{"query", "asyncio"}, {"allowed_domains", json::array({"python.org"})}});
    CHECK(r.second.find("docs.python.org") != std::string::npos);
    CHECK(r.second.find("www.python.org") != std::string::npos);
    CHECK(r.second.find("evil-python.org") == std::string::npos);   // suffix, not substring
    CHECK(r.second.find("spam.test") == std::string::npos);
    CHECK(http.seen_urls.back().find("site") != std::string::npos);   // steered the engine

    // A stringified list is read as a list.
    const auto b = search(http, {{"query", "asyncio"}, {"blocked_domains", R"(["spam.test", "docs.python.org"])"}});
    CHECK(b.second.find("spam.test") == std::string::npos);
    CHECK(b.second.find("docs.python.org") == std::string::npos);
    CHECK(b.second.find("www.python.org") != std::string::npos);
}

TEST_CASE("web tools: effects come from the spec catalog") {
    CHECK(web::fetch_def().effects.has(Effect::Net));
    CHECK(web::search_def().effects.has(Effect::Net));
    CHECK(web::fetch_def().input_schema["required"] == json::array({"url"}));
    CHECK(web::search_def().input_schema["properties"].contains("description"));
}
