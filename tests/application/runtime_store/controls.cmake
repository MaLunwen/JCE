# Current complete providers shared by canonical and isolated Runtime/Lua checks.
get_filename_component(_runtime_store_root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(_runtime_store_fixture "${CMAKE_CURRENT_LIST_DIR}")
set(_runtime_store_app "${_runtime_store_root}/engine/src/application")
set(_runtime_store_script "${_runtime_store_root}/engine/src/middleware/script")
if(NOT JCE_RUNTIME_STORE_LINKS)
    set(JCE_RUNTIME_STORE_LINKS jce_application lua::lua cgltf::cgltf cjson::cjson sdl::sdl)
endif()
include("${_runtime_store_root}/tests/cmake/JceGeneratedFixture.cmake")
set(JCE_RUNTIME_STORE_CURRENT_SOURCES
    "${_runtime_store_app}/jce_rt_script.c"
    "${_runtime_store_app}/jce_rt_script_services.c"
    "${_runtime_store_app}/jce_rt_script_store.c"
    "${_runtime_store_app}/jce_rt_viewport.c"
    "${_runtime_store_app}/jce_host_store.c"
    "${_runtime_store_script}/jce_script.c"
    "${_runtime_store_script}/jce_script_bindings.gen.c"
    "${_runtime_store_script}/jce_script_vm.c"
    "${_runtime_store_root}/engine/src/os/core/jce_platform_services.c"
    "${_runtime_store_root}/engine/src/os/platform/jce_process_lease.c"
    "${_runtime_store_root}/engine/src/os/platform/jce_process_lease_native.c"
    "${_runtime_store_root}/engine/src/os/platform/jce_host_paths.c"
    "${_runtime_store_root}/engine/src/resource/jce_project_identity.c")
add_library(runtime_store_current_owners STATIC ${JCE_RUNTIME_STORE_CURRENT_SOURCES})
target_compile_definitions(runtime_store_current_owners PRIVATE JCE_BUILDING_ENGINE=1 _CRT_SECURE_NO_WARNINGS)
target_include_directories(runtime_store_current_owners BEFORE PRIVATE
    "${_runtime_store_root}/engine/include" "${_runtime_store_root}/engine/src" "${_runtime_store_app}")
target_link_libraries(runtime_store_current_owners PUBLIC ${JCE_RUNTIME_STORE_LINKS})
if(MSVC)
    target_compile_options(runtime_store_current_owners PRIVATE /we4013)
else()
    target_compile_options(runtime_store_current_owners PRIVATE -Werror=implicit-function-declaration)
endif()
if(TARGET jce_tests)
    jce_test_build_dependencies(runtime_store_current_owners)
endif()
function(_jce_runtime_store_test NAME OWNER KIND)
    if(ARGC GREATER 3)
        set(_fixture "${ARGV3}")
    else()
        set(_fixture "${_runtime_store_fixture}/test_runtime_store.c")
    endif()
    jce_add_unit_test(${NAME} KIND ${KIND}
        SOURCES "${_fixture}" "${OWNER}"
        LINK runtime_store_current_owners
        INCLUDES "${_runtime_store_root}/engine/include" "${_runtime_store_root}/engine/src" "${_runtime_store_app}")
    target_compile_definitions(${NAME} PRIVATE JCE_BUILDING_ENGINE=1 _CRT_SECURE_NO_WARNINGS
        RUNTIME_STORE_SCRIPT_FILE="${CMAKE_CURRENT_BINARY_DIR}/${NAME}.lua")
    set_source_files_properties("${OWNER}" PROPERTIES COMPILE_DEFINITIONS
        "rt_script_install_vm=runtime_store_observe_install;jce_host_store_bind_runtime_internal=runtime_store_observe_bind;jce_host_store_unbind_runtime_internal=runtime_store_observe_unbind;jce_malloc=runtime_store_alloc")
    if(MSVC)
        target_compile_options(${NAME} PRIVATE /we4013)
    else()
        target_compile_options(${NAME} PRIVATE -Werror=implicit-function-declaration)
    endif()
    set_tests_properties(${NAME} PROPERTIES TIMEOUT 45)
    set_property(TEST ${NAME} APPEND PROPERTY LABELS application runtime-store lua cpu)
endfunction()
set(_runtime_store_owner "${_runtime_store_app}/jce_runtime.c")
_jce_runtime_store_test(runtime_store_lua "${_runtime_store_owner}" integration)
file(READ "${_runtime_store_owner}" _runtime_store_source)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_runtime_store_owner}")
foreach(_variant IN ITEMS omitted_bind early_unbind)
    if(_variant STREQUAL omitted_bind)
        set(_wire "if (store && !jce_host_store_bind_runtime_internal(store,")
        set(_replacement "if (false && !jce_host_store_bind_runtime_internal(store,")
    else()
        set(_wire "rt_teardown_scene_state(rt, /*destroying=*/true);")
        set(_replacement "if (rt->host_store) { jce_host_store_unbind_runtime_internal(rt->host_store); rt->host_store = NULL; }\n\t${_wire}")
    endif()
    string(FIND "${_runtime_store_source}" "${_wire}" _first)
    string(FIND "${_runtime_store_source}" "${_wire}" _last REVERSE)
    if(_first LESS 0 OR NOT _first EQUAL _last)
        message(FATAL_ERROR "Runtime store ${_variant}: require one actual unique lifetime wire")
    endif()
    string(REPLACE "${_wire}" "${_replacement}" _mutant "${_runtime_store_source}")
    set(_path "${CMAKE_CURRENT_BINARY_DIR}/runtime_store_${_variant}.c")
    jce_test_write_if_changed("${_path}" "${_mutant}")
    _jce_runtime_store_test(runtime_store_${_variant} "${_path}" contract)
    set_tests_properties(runtime_store_${_variant} PROPERTIES WILL_FAIL TRUE)
endforeach()

# The fixture's cleanup authority itself needs an ordinary policy control.
set(_cleanup_fixture "${_runtime_store_fixture}/test_runtime_store.c")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_cleanup_fixture}")
file(READ "${_cleanup_fixture}" _cleanup_source)
set(_cleanup_wire "if(jce_fs_probe_read(target)!=JCE_FS_PRESENCE_ABSENT)return false;")
string(FIND "${_cleanup_source}" "${_cleanup_wire}" _cleanup_first)
string(FIND "${_cleanup_source}" "${_cleanup_wire}" _cleanup_last REVERSE)
if(_cleanup_first LESS 0 OR NOT _cleanup_first EQUAL _cleanup_last)
    message(FATAL_ERROR "Cleanup control requires one actual pre-open absence admission")
endif()
string(REPLACE "${_cleanup_wire}" "/* ordinary omitted authoritative absence admission */"
    _cleanup_mutant "${_cleanup_source}")
set(_cleanup_path "${CMAKE_CURRENT_BINARY_DIR}/runtime_store_unproved_cleanup_fixture.c")
jce_test_write_if_changed("${_cleanup_path}" "${_cleanup_mutant}")
_jce_runtime_store_test(runtime_store_unproved_cleanup "${_runtime_store_owner}" contract "${_cleanup_path}")
set_tests_properties(runtime_store_unproved_cleanup PROPERTIES WILL_FAIL TRUE)
