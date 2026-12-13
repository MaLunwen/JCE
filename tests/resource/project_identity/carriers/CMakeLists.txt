cmake_minimum_required(VERSION 3.20)
project(JceProjectIdentityCarrierControls LANGUAGES C CXX)
get_filename_component(JCE_REPOSITORY_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
if(NOT JCE_SDK_DIR OR NOT EXISTS "${JCE_SDK_DIR}/lib/cmake/JCE/JCEConfig.cmake")
    message(FATAL_ERROR "Pass an existing explicit SDK; no build or fetch")
endif()
if(NOT JCE_UNITY_SOURCE_DIR OR NOT EXISTS "${JCE_UNITY_SOURCE_DIR}/src/unity.c")
    message(FATAL_ERROR "Pass the existing immutable Unity source; no fetch")
endif()
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
find_package(JCE CONFIG REQUIRED PATHS "${JCE_SDK_DIR}/lib/cmake/JCE" NO_DEFAULT_PATH)
find_package(cJSON CONFIG REQUIRED)
find_package(xxHash CONFIG REQUIRED)
find_package(cgltf CONFIG REQUIRED)
find_package(SDL3 CONFIG REQUIRED)
find_package(zstd CONFIG REQUIRED)
include(CTest)
include("${JCE_REPOSITORY_ROOT}/tests/cmake/JceGeneratedFixture.cmake")
add_library(carrier_unity STATIC "${JCE_UNITY_SOURCE_DIR}/src/unity.c")
target_include_directories(carrier_unity SYSTEM PUBLIC "${JCE_UNITY_SOURCE_DIR}/src")
target_compile_definitions(carrier_unity PUBLIC UNITY_INCLUDE_DOUBLE)
set(_resource "${JCE_REPOSITORY_ROOT}/engine/src/resource")
set(_application "${JCE_REPOSITORY_ROOT}/engine/src/application")
# Real complete current Resource owners; installed SDK supplies unchanged deps.
set(_resource_owners "${_resource}/jce_bundle_pack.c"
    "${_resource}/jce_bundle_contract_internal.c" "${_resource}/jce_bundle_loader.c")
set(_identity "${_resource}/jce_project_identity.c")
function(carrier_test NAME FIXTURE)
    add_executable(${NAME} "${JCE_REPOSITORY_ROOT}/${FIXTURE}" ${ARGN} "${_identity}")
    target_include_directories(${NAME} BEFORE PRIVATE "${JCE_REPOSITORY_ROOT}/engine/include"
        "${JCE_REPOSITORY_ROOT}/engine/src" "${_resource}" "${_application}"
        "${JCE_REPOSITORY_ROOT}/tests")
    target_compile_definitions(${NAME} PRIVATE JCE_BUILDING_ENGINE=1 _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(${NAME} PRIVATE carrier_unity JCE::Core cjson::cjson
        xxHash::xxhash cgltf::cgltf SDL3::SDL3)
    add_test(NAME ${NAME} COMMAND ${NAME})
    set_tests_properties(${NAME} PROPERTIES TIMEOUT 30 LABELS "domain:engine;resource;identity;cpu")
endfunction()
carrier_test(identity_carrier_pack tests/os/resource/test_jce_bundle_pack.c ${_resource_owners})
carrier_test(identity_carrier_loader tests/os/resource/test_jce_bundle_loader.c ${_resource_owners})
carrier_test(identity_carrier_boot tests/application/test_jce_runtime_boot.c "${_application}/jce_runtime_boot.c")
carrier_test(identity_carrier_project tests/application/test_jce_project_script_modules.c "${_application}/jce_project.c")
carrier_test(identity_carrier_runtime tests/application/test_jce_runtime_viewport.c "${_application}/jce_runtime.c")
# Observe the actual constructor before forwarding its existing private VM seam.
set_source_files_properties("${_application}/jce_runtime.c" PROPERTIES
    COMPILE_DEFINITIONS "rt_script_install_vm=identity_observe_script_install")
target_compile_definitions(identity_carrier_runtime PRIVATE JCE_IDENTITY_OBSERVE_VM=1
    JCE_VIEWPORT_TEST_SCRIPT_FILE="${CMAKE_CURRENT_BINARY_DIR}/identity-runtime.lua")
function(carrier_mutant NAME OWNER WIRE REPLACEMENT FIXTURE)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${OWNER}")
    file(READ "${OWNER}" _source)
    string(FIND "${_source}" "${WIRE}" _first)
    string(FIND "${_source}" "${WIRE}" _last REVERSE)
    if(_first LESS 0 OR NOT _first EQUAL _last OR "${WIRE}" STREQUAL "${REPLACEMENT}")
        message(FATAL_ERROR "Carrier ${NAME} requires one actual unique owner wire")
    endif()
    string(REPLACE "${WIRE}" "${REPLACEMENT}" _body "${_source}")
    set(_mutant "${CMAKE_CURRENT_BINARY_DIR}/${NAME}_owner.c")
    jce_test_write_if_changed("${_mutant}" "${_body}")
    set(_owners ${ARGN})
    list(REMOVE_ITEM _owners "${OWNER}")
    carrier_test(${NAME} "${FIXTURE}" "${_mutant}" ${_owners})
    set_tests_properties(${NAME} PROPERTIES WILL_FAIL TRUE)
endfunction()
carrier_mutant(identity_pack_missing_hash "${_resource}/jce_bundle_pack.c"
    "XXH3_64bits_update(xs, ctx->project_id,\n                               JCE_PROJECT_IDENTITY_HEX_BYTES);"
    "/* ordinary missing authored ID hash wire */"
    tests/os/resource/test_jce_bundle_pack.c ${_resource_owners})
carrier_mutant(identity_pack_unproved_reuse "${_resource}/jce_bundle_pack.c"
    "project_identity_reuse_matches(ctx, opts, blob, sz)"
    "true"
    tests/os/resource/test_jce_bundle_pack.c ${_resource_owners})
carrier_mutant(identity_pack_unproved_sidecar "${_resource}/jce_bundle_pack.c"
    "!project_identity_metadata_matches(ctx, sblob, ssz) ||"
    "false ||"
    tests/os/resource/test_jce_bundle_pack.c ${_resource_owners})
carrier_mutant(identity_pack_dropped_manifest_id "${_resource}/jce_bundle_contract_internal.c"
    "cJSON_AddStringToObject(root, \"project_id\", project_id)"
    "cJSON_AddStringToObject(root, \"dropped_project_id\", project_id)"
    tests/os/resource/test_jce_bundle_pack.c ${_resource_owners})
carrier_mutant(identity_file_missing_copy "${_resource}/jce_bundle_loader.c"
    "bf->project_identity_status = project_identity_status;"
    "bf->project_identity_status = JCE_PROJECT_IDENTITY_ABSENT;"
    tests/os/resource/test_jce_bundle_loader.c ${_resource_owners})
carrier_mutant(identity_catalog_missing_copy "${_resource}/jce_bundle_loader.c"
    "entry->project_identity_status = project_identity_status;"
    "entry->project_identity_status = JCE_PROJECT_IDENTITY_ABSENT;"
    tests/os/resource/test_jce_bundle_pack.c ${_resource_owners})
carrier_mutant(identity_boot_missing_contract "${_application}/jce_runtime_boot.c"
    "!jce_runtime_boot_manifest_parse(json, size, &manifest)"
    "false"
    tests/application/test_jce_runtime_boot.c "${_application}/jce_runtime_boot.c")
carrier_mutant(identity_runtime_missing_freeze "${_application}/jce_runtime.c"
    "rt_initialize_project_identity(rt, identity_status, project_id, project_id_size);"
    "/* ordinary old constructor: no authored identity freeze */"
    tests/application/test_jce_runtime_viewport.c "${_application}/jce_runtime.c")
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/identity_runtime_missing_freeze_owner.c" PROPERTIES
    COMPILE_DEFINITIONS "rt_script_install_vm=identity_observe_script_install")
target_compile_definitions(identity_runtime_missing_freeze PRIVATE JCE_IDENTITY_OBSERVE_VM=1
    JCE_VIEWPORT_TEST_SCRIPT_FILE="${CMAKE_CURRENT_BINARY_DIR}/identity-runtime-missing.lua")

# Actual native producer and public inspector, using their existing SDL CLI
# entry/I/O adapters. This is not an SDK refresh or an Editor/App build.
foreach(tool IN ITEMS pak bundle_pack)
    set(name identity_jce_${tool})
    add_executable(${name} "${JCE_REPOSITORY_ROOT}/tools/jce_${tool}.c"
        "${JCE_REPOSITORY_ROOT}/tools/cli/jce_tool_main_sdl.c"
        "${JCE_REPOSITORY_ROOT}/tools/cli/jce_tool_io_sdl.c"
        ${_resource_owners} "${_identity}")
    target_include_directories(${name} BEFORE PRIVATE "${JCE_REPOSITORY_ROOT}/engine/include"
        "${JCE_REPOSITORY_ROOT}/engine/src" "${_resource}")
    target_compile_definitions(${name} PRIVATE JCE_BUILDING_ENGINE=1 _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(${name} PRIVATE JCE::Core cjson::cjson xxHash::xxhash
        cgltf::cgltf SDL3::SDL3 zstd::libzstd_static)
endforeach()

# The complete actual Boot owner is included once by its existing fixture so
# transparent allocation/decompress ports observe failure cleanup precisely.
carrier_test(identity_boot_fault_retirement tests/application/test_jce_runtime_boot.c)
target_compile_definitions(identity_boot_fault_retirement PRIVATE
    JCE_BOOT_IDENTITY_FAULT_OWNER="${_application}/jce_runtime_boot.c")
file(READ "${_application}/jce_runtime_boot.c" _boot_fault_source)
set(_boot_fault_wire "    jce_free(json);\n    return status;")
string(FIND "${_boot_fault_source}" "${_boot_fault_wire}" _boot_first)
string(FIND "${_boot_fault_source}" "${_boot_fault_wire}" _boot_last REVERSE)
if(_boot_first LESS 0 OR NOT _boot_first EQUAL _boot_last)
    message(FATAL_ERROR "Boot retirement mutation requires one actual final release")
endif()
string(REPLACE "${_boot_fault_wire}" "    /* ordinary omitted owner retirement */\n    return status;"
    _boot_fault_missing "${_boot_fault_source}")
set(_boot_fault_path "${CMAKE_CURRENT_BINARY_DIR}/identity_boot_fault_missing_free_owner.c")
jce_test_write_if_changed("${_boot_fault_path}" "${_boot_fault_missing}")
carrier_test(identity_boot_fault_missing_free tests/application/test_jce_runtime_boot.c)
target_compile_definitions(identity_boot_fault_missing_free PRIVATE
    JCE_BOOT_IDENTITY_FAULT_OWNER="${_boot_fault_path}")
set_tests_properties(identity_boot_fault_missing_free PROPERTIES WILL_FAIL TRUE)
