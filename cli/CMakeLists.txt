# yeptris — CLI tool. Output name "yeptris"; target name kept distinct
# from the library targets.

add_executable(yeptris_cli
    main.c
    commands/version.c
    commands/capabilities.c
    commands/query.c
    commands/convert.c
    commands/validate.c
    commands/fmt.c
    commands/format_io.c
    commands/jsonpath.c
    commands/cddl.c
    commands/registry.c
)

set_target_properties(yeptris_cli PROPERTIES OUTPUT_NAME yeptris)

target_link_libraries(yeptris_cli PRIVATE yeptris_static)
target_include_directories(yeptris_cli PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
yeptris_set_warnings(yeptris_cli)

# The CLI smoke rows (version, query, jsonpath, convert / validate / fmt):
# the same script CI and scripts/validate.sh run. UNIX only — Windows CI
# runs it from bash.
if(BUILD_TESTING AND UNIX)
    add_test(NAME cli-smoke
        COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/cli-smoke.sh $<TARGET_FILE:yeptris_cli>)
endif()
