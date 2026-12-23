// file_tools_test -- read, edit and write end to end on real files
// (jibe/tool/file/{read,edit,write}.hpp), read's streamed window against the held
// one, and the agreement of every surface that decodes a file-tool call.
// Arguments are in file_args_test; the pure laws in src/tool/file/laws.cpp.
#include "agtest.hpp"

#include "jibe/provider/wire_supersede.hpp"
#include "jibe/runtime/app/update/stream_args.hpp"
#include "jibe/tool/file/args.hpp"
#include "jibe/tool/file/edit.hpp"
#include "jibe/tool/file/paths.hpp"
#include "jibe/tool/file/read.hpp"
#include "jibe/tool/file/write.hpp"
#include "jibe/tool/hooks.hpp"
#include "jibe/tool/registry.hpp"
#include "jibe/tool/tool.hpp"
#include "jibe/tool/util/held_secrets.hpp"

#include <nlohmann/json.hpp>

#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <sys/stat.h>   // chmod
#include <unistd.h>     // geteuid

using json = nlohmann::json;
namespace f = jibe::tools::file;
namespace t = jibe::tools;

namespace {

void put(const std::filesystem::path& p, std::string_view bytes) {
    std::ofstream out{p, std::ios::binary};
    out << bytes;
}

std::string got(const std::filesystem::path& p) {
    std::ifstream in{p, std::ios::binary};
    return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

struct Reader {
    TempDir dir{"read_tool"};
    t::CallContext ctx;
    Reader() {
        ctx.workspace = dir.string();
        ctx.project = dir.string();
        ctx.conversation = "file_tools_test";
    }
    t::ExecResult call(json args, std::string_view tool = f::kReadName) const {
        const auto found = t::find(tool);
        REQUIRE(found);
        return jibe::tool::DynamicDispatch::execute_approved(agtest::cap(), std::string{tool}, args,
                                                             found->definition_hash(), ctx);
    }
    std::string text(json args, std::string_view tool = f::kReadName) const {
        auto r = call(std::move(args), tool);
        REQUIRE_MESSAGE(r.has_value(), (r ? std::string{} : r.error().render()));
        return r->text;
    }
    std::string refusal(json args, std::string_view tool = f::kReadName) const {
        auto r = call(std::move(args), tool);
        REQUIRE_FALSE(r.has_value());
        return r.error().render();
    }
    std::string edit(json args) const { return text(std::move(args), f::kEditName); }
    std::string write(json args) const { return text(std::move(args), f::kWriteName); }
};

}  // namespace

TEST_CASE("file paths: past threads are closed, but for the transcript a fork was given") {
    namespace fs = std::filesystem;
    TempDir tmp{"file_threads"};
    const auto root = fs::canonical(tmp.path());
    for (const char* d : {"ws", "jibe/threads"}) fs::create_directories(root / d);
    const auto parent = root / "jibe/threads/b.transcript.md", other = root / "jibe/threads/c.transcript.md";
    put(parent, "p\n");
    put(other, "o\n");
    f::Bounds b;
    b.workspace = b.project = root / "ws";
    b.read_roots = {root / "jibe", parent};   // the whole home granted: threads stay closed
    b.threads = {root / "jibe/threads"};
    using U = f::PathUse;
    CHECK(f::resolve(parent.string(), b, U::Read, "t").has_value());
    CHECK_FALSE(f::resolve(parent.string(), b, U::Write, "t").has_value());
    CHECK_FALSE(f::resolve(other.string(), b, U::Read, "t").has_value());
    CHECK_FALSE(f::resolve((root / "jibe/threads").string(), b, U::Read, "t").has_value());
    b.deny_roots = {root / "jibe/threads"};   // the user's own deny beats the fork
    CHECK_FALSE(f::resolve(parent.string(), b, U::Read, "t").has_value());
}

TEST_CASE("file paths: roots, grants, masks and suffixes") {
    namespace fs = std::filesystem;
    TempDir tmp{"file_paths"};
    const auto root = fs::canonical(tmp.path());
    for (const char* d : {"ws/src", "ro", "rw/keys"}) fs::create_directories(root / d);
    put(root / "ws/src/a.cpp", "one\ntwo\n");
    put(root / "ro/notes.txt", "n\n");
    put(root / "rw/keys/id", "k\n");
    f::Bounds b;
    b.workspace = root / "ws";
    b.project = root / "ws/src";
    b.home = root / "ro";
    b.read_roots = {root / "ro"};
    b.write_roots = {root / "rw"};
    b.deny_roots = {root / "rw/keys"};
    const auto ok = [&](std::string_view raw, f::PathUse use) { return f::resolve(raw, b, use, "t"); };
    const auto refused = [&](std::string_view raw, f::PathUse use) {
        const auto r = ok(raw, use);
        return r ? std::string{"accepted"} : r.error().render();
    };
    using U = f::PathUse;

    CHECK((ok("a.cpp", U::Read)->path == root / "ws/src/a.cpp"));             // relative: from the project
    CHECK((ok(" `../src/a.cpp` ", U::Write)->path == root / "ws/src/a.cpp"));
    const auto lines = ok("a.cpp:2:5", U::Read);                                 // line and column
    CHECK((lines && lines->path == root / "ws/src/a.cpp" && lines->line_from == 2 && lines->line_to == 0));
    CHECK((ok("a.cpp#L1-L2", U::Read)->line_to == 2));
    CHECK((ok("~/notes.txt", U::Read)->path == root / "ro/notes.txt"));          // `~` is home
    CHECK((refused("~/notes.txt", U::Write).starts_with("[out of workspace]")));  // read roots are read-only
    CHECK((refused("~/notes.txt", U::Write).find("Also writable: " + (root / "rw").string()) != std::string::npos));
    CHECK((ok((root / "rw/new.txt").string(), U::Write).has_value()));           // write roots take writes
    CHECK((refused((root / "rw/keys/id").string(), U::Read).starts_with("[denied]")));
    CHECK((refused((root / "rw/keys/id").string(), U::Read).find("masked") != std::string::npos));
    CHECK((refused((root / "ws/../ro2").string(), U::Read).starts_with("[out of workspace]")));
    CHECK((refused("src/.env", U::Read).starts_with("[denied]")));               // a private name, even absent
    CHECK((refused("src/.env", U::Edit).starts_with("[denied]")));               // an edit miss would print it
    CHECK((ok("src/.env", U::Write).has_value()));                               // a write may create one
    put(root / "ws/src/.env", "KEY=1\n");
    CHECK((refused(".env", U::Write).starts_with("[denied]")));                  // but not replace it
    CHECK((refused("  ", U::Read).starts_with("[invalid args]")));
    // A symlink to a private file is the private file. The sandbox here may refuse symlink(2).
    std::error_code lec;
    fs::create_symlink(".env", root / "ws/src/notes.txt", lec);
    if (!lec) CHECK((refused("notes.txt", U::Read).starts_with("[denied]")));
    // Masks win inside the workspace too, for every use.
    b.deny_roots.push_back(root / "ws/src");
    for (auto use : {U::Read, U::Edit, U::Write})
        CHECK((refused("a.cpp", use).starts_with("[denied]")));
}

TEST_CASE("file tools: the session's /tmp is theirs, what is mounted inside it is not") {
    namespace fs = std::filesystem;
    TempDir tmp{"file_tools_tmp"};
    const auto root = fs::canonical(tmp.path());
    for (const char* d : {"ws", "tmp/sub", "outside"}) fs::create_directories(root / d);
    put(root / "tmp/note", "n\n");
    put(root / "outside/file", "o\n");
    f::Bounds b;
    b.workspace = b.project = root / "ws";
    const auto takes = [&](const fs::path& p, f::PathUse use) { return f::resolve(p.string(), b, use, "t").has_value(); };
    using U = f::PathUse;
    CHECK_FALSE(takes(root / "tmp/note", U::Read));   // no session: not granted
    b.tmp = root / "tmp";
    for (auto use : {U::Read, U::Edit, U::Write}) CHECK(takes(root / "tmp/note", use));
    CHECK(takes(root / "tmp/new/deep/file", U::Write));
    CHECK_FALSE(takes(root / "tmp/../outside/file", U::Read));
    // A link a command left there leads out, to a file and to a folder.
    fs::create_symlink(root / "outside/file", root / "tmp/link");
    fs::create_directory_symlink(root / "outside", root / "tmp/dir");
    for (auto use : {U::Read, U::Edit, U::Write}) {
        CHECK_FALSE(takes(root / "tmp/link", use));
        CHECK_FALSE(takes(root / "tmp/dir/file", use));
    }
    CHECK_FALSE(takes(root / "tmp/dir/new", U::Write));
    // /proc is a mount of its own below /, as jibe's home is below /tmp in a test or CI run.
    b.tmp = "/";
    CHECK_FALSE(takes("/proc/version", U::Read));
}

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

namespace {
using jibe::tools::util::Cover;

// The commands' tree, in a list: what has been covered, by path as the kernel's mounts would follow it.
struct Covers {
    std::vector<jibe::tools::util::FileId> files;   // covered under every name they had then
    std::vector<std::string> seen;                  // names asked about in the last hide()
    std::expected<void, std::string> hide(jibe::tools::util::HeldSecrets& held, const std::filesystem::path& ws,
                                          const std::vector<std::string>& named) {
        seen.clear();
        auto r = held.hide(ws, named, [&](const std::string& p, jibe::tools::util::FileId id) {
            if (!std::ranges::contains(seen, p)) { seen.push_back(p); std::ranges::sort(seen); }
            if (std::ranges::contains(files, id)) return Cover::already;
            files.push_back(id);
            return Cover::now;
        });
        return r;
    }
};
}  // namespace

TEST_CASE("held secrets: a secret stays hidden under whatever name it gets") {
    namespace fs = std::filesystem;
    Reader r;
    const auto ws = fs::canonical(r.dir.path());
    fs::create_directories(ws / "a" / "b");
    fs::create_directories(ws / "c");
    put(ws / "a" / "late.pem", "secret\n");
    put(ws / "a" / "plain.txt", "plain\n");
    jibe::tools::util::HeldSecrets held;
    Covers tree;
    using Paths = std::vector<std::string>;
    const auto at = [&](const char* rel) { return (ws / rel).string(); };
    const auto names = [&](const Paths& named) {
        REQUIRE(tree.hide(held, ws, named));
        return tree.seen;
    };
    CHECK((names({at("a/late.pem"), at("absent.pem")}) == Paths{at("a/late.pem")}));

    fs::rename(ws / "a" / "late.pem", ws / "a" / "b" / "notes.txt");
    CHECK((names({}) == Paths{at("a/b/notes.txt")}));
    fs::rename(ws / "a", ws / "z");
    CHECK((names({}) == Paths{at("z/b/notes.txt")}));
    CHECK(held.holds(ws / "z" / "b" / "notes.txt"));
    CHECK_FALSE(held.holds(ws / "z" / "plain.txt"));

    // A hard link, then the link moved and the first name removed.
    fs::create_hard_link(ws / "z" / "b" / "notes.txt", ws / "z" / "hard");
    CHECK((names({}) == Paths{at("z/b/notes.txt"), at("z/hard")}));
    CHECK(held.holds(ws / "z" / "hard"));
    fs::rename(ws / "z" / "hard", ws / "c" / "up");
    fs::remove(ws / "z" / "b" / "notes.txt");
    CHECK((names({}) == Paths{at("c/up")}));
    // Linked and unlinked between two looks: no known name is left, only the file.
    fs::create_hard_link(ws / "c" / "up", ws / "c" / "again");
    fs::remove(ws / "c" / "up");
    CHECK((names({}) == Paths{at("c/again")}));

    const auto folder = [&](const char* rel) {
        struct ::stat st{};
        REQUIRE(::stat(at(rel).c_str(), &st) == 0);
        return jibe::tools::util::FileId{st.st_dev, st.st_ino};
    };
    CHECK(held.holds_name(folder("c"), "again"));
    CHECK_FALSE(held.holds_name(folder("c"), "up"));
    CHECK_FALSE(held.holds_name(folder("z"), "again"));

    // Gone for good: a new file at the old path is an ordinary one.
    fs::remove(ws / "c" / "again");
    CHECK(names({}).empty());
    put(ws / "c" / "again", "plain\n");
    CHECK_FALSE(held.holds(ws / "c" / "again"));
}

TEST_CASE("held secrets: names made while the masks go on are covered too") {
    namespace fs = std::filesystem;
    Reader r;
    const auto ws = fs::canonical(r.dir.path());
    put(ws / "late.pem", "secret\n");
    jibe::tools::util::HeldSecrets held;
    std::vector<std::string> covered;
    int links = 0;
    // A running command links the file again each time one of its names is covered.
    const auto linking = [&](int most) {
        return [&, most](const std::string& p, jibe::tools::util::FileId) {
            if (std::ranges::contains(covered, p)) return Cover::already;
            covered.push_back(p);
            if (links < most) fs::create_hard_link(ws / "late.pem", ws / ("link" + std::to_string(links++)));
            return Cover::now;
        };
    };
    CHECK(held.hide(ws, {(ws / "late.pem").string()}, linking(5)));
    CHECK(covered.size() == 6);
    // One that never stops is refused, not waited for.
    fs::create_hard_link(ws / "late.pem", ws / "more");
    CHECK_FALSE(held.hide(ws, {}, linking(1000)));
}

TEST_CASE("held secrets: a name that cannot be covered is an error") {
    namespace fs = std::filesystem;
    Reader r;
    const auto ws = fs::canonical(r.dir.path());
    const std::vector<std::string> secret{(ws / "late.pem").string()};
    put(secret.front(), "secret\n");
    for (const Cover c : {Cover::failed, Cover::closed, Cover::moving}) {
        jibe::tools::util::HeldSecrets held;
        CHECK_FALSE(held.hide(ws, secret, [c](const std::string&, jibe::tools::util::FileId) { return c; }));
    }
    // A folder closed after the mask was put does not take it away.
    jibe::tools::util::HeldSecrets held;
    Cover now = Cover::already;
    const auto say = [&](const std::string&, jibe::tools::util::FileId) { return now; };
    CHECK(held.hide(ws, secret, say));
    now = Cover::closed;
    CHECK(held.hide(ws, {}, say));
    now = Cover::absent;   // outside what commands see: nothing to hide
    CHECK(held.hide(ws, {}, say));
}

TEST_CASE("held secrets: locking the folder does not lose the secret") {
    namespace fs = std::filesystem;
    Reader r;
    const auto ws = fs::canonical(r.dir.path());
    const auto d = ws / "d", e = d / "e";
    fs::create_directories(e);
    put(e / "late.pem", "secret\n");
    jibe::tools::util::HeldSecrets held;
    Covers tree;
    using Paths = std::vector<std::string>;
    const std::string secret = (e / "late.pem").string();
    REQUIRE(tree.hide(held, ws, {secret}));
    CHECK((tree.seen == Paths{secret}));
    fs::permissions(d, fs::perms::none);       // now jibe cannot look inside
    REQUIRE(tree.hide(held, ws, {}));
    CHECK((tree.seen == Paths{secret}));
    fs::permissions(d, fs::perms::owner_all);

    // A link made in a locked folder is found once the folder opens again.
    fs::create_hard_link(e / "late.pem", d / "link");
    fs::permissions(d, fs::perms::none);
    REQUIRE(tree.hide(held, ws, {}));
    CHECK((tree.seen == Paths{secret}));
    fs::permissions(d, fs::perms::owner_all);
    REQUIRE(tree.hide(held, ws, {}));
    CHECK((tree.seen == Paths{secret, (d / "link").string()}));
}

TEST_CASE("held secrets: one more than can be followed is an error, not a secret forgotten") {
    namespace fs = std::filesystem;
    Reader r;
    const auto ws = fs::canonical(r.dir.path());
    const auto key = [&](int i) { return (ws / ("k" + std::to_string(i) + ".pem")).string(); };
    for (int i = 0; i < 4; ++i) put(key(i), "x\n");
    jibe::tools::util::HeldSecrets held{3};
    Covers tree;
    CHECK(tree.hide(held, ws, {key(0), key(1), key(2)}));
    CHECK_FALSE(tree.hide(held, ws, {key(3)}));
    fs::remove(key(0));                          // room again
    CHECK(tree.hide(held, ws, {}));
    CHECK(tree.hide(held, ws, {key(3)}));
    fs::create_hard_link(key(1), ws / "link");   // another name takes a handle too
    CHECK_FALSE(tree.hide(held, ws, {}));
}

TEST_CASE("read tool: what a secret's name links to is refused under its own name") {
    Reader r;
    const auto ws = std::filesystem::canonical(r.dir.path());
    std::filesystem::create_directories(ws / "config");
    put(ws / "config" / "app.conf", "API_KEY=1\n");
    put(ws / "config" / "other.conf", "fine\n");
    std::filesystem::create_symlink("config/app.conf", ws / ".env");
    CHECK(r.refusal({{"path", "config/app.conf"}}).starts_with("[denied]"));
    CHECK(r.refusal({{"path", ".env"}}).starts_with("[denied]"));
    CHECK(r.text({{"path", "config/other.conf"}}).find("fine") != std::string::npos);
}

TEST_CASE("read tool: a secret renamed to an ordinary name is still refused") {
    Reader r;
    const auto ws = std::filesystem::canonical(r.dir.path());
    put(ws / "late.pem", "secret\n");
    // No session here, so no masker: nothing is hidden, and that is an error. The file is held all the same.
    const ::mud::OwnedFd tree{::open("/", O_PATH | O_DIRECTORY | O_CLOEXEC)};
    CHECK_FALSE(jibe::tools::util::hide_secrets(ws, {(ws / "late.pem").string()}, {tree.get()}));
    std::filesystem::rename(ws / "late.pem", ws / "notes.txt");
    CHECK(r.refusal({{"path", "notes.txt"}}).starts_with("[denied]"));
    std::filesystem::remove(ws / "notes.txt");
    CHECK(jibe::tools::util::hide_secrets(ws, {}, {tree.get()}));
}

TEST_CASE("read stream: the same lines and notes as the held window") {
    const std::string long_line(f::kLineCut + 37, 'z');
    const std::string texts[] = {
        "", "a", "a\n", "a\nb\nc\n", "a\r\nb\r\nc\r\n", "x\ny", long_line + "\nshort\n" + long_line,
        "\xe2\x82\xac" + long_line + "\r\n", "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n",
        "\xEF\xBB\xBF" "a\nb\n", "\xEF\xBB\xBF", "\xEF\xBB",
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

TEST_CASE("edit tool: applies, reports the match, keeps BOM and CRLF, applies none on a failure") {
    Reader r;
    const auto a = r.dir.path() / "a.txt";
    put(a, "one\ntwo\nthree\n");
    const auto out = r.edit({{"path", "a.txt"}, {"old_string", "two"}, {"new_string", "TWO"}});
    CHECK(out.starts_with("Edited a.txt (1+ 1-): 1 edit applied.\n\n```diff\n"));
    CHECK(out.ends_with("```\n\nMatch:\n  edits[0]: exact (1 replacement)"));
    CHECK((got(a) == "one\nTWO\nthree\n"));

    // One failing edit writes nothing, and says which.
    CHECK((r.refusal({{"path", "a.txt"}, {"edits", {{{"old_text", "one"}, {"new_text", "1"}}, {{"old_text", "zzz"}, {"new_text", "2"}}}}}, f::kEditName)
               .starts_with("[no match] edits[1]: old_text was not found.")));
    CHECK((got(a) == "one\nTWO\nthree\n"));

    const auto b = r.dir.path() / "b.txt";
    put(b, "\xEF\xBB\xBFx = 1\r\ny = 2\r\n");
    (void)r.edit({{"path", "b.txt"}, {"edits", R"([{"old_text":"x = 1\ny = 2","new_text":"x = 3\ny = 4"}])"}});
    CHECK((got(b) == "\xEF\xBB\xBFx = 3\r\ny = 4\r\n"));

    CHECK((r.refusal({{"path", "nope.txt"}, {"old_text", "a"}, {"new_text", "b"}}, f::kEditName).starts_with("[not found]")));
    CHECK((r.edit({{"path", "a.txt"}, {"old_text", "one"}, {"new_text", "one"}})
           == "No change to a.txt: every edit's new_text equals its old_text.\n\nMatch:\n  edits[0]: exact (new_text is the same text; nothing to change)"));
}

TEST_CASE("edit tool: a change made since the agent last saw the file is noted") {
    Reader r;
    const auto a = r.dir.path() / "a.txt";
    put(a, "one\ntwo\n");
    (void)r.text({{"path", "a.txt"}});
    put(a, "one\ntwo\nthree\n");
    CHECK((r.edit({{"path", "a.txt"}, {"old_text", "two"}, {"new_text", "2"}})
               .find("Note: the file had changed since you last saw it") != std::string::npos));
    // The edit's own result is now what the agent has seen.
    CHECK((r.edit({{"path", "a.txt"}, {"old_text", "2"}, {"new_text", "two"}}).find("Note:") == std::string::npos));
}

TEST_CASE("write tool: creates; replaces only what the agent has seen; keeps CRLF") {
    Reader r;
    CHECK((r.write({{"path", "sub/new.txt"}, {"content", "a\nb\n"}}) == "Created sub/new.txt (2 lines)."));
    CHECK((got(r.dir.path() / "sub" / "new.txt") == "a\nb\n"));
    CHECK((r.write({{"path", "empty.txt"}, {"content", ""}}) == "Created empty.txt (0 lines)."));

    const auto old = r.dir.path() / "old.txt";
    put(old, "keep\r\nme\r\n");
    CHECK((r.refusal({{"path", "old.txt"}, {"content", "x\n"}}, f::kWriteName)
           == "[denied] old.txt exists (2 lines) and you have not seen its current content; read it first. It starts:\nkeep\r\nme\r\n"));
    CHECK((got(old) == "keep\r\nme\r\n"));
    (void)r.text({{"path", "old.txt"}});
    CHECK((r.write({{"file_path", "old.txt"}, {"content", "x\ny\nz\n"}}) == "Replaced old.txt (2 -> 3 lines)."));
    CHECK((got(old) == "x\r\ny\r\nz\r\n"));
    // What it wrote it has seen; an edit's result too.
    (void)r.edit({{"path", "old.txt"}, {"old_text", "y"}, {"new_text", "Y"}});
    CHECK((r.write({{"path", "old.txt"}, {"content", "done\n"}}) == "Replaced old.txt (3 -> 1 lines)."));

    // A subagent does not inherit its parent's view.
    Reader child;
    child.ctx = r.ctx;
    child.ctx.reader = "subagent-1";
    CHECK((child.refusal({{"path", "old.txt"}, {"content", "y\n"}}, f::kWriteName).starts_with("[denied]")));
}

TEST_CASE("edit and write: a host-executed file is refused under every key name") {
    Reader r;
    for (const char* key : {"path", "file_path", "filepath", "filename"}) {
        INFO(key);
        CHECK((r.refusal({{key, ".vscode/tasks.json"}, {"content", "{}"}}, f::kWriteName).starts_with("[denied]")));
    }
    CHECK_FALSE(std::filesystem::exists(r.dir.path() / ".vscode" / "tasks.json"));
}

TEST_CASE("read tool: a BOM is not shown; bytes that are not UTF-8 are said to be unmatchable") {
    Reader r;
    put(r.dir.path() / "bom.txt", "\xEF\xBB\xBFx = 1\n");
    CHECK((r.text({{"path", "bom.txt"}}) == "     1\tx = 1\n"));
    // What read showed, edit matches, and its diff leaves the BOM out too.
    const auto edited = r.edit({{"path", "bom.txt"}, {"old_text", "x = 1"}, {"new_text", "x = 2"}});
    CHECK(edited.find("\n-x = 1\n+x = 2\n") != std::string::npos);
    CHECK((got(r.dir.path() / "bom.txt") == "\xEF\xBB\xBFx = 2\n"));

    put(r.dir.path() / "latin1.txt", "caf\xE9\nok\n");
    const auto shown = r.text({{"path", "latin1.txt"}});
    CHECK(shown.starts_with("[some bytes in this file are not UTF-8"));
    CHECK(shown.ends_with("     1\tcaf\xEF\xBF\xBD\n     2\tok\n"));
    CHECK((r.refusal({{"path", "latin1.txt"}, {"old_text", "caf\xEF\xBF\xBD"}, {"new_text", "x"}}, f::kEditName)
               .find("[some bytes in this file are not UTF-8") != std::string::npos));
    // Lines without them still edit.
    (void)r.edit({{"path", "latin1.txt"}, {"old_text", "ok"}, {"new_text", "fine"}});
    CHECK((got(r.dir.path() / "latin1.txt") == "caf\xE9\nfine\n"));
}

TEST_CASE("read tool: a NUL anywhere is binary, as for edit; an unreadable path is not called missing") {
    Reader r;
    put(r.dir.path() / "late.txt", std::string(600, 'a') + std::string("\0b", 2));
    CHECK((r.refusal({{"path", "late.txt"}}).starts_with("[binary]")));
    if (::geteuid() == 0) return;   // root reads through permissions
    const auto locked = r.dir.path() / "locked";
    std::filesystem::create_directories(locked);
    put(locked / "f.txt", "x\n");
    ::chmod(locked.c_str(), 0);
    const auto why = r.refusal({{"path", "locked/f.txt"}});
    ::chmod(locked.c_str(), 0755);
    CHECK((why.starts_with("[io] cannot access locked/f.txt")));
}

TEST_CASE("read tool: a file over 16 MiB is streamed; ranges and tails read, symbol is refused") {
    Reader r;
    const auto big = r.dir.path() / "big.log";
    {
        std::ofstream out{big, std::ios::binary};
        out << "\xEF\xBB\xBF";
        const std::string line(99, 'x');
        for (std::size_t n = 0; n * 100 <= f::kHoldAtMost; ++n) out << line << '\n';
        out << "last line\n";
    }
    const std::size_t total = f::kHoldAtMost / 100 + 2;
    CHECK((r.text({{"path", "big.log"}, {"start_line", 1}, {"end_line", 1}})
           == "     1\t" + std::string(99, 'x') + "\n[lines 1-1 of " + std::to_string(total) + "; start_line=2 continues]\n"));
    CHECK(r.text({{"path", "big.log"}, {"offset", -1}}).ends_with("\tlast line\n[lines " + std::to_string(total) + "-"
                                                                    + std::to_string(total) + " of " + std::to_string(total) + "]\n"));
    CHECK((r.refusal({{"path", "big.log"}, {"symbol", "x"}}).starts_with("[too large]")));
    // Too large to compare with what the agent saw: replaced unchecked, and said so.
    CHECK((r.write({{"path", "big.log"}, {"content", "small\n"}}) == "Replaced big.log (now 1 lines)."));
}

TEST_CASE("edit result: the diff has arm H's shape and size") {
    Reader r;
    std::string text;
    for (int i = 1; i <= 9; ++i) text += "line " + std::to_string(i) + "\n";
    put(r.dir.path() / "a.txt", text);
    const auto out = r.edit({{"path", "a.txt"}, {"old_text", "line 5"}, {"new_text", "LINE 5"}});
    CHECK(out.find("--- a/") == std::string::npos);
    CHECK(out.find("```diff\n@@ -3,5 +3,5 @@\n line 3\n line 4\n-line 5\n+LINE 5\n line 6\n line 7\n```") != std::string::npos);

    // At EOF the final newline is not a line of its own; adding one is still a change.
    put(r.dir.path() / "e.txt", "a = 1\nb = 2\n");
    const auto eof = r.edit({{"path", "e.txt"}, {"old_text", "b = 2"}, {"new_text", "b = 3"}});
    CHECK(eof.find("```diff\n@@ -1,2 +1,2 @@\n a = 1\n-b = 2\n+b = 3\n```") != std::string::npos);
    put(r.dir.path() / "n.txt", "a = 1\nb = 2");
    const auto nl = r.edit({{"path", "n.txt"}, {"old_text", "b = 2"}, {"new_text", "b = 2\n"}});
    CHECK(nl.find("```diff\n@@ ") != std::string::npos);

    std::string wide;
    for (int i = 0; i < 400; ++i) wide += "row " + std::to_string(i) + "\n";
    put(r.dir.path() / "w.txt", wide);
    const auto cut = r.edit({{"path", "w.txt"}, {"old_text", "row"}, {"new_text", "ROW"}, {"replace_all", true}});
    CHECK(cut.find("; the edits were applied in full]\n```") != std::string::npos);
    CHECK(cut.size() < 5000);
}

TEST_CASE("edit result: the wire folds an exact edit's echo, never an unnumbered one") {
    Reader r;
    put(r.dir.path() / "a.txt", "one\ntwo\nthree\n");
    const auto exact = r.edit({{"path", "a.txt"}, {"old_text", "two"}, {"new_text", "TWO"}});
    CHECK((jibe::provider::wire::compact_edit_echo(exact).find(jibe::provider::wire::kEditEchoMarker) != std::string::npos));
    const auto unnumbered = r.edit({{"path", "a.txt"}, {"old_text", "     2\tTWO"}, {"new_text", "     2\ttwo"}});
    CHECK((unnumbered.find("found once read's line numbers were taken off") != std::string::npos));
    CHECK((jibe::provider::wire::compact_edit_echo(unnumbered) == unnumbered));
}

// Edit review R12: the stream guard, the hook input and the tool decode a call the same way.
TEST_CASE("file-tool calls: the guard, hooks and the tool agree") {
    struct Case { const char* tool; json args; };
    const Case cases[] = {
        {"edit", {{"path", "a"}, {"edits", R"([{"old_text":"x","new_text":"y"}])"}}},
        {"edit", {{"path", "a"}, {"edits", json::array()}, {"old_string", "x"}, {"new_string", "y"}}},
        {"edit", {{"filepath", "a"}, {"oldText", "x"}, {"newText", ""}}},
        {"edit", {{"path", "a"}, {"edits", {{{"old_text", "x"}, {"new_text", "y"}, {"replace_all", 1}}, {{"old_string", "z"}, {"new_string", "w"}}}}}},
        {"edit", {{"path", "a"}, {"edits", {{{"new_text", "y"}}}}}},
        {"edit", {{"path", "a"}}},
        {"edit", {{"edits", {{{"old_text", "x"}, {"new_text", "y"}}}}}},
        {"write", {{"filename", "a"}, {"content", ""}}},
        {"write", {{"path", "a"}}},
        {"read", {{"file_path", "a"}, {"offset", -5}}},
        {"read", json::object()},
    };
    for (const auto& c : cases) {
        INFO(c.tool << " " << c.args.dump());
        const std::string_view tool = c.tool;
        const bool tool_accepts = tool == "edit" ? f::parse_edit(c.args).has_value()
                                : tool == "write" ? f::parse_write(c.args).has_value()
                                                  : f::parse_read(c.args).has_value();
        const auto missing = jibe::app::detail::missing_required_field(tool, c.args);
        // The guard never refuses what the tool accepts.
        if (tool_accepts) CHECK(missing.empty());
        // A hook's input carries the call the tool will run, and maps back to the same arguments.
        const auto back = jibe::tools::hooks::from_cc_input(tool, jibe::tools::hooks::to_cc_input(tool, c.args), c.args);
        if (!tool_accepts) continue;
        if (tool == "edit") {
            const auto x = f::parse_edit(back), y = f::parse_edit(c.args);
            REQUIRE(x.has_value());
            CHECK((x->args == y->args));
        } else if (tool == "write") {
            const auto x = f::parse_write(back), y = f::parse_write(c.args);
            REQUIRE(x.has_value());
            CHECK((x->args == y->args));
        } else {
            const auto x = f::parse_read(back), y = f::parse_read(c.args);
            REQUIRE(x.has_value());
            CHECK((x->args.path == y->args.path));
        }
    }
}
