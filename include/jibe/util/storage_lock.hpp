#pragma once
// jibe::util::storage_lock — "is jibe using the store right now?"
//
// Every running jibe holds a SHARED lock on <user root>/jibe.running
// for its whole life. Something that rewrites the store under everyone
// (`jibe config move`) takes it EXCLUSIVE, which succeeds only when no
// instance is running. The kernel drops the lock when a process dies, so a
// crash never leaves a stale "running" behind, unlike a pid file.

#include <maya/runtime.hpp>

#include <optional>

namespace jibe::util {

// Held for the session. Empty when the filesystem can't lock; that only
// means `config move` can't prove the store is idle, never a failure here.
[[nodiscard]] std::optional<maya::platform::native_file_lock> hold_store_shared();

// Exclusive, without waiting. nullopt when another jibe is running (or
// locking is unsupported, which `config move` treats the same way: refuse).
[[nodiscard]] std::optional<maya::platform::native_file_lock> try_store_exclusive();

}  // namespace jibe::util
