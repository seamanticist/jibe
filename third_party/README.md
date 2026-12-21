# third_party/

Code jibe consumes but does not own. The one submodule is `mudbin/`, the
sandbox for every command the agent runs (target `mudbin`). It is a hard
requirement: a missing checkout is a configure `FATAL_ERROR`, because a sandbox
setting with no engine behind it would be worse than none. maya and jaal live
in-tree at `maya/` and `jaal/`.

Everything else is fetched by CMake with a pinned version: nlohmann/json,
simdjson, doctest (tests only), mimalloc, and the tree-sitter runtime and
grammars (`cmake/JibeTreeSitter.cmake`, pinned by tarball hash).

```sh
git submodule update --init --recursive
```

mudbin runs its own test suite; embedded here `MUDBIN_TESTS` is OFF, so check
a change to it standalone (`cmake -B build` inside `third_party/mudbin/`).
jibe's own end-to-end sandbox check is
`cmake --build build --target sandbox_live_check && ./build/sandbox_live_check`.
