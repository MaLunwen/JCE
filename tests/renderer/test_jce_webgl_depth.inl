// The staged include is part of RendererContextGL. Keep all command observations
// on the host side and use its real pair lifetime, admission and submission code.
#include <cstring>
#include <vector>
namespace {
constexpr uint16_t kInvalidHandle = UINT16_MAX;
struct ShaderHandle { uint16_t idx = kInvalidHandle; };
bool isValid(ShaderHandle h) { return h.idx != kInvalidHandle; }
constexpr unsigned BGFX_CONFIG_MAX_PROGRAMS = 8, BGFX_DEBUG_WIREFRAME = 1;
constexpr uint64_t BGFX_STATE_DEPTH_TEST_MASK = 3, BGFX_STATE_DEPTH_TEST_LESS = 1,
    BGFX_STATE_WRITE_MASK = 0x7c, BGFX_STATE_BLEND_MASK = 128,
    BGFX_STATE_BLEND_ALPHA_TO_COVERAGE = 256, BGFX_STATE_PT_MASK = 512,
    BGFX_STATE_INTERNAL_OCCLUSION_QUERY = 1024, BGFX_STENCIL_NONE = 0;
constexpr unsigned GL_TRIANGLES = 4, GL_POLYGON_OFFSET_FILL = 0x8037,
    GL_UNSIGNED_SHORT = 0x1403, GL_UNSIGNED_INT = 0x1405;
constexpr bool GL_FALSE = false, GL_TRUE = true;
constexpr uint64_t packStencil(uint64_t a, uint64_t b) { return a | (b << 32); }
struct Shader { unsigned m_id = 0; };
struct Allocation {
    unsigned live = 0, created = 0, destroyed = 0;
    bool fail = false;
} g_allocator;
struct ProgramGL {
    unsigned m_id = 0, m_numSamplers = 0;
    unsigned* m_constantBuffer = nullptr;
    void create(const Shader& vs, const Shader& fs) {
        m_id = vs.m_id * 100 + fs.m_id;
        ++g_allocator.created;
    }
    void destroy() { ++g_allocator.destroyed; m_id = 0; }
};
namespace bx {
ProgramGL* make(Allocation& a) {
    if (a.fail) return nullptr;
    ++a.live;
    return new ProgramGL;
}
void deleteObject(Allocation& a, ProgramGL* p) {
    CHECK(p->m_id == 0);
    --a.live;
    delete p;
}
int memCmp(const void* a, const void* b, size_t n) { return std::memcmp(a,b,n); }
}
struct UniformBuffer {
    char data[32]{};
    uint32_t pos = 3;
    uint32_t getPos() const { return pos; }
    void reset(uint32_t at) { REQUIRE(at <= sizeof data); pos = at; }
    const char* read(uint32_t size) {
        REQUIRE(size <= sizeof data - pos);
        const auto start = pos;
        pos += size;
        return data + start;
    }
};
struct RenderDraw {
    uint64_t m_stateFlags = BGFX_STATE_DEPTH_TEST_LESS | BGFX_STATE_WRITE_MASK, m_stencil = 0;
    uint16_t m_scissor = 8, m_streamMask = 1, m_uniformIdx = 0;
    struct Stream { ShaderHandle m_handle{2}; } m_stream[1];
    ShaderHandle m_indexBuffer{1}, m_occlusionQuery{}, m_indirectBuffer{};
    uint32_t m_numInstances = 1, m_numIndices = 6, m_startIndex = 0;
    uint32_t m_uniformBegin = 0, m_uniformEnd = 0;
    bool shortIndices = true;
    bool isIndex16() const { return shortIndices; }
};
struct SortKey {
    unsigned m_view = 3;
    ShaderHandle m_program{5};
    bool compute = false;
    bool decode(const SortKey& key, unsigned) { *this = key; return compute; }
};
struct Frame {
    UniformBuffer uniforms[2]{};
    UniformBuffer* m_uniformBuffer[2] = {&uniforms[0], &uniforms[1]};
    unsigned m_debug = 0, m_viewRemap = 0, m_sortValues[36]{};
    SortKey m_sortKeys[36]{};
    struct Item { RenderDraw draw; } m_renderItem[36];
    Frame() {
        for (unsigned i=0; i<36; ++i) {
            m_sortValues[i] = 35 - i;
            at(i).m_startIndex = i + 1;
        }
    }
    RenderDraw& at(unsigned i) { return m_renderItem[m_sortValues[i]].draw; }
};
struct ViewState {
    std::vector<uint32_t> models;
    template<unsigned N, class Renderer>
    void setPredefined(Renderer* r, unsigned view, ProgramGL& p, Frame*, const RenderDraw& d) {
        CHECK(N == 1);
        CHECK(view == 3);
        CHECK(p.m_id == r->program);
        models.push_back(d.m_startIndex);
    }
};
struct Submit {
    uint32_t count, format, instances;
    uintptr_t offset;
};
struct Renderer {
    Shader m_shaders[8]{};
    struct IndexBuffer { uint32_t m_size = 96; } m_indexBuffers[2];
    struct Context { bool m_current = false; } m_glctx;
    bool m_gles3 = true, offsetFill = false, colorEnabled = true;
    float units = 0;
    unsigned program = 7, vao = 0, miss = 0, links = 0, commits = 0, switches = 0;
    std::vector<Submit> submitted;
    void finishProgramLinks() { ++links; }
    void setProgram(unsigned id) { program = id; ++switches; }
    void commit(unsigned value) { CHECK(value == 42); CHECK(program == 9); ++commits; }
    bool bindCachedArray(const RenderDraw& d, ProgramGL& p, ProgramGL*& bound) {
        CHECK(p.m_id == 9);
        if (d.m_startIndex == miss) return false;
        bound = nullptr;
        vao = d.m_startIndex;
        return true;
    }
    void glColorMask(bool r, bool g, bool b, bool a) {
        CHECK(r == g); CHECK(r == b); CHECK(r == a); colorEnabled = r;
    }
    void glEnable(unsigned cap) { CHECK(cap == GL_POLYGON_OFFSET_FILL); offsetFill = true; }
    void glDisable(unsigned cap) { CHECK(cap == GL_POLYGON_OFFSET_FILL); offsetFill = false; }
    void glBindVertexArray(unsigned id) { vao = id; }
    void glPolygonOffset(float slope, float bias) { CHECK(slope == 0); units = bias; }
    void glDrawElementsInstanced(unsigned mode, uint32_t count, unsigned fmt,
                                 const void* ptr, uint32_t instances) {
        CHECK(mode == GL_TRIANGLES);
        CHECK(program == 9);
        CHECK(vao != 0);
        CHECK_FALSE(colorEnabled);
        CHECK(offsetFill);
        CHECK(units == 4);
        submitted.push_back({count, fmt, instances, reinterpret_cast<uintptr_t>(ptr)});
    }

#define BGFX_INVALID_HANDLE {kInvalidHandle}
#define GL_CHECK(call) call
#define BX_NEW(allocator, type) bx::make(allocator)
#include "jce_webgl_depth.inl"
#undef BX_NEW
#undef GL_CHECK
#undef BGFX_INVALID_HANDLE
};
struct Run {
    Renderer r;
    Frame frame;
    ViewState state;
    unsigned constant = 42;
    ProgramGL color{7}, prime{9,0,&constant};
    ProgramGL* bound = &color;
    int32_t draw(int32_t start=0, int32_t end=3) {
        const auto result = r.primeDepthRun(&frame,state,bound,color,prime,frame.m_sortKeys[start],
                                            frame.at(start),start,end);
        CHECK(r.program == color.m_id);
        CHECK(r.vao == 0);
        CHECK(r.units == 0);
        CHECK_FALSE(r.offsetFill);
        CHECK(r.colorEnabled);
        CHECK(r.switches == (r.submitted.empty() ? 0u : 2u));
        CHECK(r.commits == (r.submitted.empty() || !prime.m_constantBuffer ? 0u : 1u));
        return result;
    }
};
TEST_CASE("WebGL depth keeps the color vertex stage and retires every reference to a fragment provider")
{
    Renderer r;
    g_allocator = {};
    auto& src = r.m_depthPairs[2];
    src.provider = true;
    src.fs.idx = 6;
    src.vs.idx = 7;
    r.m_shaders[6].m_id = 11;
    r.m_shaders[7].m_id = 12;
    for (uint16_t k : {0,1}) {
        auto& p = r.m_depthPairs[k];
        p.vs.idx = k;
        p.fs.idx = 7;
        r.m_shaders[k].m_id = 4 + k;
        p.source = 2;
        p.dirty = true;
    }
    r.m_pendingDepthPairs = true;
    r.prepareDepthPairs();
    r.prepareDepthPairs();
    CHECK(r.links == 1);
    CHECK(g_allocator.created == 2);
    REQUIRE(r.m_depthPairs[0].program);
    REQUIRE(r.m_depthPairs[1].program);
    CHECK(r.m_depthPairs[0].program->m_id == 411);
    CHECK(r.m_depthPairs[1].program->m_id == 511);
    r.retireDepthPair(0);
    CHECK(g_allocator.live == 1);
    r.retireDepthPair(2);
    r.retireDepthPair(2);
    CHECK(g_allocator.live == 0);
    CHECK(g_allocator.destroyed == 2);
    CHECK_FALSE(isValid(src.fs));
    CHECK_FALSE(src.provider);
    CHECK(r.m_depthPairs[1].source == kInvalidHandle);
    CHECK_FALSE(r.m_depthPairs[1].dirty);
    CHECK_FALSE(r.m_depthPairs[1].program);
    src.fs.idx = 6;
    r.m_pendingDepthPairs = true;
    r.prepareDepthPairs();
    CHECK(g_allocator.live == 0);
}

TEST_CASE("WebGL depth drops obsolete links on failed replacement and tolerates absent shaders")
{
    Renderer r;
    g_allocator = {};
    auto& p = r.m_depthPairs[1];
    auto& src = r.m_depthPairs[2];
    auto rebuild = [&] {
        r.m_pendingDepthPairs = p.dirty = true;
        r.prepareDepthPairs();
    };
    rebuild();
    p.source = 2;
    rebuild();
    p.vs.idx = 3;
    rebuild();
    src.fs.idx = 4;
    rebuild();
    r.m_shaders[4].m_id = 2;
    rebuild();
    CHECK(g_allocator.created == 0);
    r.m_shaders[3].m_id = 1;
    rebuild();
    REQUIRE(p.program);
    g_allocator.fail = true;
    rebuild();
    g_allocator.fail = false;
    CHECK_FALSE(p.program);
    CHECK(g_allocator.live == 0);
    CHECK(g_allocator.destroyed == 1);
    rebuild();
    REQUIRE(p.program);
    p.source = kInvalidHandle;
    rebuild();
    CHECK_FALSE(p.program);
    CHECK(g_allocator.live == 0);
}

TEST_CASE("WebGL depth uniform spans support inherited and byte-identical values without moving readers")
{
    Frame f;
    auto& first = f.at(0);
    auto& next = f.at(1);
    first.m_uniformBegin = 20;
    first.m_uniformEnd = 32;
    next.m_uniformBegin = next.m_uniformEnd = 12;
    auto match = [&] { return Renderer::sameDepthInputs(&f,first,next); };
    CHECK(match());
    next.m_uniformIdx = 1;
    next.m_uniformEnd = 24;
    f.uniforms[1].pos = 29;
    f.uniforms[0].data[19] = 2;
    f.uniforms[1].data[24] = 1;
    CHECK(match());
    f.uniforms[1].data[23] = 1;
    CHECK_FALSE(match());
    f.uniforms[1].data[23] = 0;
    f.uniforms[1].data[12] = 1;
    CHECK_FALSE(match());
    f.uniforms[1].data[12] = 0;
    --next.m_uniformEnd;
    CHECK_FALSE(match());
    first.m_uniformEnd = 20;
    CHECK_FALSE(match());
    CHECK(f.uniforms[0].pos == 3);
    CHECK(f.uniforms[1].pos == 29);
}

TEST_CASE("WebGL depth requires an opaque strict less full writer, single window and usable shader")
{
    Run x;
    SUBCASE("shader unavailable") { x.prime.m_id = 0; }
    SUBCASE("shader samples textures") { x.prime.m_numSamplers = 1; }
    SUBCASE("ES2") { x.r.m_gles3 = false; }
    SUBCASE("secondary context") { x.r.m_glctx.m_current = true; }
    SUBCASE("stencil") { x.frame.at(0).m_stencil = 1; }
    SUBCASE("wireframe") { x.frame.m_debug = BGFX_DEBUG_WIREFRAME; }
    SUBCASE("first VAO miss") {
        x.r.miss = 1;
        CHECK(x.draw() == 0);
        CHECK(x.r.submitted.empty());
        CHECK(x.bound == &x.color);
        return;
    }
    SUBCASE("flags") {
        for (uint64_t bit : {1,2,4,8,16,32,64,128,256,512,1024}) {
            x.frame.at(0).m_stateFlags ^= bit;
            CHECK(x.draw() == 1);
            CHECK(x.r.submitted.empty());
            x.frame.at(0).m_stateFlags ^= bit;
        }
        return;
    }
    CHECK(x.draw() == 1);
    CHECK(x.r.submitted.empty());
    CHECK(x.bound == &x.color);
}

TEST_CASE("WebGL depth stops at the first unschedulable neighbor and restores GL even on a late miss")
{
    Run x;
    auto& next = x.frame.at(1);
    SUBCASE("different view") { ++x.frame.m_sortKeys[1].m_view; }
    SUBCASE("different program") { ++x.frame.m_sortKeys[1].m_program.idx; }
    SUBCASE("compute") { x.frame.m_sortKeys[1].compute = true; }
    SUBCASE("flags") { next.m_stateFlags |= 2048; }
    SUBCASE("stencil") { ++next.m_stencil; }
    SUBCASE("scissor") { ++next.m_scissor; }
    SUBCASE("extra stream") { next.m_streamMask = 3; }
    SUBCASE("missing stream") { next.m_stream[0].m_handle = {}; }
    SUBCASE("missing indices") { next.m_indexBuffer = {}; }
    SUBCASE("occlusion") { next.m_occlusionQuery.idx = 1; }
    SUBCASE("indirect") { next.m_indirectBuffer.idx = 1; }
    SUBCASE("empty instance stream") { next.m_numInstances = 0; }
    SUBCASE("incomplete triangle") { next.m_numIndices = 2; }
    SUBCASE("uniforms change") { next.m_uniformEnd = 4; }
    SUBCASE("cache miss") { x.r.miss = 2; }
    CHECK(x.draw() == 1);
    CHECK(x.r.submitted.size() == 1);
    CHECK_FALSE(x.bound);
}

TEST_CASE("WebGL depth uses sorted model order, preserves instancing and offsets, and caps each run")
{
    Run x;
    auto& shortDraw = x.frame.at(1);
    shortDraw.m_numInstances = 5;
    shortDraw.m_numIndices = 12;
    x.frame.at(2).shortIndices = false;
    x.frame.at(3).m_numIndices = UINT32_MAX;
    x.frame.at(4).shortIndices = false;
    x.frame.at(4).m_numIndices = UINT32_MAX;
    CHECK(x.draw(1,35) == 33);
    REQUIRE(x.r.submitted.size() == 32);
    REQUIRE(x.state.models.size() == 32);
    for (unsigned i=0; i<32; ++i) CHECK(x.state.models[i] == i+2);
    const auto& rows = x.r.submitted;
    CHECK(rows[0].instances == 5);
    CHECK(rows[0].count == 12);
    CHECK(rows[0].format == GL_UNSIGNED_SHORT);
    CHECK(rows[0].offset == 4);
    CHECK(rows[1].format == GL_UNSIGNED_INT);
    CHECK(rows[1].offset == 12);
    CHECK(rows[2].offset == 0);
    CHECK(rows[2].count == 48);
    CHECK(rows[3].offset == 0);
    CHECK(rows[3].count == 24);
    Run tail;
    tail.prime.m_constantBuffer = nullptr;
    CHECK(tail.draw(33,36) == 36);
    CHECK(tail.r.submitted.size() == 3);
}
}
