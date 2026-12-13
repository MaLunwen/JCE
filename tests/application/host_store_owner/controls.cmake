# Sole owner/control recipe shared by canonical Application and explicit SDK lane.
get_filename_component(_store_owner_root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(_store_owner_fixture "${CMAKE_CURRENT_LIST_DIR}")
include("${_store_owner_root}/tests/cmake/JceGeneratedFixture.cmake")
if(NOT JCE_HOST_STORE_OWNER_LINKS)
    set(JCE_HOST_STORE_OWNER_LINKS jce_core jce_resource)
endif()
if(NOT JCE_HOST_STORE_OWNER_SDL_LINK)
    set(JCE_HOST_STORE_OWNER_SDL_LINK sdl::sdl)
endif()

function(_jce_host_store_owner_test NAME OWNER KIND)
    jce_add_unit_test(${NAME} KIND ${KIND}
        SOURCES "${_store_owner_root}/tests/application/test_jce_host_store.c"
        LINK ${JCE_HOST_STORE_OWNER_LINKS}
        INCLUDES "${_store_owner_root}/engine/include" "${_store_owner_root}/engine/src/application")
    target_compile_definitions(${NAME} PRIVATE "JCE_TEST_HOST_STORE_OWNER=\"${OWNER}\"")
    if(MSVC)
        target_compile_options(${NAME} PRIVATE /we4013)
    else()
        target_compile_options(${NAME} PRIVATE -Werror=implicit-function-declaration)
    endif()
    set_tests_properties(${NAME} PROPERTIES TIMEOUT 30)
    set_property(TEST ${NAME} APPEND PROPERTY LABELS application host-store cpu)
endfunction()

set(_store_owner_path "${_store_owner_root}/engine/src/application/jce_host_store.c")
_jce_host_store_owner_test(host_store_owner "${_store_owner_path}" unit)
file(READ "${_store_owner_path}" _store_owner_source)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_store_owner_path}")

function(_jce_host_store_owner_mutant NAME WIRE REPLACEMENT)
    set(source "${_store_owner_source}")
    set(tail "")
    # Native worker and browser pump implement distinct queues. A native mutation
    # must remain unique within the worker and must preserve the browser code.
    if(ARGC GREATER 3)
        string(FIND "${source}" "${ARGV3}" boundary)
        if(boundary LESS 0)
            message(FATAL_ERROR "${NAME}: missing native worker boundary")
        endif()
        string(SUBSTRING "${source}" ${boundary} -1 tail)
        string(SUBSTRING "${source}" 0 ${boundary} source)
    endif()
    string(FIND "${source}" "${WIRE}" FIRST)
    string(FIND "${source}" "${WIRE}" LAST REVERSE)
    if(FIRST LESS 0 OR NOT FIRST EQUAL LAST)
        message(FATAL_ERROR "${NAME}: require one exact actual owner wire")
    endif()
    string(REPLACE "${WIRE}" "${REPLACEMENT}" BODY "${source}")
    set(PATH "${CMAKE_CURRENT_BINARY_DIR}/${NAME}.c")
    jce_test_write_if_changed("${PATH}" "${BODY}${tail}")
    _jce_host_store_owner_test(${NAME} "${PATH}" contract)
    set_tests_properties(${NAME} PROPERTIES WILL_FAIL TRUE)
endfunction()

_jce_host_store_owner_mutant(host_store_missing_payload_copy
    "if (text_size) memcpy(payload, text, text_size);"
    "if (text_size) memset(payload, 'x', text_size);")
_jce_host_store_owner_mutant(host_store_missing_borrow_barrier
    "if (store->runtime_borrows) return JCE_HOST_STORE_BUSY;"
    "/* ordinary omitted Runtime borrow barrier */")
_jce_host_store_owner_mutant(host_store_wrapped_token
    "store->next_request = store->next_request == UINT64_MAX ? 0 : store->next_request + 1;"
    "store->next_request = store->next_request == UINT64_MAX ? 1 : store->next_request + 1;")
_jce_host_store_owner_mutant(host_store_reversed_order
    "candidate->token < row->token" "candidate->token > row->token"
    "static bool host_store_dispatch(")
_jce_host_store_owner_mutant(host_store_cancelled_commit
    "row->state = HOST_STORE_ROW_COMPLETED;"
    "row->state = jce_async_context_cancel_requested(context) ? HOST_STORE_ROW_CANCELLED : HOST_STORE_ROW_COMPLETED;"
    "static bool host_store_dispatch(")
_jce_host_store_owner_mutant(host_store_missing_write_diagnosis
    "host_store_observe_write(request, write_mode, result);"
    "(void)request; /* ordinary omitted write diagnosis */")

add_executable(host_store_native "${_store_owner_fixture}/native_host_store.c"
    "${_store_owner_root}/engine/src/os/core/jce_platform_services.c"
    "${_store_owner_root}/engine/src/os/platform/jce_process_lease.c"
    "${_store_owner_root}/engine/src/os/platform/jce_process_lease_native.c"
    "${_store_owner_root}/engine/src/os/platform/jce_host_paths.c")
target_include_directories(host_store_native BEFORE PRIVATE "${_store_owner_root}/engine/include")
target_link_libraries(host_store_native PRIVATE ${JCE_HOST_STORE_OWNER_LINKS} ${JCE_HOST_STORE_OWNER_SDL_LINK})
if(MSVC)
    target_compile_options(host_store_native PRIVATE /we4013)
else()
    target_compile_options(host_store_native PRIVATE -Werror=implicit-function-declaration)
endif()
if(COMMAND jce_configure_test_link_pool)
    jce_configure_test_link_pool(host_store_native)
endif()
if(TARGET jce_tests)
    jce_test_build_dependencies(host_store_native)
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME host_store_actual_processes COMMAND "${Python3_EXECUTABLE}"
    "${_store_owner_fixture}/native_process_controls.py" "$<TARGET_FILE:host_store_native>"
    "${CMAKE_CURRENT_BINARY_DIR}/native-processes")
jce_set_test_kind(host_store_actual_processes integration)
set_tests_properties(host_store_actual_processes PROPERTIES TIMEOUT 90
    ENVIRONMENT "${JCE_TEST_ENVIRONMENT}")
set_property(TEST host_store_actual_processes APPEND PROPERTY LABELS application host-store cpu)
if(DEFINED JCE_TEST_ENVIRONMENT)
    set_property(GLOBAL APPEND PROPERTY JCE_TESTS_WITH_ENV host_store_actual_processes)
endif()
