# one_os_cmake.cmake — maya's door to jaal's one_os_cmake rule.
#
#   cmake -DFILES="<CMakeLists.txt>;..." [-DALLOW="<file>:<n>;..."] -P one_os_cmake.cmake
#
# No build file branches on the OS (GNU/Linux only): no WIN32 / APPLE /
# UNIX / CMAKE_SYSTEM_NAME. jaal's lint, so the rule is one rule;
# through maya, so a project above maya never names jaal.

get_filename_component(_jaal ${CMAKE_CURRENT_LIST_DIR}/../../../jaal ABSOLUTE)
execute_process(
    COMMAND ${CMAKE_COMMAND} "-DFILES=${FILES}" "-DALLOW=${ALLOW}"
            -P ${_jaal}/tests/lint/one_os_cmake.cmake
    RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "one_os_cmake: a build file branches on the OS itself (see above); "
                        "jibe is GNU/Linux only")
endif()
