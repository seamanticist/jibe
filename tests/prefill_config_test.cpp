// prefill_config_test - the runtime facts the static_asserts in
// src/domain/prefill_config.cpp cannot see: the live native registry.

#include "agtest.hpp"

#include "jibe/domain/prefill_config.hpp"
#include "jibe/tool/registry.hpp"

#include <optional>
#include <string>

namespace pf = jibe::prefill;
namespace tools = jibe::tools;

// kTools (what prompt text may name) and the registry (what a request can
// carry) are one set: a tool in only one would be named but never sent, or
// sent but never named.
TEST_CASE("prefill::kTools is the native registry") {
    std::string missing, stale;
    for (const auto& t : tools::native_registry())
        if (t.origin == tools::ToolOrigin::Native && pf::tool_index(t.name.value) == pf::kTools.size())
            missing += t.name.value + " ";
    for (auto n : pf::kTools) {
        bool found = false;
        for (const auto& t : tools::native_registry()) found = found || t.name.value == n;
        if (!found) stale += std::string{n} + " ";
    }
    check(missing.empty(), "add to prefill::kTools: " + missing);
    check(stale.empty(), "remove from prefill::kTools: " + stale);
}

// The 64 KiB boundaries of verify_identity. Runtime, not static_assert: a
// 64 KiB string walked at compile time exceeds clang's and MSVC's step limit.
TEST_CASE("identity size cap boundaries") {
    using E = pf::IdentityError;
    const std::string at_cap(pf::kIdentityMaxBytes, 'x');
    const std::string over_cap(pf::kIdentityMaxBytes + 1, 'x');
    auto err = [](std::string_view b, bool ok) {
        const auto r = pf::verify_identity(b, ok);
        return r ? std::optional<E>{} : std::optional<E>{r.error()};
    };
    check(err(over_cap, true) == E::TooLarge, "one byte over the cap is refused");
    // Size and encoding are reported before approval, so the pane says what
    // to fix before asking for approval.
    check(err(over_cap, false) == E::TooLarge, "size is checked before approval");
    check(err(at_cap, false) == E::NotApproved, "at the cap, approval decides");
    const auto ok = pf::verify_identity(at_cap, true);
    check(ok.has_value() && ok->size() == pf::kIdentityMaxBytes, "exactly the cap is accepted");
}
