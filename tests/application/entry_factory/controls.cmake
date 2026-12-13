# Single canonical/explicit-SDK entry recipe. Link failures have separate scope.
get_filename_component(_entry_root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(_entry_fixture "${CMAKE_CURRENT_LIST_DIR}")
if(NOT JCE_ENTRY_FACTORY_LINKS)
    set(JCE_ENTRY_FACTORY_LINKS JCE sdl::sdl bgfx::bgfx)
endif()
if(NOT TARGET test_jce_host_cleanup)
    include("${_entry_fixture}/../host_cleanup_controls.cmake")
endif()
jce_add_unit_test(test_jce_fixed_entry KIND unit
    SOURCES "${_entry_fixture}/test_entry.c" "${_entry_fixture}/producer.c"
    LINK ${JCE_ENTRY_FACTORY_LINKS}
    INCLUDES "${_entry_root}/engine/include" "${_entry_root}/engine/src")
target_compile_definitions(test_jce_fixed_entry PRIVATE JCE_BUILDING_ENGINE=1)
if(MSVC)
    target_compile_options(test_jce_fixed_entry PRIVATE /we4013 /Zc:preprocessor)
else()
    target_compile_options(test_jce_fixed_entry PRIVATE -Werror=implicit-function-declaration)
endif()
set_tests_properties(test_jce_fixed_entry PROPERTIES TIMEOUT 45)
set_property(TEST test_jce_fixed_entry APPEND PROPERTY LABELS application fixed-entry cpu)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${_entry_root}/engine/src/application/jce_engine.c")

# Only compile usage requirements come from SDK/in-tree dependencies here.
# Final link ports contain no SDK archive and are never behavioral evidence.
foreach(_kind IN ITEMS new legacy port current_host legacy_host)
    if(_kind STREQUAL new)
        set(_source producer.c)
    elseif(_kind STREQUAL legacy)
        set(_source legacy_producer.c)
    elseif(_kind STREQUAL port)
        set(_source link_port.c)
    else()
        set(_source link_host.c)
    endif()
    add_library(entry_${_kind}_object OBJECT EXCLUDE_FROM_ALL "${_entry_fixture}/${_source}")
    target_include_directories(entry_${_kind}_object BEFORE PRIVATE "${_entry_root}/engine/include")
    target_link_libraries(entry_${_kind}_object PRIVATE ${JCE_ENTRY_FACTORY_LINKS})
endforeach()
target_compile_definitions(entry_legacy_host_object PRIVATE JCE_TEST_LEGACY_ENTRY_HOST=1)
foreach(_pair IN ITEMS current legacy old_consumer old_host)
    if(_pair STREQUAL current OR _pair STREQUAL old_host)
        set(_producer new)
    else()
        set(_producer legacy)
    endif()
    if(_pair STREQUAL current OR _pair STREQUAL old_consumer)
        set(_host current_host)
    else()
        set(_host legacy_host)
    endif()
    add_executable(entry_link_${_pair} EXCLUDE_FROM_ALL
        $<TARGET_OBJECTS:entry_${_producer}_object>
        $<TARGET_OBJECTS:entry_${_host}_object>
        $<TARGET_OBJECTS:entry_port_object>)
    set_target_properties(entry_link_${_pair} PROPERTIES LINKER_LANGUAGE C)
endforeach()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME test_jce_fixed_entry_links COMMAND "${Python3_EXECUTABLE}"
    "${_entry_fixture}/link_controls.py" "${CMAKE_BINARY_DIR}")
jce_set_test_kind(test_jce_fixed_entry_links contract)
set_tests_properties(test_jce_fixed_entry_links PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
set_property(TEST test_jce_fixed_entry_links APPEND PROPERTY LABELS application fixed-entry link-contract cpu)
if(TARGET jce_tests)
    jce_test_build_dependencies(entry_new_object entry_legacy_object entry_port_object
        entry_current_host_object entry_legacy_host_object)
endif()
