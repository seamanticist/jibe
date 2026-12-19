// SPDX-License-Identifier: MIT
#pragma once
// jibe's Exec served as mcp-cpp's, for the tools mcp-cpp still runs. Goes
// with mcp-cpp (Phase 5c).

#include "jibe/tool/util/exec.hpp"

#include <mcp/tools/host.hpp>

#include <memory>
#include <variant>

namespace jibe::tools {

namespace equiv {
// The two outcome sums, arm for arm. Round trips: src/tool/mcp_exec.cpp.
[[nodiscard]] constexpr ::mcp::tools::ExecOutcome
exec_outcome_to_mcp_exec_outcome(const util::ExecOutcome& o);
[[nodiscard]] constexpr util::ExecOutcome
mcp_exec_outcome_to_exec_outcome(const ::mcp::tools::ExecOutcome& o);
}  // namespace equiv

[[nodiscard]] std::shared_ptr<::mcp::tools::Exec> make_mcp_exec(std::shared_ptr<util::Exec> exec);

/// The scan fan-out (util::scope_fan_out) as mcp-cpp's Splitter.
[[nodiscard]] ::mcp::tools::Splitter make_mcp_splitter();

// ── definitions ─────────────────────────────────────────────────────────────

namespace equiv {
namespace detail {
// One lambda per arm: a new arm on either side fails to compile here.
template <class... F> struct Arms : F... { using F::operator()...; };
}  // namespace detail

constexpr ::mcp::tools::ExecOutcome exec_outcome_to_mcp_exec_outcome(const util::ExecOutcome& o) {
    namespace mt = ::mcp::tools;
    using R = mt::ExecOutcome;
    return std::visit(detail::Arms{
        [](const util::Exited& e) { return R{mt::Exited{e.code}}; },
        [](const util::Signalled& e) { return R{mt::Signalled{e.signal}}; },
        [](const util::NotStarted& e) { return R{mt::StartFailed{e.reason}}; },
        [](const util::TimedOut& e) {
            return R{mt::TimedOut{e.which == util::TimedOut::Clock::idle ? mt::TimedOut::budget::idle
                                                                         : mt::TimedOut::budget::wall}};
        },
        [](const util::Cancelled&) { return R{mt::Cancelled{}}; },
        [](const util::StoppedEarly&) { return R{mt::StoppedEarly{}}; },
    }, o);
}

constexpr util::ExecOutcome mcp_exec_outcome_to_exec_outcome(const ::mcp::tools::ExecOutcome& o) {
    namespace mt = ::mcp::tools;
    using R = util::ExecOutcome;
    return std::visit(detail::Arms{
        [](const mt::Exited& e) { return R{util::Exited{e.code}}; },
        [](const mt::Signalled& e) { return R{util::Signalled{e.signal}}; },
        [](const mt::StartFailed& e) { return R{util::NotStarted{e.reason}}; },
        [](const mt::TimedOut& e) {
            return R{util::TimedOut{e.which == mt::TimedOut::budget::idle ? util::TimedOut::Clock::idle
                                                                          : util::TimedOut::Clock::wall}};
        },
        [](const mt::Cancelled&) { return R{util::Cancelled{}}; },
        [](const mt::StoppedEarly&) { return R{util::StoppedEarly{}}; },
    }, o);
}
}  // namespace equiv

}  // namespace jibe::tools
