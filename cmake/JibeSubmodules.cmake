# JibeSubmodules.cmake — dependency acquisition phase:
# FetchContent for maya/json/simdjson/doctest/mimalloc, the
# mcp add_subdirectory() calls with their per-submodule toggles, and
# the nghttp2 imported-target discovery. Included as one contiguous block so
# ordering (toggles BEFORE add_subdirectory; deps BEFORE the targets that link
# them) is preserved exactly. include() keeps CMAKE_CURRENT_SOURCE_DIR at the
# top level, so add_subdirectory() paths resolve from the repository root.
#
# Every remaining submodule lives under third_party/ (mcp-cpp,
# jsonrpc-cpp, mudbin); maya and jaal are in-tree at maya/ and jaal/. The
# helper below takes the BARE name (it keys target names and the per-submodule
# overrides off it) and resolves the checkout under JIBE_THIRD_PARTY_DIR.
set(JIBE_THIRD_PARTY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party")

# ── Submodule auto-init ─────────────────────────────────────────────────────
# A plain `git clone` (no --recursive) leaves every third_party/ dir empty and
# configure used to die on the first add_subdirectory(). In a git checkout we
# now fetch the PINNED commits ourselves: `submodule update --init` only fills
# submodules that aren't checked out yet and never moves one that is, so local
# submodule work is untouched. Release tarballs (no .git) skip this. Opt out
# with -DJIBE_AUTO_INIT_SUBMODULES=OFF (offline / hermetic builds).
option(JIBE_AUTO_INIT_SUBMODULES
       "Fetch missing git submodules (pinned commits) at configure time" ON)
if(JIBE_AUTO_INIT_SUBMODULES AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git"
   AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.gitmodules")
    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/.gitmodules" _jibe_sm_lines
         REGEX "^[ \t]*path[ \t]*=")
    set(_jibe_sm_missing "")
    foreach(_l IN LISTS _jibe_sm_lines)
        string(REGEX REPLACE "^[ \t]*path[ \t]*=[ \t]*" "" _p "${_l}")
        string(STRIP "${_p}" _p)
        if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_p}/CMakeLists.txt")
            list(APPEND _jibe_sm_missing "${_p}")
        endif()
    endforeach()
    if(_jibe_sm_missing)
        find_package(Git QUIET)
        if(GIT_FOUND)
            list(JOIN _jibe_sm_missing ", " _jibe_sm_pretty)
            message(STATUS "jibe: fetching missing submodules: ${_jibe_sm_pretty}")
            execute_process(
                COMMAND "${GIT_EXECUTABLE}" submodule update --init --recursive
                        --jobs 8 -- ${_jibe_sm_missing}
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                RESULT_VARIABLE _jibe_sm_rc)
            if(NOT _jibe_sm_rc EQUAL 0)
                message(WARNING
                    "jibe: `git submodule update --init --recursive` failed "
                    "(exit ${_jibe_sm_rc}). Offline? Run it by hand once you "
                    "have network, then re-run cmake.")
            endif()
        endif()
    endif()
endif()

# maya and jaal live in-tree (maya/, jaal/); maya finds jaal at ../jaal.
add_subdirectory(maya)

set(JSON_BuildTests OFF CACHE INTERNAL "")
# FIND_PACKAGE_ARGS makes MakeAvailable try find_package() FIRST and only
# clone when the system has nothing. That matters for DISTRO PACKAGING:
# Termux, Alpine, Debian et al build in a sandbox where a configure-time
# `git clone` is either blocked outright or grounds for rejecting the
# recipe. With this, having the dev package installed satisfies the
# dependency and nothing is fetched.
# Developers with neither installed get the pinned clone exactly as before.
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG        v3.11.3
    GIT_SHALLOW    TRUE
    FIND_PACKAGE_ARGS NAMES nlohmann_json
)

# simdjson — used on the SSE hot path (content_block_delta) where we parse
# hundreds of small JSON docs per second during streaming. nlohmann is fine
# for config + cold events; simdjson's ondemand API is 3–5× faster for the
# "open doc, read two fields, throw away" pattern that dominates here.
set(SIMDJSON_DEVELOPER_MODE   OFF CACHE INTERNAL "")
# FIND_PACKAGE_ARGS lets a distro package satisfy this without a clone. The
# version is deliberately UNPINNED for the find_package path. Asking for
# "3.10" makes CMake reject a system simdjson 4.x as incompatible (same-major
# rule) and clone anyway — which defeats the point on any distro shipping 4.x. jibe uses only the stable dom/ondemand surface
# (parser, document, element, object, array, padded_string), unchanged across
# 3 and 4, so whatever the distro ships is fine. GIT_TAG still pins the
# version for anyone WITHOUT a system copy.
FetchContent_Declare(
    simdjson
    GIT_REPOSITORY https://github.com/simdjson/simdjson.git
    GIT_TAG        v3.10.1
    GIT_SHALLOW    TRUE
    FIND_PACKAGE_ARGS NAMES simdjson
)

FetchContent_MakeAvailable(nlohmann_json simdjson)

# doctest — unit-test framework backing the single-binary test model. Chosen
# for the lowest compile overhead of the mainstream C++ frameworks, and its
# assertion macro is already named CHECK (matching every repo's hand-rolled
# harness), so migration is mechanical. Every test TU becomes a TEST_CASE
# auto-registered into ONE `jibe_tests` executable that links the shared
# object set once — instead of ~70 executables each re-linking it (that link
# fan-out was the dominant CI cost). Fetched only when tests are built.
if(JIBE_BUILD_TESTS)
    FetchContent_Declare(
        doctest
        GIT_REPOSITORY https://github.com/doctest/doctest.git
        GIT_TAG        v2.4.11
        GIT_SHALLOW    TRUE
    )
    set(DOCTEST_WITH_TESTS OFF CACHE INTERNAL "")
    set(DOCTEST_NO_INSTALL ON CACHE INTERNAL "")
    # doctest 2.4.11 declares cmake_minimum_required(VERSION 3.0), which CMake
    # 4.x rejects. Allow the old floor just for this dependency.
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE INTERNAL "")
    FetchContent_MakeAvailable(doctest)
    unset(CMAKE_POLICY_VERSION_MINIMUM CACHE)
endif()

# Mark third-party headers SYSTEM so their warnings don't pollute our build.
# nlohmann_json v3.11.3's binary_writer.hpp uses std::is_trivial which GCC 15
# deprecates under C++26 — the upstream fix is on master but unreleased, and we
# don't want every TU that includes <nlohmann/json.hpp> to re-emit the warning.
if(TARGET nlohmann_json)
    get_target_property(_nj_iface nlohmann_json INTERFACE_INCLUDE_DIRECTORIES)
    if(_nj_iface)
        set_target_properties(nlohmann_json PROPERTIES
            INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${_nj_iface}")
    endif()
endif()
if(TARGET simdjson)
    get_target_property(_sj_iface simdjson INTERFACE_INCLUDE_DIRECTORIES)
    if(_sj_iface)
        set_target_properties(simdjson PROPERTIES
            INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${_sj_iface}")
    endif()
endif()

# jsonrpc-cpp — JSON-RPC 2.0 as a passive, header-only library (submodule):
# the engine and codec algebra mcp-cpp uses. Added first so it finds
# jsonrpc::jsonrpc already defined. No runtime of any kind; see
# docs/PROTOCOL_LIBRARIES.md.
set(JSONRPC_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/jsonrpc-cpp)

# mcp-cpp — the Model Context Protocol library (submodule), and now the SOLE
# source of jibe's local tool implementations. jibe's entire tool set
# (read/write/edit/list_dir, bash, grep/glob/find_definition, diagnostics,
# git_*, web_*, plus the host-coupled remember/forget/wipe/todo/skill/
# search_docs/task SHELLS) is served by mcp-cpp's batteries-included toolset
# and re-wrapped through src/tool/mcp_tools_bridge.cpp. It is therefore a HARD
# build requirement — there is no native tool path to fall back to.
option(JIBE_MCP "Build MCP integration (REQUIRED — jibe's tools live in mcp-cpp)" ON)
if(NOT JIBE_MCP)
    message(FATAL_ERROR
        "jibe: JIBE_MCP=OFF is no longer supported — the tool set is "
        "served exclusively by the mcp-cpp toolset. Configure with "
        "-DJIBE_MCP=ON (the default).")
endif()
if(NOT EXISTS "${JIBE_THIRD_PARTY_DIR}/mcp-cpp/CMakeLists.txt")
    message(FATAL_ERROR
        "jibe: the mcp-cpp submodule is missing but it now provides the "
        "entire tool set. Run `git submodule update --init --recursive`.")
endif()
# mcp-cpp's EXAMPLE server rides along (mcp_bridge_test's real spawn+handshake
# e2e needs it), but its TEST binaries do NOT: each repo runs its own tests.
# mcp-cpp's own CI gates its fs/search/web/toolset/codec/protocol suite. jibe
# only needs the mcp LIBRARY here, not mcp_tests in jibe's ctest run.
set(MCP_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(MCP_BUILD_EXAMPLES ON  CACHE BOOL "" FORCE)
set(MCP_BUILD_CLIENT_EXAMPLE OFF CACHE BOOL "" FORCE)   # only the servers are used
add_subdirectory(third_party/mcp-cpp)
if(TARGET mcp)
    set_target_properties(mcp PROPERTIES SYSTEM TRUE)
endif()

if(NOT TARGET maya::maya)
    add_library(maya::maya ALIAS maya)
endif()

# ── mudbin — the in-process sandbox engine ────────────────────
#
# A REQUIRED submodule: always present, always compiled, no feature toggle.
# An optional sandbox is one the shipped binary may not have.

if(EXISTS "${JIBE_THIRD_PARTY_DIR}/mudbin/CMakeLists.txt")
    # mudbin's own suite is thorough and runs in its own CI; jibe needs
    # the library, not another 20 test binaries in its ctest run.
    set(MUDBIN_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory(third_party/mudbin)
    if(TARGET mudbin)
        set_target_properties(mudbin PROPERTIES SYSTEM TRUE)
    endif()
else()
    message(FATAL_ERROR
        "jibe: third_party/mudbin/ submodule is empty. Run "
        "`git submodule update --init --recursive` to vendor the sandbox "
        "backend, then reconfigure.")
endif()


# Treat maya's headers as system so its warnings don't surface in jibe builds.
set_target_properties(maya PROPERTIES SYSTEM TRUE)

# Same treatment for simdjson's headers — upstream's `operator "" _padded`
# trips -Wdeprecated-literal-operator under C++23, and it isn't our bug to
# fix. SYSTEM suppresses diagnostics from the included headers.
if(TARGET simdjson)
    set_target_properties(simdjson PROPERTIES SYSTEM TRUE)
endif()
if(TARGET simdjson_static)
    set_target_properties(simdjson_static PROPERTIES SYSTEM TRUE)
endif()

find_package(Threads REQUIRED)

find_package(OpenSSL REQUIRED)

# nghttp2 — HTTP/2 protocol engine for the in-house http client. Prefer the
# upstream CMake config (nghttp2's own export); fall back to pkg-config, then
# a manual find_path/find_library scan.
find_package(nghttp2 CONFIG QUIET)
if(NOT TARGET nghttp2::nghttp2)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(NGHTTP2 IMPORTED_TARGET libnghttp2)
        if(TARGET PkgConfig::NGHTTP2)
            add_library(nghttp2::nghttp2 ALIAS PkgConfig::NGHTTP2)
        endif()
    endif()
endif()
# mimalloc — Microsoft's general-purpose allocator. Pinned to a STABLE release
# tag (below), fetched by CMake and compiled from its C sources into a static
# library. This is not header-only.
#
# The tag is pinned rather than tracking `main`/HEAD so a random upstream
# commit can't brick every build.
set(JIBE_MIMALLOC_TAG "v3.4.5" CACHE STRING
    "mimalloc git tag to fetch. Pin to a stable release; do NOT track main/HEAD.")
# Sanitizers bring their own allocator. Under TSan, mimalloc's malloc
# override crashes at startup (tsan's dlsym mallocs into mimalloc before
# tsan's pthread hooks exist), so keep it out of sanitizer builds.
if((JIBE_SANITIZE_ALL OR JIBE_SANITIZE) AND JIBE_USE_MIMALLOC)
    message(STATUS "jibe: mimalloc DISABLED under sanitizers.")
    set(JIBE_USE_MIMALLOC OFF CACHE BOOL "" FORCE)
endif()
set(JIBE_HAS_MIMALLOC FALSE)
if(JIBE_USE_MIMALLOC)
    set(MI_BUILD_SHARED OFF CACHE BOOL "" FORCE)
    set(MI_BUILD_STATIC ON CACHE BOOL "" FORCE)
    set(MI_BUILD_OBJECT OFF CACHE BOOL "" FORCE)
    set(MI_BUILD_TESTS  OFF CACHE BOOL "" FORCE)
    set(MI_OVERRIDE     ON CACHE BOOL "" FORCE)
    # We pin to a tag, so it never needs re-fetching; keep FetchContent from
    # re-running the git update step on every configure.
    set(FETCHCONTENT_UPDATES_DISCONNECTED_MIMALLOC ON CACHE BOOL "" FORCE)
    FetchContent_Declare(
        mimalloc
        GIT_REPOSITORY https://github.com/microsoft/mimalloc.git
        GIT_TAG        ${JIBE_MIMALLOC_TAG}
        GIT_SHALLOW    TRUE
        GIT_PROGRESS   TRUE
    )
    FetchContent_MakeAvailable(mimalloc)
    set(JIBE_HAS_MIMALLOC TRUE)
endif()

if(NOT TARGET nghttp2::nghttp2)
    find_path(NGHTTP2_INCLUDE_DIR nghttp2/nghttp2.h)
    find_library(NGHTTP2_LIBRARY NAMES nghttp2)
    if(NGHTTP2_INCLUDE_DIR AND NGHTTP2_LIBRARY)
        add_library(nghttp2::nghttp2 UNKNOWN IMPORTED)
        set_target_properties(nghttp2::nghttp2 PROPERTIES
            IMPORTED_LOCATION "${NGHTTP2_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${NGHTTP2_INCLUDE_DIR}")
    else()
        message(FATAL_ERROR
            "nghttp2 not found — install libnghttp2-dev (Debian/Ubuntu), "
            "nghttp2 (Homebrew/Arch), or vcpkg install nghttp2.")
    endif()
endif()

