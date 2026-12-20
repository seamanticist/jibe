// SPDX-License-Identifier: MIT
#pragma once
// Tool blocks: what a model is told about `web_fetch` and `web_search`, as sent.
// Registered in src/tool/web/tools.cpp. No logic in this file.

#include "jibe/tool/blocks/block.hpp"

#include <string_view>

namespace jibe::tools::blocks::web_fetch {

inline constexpr std::string_view kDescription = R"md(Fetch a URL (HTTPS, follows redirects; every hop is SSRF-checked and credentials are dropped on a cross-origin redirect). For HTML pages, returns extracted text with links preserved as [text](url), not raw HTML; legacy charsets are decoded to UTF-8. Returns up to `max_chars` (default 64000) of text; long pages say where the next page starts (`start_char`). Supports #fragment to clip the output to that section. Repeat fetches in this session are served from a cache (noted in the header). Pages that need JavaScript are flagged; `render: "jina"` renders them via r.jina.ai, a third party, so it is opt-in only.)md";

inline constexpr ArgText kArgs[] = {
    {"description", R"md(One-line summary shown in the UI. Optional.)md"},
    {"url", R"md(The URL to fetch (https only))md"},
    {"method", R"md(HTTP method (default: GET))md"},
    {"headers", R"md(Additional headers as key-value pairs)md"},
    {"render", R"md("none" (default) or "jina": render a JavaScript-only page through r.jina.ai. Sends the URL to that third party, so it is never automatic and is refused for URLs carrying credentials/tokens.)md"},
    {"max_chars", R"md(Max characters of extracted text to return (default and maximum 64000).)md"},
    {"start_char", R"md(Start offset into the extracted text, to page through a long document (the footer says where the next page starts).)md"},
};

} // namespace jibe::tools::blocks::web_fetch

namespace jibe::tools::blocks::web_search {

inline constexpr std::string_view kDescription = R"md(Search the web. Tries the configured search services in order until one returns results. Output is `[via ENGINE]` followed by numbered title / URL / snippet for each hit. A snippet is short; open a result's page before relying on it. Standard search operators work in the query: `site:docs.python.org`, `"exact phrase"`, `-exclude`; or pass allowed_domains / blocked_domains to filter results. Duplicate URLs (AMP / mobile / archive mirrors) are auto-deduped. Cite the URL of any result you use.)md";

inline constexpr ArgText kArgs[] = {
    {"description", R"md(One-line summary shown in the UI. Optional.)md"},
    {"query", R"md(Search query)md"},
    {"count", R"md(Max results (default: 10))md"},
    {"allowed_domains", R"md(Only return results from these domains (subdomains included), e.g. ["docs.python.org", "github.com"].)md"},
    {"blocked_domains", R"md(Never return results from these domains (subdomains included).)md"},
};

} // namespace jibe::tools::blocks::web_search
