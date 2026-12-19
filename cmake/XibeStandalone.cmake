# XibeStandalone.cmake — the pre-submodule setup phase: CPU ISA baseline, LTO/IPO gating and mimalloc/maya toggles. ALL
# of this must run BEFORE add_subdirectory(maya/...) — it is included as one
# contiguous block from the root to preserve that ordering exactly.

# mimalloc override — Microsoft's production allocator, fetched by CMake from
# upstream main. xibe churns std::string everywhere (RenderOp, SSE parsing,
# JSON, and the Element view tree), which benefits from mimalloc's sharded
# free lists and eager page purging. The static library overrides malloc/free
# and global C++ new/delete.
# Default ON; turn OFF to build against the plain system allocator.
option(XIBE_USE_MIMALLOC   "Route malloc/free and operator new/delete through CMake-fetched mimalloc" ON)

# CPU ISA baseline. Default avx2 (Haswell+/Zen1+, ~2013), which covers ~every
# desktop/laptop in use. Drop to "avx" for Sandy/Ivy Bridge (2011–2012) or
# older VM hosts, "sse2" for truly ancient, "native" to let the compiler pick
# based on the build machine.
set(XIBE_ARCH "avx2" CACHE STRING
    "CPU baseline: native, avx2 (default), avx, or sse2.")
set_property(CACHE XIBE_ARCH PROPERTY STRINGS native avx2 avx sse2)


# Link-time optimization — enabled by default in Release/RelWithDebInfo, off
# in Debug (would drag build times without shipping value). Supported by
# GCC and Clang. Set before the maya/mcp-cpp subdirectories so the whole tree
# LTO-links as one unit.
include(CheckIPOSupported)
check_ipo_supported(RESULT XIBE_HAS_IPO OUTPUT XIBE_IPO_ERR)

set(XIBE_IPO_OK ${XIBE_HAS_IPO})
# Whole-tree sanitizer builds (-DXIBE_SANITIZE_ALL=...) must also disable
# LTO here, BEFORE add_subdirectory(maya) below compiles maya's objects.
# XIBE_SANITIZE_ALL is read early on purpose: a `-D` on the cmake command
# line (which is how CI and every documented sanitizer invocation set it) is
# visible from the very start of script evaluation, long before its own
# `set(... CACHE STRING ...)` declaration later in this file runs — so this
# check is not a forward reference, it sees the real value. Without this
# guard, maya compiled here with IPO=TRUE produces GCC slim-LTO bytecode
# objects in libmaya.a; the sanitizer flags added later apply `-fno-lto` at
# LINK time only (with no matching `-flto`), so the linker can't consume
# those bytecode objects: "plugin needed to handle lto object". LTO buys
# sanitizer builds nothing anyway (they're a correctness gate, not a
# release artifact), so turning it off here is strictly a win.
if(XIBE_SANITIZE_ALL)
    set(XIBE_IPO_OK FALSE)
    message(STATUS "xibe: LTO disabled for sanitizer build "
                   "(XIBE_SANITIZE_ALL=${XIBE_SANITIZE_ALL} — avoids an "
                   "LTO-bytecode/-fno-lto link mismatch in libmaya.a)")
endif()
if(DEFINED CMAKE_INTERPROCEDURAL_OPTIMIZATION)
    # A packager/user set it explicitly on the command line (e.g. the AUR
    # xibe-git PKGBUILD passes OFF because GCC 16's LTO streamer ICEs on
    # C++26 decltype in main.cpp: "tree code 'decltype_type' is not supported
    # in LTO streams"). Their word is final — don't re-derive it.
    message(STATUS "xibe: CMAKE_INTERPROCEDURAL_OPTIMIZATION="
                   "${CMAKE_INTERPROCEDURAL_OPTIMIZATION} (user-set, respected)")
elseif(XIBE_IPO_OK AND (CMAKE_BUILD_TYPE STREQUAL "Release"
                     OR CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo"
                     OR CMAKE_BUILD_TYPE STREQUAL "MinSizeRel"))
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION TRUE)
else()
    # Set a DEFINED false value, not just "leave it unset". maya/CMakeLists.txt
    # has its own `if(NOT DEFINED CMAKE_INTERPROCEDURAL_OPTIMIZATION) set(...
    # ON)` fallback (so a bare `add_subdirectory(maya)` from an external
    # project still gets LTO) — if we only skip the TRUE branch above without
    # ever defining the variable, that fallback fires inside
    # add_subdirectory(maya) below and silently re-enables LTO out from under
    # a build we deliberately turned it off for (sanitizer link mismatch),
    # producing GCC slim-LTO
    # bytecode objects in libmaya.a that the later `-fno-lto`-only link flags
    # can't consume ("plugin needed to handle lto object"). Defining it FALSE
    # here is the actual override maya's guard is designed to respect.
    #
    # This `else` used to be `elseif(NOT XIBE_IPO_OK)`, which left DEBUG in
    # exactly the hole the paragraph above describes: IPO_OK is true and the
    # build type is not a release one, so neither branch ran, the variable
    # stayed undefined, and maya's fallback turned LTO ON for the debug build.
    # A whole-program LTO link in the edit-build loop is the single most
    # expensive thing it could have been doing — and it also made every debug
    # object slim-LTO bytecode, which is why no fast linker could be used.
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION FALSE)
endif()

# ── PIE relocation fix (issue #20 + the mold/objlib R_X86_64_32 failure) ──
# On modern Linux distros (Fedora, Arch, …) the compiler DRIVER defaults to
# building a PIE executable. xibe compiles its shared TUs once into OBJECT
# libraries and links those objects into the PIE exe AND every test. If those
# objects are not position-independent, linking the PIE fails with:
#     relocation R_X86_64_32 against `<sym>' can not be used when making a PIE
#     object; recompile with -fPIC
# This bites in several independent ways, so gating it narrowly (as we did for
# just GNU+LTO) left real toolchains broken:
#   • GCC LTO leaks a 32-bit abs reloc against a hidden static-local guard that
#     ld.bfd can't place in a PIE (the original issue #20).
#   • NON-LTO GCC/Clang + `mold` (which is STRICTER than ld.bfd about abs
#     relocs) rejects the objlib objects outright — the failure reported by a
#     Fedora 44 / GCC 16 / clang 22 contributor building the default dynamic
#     tree with mold.
#   • -fPIE alone is NOT enough: GCC/Clang emit a direct 32-bit reloc for
#     symbols they assume live in the main exe, which breaks the moment an
#     object is reused in a different link (test exes) or the linker is picky.
# Compiling the WHOLE program -fPIC (not just -fPIE) forces PIC-safe
# (GOT/PC-relative) relocations for every symbol, which every linker
# (ld.bfd / gold / lld / mold) accepts in a PIE. It's the portable fix: no
# dependency on which linker is installed, works identically on GCC and Clang,
# and costs a TUI nothing measurable. So apply it to the ENTIRE Linux dynamic
# (PIE) path — every compiler, LTO or not.
#
# Belt-and-suspenders: also set the CMake property so targets defined without
# xibe's helpers (imported/fetched deps that we link) inherit PIC.
add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fPIC>)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

include(FetchContent)

set(MAYA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(MAYA_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
