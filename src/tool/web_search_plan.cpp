// web_search_plan.cpp — see the header.

#include "jibe/tool/web_search_plan.hpp"

#include "jibe/tool/web_search_policy.hpp"
#include "jibe/tool/web_search_secret.hpp"

#include <algorithm>
#include <chrono>

namespace jibe::tools::web_search_plan {

web::WebSearchPlan build_plan(const web_search_cfg::Config& c,
                                  const KeyLookup& key_of) {
    web::WebSearchPlan plan;
    // Two lower-case letters or nothing: the value ends up in a request.
    if (c.language.size() == 2 && c.language[0] >= 'a' && c.language[0] <= 'z'
        && c.language[1] >= 'a' && c.language[1] <= 'z')
        plan.language = c.language;

    for (const std::string* id : {&c.primary, &c.secondary, &c.fallback}) {
        if (id->empty() || *id == "none") continue;
        const auto* svc = web::find_web_search_service(*id);
        if (!svc) continue;
        const bool dup = std::any_of(plan.slots.begin(), plan.slots.end(),
            [&](const web::WebSearchSlot& s) { return s.service == *id; });
        if (dup) continue;

        web::WebSearchSlot slot;
        slot.service = *id;
        if (svc->needs_key && key_of) slot.api_key = key_of(*id);
        const std::string prefix = *id + ".";
        for (const auto& [k, v] : c.dials)
            if (k.size() > prefix.size() && k.compare(0, prefix.size(), prefix) == 0)
                slot.dials.emplace_back(k.substr(prefix.size()), v);
        plan.slots.push_back(std::move(slot));
    }
    // Nothing usable (all three unset or unknown): fall back to the key-less
    // default rather than leave web_search with no way to answer.
    if (plan.slots.empty()) {
        auto d = web::default_web_search_plan();
        d.language = plan.language;
        return d;
    }
    return plan;
}

web::WebSearchPlan current_plan() {
    auto p = build_plan(web_search_policy::current(),
                        [](std::string_view s) { return web_search_secret::load(s); });
    p.now = std::chrono::system_clock::now();   // the service builders read no clock
    return p;
}

} // namespace jibe::tools::web_search_plan
