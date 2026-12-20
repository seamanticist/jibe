// Compile-time checks over jibe's tool blocks (include/jibe/tool/blocks), by
// the laws in jibe/tool/block_laws.hpp.

#include "jibe/tool/blocks/all.hpp"
#include "jibe/tool/block_laws.hpp"

#include <array>
#include <cstddef>
#include <iterator>
#include <string_view>
#include <utility>

namespace jibe::tools::blocks {
namespace {

using laws::args_well_formed;
using laws::names_no_other_tool;
using laws::sendable;

// No two jibe tools share a name.
constexpr bool names_unique() { return laws::unique_names(kTools); }

// Every tool a jibe request can carry (blueprint D1): the laws read its names.
constexpr const auto& kCatalogue = kTools;

// question's nested item texts (questions[], options[]), which kTools does not list.
constexpr bool question_items_self_contained() {
    for (const auto& a : question::kQuestionArgs)
        if (!names_no_other_tool(a.text, "question", question::kQuestionArgs, kCatalogue)) return false;
    for (const auto& a : question::kOptionArgs)
        if (!names_no_other_tool(a.text, "question", question::kOptionArgs, kCatalogue)) return false;
    return true;
}

} // namespace

static_assert(names_unique(), "a jibe tool block shares a tool name");

// Every entry of kTools is well formed and names no other tool: a block
// added there is checked with no other edit. A failure names
// Lawful<i>, the index into kTools.
template <std::size_t I>
struct Lawful {
    static_assert(laws::lawful(kTools[I], kCatalogue),
                  "a jibe tool block breaks a law (see Lawful<i>: kTools[i])");
    static constexpr bool value = true;
};
template <std::size_t... I>
constexpr bool all_lawful(std::index_sequence<I...>) { return (Lawful<I>::value && ...); }
static_assert(all_lawful(std::make_index_sequence<std::size(kTools)>{}));

static_assert(question_items_self_contained(), "block: question's item texts name another tool");
static_assert(args_well_formed(question::kQuestionArgs), "block: question, questions[] items");
static_assert(args_well_formed(question::kOptionArgs), "block: question, options[] items");

} // namespace jibe::tools::blocks
