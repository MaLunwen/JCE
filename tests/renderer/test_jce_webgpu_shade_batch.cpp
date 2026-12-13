// Host ports for the actual browser batch. Pixel and pass validation run in Edge.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>
#include <cstdint>
#include <vector>

namespace {
struct Handle { int refs = 1; };
using WGPURenderPipeline = Handle*;
using WGPUBindGroup = Handle*;
using WGPUBuffer = unsigned;
using WGPUIndexFormat = unsigned;
constexpr uint64_t WGPU_WHOLE_SIZE = UINT64_MAX;
struct Pass {
    Handle *pipeline{}, *group{};
    uint32_t vertex[2]{}, offset[2]{}, size[2]{}, index{}, format{}, uniform[2]{}, stencil = 128;
    std::vector<uint32_t> starts;
};
using WGPURenderPassEncoder = Pass*;
void wgpuRenderPipelineAddRef(Handle* h) { ++h->refs; }
void wgpuBindGroupAddRef(Handle* h) { ++h->refs; }
void wgpuRenderPipelineRelease(Handle* h) { --h->refs; }
void wgpuBindGroupRelease(Handle* h) { --h->refs; }
void wgpuRenderPassEncoderSetPipeline(Pass* p, Handle* h) { p->pipeline = h; }
void wgpuRenderPassEncoderSetBindGroup(Pass* p, unsigned slot, Handle* h, unsigned n, const uint32_t* u)
{
    CHECK(slot == 0);
    p->group = h;
    for (unsigned i = 0; i < n; ++i) p->uniform[i] = u[i];
}
void wgpuRenderPassEncoderSetVertexBuffer(Pass* p, unsigned slot, unsigned b, unsigned off, unsigned size)
{
    p->vertex[slot] = b;
    p->offset[slot] = off;
    p->size[slot] = size;
}
void wgpuRenderPassEncoderSetIndexBuffer(Pass* p, unsigned b, unsigned format, unsigned off, uint64_t size)
{
    CHECK(off == 0);
    CHECK(size == WGPU_WHOLE_SIZE);
    p->index = b;
    p->format = format;
}
void wgpuRenderPassEncoderSetStencilReference(Pass* p, unsigned ref) { p->stencil = ref; }
void wgpuRenderPassEncoderDrawIndexed(Pass* p, unsigned n, unsigned instances, unsigned start, int base, unsigned first)
{
    REQUIRE(p->pipeline);
    REQUIRE(p->group);
    CHECK(p->pipeline->refs > 0);
    CHECK(p->group->refs > 0);
    CHECK(p->stencil == 128);
    CHECK(instances == 1);
    CHECK(base == 0);
    CHECK(first == 0);
    CHECK(n == 900 + start);
    CHECK(p->index == start + 1);
    CHECK(p->format == start % 2);
    CHECK(p->vertex[0] == start + 2);
    CHECK(p->offset[0] == start * 8);
    CHECK(p->size[0] == 4096);
    CHECK(p->vertex[1] == start + 3);
    CHECK(p->uniform[0] == start * 256);
    CHECK(p->uniform[1] == start * 512);
    p->starts.push_back(start);
}
#define WGPU_CHECK(call) call
#include "jce_webgpu_shade_batch.h"
#undef WGPU_CHECK

TEST_CASE("Replay preserves first-winner order, indexed bindings and dynamic offsets across cache eviction")
{
    BrowserShadeBatch batch;
    Pass pass;
    Handle pipelines[2], groups[2];
    WGPURenderPipeline bound = nullptr;
    uint32_t offsets[2];
    batch.flush(nullptr, bound);
    REQUIRE(batch.accepts(7, false));
    for (uint32_t i = 0; i < BrowserShadeBatch::capacity; ++i)
    {
        REQUIRE(batch.accepts(7, true));
        batch.current = {{i+2, i+3}, {i*8, 0}, {4096, 64}, 2};
        offsets[0] = i * 256;
        offsets[1] = i * 512;
        batch.append(7, i+1, i%2, &pipelines[i%2], &groups[i%2], 2, offsets, 900+i, i);
        CHECK_FALSE(batch.accepts(7, false));
        CHECK_FALSE(batch.accepts(15, true));
    }
    CHECK_FALSE(batch.accepts(7, true));
    for (auto& h : pipelines) --h.refs;
    for (auto& h : groups) --h.refs;
    batch.flush(&pass, bound);
    REQUIRE(pass.starts.size() == BrowserShadeBatch::capacity);
    for (unsigned i = 0; i < pass.starts.size(); ++i) CHECK(pass.starts[i] == i);
    for (auto& h : pipelines) CHECK(h.refs == 0);
    for (auto& h : groups) CHECK(h.refs == 0);
    CHECK(pass.stencil == 0);
    CHECK_FALSE(bound);
    CHECK(batch.accepts(15, false));
    batch.flush(nullptr, bound);
}

TEST_CASE("One draw keeps current bindings and does not read absent offsets")
{
    BrowserShadeBatch batch;
    Pass pass;
    Handle pipeline, group;
    WGPURenderPipeline bound = nullptr;
    pass.group = &group;
    pass.index = 1;
    pass.vertex[0] = 2;
    pass.vertex[1] = 3;
    pass.size[0] = 4096;
    batch.append(7, 1, 0, &pipeline, &group, 0, nullptr, 900, 0);
    batch.flush(&pass, bound);
    CHECK(pass.starts.size() == 1);
    CHECK(pipeline.refs == 1);
    CHECK(group.refs == 1);
    CHECK(pass.stencil == 0);
}
}
