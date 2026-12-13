# One recipe for canonical Windows Engine-domain and explicit-SDK controls.
get_filename_component(_lease_root "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
set(_lease_fixture_dir "${CMAKE_CURRENT_LIST_DIR}")
set(_lease_platform "${_lease_root}/engine/src/os/platform")
include("${_lease_root}/tests/cmake/JceGeneratedFixture.cmake")

function(_jce_lease_test NAME FIXTURE KIND)
    jce_add_unit_test(${NAME} KIND ${KIND}
        SOURCES "${_lease_fixture_dir}/${FIXTURE}"
        LINK ${JCE_PROCESS_LEASE_CORE_LINK}
        INCLUDES "${_lease_root}/engine/include" "${_lease_root}/engine/src" "${_lease_platform}")
    if(MSVC)
        target_compile_options(${NAME} PRIVATE /we4013)
    else()
        target_compile_options(${NAME} PRIVATE -Werror=implicit-function-declaration)
    endif()
    set_tests_properties(${NAME} PROPERTIES TIMEOUT 20)
    set_property(TEST ${NAME} APPEND PROPERTY LABELS platform process-lease cpu)
endfunction()
_jce_lease_test(lease_windows_faults test_lease_faults.c unit)
_jce_lease_test(lease_posix_faults test_lease_faults.c unit)
target_compile_definitions(lease_posix_faults PRIVATE JCE_TEST_LEASE_POSIX=1)
_jce_lease_test(host_paths_windows test_host_paths.c unit)
_jce_lease_test(host_paths_unix_ports test_host_paths.c unit)
target_link_libraries(host_paths_windows PRIVATE ${JCE_PROCESS_LEASE_SDL_LINK})
target_link_libraries(host_paths_unix_ports PRIVATE ${JCE_PROCESS_LEASE_SDL_LINK})
target_compile_definitions(host_paths_unix_ports PRIVATE JCE_TEST_PREF_UNIX=1)

add_executable(lease_native "${_lease_fixture_dir}/native_lease.c"
    "${_lease_platform}/jce_process_lease.c" "${_lease_platform}/jce_process_lease_native.c"
    "${_lease_platform}/jce_single_instance.c" "${_lease_platform}/jce_host_paths.c")
target_include_directories(lease_native BEFORE PRIVATE "${_lease_root}/engine/include")
target_link_libraries(lease_native PRIVATE ${JCE_PROCESS_LEASE_CORE_LINK} ${JCE_PROCESS_LEASE_SDL_LINK})
if(MSVC)
    target_compile_options(lease_native PRIVATE /we4013)
else()
    target_compile_options(lease_native PRIVATE -Werror=implicit-function-declaration)
endif()
if(COMMAND jce_configure_test_link_pool)
    jce_configure_test_link_pool(lease_native)
endif()
if(TARGET jce_tests)
    jce_test_build_dependencies(lease_native)
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME lease_actual_processes COMMAND "${Python3_EXECUTABLE}"
    "${_lease_fixture_dir}/process_controls.py" "$<TARGET_FILE:lease_native>")
jce_set_test_kind(lease_actual_processes integration)
set_tests_properties(lease_actual_processes PROPERTIES TIMEOUT 60
    ENVIRONMENT "${JCE_TEST_ENVIRONMENT}")
set_property(TEST lease_actual_processes APPEND PROPERTY LABELS platform process-lease cpu)
if(DEFINED JCE_TEST_ENVIRONMENT)
    set_property(GLOBAL APPEND PROPERTY JCE_TESTS_WITH_ENV lease_actual_processes)
endif()

function(_jce_lease_mutant NAME OWNER WIRE REPLACE FIXTURE DEFINITION PORT)
    file(READ "${OWNER}" _source)
    string(FIND "${_source}" "${WIRE}" _first)
    string(FIND "${_source}" "${WIRE}" _last REVERSE)
    if(_first LESS 0 OR NOT _first EQUAL _last)
        message(FATAL_ERROR "${NAME}: require one exact complete-owner wire")
    endif()
    string(REPLACE "${WIRE}" "${REPLACE}" _body "${_source}")
    set(_path "${CMAKE_CURRENT_BINARY_DIR}/${NAME}.inc")
    jce_test_write_if_changed("${_path}" "${_body}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${OWNER}")
    _jce_lease_test(${NAME} ${FIXTURE} contract)
    if(FIXTURE STREQUAL "test_host_paths.c")
        target_link_libraries(${NAME} PRIVATE ${JCE_PROCESS_LEASE_SDL_LINK})
    endif()
    target_compile_definitions(${NAME} PRIVATE "${DEFINITION}=\"${_path}\"")
    if(PORT)
        target_compile_definitions(${NAME} PRIVATE "${PORT}=1")
    endif()
    set_tests_properties(${NAME} PROPERTIES WILL_FAIL TRUE)
endfunction()
_jce_lease_mutant(lease_missing_flock "${_lease_platform}/jce_process_lease_posix.inc"
    "if (flock(fd, LOCK_EX | LOCK_NB) != 0)" "if (false)"
    test_lease_faults.c JCE_TEST_LEASE_NATIVE_OWNER JCE_TEST_LEASE_POSIX)
_jce_lease_mutant(lease_shared_windows "${_lease_platform}/jce_process_lease_windows.inc"
    "GENERIC_READ | GENERIC_WRITE, 0, NULL," "GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL,"
    test_lease_faults.c JCE_TEST_LEASE_NATIVE_OWNER "")
_jce_lease_mutant(lease_dropped_cleanup_owner "${_lease_platform}/jce_process_lease.c"
    "*out_owner = cleanup;" "/* ordinary dropped cleanup-only owner */"
    test_lease_faults.c JCE_TEST_LEASE_LIFETIME_OWNER JCE_TEST_LEASE_POSIX)
_jce_lease_mutant(lease_reclosed_uncertain_fd "${_lease_platform}/jce_process_lease.c"
    "if (owner->state != JCE_PROCESS_LEASE_STATE_OPEN) return owner->state;"
    "/* ordinary omitted uncertain-state barrier */"
    test_lease_faults.c JCE_TEST_LEASE_LIFETIME_OWNER JCE_TEST_LEASE_POSIX)
_jce_lease_mutant(host_paths_missing_free "${_lease_platform}/jce_host_paths.c"
    "SDL_free(path);" "/* ordinary omitted owned path free */"
    test_host_paths.c JCE_TEST_HOST_PATH_OWNER "")
_jce_lease_mutant(host_paths_missing_environment_guard "${_lease_platform}/jce_host_paths.c"
    "if (!root || root[0] != '/') return false;" "/* ordinary omitted environment guard */"
    test_host_paths.c JCE_TEST_HOST_PATH_OWNER JCE_TEST_PREF_UNIX)
