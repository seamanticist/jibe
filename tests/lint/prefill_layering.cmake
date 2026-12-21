# prefill_layering.cmake — prefill/ may use tool/, tool/ may not use prefill/.
#
# prefill/ builds the system prompt. It READS the world through tool/ (the
# memory store, skills, the sandbox, the workspace root), so the dependency
# runs prefill -> tool. #142 moved the prompt out of provider/ and left the
# two including each other; this keeps the cycle from coming back:
#
#   * a fact both need lives below both (provider::runs_locally, the
#     domain/prefill_config.hpp types: Reach, SectionSet, kSearchTool);
#   * prompt TEXT lives in prefill/ (blocks/), and tool/ asks for it.
#
# The one exception is src/tool/headless.cpp: `jibe run` needs a finished
# prompt (prefill::system_prompt_for). It is the composition root of the tool
# layer, not part of its core. Anything else that needs prefill/ belongs there
# or above (runtime/).
#
# Usage: cmake -DROOT=<repo root> -P prefill_layering.cmake
cmake_minimum_required(VERSION 3.25)   # -P scripts get no policies otherwise: IN_LIST needs CMP0057
if(NOT DEFINED ROOT)
    message(FATAL_ERROR "prefill_layering: -DROOT=<repo root> required")
endif()
set(_allowed "src/tool/headless.cpp")
file(GLOB_RECURSE _files
     "${ROOT}/src/tool/*.cpp" "${ROOT}/src/tool/*.hpp"
     "${ROOT}/include/jibe/tool/*.hpp")
set(_offenders "")
foreach(_f IN LISTS _files)
    file(RELATIVE_PATH _rel "${ROOT}" "${_f}")
    if(_rel IN_LIST _allowed)
        continue()
    endif()
    file(STRINGS "${_f}" _hits REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"]jibe/prefill/")
    foreach(_h IN LISTS _hits)
        string(STRIP "${_h}" _h)
        list(APPEND _offenders "    ${_rel}: ${_h}")
    endforeach()
endforeach()
if(_offenders)
    string(REPLACE ";" "\n" _report "${_offenders}")
    message(FATAL_ERROR
        "tool/ reached into prefill/:\n\n${_report}\n\n"
        "The dependency runs ONE WAY: prefill/ reads the world through tool/,\n"
        "never the reverse. Move a shared fact below both (provider/, domain/),\n"
        "or ask for prompt text from src/tool/headless.cpp. See the\n"
        "notes at the top of tests/lint/prefill_layering.cmake.")
endif()
message(STATUS "prefill_layering ok: tool/ does not include prefill/")
