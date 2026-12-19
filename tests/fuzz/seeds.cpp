// Writes seed inputs for the fuzz harnesses: real, well-formed examples of
// each format, so the fuzzer mutates from deep inside the parsers instead of
// rediscovering the syntax. Run by tests/fuzz/run.sh.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

static void put(const fs::path& dir, const std::string& name, char sel, std::string_view body) {
    std::ofstream f(dir / name, std::ios::binary);
    f.put(sel);
    f.write(body.data(), static_cast<std::streamsize>(body.size()));
}

int main(int argc, char** argv) {
    const fs::path tx_dir = argc > 1 ? argv[1] : "build-fuzz/corpus/fuzz_text";
    fs::create_directories(tx_dir);

    // fuzz_text: tool-call JSON as it streams, model ids, terminal output.
    put(tx_dir, "json", 1, "{\"path\":\"a.txt\",\"content\":\"line\\none \\\"q\\\" \\u00e9\"}");
    put(tx_dir, "json_cut", 2, "{\"path\":\"a.txt\",\"content\":\"half a li");
    put(tx_dir, "model", 18, "claude-sonnet-4-5-20250929Claude Sonnet 4.5");
    put(tx_dir, "model_q", 23, "qwen2.5-coder:32b-instruct-q4_K_M");
    put(tx_dir, "term", 0, "\x1b[1;31merror\x1b[0m: \x1b]0;title\x07ok\r\nprogress 10%\rprogress 99%\n\tdone\x7f");
    put(tx_dir, "utf8", 0, "caf\xc3\xa9 \xe6\xa8\xa1\xe5\x9e\x8b \xf0\x9f\x98\x80 \xc3 \xe6\xa8");
    return 0;
}
