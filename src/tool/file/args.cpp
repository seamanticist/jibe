// SPDX-License-Identifier: MIT
// read / edit / write arguments: see the header.

#include "jibe/tool/file/args.hpp"

#include <nlohmann/json.hpp>

#include <charconv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>

namespace jibe::tools::file {
namespace {

using json = nlohmann::json;

Failure invalid(std::string text) { return Failure{Failure::Kind::InvalidArgs, std::move(text)}; }
// A required argument that did not arrive: the stream guard reports these as a cut-off call.
Failure absent(std::string_view field, std::string text) {
    return Failure{Failure::Kind::InvalidArgs, std::move(text), field};
}

// The first of `keys` present (and not null); a non-canonical key is recorded as a repair.
const json* pick(const json& obj, std::span<const std::string_view> keys, std::vector<std::string>& repairs) {
    for (auto k : keys)
        if (auto it = obj.find(std::string{k}); it != obj.end() && !it->is_null()) {
            if (k != keys.front()) repairs.push_back(std::string{keys.front()} + ":" + std::string{k});
            return &*it;
        }
    return nullptr;
}

// `v` when it already has the wanted shape, else `v` parsed from a JSON string of that shape.
std::optional<json> shaped(const json& v, json::value_t want, std::string_view label,
                           std::vector<std::string>& repairs) {
    if (v.type() == want) return std::optional<json>{std::in_place, v};
    if (!v.is_string()) return std::nullopt;
    json parsed = json::parse(v.get_ref<const std::string&>(), nullptr, false);
    if (parsed.is_discarded() || parsed.type() != want) return std::nullopt;
    repairs.push_back(std::string{label} + ":stringified");
    return parsed;
}

std::expected<json, Failure> object_of(const json& args, std::vector<std::string>& repairs) {
    if (auto o = shaped(args, json::value_t::object, "args", repairs)) return *std::move(o);
    return std::unexpected(invalid("arguments must be a JSON object"));
}

std::expected<std::string, Failure> path_of(const json& args, std::vector<std::string>& repairs) {
    const json* p = pick(args, kPathKeys, repairs);
    if (!p || !p->is_string() || p->get_ref<const std::string&>().empty())
        return std::unexpected(absent("path", "`path` is required: the file's path, absolute or relative to the "
                                              "workspace"));
    return p->get<std::string>();
}

// A finite number from a number or a numeric string.
std::optional<double> numeric(const json& v) {
    double d = 0;
    if (v.is_number()) d = v.get<double>();
    else if (v.is_string()) {
        const auto& s = v.get_ref<const std::string&>();
        const auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), d);
        if (ec != std::errc{} || p != s.data() + s.size()) return std::nullopt;
    } else return std::nullopt;
    if (!std::isfinite(d)) return std::nullopt;
    return d;
}

// A whole number from a number or a numeric string; below 1 is 0 (no bound).
std::optional<std::size_t> whole_number(const json& v) {
    const auto d = numeric(v);
    if (!d || *d != std::floor(*d)) return std::nullopt;
    if (*d < 1) return std::size_t{0};
    if (*d > 1e12) return std::size_t{1'000'000'000'000};
    return static_cast<std::size_t>(*d);
}

std::optional<bool> flag(const json& v) {
    if (v.is_boolean()) return v.get<bool>();
    if (v.is_number_integer() || v.is_number_unsigned()) {
        const auto n = v.get<std::int64_t>();
        if (n == 0 || n == 1) return n == 1;
    }
    if (v.is_string()) {
        const auto& s = v.get_ref<const std::string&>();
        if (s == "true" || s == "1") return true;
        if (s == "false" || s == "0") return false;
    }
    return std::nullopt;
}

bool has_any(const json& obj, std::span<const std::string_view> keys) {
    for (auto k : keys)
        if (obj.contains(std::string{k})) return true;
    return false;
}

}  // namespace

std::expected<Repaired<ReadArgs>, Failure> parse_read(const json& raw) {
    Repaired<ReadArgs> out;
    auto args = object_of(raw, out.repairs);
    if (!args) return std::unexpected(args.error());
    auto path = path_of(*args, out.repairs);
    if (!path) return std::unexpected(path.error());
    out.args.path = *std::move(path);

    auto number = [&](const char* key) -> std::expected<std::optional<std::size_t>, Failure> {
        auto it = args->find(key);
        if (it == args->end() || it->is_null()) return std::nullopt;
        if (auto n = whole_number(*it)) return n;
        return std::unexpected(invalid(std::string{"`"} + key + "` must be a line number"));
    };
    auto start = number("start_line");
    if (!start) return std::unexpected(start.error());
    if (!*start) {
        auto offset = number("offset");
        if (!offset) return std::unexpected(offset.error());
        if (*offset) out.repairs.push_back("start_line:offset");
        start = *offset;
    }
    auto end = number("end_line");
    if (!end) return std::unexpected(end.error());
    if (!*end) {
        auto limit = number("limit");
        if (!limit) return std::unexpected(limit.error());
        if (*limit && **limit > 0) {
            out.repairs.push_back("end_line:limit");
            end = std::max<std::size_t>(start->value_or(0), 1) + **limit - 1;
        }
    }
    out.args.start_line = start->value_or(0);
    out.args.end_line = end->value_or(0);
    // A negative start counts from the end: the last that many lines.
    for (const char* key : {"start_line", "offset"})
        if (auto it = args->find(key); it != args->end() && !it->is_null()) {
            if (auto d = numeric(*it); d && *d < 0 && *d == std::floor(*d)) {
                out.args.tail = static_cast<std::size_t>(std::min(-*d, 1e12));
                out.args.end_line = 0;
                out.repairs.push_back(std::string{key} + ":tail");
            }
            break;
        }
    if (auto s = args->find("symbol"); s != args->end() && s->is_string())
        out.args.symbol = s->get<std::string>();
    return out;
}

std::expected<Repaired<EditArgs>, Failure> parse_edit(const json& raw) {
    Repaired<EditArgs> out;
    auto args = object_of(raw, out.repairs);
    if (!args) return std::unexpected(args.error());
    auto path = path_of(*args, out.repairs);
    if (!path) return std::unexpected(path.error());
    out.args.path = *std::move(path);

    json items = json::array();
    const auto edits_at = args->find("edits");
    const bool listed = edits_at != args->end() && !edits_at->is_null();
    if (listed) {
        const json& v = *edits_at;
        if (auto list = shaped(v, json::value_t::array, "edits", out.repairs)) items = *std::move(list);
        else if (auto one = shaped(v, json::value_t::object, "edits", out.repairs)) {
            items = json::array({*std::move(one)});
            out.repairs.push_back("edits:object");
        } else
            return std::unexpected(invalid("`edits` must be a list of {old_text, new_text} items"));
    }
    // One item sent flat, also beside an empty `edits` some models add.
    const bool flat = items.empty() && (has_any(*args, kOldKeys) || has_any(*args, kNewKeys));
    if (flat) {
        items = json::array({*args});
        out.repairs.push_back("edits:flat");
    } else if (!listed)
        return std::unexpected(absent("edits", "`edits` is required: a list of {old_text, new_text} items"));
    else if (items.empty())
        return std::unexpected(absent("edits", "`edits` is empty: pass at least one {old_text, new_text} item."));

    for (std::size_t i = 0; i < items.size(); ++i) {
        const std::string at = "edits[" + std::to_string(i) + "]";
        const std::string lead = flat ? "" : at + ": ";
        auto item = shaped(items[i], json::value_t::object, at, out.repairs);
        if (!item) return std::unexpected(invalid(at + " must be an object with old_text and new_text"));
        Edit e;
        const json* o = pick(*item, kOldKeys, out.repairs);
        const json* n = pick(*item, kNewKeys, out.repairs);
        // Only a flat call's field counts as absent: an item without one is a model's mistake, not a cut stream.
        if (!o) {
            Failure f = invalid((flat ? "`old_text` is required. " : at + " has no old_text. ") + std::string{kInsertHint});
            if (flat) f.missing = "old_text";
            return std::unexpected(std::move(f));
        }
        if (!n) {
            Failure f = invalid((flat ? "`new_text` is required" : at + " has no new_text") + std::string{"; \"\" deletes old_text."});
            if (flat) f.missing = "new_text";
            return std::unexpected(std::move(f));
        }
        if (!o->is_string() || !n->is_string())
            return std::unexpected(invalid(lead + "old_text and new_text must be strings"));
        e.old_text = o->get<std::string>();
        e.new_text = n->get<std::string>();
        if (const json* r = pick(*item, kReplaceAllKeys, out.repairs)) {
            auto b = flag(*r);
            if (!b) return std::unexpected(invalid(lead + "replace_all must be true or false"));
            e.replace_all = *b;
        }
        if (auto r = item->find("regex"); r != item->end() && !r->is_null() && flag(*r).value_or(true))
            return std::unexpected(invalid(lead + "regex is not supported: old_text is matched literally, "
                                                  "character for character"));
        if (auto x = item->find("expected_replacements"); x != item->end() && !x->is_null()) {
            auto count = whole_number(*x);
            if (!count || *count == 0)
                return std::unexpected(invalid(lead + "expected_replacements must be a whole number, 1 or more"));
            e.expected = *count;
            out.repairs.push_back(at + ":expected_replacements");
        }
        out.args.edits.push_back(std::move(e));
    }
    return out;
}

std::expected<Repaired<WriteArgs>, Failure> parse_write(const json& raw) {
    Repaired<WriteArgs> out;
    auto args = object_of(raw, out.repairs);
    if (!args) return std::unexpected(args.error());
    auto path = path_of(*args, out.repairs);
    if (!path) return std::unexpected(path.error());
    out.args.path = *std::move(path);
    const json* c = pick(*args, kContentKeys, out.repairs);
    if (!c) return std::unexpected(absent("content", "`content` is required: the whole new file (an empty string for an "
                                                     "empty file)"));
    if (!c->is_string()) return std::unexpected(invalid("`content` must be a string"));
    out.args.content = c->get<std::string>();
    return out;
}

}  // namespace jibe::tools::file
