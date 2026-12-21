---
title: Building from Source
description: Compile, test and develop jibe with CMake.
nav_section: Advanced
nav_order: 60
slug: building
---

jibe is only distributed as source. Build it with the `release` preset:

```bash
git clone --recursive https://github.com/seamanticist/jibe.git && cd jibe
cmake --preset release
cmake --build build --target jibe
./build/jibe
```

Configure fetches missing submodules itself, so `--recursive` is optional. Pass `--target jibe`: without it the build also makes every example, benchmark and submodule tool.

:::tip Use the presets, not a hand-rolled `-B build`
`cmake -B build` ignores `CMakePresets.json` and gives you Makefiles in the directory the presets use for Ninja. CMake then refuses to mix them until you delete it.
:::

## Requirements

- Linux on x86_64 or aarch64. The sandbox needs Linux 7.4 or later (Landlock ABI 12).
- GCC 16 (C++26: jaal uses structured binding packs).
- CMake 3.28+, Ninja, pkg-config.
- OpenSSL, nghttp2 and zlib development headers. On Debian or Ubuntu: `libssl-dev libnghttp2-dev zlib1g-dev`.
- ccache is used automatically when installed; `-DJIBE_COMPILER_CACHE=OFF` turns it off.

## Presets

| Preset | What it builds |
|---|---|
| `release` | `-O3` + thin LTO + strip, with mimalloc and the tests. |
| `sanitizer` | Debug with ASan + UBSan over jibe's own-logic set (`cmake --build --preset sanitizer`, then `ctest --preset sanitizer`). |

Both build into `build/`. To keep two at once, override the directory: `cmake --preset sanitizer -B build-asan`.

For a quicker edit-build loop, configure a Debug tree by hand: `cmake -B build-debug -G Ninja -DCMAKE_BUILD_TYPE=Debug -DJIBE_BUILD_TESTS=ON`. A Debug rebuild skips LTO, which is nearly all of a Release incremental link. It carries line tables only (`-g1`); add `-DJIBE_FAST_DEBUG=OFF` for full DWARF when you need `print localvar` in gdb.

## Tests

```bash
cmake --build build --target tests
ctest --test-dir build -j 8
```

Most cases live in one binary, so one area runs on its own with a doctest pattern on test-case names:

```bash
./build/jibe_tests -tc="*framing*"
```

A pattern that matches nothing reports `0 passed` and still exits 0, so check the case count. `ctest -L static` runs the source lints alone, without building anything.

Some tests need what only a real host gives: Landlock ABI 12, a pty, process groups, loopback. Inside a container or another sandbox they fail for that reason alone.

:::warn A green run proves nothing if nothing ran
Check the assertion count, not just the status line. doctest reports `8 passed` for eight cases that asserted zero times; `assertions: 0` is the tell.
:::

## Parallelism

Configure sizes two Ninja pools from your RAM as well as your cores, so a full build doesn't swap:

| Pool | Size | Override |
|---|---|---|
| `jibe_compile` | `min(cores, usable RAM / 3 GiB)` | `-DJIBE_COMPILE_JOBS=N` |
| `jibe_link` | `min(compile, usable RAM / 3 GiB)`; 8 GiB per link for Release (LTO) | `-DJIBE_LINK_JOBS=N` |

"Usable RAM" is total RAM minus max(4 GiB, RAM/8). Configure prints the result, e.g. `jibe: job pools — 12 compile / 9 link`. A maya-heavy translation unit peaks around 2.2 GB in `cc1plus`. `0` (the default) means auto, recomputed on every configure.

Don't run two builds of the same tree at once: two ninjas tear `.ninja_log`, and the symptom is `ninja: warning: premature end of file; recovering` followed by the same objects recompiling every time. Fix it with `ninja -C build -t recompact`.

## Options

| Option | Default | Effect |
|---|---|---|
| `JIBE_USE_MIMALLOC` | ON | Route allocation through mimalloc, a measurable keystroke-latency win on the render and parse paths. |
| `JIBE_BUILD_TESTS` | OFF (ON in the presets) | Build the test and benchmark binaries. |
| `JIBE_COMPILER_CACHE` | ON | Use ccache or sccache when found. |
| `JIBE_AUTO_INIT_SUBMODULES` | ON | Run `git submodule update --init` at configure when one is missing. |
| `MAYA_NATIVE_TUNING` | ON | `-march=native`. Turn it off for a binary that runs on another machine. |
