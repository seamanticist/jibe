// jibe::auth::keys — impl of the sealed provider-key vault. See
// keys.hpp for the security rationale.
//
// Persistence mirrors auth.cpp's credentials store exactly: seal the JSON
// payload with crypt::seal (machine-bound AES-256-GCM), then write the file
// atomically at 0600; a legacy plaintext body is never
// written back — the caller migrates it out of settings.json instead.

#include "jibe/auth/keys.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

#include <nlohmann/json.hpp>

#include "jibe/auth/auth.hpp"        // config_dir()
#include "jibe/auth/cred_crypt.hpp"  // crypt::seal / unseal / looks_sealed
#include "jibe/io/shared_file.hpp"
#include "jibe/util/dbglog.hpp"

namespace jibe::auth::keys {

namespace {

using json = nlohmann::json;
namespace fs = std::filesystem;
namespace crypt = jibe::auth::crypt;

fs::path vault_path() {
    return jibe::auth::config_dir() / "provider-keys.json";
}

// Atomic + 0600 write of the sealed envelope. Its only writer is
// save_settings_locked, inside the settings file's section, so concurrent
// processes already take turns here.
bool write_private(const fs::path& p, const std::string& body) {
    if (persistence::detail::write_in_section(p.string(), body,
            {.durability = persistence::Durability::Durable, .mode = 0600}))
        return true;
    util::dbglog("keys.save", "could not write " + p.string());
    return false;
}

// The vault body is a plain JSON object: { "provider-id": "key", … }.
// Reject non-string members rather than trusting them — the map is the
// wire contract with Settings.provider_keys.
std::optional<KeyMap> parse(const std::string& body) {
    try {
        json j = json::parse(body);
        if (!j.is_object()) return std::nullopt;
        KeyMap out;
        for (auto& [k, v] : j.items())
            if (v.is_string()) out[k] = v.get<std::string>();
        return out;
    } catch (const std::exception& e) {
        util::dbglog("keys.load.parse", e.what());
    } catch (...) {
        util::dbglog("keys.load.parse", "non-std exception");
    }
    return std::nullopt;
}

} // namespace

std::string path() { return vault_path().string(); }

KeyMap load() {
    // The sealed FILE is the only store.
    if (auto file = persistence::peek_file(vault_path()); file && !file->empty()) {
        if (auto body = crypt::looks_sealed(*file) ? crypt::unseal(*file) : std::nullopt)
            if (auto parsed = parse(*body)) return std::move(*parsed);
        util::dbglog("keys.load", "unauthenticated vault file");
    }
    return {};
}

bool save(const KeyMap& keys) {
    // An empty map is AUTHORITATIVE (a sign-out must leave no recoverable
    // key at rest), so it wipes the vault rather than writing an empty
    // envelope — no ghost file.
    if (keys.empty()) {
        clear();
        return true;
    }
    json j = json::object();
    for (const auto& [k, v] : keys) j[k] = v;
    // Refuse to persist what we can't encrypt — same contract as
    // auth::save_credentials. The in-memory Settings still work for the
    // session; the caller surfaces the write failure.
    auto sealed = crypt::seal(j.dump(2));
    if (!sealed) {
        util::dbglog("keys.save", "seal failed; vault left unchanged");
        return false;
    }
    return write_private(vault_path(), *sealed);
}

std::optional<KeyMap> save_merged(const KeyMap& baseline, const KeyMap& keys) {
    KeyMap merged = load();
    for (const auto& [k, v] : keys) {
        const auto b = baseline.find(k);
        if (b == baseline.end() || b->second != v) merged[k] = v;      // ours: added or changed
    }
    for (const auto& [k, v] : baseline)
        if (!keys.contains(k)) merged.erase(k);                         // ours: removed
    if (!save(merged)) return std::nullopt;
    return merged;
}

void clear() {
    std::error_code ec;
    fs::remove(vault_path(), ec);
}

} // namespace jibe::auth::keys
