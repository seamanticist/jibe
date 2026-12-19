// OAuth login routing — every OAuth provider must open a sign-in panel.
//
// The login flows launch an OAuth provider through the shared device-code
// launcher (device_login). An oauth_native row without it would have no
// panel to open, so picking it would fall through to the API-key prompt.

#include "agtest.hpp"

#include "jibe/provider/registry.hpp"

TEST_CASE("login routing: every OAuth-native provider has a launcher") {
    namespace pr = jibe::provider;

    int native = 0;
    for (const auto& p : pr::providers()) {
        if (!p.oauth_native) continue;
        ++native;
        CHECK(p.device_login);
    }
    CHECK(native >= 1);   // kimi at least
}
