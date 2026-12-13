# Stage a private Apple Vulkan renderer from the pinned, unmodified bgfx sources.
# The caller stages jce_apple_vulkan_libraries.h beside these two files and
# compiles the staged amalgamation. No Vulkan SDK or link-time loader required.
include_guard(GLOBAL)

function(_jce_apple_vk_span variable first past replacement)
    string(FIND "${${variable}}" "${first}" start)
    if(start LESS 0)
        message(FATAL_ERROR "Requalify Apple Vulkan source anchors: ${first}")
    endif()
    string(SUBSTRING "${${variable}}" ${start} -1 tail)
    string(FIND "${tail}" "${past}" finish)
    if(finish LESS 1)
        message(FATAL_ERROR "Requalify Apple Vulkan source anchors: ${first}")
    endif()
    string(SUBSTRING "${${variable}}" 0 ${start} prefix)
    string(SUBSTRING "${tail}" ${finish} -1 suffix)
    set(${variable} "${prefix}${replacement}${suffix}" PARENT_SCOPE)
endfunction()

function(jce_bgfx_apple_vulkan src out)
    file(REAL_PATH "${src}" source_dir)
    file(REAL_PATH "${out}" output_dir)
    cmake_path(IS_PREFIX source_dir "${output_dir}" NORMALIZE in_source)
    if(in_source)
        message(FATAL_ERROR "Apple Vulkan provider requires a separate build directory")
    endif()
    set(sha_cpp 5e6fdfd68fa6de7fda31b69dd2ddc404513657f11380537656a826635563adb9)
    set(sha_h 7394658aa6585afd6ec9c4d402e2b25899921b65d3f8dde8264f00fcbf447ec1)
    foreach(ext cpp h)
        set(input "${src}/renderer_vk.${ext}")
        file(SHA256 "${input}" actual)
        if(NOT actual STREQUAL sha_${ext})
            message(FATAL_ERROR "Requalify the Apple Vulkan provider for ${input}")
        endif()
        if(NOT CMAKE_SCRIPT_MODE_FILE)
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
        endif()
        file(READ "${input}" ${ext})
    endforeach()

    # vulkan-local/vulkan_metal.h declares CAMetalLayer in ObjC++ and
    # supplies an opaque C++ alias. SDL owns the view and its backing layer.
    string(REPLACE "BX_PLATFORM_OSX" "BX_PLATFORM_OSX || BX_PLATFORM_IOS" h "${h}")
    string(REPLACE "VK_USE_PLATFORM_MACOS_MVK" "VK_USE_PLATFORM_METAL_EXT" h "${h}")
    string(REPLACE "VK_IMPORT_INSTANCE_MACOS" "VK_IMPORT_INSTANCE_METAL" h "${h}")
    string(REPLACE "VK_MVK_macos_surface" "VK_EXT_metal_surface" h "${h}")
    string(REPLACE "vkCreateMacOSSurfaceMVK" "vkCreateMetalSurfaceEXT" h "${h}")
    _jce_apple_vk_span(cpp "#if BX_PLATFORM_OSX\n" "namespace bgfx { namespace vk"
        "#include \"jce_apple_vulkan_libraries.h\"\n\n")
    _jce_apple_vk_span(cpp "#elif BX_PLATFORM_OSX\n\t\t{" "#elif BX_PLATFORM_NX" [=[
#elif BX_PLATFORM_OSX || BX_PLATFORM_IOS
        if (NULL != vkCreateMetalSurfaceEXT && NULL != m_nwh)
        {
            VkMetalSurfaceCreateInfoEXT sci = {};
            sci.sType = VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT;
#if defined(__OBJC__)
            sci.pLayer = (__bridge CAMetalLayer*)m_nwh;
#else
            sci.pLayer = static_cast<const CAMetalLayer*>(m_nwh);
#endif
            result = vkCreateMetalSurfaceEXT(instance, &sci, allocatorCb, &m_surface);
        }
]=])

    # Keep trying libraries until all required exports come from one handle.
    # The optional vkEnumerateInstanceVersion remains optional for Vulkan 1.0.
    _jce_apple_vk_span(cpp "m_vulkan1Dll = bx::dlopen(" "s_layer[Layer::VK_LAYER_LUNARG_standard_validation].m_device.m_initialize" [=[
{
                static const char* const libraries[] = {
#if BX_PLATFORM_IOS
                    JCE_APPLE_VULKAN_MOBILE_LIBRARIES
#else
                    JCE_APPLE_VULKAN_DESKTOP_LIBRARIES
#endif
                };
                for (const char* name : libraries)
                {
                    void* candidate = bx::dlopen(name);
                    if (NULL == candidate) continue;
                    imported = true;
#define VK_IMPORT_FUNC(_optional, _func)                         \
    _func = (PFN_##_func)bx::dlsym(candidate, #_func);            \
    imported &= _optional || NULL != _func
                    VK_IMPORT
#undef VK_IMPORT_FUNC
                    if (imported)
                    {
                        m_vulkan1Dll = candidate;
                        break;
                    }
                    bx::dlclose(candidate);
                }
                if (NULL == m_vulkan1Dll)
                {
                    BX_TRACE("Init error: no complete Apple Vulkan loader.");
                    goto error;
                }
            }
            errorState = ErrorState::LoadedVulkan1;

            {
                // An earlier loader or device may have advertised other extensions.
                for (Extension& ext : s_extension)
                {
                    ext.m_instanceExt = false;
                    ext.m_supported = false;
                }
                for (Layer& layer : s_layer)
                {
                    layer.m_instance.m_supported = false;
                    layer.m_device.m_supported = false;
                }
                ]=])

    # bgfx already distinguishes instance and per-device extension lists.
    # Register portability extensions there so each is enabled exactly when
    # advertised, including the loader-free MoltenVK case with no enumeration.
    string(REPLACE "#\telif BX_PLATFORM_OSX" "#\telif BX_PLATFORM_OSX || BX_PLATFORM_IOS" cpp "${cpp}")
    string(REPLACE "MVK_macos_surface,"
        "EXT_metal_surface,\n            KHR_portability_enumeration,\n            KHR_portability_subset,"
        cpp "${cpp}")
    string(REPLACE "{ VK_MVK_MACOS_SURFACE_EXTENSION_NAME," [=[{ VK_EXT_METAL_SURFACE_EXTENSION_NAME, 1, false, false, true, Layer::Count },
        { VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME, 1, false, false, true, Layer::Count },
        { VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME,]=] cpp "${cpp}")
    string(REPLACE "dumpExtensions(VK_NULL_HANDLE, s_extension);" [=[dumpExtensions(VK_NULL_HANDLE, s_extension);
                if (!headless && !s_extension[Extension::EXT_metal_surface].m_supported)
                {
                    BX_TRACE("Init error: missing VK_EXT_metal_surface.");
                    goto error;
                }]=] cpp "${cpp}")
    string(REPLACE "BX_ENABLED(BX_PLATFORM_OSX) ? VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR"
        "s_extension[Extension::KHR_portability_enumeration].m_supported ? VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR"
        cpp "${cpp}")
    _jce_apple_vk_span(cpp "if (BX_ENABLED(BX_PLATFORM_OSX) )"
        "for (uint32_t ii = 0; ii < Extension::Count; ++ii)" "")
    # A loader may expose no presentable physical devices. Never index slot 0
    # when either enumeration returned an empty list.
    string(REPLACE "if (VK_SUCCESS != result)\n\t\t\t\t{\n\t\t\t\t\tBX_TRACE(\"Init error: vkEnumeratePhysicalDevices"
        "if (VK_SUCCESS != result || 0 == numPhysicalDevices)\n\t\t\t\t{\n\t\t\t\t\tBX_TRACE(\"Init error: vkEnumeratePhysicalDevices"
        cpp "${cpp}")
    # Same MSAA encoding and selected-device trace as the Windows provider.
    string(REPLACE "(uint64_t(samplerIndex + 1) << BGFX_TEXTURE_RT_MSAA_SHIFT) | BGFX_TEXTURE_RT |"
        "(uint64_t(samplerIndex + 1) << BGFX_TEXTURE_RT_MSAA_SHIFT) |" cpp "${cpp}")
    string(REPLACE "g_internalData.context = m_device;" [=[g_internalData.context = m_device;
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
            }]=] cpp "${cpp}")
    file(CONFIGURE OUTPUT "${out}/renderer_vk.h" CONTENT "@h@" @ONLY)
    file(CONFIGURE OUTPUT "${out}/renderer_vk.cpp" CONTENT "@cpp@" @ONLY)
endfunction()
