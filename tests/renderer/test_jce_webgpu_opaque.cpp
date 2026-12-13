#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>
#include "jce_webgpu_opaque.h"

namespace {
using Profile = JceWebGpuOpaque;
constexpr size_t size = Profile::count * 16;

Profile layout()
{
    Profile profile;
    for (size_t i = 0; i < Profile::count; ++i)
        profile.reflect(Profile::fields[i].name, uint16_t(i * 16));
    return profile;
}

std::string fixture()
{
    std::string code = "@group(0u) @binding(1u) var<uniform> v : UniformBlock_1_1;\n@fragment fn main() {\n";
    for (size_t i = 0; i < Profile::count; ++i) {
        const auto& f = Profile::fields[i];
        code += std::string("let a_") + f.name + " = v." + f.name;
        if (*f.lanes) { code += "."; code += f.lanes[0]; }
        code += ";\n";
    }
    return code + "let live = v.u_areaParams.z + v.u_normalScaleExtra.x + v.u_ssaoParams.xy.x;\n}";
}
}

TEST_CASE("Only reflected zero lanes select the opaque pipeline")
{
    const auto p = layout();
    uint8_t bytes[size] = {};
    REQUIRE(p.matches(bytes, size));
    constexpr unsigned masks[] = {8, 8, 15, 15, 15, 15, 1, 1, 1, 12, 9};
    static_assert(sizeof(masks)/sizeof(*masks) == Profile::count);
    for (size_t i=0; i<Profile::count; ++i) {
        for (unsigned lane=0; lane<4; ++lane) {
            const auto at = i*16 + lane*4;
            for (uint32_t bits : {0x80000000u, 1u, 0x7fc00000u, 0x3f800000u}) {
                std::memcpy(bytes+at, &bits, 4);
                CHECK(p.matches(bytes, size) == ((masks[i] & (1u<<lane)) == 0));
            }
            std::memset(bytes+at, 0, 4);
            CHECK(p.matches(bytes, size));
        }
    }
}

TEST_CASE("Missing, truncated and ambiguous reflection fails closed")
{
    uint8_t bytes[size] = {};
    Profile empty;
    CHECK_FALSE(empty.matches(bytes, size));
    auto p = layout();
    CHECK_FALSE(p.matches(nullptr, size));
    CHECK_FALSE(p.matches(bytes, size-1));
    CHECK(p.source(fixture(), size-1).empty());
    p.reflect(Profile::fields[1].name, 16);
    CHECK_FALSE(p.matches(bytes, size));
    p = {};
    p.reflect(Profile::fields[1].name, 17);
    CHECK(p.invalid);
}

TEST_CASE("Only complete matching WGSL reads are specialized")
{
    const auto p = layout();
    auto src = fixture();
    const auto out = p.source(src, size);
    REQUIRE_FALSE(out.empty());
    CHECK(out.find("let a_u_pbrLobes2 = vec4<f32>();") != std::string::npos);
    CHECK(out.find("let a_u_lodFade = 0.0f;") != std::string::npos);
    CHECK(out.find("v.u_areaParams.z + v.u_normalScaleExtra.x + v.u_ssaoParams.xy.x") != std::string::npos);
    CHECK(p.source(src + " let v = 2;", size).empty());
    CHECK(p.source(src + " /* hello */", size).empty());
    src.replace(src.find("v.u_areaParams.x"), 16, "v.u_areaParams.y");
    CHECK(p.source(src, size).empty());
    CHECK(p.source("@fragment fn main() {}", size).empty());
}

TEST_CASE("Direct lighting follows per-draw cascade, wrap, surface weather and fog values")
{
    auto p = layout();
    constexpr size_t bytes = size + 4 * 16;
    uint8_t data[bytes] = {};
    auto src = fixture();
    src.insert(src.size()-1,
        "let liveSplits = v.u_csmSplits.y + v.u_csmSplits.x;\n"
        "let wrap = v.u_lookWrap.x + v.u_lookWrap.y + v.u_lookWrap.z + v.u_lookWrap.w;\n"
        "let test_u_weatherSurface = v.u_weatherSurface.x + v.u_weatherSurface.y + v.u_weatherSurface.z + v.u_weatherSurface.w;\n"
        "let test_u_fogParams = v.u_fogParams.x + v.u_fogParams.y + v.u_fogParams.z + v.u_fogParams.w;\n");
    REQUIRE(p.matches(data, bytes));
    CHECK_FALSE(p.directLighting(data, bytes));
    CHECK(p.source(src, bytes, true).empty());
    p.reflect("u_csmSplits", size);
    p.reflect("u_lookWrap", size + 16);
    CHECK_FALSE(p.directLighting(data, bytes));
    p.reflect("u_weatherSurface", size + 32);
    CHECK_FALSE(p.directLighting(data, bytes));
    p.reflect("u_fogParams", size + 48);
    REQUIRE(p.directLighting(data, bytes));
    CHECK_FALSE(p.directLighting(nullptr, bytes));
    CHECK_FALSE(p.directLighting(data, bytes-1));
    CHECK(p.source(fixture(), bytes, true).empty());
    const auto direct = p.source(src, bytes, true);
    REQUIRE(direct.find("v.u_csmSplits.y + 0.0f") != std::string::npos);
    CHECK(direct.find("0.0f + v.u_lookWrap.y + 0.0f + 0.0f") != std::string::npos);
    CHECK(p.source(src, bytes).find("v.u_csmSplits.x") != std::string::npos);
    CHECK(direct.find("test_u_weatherSurface = 0.0f + 0.0f + v.u_weatherSurface.z + v.u_weatherSurface.w;") != std::string::npos);
    CHECK(direct.find("test_u_fogParams = 0.0f + v.u_fogParams.y + v.u_fogParams.z + v.u_fogParams.w;") != std::string::npos);
    for (unsigned lane = 0; lane < 16; ++lane) {
        const bool live = lane == 1 || lane == 2 || lane == 3 || lane == 5 || lane == 10 || lane == 11 || lane == 13 || lane == 14 || lane == 15;
        for (uint32_t bits : {0x80000000u, 1u, 0x7fc00000u, 0x3f800000u}) {
            std::memcpy(data + size + lane*4, &bits, 4);
            CHECK(p.matches(data, bytes));
            CHECK(p.directLighting(data, bytes) == live);
        }
        std::memset(data + size + lane*4, 0, 4);
        CHECK(p.directLighting(data, bytes));
    }
    // A bad optional offset must not invalidate the ordinary opaque path.
    p.reflect("u_csmSplits", size);
    CHECK(p.matches(data, bytes));
    CHECK_FALSE(p.directLighting(data, bytes));
    CHECK_FALSE(p.source(src, bytes).empty());
    CHECK(p.source(src, bytes, true).empty());
}

#include "jce_webgl_material.h"

TEST_CASE("WebGL material selection reads live channels and rejects stale locations")
{
    using M = JceWebGlMaterial;
    M registry;
    void* pointers[M::count] = {};
    uint32_t bits[M::count][4] = {};
    CHECK_FALSE(registry.ready());
    for (uint16_t i = 0; i < M::count; ++i) {
        registry.add(i, M::fields[i].name, true);
        pointers[i] = bits[i];
    }
    const auto version = registry.revision;
    CHECK(registry.ready());
    CHECK(registry.matches(version, pointers));
    for (uint16_t i = 0; i < M::count; ++i) {
        pointers[i] = nullptr;
        CHECK_FALSE(registry.matches(version, pointers));
        pointers[i] = bits[i];
        for (unsigned k = 0; k < 4; ++k) {
            for (auto value : {0x80000000u, 0x7fc00000u, 0x3f800000u}) {
                bits[i][k] = value;
                CHECK(registry.matches(version, pointers) == !(M::fields[i].mask & (1u << k)));
                bits[i][k] = 0;
                CHECK(registry.matches(version, pointers));
            }
        }
    }
    registry.add(17, "u_normalScale", true);
    CHECK(registry.matches(version, pointers));
    registry.remove(0);
    CHECK_FALSE(registry.ready());
    registry.add(0, M::fields[0].name, true);
    CHECK_FALSE(registry.matches(version, pointers));
    CHECK(registry.matches(registry.revision, pointers));
    registry.add(1, M::fields[1].name, false);
    CHECK_FALSE(registry.ready());
    CHECK_FALSE(registry.matches(registry.revision, pointers));
}

TEST_CASE("WebGL material rewriting accepts only canonical shaderc reads")
{
    using M = JceWebGlMaterial;
    std::string text, body;
    for (const auto& field : M::fields) {
        text += std::string("uniform vec4 ") + field.name + ";\n";
        body += std::string("a += ") + field.name + (field.mask & 1 ? ".x;\n" : ".w;\n");
    }
    text += "void main ()\n{\n" + body +
        "a += u_lookWrap.y + u_ssaoParams.y + u_normalScale.w + other_u_lookWrap.x;\n}\n";
    const auto result = M::source(text);
    REQUIRE_FALSE(result.empty());
    CHECK(result.find("a += vec4(0.0).x;") != std::string::npos);
    CHECK(result.find("a += 0.0;") != std::string::npos);
    CHECK(result.find("a += u_lookWrap.y + u_ssaoParams.y + u_normalScale.w + other_u_lookWrap.x;") != std::string::npos);
    const auto u_weatherSurface = M::source(text + "a += u_weatherSurface.x + u_weatherSurface.y + u_weatherSurface.z;");
    CHECK(u_weatherSurface.find("a += 0.0 + 0.0 + u_weatherSurface.z;") != std::string::npos);
    const auto u_fogParams = M::source(text + "a += u_fogParams.x + u_fogParams.y + u_fogParams.z;");
    CHECK(u_fogParams.find("a += 0.0 + u_fogParams.y + u_fogParams.z;") != std::string::npos);
    CHECK(M::source(text.substr(1)).empty());
    CHECK(M::source("// comment\n" + text).empty());
    CHECK(M::source("#define u_lodFade x\n" + text).empty());
    CHECK(M::source(text + "foo.u_lodFade.w;").empty());
    CHECK(M::source(text + "vec4 u_lodFade;").empty());
    CHECK(M::source(text + "a += u_pbrLobes[0];").empty());
}
