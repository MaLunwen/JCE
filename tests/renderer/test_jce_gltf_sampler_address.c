/* Current material extraction + real cgltf parser/model pool/texture upload.
 * Encoded-image decode, cooked branch, registry and GPU calls are typed ports.
 * No image codec, complete model geometry, native sampler or pixel claim. */
#include <unity.h>
#include <cgltf.h>
#include <bgfx/c99/bgfx.h>
#include <SDL3/SDL.h>
#include <jce/os/core/jce_alloc.h>
#include <jce/os/core/jce_filesystem.h>
#include <jce/os/core/jce_json.h>
#include <jce/os/core/jce_log.h>
#include <jce/renderer/jce_texture.h>
#include <jce/renderer/jce_pbr_material.h>
#include <jce/renderer/jce_renderer_caps.h>
#include "os/core/jce_memory.h"
#include "renderer/jce_model_texture_pool.h"
#include "renderer/jce_texture_mips.h"
#include "renderer/jce_texture_sampler_mode.h"
#include "renderer/jce_texture_diagnostics_internal.h"
#include "renderer/jce_upload_metrics.h"
#include <stdio.h>
#include <string.h>

#include JCE_TEST_GLTF_ADDRESS_TYPES
static int8_t s_aniso_override;
static int s_colour_space_linear;
static JceGpuTier selected_tier;
static unsigned decode_calls, cpu_frees, creates, destroys, cap_queries;
static bool decode_fail, create_fail;
static JceTextureCpu *live_cpu[32];
static struct { uint64_t flags; uint32_t w,h; bool mips,live; int mode; } gpu[32];
static bgfx_memory_t copied;
static cgltf_data *parsed;
static JceModelTexturePool *pool;
static JceModelMatCpu *materials;
static uint32_t material_count;
static uint8_t encoded_image[4] = {0x12,0x34,0x56,0x78};

static JceGpuTier controlled_tier(void) { return selected_tier; }
#define jce_renderer_get_tier controlled_tier
#include JCE_TEST_GLTF_ADDRESS_FLAGS
#undef jce_renderer_get_tier

static JceRenderRecommendation controlled_recommendation(void)
{
    JceRenderRecommendation r = {0}; r.max_texture_size=256; ++cap_queries; return r;
}
static const bgfx_memory_t *controlled_copy(const void *data,uint32_t size)
{
    copied.data=(uint8_t *)data; copied.size=size; return &copied;
}
static bgfx_texture_handle_t controlled_create(uint16_t w,uint16_t h,bool mips,
    uint16_t layers,bgfx_texture_format_t format,uint64_t flags,const bgfx_memory_t *data,uint64_t external)
{
    (void)external; TEST_ASSERT_TRUE(creates<32); TEST_ASSERT_EQUAL_UINT16(1,layers);
    TEST_ASSERT_EQUAL_INT(BGFX_TEXTURE_FORMAT_RGBA8,format); TEST_ASSERT_EQUAL_PTR(&copied,data);
    const unsigned n=creates++; gpu[n].flags=flags;gpu[n].w=w;gpu[n].h=h;gpu[n].mips=mips;
    gpu[n].live=!create_fail; return (bgfx_texture_handle_t){create_fail?UINT16_MAX:(uint16_t)n};
}
static void registry_add(uint16_t idx,uint32_t w,uint32_t h,uint8_t mips,uint8_t format)
{
    (void)format; TEST_ASSERT_TRUE(idx<creates);TEST_ASSERT_EQUAL_UINT32(gpu[idx].w,w);
    TEST_ASSERT_EQUAL_UINT32(gpu[idx].h,h);TEST_ASSERT_EQUAL_UINT8(full_mip_count(w,h),mips);
}
static void registry_opt_in_streaming(uint16_t idx,uint32_t w,uint32_t h,const void *pixels,int mode)
{
    (void)w;(void)h;TEST_ASSERT_NOT_NULL(pixels);TEST_ASSERT_TRUE(idx<creates);gpu[idx].mode=mode;
}
void jce_upload_metrics_record(JceUploadPayloadKind kind,uint64_t bytes,bool admitted)
{ (void)bytes;(void)admitted;TEST_ASSERT_EQUAL_INT(JCE_UPLOAD_TEXTURE_CREATE,kind); }
static JceTexture texture_from_cooked_request(const JceAssetTexInfo *info,
    const void *pixels,size_t size,int mode,JceTextureRequestIdentity identity)
{
    (void)info;(void)pixels;(void)size;(void)mode;(void)identity;
    TEST_FAIL_MESSAGE("This raw-image address fixture must not reach cooked upload");return JCE_TEXTURE_INVALID;
}
static void counted_free(void *p)
{
    for(unsigned i=0;i<32;++i)if(p&&p==live_cpu[i]){live_cpu[i]=NULL;++cpu_frees;break;}
    jce_free(p);
}
#undef JCE_FREE
#define JCE_FREE(p) counted_free(p)
#define jce_renderer_get_recommendation controlled_recommendation
#define bgfx_copy controlled_copy
#define bgfx_create_texture_2d controlled_create
#include JCE_TEST_GLTF_ADDRESS_UPLOAD
#undef bgfx_create_texture_2d
#undef bgfx_copy
#undef jce_renderer_get_recommendation
#undef JCE_FREE
#define JCE_FREE(p) jce_free(p)

/* Only the encoded image/codec boundary is replaced; the actual loader chooses
 * mode, the actual pool caches it and the actual upload produces backend flags. */
JceTextureCpu *jce_texture_decode_cpu_mem(const void *bytes,size_t size,int mode)
{
    TEST_ASSERT_EQUAL_UINT32(4,size);TEST_ASSERT_EQUAL_MEMORY(encoded_image,bytes,4);
    TEST_ASSERT_TRUE(decode_calls<32);unsigned n=decode_calls++;
    if(decode_fail)return NULL;
    JceTextureCpu *c=JCE_CALLOC(1,sizeof(*c));TEST_ASSERT_NOT_NULL(c);live_cpu[n]=c;
    c->sampler_mode=mode;c->rgba8_w=512;c->rgba8_h=8;
    TEST_ASSERT_TRUE(jce_texture_mip_bytes(512,8,&c->pixel_bytes));
    c->pixels=JCE_MALLOC(c->pixel_bytes);TEST_ASSERT_NOT_NULL(c->pixels);
    memset(c->pixels,0x5a,c->pixel_bytes);c->rgba8=c->pixels;return c;
}
JceTextureCpu *jce_texture_decode_cpu(const JcePakArchive *pak,const char *path,int mode)
{ (void)pak;(void)path;(void)mode;TEST_FAIL_MESSAGE("Embedded fixture must not use path decode");return NULL; }
JcePbrMaterial jce_pbr_material_default(void)
{
    JcePbrMaterial m={0};m.albedo_map=m.metallic_roughness_map=m.normal_map=m.ao_map=m.emissive_map=JCE_TEXTURE_INVALID;
    return m;
}
void jce_texture_destroy(JceTexture texture)
{
    if(!jce_texture_valid(texture))return;
    TEST_ASSERT_TRUE(texture.idx<creates);TEST_ASSERT_TRUE(gpu[texture.idx].live);
    gpu[texture.idx].live=false;++destroys;
}
void jce_texture_get_size(JceTexture texture,uint32_t *w,uint32_t *h)
{
    TEST_ASSERT_TRUE(texture.idx<creates);TEST_ASSERT_TRUE(gpu[texture.idx].live);
    *w=gpu[texture.idx].w;*h=gpu[texture.idx].h;
}
#define LOG_TAG "gltf_sampler_address"
#include JCE_TEST_GLTF_ADDRESS_MATERIALS

static void import_materials(const char *json_materials)
{
    char json[16384];
    const int n=snprintf(json,sizeof json,
        "{\"asset\":{\"version\":\"2.0\"},\"buffers\":[{\"byteLength\":4}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteLength\":4}],\"images\":[{\"bufferView\":0,\"mimeType\":\"image/png\"}],"
        "\"samplers\":[{\"wrapS\":10497,\"wrapT\":10497},{\"wrapS\":33071,\"wrapT\":33071},"
        "{\"wrapS\":33071,\"wrapT\":10497},{\"wrapS\":33648,\"wrapT\":33071},"
        "{\"wrapS\":33071,\"wrapT\":33648},{\"wrapS\":33648,\"wrapT\":33648}],"
        "\"textures\":[{\"source\":0},{\"source\":0,\"sampler\":0},{\"source\":0,\"sampler\":1},"
        "{\"source\":0,\"sampler\":2},{\"source\":0,\"sampler\":3},{\"source\":0,\"sampler\":4},"
        "{\"source\":0,\"sampler\":5}],\"materials\":[%s]}",json_materials);
    TEST_ASSERT_TRUE(n>0&&(size_t)n<sizeof json);
    cgltf_options options={0};TEST_ASSERT_EQUAL_INT(cgltf_result_success,cgltf_parse(&options,json,(size_t)n,&parsed));
    TEST_ASSERT_NOT_NULL(parsed);TEST_ASSERT_EQUAL_UINT32(1,parsed->buffers_count);
    /* Borrowed encoded bytes; clear before cgltf_free, never transfer ownership. */
    parsed->buffers[0].data=encoded_image;pool=jce_model_texture_pool_create();TEST_ASSERT_NOT_NULL(pool);
    materials=extract_materials_cpu(NULL,"fixture/model.glb",parsed,&material_count,pool);TEST_ASSERT_NOT_NULL(materials);
}
static void retire_pool(void) {jce_model_texture_pool_destroy(pool);pool=NULL;}
void setUp(void)
{
    decode_calls=cpu_frees=creates=destroys=cap_queries=0;decode_fail=create_fail=false;
    memset(live_cpu,0,sizeof live_cpu);memset(gpu,0,sizeof gpu);
    s_aniso_override=-1;s_colour_space_linear=1;selected_tier=JCE_GPU_TIER_LOW;
    parsed=NULL;pool=NULL;materials=NULL;material_count=0;
}
void tearDown(void)
{
    retire_pool();jce_free(materials);materials=NULL;
    if(parsed){parsed->buffers[0].data=NULL;cgltf_free(parsed);parsed=NULL;}
    /* Assertion failures retain cleanup, without counting it as tested owner success. */
    for(unsigned i=0;i<32;++i)if(live_cpu[i])jce_texture_cpu_free(live_cpu[i]);
}
#define ALBEDO(i) "{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":" #i "}}}"
static JceTexture uploaded(uint32_t slot)
{JceTexture t=jce_model_texture_pool_upload(pool,slot);TEST_ASSERT_TRUE(jce_texture_valid(t));return t;}
static void expect_address(JceTexture t,uint64_t u,uint64_t v,bool srgb)
{
    TEST_ASSERT_EQUAL_HEX64(u,gpu[t.idx].flags&BGFX_SAMPLER_U_MASK);
    TEST_ASSERT_EQUAL_HEX64(v,gpu[t.idx].flags&BGFX_SAMPLER_V_MASK);
    TEST_ASSERT_EQUAL_INT(srgb,(gpu[t.idx].flags&BGFX_TEXTURE_SRGB)!=0);
    /* All glTF addresses retain original material WRAP's quality policy. */
    TEST_ASSERT_EQUAL_INT(JCE_TEX_WRAP|(srgb?JCE_TEX_SRGB:0),jce_texture_sampler_policy(gpu[t.idx].mode));
    TEST_ASSERT_EQUAL_UINT32(256,gpu[t.idx].w);TEST_ASSERT_EQUAL_UINT32(4,gpu[t.idx].h);TEST_ASSERT_TRUE(gpu[t.idx].mips);
}
static void missing_and_explicit_repeat_share_original_policy(void)
{
    import_materials(ALBEDO(0) "," ALBEDO(1));TEST_ASSERT_EQUAL_UINT32(2,material_count);
    TEST_ASSERT_EQUAL_UINT32(materials[0].albedo,materials[1].albedo);TEST_ASSERT_EQUAL_UINT32(1,decode_calls);
    JceTexture a=uploaded(materials[0].albedo),b=uploaded(materials[1].albedo);TEST_ASSERT_EQUAL_UINT16(a.idx,b.idx);
    expect_address(a,0,0,true);TEST_ASSERT_EQUAL_INT(JCE_TEX_WRAP|JCE_TEX_SRGB,gpu[a.idx].mode);
    TEST_ASSERT_EQUAL_UINT32(1,creates);TEST_ASSERT_EQUAL_UINT32(1,cpu_frees);retire_pool();TEST_ASSERT_EQUAL_UINT32(1,destroys);
}
static void same_image_different_address_is_not_aliased(void)
{
    import_materials(ALBEDO(0) "," ALBEDO(2) "," ALBEDO(2));
    TEST_ASSERT_NOT_EQUAL(materials[0].albedo,materials[1].albedo);TEST_ASSERT_EQUAL_UINT32(materials[1].albedo,materials[2].albedo);
    TEST_ASSERT_EQUAL_UINT32(2,decode_calls);expect_address(uploaded(materials[0].albedo),0,0,true);
    expect_address(uploaded(materials[1].albedo),BGFX_SAMPLER_U_CLAMP,BGFX_SAMPLER_V_CLAMP,true);
    uploaded(materials[2].albedo);TEST_ASSERT_EQUAL_UINT32(2,creates);retire_pool();TEST_ASSERT_EQUAL_UINT32(2,destroys);
}
static void mixed_and_mirror_axes_preserve_material_quality(void)
{
    selected_tier=JCE_GPU_TIER_HIGH;
    import_materials(ALBEDO(3) "," ALBEDO(4) "," ALBEDO(5) "," ALBEDO(6));
    const uint64_t u[]={BGFX_SAMPLER_U_CLAMP,BGFX_SAMPLER_U_MIRROR,BGFX_SAMPLER_U_CLAMP,BGFX_SAMPLER_U_MIRROR};
    const uint64_t v[]={0,BGFX_SAMPLER_V_CLAMP,BGFX_SAMPLER_V_MIRROR,BGFX_SAMPLER_V_MIRROR};
    const uint64_t quality=sampler_flags(JCE_TEX_WRAP|JCE_TEX_SRGB)&~(uint64_t)(BGFX_SAMPLER_U_MASK|BGFX_SAMPLER_V_MASK);
    for(unsigned i=0;i<4;++i){JceTexture t=uploaded(materials[i].albedo);expect_address(t,u[i],v[i],true);
        TEST_ASSERT_EQUAL_HEX64(quality,gpu[t.idx].flags&~(uint64_t)(BGFX_SAMPLER_U_MASK|BGFX_SAMPLER_V_MASK));}
    TEST_ASSERT_EQUAL_UINT32(4,decode_calls);TEST_ASSERT_EQUAL_UINT32(4,cap_queries);
    retire_pool();TEST_ASSERT_EQUAL_UINT32(4,cpu_frees);TEST_ASSERT_EQUAL_UINT32(4,destroys);
}
static void all_five_slots_keep_address_color_space_and_sharing(void)
{
    import_materials("{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":2},\"metallicRoughnessTexture\":{\"index\":2}},"
        "\"normalTexture\":{\"index\":3},\"occlusionTexture\":{\"index\":4},\"emissiveTexture\":{\"index\":2}}");
    JceModelMatCpu *m=materials;TEST_ASSERT_EQUAL_UINT32(m->albedo,m->emissive);TEST_ASSERT_NOT_EQUAL(m->albedo,m->mr);
    expect_address(uploaded(m->albedo),BGFX_SAMPLER_U_CLAMP,BGFX_SAMPLER_V_CLAMP,true);
    expect_address(uploaded(m->mr),BGFX_SAMPLER_U_CLAMP,BGFX_SAMPLER_V_CLAMP,false);
    expect_address(uploaded(m->normal),BGFX_SAMPLER_U_CLAMP,0,false);
    expect_address(uploaded(m->ao),BGFX_SAMPLER_U_MIRROR,BGFX_SAMPLER_V_CLAMP,false);
    expect_address(uploaded(m->emissive),BGFX_SAMPLER_U_CLAMP,BGFX_SAMPLER_V_CLAMP,true);
    TEST_ASSERT_EQUAL_UINT32(4,decode_calls);TEST_ASSERT_EQUAL_UINT32(4,creates);retire_pool();TEST_ASSERT_EQUAL_UINT32(4,destroys);
}
static void cancellation_releases_unique_pending_staging_once(void)
{
    import_materials(ALBEDO(2) "," ALBEDO(2) "," ALBEDO(3));TEST_ASSERT_EQUAL_UINT32(2,decode_calls);
    retire_pool();TEST_ASSERT_EQUAL_UINT32(2,cpu_frees);TEST_ASSERT_EQUAL_UINT32(0,creates);TEST_ASSERT_EQUAL_UINT32(0,destroys);
}
static void decode_failure_is_cached_per_address_and_not_uploaded(void)
{
    decode_fail=true;import_materials(ALBEDO(2) "," ALBEDO(2) "," ALBEDO(3));TEST_ASSERT_EQUAL_UINT32(2,decode_calls);
    TEST_ASSERT_FALSE(jce_texture_valid(jce_model_texture_pool_upload(pool,materials[0].albedo)));
    TEST_ASSERT_FALSE(jce_texture_valid(jce_model_texture_pool_upload(pool,materials[2].albedo)));
    retire_pool();TEST_ASSERT_EQUAL_UINT32(0,creates);TEST_ASSERT_EQUAL_UINT32(0,cpu_frees);
}
static void failed_upload_consumes_staging_without_retry_or_gpu_owner(void)
{
    import_materials(ALBEDO(2));create_fail=true;
    TEST_ASSERT_FALSE(jce_texture_valid(jce_model_texture_pool_upload(pool,materials[0].albedo)));
    TEST_ASSERT_FALSE(jce_texture_valid(jce_model_texture_pool_upload(pool,materials[0].albedo)));
    TEST_ASSERT_EQUAL_UINT32(1,creates);TEST_ASSERT_EQUAL_UINT32(1,cpu_frees);retire_pool();TEST_ASSERT_EQUAL_UINT32(0,destroys);
}
static void legacy_modes_and_color_quality_remain_unchanged(void)
{
    selected_tier=JCE_GPU_TIER_HIGH;
    const uint64_t aniso=BGFX_SAMPLER_MIN_ANISOTROPIC|BGFX_SAMPLER_MAG_ANISOTROPIC;
    TEST_ASSERT_EQUAL_HEX64(BGFX_SAMPLER_U_CLAMP|BGFX_SAMPLER_V_CLAMP,sampler_flags(JCE_TEX_CLAMP));
    TEST_ASSERT_EQUAL_HEX64(aniso,sampler_flags(JCE_TEX_WRAP));
    TEST_ASSERT_EQUAL_HEX64(BGFX_SAMPLER_U_MIRROR|BGFX_SAMPLER_V_MIRROR|aniso,sampler_flags(JCE_TEX_MIRROR));
    TEST_ASSERT_EQUAL_HEX64(aniso|BGFX_TEXTURE_SRGB,sampler_flags(JCE_TEX_WRAP|JCE_TEX_SRGB));
    s_aniso_override=0;TEST_ASSERT_EQUAL_HEX64(BGFX_TEXTURE_SRGB,sampler_flags(JCE_TEX_WRAP|JCE_TEX_SRGB));
    s_colour_space_linear=0;TEST_ASSERT_EQUAL_HEX64(0,sampler_flags(JCE_TEX_WRAP|JCE_TEX_SRGB));
}
int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(missing_and_explicit_repeat_share_original_policy);
    RUN_TEST(same_image_different_address_is_not_aliased);
    RUN_TEST(mixed_and_mirror_axes_preserve_material_quality);
    RUN_TEST(all_five_slots_keep_address_color_space_and_sharing);
    RUN_TEST(cancellation_releases_unique_pending_staging_once);
    RUN_TEST(decode_failure_is_cached_per_address_and_not_uploaded);
    RUN_TEST(failed_upload_consumes_staging_without_retry_or_gpu_owner);
    RUN_TEST(legacy_modes_and_color_quality_remain_unchanged);
    return UNITY_END();
}
