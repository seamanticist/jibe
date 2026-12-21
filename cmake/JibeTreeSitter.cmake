# Tree-sitter grammars for read's outline and symbol reads (src/tool/file/outline.cpp).
#
# Pinned to the versions the file-tool bench measured (.research/files/bench),
# all MIT. Fetched as release tarballs with a hash; a distro build without
# network sets FETCHCONTENT_SOURCE_DIR_JIBE_TS_<NAME> to an unpacked copy.
# The runtime is tree-sitter v0.25.10 (reads grammar ABI 13-15), fetched the
# same way; its lib/src/lib.c is a single translation unit. Grammars on the system are not used:
# coverage differs per distro, and nvim-treesitter's live in a user-writable
# directory, so loading them would run code the sandboxed agent could plant.

include(FetchContent)
enable_language(C)

# name | repository | tag | sha256 of the tarball | grammar directories inside it, comma-separated
set(_jibe_ts_grammars
    "cpp|tree-sitter/tree-sitter-cpp|v0.23.4|7a2c55afe3028f4105f25762ea58cc16537d1f5a1dcd9cca90410b3cd5d46051|."
    "c|tree-sitter/tree-sitter-c|v0.24.1|25dd4bb3dec770769a407e0fc803f424ce02c494a56ce95fedc525316dcf9b48|."
    "python|tree-sitter/tree-sitter-python|v0.25.0|4609a3665a620e117acf795ff01b9e965880f81745f287a16336f4ca86cf270c|."
    "rust|tree-sitter/tree-sitter-rust|v0.24.2|061e90a539a55a6aa65dceb0ad6425c50ab1a6e3e6d4ba430e2795ed4550f10e|."
    "go|tree-sitter/tree-sitter-go|v0.25.0|2dc241b97872c53195e01b86542b411a3c1a6201d9c946c78d5c60c063bba1ef|."
    "typescript|tree-sitter/tree-sitter-typescript|v0.23.2|2c4ce711ae8d1218a3b2f899189298159d672870b5b34dff5d937bed2f3e8983|typescript,tsx"
    "javascript|tree-sitter/tree-sitter-javascript|v0.25.0|9712fc283d3dc01d996d20b6392143445d05867a7aad76fdd723824468428b86|."
    "lua|tree-sitter-grammars/tree-sitter-lua|v0.5.0|cf01b93f4b61b96a6d27942cf28eeda4cbce7d503c3bef773a8930b3d778a2d9|."
    "bash|tree-sitter/tree-sitter-bash|v0.25.1|2e785a761225b6c433410ef9c7b63cfb0a4e83a35a19e0f2aec140b42c06b52d|."
)

FetchContent_Declare(JIBE_TS_RUNTIME
    URL      https://github.com/tree-sitter/tree-sitter/archive/refs/tags/v0.25.10.tar.gz
    URL_HASH SHA256=ad5040537537012b16ef6e1210a572b927c7cdc2b99d1ee88d44a7dcdc3ff44c
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _jibe_not_a_subproject)
FetchContent_MakeAvailable(JIBE_TS_RUNTIME)
set(JIBE_TS_INCLUDE_DIR "${jibe_ts_runtime_SOURCE_DIR}/lib/include")

set(_jibe_ts_sources)
foreach(_entry IN LISTS _jibe_ts_grammars)
    string(REPLACE "|" ";" _f "${_entry}")
    list(GET _f 0 _name)
    list(GET _f 1 _repo)
    list(GET _f 2 _tag)
    list(GET _f 3 _sha)
    list(GET _f 4 _dirs)
    string(TOUPPER "jibe_ts_${_name}" _dep)
    # SOURCE_SUBDIR names a directory that does not exist: fetch the sources,
    # never configure the grammar's own CMakeLists (it wants the tree-sitter CLI).
    FetchContent_Declare(${_dep}
        URL      https://github.com/${_repo}/archive/refs/tags/${_tag}.tar.gz
        URL_HASH SHA256=${_sha}
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SOURCE_SUBDIR _jibe_not_a_subproject)
    FetchContent_MakeAvailable(${_dep})
    string(TOLOWER "${_dep}" _lower)
    set(_root "${${_lower}_SOURCE_DIR}")
    string(REPLACE "," ";" _dirs "${_dirs}")
    foreach(_d IN LISTS _dirs)
        list(APPEND _jibe_ts_sources "${_root}/${_d}/src/parser.c")
        if(EXISTS "${_root}/${_d}/src/scanner.c")
            list(APPEND _jibe_ts_sources "${_root}/${_d}/src/scanner.c")
            # typescript's shared common/scanner.h includes tree_sitter/parser.h from src/.
            set_source_files_properties("${_root}/${_d}/src/scanner.c" PROPERTIES
                INCLUDE_DIRECTORIES "${_root}/${_d}/src")
        endif()
    endforeach()
endforeach()

# The runtime and the generated tables nobody steps through: always optimised, warnings off.
set_source_files_properties("${jibe_ts_runtime_SOURCE_DIR}/lib/src/lib.c" PROPERTIES
    INCLUDE_DIRECTORIES "${jibe_ts_runtime_SOURCE_DIR}/lib/src;${JIBE_TS_INCLUDE_DIR}")
add_library(jibe_ts_grammars OBJECT ${_jibe_ts_sources} "${jibe_ts_runtime_SOURCE_DIR}/lib/src/lib.c")
set_target_properties(jibe_ts_grammars PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON POSITION_INDEPENDENT_CODE ON
    INTERPROCEDURAL_OPTIMIZATION OFF)
target_compile_options(jibe_ts_grammars PRIVATE
    $<$<C_COMPILER_ID:GNU,Clang>:-O2 -w>)
target_compile_definitions(jibe_ts_grammars PRIVATE _POSIX_C_SOURCE=200112L _DEFAULT_SOURCE)
