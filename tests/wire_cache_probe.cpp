// wire_cache_probe — where does a real thread's prompt cache break?
//
// Rebuilds the Anthropic messages array for every request a thread made (one
// before each assistant message), exactly as the transport serialises it, and
// compares each with the one before. A provider caches a PREFIX, so the bytes
// two consecutive requests share from the start are what can be read back;
// everything after the first difference is written again. Run by hand:
//
//   ./build/agentty_standalone_tests wire_cache_probe ~/.agentty/threads/<id>.jsonl [samples]
//
// Prints the share of the previous request each one keeps, and for the worst
// breaks, the bytes on either side of the first difference. No thread given:
// prints usage and succeeds (ctest runs it bare).

#include "agtest_cap.hpp"
#include "agentty/io/thread_log.hpp"
#include "agentty/provider/anthropic/transport.hpp"
#include "agentty/runtime/app/cmd_factory.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <regex>
#include <string>
#include <vector>

using namespace agentty;

namespace {

// cache_control marks where a prefix may be cached; it moves every request
// by design and is not part of the cached content.
std::string strip_cache_control(const std::string& s) {
    static const std::regex cc(R"(,"cache_control":\{[^}]*\})");
    return std::regex_replace(s, cc, "");
}

std::string printable(std::string_view s) {
    std::string out;
    for (char c : s) out += (c == '\n' ? ' ' : c);
    return out;
}

// Byte offset just past each top-level element of a JSON array.
std::vector<std::size_t> element_ends(std::string_view a) {
    std::vector<std::size_t> ends;
    int depth = 0;
    bool str = false, esc = false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const char c = a[i];
        if (str) {
            if (esc) esc = false;
            else if (c == '\\') esc = true;
            else if (c == '"') str = false;
            continue;
        }
        if (c == '"') str = true;
        else if (c == '[' || c == '{') ++depth;
        else if (c == ']' || c == '}') {
            --depth;
            if (depth == 1 && c == '}') ends.push_back(i + 1);
        }
    }
    return ends;
}

// The anchor breakpoint wire_body pins: the largest multiple of 20 messages
// leaving a full step before the end (-1: none).
int anchor_of(int total) {
    constexpr int kStep = 20;
    if (total < 2 * kStep) return -1;
    const int a = ((total - kStep) / kStep) * kStep;
    return a > 0 && a < total - 2 ? a : -1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("wire_cache_probe: no thread file given, nothing to do.\n"
                    "usage: %s <thread.jsonl> [samples] [window=60] [skip_last=0]\n", argv[0]);
        return 0;
    }
    const std::filesystem::path p = argv[1];
    const int samples = argc > 2 ? std::atoi(argv[2]) : 5;
    // Rebuilding each request is O(thread), so all of them is quadratic: look
    // at the last `window` requests (0 = all).
    const std::size_t window = argc > 3 ? static_cast<std::size_t>(std::atoll(argv[3])) : 60;
    // Stop this many requests before the end, to look at an older stretch.
    const std::size_t skip_last = argc > 4 ? static_cast<std::size_t>(std::atoll(argv[4])) : 0;
    std::optional<Thread> loaded;
    if (auto log = ThreadLog::open_path(p)) loaded = log->load_thread(agtest::cap());
    if (!loaded) { std::fprintf(stderr, "load failed: %s\n", p.c_str()); return 2; }
    const Thread& full = *loaded;

    struct Break { std::size_t at, prev_len, kept; std::string before, after; };
    std::vector<Break> breaks;
    std::string prev;
    std::size_t requests = 0, kept_total = 0, prev_total = 0, full_keeps = 0;
    double cost_read = 0, cost_write = 0;
    std::size_t first = 1, stop = full.messages.size();
    {
        std::size_t seen = 0;
        for (std::size_t a = full.messages.size(); a-- > 1;) {
            if (full.messages[a].role != Role::Assistant) continue;
            ++seen;
            if (seen == skip_last + 1) stop = a + 1;
            if (window > 0 && seen == skip_last + window + 1) { first = a; break; }
        }
    }
    for (std::size_t a = first; a < stop; ++a) {
        if (full.messages[a].role != Role::Assistant) continue;
        // The request that produced messages[a]: everything before it, with
        // the compactions that already existed then.
        Thread t;
        t.id = full.id;
        t.messages.assign(full.messages.begin(), full.messages.begin() + static_cast<std::ptrdiff_t>(a));
        for (const auto& c : full.compactions)
            if (c.up_to_index <= a) t.compactions.push_back(c);
        Thread wire{ThreadId{""}, "", app::cmd::wire_messages_for(t), {}, {}};
        std::string body = strip_cache_control(
            provider::anthropic::messages_json_string(wire, /*include_thinking=*/true));
        ++requests;
        if (!prev.empty()) {
            // The array's closing ']' always differs once something is
            // appended, so compare without it.
            const std::string_view x{prev.data(), prev.size() - 1};
            const std::size_t n = std::min(x.size(), body.size());
            std::size_t i = 0;
            while (i < n && x[i] == body[i]) ++i;
            kept_total += i;
            prev_total += x.size();
            // What the provider can actually read back. It looks only at
            // breakpoints: the previous request's last message (a hit when the
            // whole previous prompt is unchanged), else this request's anchor
            // (a hit when nothing before it changed), else nothing past the
            // system prompt and tools. The rest is written. Bytes, weighted
            // 0.1x read / 2x write (1h TTL); only the ratio between runs counts.
            std::size_t read = 0;
            if (i == x.size()) {
                read = x.size();
            } else {
                const auto ends = element_ends(body);
                const int a = anchor_of(static_cast<int>(ends.size()));
                if (a > 0 && ends[static_cast<std::size_t>(a) - 1] <= i)
                    read = ends[static_cast<std::size_t>(a) - 1];
            }
            cost_read  += static_cast<double>(read) * 0.1;
            cost_write += static_cast<double>(body.size() - read) * 2.0;
            if (i == x.size()) ++full_keeps;
            else {
                const std::size_t lo = i > 160 ? i - 160 : 0;
                breaks.push_back({a, x.size(), i,
                                  printable(x.substr(lo, std::min<std::size_t>(320, x.size() - lo))),
                                  printable(std::string_view{body}.substr(lo, std::min<std::size_t>(320, body.size() - lo)))});
            }
        }
        prev = std::move(body);
    }
    std::printf("%s: %zu messages, %zu requests\n", p.filename().c_str(), full.messages.size(), requests);
    std::printf("requests that keep the whole previous prompt: %zu of %zu\n", full_keeps,
                requests ? requests - 1 : 0);
    std::printf("bytes kept from the previous prompt: %.1f%%\n",
                prev_total ? 100.0 * static_cast<double>(kept_total) / static_cast<double>(prev_total) : 100.0);
    std::printf("prompt cost (Mtok-equivalent, 3.5 B/tok): reads %.1f  writes %.1f  total %.1f\n",
                cost_read / 3.5e6, cost_write / 3.5e6, (cost_read + cost_write) / 3.5e6);
    std::sort(breaks.begin(), breaks.end(), [](const Break& l, const Break& r) {
        return (l.prev_len - l.kept) > (r.prev_len - r.kept);
    });
    for (int k = 0; k < samples && k < static_cast<int>(breaks.size()); ++k) {
        const auto& b = breaks[static_cast<std::size_t>(k)];
        std::printf("\n-- break before message %zu: kept %zu of %zu bytes (%.1f%%)\n", b.at, b.kept,
                    b.prev_len, 100.0 * static_cast<double>(b.kept) / static_cast<double>(b.prev_len));
        std::printf("   prev: ...%s\n   this: ...%s\n", b.before.c_str(), b.after.c_str());
    }
    return 0;
}
