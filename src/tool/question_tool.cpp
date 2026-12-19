// jibe::tools::question_tool — see the header.

#include "jibe/tool/question_tool.hpp"

#include <format>
#include <span>
#include <string>
#include <string_view>

#include "jibe/domain/question.hpp"
#include <mcp/tools/block_lookup.hpp>
#include "jibe/tool/blocks/question.hpp"
#include "jibe/util/snapshot.hpp"

namespace jibe::tools::question_tool {

namespace {
namespace blk = blocks::question;

consteval std::string_view arg_text(std::span<const blk::ArgText> args, std::string_view key) {
    return ::mcp::tools::blocks::text_of(args, key).text;
}

// Same slot type as web_search_policy: a value replaced whole, read lock-free.
util::AtomicSnapshot<bool>& slot() {
    static util::AtomicSnapshot<bool> s;
    return s;
}
}  // namespace

bool enabled() noexcept {
    const auto v = slot().load();
    return v && *v;
}
void install(bool on) noexcept { slot().store(on); }

const ToolDef& def() {
    static const ToolDef d = [] {
        ToolDef t;
        t.name.value = std::string{kName};
        t.description = std::format(blk::kDescription, question::kMaxQuestions, question::kMaxOptions);
        const nlohmann::json option = {
            {"type", "object"},
            {"properties", {
                {"label", {{"type", "string"},
                           {"description", arg_text(blk::kOptionArgs, "label")}}},
                {"description", {{"type", "string"},
                                 {"description", arg_text(blk::kOptionArgs, "description")}}},
                {"recommended", {{"type", "boolean"},
                                 {"description", arg_text(blk::kOptionArgs, "recommended")}}},
            }},
            {"required", {"label"}},
        };
        t.input_schema = {
            {"type", "object"},
            {"properties", {
                {"questions", {
                    {"type", "array"},
                    {"minItems", 1},
                    {"maxItems", question::kMaxQuestions},
                    {"items", {
                        {"type", "object"},
                        {"properties", {
                            {"question", {{"type", "string"},
                                          {"description", arg_text(blk::kQuestionArgs, "question")}}},
                            {"header", {{"type", "string"},
                                        {"description", arg_text(blk::kQuestionArgs, "header")}}},
                            {"options", {{"type", "array"},
                                         {"maxItems", question::kMaxOptions},
                                         {"items", option}}},
                            {"multiple", {{"type", "boolean"},
                                          {"description", arg_text(blk::kQuestionArgs, "multiple")}}},
                        }},
                        {"required", {"question", "options"}},
                    }},
                }},
            }},
            {"required", {"questions"}},
        };
        t.origin = ToolOrigin::Native;
        t.effects = EffectSet{};          // pure: it only asks
        t.scheduling_effects = t.effects;
        t.max_output_chars = 8'000;
        t.output_truncation = OutputTruncation::Head;
        // A person is answering; the TUI never dispatches it, and the paths
        // that do return at once.
        t.timeout = std::chrono::milliseconds{5'000};
        t.execute = [](const maya::unlocked&, const nlohmann::json& args,
                       const CallContext&) -> ExecResult {
            if (auto p = question::parse(args); !p.error.empty())
                return std::unexpected(ToolError::invalid_args(std::move(p.error)));
            ToolOutput o;
            o.text = question::unavailable();
            return o;
        };
        return t;
    }();
    return d;
}

}  // namespace jibe::tools::question_tool
