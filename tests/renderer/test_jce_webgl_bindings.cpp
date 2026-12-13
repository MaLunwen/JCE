#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>
#include "jce_webgl_bindings.h"

TEST_CASE("WebGL sampler residency starts unknown and resets at a context handoff")
{
    JceWebGlBindings state;
    CHECK(state.bindSampler(0, 0));
    CHECK_FALSE(state.bindSampler(0, 0));
    CHECK(state.bindSampler(31, 7));
    CHECK(state.bindSampler(0, 7));
    CHECK_FALSE(state.bindSampler(31, 7));
    CHECK(state.bindSampler(31, 0));
    state.known = 0;
    CHECK(state.bindSampler(0, 7));
    CHECK(state.bindSampler(32, 3));
    CHECK(state.bindSampler(32, 3));
}

TEST_CASE("WebGL VAOs require two uses and match immutable inputs and preserve the mutable offset")
{
    JceWebGlBindings state;
    const JceWebGlVertexKey key{1,2,3,4,5,6,8};
    unsigned released = 0;
    auto drop = [&](uint32_t id) { CHECK(id == 47); ++released; };
    CHECK_FALSE(state.acquire(key));
    auto* entry = state.acquire(key);
    REQUIRE(entry);
    entry->id = 47;
    entry->offset = 128;
    for (auto member : {&JceWebGlVertexKey::program, &JceWebGlVertexKey::vertex,
                        &JceWebGlVertexKey::layout, &JceWebGlVertexKey::start,
                        &JceWebGlVertexKey::index, &JceWebGlVertexKey::instance,
                        &JceWebGlVertexKey::stride}) {
        auto changed = key;
        ++(changed.*member);
        CHECK_FALSE(state.acquire(changed));
    }
    REQUIRE(state.acquire(key) == entry);
    CHECK(entry->id == 47);
    CHECK(entry->offset == 128);
    state.retire([](auto k) { return k.instance == 6; }, drop);
    CHECK(released == 1);
    CHECK_FALSE(state.acquire(key));
    state.retire([](auto) { return true; }, drop);
    CHECK(released == 1);
}

TEST_CASE("WebGL VAO collisions stop allocating until a resource retires")
{
    JceWebGlBindings state;
    state.clock = UINT32_MAX - 4;
    JceWebGlVertexKey key{1,2,3,4,5,6,8};
    const auto first = key;
    uint32_t released = 0;
    auto drop = [&](uint32_t id) {
        CHECK((released & (1u << id)) == 0);
        released |= 1u << id;
    };
    for (uint32_t id = 1; id <= 4; ++id) {
        CHECK_FALSE(state.acquire(key));
        auto* entry = state.acquire(key);
        REQUIRE(entry);
        entry->id = id;
        do { ++key.start; } while (key.bucket() != first.bucket());
    }
    for (int i = 0; i < 1024; ++i) CHECK_FALSE(state.acquire(key));
    CHECK(released == 0);
    REQUIRE(state.acquire(first));
    state.retire([&](auto k) { return k == first; }, drop);
    CHECK(released == (1u << 1));
    CHECK_FALSE(state.acquire(key));
    auto* admitted = state.acquire(key);
    REQUIRE(admitted);
    admitted->id = 5;
    state.retire([](auto) { return true; }, drop);
    CHECK(released == 62);
}

#include "test_jce_webgl_depth.inl"
