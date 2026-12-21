cmake_minimum_required(VERSION 3.28...3.31)
project(jibe
    VERSION     0.9.80
    DESCRIPTION "A fast terminal coding agent (TUI) in modern C++"
    LANGUAGES   CXX)

# Project CMake modules (test registry, and — as the redesign lands — the
# extracted toolchain/standalone/hardening includes) live under cmake/.
list(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/cmake)

# GNU/Linux only: jaal/meta/target.hpp refuses any other target, so no build
# file branches on the OS (the one_os_cmake test).

# ── Memory-aware Ninja job pools ─────────────────────────────────────────────
# Ninja's default -j is cores+2, but a maya-heavy TU peaks at ~2.2 GB RSS in
# cc1plus. -j12 on a 31 GB / 12-thread Linux box filled RAM and thrashed swap
# (load 32). Size the pools by RAM as well as cores, so a bare
# `cmake --build build` can't OOM the machine:
#   compile = min(cores, RAM / JIBE_COMPILE_MEM_MB)
#   link    = min(compile, RAM / JIBE_LINK_MEM_MB)  (LTO links are huge)
# Pools are set BEFORE any add_subdirectory, so maya/mcp-cpp/etc. obey them
# too. Override with -DJIBE_COMPILE_JOBS=N / -DJIBE_LINK_JOBS=N. An
# explicit `-jN` still caps the total, but no pool ever goes above its size.
if(CMAKE_GENERATOR MATCHES "Ninja")
    cmake_host_system_information(RESULT _jibe_mem_mb QUERY TOTAL_PHYSICAL_MEMORY)
    cmake_host_system_information(RESULT _jibe_cores  QUERY NUMBER_OF_LOGICAL_CORES)
    # Keep max(4 GiB, RAM/8) for the desktop, browser, other builds: on a
    # dev box the compiler never has the whole machine to itself.
    math(EXPR _jibe_reserve_mb "${_jibe_mem_mb} / 8")
    if(_jibe_reserve_mb LESS 4096)
        set(_jibe_reserve_mb 4096)
    endif()
    math(EXPR _jibe_mem_mb "${_jibe_mem_mb} - ${_jibe_reserve_mb}")
    if(_jibe_mem_mb LESS 1024)
        set(_jibe_mem_mb 1024)
    endif()
    set(JIBE_COMPILE_MEM_MB 3072 CACHE STRING "RAM budget per compile job (MiB) for pool sizing")
    if(NOT CMAKE_BUILD_TYPE OR CMAKE_BUILD_TYPE MATCHES "^(Release|RelWithDebInfo|MinSizeRel)$")
        set(_jibe_link_mb 8192)           # ThinLTO backends fan out per link (empty ⇒ Release later)
    else()
        set(_jibe_link_mb 3072)
    endif()
    set(JIBE_LINK_MEM_MB ${_jibe_link_mb} CACHE STRING "RAM budget per link job (MiB) for pool sizing")

    math(EXPR _jibe_cj "${_jibe_mem_mb} / ${JIBE_COMPILE_MEM_MB}")
    if(_jibe_cj GREATER _jibe_cores)
        set(_jibe_cj ${_jibe_cores})
    endif()
    if(_jibe_cj LESS 1)
        set(_jibe_cj 1)
    endif()
    math(EXPR _jibe_lj "${_jibe_mem_mb} / ${JIBE_LINK_MEM_MB}")
    if(_jibe_lj GREATER _jibe_cj)
        set(_jibe_lj ${_jibe_cj})
    endif()
    if(_jibe_lj LESS 1)
        set(_jibe_lj 1)
    endif()

    # 0 = auto, re-derived on every configure so a moved build tree or a
    # RAM upgrade is picked up; any other value is taken as given.
    set(JIBE_COMPILE_JOBS 0 CACHE STRING "Concurrent compile jobs (Ninja pool; 0 = auto from RAM/cores)")
    set(JIBE_LINK_JOBS    0 CACHE STRING "Concurrent link jobs (Ninja pool; 0 = auto from RAM)")
    if(JIBE_COMPILE_JOBS GREATER 0)
        set(_jibe_cj ${JIBE_COMPILE_JOBS})
    endif()
    if(JIBE_LINK_JOBS GREATER 0)
        set(_jibe_lj ${JIBE_LINK_JOBS})
    endif()

    set_property(GLOBAL APPEND PROPERTY JOB_POOLS
        jibe_compile=${_jibe_cj} jibe_link=${_jibe_lj})
    set(CMAKE_JOB_POOL_COMPILE jibe_compile)
    set(CMAKE_JOB_POOL_LINK    jibe_link)
    message(STATUS "jibe: job pools — ${_jibe_cj} compile / ${_jibe_lj} link "
                   "(${_jibe_cores} threads, ${_jibe_mem_mb} MiB RAM budgeted)")
endif()

# No C++ modules anywhere in the tree. With scanning on, every target gets
# ninja dyndep files, and ninja 1.13 can assert on those mid-build
# (RefreshDyndepDependents). Off globally so no target is missed.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# Toolchain: compiler cache, C++ standard + fallback, default build type. See cmake/JibeToolchain.cmake.
include(JibeToolchain)

# Pre-submodule setup: ISA baseline, LTO/IPO gating, mimalloc + maya toggles. See cmake/JibeStandalone.cmake.
include(JibeStandalone)

# Dependency acquisition: submodule auto-pull, FetchContent, add_subdirectory
# for mcp, nghttp2 discovery. See cmake/JibeSubmodules.cmake.
include(JibeSubmodules)
include(JibeTreeSitter)

# Per-domain source group lists (JIBE_*_SOURCES). See cmake/JibeSources.cmake.
include(JibeSources)
include(CheckCXXSourceCompiles)

# ── Shared compile flags ────────────────────────────────────────────────
# All jibe TUs (the main binary, the shared OBJECT libraries below, and
# every test) MUST compile with byte-identical flags. The arch flag
# (-march / /arch) bakes intrinsic selection and ABI into each .o; mixing
# objects built with different flags is undefined. Centralise here so the
# OBJECT libs and the exe can't drift.
function(jibe_apply_compile_flags tgt)
target_compile_options(${tgt} PRIVATE
    -Wall -Wextra -Wpedantic
    -Wno-deprecated-declarations
    # Designated init like `TextElement{.content=…, .style=…}` is the
    # intentional pattern across the view layer — leaving cache fields
    # default-initialized is correct, not a bug. -Wmissing-field-
    # initializers (a -Wextra default) doesn't model that.
    -Wno-missing-field-initializers
)
# Clang 18+ split partial *designated* initializers into their own
# warning that -Wno-missing-field-initializers no longer covers. Same
# intentional pattern, same benign default-init — suppress it too.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(${tgt} PRIVATE
        -Wno-missing-designated-field-initializers)
endif()
# GCC -Wmaybe-uninitialized produces false positives on std::variant moves
# of designated-initialized aggregates (maya's Element{TextElement{...}} pattern).
# The warnings escape -isystem because they fire during late optimization.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(${tgt} PRIVATE -Wno-maybe-uninitialized)
endif()

# NOTE: -ffunction-sections/-fdata-sections + --gc-sections were measured
# here and gave ZERO size win — the whole-program LTO link (default on)
# already performs cross-module dead-code elimination before a section GC
# would ever run, so the section split is pure redundant compile cost.
# Left out deliberately; if LTO is ever disabled, revisit.

endfunction()

# ── Directory-wide sanitizer (instruments EVERYTHING, incl. tests) ─────────
# The target-scoped JIBE_SANITIZE below only instruments the `jibe`
# exe. But the memory-safety bugs a Rust advocate points at (use-after-free,
# buffer overrun, UB) are exercised by the TEST SUITE, which links the shared
# OBJECT libraries — not the exe. To catch them we need the sanitizer on the
# object libs and the test binaries too. JIBE_SANITIZE_ALL does that by
# injecting the flags DIRECTORY-WIDE, here, BEFORE any target is defined, so
# every jibe TU (objlibs + exe + tests) and their links carry it.
#
#   cmake -B build-asan -DJIBE_SANITIZE_ALL=address,undefined \
#         -DJIBE_BUILD_TESTS=ON && cmake --build build-asan --target tests \
#         && ctest --test-dir build-asan
#
# This is jibe's Rust-grade memory-safety GATE: the borrow checker proves
# absence of these bugs at compile time; we prove it by running the whole
# suite under ASan+UBSan. Different mechanism, same guarantee for the paths
# the tests cover.
set(JIBE_SANITIZE_ALL "" CACHE STRING
    "Comma-separated sanitizers applied to ALL jibe TUs incl. tests (e.g. address,undefined). Empty to disable.")
if(JIBE_SANITIZE_ALL)
    message(STATUS "jibe: WHOLE-TREE sanitizer -fsanitize=${JIBE_SANITIZE_ALL} "
                   "(objlibs + exe + tests)")
    add_compile_options(-fsanitize=${JIBE_SANITIZE_ALL}
                        -fno-omit-frame-pointer -g -O1 -fno-lto)
    add_link_options(-fsanitize=${JIBE_SANITIZE_ALL} -fno-lto)
    # GCC's sanitizers instrument the module-level `constexpr std::array`
    # catalogs (spec.hpp kCatalog, etc.), and that instrumentation leaks
    # poisoned pointer arithmetic into the `consteval` evaluation of the
    # static_assert PROOFS that walk them — they then fail to compile with
    # "not a constant expression". This is a GCC limitation, not a proof bug:
    # the SAME proofs compile and pass in every normal (non-sanitizer) build,
    # which is the primary gate. So we define JIBE_SANITIZER_BUILD and let
    # the few catalog-walking proof blocks skip themselves ONLY in the
    # sanitizer build — the sanitizer's job is to check RUNTIME memory safety
    # (UAF / overflow / UB), not to re-run compile-time proofs that already
    # ran green elsewhere.
    add_compile_definitions(JIBE_SANITIZER_BUILD=1)
endif()

# ── Shared OBJECT libraries ─────────────────────────────────────────────
# Compile every shared TU EXACTLY ONCE into an OBJECT library, then reuse
# the objects (via $<TARGET_OBJECTS:...>) in the main binary AND every
# test. Before this, each of the ~20 test targets recompiled the full
# provider+tool+runtime source set into its own object dir — a clean
# `--target tests` rebuilt the entire codebase ~20 times. With OBJECT
# libraries the shared cost is paid once; a test rebuild is just its own
# .cpp + a link.
#
# `jibe_objlib(NAME src...)` defines the lib, wires the include dir +
# the project compile flags, and links the
# header-providing libs as INTERFACE deps so transitive #includes resolve
# during compilation (OBJECT libs don't link, but they DO need the
# headers). maya/json/simdjson/nghttp2/openssl all expose their include
# dirs through their imported targets.
# Precompiled header. IMPLEMENTED + benchmarked, DEFAULT OFF: on the primary
# dev target (8 cores) a shared PCH MEASURED NET-
# NEGATIVE — cold objlib compile 89 s → 96-98 s. The libc++ prefix expands to a
# ~19 MB PCH whose per-TU load cost + the serial anchor-compile + lost
# parallelism exceed the parse savings, and even single-TU incremental rebuild
# showed no win (1.70 s → 1.77 s). Kept as an opt-in: CI runners with fewer
# cores / cold I/O, or a different toolchain, may still benefit — flip on with
# -DJIBE_PCH=ON and re-measure. The REUSE_FROM wiring in jibe_objlib is
# correct either way. See cmake/BEST_PRACTICES.md §2 (Gap D).
option(JIBE_PCH "Share a precompiled STL/maya-core header prefix across the object libraries. Measured net-negative on an 8-core build (see comment); opt-in." OFF)

# Unity (jumbo) build. This tree is INSTANTIATION-bound (std::variant/std::visit
# over maya's wide Element tree — see cmake/BEST_PRACTICES.md §8): the same
# template machinery is re-instantiated in every TU. Unity batches TUs so those
# instantiations are shared within a batch — MEASURED 3.2x cold on the largest
# objlib (runtime_obj 50.5s→15.6s). DEFAULT OFF because it PENALISES incremental
# rebuilds (editing one file rebuilds its whole batch), so it's for COLD/CI/
# fresh-clone builds, never the dev edit-loop (use the `dev` preset for that).
# Batch size 8 balances instantiation sharing against incremental cost.
option(JIBE_UNITY_BUILD "Unity/jumbo build of the object libraries (big COLD-build win on this instantiation-bound tree; hurts incremental — for CI/cold only)." OFF)
set(JIBE_UNITY_BATCH 8 CACHE STRING "TUs per unity batch when JIBE_UNITY_BUILD=ON")

# ── Fast debug builds ───────────────────────────────────────────
#
# The edit-build loop was 36s for a ONE-FILE change. Measured on this tree
# (GCC 16, 12 cores), that splits as:
#
#   compile one TU (meta.cpp)   ~10s   of which ~11s is -g on the biggest TUs
#   link jibe                ~26s   an 827 MB binary through ld.bfd
#
# So the loop is LINK-bound, and the link is huge because full DWARF from
# every objlib lands in it. Two changes, both Debug-only:
#
#   -g1  — line tables + function boundaries, no local-variable DWARF.
#          Measured 23.7s -> 17.9s on the largest TU (-g0 is 12.8s, so ~half
#          the remaining debug cost is the part that gives backtraces, which
#          is the part worth keeping). Backtraces, file:line, and breakpoints
#          all still work; `print localvar` in gdb does not. That is the right
#          trade for a loop whose debugging is overwhelmingly "where did it
#          crash" — and `-DJIBE_FAST_DEBUG=OFF` is there for the other days.
#
# NOTE on fast linkers: they only work here because Debug now has LTO OFF (see
# cmake/JibeStandalone.cmake). While debug objects were GCC SLIM LTO
# bytecode ("__gnu_lto_slim", no real symbol table — only GNU ld reads those,
# via the GCC plugin), lld failed with a wall of bogus "undefined symbol"
# errors for functions that were demonstrably present. That was the symptom;
# the LTO-on-a-debug-build was the disease.
#
# Release is untouched: it keeps full -O3 + LTO + strip.
option(JIBE_FAST_DEBUG
       "Debug builds: lighter debug info (-g1) + a fast linker. Big edit-loop win; costs local-variable inspection in gdb."
       ON)

if(JIBE_FAST_DEBUG AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    # -g1 REPLACES the -g that CMAKE_CXX_FLAGS_DEBUG hardcodes; appending would
    # leave both on the command line and the last one wins non-obviously.
    string(REGEX REPLACE "(^| )-g( |$)" "\\1-g1\\2"
           CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
    string(REGEX REPLACE "(^| )-g( |$)" "\\1-g1\\2"
           CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")

    # Split DWARF: debug info goes to per-object .dwo files instead of into
    # the objects, so the LINKER never reads it.
    #
    # This is the biggest single edit-loop win left on this tree, because the
    # debug loop here is link-bound, not compile-bound. Measured, GCC 16 /
    # 12 cores / mold, one-file change with reconfigure excluded:
    #
    #   -g1                 compile 22ms  link 10.5s   binary 801 MB
    #   -g1 -gsplit-dwarf   compile 22ms  link  ~4s    binary 428 MB
    #
    # The compile is already 22ms thanks to ccache; every remaining second
    # was mold walking 801 MB of DWARF that the executable does not need at
    # link time. Halving the image halves the link.
    #
    # Costs, both small: ~370 .dwo files alongside the objects (they live in
    # the build tree and die with it), and gdb needs the .dwo present to show
    # source lines -- which it is, since nobody ships or moves a debug build.
    # `-DJIBE_FAST_DEBUG=OFF` still gives plain
    # -g with everything inline for anyone who wants a self-contained image.
    #
    # Probed rather than assumed: -gsplit-dwarf is GCC/Clang-only, and a
    # toolchain that takes the flag but cannot emit .dwo would silently
    # produce a debug build with no debug info.
    include(CheckCXXCompilerFlag)
    set(CMAKE_REQUIRED_FLAGS -gsplit-dwarf)
    check_cxx_compiler_flag("" JIBE_HAS_SPLIT_DWARF)
    unset(CMAKE_REQUIRED_FLAGS)
    if(JIBE_HAS_SPLIT_DWARF)
        string(APPEND CMAKE_CXX_FLAGS_DEBUG " -gsplit-dwarf")
        string(APPEND CMAKE_C_FLAGS_DEBUG   " -gsplit-dwarf")
        message(STATUS "jibe: split DWARF on (debug info in .dwo; halves the link).")
    endif()

    # A faster linker, if one is installed. mold beats lld beats ld.bfd, and
    # both are drop-in for ELF. Probed by ACTUALLY LINKING rather than by
    # looking for the binary: a present-but-unusable linker would otherwise
    # fail the whole build, and this block exists to make builds faster, not
    # more fragile.
    include(CheckCXXSourceCompiles)
    foreach(_ld mold lld)
        set(CMAKE_REQUIRED_LINK_OPTIONS -fuse-ld=${_ld})
        check_cxx_source_compiles("int main(){return 0;}" JIBE_HAS_LD_${_ld})
        unset(CMAKE_REQUIRED_LINK_OPTIONS)
        if(JIBE_HAS_LD_${_ld})
            add_link_options(-fuse-ld=${_ld})
            set(_jibe_fast_ld ${_ld})
            break()
        endif()
    endforeach()
    message(STATUS "jibe: fast debug — -g1, no LTO, "
                   "${_jibe_fast_ld} linker")
endif()

function(jibe_objlib name)
    add_library(${name} OBJECT ${ARGN})
    target_include_directories(${name} PRIVATE include)
    # No JIBE_VERSION here: only src/version.cpp sees it (set below), so a
    # version bump recompiles one file instead of every TU.
    # No C++20 module scanning. This tree uses headers, not modules, so the
    # scan finds nothing -- but CMake still passes `-fmodule-mapper=<...>.modmap`
    # to every compile, and ccache classifies that as an UNSUPPORTED COMPILER
    # OPTION and refuses to cache the TU. Measured: 100% uncacheable calls with
    # scanning on, so `ccache` was installed and doing nothing.
    #
    # maya already does this for the same reason (see maya/CMakeLists.txt,
    # which also hit a scan-vs-archive ordering bug). Turning it off here makes
    # the object libraries cacheable and is otherwise a no-op.
    set_target_properties(${name} PROPERTIES CXX_SCAN_FOR_MODULES OFF)
    if(JIBE_UNITY_BUILD)
        set_target_properties(${name} PROPERTIES
            UNITY_BUILD ON
            UNITY_BUILD_BATCH_SIZE ${JIBE_UNITY_BATCH})
    endif()
    # Precompiled header (opt-out via -DJIBE_PCH=OFF). The prefix
    # (cmake/jibe_pch.hpp) is the ~26 ubiquitous, stable STL/maya-core
    # headers included by 30-60% of TUs. Compiled ONCE on the first objlib and
    # REUSE_FROM'd by the rest, so the whole shared object set shares one PCH.
    # Biggest compile-time lever for this header/template-heavy tree.
    if(JIBE_PCH)
        if(NOT DEFINED JIBE_PCH_ANCHOR)
            # First objlib owns the actual PCH compilation; set a global anchor.
            set(JIBE_PCH_ANCHOR ${name} PARENT_SCOPE)
            set(JIBE_PCH_ANCHOR ${name})   # local, for the reuse branch below
            target_precompile_headers(${name} PRIVATE
                ${CMAKE_SOURCE_DIR}/cmake/jibe_pch.hpp)
        else()
            target_precompile_headers(${name} REUSE_FROM ${JIBE_PCH_ANCHOR})
        endif()
    endif()
    # MCP integration is compile-gated. When ON, every objlib sees the macro
    # (registry.cpp branches on it) and the mcp-cpp INTERFACE include dir (so
    # the jibe-facing header chain resolves); only jibe_mcp_obj actually
    # pulls the heavy <mcp/*.hpp> templates in.
    if(JIBE_MCP)
        target_compile_definitions(${name} PRIVATE JIBE_MCP=1)
        if(TARGET mcp::mcp)
            target_link_libraries(${name} PRIVATE mcp::mcp)
        endif()
        # The tool set is served by the mcp-cpp toolset; fs_helpers.cpp (in
        # jibe_tool_obj) now mirrors the workspace root into mcp's util
        # layer, so every objlib needs mcp::tools' include dir resolvable.
        if(TARGET mcp::tools)
            target_link_libraries(${name} PRIVATE mcp::tools)
        endif()
    else()
        target_compile_definitions(${name} PRIVATE JIBE_MCP=0)
    endif()
    jibe_apply_compile_flags(${name})
    # mem.hpp includes <mimalloc.h> when the allocator is enabled. OBJECT libs
    # need the include path and compile definition even though final linking is
    # performed by the executable target.
    if(JIBE_HAS_MIMALLOC)
        target_link_libraries(${name} PRIVATE mimalloc-static)
        target_compile_definitions(${name} PRIVATE JIBE_USE_MIMALLOC=1)
    endif()
    # The mudbin sandbox backend. A required submodule, so it links
    # unconditionally and there is no define to get half-applied -- which is
    # what the old JIBE_HAVE_MUDBIN guard risked: sandbox.hpp's Backend
    # enum and sandbox.cpp's dispatch were both gated on it, so a define that
    # reached some objlibs and not others gave two TUs different ideas about
    # the enum. An ODR violation, and not a compile error.
    target_link_libraries(${name} PRIVATE mudbin)
    # Header-only access to the linked libs (no actual linking for OBJECT).
    target_link_libraries(${name} PRIVATE
        maya::app
        nlohmann_json::nlohmann_json
        simdjson::simdjson
        nghttp2::nghttp2
        OpenSSL::SSL
        OpenSSL::Crypto
        Threads::Threads
    )
endfunction()

jibe_objlib(jibe_io_obj        ${JIBE_IO_SOURCES})
jibe_objlib(jibe_workspace_obj ${JIBE_WORKSPACE_SOURCES})
jibe_objlib(jibe_prefill_obj   ${JIBE_PREFILL_SOURCES})
jibe_objlib(jibe_provider_obj  ${JIBE_PROVIDER_SOURCES})
jibe_objlib(jibe_diff_obj      ${JIBE_DIFF_SOURCES})
jibe_objlib(jibe_tool_obj      ${JIBE_TOOL_SOURCES})
# read's outline parses with the tree-sitter runtime built beside the grammars (cmake/JibeTreeSitter.cmake).
target_include_directories(jibe_tool_obj SYSTEM PRIVATE ${JIBE_TS_INCLUDE_DIR})
jibe_objlib(jibe_runtime_obj   ${JIBE_RUNTIME_NOMAIN_SOURCES})
# MCP glue — only built when JIBE_MCP is on. Confines the heavy mcp-cpp
# template instantiation to these two TUs; everything else just sees the
# light jibe-facing header. Added to the shared object set below so the
# exe (and any full test that calls tools::registry()) links it.
if(JIBE_MCP)
    jibe_objlib(jibe_mcp_obj   ${JIBE_MCP_SOURCES})
    target_link_libraries(jibe_mcp_obj PRIVATE mcp::mcp)
    if(TARGET mcp::tools)
        target_link_libraries(jibe_mcp_obj PRIVATE mcp::tools)
    endif()
endif()

# The shared object set every "full" test (and the exe) consumes — the
# whole runtime minus main.cpp.
set(JIBE_SHARED_OBJECTS
    $<TARGET_OBJECTS:jibe_io_obj>
    $<TARGET_OBJECTS:jibe_workspace_obj>
    $<TARGET_OBJECTS:jibe_prefill_obj>
    $<TARGET_OBJECTS:jibe_provider_obj>
    $<TARGET_OBJECTS:jibe_diff_obj>
    $<TARGET_OBJECTS:jibe_tool_obj>
    $<TARGET_OBJECTS:jibe_runtime_obj>
    $<TARGET_OBJECTS:jibe_ts_grammars>
)
if(JIBE_MCP)
    # registry.cpp (in jibe_tool_obj) references mcp::mcp_tools, so the MCP
    # glue objects must be in the shared set the exe + every full test link.
    list(APPEND JIBE_SHARED_OBJECTS $<TARGET_OBJECTS:jibe_mcp_obj>)
endif()

add_executable(jibe
    src/runtime/main.cpp
    src/runtime/run_cli.cpp
    ${JIBE_SHARED_OBJECTS}
)

target_include_directories(jibe PRIVATE include)
# Same reason as jibe_objlib(): the module scan makes every compile
# uncacheable by ccache. main.cpp is compiled straight into this target, so it
# needs the property too.
set_target_properties(jibe PROPERTIES CXX_SCAN_FOR_MODULES OFF)
# The version lives in one TU (src/version.cpp, in jibe_io_obj); everything
# else reads ::jibe::version(). Bumping project(VERSION) recompiles just it.
set_source_files_properties(src/version.cpp PROPERTIES
    COMPILE_DEFINITIONS JIBE_VERSION="${PROJECT_VERSION}")
if(JIBE_MCP)
    # main.cpp branches on JIBE_MCP (the `mcp-serve` subcommand). The objlibs
    # get this macro via jibe_objlib(); main.cpp is compiled straight into
    # the exe target, so define it here too.
    target_compile_definitions(jibe PRIVATE JIBE_MCP=1)
else()
    target_compile_definitions(jibe PRIVATE JIBE_MCP=0)
endif()
target_link_libraries(jibe PRIVATE
    maya::app
    nlohmann_json::nlohmann_json
    simdjson::simdjson
    nghttp2::nghttp2
    OpenSSL::SSL
    OpenSSL::Crypto
    Threads::Threads
)
if(JIBE_MCP AND TARGET mcp::mcp)
    target_link_libraries(jibe PRIVATE mcp::mcp)
endif()
if(JIBE_MCP AND TARGET mcp::tools)
    target_link_libraries(jibe PRIVATE mcp::tools)
endif()
target_link_libraries(jibe PRIVATE mudbin)
if(JIBE_HAS_MIMALLOC)
    # The static target contains both C allocation and global C++ new/delete
    # overrides when MI_OVERRIDE is enabled.
    target_link_libraries(jibe PRIVATE mimalloc-static)
    target_compile_definitions(jibe PRIVATE JIBE_USE_MIMALLOC=1)
    message(STATUS "jibe: mimalloc allocator override enabled.")
endif()
# ── Shared compile flags applied to jibe ─────────────────────────
# (jibe_apply_compile_flags is defined up top, before the OBJECT libs.)
jibe_apply_compile_flags(jibe)

# Opt-in sanitizer build: `cmake -B build-san -DJIBE_SANITIZE=address,undefined`.
# Separate from CMAKE_BUILD_TYPE so CI / contributors can flip it without
# redefining the whole toolchain.
set(JIBE_SANITIZE "" CACHE STRING
    "Comma-separated sanitizers for jibe (e.g. address,undefined or thread). Empty to disable.")
if(JIBE_SANITIZE)
    message(STATUS "jibe: building with -fsanitize=${JIBE_SANITIZE}")
    target_compile_options(jibe PRIVATE
        -fsanitize=${JIBE_SANITIZE} -fno-omit-frame-pointer -g)
    target_link_options(jibe PRIVATE -fsanitize=${JIBE_SANITIZE})
endif()

# ── Security hardening + release strip ──────────────────────────────
# Free defense-in-depth for the SHIPPING binary (SECURITY_AUDIT.md #5: no
# explicit ASLR/DEP/RELRO). All zero-behaviour-change:
#   -fstack-protector-strong   canary on any frame with a local array/aggregate
#   -D_FORTIFY_SOURCE=2         compile-time + runtime bounds checks on libc
#                              str/mem/printf calls (needs an optimizing build)
#   -fPIE / -pie               position-independent exe → full ASLR of .text
#   -Wl,-z,relro,-z,now        GOT mapped read-only after startup (full RELRO)
#   -Wl,-z,noexecstack         non-executable stack marker
# Skipped under sanitizers (they own the runtime + want frame pointers).
if(NOT JIBE_SANITIZE)
    target_compile_options(jibe PRIVATE -fstack-protector-strong)
    target_compile_options(jibe PRIVATE -fPIE)
    # _FORTIFY_SOURCE requires -O1+; only define it for optimizing configs so
    # a Debug build doesn't emit the "requires optimization" warning per TU.
    #
    # A hardening toolchain spec or distro packager flags (e.g. Arch makepkg's
    # `-D_FORTIFY_SOURCE=3` injected via CFLAGS, or a hardened GCC spec file
    # that predefines it with no -D at all) can already define the macro.
    # Adding our own -D after it trips GCC's "`_FORTIFY_SOURCE' redefined"
    # warning. Detect a predefinition at configure time (a compile probe, not
    # a flag-string scan — spec-file hardening injects no visible flag) and
    # yield: the toolchain's value is the packager's hardening choice.
    # (PR #33, seamanticist.)
    set(_agt_req_quiet_save ${CMAKE_REQUIRED_QUIET})
    set(CMAKE_REQUIRED_QUIET YES)
    check_cxx_source_compiles("
        #ifndef _FORTIFY_SOURCE
        #error _FORTIFY_SOURCE is not predefined by the toolchain
        #endif
        int main() { return 0; }
    " JIBE_FORTIFY_PREDEFINED)
    set(CMAKE_REQUIRED_QUIET ${_agt_req_quiet_save})
    unset(_agt_req_quiet_save)
    if(NOT JIBE_FORTIFY_PREDEFINED)
        target_compile_definitions(jibe PRIVATE
            $<$<NOT:$<CONFIG:Debug>>:_FORTIFY_SOURCE=2>)
    endif()
    target_link_options(jibe PRIVATE
        -pie
        -Wl,-z,relro,-z,now
        -Wl,-z,noexecstack)
endif()

# Strip the release binary. LTO + -O3 already shipped ~14 MB with a full
# symbol table the running app never needs; --strip-all drops the .symtab /
# .debug sections (typically >50%). Never strip Debug/RelWithDebInfo (you want
# the symbols) or sanitizer builds (strip breaks ASan symbolization).
if(NOT JIBE_SANITIZE
        AND (CMAKE_BUILD_TYPE STREQUAL "Release"
          OR CMAKE_BUILD_TYPE STREQUAL "MinSizeRel"))
    target_link_options(jibe PRIVATE -Wl,--strip-all)
endif()

# ─────────────────────────────────────────────────────────────────────
# Tests / benchmarks (opt-in via -DJIBE_BUILD_TESTS=ON, default OFF)
# ─────────────────────────────────────────────────────────────────────
#
# Off by default so plain `cmake -B build` keeps building only the
# shipping binary. Turn on when iterating on perf or running CI.
#
# Each test target links the FULL runtime + tool stack (no main.cpp) so
# the bench is exercising the same code paths the production binary
# would run — not a stripped-down stand-in.
option(JIBE_BUILD_TESTS "Build the test + benchmark binaries." OFF)
if(JIBE_BUILD_TESTS)
    enable_testing()

    # ── The test suite lives in cmake/JibeTests.cmake ────────────────────
    # One jibe_test() declaration per test; the tests / tests_gating /
    # sanitizer_tests aggregates are DERIVED from the registry (no hand-listed
    # parallel lists). See cmake/JibeTestRegistry.cmake + cmake/DESIGN.md.
    include(JibeTests)
endif()
