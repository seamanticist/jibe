#pragma once
// jibe::util::identity — the ONE place jibe states who it is to a
// remote service.
//
// ────────────────────────────────────────────────────────────────────
// Why this file exists
// ────────────────────────────────────────────────────────────────────
// App attribution (issue #74) turned jibe's name and homepage from
// cosmetic strings into values a REMOTE SERVICE keys records on: OpenRouter
// credits a request to an app page identified by the URL we send, and some
// models only serve a client that names itself. A fact a vendor builds a
// record around deserves exactly one definition, not a literal typed into
// whichever transport needed it that day.
//
// Scope: this is jibe describing ITSELF — a name and a URL. It is not a
// place for per-vendor protocol headers. Those belong on the provider row
// (ProviderDescriptor::attribution) or, for request-shaped junk like
// Copilot's editor block, on Endpoint::extra_headers.
//
// Not here (deliberately): the User-Agent string. "jibe/<version>" is
// ::jibe::user_agent() in jibe/version.hpp, next to the version.

#include <string_view>

namespace jibe::util::identity {

// The product name, as a human should see it in someone else's dashboard.
// Lowercase because that is how jibe is spelled everywhere else (binary,
// repo, docs); a vendor leaderboard showing "jibe" is correct, "Jibe"
// is a different product that does not exist.
inline constexpr std::string_view name = "jibe";

// The canonical home page. This is the identifier OpenRouter (and anything
// like it) keys an app page on, so it must be the real public URL and must
// stay stable — changing it does not rename an app page, it creates a new
// one and orphans the old. https, no trailing slash.
inline constexpr std::string_view url = "https://github.com/seamanticist/jibe";

// The OpenRouter marketplace category: a terminal coding agent.
inline constexpr std::string_view category = "cli-agent";

}  // namespace jibe::util::identity
