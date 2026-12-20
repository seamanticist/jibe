// SPDX-License-Identifier: MIT
#pragma once
// What a request carries: every tool in the caller's pool goes on the wire, in catalog order.
// No planner, no tool search: jibe's tool set is small enough to send whole (Phase 5c, W1).

#include "jibe/domain/prefill_config.hpp"
#include "jibe/provider/provider.hpp"
#include "jibe/tool/registry.hpp"

#include <concepts>
#include <vector>

namespace jibe::tools::wire {

// The pool's tools as the provider sends them.
[[nodiscard]] std::vector<provider::ToolSpec> to_specs(const std::vector<const ToolDef*>& pool);

// The native tools the pool carries, for the prompt's tool mentions.
[[nodiscard]] prefill::Reach reach_of(const std::vector<const ToolDef*>& pool);

// A tool's schema cost in tokens: jibe's one estimator, bytes / 3.5.
[[nodiscard]] std::size_t schema_tokens(const ToolDef& t);

// The catalog's tools the settings let a request offer and `keep` accepts.
template <std::predicate<const ToolDef&> Keep>
[[nodiscard]] std::vector<const ToolDef*> pool_of(const std::vector<ToolDef>& catalog, Keep keep) {
    std::vector<const ToolDef*> pool;
    for (const auto& t : catalog)
        if (!withheld_by_policy(t) && keep(t)) pool.push_back(&t);
    return pool;
}

}  // namespace jibe::tools::wire
