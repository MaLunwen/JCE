/* Browser-only back pressure. The resource ring keeps its allocated depth.
 * Throttle new work before binding a frame, never discard a recorded draw. */
#ifndef JCE_WEBGPU_PACING_H
#define JCE_WEBGPU_PACING_H

struct JceWebGpuPacing {
    bool automatic = false;
    // Automatic modes: normal ring, two in flight, or a single frame.
    // A pair overlaps CPU recording with GPU work without filling the ring.
    bool paired = false;
    bool limited = false;
    bool pairBatched = false;
    unsigned count = 0;
    unsigned stalls = 0;
    unsigned longWaits = 0;
    unsigned quick = 0;
    double blocked = 0;

    // Only an isolated submission measures service time without queue depth.
    // A producer that suddenly outruns a slow, previously drained GPU can
    // otherwise fill the ring before even one blocked submit is observed.
    double isolatedAt = -1;
    double lastDone = -1;
    unsigned slow = 0;
    unsigned severe = 0;

    void submitted(double now, unsigned pending, bool cold)
    {
        // A long idle interval invalidates service history. If two fresh
        // submissions overlap immediately on resume, hold the pair until
        // observe() can judge this workload. Never reuse pre-idle stalls.
        if (automatic && !limited && !paired && !cold && pending == 2 &&
            lastDone >= 0 && isolatedAt - lastDone > 100 &&
            now >= isolatedAt && now - isolatedAt < 10) {
            paired = true;
            count = stalls = longWaits = quick = 0;
            blocked = 0;
        }
        isolatedAt = -1;
        if (!automatic || limited || cold || pending != 1) {
            slow = severe = 0;
            return;
        }
        if (now < lastDone || now - lastDone > 100) slow = severe = 0;
        isolatedAt = now;
    }

    void completed(double now)
    {
        const double elapsed = now - isolatedAt;
        if (isolatedAt >= 0 && elapsed >= 16 && elapsed < 100) {
            if (slow < 4) ++slow;
            if (elapsed < 20) severe = 0;
            else if (severe < 4) ++severe;
        } else {
            slow = severe = 0;
        }
        // Track every return to idle, including fast or overlapping work.
        lastDone = now;
        isolatedAt = -1;
    }

    void admit(double now, unsigned pending, bool cold)
    {
        if (!automatic || limited || cold || pending != 1 || slow < 4 || isolatedAt < 0)
            return;
        const double age = now - isolatedAt;
        if (age < 0 || age >= 10) return;
        // Start with overlap when the GPU is already using a frame budget.
        // Four consecutive severe samples still trigger the single-frame guard.
        // Never restart the paired observation window for the same mode.
        if (paired && severe < 4) return;
        limited = severe >= 4;
        paired = !limited;
        count = stalls = longWaits = quick = slow = severe = 0;
        blocked = 0;
    }

    // An idle ring slot can hold offscreen commands while the previous
    // submission finishes. Admission to the GPU queue is still serialized.
    bool canEncodeOffscreen(unsigned capacity, unsigned pending,
                            bool cold, bool stableSurface) const
    {
        return automatic && limited && !paired && capacity > 1 &&
               pending == 1 && !cold && stableSurface;
    }

    // Empty canvas views can request a clear even when they have no draw.
    // Rotate just that leading run behind the first texture-only run. Never
    // reorder two canvas operations, touch the sorted frame or drop a clear.
    struct CanvasOrder {
        enum Kind { Touch, Texture, Canvas, Barrier };
        unsigned touches = 0;
        unsigned end = 0;

        template<class Classify>
        static CanvasOrder plan(bool deferred, unsigned count, Classify classify)
        {
            if (!deferred || count < 2) return {};
            unsigned prefix = 0;
            for (unsigned i = 0; i < count; ++i) {
                const Kind kind = classify(i);
                if (i == prefix && kind == Touch) {
                    ++prefix;
                } else if (!prefix || kind == Barrier) {
                    return {};
                } else if (kind != Texture) {
                    return i == prefix ? CanvasOrder{} : CanvasOrder{prefix, i};
                }
            }
            return prefix == count ? CanvasOrder{} : CanvasOrder{prefix, count};
        }

        unsigned source(unsigned i) const
        {
            if (i >= end) return i;
            return i < end - touches ? i + touches : i - (end - touches);
        }
    };

    struct CanvasGate {
        bool deferred;

        template<class Wait, class Acquire>
        void finish(Wait&& wait, Acquire&& acquire)
        {
            if (!deferred) return;
            deferred = false;
            wait();
            acquire();
        }
    };

    unsigned limit(unsigned capacity, unsigned pending = 0) const
    {
        if (!automatic) return capacity;
        if (paired) return capacity > 2 ? 2 : capacity;
        if (!limited) return capacity;
        // At saturation a 3 -> 1 switch would block the submitting thread
        // until all three completions arrive. Retire at most two per submit
        // (one for the new frame and one for contraction). Already retired
        // work needs no extra step. Never enlarge the allocated ring.
        if (pending > 2 && pending <= capacity) return pending - 1;
        return 1;
    }

    /* Queue wait is wall time, including browser notification latency.
     * Count frames without a wait too. Compilation and large interruptions
     * cannot train the controller. Separate entry/exit thresholds prevent
     * oscillation near a single frame budget. */
    void observe(double ms, bool compiling)
    {
        if (!automatic) return;
        if (compiling || !(ms >= 0 && ms < 250)) {
            isolatedAt = -1;
            slow = severe = 0;
            count = stalls = longWaits = quick = 0;
            blocked = 0;
            return;
        }
        blocked += ms;
        if (ms >= 16) ++stalls;
        ++count;
        // When two frames are in flight the host can coalesce completions
        // into a 24 ms wait followed by a free submit. Waiting for a 32 ms
        // stall misses this pattern and leaves frame intervals alternating.
        if (ms >= (paired ? 22.0 : 32.0)) ++longWaits;
        if (ms < 3) ++quick;
        // Preserve the emergency drain for repeated coalesced completions.
        const bool burst = !limited && longWaits >= 2 && quick >= 2
            && blocked >= count * (paired ? 9.0 : 12.0);
        if (!burst && count < (limited || paired ? 32u : 16u)) return;

        const double average = blocked / count;
        // A stable single-frame interval alone does not establish that a
        // second frame is safe after paired completions have batched. Wait
        // for a low-pressure window before retrying overlap in this case.
        if (burst && paired) pairBatched = true;
        if (burst || (!limited && stalls >= 4 && average >= 20.0)) {
            limited = true;
            paired = false;
        } else if ((limited || paired) && average < 6.0) {
            limited = paired = pairBatched = false;
        } else if (limited) {
            // A busy but stable GPU can afford one more submission. Require
            // a full window without repeated double waits before reopening.
            if (!pairBatched && average >= 10.0 && average < 17.0 && longWaits < 2) {
                limited = false;
                paired = true;
            }
        } else if (!paired && stalls >= 4 && average >= 8.0) {
            // A full ring alternates blocked frames with free ones. Reduce
            // depth by one before resorting to synchronous throughput.
            paired = true;
        }
        count = stalls = longWaits = quick = 0;
        blocked = 0;
    }
};
#endif
