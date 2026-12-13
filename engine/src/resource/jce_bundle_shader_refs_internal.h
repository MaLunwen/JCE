/* Private availability-aware shader dependencies; public scanner ABI stays unchanged. */
#ifndef JCE_BUNDLE_SHADER_REFS_INTERNAL_H
#define JCE_BUNDLE_SHADER_REFS_INTERNAL_H
#include <jce/resource/jce_bundle_deps.h>
/* profile is NULL for the exact address supplied by the author. */
typedef bool (*JceBundleShaderReadableFn)(const char *path, const char *profile, void *user);
bool jce_bundle_shader_profile_selected(const char *profile, int target);
bool jce_bundle_deps_parse_target_document(const char *json, size_t length,
    JceBundleDependencyDocument *out, int target);
bool jce_bundle_deps_scan_resolved(const char *json, size_t length,
    JceBundleDepList *out, JceBundleShaderReadableFn readable, void *user);
bool jce_bundle_deps_scan_file_resolved(const char *path, JceBundleDepList *out,
    JceBundleShaderReadableFn readable, void *user);
#endif
