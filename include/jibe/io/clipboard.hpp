#pragma once
// The Wayland clipboard, through wl-clipboard (wl-paste and wl-copy on PATH).
//
// Text paste is the terminal's job (bracketed paste). Ctrl+V reads here, for
// what a terminal can't paste: images and copied files.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace jibe {

struct ClipboardItem {
    enum class Kind : std::uint8_t { Text, Image };
    Kind        kind = Kind::Text;
    std::string mime;   // "image/png", "text/plain;charset=utf-8", ...
    std::string bytes;  // UTF-8 for Text, raw bytes for Image
    bool        literal = false;  // Text typed at the caret (copied files' paths), not a chip
};

// Why a clipboard read came back with nothing.
enum class ClipboardMiss : std::uint8_t {
    None,      // it didn't miss
    Empty,     // nothing is copied
    TooBig,    // over kClipboardMaxBytes
    NoRoute,   // no Wayland session, or wl-paste missing or failed; `error` says which
};

struct ClipboardContents {
    std::vector<ClipboardItem> items;
    ClipboardMiss miss = ClipboardMiss::None;
    std::string error;   // set when items is empty
};

// Largest paste accepted. Anthropic takes images up to 5 MB; the cap only stops a runaway read.
inline constexpr std::size_t kClipboardMaxBytes = std::size_t{32} << 20;

// The MIME type to read from `wl-paste --list-types` output (one per line): an image the
// models accept, else copied files, else text. Empty when none is usable.
[[nodiscard]] std::optional<std::string> pick_clipboard_type(std::string_view types);

// The local paths of a text/uri-list, separated by spaces, quoted when they hold
// whitespace or quotes. Non-file URIs are skipped.
[[nodiscard]] std::string uri_list_paths(std::string_view uri_list);

// Reads the clipboard with wl-paste. Blocking, so call it from a worker.
[[nodiscard]] ClipboardContents read_clipboard();

/// Write plain UTF-8 text to the clipboard with wl-copy. Callers also send
/// OSC 52, which reaches terminals outside a Wayland session.
/// On failure writes a one-line reason to `*error_out`.
bool write_clipboard_text(std::string_view text, std::string* error_out = nullptr);

} // namespace jibe
