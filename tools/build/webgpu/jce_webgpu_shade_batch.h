// One WebGPU render pass, strict LESS, opaque colour writes with a common mask.
// Prime in order. Replay EQUAL in that same order, consuming stencil bit 7
// on the first match (including coincident triangles). No cross-pass owners.
struct BrowserShadeBatch
{
    enum { capacity = 32, maxStreams = 2 };
    struct Streams
    {
        WGPUBuffer buffer[maxStreams];
        uint32_t offset[maxStreams], size[maxStreams], count;
    } current{};

    struct Command
    {
        Streams streams;
        WGPUBuffer index;
        WGPUIndexFormat format;
        WGPURenderPipeline pipeline;
        WGPUBindGroup group;
        uint32_t offsets[2], numOffsets, count, start;
    } commands[capacity];
    uint32_t used = 0;
    uint64_t writeMask = 0;

    bool accepts(uint64_t mask, bool sameScissor) const
    {
        return used == 0 || (used < capacity && sameScissor && writeMask == mask);
    }

    // Buffers are frame-owned. Pipeline and bind group are LRU entries:
    // an intervening lookup can release the last reference before replay.
    void append(uint64_t mask, WGPUBuffer index, WGPUIndexFormat format,
                WGPURenderPipeline pipeline, WGPUBindGroup group,
                uint32_t numOffsets, const uint32_t* offsets, uint32_t count, uint32_t start)
    {
        writeMask = mask;
        wgpuRenderPipelineAddRef(pipeline);
        wgpuBindGroupAddRef(group);
        commands[used++] = {current, index, format, pipeline, group,
                            {numOffsets ? offsets[0] : 0, numOffsets > 1 ? offsets[1] : 0},
                            numOffsets, count, start};
    }

    void flush(WGPURenderPassEncoder pass, WGPURenderPipeline& bound)
    {
        if (!used) return;
        // The last command restores the exact streams and indices tracked
        // by the renderer. For a singleton they are still bound.
        for (uint32_t i = 0; i < used; ++i)
        {
            const Command& cmd = commands[i];
            if (bound != cmd.pipeline)
            {
                WGPU_CHECK(wgpuRenderPassEncoderSetPipeline(pass, cmd.pipeline));
                bound = cmd.pipeline;
            }
            if (used > 1)
            {
                WGPU_CHECK(wgpuRenderPassEncoderSetBindGroup(pass, 0, cmd.group, cmd.numOffsets, cmd.offsets));
                for (uint32_t j = 0; j < cmd.streams.count; ++j)
                {
                    WGPU_CHECK(wgpuRenderPassEncoderSetVertexBuffer(pass, j, cmd.streams.buffer[j],
                                                                   cmd.streams.offset[j], cmd.streams.size[j]));
                }
                WGPU_CHECK(wgpuRenderPassEncoderSetIndexBuffer(pass, cmd.index, cmd.format, 0, WGPU_WHOLE_SIZE));
            }
            WGPU_CHECK(wgpuRenderPassEncoderDrawIndexed(pass, cmd.count, 1, cmd.start, 0, 0));
            wgpuBindGroupRelease(cmd.group);
            wgpuRenderPipelineRelease(cmd.pipeline);
        }
        WGPU_CHECK(wgpuRenderPassEncoderSetStencilReference(pass, 0));
        bound = nullptr;
        used = 0;
    }
};
