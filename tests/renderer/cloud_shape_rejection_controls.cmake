# Whole CPU owners, not a copied density/shadow algorithm. The reference moves
# the actual height calculation back and removes only the new empty-range gate.
set(_csr_root "${CMAKE_SOURCE_DIR}/engine/src/renderer")
set(_csr_noise "${_csr_root}/jce_cloud_noise.c")
set(_csr_shadow "${_csr_root}/jce_cloud_shadow.c")
set(_csr_noise_header "${_csr_root}/jce_cloud_noise.h")
set(_csr_shadow_header "${_csr_root}/jce_cloud_shadow.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${_csr_noise}" "${_csr_shadow}" "${_csr_noise_header}" "${_csr_shadow_header}")
file(READ "${_csr_noise}" _csr_current)
file(READ "${_csr_shadow}" _csr_shadow_source)
file(READ "${_csr_noise_header}" _csr_declarations)
file(READ "${_csr_shadow_header}" _csr_shadow_declarations)
string(APPEND _csr_declarations "${_csr_shadow_declarations}")
set(_csr_gradient "    grad = jce_cloud_height_gradient(height01, cloud_type, sp->anvil_bias);\n")
set(_csr_work "    pw = cloud_perlin_worley_uvw(sp, u, shape_v, w);\n")
set(_csr_gate [=[    grad = jce_cloud_height_gradient(height01, cloud_type, sp->anvil_bias);
    /* The base noise is clamped to [0,1], so pw * grad cannot exceed grad.
     * At or below the coverage cutoff the existing remap must return zero.
     * Skip only that exact empty range, retaining the empty optical gain. */
    if (grad <= 1.0f - coverage) {
        return 0.0f;
    }

]=])
foreach(_csr_wire IN ITEMS gradient work gate)
    string(FIND "${_csr_current}" "${_csr_${_csr_wire}}" _csr_first)
    string(FIND "${_csr_current}" "${_csr_${_csr_wire}}" _csr_last REVERSE)
    if(_csr_first LESS 0 OR NOT _csr_first EQUAL _csr_last)
        message(FATAL_ERROR "Cloud rejection control requires one actual ${_csr_wire} wire")
    endif()
endforeach()
string(REPLACE "${_csr_gate}" "" _csr_old_fullwork "${_csr_current}")
string(REPLACE "${_csr_work}" "${_csr_work}${_csr_gradient}"
    _csr_old_fullwork "${_csr_old_fullwork}")
string(REPLACE "if (grad <= 1.0f - coverage)"
    "if (grad <= 1.0f - coverage + 0.0001f)" _csr_wide_cutoff "${_csr_current}")
if(_csr_old_fullwork STREQUAL _csr_current OR _csr_wide_cutoff STREQUAL _csr_current)
    message(FATAL_ERROR "Cloud rejection controls did not change the actual gate")
endif()

# Namespace only public function symbols; type declarations and complete
# implementation bodies stay unchanged. Each variant is its own translation unit.
string(REGEX MATCHALL "(void|float|bool|uint32_t)[ \t\r\n]+jce_cloud_[A-Za-z0-9_]+[ \t\r\n]*\\("
    _csr_prototypes "${_csr_declarations}")
set(_csr_functions)
foreach(_csr_prototype IN LISTS _csr_prototypes)
    string(REGEX MATCH "jce_cloud_[A-Za-z0-9_]+" _csr_function "${_csr_prototype}")
    list(APPEND _csr_functions "${_csr_function}")
endforeach()
list(REMOVE_DUPLICATES _csr_functions)
foreach(_csr_required IN ITEMS jce_cloud_density jce_cloud_noise_bake
        jce_cloud_shape_bake_atlas_controlled jce_cloud_shadow_bake_rows)
    if(NOT _csr_required IN_LIST _csr_functions)
        message(FATAL_ERROR "Cloud fixture is missing declaration ${_csr_required}")
    endif()
endforeach()

foreach(_csr_variant IN ITEMS current old_fullwork wide_cutoff reference)
    set(_csr_selected "${_csr_${_csr_variant}}")
    set(_csr_prefix "")
    set(_csr_getter jce_cloud_shape_test_current)
    if(_csr_variant STREQUAL "reference")
        set(_csr_selected "${_csr_old_fullwork}")
        set(_csr_prefix "reference_")
        set(_csr_getter jce_cloud_shape_test_reference)
    endif()
    set(_csr_wrapper "")
    foreach(_csr_function IN LISTS _csr_functions)
        if(NOT _csr_prefix STREQUAL "")
            string(APPEND _csr_wrapper "#define ${_csr_function} ${_csr_prefix}${_csr_function}\n")
        endif()
    endforeach()
    string(APPEND _csr_wrapper [=[#include "cloud_shape_rejection_fixture.h"
static uint64_t cloud_test_calls;
static bool cloud_test_override;
static float cloud_test_value;
static float cloud_test_base(const JceCloudNoiseParams *, float, float, float);
]=])
    # The counted port transparently forwards the real base field by default.
    # Only explicit boundary tests supply one of its valid [0,1] return values.
    string(REPLACE "${_csr_work}" "    pw = cloud_test_base(sp, u, shape_v, w);\n"
        _csr_counted "${_csr_selected}")
    string(APPEND _csr_wrapper "${_csr_counted}\n${_csr_shadow_source}\n")
    string(APPEND _csr_wrapper [=[
static float cloud_test_base(const JceCloudNoiseParams *p, float u, float v, float w)
{
    ++cloud_test_calls;
    return cloud_test_override ? cloud_test_value : cloud_perlin_worley_uvw(p, u, v, w);
}
static void cloud_test_reset(void) { cloud_test_calls = 0u; }
static uint64_t cloud_test_count(void) { return cloud_test_calls; }
static void cloud_test_port(bool enabled, float value)
{
    cloud_test_override = enabled;
    cloud_test_value = value;
}
]=])
    string(APPEND _csr_wrapper "const JceCloudShapeTestOwner *${_csr_getter}(void)\n{\n")
    string(APPEND _csr_wrapper [=[    static const JceCloudShapeTestOwner owner = {
        cloud_shape_uvw, jce_cloud_density, jce_cloud_density_prepared,
        jce_cloud_density_weather, jce_cloud_noise_bake,
        jce_cloud_noise_bake_atlas_controlled, jce_cloud_shape_bake_atlas_controlled,
        jce_cloud_shadow_bake, jce_cloud_shadow_bake_rows,
        cloud_test_reset, cloud_test_count, cloud_test_port
    };
    return &owner;
}
]=])
    set(_csr_path "${CMAKE_CURRENT_BINARY_DIR}/cloud-shape-rejection/${_csr_variant}.c")
    jce_test_write_if_changed("${_csr_path}" "${_csr_wrapper}")
    set(_csr_${_csr_variant}_path "${_csr_path}")
endforeach()
foreach(_csr_variant IN ITEMS current old_fullwork wide_cutoff)
    set(_csr_target test_jce_cloud_shape_rejection)
    set(_csr_kind unit)
    if(NOT _csr_variant STREQUAL "current")
        string(APPEND _csr_target "_${_csr_variant}")
        set(_csr_kind contract)
    endif()
    jce_add_unit_test(${_csr_target} KIND ${_csr_kind}
        SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/test_jce_cloud_shape_rejection.c"
                "${_csr_${_csr_variant}_path}" "${_csr_reference_path}"
        LINK jce_core)
    target_include_directories(${_csr_target} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_SOURCE_DIR}/engine/src"
        "${_csr_root}")
    if(_csr_kind STREQUAL "contract")
        set_tests_properties(${_csr_target} PROPERTIES WILL_FAIL TRUE)
    endif()
endforeach()
foreach(_csr_variable IN ITEMS root noise shadow noise_header shadow_header current
        shadow_source declarations shadow_declarations gradient work gate wire first last
        old_fullwork wide_cutoff prototypes functions prototype function required variant
        selected prefix getter wrapper counted path current_path old_fullwork_path
        wide_cutoff_path reference_path target kind)
    unset(_csr_${_csr_variable})
endforeach()
unset(_csr_variable)
