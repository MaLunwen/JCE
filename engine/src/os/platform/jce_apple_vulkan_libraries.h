/* Both the initial capability check and the staged provider use this order.
 * iOS and tvOS use signed frameworks embedded by the application. */
#ifndef JCE_APPLE_VULKAN_LIBRARIES_H
#define JCE_APPLE_VULKAN_LIBRARIES_H
#define JCE_APPLE_VULKAN_MOBILE_LIBRARIES \
    "@rpath/MoltenVK.framework/MoltenVK", \
    "@executable_path/Frameworks/MoltenVK.framework/MoltenVK"
#define JCE_APPLE_VULKAN_DESKTOP_LIBRARIES \
    JCE_APPLE_VULKAN_MOBILE_LIBRARIES, \
    "@rpath/libMoltenVK.dylib", "libMoltenVK.dylib", \
    "@rpath/libvulkan.1.dylib", "libvulkan.1.dylib"
#endif
