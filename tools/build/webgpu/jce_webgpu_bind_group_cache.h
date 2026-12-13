// Browser bgfx provider. The renderer owns this cache for one WebGPU device.
// Dynamic uniform offsets are passed at setBindGroup time and never enter this key.
struct BrowserBindGroupCache
{
    enum { setCount = 128, ways = 4, maxBindings = 2 + BGFX_CONFIG_MAX_TEXTURE_SAMPLERS * 3 };
    enum ResourceKind : uint32_t { buffer, sampler, view };
    struct Binding
    {
        uint64_t object;
        uint64_t size;
        uint32_t slot;
        ResourceKind kind;

        // Keep the C handle alive as well as the GPU resource retained by the group.
        // Emdawn can otherwise recycle wrapper addresses while the group still exists.
        void retain() const
        {
            switch (kind)
            {
            case buffer:  wgpuBufferAddRef((WGPUBuffer)(uintptr_t)object); break;
            case sampler: wgpuSamplerAddRef((WGPUSampler)(uintptr_t)object); break;
            case view:    wgpuTextureViewAddRef((WGPUTextureView)(uintptr_t)object); break;
            }
        }
        void release() const
        {
            switch (kind)
            {
            case buffer:  wgpuBufferRelease((WGPUBuffer)(uintptr_t)object); break;
            case sampler: wgpuSamplerRelease((WGPUSampler)(uintptr_t)object); break;
            case view:    wgpuTextureViewRelease((WGPUTextureView)(uintptr_t)object); break;
            }
        }
    };
    static_assert(sizeof(Binding) == 24, "Bind group key must have no padding");
    struct Entry
    {
        WGPUBindGroup group;
        WGPUBindGroupLayout layout;
        Binding* bindings;
        uint32_t count, hash, lastUsed;

        void clear()
        {
            if (!group) return;
            wgpuBindGroupRelease(group);
            wgpuBindGroupLayoutRelease(layout);
            for (uint32_t i = 0; i < count; ++i) bindings[i].release();
            if (bindings) bx::free(g_allocator, bindings);
            *this = {};
        }
    };
    Entry entries[setCount][ways]{};
    uint32_t frame = 0;

    void invalidate()
    {
        for (auto& set : entries)
            for (Entry& entry : set) entry.clear();
    }

    void beginFrame()
    {
        ++frame;
        // A scene switch can leave cold resources behind even without a surface reset.
        for (uint32_t s = frame % 8; s < setCount; s += 8)
            for (Entry& entry : entries[s])
                if (entry.group && frame - entry.lastUsed > 12) entry.clear();
    }

    WGPUBindGroup get(WGPUDevice device, const WGPUBindGroupDescriptor& desc)
    {
        // This path accepts only the ordinary buffer, sampler and texture entries
        // emitted by createBindGroup. Preserve new or chained descriptors verbatim.
        if (desc.nextInChain || desc.entryCount > maxBindings)
            return wgpuDeviceCreateBindGroup(device, &desc);
        Binding key[maxBindings];
        const uint32_t count = uint32_t(desc.entryCount);
        for (uint32_t i = 0; i < count; ++i)
        {
            const WGPUBindGroupEntry& e = desc.entries[i];
            if (e.nextInChain || e.offset != 0)
                return wgpuDeviceCreateBindGroup(device, &desc);
            if (e.buffer) key[i] = { (uintptr_t)e.buffer, e.size, e.binding, buffer };
            else if (e.sampler) key[i] = { (uintptr_t)e.sampler, 0, e.binding, sampler };
            else if (e.textureView) key[i] = { (uintptr_t)e.textureView, 0, e.binding, view };
            else return wgpuDeviceCreateBindGroup(device, &desc);
        }
        const uint32_t bytes = count * sizeof(Binding);
        bx::HashMurmur3 murmur;
        murmur.begin();
        murmur.add(desc.layout);
        murmur.add(key, bytes);
        const uint32_t hash = murmur.end();
        Entry* victim = nullptr;
        for (Entry& entry : entries[hash % setCount])
        {
            if (entry.group && entry.hash == hash && entry.layout == desc.layout &&
                entry.count == count && (!count || !bx::memCmp(entry.bindings, key, bytes)))
            {
                entry.lastUsed = frame;
                wgpuBindGroupAddRef(entry.group);
                return entry.group;
            }
            if (!victim || !entry.group || (victim->group && frame - entry.lastUsed > frame - victim->lastUsed))
                victim = &entry;
        }
        WGPUBindGroup group = wgpuDeviceCreateBindGroup(device, &desc);
        if (!group) return group;
        Binding* copy = count ? (Binding*)bx::alloc(g_allocator, bytes) : nullptr;
        if (count && !copy) return group;
        victim->clear();
        if (count) bx::memCopy(copy, key, bytes);
        for (uint32_t i = 0; i < count; ++i) copy[i].retain();
        wgpuBindGroupLayoutAddRef(desc.layout);
        wgpuBindGroupAddRef(group);
        *victim = { group, desc.layout, copy, count, hash, frame };
        return group;
    }
};
