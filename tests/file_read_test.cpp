// file_read_test -- the read tool end to end on real files (jibe/tool/file/read.hpp),
// and its streamed window against the held one. Arguments are in file_args_test;
// the pure line window and outline laws in src/tool/file/laws.cpp.
#include "agtest.hpp"

#include "jibe/tool/file/read.hpp"
#include "jibe/tool/registry.hpp"
#include "jibe/tool/tool.hpp"

#include <nlohmann/json.hpp>

#include <fstream>
#include <sstream>

using json = nlohmann::json;
namespace f = jibe::tools::file;
namespace t = jibe::tools;

namespace {

void put(const std::filesystem::path& p, std::string_view bytes) {
    std::ofstream out{p, std::ios::binary};
    out << bytes;
}

struct Reader {
    TempDir dir{"read_tool"};
    t::CallContext ctx;
    Reader() {
        ctx.workspace = dir.string();
        ctx.project = dir.string();
    }
    t::ExecResult call(json args) const {
        const auto found = t::find(f::kReadName);
        REQUIRE(found);
        return jibe::tool::DynamicDispatch::execute_approved(agtest::cap(), std::string{f::kReadName}, args,
                                                             found->definition_hash(), ctx);
    }
    std::string text(json args) const {
        auto r = call(std::move(args));
        REQUIRE_MESSAGE(r.has_value(), (r ? std::string{} : r.error().render()));
        return r->text;
    }
    std::string refusal(json args) const {
        auto r = call(std::move(args));
        REQUIRE_FALSE(r.has_value());
        return r.error().render();
    }
};

}  // namespace

TEST_CASE("read tool: whole file, range, tail, path suffix, empty file") {
    Reader r;
    put(r.dir.path() / "a.txt", "one\ntwo\nthree\n");
    CHECK((r.text({{"path", "a.txt"}}) == "     1\tone\n     2\ttwo\n     3\tthree\n"));
    CHECK((r.text({{"path", "a.txt"}, {"start_line", 2}, {"end_line", 2}})
           == "     2\ttwo\n[lines 2-2 of 3; start_line=3 continues]\n"));
    CHECK((r.text({{"path", "a.txt"}, {"offset", -2}}) == "     2\ttwo\n     3\tthree\n[lines 2-3 of 3]\n"));
    CHECK((r.text({{"path", "a.txt:3"}}) == "     3\tthree\n[lines 3-3 of 3]\n"));
    CHECK((r.refusal({{"path", "a.txt"}, {"start_line", 9}}) == "[invalid args] start_line 9 is past the end: the file has 3 lines"));
    put(r.dir.path() / "e.txt", "");
    CHECK((r.text({{"path", "e.txt"}}) == "[e.txt is empty]\n"));
}

TEST_CASE("read tool: a large source file reads as its outline; symbol reads one definition") {
    Reader r;
    std::string src;
    for (int i = 0; i < 400; ++i)
        src += "int f" + std::to_string(i) + "(int x) {\n    // " + std::string(60, 'c') + "\n    return x + "
               + std::to_string(i) + ";\n}\n";
    REQUIRE(src.size() > f::kOutlineAbove);
    put(r.dir.path() / "big.cpp", src);
    const auto outline = r.text({{"path", "big.cpp"}});
    CHECK(outline.starts_with("big.cpp is " + std::to_string(src.size() / 1024) + " KB and 1600 lines, so this is its outline"));
    CHECK(outline.find("\n[L5] int f1(int x) {\n") != std::string::npos);
    CHECK((r.text({{"path", "big.cpp"}, {"symbol", "f7"}})
           == "`f7` is defined at lines 29-32\n    29\tint f7(int x) {\n    30\t    // " + std::string(60, 'c')
                  + "\n    31\t    return x + 7;\n    32\t}\n[lines 29-32 of 1600; start_line=33 continues]\n"));
    CHECK((r.refusal({{"path", "big.cpp"}, {"symbol", "nope"}}) == "[not found] no definition named `nope` in big.cpp"));
    // A range reads lines, outline or not.
    CHECK((r.text({{"path", "big.cpp"}, {"start_line", 1}, {"end_line", 1}}).starts_with("     1\tint f0(int x) {\n")));
}

TEST_CASE("read tool: directories, missing files, binary, images, private files") {
    Reader r;
    std::filesystem::create_directories(r.dir.path() / "sub");
    put(r.dir.path() / "sub" / "Notes.md", "# hi\n");
    CHECK((r.text({{"path", "sub"}}) == "sub is a directory. Its entries:\n  Notes.md\nRead a file by its full path."));
    CHECK((r.refusal({{"path", "sub/notes.md"}}).starts_with("[not found] sub/notes.md does not exist. Similar names in ")));
    put(r.dir.path() / "blob.bin", std::string("ab\0cd", 5));
    CHECK((r.refusal({{"path", "blob.bin"}}).starts_with("[binary] blob.bin is a binary file (5 bytes)")));
    const std::string png = std::string("\x89PNG\r\n\x1a\n", 8) + std::string(32, '\0');
    put(r.dir.path() / "pic.png", png);
    auto img = r.call({{"path", "pic.png"}});
    REQUIRE(img.has_value());
    REQUIRE((img->images.size() == 1));
    CHECK((img->images[0].media_type == "image/png"));
    CHECK((img->images[0].bytes() == png));
    put(r.dir.path() / ".env", "KEY=secret\n");
    CHECK((r.refusal({{"path", ".env"}}).starts_with("[denied]")));
    CHECK((r.refusal({{"path", "/etc/hostname"}}).starts_with("[out of workspace]")));
}

TEST_CASE("read stream: the same lines and notes as the held window") {
    const std::string long_line(f::kLineCut + 37, 'z');
    const std::string texts[] = {
        "", "a", "a\n", "a\nb\nc\n", "a\r\nb\r\nc\r\n", "x\ny", long_line + "\nshort\n" + long_line,
        "\xe2\x82\xac" + long_line + "\r\n", "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n",
    };
    const f::Caps caps[] = {{}, {3, 12}, {2, 1'000'000}};
    for (const auto& text : texts)
        for (const auto& c : caps)
            for (std::size_t first : {0, 1, 2, 4, 11})
                for (std::size_t last : {0, 1, 3, 20}) {
                    std::istringstream in{text};
                    INFO("text size " << text.size() << " first " << first << " last " << last);
                    CHECK((f::select_stream(in, first, last, c) == f::select(text, first, last, c)));
                }
    std::istringstream counted{"a\nb\nc"};
    CHECK((f::count_lines(counted) == 3));
}
