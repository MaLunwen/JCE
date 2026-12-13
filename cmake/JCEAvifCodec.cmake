# The 1.3.0 recipe passes ON for installed codecs. Upstream expects SYSTEM.
# Preserve disabled and explicit selectors, including the AOM decode policy.
if(PROJECT_NAME STREQUAL "libavif" AND PROJECT_VERSION VERSION_EQUAL "1.3.0")
    foreach(_codec IN ITEMS AOM DAV1D)
        if(AVIF_CODEC_${_codec} STREQUAL "ON")
            set(AVIF_CODEC_${_codec} SYSTEM CACHE STRING "Use the existing dependency" FORCE)
        endif()
    endforeach()
    unset(_codec)
endif()
