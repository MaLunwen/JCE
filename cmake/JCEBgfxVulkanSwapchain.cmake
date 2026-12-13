# Stage the pinned Windows provider in the build tree. The original sources
# remain immutable. A successful device reports once on its render thread,
# including in release builds where BX_TRACE is compiled out.
include_guard(GLOBAL)
if(NOT PROJECT_NAME STREQUAL "bgfx")
    return()
endif()

function(jce_bgfx_stage_renderer src out backend expected_hash)
    set(input "${src}/renderer_${backend}.cpp")
    file(SHA256 "${input}" hash)
    if(NOT hash STREQUAL expected_hash)
        message(FATAL_ERROR "Requalify the Windows device observation for ${input}")
    endif()
    file(READ "${input}" implementation)
    if(backend STREQUAL "vk")
        # BGFX_TEXTURE_RT aliases encoded sample count 1 in this field.
        string(REPLACE "(uint64_t(samplerIndex + 1) << BGFX_TEXTURE_RT_MSAA_SHIFT) | BGFX_TEXTURE_RT |"
                       "(uint64_t(samplerIndex + 1) << BGFX_TEXTURE_RT_MSAA_SHIFT) |"
                       corrected "${implementation}")
        if(implementation STREQUAL corrected)
            message(FATAL_ERROR "Expected swapchain MSAA operand missing")
        endif()
        set(implementation "${corrected}")
        # Report only the selected physical device and the API passed to the
        # successful vkCreateInstance. Enumerated candidates are not evidence.
        set(observe [=[
            {
                const uint32_t physical = m_deviceProperties.apiVersion;
                const uint32_t instance = m_instanceApiVersion;
                if (NULL == m_externalDevice
                &&  0 == VK_API_VERSION_VARIANT(physical) && 0 == VK_API_VERSION_VARIANT(instance)
                &&  0 != VK_API_VERSION_MAJOR(physical) && 0 != VK_API_VERSION_MAJOR(instance))
                {
                    bgfx::trace(__FILE__, uint16_t(__LINE__),
                        "JCE device: vulkan device=%u.%u.%u instance=%u.%u.%u",
                        VK_API_VERSION_MAJOR(physical), VK_API_VERSION_MINOR(physical), VK_API_VERSION_PATCH(physical),
                        VK_API_VERSION_MAJOR(instance), VK_API_VERSION_MINOR(instance), VK_API_VERSION_PATCH(instance));
                }
            }
]=])
    else()
        # The pinned D3D11 provider stores the returned FL. D3D12 tries levels
        # in descending order and retains the successful creation request.
        # External D3D12 devices leave this field at zero.
        set(observe [=[
            if (0 != m_featureLevel)
            {
                bgfx::trace(__FILE__, uint16_t(__LINE__), "JCE device: BACKEND fl=%u.%u",
                    (uint32_t(m_featureLevel) >> 12) & 15u, (uint32_t(m_featureLevel) >> 8) & 15u);
            }
]=])
        string(REPLACE "BACKEND" "${backend}" observe "${observe}")
    endif()
    set(anchor "g_internalData.context = m_device;")
    string(REPLACE "${anchor}" "${anchor}\n${observe}" staged "${implementation}")
    if(staged STREQUAL implementation)
        message(FATAL_ERROR "Missing device success point in ${input}")
    endif()
    file(CONFIGURE OUTPUT "${out}/renderer_${backend}.cpp" CONTENT "@staged@" @ONLY)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
endfunction()

function(jce_bgfx_vulkan_swapchain)
    get_target_property(sources bgfx SOURCES)
    set(unity_sources ${sources})
    list(FILTER unity_sources INCLUDE REGEX "/src/amalgamated[.]cpp$")
    list(LENGTH unity_sources count)
    if(NOT count EQUAL 1 OR NOT BGFX_AMALGAMATED)
        message(FATAL_ERROR "Unsupported bgfx source layout for the Windows provider")
    endif()
    list(GET unity_sources 0 unity)
    get_filename_component(src "${unity}" DIRECTORY)
    file(SHA256 "${unity}" unity_hash)
    if(NOT unity_hash STREQUAL "97a12e67dcd85d151ea860bcce210bcca77428d6ceaabfc8f28cafd30e3bb7e9")
        message(FATAL_ERROR "Requalify the Windows provider against the new bgfx sources")
    endif()
    set(out "${CMAKE_BINARY_DIR}/jce-bgfx-vulkan")
    file(MAKE_DIRECTORY "${out}")
    configure_file("${unity}" "${out}/amalgamated.cpp" COPYONLY)
    jce_bgfx_stage_renderer("${src}" "${out}" vk
        5e6fdfd68fa6de7fda31b69dd2ddc404513657f11380537656a826635563adb9)
    jce_bgfx_stage_renderer("${src}" "${out}" d3d11
        fc710b94a0df55085c130799b7dccd87c22383e7b39efd2b834f17b455b5a18d)
    jce_bgfx_stage_renderer("${src}" "${out}" d3d12
        44b30c67068d7387652b36e67ba32676a122166d0b7efe5d891ace64c0591e01)
    list(REMOVE_ITEM sources "${unity}")
    set_property(TARGET bgfx PROPERTY SOURCES "${sources};${out}/amalgamated.cpp")
    target_include_directories(bgfx PRIVATE "${src}")
endfunction()

cmake_language(DEFER CALL jce_bgfx_vulkan_swapchain)
