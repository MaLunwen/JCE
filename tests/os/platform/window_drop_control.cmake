# Caller supplies the source repository root. Generated file stays in the caller's binary directory.
set(_drop_owner "${_drop_root}/engine/src/os/platform/jce_window_event.c")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_drop_owner}")
file(READ "${_drop_owner}" _drop_source)
string(REPLACE "type = JCE_EVENT_DROP_FILE;" "type = JCE_EVENT_OTHER;"
    _drop_old "${_drop_source}")
if(_drop_old STREQUAL _drop_source)
    message(FATAL_ERROR "Window drop negative requires the actual FILE mapping")
endif()
set(_drop_control "${CMAKE_CURRENT_BINARY_DIR}/jce_window_event_old_file.c")
jce_test_write_if_changed("${_drop_control}" "${_drop_old}")
