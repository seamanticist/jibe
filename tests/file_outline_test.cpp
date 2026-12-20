// file_outline_test -- definitions by tree-sitter (jibe/tool/file/outline.hpp):
// one snippet per language, and the budget a hostile file runs into. The pure
// parts (headings, render, find, lang_of) are checked in src/tool/file/laws.cpp.
#include "agtest.hpp"

#include "jibe/tool/file/outline.hpp"

#include <string>
#include <vector>

namespace f = jibe::tools::file;

namespace {

// "name first-last depth" for each definition, in file order.
std::vector<std::string> shape(std::string_view text, f::Lang lang) {
    auto defs = f::definitions(text, lang);
    REQUIRE(defs.has_value());
    std::vector<std::string> out;
    for (const auto& d : *defs)
        out.push_back(d.name + " " + std::to_string(d.first) + "-" + std::to_string(d.last) + " "
                      + std::to_string(d.depth));
    return out;
}

using V = std::vector<std::string>;

}  // namespace

TEST_CASE("outline: C and C++") {
    CHECK((shape("struct stat st;\nstruct P { int x; };\nint main(void) {\n  return 0;\n}\n", f::Lang::C)
           == V{"P 2-2 0", "main 3-5 0"}));
    CHECK((shape("namespace n {\nclass W {\n  void draw() const {}\n};\n}\nvoid W::paint() {\n}\n"
                 "int* ptr() { return nullptr; }\n",
                 f::Lang::Cpp)
           == V{"W 2-4 0", "draw 3-3 1", "W::paint 6-7 0", "ptr 8-8 0"}));
}

TEST_CASE("outline: Python decorators count from the decorator") {
    CHECK((shape("class A:\n    @property\n    def x(self):\n        return 1\n\ndef f():\n    pass\n", f::Lang::Python)
           == V{"A 1-4 0", "x 2-4 1", "f 6-7 0"}));
}

TEST_CASE("outline: Rust, Go") {
    CHECK((shape("struct S;\nimpl S {\n    fn new() -> S { S }\n}\ntrait T {}\n", f::Lang::Rust)
           == V{"S 1-1 0", "S 2-4 0", "new 3-3 1", "T 5-5 0"}));
    CHECK((shape("package p\n\ntype T struct{}\n\nfunc (t T) M() {}\n\nfunc F() {\n}\n", f::Lang::Go)
           == V{"T 3-3 0", "M 5-5 0", "F 7-8 0"}));
}

TEST_CASE("outline: TypeScript, TSX, JavaScript") {
    CHECK((shape("interface I { a: number }\nexport class C {\n  m(): void {}\n}\nconst g = () => 1;\n",
                 f::Lang::TypeScript)
           == V{"I 1-1 0", "C 2-4 0", "m 3-3 1", "g 5-5 0"}));
    CHECK((shape("function App() {\n  return <div/>;\n}\n", f::Lang::Tsx) == V{"App 1-3 0"}));
    CHECK((shape("const o = { k: function () {} };\nfunction* gen() {}\n", f::Lang::JavaScript)
           == V{"k 1-1 0", "gen 2-2 0"}));
}

TEST_CASE("outline: Lua, Bash, Markdown") {
    CHECK((shape("local function a()\nend\nfunction M.b(x)\n  return x\nend\n", f::Lang::Lua)
           == V{"a 1-2 0", "M.b 3-5 0"}));
    CHECK((shape("build() {\n  make\n}\n", f::Lang::Bash) == V{"build 1-3 0"}));
    CHECK((shape("# A\n## B\n", f::Lang::Markdown) == V{"A 1-1 0", "B 2-2 1"}));
}

TEST_CASE("outline: a heading line is the definition's first line, cut") {
    auto defs = f::definitions("int " + std::string(200, 'x') + "() {}\n", f::Lang::C);
    REQUIRE(defs.has_value());
    REQUIRE((defs->size() == 1));
    CHECK(((*defs)[0].head.size() == f::kHeadBytes));
}

TEST_CASE("outline: the budget") {
    // Past the size cap: not parsed at all.
    CHECK((f::definitions(std::string(64, 'x'), f::Lang::C, {.max_input = 63}).error() == f::Unparsed::TooLarge));
    // Deep nesting costs far more memory than its size; 1 MiB of budget stops it.
    const std::string nest = std::string(100'000, '(') + std::string(100'000, ')');
    CHECK((f::definitions("int x = " + nest + ";", f::Lang::C, {.memory = 1u << 20}).error()
           == f::Unparsed::OverBudget));
    // The same input within the default budget parses, and the walk does not recurse.
    CHECK(f::definitions("int x = " + nest + ";", f::Lang::C).has_value());
    // A file that fits is unaffected by a budget it stays under.
    CHECK(f::definitions("int f() { return 0; }\n", f::Lang::C, {.memory = 1u << 20}).has_value());
}
