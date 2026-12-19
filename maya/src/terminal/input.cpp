#include "maya/terminal/input.hpp"

#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace maya {

// ============================================================================
// InputParser public methods
// ============================================================================

auto InputParser::feed(std::string_view bytes) -> std::vector<Event> {
    std::vector<Event> events;

    // The rest of a bracketed paste whose stream stalled long enough that
    // flush_timeout() already handed over the first part. Everything up to
    // its ESC[201~ continues that paste; what follows is ordinary input.
    if (paste_tail_ && state_ == State::Ground && !bytes.empty()) {
        paste_tail_ = false;
        const auto end = bytes.find("\x1b[201~");
        const auto body = bytes.substr(0, end);
        if (!body.empty()) {
            events.emplace_back(PasteEvent{std::string(body), /*unbracketed=*/false, /*continues=*/true});
        }
        if (end == std::string_view::npos) {
            paste_tail_ = true;   // still no terminator: keep going
            return events;
        }
        bytes.remove_prefix(end + 6);
        in_burst_ = false;
        if (bytes.empty()) return events;
        auto rest = feed(bytes);
        for (auto& e : rest) events.push_back(std::move(e));
        return events;
    }

    // A terminal without bracketed paste (or one that drops the markers,
    // like some over ssh) delivers a paste as plain bytes. One read holding
    // a long run of them is not typing; nobody types that fast. Hand it over
    // as one PasteEvent so the app shows it as a paste, not thousands of
    // keystrokes dumped into the input. A big paste comes in several reads;
    // each is its own event, marked unbracketed, and the app joins them. A
    // short read right after such a burst (its tail) is part of it too.
    const auto now = clock::now();
    // A big read right after a burst is more of it however long the reader
    // took (a busy app reads a large paste slowly). A small one only counts
    // if it came quickly, so a key typed after a paste stays a key.
    if (in_burst_ && bytes.size() < kUnbracketedPasteMin && now - last_burst_ > kBurstGap)
        in_burst_ = false;
    if (in_burst_ && now - last_burst_ > kBurstIdle && !paste_tail_) in_burst_ = false;
    if (state_ == State::Ground && !bytes.empty()
        && (bytes.size() >= kUnbracketedPasteMin || in_burst_)) {
        // We ask the terminal for a DSR after every frame, so its ack
        // (ESC[0n) can land in the middle of a read of pasted bytes. Take
        // those out first: left in, the read isn't "plain", and the whole
        // read (kilobytes of an image sent as text) would be typed in as keys.
        std::string cleaned;
        std::string_view body = bytes;
        int acks = 0;
        if (bytes.find('\x1b') != std::string_view::npos) {
            cleaned.reserve(bytes.size());
            for (std::size_t i = 0; i < bytes.size();) {
                const auto rest = bytes.substr(i);
                if (rest.starts_with("\x1b[0n") || rest.starts_with("\x1b[3n")) {
                    ++acks;
                    i += 4;
                    continue;
                }
                cleaned += bytes[i++];
            }
            body = cleaned;
        }
        bool plain = !body.empty();
        for (unsigned char c : body)
            if (c == 0x1b || (c < 0x20 && c != '\n' && c != '\r' && c != '\t')) { plain = false; break; }
        if (plain && (body.size() >= kUnbracketedPasteMin || in_burst_)) {
            acks_ += acks;
            const bool continues = in_burst_;
            // Reads come in whatever sizes the pty hands over (a 4 KB write
            // can arrive as 4095 + 1), so a short read doesn't end the burst;
            // only a quiet gap of kBurstGap does.
            in_burst_ = true;
            last_burst_ = now;
            events.emplace_back(PasteEvent{std::string(body), /*unbracketed=*/true, continues});
            return events;
        }
        // Only acks, mid-burst: they're acks, and the paste goes on.
        if (body.empty() && in_burst_) {
            acks_ += acks;
            return events;
        }
    }
    in_burst_ = false;

    for (size_t i = 0; i < bytes.size(); ++i) {
        auto ch = static_cast<uint8_t>(bytes[i]);

        switch (state_) {
        case State::Ground:
            if (ch == 0x1b) {
                // Start of escape sequence
                buf_.clear();
                buf_ += static_cast<char>(ch);
                state_ = State::Escape;
                escape_start_ = clock::now();
            } else {
                ground_byte(ch, events);
            }
            break;

        case State::Escape:
            if (ch == 0x1b) {
                // Double-ESC. Legacy altSendsEscape terminals prefix an
                // ESC to mean Alt: ESC ESC alone is Alt+Escape, and
                // ESC ESC [ A is Alt+Up. Latch alt and keep waiting for
                // the rest — do NOT append the second ESC to buf_, so
                // downstream parsers (parse_csi strips exactly "\x1b[")
                // see the canonical single-ESC form.
                //
                // The old code fell into emit_alt_key(0x1b), whose
                // ch < 0x20 remap produced Ctrl+Alt+'{' — a garbage
                // event — and then re-parsed the sequence tail as bare
                // keystrokes.
                if (pending_alt_) {
                    // Triple-ESC: resolve the pending pair as Alt+Escape,
                    // restart a fresh (single) escape with this byte.
                    events.emplace_back(KeyEvent{
                        .key = SpecialKey::Escape,
                        .mods = {.alt = true},
                        .raw_sequence = "\x1b\x1b",
                    });
                    pending_alt_ = false;
                } else {
                    pending_alt_ = true;
                }
                escape_start_ = clock::now();
                break;
            }
            if (ch >= 0x80) {
                // Alt + non-ASCII: terminals send ESC followed by the
                // key's UTF-8 bytes (Alt+é = ESC 0xC3 0xA9). Decode the
                // codepoint through the shared UTF-8 machinery with the
                // alt latch set; the completed KeyEvent carries alt=true.
                // Previously this path emitted Alt+CharKey{lead-byte}
                // plus stray invalid-byte events for the continuations.
                pending_alt_ = true;
                std::string prefix = std::move(buf_);
                buf_.clear();
                if (!begin_utf8(ch, std::move(prefix))) {
                    // Invalid lead after ESC — emit the replacement
                    // character with alt, resync to Ground.
                    events.emplace_back(KeyEvent{
                        .key = CharKey{char32_t{0xFFFD}},
                        .mods = {.alt = true},
                        .raw_sequence = std::string(1, static_cast<char>(ch)),
                    });
                    state_ = State::Ground;
                    pending_alt_ = false;
                }
                break;
            }
            buf_ += static_cast<char>(ch);
            if (ch == '[') {
                state_ = State::Csi;
            } else if (ch == 'O') {
                state_ = State::Ss3;
            } else if (ch == ']') {
                state_ = State::Osc;
                pending_alt_ = false;   // OSC replies aren't keyboard input
            } else {
                // Alt + key (emit_alt_key already sets alt; a latched
                // double-ESC collapses into the same event)
                emit_alt_key(ch, events);
                state_ = State::Ground;
                pending_alt_ = false;
            }
            break;

        case State::Csi:
            // Bound the CSI buffer. Every real CSI is a few dozen bytes at
            // most (params + intermediates + one final byte); a stream
            // that keeps feeding parameter bytes with no final (hostile
            // peer, corrupted pty) must not grow buf_ forever. On
            // overflow, abandon the sequence and return to Ground — the
            // bytes are dropped, never emitted as a corrupt event.
            if (buf_.size() >= kMaxCsiLen) {
                state_ = State::Ground;
                buf_.clear();
                pending_alt_ = false;
                break;
            }
            buf_ += static_cast<char>(ch);
            if (is_csi_final(ch)) {
                // Apply a latched double-ESC alt prefix to whatever key
                // events this CSI resolves to (ESC ESC [ A = Alt+Up).
                // Mouse / focus / paste events are left untouched — the
                // latch is a keyboard-modifier convention only.
                const std::size_t before = events.size();
                const int acks_before = acks_;
                parse_csi(events);
                // ...unless the CSI was a REPORT (the per-frame ack,
                // `CSI 0 n`). A report is the terminal talking, not a key,
                // so the ESC before it was never a prefix: it was the
                // Escape key, pressed while an ack was on its way. Every
                // frame sends a DSR, so this race lost nearly every Escape.
                if (pending_alt_ && acks_ != acks_before && events.size() == before) {
                    events.emplace_back(KeyEvent{.key = SpecialKey::Escape, .raw_sequence = "\x1b"});
                } else if (pending_alt_) {
                    for (std::size_t k = before; k < events.size(); ++k)
                        if (auto* ke = std::get_if<KeyEvent>(&events[k]))
                            ke->mods.alt = true;
                }
                if (state_ == State::Csi)
                    state_ = State::Ground;
                pending_alt_ = false;
            }
            // Intermediate and parameter bytes: keep accumulating
            break;

        case State::Ss3: {
            buf_ += static_cast<char>(ch);
            const std::size_t before = events.size();
            parse_ss3(ch, events);
            if (pending_alt_) {
                for (std::size_t k = before; k < events.size(); ++k)
                    if (auto* ke = std::get_if<KeyEvent>(&events[k]))
                        ke->mods.alt = true;
            }
            state_ = State::Ground;
            pending_alt_ = false;
            break;
        }

        case State::Osc:
            // Bound the OSC buffer. A well-behaved terminal terminates an
            // OSC promptly; an unterminated / runaway one (or a hostile
            // peer streaming megabytes with no ST) must not grow buf_
            // without limit. On overflow, abandon the sequence and
            // return to Ground; the partial OSC is dropped.
            if (buf_.size() >= kMaxOscLen) {
                state_ = State::Ground;
                buf_.clear();
                break;
            }
            buf_ += static_cast<char>(ch);
            // A frame's DSR reply (ESC[0n) can land inside an OSC reply:
            // it's an ack, not OSC data.
            if (ch == 'n' && buf_.size() >= 4) {
                const auto tail = std::string_view(buf_).substr(buf_.size() - 4);
                if (tail == "\x1b[0n" || tail == "\x1b[3n") {
                    buf_.resize(buf_.size() - 4);
                    ++acks_;
                    break;
                }
            }
            // OSC is terminated by BEL (0x07) or ST (ESC \). No OSC reply
            // carries anything the app reads, so the sequence is dropped.
            if (ch == 0x07
                || (buf_.size() >= 2 && buf_[buf_.size() - 2] == '\x1b' && ch == '\\')) {
                buf_.clear();
                state_ = State::Ground;
            }
            break;

        case State::Utf8:
            if ((ch & 0xC0) == 0x80) {
                // Valid continuation byte
                utf8_cp_ = (utf8_cp_ << 6) | (ch & 0x3F);
                utf8_raw_ += static_cast<char>(ch);
                if (--utf8_remaining_ == 0) {
                    // Structural validation before emitting. A malformed
                    // encoder (or hostile peer) can produce sequences
                    // that decode "successfully" to codepoints UTF-8
                    // forbids; launder them all to U+FFFD:
                    //   - overlong: cp below the lead byte's minimum
                    //     (classic smuggling vector — 0xC0 0xAF → '/')
                    //   - surrogate halves D800–DFFF (not scalar values)
                    //   - above U+10FFFF
                    const bool valid =
                        utf8_cp_ >= utf8_min_
                        && utf8_cp_ <= 0x10FFFF
                        && !(utf8_cp_ >= 0xD800 && utf8_cp_ <= 0xDFFF);
                    events.emplace_back(KeyEvent{
                        .key = CharKey{valid ? utf8_cp_
                                             : char32_t{0xFFFD}},
                        .mods = {.alt = pending_alt_},
                        .raw_sequence = std::move(utf8_raw_),
                    });
                    state_ = State::Ground;
                    pending_alt_ = false;
                }
            } else {
                // Invalid continuation — the partial sequence is
                // malformed. Emit U+FFFD for it (the old code dropped
                // the accumulated bytes silently) and resync on this
                // byte, which may be the start of something valid.
                events.emplace_back(KeyEvent{
                    .key = CharKey{char32_t{0xFFFD}},
                    .mods = {.alt = pending_alt_},
                    .raw_sequence = std::move(utf8_raw_),
                });
                state_ = State::Ground;
                pending_alt_ = false;
                --i; // reprocess this byte
            }
            break;

        case State::BracketedPaste:
            buf_ += static_cast<char>(ch);
            // The screen asks for a DSR after every frame (flow control), and
            // a frame drawn while a long paste streams in puts the terminal's
            // reply (ESC[0n) in the middle of the paste bytes. It is an ack,
            // not paste: take it out, or it corrupts the paste (an image sent
            // as text no longer decodes).
            if (ch == 'n' && buf_.size() >= 4) {
                const auto tail = std::string_view(buf_).substr(buf_.size() - 4);
                if (tail == "\x1b[0n" || tail == "\x1b[3n") {
                    buf_.resize(buf_.size() - 4);
                    ++acks_;
                    break;
                }
            }
            // Look for the terminator: ESC [201~
            if (buf_.size() >= 6) {
                auto tail = std::string_view(buf_).substr(buf_.size() - 6);
                if (tail == "\x1b[201~") {
                    // Emit paste content (strip the terminator)
                    auto content = buf_.substr(0, buf_.size() - 6);
                    events.emplace_back(PasteEvent{std::move(content)});
                    buf_.clear();
                    state_ = State::Ground;
                    break;
                }
            }
            // Bound the paste accumulation: a paste whose ESC[201~
            // terminator never arrives (dropped bytes, a hostile peer)
            // must not grow buf_ forever. Past the cap, ship what
            // arrived as a PasteEvent CHUNK and stay in BracketedPaste
            // — an oversized paste streams out as multiple events
            // rather than one truncated event plus garbage keystrokes.
            //
            // Crucially, withhold any buffer tail that is a proper
            // prefix of the terminator: if the cap lands mid-"\x1b[201~",
            // a naive flush would ship half the terminator inside the
            // paste content and re-parse the other half as keystrokes
            // (paste injection). The ≤5 withheld bytes complete (or
            // fail) the match against subsequent input as usual.
            if (buf_.size() >= kMaxOscLen) {
                static constexpr std::string_view kTerm = "\x1b[201~";
                std::size_t keep = 0;
                for (std::size_t k = kTerm.size() - 1; k > 0; --k) {
                    if (buf_.size() >= k
                        && std::string_view(buf_).substr(buf_.size() - k)
                               == kTerm.substr(0, k)) {
                        keep = k;
                        break;
                    }
                }
                std::string chunk = buf_.substr(0, buf_.size() - keep);
                buf_.erase(0, buf_.size() - keep);
                events.emplace_back(PasteEvent{std::move(chunk)});
            }
            break;
        }
    }

    // Inactivity clock for flush_timeout(): any partial sequence still
    // pending after this feed measures its timeout from the LAST byte
    // that arrived, so a slowly-streaming (but live) sequence is never
    // chopped mid-flight — only a genuinely stalled one.
    if (state_ != State::Ground && !bytes.empty())
        escape_start_ = clock::now();

    return events;
}

auto InputParser::flush_timeout() -> std::vector<Event> {
    std::vector<Event> events;
    if (state_ == State::Ground) return events;

    const auto elapsed = clock::now() - escape_start_;

    // Return-to-ground hygiene shared by every branch below.
    auto to_ground = [&] {
        state_ = State::Ground;
        buf_.clear();
        utf8_raw_.clear();
        utf8_remaining_ = 0;
        pending_alt_ = false;
    };

    switch (state_) {
    case State::Escape:
        // The classic lone-ESC disambiguation: no second byte arrived, so
        // it really was the Escape key (Alt+Escape after a double-ESC).
        if (elapsed >= escape_timeout_) {
            events.emplace_back(KeyEvent{
                .key = SpecialKey::Escape,
                .mods = {.alt = pending_alt_},
                .raw_sequence = std::move(buf_),
            });
            to_ground();
        }
        break;

    case State::Csi:
    case State::Ss3:
        // Truncated control sequence (dropped bytes on a flaky pty /
        // SSH). Abandon it — emitting a guess would be worse.
        // Without this rescue the FSM wedged here FOREVER: has_pending()
        // kept the event loop waking every 16ms, and the user's next
        // real keystrokes were swallowed as CSI parameter bytes until
        // one happened to land in the final-byte range 0x40–0x7E.
        if (elapsed >= escape_timeout_) to_ground();
        break;

    case State::Utf8:
        // Truncated codepoint. Surface U+FFFD so the byte loss is
        // visible (and any latched Alt isn't silently dropped), resync.
        if (elapsed >= escape_timeout_) {
            events.emplace_back(KeyEvent{
                .key = CharKey{char32_t{0xFFFD}},
                .mods = {.alt = pending_alt_},
                .raw_sequence = std::move(utf8_raw_),
            });
            to_ground();
        }
        break;

    case State::Osc:
        // An INACTIVITY deadline (feed() refreshes escape_start_ on every
        // chunk), so only a truly dead sequence is abandoned.
        if (elapsed >= kOscTimeout) to_ground();
        break;

    case State::BracketedPaste:
        // Lost terminator. Flush what arrived as a best-effort paste —
        // for a real (huge but healthy) paste the inactivity clock keeps
        // resetting, so this only fires when the stream truly died.
        if (elapsed >= kPasteTimeout) {
            if (!buf_.empty()) events.emplace_back(PasteEvent{std::move(buf_)});
            to_ground();
            // The stream may only have stalled (a slow ssh link): if more
            // arrives, it is the rest of this paste, not typing, and its
            // ESC[201~ must not leak. paste_tail_ makes feed() hand it on
            // as a continuation.
            paste_tail_ = true;
            in_burst_ = true;
            last_burst_ = clock::now();
        }
        break;

    case State::Ground:
        break;
    }

    return events;
}

bool InputParser::has_pending() const noexcept {
    return state_ != State::Ground;
}

void InputParser::reset() noexcept {
    state_ = State::Ground;
    buf_.clear();
    pending_alt_ = false;
    in_burst_ = false;
    paste_tail_ = false;
    utf8_remaining_ = 0;
    utf8_raw_.clear();
}

// ============================================================================
// InputParser private methods
// ============================================================================

bool InputParser::begin_utf8(uint8_t ch, std::string prefix) {
    // Classify the lead byte, rejecting values that can only produce
    // ill-formed UTF-8 (RFC 3629 table):
    //   0x80–0xBF  stray continuation (no lead)
    //   0xC0/0xC1  2-byte lead whose every decoding is overlong
    //   0xF5–0xFF  4-byte lead beyond U+10FFFF (or 5/6-byte legacy)
    // utf8_min_ records the smallest codepoint the accepted lead may
    // encode; the completion path rejects anything below it (overlong)
    // plus surrogates — so both halves of validation are structural.
    int      len;
    char32_t min;
    if ((ch & 0xE0) == 0xC0)      { len = 2; min = 0x80; }
    else if ((ch & 0xF0) == 0xE0) { len = 3; min = 0x800; }
    else if ((ch & 0xF8) == 0xF0) { len = 4; min = 0x10000; }
    else return false;              // stray continuation or 0xF8+
    if (ch < 0xC2) return false;    // 0xC0/0xC1: overlong by construction
    if (ch > 0xF4) return false;    // beyond U+10FFFF by construction

    utf8_cp_        = ch & (0xFF >> (len + 1));
    utf8_remaining_ = static_cast<uint8_t>(len - 1);
    utf8_min_       = min;
    utf8_raw_       = std::move(prefix);
    utf8_raw_      += static_cast<char>(ch);
    state_          = State::Utf8;
    return true;
}

void InputParser::ground_byte(uint8_t ch, std::vector<Event>& events) {
    if (ch == '\r' || ch == '\n') {
        events.emplace_back(KeyEvent{
            .key = SpecialKey::Enter,
            .mods = {},
            .raw_sequence = std::string(1, static_cast<char>(ch)),
        });
    } else if (ch == '\t') {
        events.emplace_back(KeyEvent{
            .key = SpecialKey::Tab,
            .mods = {},
            .raw_sequence = "\t",
        });
    } else if (ch == 0x7f) {
        events.emplace_back(KeyEvent{
            .key = SpecialKey::Backspace,
            .mods = {},
            .raw_sequence = std::string(1, static_cast<char>(ch)),
        });
    } else if (ch == 0x08) {
        events.emplace_back(KeyEvent{
            .key = SpecialKey::Backspace,
            .mods = {.ctrl = true},
            .raw_sequence = std::string(1, static_cast<char>(ch)),
        });
    } else if (ch == 0x1f) {
        events.emplace_back(KeyEvent{
            .key = CharKey{U'/'},
            .mods = {.ctrl = true},
            .raw_sequence = std::string(1, static_cast<char>(ch)),
        });
    } else if (ch < 0x20) {
        // Ctrl + letter (Ctrl-A = 0x01, Ctrl-Z = 0x1a)
        char32_t letter = static_cast<char32_t>(ch + 'a' - 1);
        events.emplace_back(KeyEvent{
            .key = CharKey{letter},
            .mods = {.ctrl = true},
            .raw_sequence = std::string(1, static_cast<char>(ch)),
        });
    } else if (ch < 0x80) {
        // Printable ASCII
        events.emplace_back(KeyEvent{
            .key = CharKey{static_cast<char32_t>(ch)},
            .mods = {},
            .raw_sequence = std::string(1, static_cast<char>(ch)),
        });
    } else if (!begin_utf8(ch, {})) {
        // Invalid UTF-8 lead (stray continuation, overlong 0xC0/0xC1,
        // 0xF5+). Strict decoder: emit U+FFFD rather than laundering
        // the raw byte into a bogus codepoint — the old fallback
        // emitted CharKey{ch}, which smuggled non-characters into
        // hosts' text handling.
        events.emplace_back(KeyEvent{
            .key = CharKey{char32_t{0xFFFD}},
            .mods = {},
            .raw_sequence = std::string(1, static_cast<char>(ch)),
        });
    }
}

void InputParser::emit_alt_key(uint8_t ch, std::vector<Event>& events) {
    KeyEvent ev{
        .key = CharKey{static_cast<char32_t>(ch)},
        .mods = {.alt = true},
        .raw_sequence = std::move(buf_),
    };

    // Remap specific keys
    if (ch == '\r' || ch == '\n') {
        ev.key = SpecialKey::Enter;
    } else if (ch == 0x7f) {
        ev.key = SpecialKey::Backspace;
    } else if (ch < 0x20) {
        ev.key  = CharKey{static_cast<char32_t>(ch + 'a' - 1)};
        ev.mods.ctrl = true;
    }

    events.emplace_back(std::move(ev));
}

void InputParser::parse_csi(std::vector<Event>& events) {
    // Strip ESC [ prefix
    std::string_view seq(buf_);
    seq.remove_prefix(2); // skip \x1b[

    if (seq.empty()) return;

    uint8_t final_byte = static_cast<uint8_t>(seq.back());
    std::string_view params_str = seq.substr(0, seq.size() - 1);

    // ── Terminal REPORTS are answers, not keystrokes ──────────────────
    //
    // A private-mode CSI (`CSI ? … <final>`) is something the terminal said
    // back to us: DA1 (`CSI ? 1;2 c`), DECRPM (`CSI ? 2026;2 $ y`), DECXCPR,
    // and friends. They are solicited during startup probing, but a reply
    // can arrive AFTER its probe window closes — trivially so over ssh,
    // where a reply fragments and the tail lands milliseconds late, or when
    // the terminal is slow enough that the deadline expires first.
    //
    // Such a late reply used to fall through to the "unknown sequence"
    // fallback at the bottom of this function, which emits a literal '?'
    // CharKey. The user sees a composer that starts with a stray `?` they
    // never typed, and — because the reply also carries the parameter bytes
    // as further unknown input — a burst of spurious key events that make
    // the caret jitter. Both symptoms, one cause.
    //
    // Reports are unconditionally CONSUMED: this parser has no consumer for
    // them (the startup probe reads them off the fd directly, before the
    // parser is in the loop), so the only correct thing to do with a late
    // one is drop it. Silence is the contract — never invent input the user
    // did not type.
    if (!params_str.empty() && params_str.front() == '?') {
        buf_.clear();
        return;
    }

    // `CSI 0 n`: the terminal's answer to our per-frame DSR (`CSI 5 n`),
    // i.e. a frame acknowledgement. Counted for the screen's flow control,
    // and consumed: it's a report, not a key. (`CSI 3 n` would mean the
    // terminal is malfunctioning; it still proves the frame was parsed.)
    if (final_byte == 'n' && (params_str == "0" || params_str == "3")) {
        ++acks_;
        buf_.clear();
        return;
    }

    // Check for bracketed paste start
    if (final_byte == '~') {
        auto params = parse_params(params_str);
        if (!params.empty()) {
            int code = params[0];
            if (code == 200) {
                // Bracketed paste start
                state_ = State::BracketedPaste;
                buf_.clear();
                return;
            }
            // xterm modifyOtherKeys=2: CSI 27 ; <mods> ; <keycode> ~
            // The sentinel `27` (ESC code) marks this as a modified-key
            // report; the real codepoint is in params[2]. Used for keys
            // whose plain encoding lacks modifier info — Shift+Enter,
            // Ctrl+Enter, etc — on terminals that don't speak KKP.
            if (code == 27 && params.size() >= 3) {
                int mod_param = params[1];
                int keycode   = params[2];
                Modifiers mods;
                if (mod_param > 1) mods = Modifiers::from_param(mod_param);
                std::optional<Key> k;
                switch (keycode) {
                    case 9:   k = SpecialKey::Tab;       break;
                    case 13:  k = SpecialKey::Enter;     break;
                    case 27:  k = SpecialKey::Escape;    break;
                    case 127: k = SpecialKey::Backspace; break;
                    default:
                        if (keycode >= 32 && keycode < 0x110000)
                            k = CharKey{static_cast<char32_t>(keycode)};
                        break;
                }
                if (k) {
                    events.emplace_back(KeyEvent{
                        .key = *k,
                        .mods = mods,
                        .raw_sequence = std::move(buf_),
                    });
                }
                return;
            }
            // Tilde-terminated special keys
            handle_tilde_key(code, params.size() > 1 ? params[1] : 1, events);
            return;
        }
    }

    // Focus events: CSI I (focus in) and CSI O (focus out)
    if (final_byte == 'I') {
        events.emplace_back(FocusEvent{.focused = true});
        return;
    }
    if (final_byte == 'O') {
        events.emplace_back(FocusEvent{.focused = false});
        return;
    }

    // SGR mouse: CSI < Pb ; Px ; Py M/m
    if (!params_str.empty() && params_str[0] == '<'
        && (final_byte == 'M' || final_byte == 'm'))
    {
        parse_sgr_mouse(params_str.substr(1), final_byte, events);
        return;
    }

    // Arrow keys, Home, End with optional modifiers
    // CSI [modifier] A/B/C/D/H/F
    if ((final_byte >= 'A' && final_byte <= 'F') || final_byte == 'H') {
        auto params = parse_params(params_str);
        Modifiers mods;
        if (params.size() >= 2 && params[1] > 1) {
            mods = Modifiers::from_param(params[1]);
        }

        std::optional<SpecialKey> sk;
        switch (final_byte) {
            case 'A': sk = SpecialKey::Up;    break;
            case 'B': sk = SpecialKey::Down;  break;
            case 'C': sk = SpecialKey::Right; break;
            case 'D': sk = SpecialKey::Left;  break;
            case 'H': sk = SpecialKey::Home;  break;
            case 'F': sk = SpecialKey::End;   break;
        }

        if (sk) {
            events.emplace_back(KeyEvent{
                .key = *sk,
                .mods = mods,
                .raw_sequence = std::move(buf_),
            });
        }
        return;
    }

    // Shift-Tab: CSI Z
    if (final_byte == 'Z') {
        events.emplace_back(KeyEvent{
            .key = SpecialKey::BackTab,
            .mods = {.shift = true},
            .raw_sequence = std::move(buf_),
        });
        return;
    }

    // CSI u -- Kitty / Unicode keyboard protocol: ESC [ <codepoint> ; <mods> u
    // Encodes any Unicode codepoint with unambiguous modifier flags.
    if (final_byte == 'u') {
        auto params = parse_params(params_str);
        if (!params.empty()) {
            int codepoint = params[0];
            Modifiers mods;
            if (params.size() >= 2 && params[1] > 1) {
                mods = Modifiers::from_param(params[1]);
            }

            std::optional<Key> key;
            switch (codepoint) {
                // Shift+Tab must surface as BackTab (as the legacy `CSI Z`
                // path does) so callers that special-case BackTab keep
                // working when the kitty protocol is active.
                case 9:   key = mods.shift ? SpecialKey::BackTab
                                           : SpecialKey::Tab;       break;
                case 13:  key = SpecialKey::Enter;     break;
                case 27:  key = SpecialKey::Escape;    break;
                case 127: key = SpecialKey::Backspace; break;
                // Function keys encoded as codepoints >= 57344 (Kitty extension)
                case 57344: key = SpecialKey::F1;  break;
                case 57345: key = SpecialKey::F2;  break;
                case 57346: key = SpecialKey::F3;  break;
                case 57347: key = SpecialKey::F4;  break;
                case 57348: key = SpecialKey::F5;  break;
                case 57349: key = SpecialKey::F6;  break;
                case 57350: key = SpecialKey::F7;  break;
                case 57351: key = SpecialKey::F8;  break;
                case 57352: key = SpecialKey::F9;  break;
                case 57353: key = SpecialKey::F10; break;
                case 57354: key = SpecialKey::F11; break;
                case 57355: key = SpecialKey::F12; break;
                // Arrow keys / navigation
                case 57356: key = SpecialKey::Up;       break;
                case 57357: key = SpecialKey::Down;     break;
                case 57358: key = SpecialKey::Left;     break;
                case 57359: key = SpecialKey::Right;    break;
                case 57360: key = SpecialKey::Home;     break;
                case 57361: key = SpecialKey::End;      break;
                case 57362: key = SpecialKey::PageUp;   break;
                case 57363: key = SpecialKey::PageDown; break;
                case 57364: key = SpecialKey::Insert;   break;
                case 57365: key = SpecialKey::Delete;   break;
                default:
                    if (codepoint >= 32 && codepoint < 0x110000) {
                        key = CharKey{static_cast<char32_t>(codepoint)};
                    }
                    break;
            }

            if (key) {
                events.emplace_back(KeyEvent{
                    .key = *key,
                    .mods = mods,
                    .raw_sequence = std::move(buf_),
                });
            }
            return;
        }
    }

    // Fallback: emit as unknown key event with raw sequence
    events.emplace_back(KeyEvent{
        .key = CharKey{U'?'},
        .mods = {},
        .raw_sequence = std::move(buf_),
    });
}

void InputParser::handle_tilde_key(int code, int modifier_param, std::vector<Event>& events) {
    Modifiers mods;
    if (modifier_param > 1) {
        mods = Modifiers::from_param(modifier_param);
    }

    std::optional<SpecialKey> sk;
    switch (code) {
        case 1:  sk = SpecialKey::Home;   break;
        case 2:  sk = SpecialKey::Insert;  break;
        case 3:  sk = SpecialKey::Delete;  break;
        case 4:  sk = SpecialKey::End;     break;
        case 5:  sk = SpecialKey::PageUp;  break;
        case 6:  sk = SpecialKey::PageDown; break;
        case 11: sk = SpecialKey::F1;      break;
        case 12: sk = SpecialKey::F2;      break;
        case 13: sk = SpecialKey::F3;      break;
        case 14: sk = SpecialKey::F4;      break;
        case 15: sk = SpecialKey::F5;      break;
        case 17: sk = SpecialKey::F6;      break;
        case 18: sk = SpecialKey::F7;      break;
        case 19: sk = SpecialKey::F8;      break;
        case 20: sk = SpecialKey::F9;      break;
        case 21: sk = SpecialKey::F10;     break;
        case 23: sk = SpecialKey::F11;     break;
        case 24: sk = SpecialKey::F12;     break;
        case 201: return; // Bracketed paste end (handled elsewhere)
        default: return;
    }

    if (sk) {
        events.emplace_back(KeyEvent{
            .key = *sk,
            .mods = mods,
            .raw_sequence = std::move(buf_),
        });
    }
}

void InputParser::parse_sgr_mouse(std::string_view params_str, uint8_t final_byte,
                                   std::vector<Event>& events)
{
    auto params = parse_params(params_str);
    if (params.size() < 3) return;

    int cb = params[0];
    int px = params[1];
    int py = params[2];

    // SGR mouse coordinates are 1-BASED (column/row 1 is the top-left cell).
    // A malformed report like `\x1b[<0;0;0m` yields 0, which downstream code
    // that converts to 0-based (px-1) would turn into -1 and use to index a
    // cell grid. Clamp to the valid floor at the trust boundary so no consumer
    // ever sees a sub-1 coordinate. (No upper clamp: the terminal size isn't
    // known here, and consumers already bound against the live viewport.)
    if (px < 1) px = 1;
    if (py < 1) py = 1;

    // Decode button and modifiers from cb
    Modifiers mods{
        .ctrl  = (cb & 16) != 0,
        .alt   = (cb & 8)  != 0,
        .shift = (cb & 4)  != 0,
    };

    int button_bits = cb & 0x43; // bits 0-1 and 6
    bool is_motion  = (cb & 32) != 0;

    MouseButton button   = MouseButton::None;
    MouseEventKind kind  = MouseEventKind::Press;

    if (final_byte == 'm') {
        kind = MouseEventKind::Release;
    } else if (is_motion) {
        kind = MouseEventKind::Move;
    }

    // Decode button. In SGR, a DRAG report is the held button's code with the
    // motion bit (32) set, so cb=32 (button_bits==0 + motion) is a genuine
    // LEFT-button drag and must decode as Left. A BUTTONLESS move is reported
    // as button code 3 (button_bits==3), which maps to None below — so no
    // special-casing is needed here; the plain table is correct.
    if (button_bits == 0)       button = MouseButton::Left;
    else if (button_bits == 1)  button = MouseButton::Middle;
    else if (button_bits == 2)  button = MouseButton::Right;
    else if (button_bits == 3)  button = MouseButton::None; // release / buttonless move
    else if (button_bits == 64) button = MouseButton::ScrollUp;
    else if (button_bits == 65) button = MouseButton::ScrollDown;
    else if (button_bits == 66) button = MouseButton::ScrollLeft;   // SGR horizontal wheel
    else if (button_bits == 67) button = MouseButton::ScrollRight;

    events.emplace_back(MouseEvent{
        .button = button,
        .kind   = kind,
        .x      = Columns{px},
        .y      = Rows{py},
        .mods   = mods,
    });
}

void InputParser::parse_ss3(uint8_t ch, std::vector<Event>& events) {
    std::optional<SpecialKey> sk;
    switch (ch) {
        case 'P': sk = SpecialKey::F1;   break;
        case 'Q': sk = SpecialKey::F2;   break;
        case 'R': sk = SpecialKey::F3;   break;
        case 'S': sk = SpecialKey::F4;   break;
        case 'A': sk = SpecialKey::Up;   break;
        case 'B': sk = SpecialKey::Down;  break;
        case 'C': sk = SpecialKey::Right; break;
        case 'D': sk = SpecialKey::Left;  break;
        case 'H': sk = SpecialKey::Home;  break;
        case 'F': sk = SpecialKey::End;   break;
        default:  break;
    }

    if (sk) {
        events.emplace_back(KeyEvent{
            .key = *sk,
            .mods = {},
            .raw_sequence = std::move(buf_),
        });
    }
}

auto InputParser::parse_params(std::string_view s) -> std::vector<int> {
    std::vector<int> result;
    if (s.empty()) return result;

    int current = 0;
    bool has_digit = false;

    for (char c : s) {
        if (c >= '0' && c <= '9') {
            // Clamp instead of overflowing: a hostile "CSI 99999999999999u"
            // would run current*10 past INT_MAX — signed overflow, UB. No
            // legitimate CSI parameter is anywhere near 1e8; saturate there
            // and keep consuming digits so the parse stays in sync.
            if (current < 100000000)
                current = current * 10 + (c - '0');
            has_digit = true;
        } else if (c == ';') {
            result.push_back(has_digit ? current : 0);
            current = 0;
            has_digit = false;
        }
        // Skip non-digit, non-semicolon characters (e.g., '?' private mode indicator)
    }

    result.push_back(has_digit ? current : 0);
    return result;
}

} // namespace maya
