// SPDX-License-Identifier: MIT
#pragma once
// The web tools' transport: one HTTPS request, redirects followed, every hop SSRF-checked.
// Tools take the transport as a callable so tests can script replies without a network.

#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace jibe::tools::web {

struct HttpRequest {
    std::string method = "GET";
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
};

struct HttpResponse {
    int         status = 0;     // 0: transport failure, see `error`
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string error;
};

using Send = std::function_ref<HttpResponse(const HttpRequest&)>;

// Loopback, private, link-local, metadata and unspecified hosts, in every IPv4 spelling inet_aton accepts.
[[nodiscard]] bool host_blocked(std::string_view host);

// jibe's HTTP client, TLS only: follows up to 5 redirects, checks each hop's host, drops credentials
// on a cross-origin hop, and returns 4xx/5xx as a response. Never throws.
[[nodiscard]] HttpResponse send(const HttpRequest& req);

}  // namespace jibe::tools::web
