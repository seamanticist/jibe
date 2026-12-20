// SPDX-License-Identifier: MIT
// Definitions by tree-sitter, under a budget: see the header.

#include "jibe/tool/file/outline.hpp"

#include <tree_sitter/api.h>

#include <malloc.h>

#include <cstdlib>
#include <exception>
#include <memory>

extern "C" {
const TSLanguage* tree_sitter_c();
const TSLanguage* tree_sitter_cpp();
const TSLanguage* tree_sitter_python();
const TSLanguage* tree_sitter_rust();
const TSLanguage* tree_sitter_go();
const TSLanguage* tree_sitter_typescript();
const TSLanguage* tree_sitter_tsx();
const TSLanguage* tree_sitter_javascript();
const TSLanguage* tree_sitter_lua();
const TSLanguage* tree_sitter_bash();
}

namespace jibe::tools::file {
namespace {

using namespace std::string_view_literals;

// -- the memory budget --
// Bytes tree-sitter holds, counted per thread: a parse runs on one thread, and
// its progress callback compares the count against the budget.
thread_local std::ptrdiff_t t_live = 0;

std::ptrdiff_t usable(void* p) noexcept { return p ? static_cast<std::ptrdiff_t>(malloc_usable_size(p)) : 0; }

void* counted_malloc(std::size_t n) {
    void* p = std::malloc(n);
    t_live += usable(p);
    return p;
}
void* counted_calloc(std::size_t n, std::size_t size) {
    void* p = std::calloc(n, size);
    t_live += usable(p);
    return p;
}
void* counted_realloc(void* p, std::size_t n) {
    const std::ptrdiff_t before = usable(p);
    void* q = std::realloc(p, n);
    if (q || n == 0) t_live += usable(q) - before;
    return q;
}
void counted_free(void* p) {
    t_live -= usable(p);
    std::free(p);
}

// Installed before main, so before any parse (mcp-cpp's shell parser shares the runtime).
[[maybe_unused]] const bool kCounting =
    (ts_set_allocator(counted_malloc, counted_calloc, counted_realloc, counted_free), true);

struct Limits {
    std::ptrdiff_t base = 0;
    std::ptrdiff_t memory = 0;
    std::chrono::steady_clock::time_point deadline;
};

bool over_budget(TSParseState* state) {
    const auto* l = static_cast<const Limits*>(state->payload);
    return t_live - l->base > l->memory || std::chrono::steady_clock::now() > l->deadline;
}

// -- the closed universe of grammars --

const TSLanguage* grammar(Lang lang) {
    switch (lang) {
    case Lang::C: return tree_sitter_c();
    case Lang::Cpp: return tree_sitter_cpp();
    case Lang::Python: return tree_sitter_python();
    case Lang::Rust: return tree_sitter_rust();
    case Lang::Go: return tree_sitter_go();
    case Lang::TypeScript: return tree_sitter_typescript();
    case Lang::Tsx: return tree_sitter_tsx();
    case Lang::JavaScript: return tree_sitter_javascript();
    case Lang::Lua: return tree_sitter_lua();
    case Lang::Bash: return tree_sitter_bash();
    case Lang::Markdown: return nullptr;
    }
    return nullptr;
}

// The node types that make a definition, per language (data; parity with the bench's set).
std::span<const std::string_view> kinds(Lang lang) {
    static constexpr std::string_view kC[] = {"function_definition", "struct_specifier", "enum_specifier",
                                              "union_specifier"};
    static constexpr std::string_view kCpp[] = {"function_definition", "class_specifier", "struct_specifier",
                                                "enum_specifier", "union_specifier"};
    static constexpr std::string_view kPython[] = {"function_definition", "class_definition"};
    static constexpr std::string_view kRust[] = {"function_item", "struct_item", "enum_item", "trait_item",
                                                 "impl_item"};
    static constexpr std::string_view kGo[] = {"function_declaration", "method_declaration", "type_declaration"};
    static constexpr std::string_view kJs[] = {"function_declaration", "generator_function_declaration",
                                               "method_definition", "class_declaration", "abstract_class_declaration",
                                               "interface_declaration", "arrow_function", "function_expression"};
    static constexpr std::string_view kLua[] = {"function_declaration", "function_definition"};
    static constexpr std::string_view kBash[] = {"function_definition"};
    switch (lang) {
    case Lang::C: return kC;
    case Lang::Cpp: return kCpp;
    case Lang::Python: return kPython;
    case Lang::Rust: return kRust;
    case Lang::Go: return kGo;
    case Lang::TypeScript:
    case Lang::Tsx:
    case Lang::JavaScript: return kJs;
    case Lang::Lua: return kLua;
    case Lang::Bash: return kBash;
    case Lang::Markdown: return {};
    }
    return {};
}

bool is_kind(Lang lang, std::string_view type) {
    for (auto k : kinds(lang))
        if (k == type) return true;
    return false;
}

std::string_view text_of(TSNode n, std::string_view src) {
    const std::uint32_t a = ts_node_start_byte(n), b = ts_node_end_byte(n);
    return b <= src.size() && a <= b ? src.substr(a, b - a) : std::string_view{};
}

TSNode field(TSNode n, std::string_view name) {
    return ts_node_child_by_field_name(n, name.data(), static_cast<std::uint32_t>(name.size()));
}

bool is_name_node(std::string_view type) {
    constexpr std::string_view kNames[] = {"identifier", "field_identifier", "property_identifier",
                                           "qualified_identifier", "destructor_name", "operator_name",
                                           "dot_index_expression", "method_index_expression"};
    for (auto k : kNames)
        if (k == type) return true;
    return false;
}

// A definition's name: through `name` / `declarator` fields (C declarators nest), else
// the variable or key it is assigned to, else its `name` / `type` field (impl blocks).
std::string name_of(TSNode node, std::string_view src) {
    for (auto f : {"name"sv, "declarator"sv}) {
        TSNode c = field(node, f);
        while (!ts_node_is_null(c) && !is_name_node(ts_node_type(c))) {
            TSNode next = field(c, "declarator");
            c = ts_node_is_null(next) ? field(c, "name") : next;
        }
        if (!ts_node_is_null(c)) return std::string{text_of(c, src)};
    }
    const TSNode parent = ts_node_parent(node);
    if (!ts_node_is_null(parent)) {
        const std::string_view pt = ts_node_type(parent);
        if (pt == "variable_declarator" || pt == "pair" || pt == "public_field_definition") {
            TSNode c = field(parent, "name");
            if (ts_node_is_null(c)) c = field(parent, "key");
            if (!ts_node_is_null(c)) return std::string{text_of(c, src)};
        }
    }
    if (std::string_view{ts_node_type(node)} == "type_declaration")
        for (std::uint32_t i = 0; i < ts_node_named_child_count(node); ++i) {
            const TSNode spec = ts_node_named_child(node, i);
            if (TSNode c = field(spec, "name"); !ts_node_is_null(c)) return std::string{text_of(c, src)};
        }
    for (auto f : {"name"sv, "type"sv})
        if (TSNode c = field(node, f); !ts_node_is_null(c)) return std::string{text_of(c, src)};
    return {};
}

// A struct / class / enum / union counts only with a body: `struct stat st;` is a use.
bool needs_body(std::string_view type) {
    return type == "struct_specifier" || type == "class_specifier" || type == "enum_specifier"
           || type == "union_specifier";
}

std::string head_of(TSNode n, std::string_view src) {
    std::string_view t = text_of(n, src);
    t = t.substr(0, t.find('\n'));
    while (!t.empty() && (t.back() == ' ' || t.back() == '\t' || t.back() == '\r')) t.remove_suffix(1);
    return std::string{utf8_prefix(t, kHeadBytes)};
}

struct TreeDeleter { void operator()(TSTree* t) const { ts_tree_delete(t); } };
struct ParserDeleter { void operator()(TSParser* p) const { ts_parser_delete(p); } };

}  // namespace

std::expected<std::vector<Definition>, Unparsed> definitions(std::string_view text, Lang lang, const Budget& budget) {
    if (text.size() > budget.max_input) return std::unexpected(Unparsed::TooLarge);
    if (lang == Lang::Markdown) return headings(text);

    const std::unique_ptr<TSParser, ParserDeleter> parser{ts_parser_new()};
    if (!ts_parser_set_language(parser.get(), grammar(lang))) std::terminate();   // a pinned grammar's ABI: a build bug
    Limits limits{t_live, static_cast<std::ptrdiff_t>(budget.memory),
                  std::chrono::steady_clock::now() + budget.time};
    TSInput input{
        .payload = &text,
        .read = [](void* payload, std::uint32_t byte, TSPoint, std::uint32_t* bytes_read) -> const char* {
            const auto& s = *static_cast<const std::string_view*>(payload);
            if (byte >= s.size()) { *bytes_read = 0; return ""; }
            *bytes_read = static_cast<std::uint32_t>(s.size() - byte);
            return s.data() + byte;
        },
        .encoding = TSInputEncodingUTF8,
        .decode = nullptr,
    };
    TSParseOptions options{.payload = &limits, .progress_callback = over_budget};
    const std::unique_ptr<TSTree, TreeDeleter> tree{
        ts_parser_parse_with_options(parser.get(), nullptr, input, options)};
    if (!tree) return std::unexpected(Unparsed::OverBudget);

    // Iterative walk (hostile input nests a million deep). `open` holds the end bytes
    // of the definitions around the cursor, for depth.
    std::vector<Definition> out;
    std::vector<std::uint32_t> open;
    TSTreeCursor cursor = ts_tree_cursor_new(ts_tree_root_node(tree.get()));
    for (bool more = true; more;) {
        const TSNode node = ts_tree_cursor_current_node(&cursor);
        const std::string_view type = ts_node_type(node);
        while (!open.empty() && open.back() <= ts_node_start_byte(node)) open.pop_back();
        if (ts_node_is_named(node) && is_kind(lang, type)
            && (!needs_body(type) || !ts_node_is_null(field(node, "body")))) {
            if (std::string name = name_of(node, text); !name.empty()) {
                const TSNode parent = ts_node_parent(node);
                const bool decorated = !ts_node_is_null(parent) && std::string_view{ts_node_type(parent)} == "decorated_definition";
                const TSPoint end = ts_node_end_point(node);
                out.push_back({(decorated ? ts_node_start_point(parent) : ts_node_start_point(node)).row + std::size_t{1},
                               end.row + (end.column > 0 ? std::size_t{1} : std::size_t{0}), open.size(),
                               std::move(name), head_of(node, text)});
                open.push_back(ts_node_end_byte(node));
            }
        }
        if (ts_tree_cursor_goto_first_child(&cursor)) continue;
        while (!ts_tree_cursor_goto_next_sibling(&cursor))
            if (!ts_tree_cursor_goto_parent(&cursor)) { more = false; break; }
    }
    ts_tree_cursor_delete(&cursor);
    return out;
}

}  // namespace jibe::tools::file
