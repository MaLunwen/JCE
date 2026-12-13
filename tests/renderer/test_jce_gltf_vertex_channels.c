/* Actual glTF CPU geometry with no renderer context.
 * The source has no NORMAL. Four primitives expand indexed flat normals in
 * corner order 2,0,1; test that extension data follows the duplicated vertices.
 * RGB and UV2 are normalized U8 with padding; UV1 is normalized U16; RGBA is sparse.
 */
#include "renderer/jce_gltf_loader.h"
#include "unity.h"

#include <stdio.h>
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

static const char gltf[] =
    "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],"
    "\"meshes\":[{\"primitives\":["
    "{\"attributes\":{\"POSITION\":0,\"TEXCOORD_0\":1,\"TEXCOORD_1\":2,\"COLOR_0\":3,\"TEXCOORD_2\":6},\"indices\":4},"
    "{\"attributes\":{\"POSITION\":0,\"TEXCOORD_0\":1,\"TEXCOORD_1\":2},\"indices\":4},"
    "{\"attributes\":{\"POSITION\":0,\"TEXCOORD_0\":1,\"COLOR_0\":5},\"indices\":4},"
    "{\"attributes\":{\"POSITION\":0,\"TEXCOORD_0\":1},\"indices\":4}]}],"
    "\"accessors\":["
    "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"min\":[0,0,0],\"max\":[1,1,0]},"
    "{\"bufferView\":1,\"componentType\":5126,\"count\":3,\"type\":\"VEC2\"},"
    "{\"bufferView\":2,\"componentType\":5123,\"normalized\":true,\"count\":3,\"type\":\"VEC2\"},"
    "{\"bufferView\":3,\"componentType\":5121,\"normalized\":true,\"count\":3,\"type\":\"VEC3\"},"
    "{\"bufferView\":4,\"componentType\":5121,\"count\":3,\"type\":\"SCALAR\"},"
    "{\"componentType\":5126,\"count\":3,\"type\":\"VEC4\",\"sparse\":{\"count\":1,\"indices\":{\"bufferView\":5,\"componentType\":5121},\"values\":{\"bufferView\":6}}},"
    "{\"bufferView\":7,\"componentType\":5121,\"normalized\":true,\"count\":3,\"type\":\"VEC2\"}],"
    "\"bufferViews\":["
    "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
    "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":24},"
    "{\"buffer\":0,\"byteOffset\":60,\"byteLength\":12},"
    "{\"buffer\":0,\"byteOffset\":72,\"byteLength\":12,\"byteStride\":4},"
    "{\"buffer\":0,\"byteOffset\":84,\"byteLength\":3},"
    "{\"buffer\":0,\"byteOffset\":88,\"byteLength\":1},"
    "{\"buffer\":0,\"byteOffset\":92,\"byteLength\":16},"
    "{\"buffer\":0,\"byteOffset\":108,\"byteLength\":12,\"byteStride\":4}],"
    "\"buffers\":[{\"byteLength\":120,\"uri\":\"data:application/octet-stream;base64,"
    "AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAD4AAIA/AACAPgAAAAAA"
    "AGA/AQD//wCA8wD//wAA/0AAAACA/wAYAIAAAgABAAEAAAAAAIA+AAAAPwAAQD8AAAA+QMAAAID/"
    "AAD/IAAA"
    "\"}]}";

static void test_gltf_decodes_optional_vertex_channels(void)
{
    JceModelCpu *model = jce_gltf_decode_cpu_memory(gltf, sizeof(gltf) - 1u,
                                                   "static-vertex-channels.gltf");
    TEST_ASSERT_NOT_NULL(model);
    TEST_ASSERT_EQUAL_UINT32(4u, jce_gltf_cpu_node_prim_count(model, 0));
    for (uint32_t p = 0; p < 4; ++p) {
        TEST_ASSERT_FALSE(jce_gltf_cpu_prim_is_skinned(model, 0, p));
        TEST_ASSERT_EQUAL_UINT32(3u, jce_gltf_cpu_prim_vertex_count(model, 0, p));
    }

    const JcePbrExtendedVertex *v = jce_gltf_cpu_prim_extended_vertices(model, 0, 0);
    TEST_ASSERT_NOT_NULL(v);
    const float positions[3][3] = {{0,1,0}, {0,0,0}, {1,0,0}};
    const float uv0[3][2] = {{0,.875f}, {0,.125f}, {1,.25f}};
    const float uv1[3][2] = {{1,0}, {1.0f/65535,1}, {32768.0f/65535,243.0f/65535}};
    const float uv2[3][2] = {{1,32.0f/255}, {64.0f/255,192.0f/255}, {128.0f/255,1}};
    const float rgba[3][4] = {{24.0f/255,0,128.0f/255,1},
                             {1,64.0f/255,0,1}, {0,128.0f/255,1,1}};
    const float normal[3] = {0,0,1};
    for (uint32_t i = 0; i < 3; ++i) {
        TEST_ASSERT_EQUAL_FLOAT_ARRAY(positions[i], v[i].base.pos, 3);
        TEST_ASSERT_EQUAL_FLOAT_ARRAY(uv0[i], v[i].base.uv, 2);
        TEST_ASSERT_EQUAL_FLOAT_ARRAY(uv1[i], v[i].uv1, 2);
        TEST_ASSERT_EQUAL_FLOAT_ARRAY(uv2[i], v[i].uv2, 2);
        TEST_ASSERT_EQUAL_FLOAT_ARRAY(rgba[i], v[i].color, 4);
        TEST_ASSERT_EQUAL_FLOAT_ARRAY(normal, v[i].base.normal, 3);
    }

    const JcePbrExtendedVertex *only_uv1 = jce_gltf_cpu_prim_extended_vertices(model, 0, 1);
    TEST_ASSERT_NOT_NULL(only_uv1);
    const float zero[4] = {0,0,0,0};
    const float white[4] = {1,1,1,1};
    TEST_ASSERT_EQUAL_FLOAT_ARRAY(uv1[2], only_uv1[2].uv1, 2);
    TEST_ASSERT_EQUAL_FLOAT_ARRAY(zero, only_uv1[2].uv2, 2);
    TEST_ASSERT_EQUAL_FLOAT_ARRAY(white, only_uv1[2].color, 4);

    const JcePbrExtendedVertex *only_color = jce_gltf_cpu_prim_extended_vertices(model, 0, 2);
    TEST_ASSERT_NOT_NULL(only_color);
    const float sparse_rgba[4] = {.25f,.5f,.75f,.125f};
    TEST_ASSERT_EQUAL_FLOAT_ARRAY(sparse_rgba, only_color[2].color, 4);
    TEST_ASSERT_EQUAL_FLOAT_ARRAY(zero, only_color[0].color, 4);
    TEST_ASSERT_EQUAL_FLOAT_ARRAY(zero, only_color[2].uv1, 2);

    TEST_ASSERT_NULL(jce_gltf_cpu_prim_extended_vertices(model, 0, 3));
    jce_gltf_model_cpu_free(model);
}

static void write_u32le(uint8_t *out, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        out[i] = (uint8_t)(value >> (8u * i));
}

/* One indexed triangle, optionally with one changed JSON field. Its layout is
 * the same JSON/BIN form as the runtime board writer. */
static uint32_t build_static_glb(uint8_t *out, const char *extra, const char *primitive,
                                 const char *buffer, const char *image, const char *view_offset)
{
    const char *format =
        "{\"asset\":{\"version\":\"2.0\"},\"scenes\":[{\"nodes\":[0]}],"
        "\"scene\":0,\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":["
        "{\"attributes\":{\"POSITION\":0},\"indices\":1%s}]}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,"
        "\"type\":\"VEC3\",\"min\":[0,0,0],\"max\":[1,1,0]},"
        "{\"bufferView\":1,\"componentType\":5123,\"count\":3,\"type\":\"SCALAR\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteLength\":36},"
        "{\"buffer\":0,\"byteOffset\":%s,\"byteLength\":6}],"
        "\"buffers\":[{\"byteLength\":44%s}]%s%s}";
    const int json_length = snprintf((char *)out + 20, 996, format, primitive,
                                     view_offset, buffer, image, extra);
    TEST_ASSERT_TRUE(json_length > 0 && json_length < 952);
    const uint32_t json_padded = ((uint32_t)json_length + 3u) & ~3u;
    memset(out + 20 + json_length, 0x20, json_padded - (uint32_t)json_length);
    const uint32_t binary_start = 28u + json_padded;
    memset(out + binary_start, 0, 44);
    write_u32le(out + binary_start + 12, 0x3f800000u);
    write_u32le(out + binary_start + 28, 0x3f800000u);
    out[binary_start + 38] = 1;
    out[binary_start + 40] = 2;
    write_u32le(out, 0x46546c67u);
    write_u32le(out + 4, 2);
    write_u32le(out + 8, binary_start + 44u);
    write_u32le(out + 12, json_padded);
    write_u32le(out + 16, 0x4e4f534au);
    write_u32le(out + binary_start - 8, 44);
    write_u32le(out + binary_start - 4, 0x004e4942u);
    return binary_start + 44u;
}

static void test_closed_static_glb_decodes_inline_geometry(void)
{
    uint8_t bytes[1024];
    const uint32_t size = build_static_glb(bytes, "", "", "", "", "36");
    JceModelCpu *model = jce_gltf_decode_static_glb_cpu(bytes, size, "inline.glb");
    TEST_ASSERT_NOT_NULL(model);
    TEST_ASSERT_EQUAL_UINT32(1, jce_gltf_cpu_node_count(model));
    TEST_ASSERT_EQUAL_UINT32(1, jce_gltf_cpu_node_prim_count(model, 0));
    TEST_ASSERT_EQUAL_UINT32(3, jce_gltf_cpu_prim_vertex_count(model, 0, 0));
    jce_gltf_model_cpu_free(model);
}

static void test_closed_static_glb_rejects_other_sources_and_dynamic_geometry(void)
{
    uint8_t bytes[1024];
    const char *rig = ",\"skins\":[{\"joints\":[0]}]";
    const char *animation = ",\"animations\":[{\"channels\":[],\"samplers\":[]}]";
    const char *morph = ",\"targets\":[{\"POSITION\":0}]";
    const char *buf_uri = ",\"uri\":\"sidecar.bin\"";
    const char *img_uri = ",\"images\":[{\"uri\":\"sidecar.png\"}]";
    uint32_t size = build_static_glb(bytes, "", "", "", "", "36");
    TEST_ASSERT_NULL(jce_gltf_decode_static_glb_cpu(bytes, size - 1u, "truncated.glb"));
    TEST_ASSERT_NULL(jce_gltf_decode_static_glb_cpu(gltf, sizeof(gltf) - 1u, "text.gltf"));

    size = build_static_glb(bytes, "", "", buf_uri, "", "36");
    TEST_ASSERT_NULL(jce_gltf_decode_static_glb_cpu(bytes, size, "buffer-uri.glb"));
    size = build_static_glb(bytes, "", "", "", img_uri, "36");
    TEST_ASSERT_NULL(jce_gltf_decode_static_glb_cpu(bytes, size, "image-uri.glb"));
    size = build_static_glb(bytes, rig, "", "", "", "36");
    TEST_ASSERT_NULL(jce_gltf_decode_static_glb_cpu(bytes, size, "skinned.glb"));
    size = build_static_glb(bytes, animation, "", "", "", "36");
    TEST_ASSERT_NULL(jce_gltf_decode_static_glb_cpu(bytes, size, "animated.glb"));
    size = build_static_glb(bytes, "", morph, "", "", "36");
    TEST_ASSERT_NULL(jce_gltf_decode_static_glb_cpu(bytes, size, "morphed.glb"));
    size = build_static_glb(bytes, "", "", "", "", "4294967295");
    TEST_ASSERT_NULL(jce_gltf_decode_static_glb_cpu(bytes, size, "invalid-span.glb"));
    size = build_static_glb(bytes, "", "", "", "", "36");
    bytes[size - 4] = 3;
    TEST_ASSERT_NULL(jce_gltf_decode_static_glb_cpu(bytes, size, "invalid-index.glb"));
}

static uint32_t build_repeated_triangles_glb(uint8_t *out, const char *enabled)
{
    const int json_length = snprintf((char *)out + 20, 1004,
        "{\"asset\":{\"version\":\"2.0\",\"extras\":{\"jceCompactVertices\":%s}},"
        "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"COLOR_0\":2}}]}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":6,"
        "\"type\":\"VEC3\",\"min\":[0,0,0],\"max\":[1,1,0]},"
        "{\"bufferView\":1,\"componentType\":5126,\"count\":6,\"type\":\"VEC3\"},"
        "{\"bufferView\":2,\"componentType\":5126,\"count\":6,\"type\":\"VEC3\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteLength\":72},"
        "{\"buffer\":0,\"byteOffset\":72,\"byteLength\":72},"
        "{\"buffer\":0,\"byteOffset\":144,\"byteLength\":72}],"
        "\"buffers\":[{\"byteLength\":216}]}", enabled);
    TEST_ASSERT_TRUE(json_length > 0 && json_length < 1004);
    const uint32_t padded = ((uint32_t)json_length + 3u) & ~3u;
    memset(out + 20 + json_length, ' ', padded - (uint32_t)json_length);
    uint8_t *bin = out + 28u + padded;
    memset(bin, 0, 216);
    for (uint32_t i = 0; i < 6; ++i) {
        write_u32le(bin + 12u * i, i % 3u == 1u ? 0x3f800000u : 0u);
        write_u32le(bin + 12u * i + 4u, i % 3u == 2u ? 0x3f800000u : 0u);
        write_u32le(bin + 72u + 12u * i + 8u, 0x3f800000u);
        write_u32le(bin + 144u + 12u * i, i == 4u ? 0u : 0x3f800000u);
    }
    write_u32le(out, 0x46546c67u);
    write_u32le(out + 4, 2u);
    write_u32le(out + 8, 244u + padded);
    write_u32le(out + 12, padded);
    write_u32le(out + 16, 0x4e4f534au);
    write_u32le(bin - 8, 216u);
    write_u32le(bin - 4, 0x004e4942u);
    return 244u + padded;
}

static void test_generated_glb_compaction_requires_opt_in_and_retains_color_seams(void)
{
    uint8_t bytes[1280];
    const uint32_t opted_in = build_repeated_triangles_glb(bytes, "true");
    JceModelCpu *model = jce_gltf_decode_cpu_memory(bytes, opted_in, "authored.glb");
    TEST_ASSERT_NOT_NULL(model);
    TEST_ASSERT_EQUAL_UINT32(6u, jce_gltf_cpu_prim_vertex_count(model, 0, 0));
    jce_gltf_model_cpu_free(model);

    model = jce_gltf_decode_static_glb_cpu(bytes, opted_in, "generated.glb");
    TEST_ASSERT_NOT_NULL(model);
    TEST_ASSERT_EQUAL_UINT32(4u, jce_gltf_cpu_prim_vertex_count(model, 0, 0));
    const JcePbrExtendedVertex *vertices = jce_gltf_cpu_prim_extended_vertices(model, 0, 0);
    TEST_ASSERT_NOT_NULL(vertices);
    TEST_ASSERT_EQUAL_FLOAT_ARRAY(vertices[1].base.pos, vertices[3].base.pos, 3);
    TEST_ASSERT_EQUAL_FLOAT(1.0f, vertices[1].color[0]);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, vertices[3].color[0]);
    jce_gltf_model_cpu_free(model);

    const uint32_t opted_out = build_repeated_triangles_glb(bytes, "false");
    model = jce_gltf_decode_static_glb_cpu(bytes, opted_out, "no-compaction.glb");
    TEST_ASSERT_NOT_NULL(model);
    TEST_ASSERT_EQUAL_UINT32(6u, jce_gltf_cpu_prim_vertex_count(model, 0, 0));
    jce_gltf_model_cpu_free(model);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_gltf_decodes_optional_vertex_channels);
    RUN_TEST(test_closed_static_glb_decodes_inline_geometry);
    RUN_TEST(test_closed_static_glb_rejects_other_sources_and_dynamic_geometry);
    RUN_TEST(test_generated_glb_compaction_requires_opt_in_and_retains_color_seams);
    return UNITY_END();
}
