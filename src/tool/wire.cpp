// SPDX-License-Identifier: MIT
// What a request carries: see the header.

#include "jibe/tool/wire.hpp"

#include <cmath>

namespace jibe::tools::wire {

std::vector<provider::ToolSpec> to_specs(const std::vector<const ToolDef*>& pool) {
    std::vector<provider::ToolSpec> out;
    out.reserve(pool.size());
    for (const ToolDef* t : pool)
        if (t) out.push_back({t->name.value, t->description, t->input_schema, t->eager_input_streaming, false});
    return out;
}

prefill::Reach reach_of(const std::vector<const ToolDef*>& pool) {
    prefill::Reach r;
    for (const ToolDef* t : pool)
        if (t && t->origin == ToolOrigin::Native) r.set(t->name.value, true);
    return r;
}

std::size_t schema_tokens(const ToolDef& t) {
    std::size_t bytes = t.name.value.size() + t.description.size() + 16;
    if (!t.input_schema.is_null()) bytes += t.input_schema.dump().size();
    return static_cast<std::size_t>(std::ceil(static_cast<double>(bytes) / 3.5));
}

}  // namespace jibe::tools::wire
