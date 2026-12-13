cmake_minimum_required(VERSION 3.20)
project(JceF3OverlayControls LANGUAGES C)

# This focused entry reuses the canonical recipe with typed service ports.
# No SDK, graphics provider, third-party fetch or root project configure runs.
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
get_filename_component(_f3_standalone_root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include("${_f3_standalone_root}/tests/cmake/JceGeneratedFixture.cmake")
include("${_f3_standalone_root}/tests/cmake/JceTestMetadata.cmake")
enable_testing()
jce_register_test_directory()
cmake_language(DEFER CALL jce_assert_test_metadata)
set(JCE_TEST_ENVIRONMENT "TRACY_ONLY_LOCALHOST=1")

# The fixture supplies its own always-active assertions. These adapters only
# register executables and metadata; production composition stays in controls.
function(jce_add_unit_test NAME)
    cmake_parse_arguments(ARG "" "KIND" "SOURCES;LINK;INCLUDES" ${ARGN})
    add_executable(${NAME} ${ARG_SOURCES})
    set_target_properties(${NAME} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
    target_include_directories(${NAME} BEFORE PRIVATE ${ARG_INCLUDES})
    if(ARG_LINK)
        target_link_libraries(${NAME} PRIVATE ${ARG_LINK})
    endif()
    add_test(NAME ${NAME} COMMAND ${NAME})
    if(NOT ARG_KIND)
        set(ARG_KIND unit)
    endif()
    jce_set_test_kind("${NAME}" "${ARG_KIND}")
    set_tests_properties(${NAME} PROPERTIES
        TIMEOUT 60 ENVIRONMENT "${JCE_TEST_ENVIRONMENT}")
    set_property(GLOBAL APPEND PROPERTY JCE_TESTS_WITH_ENV "${NAME}")
endfunction()

function(jce_test_suite_skipped SUITE DETAIL)
    message(STATUS "JCE tests: SKIPPED ${SUITE} - ${DETAIL}")
    set_property(GLOBAL APPEND PROPERTY JCE_TEST_SUITES_SKIPPED "${SUITE}: ${DETAIL}")
endfunction()

include("${CMAKE_CURRENT_LIST_DIR}/../perf_overlay_controls.cmake")
unset(_f3_standalone_root)
