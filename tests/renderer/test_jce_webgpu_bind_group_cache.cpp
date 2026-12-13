// Exercise the browser provider's actual lookup and release logic with counted
// C-handle ports. GPU validation and pixels are covered by browser replays.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace {
template<class Tag> struct Resource { unsigned refs = 1; };
using WGPUDevice = Resource<struct DeviceTag>*;
using WGPUBindGroupLayout = Resource<struct LayoutTag>*;
using WGPUBindGroup = Resource<struct GroupTag>*;
using WGPUBuffer = Resource<struct BufferTag>*;
using WGPUSampler = Resource<struct SamplerTag>*;
using WGPUTextureView = Resource<struct ViewTag>*;

struct WGPUBindGroupEntry {
    void* nextInChain{};
    uint32_t binding{};
    WGPUBuffer buffer{};
    uint64_t offset{}, size{};
    WGPUSampler sampler{};
    WGPUTextureView textureView{};
};
struct WGPUBindGroupDescriptor {
    void* nextInChain{};
    WGPUBindGroupLayout layout{};
    size_t entryCount{};
    WGPUBindGroupEntry* entries{};
};

unsigned created, liveGroups, allocatedKeys;
bool refuseCreate, refuseKey;
void* g_allocator;

template<class T> void retain(T object) {
    REQUIRE(object);
    REQUIRE(object->refs > 0);
    ++object->refs;
}
template<class T> void release(T object) {
    REQUIRE(object);
    REQUIRE(object->refs > 0);
    --object->refs;
}
#define RESOURCE_PORT(type) \
    void wgpu##type##AddRef(WGPU##type o) { retain(o); } \
    void wgpu##type##Release(WGPU##type o) { release(o); }
RESOURCE_PORT(Buffer)
RESOURCE_PORT(Sampler)
RESOURCE_PORT(TextureView)
RESOURCE_PORT(BindGroupLayout)
#undef RESOURCE_PORT
void wgpuBindGroupAddRef(WGPUBindGroup group) { retain(group); }
void wgpuBindGroupRelease(WGPUBindGroup group) {
    release(group);
    if (group->refs == 0) {
        --liveGroups;
        delete group;
    }
}
WGPUBindGroup wgpuDeviceCreateBindGroup(WGPUDevice, const WGPUBindGroupDescriptor*) {
    if (refuseCreate) return nullptr;
    ++created;
    ++liveGroups;
    return new Resource<GroupTag>();
}

namespace bx {
// Every descriptor collides, so reusing on the hash alone fails these tests.
struct HashMurmur3 {
    void begin() {}
    void add(WGPUBindGroupLayout) {}
    void add(const void*, uint32_t) {}
    uint32_t end() { return 17; }
};
int memCmp(const void* a, const void* b, size_t size) { return std::memcmp(a,b,size); }
void memCopy(void* a, const void* b, size_t size) { std::memcpy(a,b,size); }
void* alloc(void*, size_t size) {
    if (refuseKey) return nullptr;
    void* p=std::malloc(size);
    if (p) ++allocatedKeys;
    return p;
}
void free(void*, void* p) {
    REQUIRE(p);
    REQUIRE(allocatedKeys > 0);
    --allocatedKeys;
    std::free(p);
}
}
#define BGFX_CONFIG_MAX_TEXTURE_SAMPLERS 16
#include "jce_webgpu_bind_group_cache.h"
#undef BGFX_CONFIG_MAX_TEXTURE_SAMPLERS

struct Fixture {
    BrowserBindGroupCache cache;
    Resource<DeviceTag> device;
    Resource<LayoutTag> layout, alternate;
    Resource<BufferTag> buffer;
    Resource<SamplerTag> sampler;
    Resource<ViewTag> view;
    WGPUBindGroupEntry entries[3]{};
    WGPUBindGroupDescriptor desc{nullptr,&layout,3,entries};
    Fixture() {
        created=0;
        refuseCreate=refuseKey=false;
        REQUIRE(liveGroups == 0);
        REQUIRE(allocatedKeys == 0);
        entries[0].buffer=&buffer;
        entries[0].size=64;
        entries[1].binding=1;
        entries[1].sampler=&sampler;
        entries[2].binding=2;
        entries[2].textureView=&view;
    }
    WGPUBindGroup get() { return cache.get(&device,desc); }
    void draw() {
        auto group=get();
        REQUIRE(group);
        wgpuBindGroupRelease(group);
    }
    ~Fixture() {
        cache.invalidate();
        CHECK(liveGroups == 0);
        CHECK(allocatedKeys == 0);
        CHECK(layout.refs == 1);
        CHECK(alternate.refs == 1);
        CHECK(buffer.refs == 1);
        CHECK(sampler.refs == 1);
        CHECK(view.refs == 1);
    }
};

TEST_CASE_FIXTURE(Fixture, "bind group matching and eviction preserve independent caller references") {
    auto kept=get();
    draw();
    CHECK(created == 1);
    CHECK(buffer.refs == 2);
    CHECK(sampler.refs == 2);
    CHECK(view.refs == 2);
    entries[0].size=32; draw();
    entries[0].size=64; desc.layout=&alternate; draw();
    desc.layout=&layout; entries[1].binding=9; draw();
    CHECK(created == 4);
    cache.beginFrame();
    entries[1].binding=1; draw();
    entries[0].size=16; draw();
    CHECK(created == 5);
    CHECK(allocatedKeys == 4);
    entries[0].size=64; draw();
    CHECK(created == 5);
    cache.invalidate();
    CHECK(kept->refs == 1);
    CHECK(allocatedKeys == 0);
    wgpuBindGroupRelease(kept);
}

TEST_CASE_FIXTURE(Fixture, "bind group failures do not acquire a cache reference") {
    refuseCreate=true;
    CHECK(get() == nullptr);
    refuseCreate=false;
    refuseKey=true; draw();
    refuseKey=false;
    entries[0].offset=256; draw();
    entries[0].offset=0;
    desc.nextInChain=&device; draw();
    CHECK(allocatedKeys == 0);
    CHECK(liveGroups == 0);
    CHECK(buffer.refs == 1);
}

TEST_CASE_FIXTURE(Fixture, "empty and populated bind groups expire after leaving the scene") {
    desc.entryCount=0;
    draw(); draw();
    CHECK(created == 1);
    desc.entryCount=3; draw();
    for (int frame=0;frame<32;++frame) cache.beginFrame();
    CHECK(liveGroups == 0);
    CHECK(allocatedKeys == 0);
}
} // namespace
