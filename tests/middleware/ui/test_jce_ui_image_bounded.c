/* Exact image/texture owners + real metadata/CPU decode. SDL auto-decode and
 * cooked pixel reads are counted ports; no renderer or GPU is initialized. */
#include "unity.h"
#include <jce/renderer/jce_image.h>
#include <jce/renderer/jce_texture.h>
#include <jce/os/core/jce_alloc.h>
#include <SDL3/SDL.h>
#include <SDL3_image/SDL_image.h>
#include "resource/jce_asset_reader.h"
#include "resource/jce_asset_writer_internal.h"
#include <string.h>
#include <limits.h>
static unsigned auto_decodes,pixel_reads;
static SDL_Surface *SDLCALL observed_load(SDL_IOStream *stream,bool closeio)
{ ++auto_decodes; return IMG_Load_IO(stream,closeio); }
static size_t observed_chunk(const JceAssetView *view,const JceAssetChunkEntry *entry,
    void *out,size_t cap)
{
    if(entry->chunk_type==JCEASSET_CHUNK_TEX_PIXELS)++pixel_reads;
    return jce_asset_chunk_data(view,entry,out,cap);
}
#define IMG_Load_IO observed_load
#ifndef JCE_UI_IMAGE_OWNER
#define JCE_UI_IMAGE_OWNER "renderer/jce_image.c"
#endif
#include JCE_UI_IMAGE_OWNER
#undef IMG_Load_IO
#undef LOG_TAG
#define jce_asset_chunk_data observed_chunk
#ifndef JCE_UI_TEXTURE_OWNER
#define JCE_UI_TEXTURE_OWNER "renderer/jce_texture.c"
#endif
#include JCE_UI_TEXTURE_OWNER
#undef jce_asset_chunk_data
static const uint8_t tga[]={0,0,2,0,0,0,0,0,0,0,0,0,2,0,2,0,24,0,
    255,0,0,255,255,255,0,0,255,0,255,0};
void setUp(void) { auto_decodes=pixel_reads=0; }
void tearDown(void) {}
static void test_raw_budget_precedes_actual_decoder_and_keeps_legacy_pixels(void)
{
    int w=99,h=98;
    uint8_t *bad=jce_image_load_rgba8_from_memory_bounded(tga,sizeof tga,1,4,&w,&h);
    if(bad)jce_image_free_rgba8(bad);
    TEST_ASSERT_NULL(bad);TEST_ASSERT_EQUAL_UINT(0,auto_decodes);
    TEST_ASSERT_EQUAL_INT(99,w);TEST_ASSERT_EQUAL_INT(98,h);
    TEST_ASSERT_NULL(jce_image_load_rgba8_from_memory_bounded(tga,sizeof tga,2,3,&w,&h));
    TEST_ASSERT_EQUAL_UINT(0,auto_decodes);
    int aw=0,ah=0,bw=0,bh=0;
    uint8_t *a=jce_image_load_rgba8_from_memory(tga,sizeof tga,&aw,&ah);
    uint8_t *b=jce_image_load_rgba8_from_memory_bounded(tga,sizeof tga,2,4,&bw,&bh);
    TEST_ASSERT_NOT_NULL(a);TEST_ASSERT_NOT_NULL(b);
    const bool equal=aw==bw && ah==bh && !memcmp(a,b,(size_t)aw*(size_t)ah*4u);
    jce_image_free_rgba8(a);jce_image_free_rgba8(b);TEST_ASSERT_TRUE(equal);
}
static void test_png_uses_real_codec_and_keeps_exact_authored_rgba(void)
{
    static const uint8_t png[]={137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,2,0,0,0,2,8,6,0,0,0,114,182,13,36,0,0,0,18,73,68,65,84,120,156,99,248,207,192,240,31,12,129,52,24,0,0,73,200,9,247,249,171,182,13,0,0,0,0,73,69,78,68,174,66,96,130};
    static const uint8_t expected[]={255,0,0,255,0,255,0,255,0,0,255,255,255,255,255,255};
    int w=0,h=0;
    uint8_t *pixels=jce_image_load_rgba8_from_memory_bounded(png,sizeof png,2,4,&w,&h);
    TEST_ASSERT_NOT_NULL(pixels);TEST_ASSERT_EQUAL_INT(2,w);TEST_ASSERT_EQUAL_INT(2,h);
    const bool same=!memcmp(pixels,expected,sizeof expected);jce_image_free_rgba8(pixels);
    TEST_ASSERT_TRUE(same);TEST_ASSERT_EQUAL_UINT(1,auto_decodes);
}
static void test_malformed_or_unprobeable_image_never_enters_decoder(void)
{
    uint8_t bad[24]={0};int w=7,h=8;
    TEST_ASSERT_NULL(jce_image_load_rgba8_from_memory_bounded(bad,sizeof bad,8,64,&w,&h));
    TEST_ASSERT_NULL(jce_image_load_rgba8_from_memory_bounded(tga,sizeof tga,0,64,&w,&h));
    TEST_ASSERT_NULL(jce_image_load_rgba8_from_memory_bounded(tga,UINT64_MAX,8,64,&w,&h));
    TEST_ASSERT_EQUAL_UINT(0,auto_decodes);TEST_ASSERT_EQUAL_INT(7,w);TEST_ASSERT_EQUAL_INT(8,h);
}
static JceAssetWriteResult cooked(uint32_t width,uint32_t height,size_t metadata_bytes)
{
    uint8_t metadata[8192]={0},pixels[64];memset(pixels,42,sizeof pixels);
    JceAssetTexInfo info={0};info.width=width;info.height=height;info.mip_count=1;
    info.format=JCEASSET_TEXFMT_RGBA8;memcpy(metadata,&info,sizeof info);
    JceAssetWriteChunk chunks[2]={{JCEASSET_CHUNK_TEX_INFO,metadata,metadata_bytes},
        {JCEASSET_CHUNK_TEX_PIXELS,pixels,sizeof pixels}};
    JceAssetWriteResult result=jce_asset_writer_build(JCEASSET_TYPE_TEXTURE,17,chunks,2,0);
    TEST_ASSERT_TRUE_MESSAGE(result.success,result.error);return result;
}
static void test_cooked_dimensions_and_metadata_limit_precede_pixel_decompression(void)
{
    JceAssetWriteResult encoded=cooked(32768,32768,sizeof(JceAssetTexInfo));
    JceTextureCpu *cpu=jce_texture_decode_cpu_mem_bounded(encoded.data,encoded.size,JCE_TEX_CLAMP,4096,16u*1024u*1024u);
    if(cpu)jce_texture_cpu_free(cpu);jce_free(encoded.data);
    TEST_ASSERT_NULL(cpu);TEST_ASSERT_EQUAL_UINT(0,pixel_reads);
    encoded=cooked(4,4,8192);cpu=jce_texture_decode_cpu_mem_bounded(encoded.data,encoded.size,JCE_TEX_CLAMP,4,16);
    if(cpu)jce_texture_cpu_free(cpu);jce_free(encoded.data);
    TEST_ASSERT_NULL(cpu);TEST_ASSERT_EQUAL_UINT(0,pixel_reads);
    encoded=cooked(4,4,sizeof(JceAssetTexInfo));
    cpu=jce_texture_decode_cpu_mem_bounded(encoded.data,encoded.size,JCE_TEX_CLAMP,4,16);
    jce_free(encoded.data);TEST_ASSERT_NOT_NULL(cpu);jce_texture_cpu_free(cpu);
    TEST_ASSERT_EQUAL_UINT(1,pixel_reads);
}
static void test_memory_texture_raw_decode_and_cancel_need_no_gpu(void)
{
    JceTextureCpu *cpu=jce_texture_decode_cpu_mem_bounded(tga,sizeof tga,JCE_TEX_CLAMP,2,4);
    TEST_ASSERT_NOT_NULL(cpu);jce_texture_cpu_free(cpu);
    TEST_ASSERT_NULL(jce_texture_decode_cpu_mem_bounded(tga,sizeof tga,JCE_TEX_CLAMP,1,4));
    TEST_ASSERT_NULL(jce_texture_decode_cpu_mem_bounded(tga,sizeof tga,JCE_TEX_CLAMP,2,UINT64_MAX));
}
int main(void)
{
    UNITY_BEGIN();RUN_TEST(test_raw_budget_precedes_actual_decoder_and_keeps_legacy_pixels);
    RUN_TEST(test_png_uses_real_codec_and_keeps_exact_authored_rgba);
    RUN_TEST(test_malformed_or_unprobeable_image_never_enters_decoder);
    RUN_TEST(test_cooked_dimensions_and_metadata_limit_precede_pixel_decompression);
    RUN_TEST(test_memory_texture_raw_decode_and_cancel_need_no_gpu);return UNITY_END();
}
