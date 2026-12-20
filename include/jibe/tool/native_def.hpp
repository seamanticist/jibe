// SPDX-License-Identifier: MIT
#pragma once
// A jibe-owned tool's definition: its text, schema and body, with effects, timeout, output cap and
// truncation from the spec catalog (the authority the permission gate and the scheduler read).

#include "jibe/tool/registry.hpp"
#include "jibe/tool/spec.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <string>
#include <string_view>
#include <utility>

namespace jibe::tools {

[[nodiscard]] inline ToolDef native_def(std::string_view name, std::string_view description, nlohmann::json schema,
                                        ToolBody body) {
    ToolDef t;
    t.name.value = std::string{name};
    t.description = std::string{description};
    t.input_schema = std::move(schema);
    t.origin = ToolOrigin::Native;
    if (const auto* sp = spec::lookup(name)) {
        t.effects               = sp->effects;
        t.scheduling_effects    = spec::sched_effects(*sp);
        t.eager_input_streaming = sp->eager_input_streaming;
        t.max_output_chars      = sp->max_output_chars;
        t.timeout               = std::chrono::duration_cast<std::chrono::milliseconds>(sp->max_seconds);
        using Trunc = spec::ToolSpec::TruncStrategy;
        t.output_truncation = sp->trunc_strategy == Trunc::Head ? OutputTruncation::Head
                            : sp->trunc_strategy == Trunc::Tail ? OutputTruncation::Tail
                                                                : OutputTruncation::HeadTail;
    }
    t.execute = std::move(body);
    return t;
}

}  // namespace jibe::tools
