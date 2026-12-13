// Included in RendererContextGL in the staged browser provider.
// The hint supplies the stock, binding-free depth fragment. Always link
// it to the color vertex stage, including all deformation and transforms.
struct DepthPair
{
    ShaderHandle vs = BGFX_INVALID_HANDLE;
    ShaderHandle fs = BGFX_INVALID_HANDLE;
    uint16_t source = kInvalidHandle;
    bool dirty = false;
    bool provider = false;
    ProgramGL* program = nullptr;

    void release()
    {
        if (program)
        {
            program->destroy();
            bx::deleteObject(g_allocator, program);
            program = nullptr;
        }
    }
};

DepthPair m_depthPairs[BGFX_CONFIG_MAX_PROGRAMS];
bool m_pendingDepthPairs = false;

void retireDepthPair(uint16_t index)
{
    auto& pair = m_depthPairs[index];
    if (pair.provider)
    {
        for (auto& other : m_depthPairs)
        {
            if (other.source != index) continue;
            other.release();
            other.source = kInvalidHandle;
            other.dirty = false;
        }
    }
    pair.release();
    pair = DepthPair{};
}

void prepareDepthPairs()
{
    if (!m_pendingDepthPairs) return;
    m_pendingDepthPairs = false;
    for (auto& pair : m_depthPairs)
    {
        if (!pair.dirty) continue;
        pair.dirty = false;
        pair.release();
        if (!isValid(pair.vs) || kInvalidHandle == pair.source) continue;
        const auto fs = m_depthPairs[pair.source].fs;
        if (!isValid(fs) || !m_shaders[fs.idx].m_id || !m_shaders[pair.vs.idx].m_id) continue;
        pair.program = BX_NEW(g_allocator, ProgramGL);
        if (pair.program)
            pair.program->create(m_shaders[pair.vs.idx], m_shaders[fs.idx]);
    }
    finishProgramLinks();
}

// A repeated, identical encoded uniform range reapplies the same material.
// Empty ranges inherit the current values. Leave every reader cursor intact.
// Model/view/projection are predefined and are set separately per draw.
static const char* depthUniformData(Frame* frame, const RenderDraw& draw)
{
    auto* buffer = frame->m_uniformBuffer[draw.m_uniformIdx];
    const uint32_t saved = buffer->getPos();
    buffer->reset(draw.m_uniformBegin);
    const char* bytes = buffer->read(draw.m_uniformEnd - draw.m_uniformBegin);
    buffer->reset(saved);
    return bytes;
}

static bool sameDepthInputs(Frame* frame, const RenderDraw& first, const RenderDraw& next)
{
    if (first.m_stateFlags != next.m_stateFlags || first.m_stencil != next.m_stencil
    ||  first.m_scissor != next.m_scissor || next.m_streamMask != 1
    ||  !isValid(next.m_stream[0].m_handle) || !isValid(next.m_indexBuffer)
    ||  isValid(next.m_occlusionQuery) || isValid(next.m_indirectBuffer)
    ||  next.m_numInstances == 0 || next.m_numIndices < 3)
        return false;
    const uint32_t bytes = next.m_uniformEnd - next.m_uniformBegin;
    return !bytes || (bytes == first.m_uniformEnd - first.m_uniformBegin
        && bx::memCmp(depthUniformData(frame, first), depthUniformData(frame, next), bytes) == 0);
}

// Only scan the immediately following identical opaque state. Any skipped
// draw or ordering boundary ends the group. This pass never consumes a color
// command. The original loop still draws each item with its original state.
int32_t primeDepthRun(Frame* frame, ViewState& state, ProgramGL*& bound,
    ProgramGL& color, ProgramGL& prime, const SortKey& key, const RenderDraw& first,
    int32_t start, int32_t end)
{
    const uint64_t mask = BGFX_STATE_DEPTH_TEST_MASK | BGFX_STATE_WRITE_MASK
        | BGFX_STATE_BLEND_MASK | BGFX_STATE_BLEND_ALPHA_TO_COVERAGE | BGFX_STATE_PT_MASK
        | BGFX_STATE_INTERNAL_OCCLUSION_QUERY;
    if (!prime.m_id || prime.m_numSamplers || !m_gles3 || m_glctx.m_current
    ||  (first.m_stateFlags & mask) != (BGFX_STATE_DEPTH_TEST_LESS | BGFX_STATE_WRITE_MASK)
    ||  first.m_stencil != packStencil(BGFX_STENCIL_NONE, BGFX_STENCIL_NONE)
    ||  (frame->m_debug & BGFX_DEBUG_WIREFRAME))
        return start + 1;

    int32_t done = start;
    for (int32_t i = start; i < end && i - start < 32; ++i)
    {
        SortKey other;
        if (other.decode(frame->m_sortKeys[i], frame->m_viewRemap)
        ||  other.m_view != key.m_view || other.m_program.idx != key.m_program.idx)
            break;
        const auto& draw = frame->m_renderItem[frame->m_sortValues[i]].draw;
        if (!sameDepthInputs(frame, first, draw) || !bindCachedArray(draw, prime, bound))
            break;
        if (i == start)
        {
            setProgram(prime.m_id);
            if (prime.m_constantBuffer) commit(*prime.m_constantBuffer);
            GL_CHECK(glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE) );
            // Offset away from the camera. The color pass keeps strict LESS,
            // so equal-depth overlaps retain their original first writer.
            GL_CHECK(glEnable(GL_POLYGON_OFFSET_FILL) );
            GL_CHECK(glPolygonOffset(0.0f, 4.0f) );
        }
        state.setPredefined<1>(this, key.m_view, prime, frame, draw);
        const uint32_t stride = draw.isIndex16() ? 2 : 4;
        const bool whole = UINT32_MAX == draw.m_numIndices;
        const uint32_t count = whole ? m_indexBuffers[draw.m_indexBuffer.idx].m_size / stride : draw.m_numIndices;
        const uintptr_t offset = whole ? 0 : uintptr_t(draw.m_startIndex) * stride;
        GL_CHECK(glDrawElementsInstanced(GL_TRIANGLES, count,
            draw.isIndex16() ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT,
            reinterpret_cast<const void*>(offset), draw.m_numInstances) );
        done = i + 1;
    }
    if (done != start)
    {
        GL_CHECK(glBindVertexArray(0) );
        GL_CHECK(glPolygonOffset(0.0f, 0.0f) );
        GL_CHECK(glDisable(GL_POLYGON_OFFSET_FILL) );
        GL_CHECK(glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE) );
        setProgram(color.m_id);
    }
    return done;
}
