#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>
#include "jce_webgpu_pacing.h"

TEST_CASE("Explicit frame latency remains fixed under sustained pressure")
{
    JceWebGpuPacing pacing;
    for (unsigned i = 0; i < 64; ++i) pacing.observe(45, false);
    CHECK(pacing.limit(2) == 2);
    CHECK(pacing.limit(1) == 1);
}

TEST_CASE("Burst protection counts unblocked submissions and recovers with hysteresis")
{
    JceWebGpuPacing pacing;
    pacing.automatic = true;
    for (unsigned i = 0; i < 16; ++i) pacing.observe(i == 8 ? 220 : 0, false);
    CHECK(pacing.limit(3) == 3);
    for (unsigned i = 0; i < 15; ++i) pacing.observe(30, false);
    CHECK(pacing.limit(3) == 3);
    pacing.observe(30, false);
    CHECK(pacing.limit(3) == 1);
    for (unsigned i = 0; i < 32; ++i) pacing.observe(9, false);
    CHECK(pacing.limit(3) == 1);
    for (unsigned i = 0; i < 31; ++i) pacing.observe(0, false);
    CHECK(pacing.limit(3) == 1);
    pacing.observe(0, false);
    CHECK(pacing.limit(3) == 3);
}

TEST_CASE("Pipeline creation and background interruptions invalidate partial windows")
{
    JceWebGpuPacing pacing;
    pacing.automatic = true;
    for (unsigned round = 0; round < 4; ++round) {
        for (unsigned i = 0; i < 15; ++i) pacing.observe(26, false);
        pacing.observe(round % 2 ? 6100 : 31, round % 2 == 0);
        CHECK(pacing.limit(3) == 3);
    }
}

TEST_CASE("Saturated automatic latency contracts without a three-completion drain")
{
    JceWebGpuPacing pacing;
    pacing.automatic = true;
    for (unsigned i = 0; i < 16; ++i) pacing.observe(30, false);
    REQUIRE(pacing.limited);
    unsigned pending = 3;
    for (unsigned expected : {2u, 1u}) {
        const unsigned limit = pacing.limit(3, pending);
        REQUIRE(limit == expected);
        const unsigned retire = pending - (limit - 1);
        CHECK(retire == 2);
        pending = pending - retire + 1;
    }
    CHECK(pending == 1);
    CHECK(pacing.limit(3, 0) == 1);
    CHECK(pacing.limit(3, 1) == 1);
    CHECK(pacing.limit(2, 2) == 1);
    CHECK(pacing.limit(1, 1) == 1);
    for (unsigned i = 0; i < 32; ++i) pacing.observe(0, false);
    CHECK(pacing.limit(3, 1) == 3);
}

TEST_CASE("Occupancy never alters explicit latency or increases ring capacity")
{
    JceWebGpuPacing pacing;
    for (unsigned capacity = 1; capacity <= 3; ++capacity)
        for (unsigned pending = 0; pending <= 4; ++pending)
            CHECK(pacing.limit(capacity, pending) == capacity);
    pacing.automatic = pacing.limited = true;
    CHECK(pacing.limit(2, 4) <= 2);
}

TEST_CASE("Clustered browser completions contract before the first full window")
{
    JceWebGpuPacing pacing;
    pacing.automatic = true;
    for (double wait : {0., 0., 0., 47., 0., 16.}) pacing.observe(wait, false);
    REQUIRE(pacing.limit(3, 3) == 3);
    pacing.observe(52, false);
    CHECK(pacing.limit(3, 3) == 2);
    CHECK(pacing.limit(3, 2) == 1);
    for (unsigned i = 0; i < 31; ++i) pacing.observe(0, false);
    CHECK(pacing.limit(3, 0) == 1);
    pacing.observe(0, false);
    CHECK(pacing.limit(3, 0) == 3);
}

TEST_CASE("Short and long waits cannot train across compilation or suspension")
{
    JceWebGpuPacing pacing;
    pacing.automatic = true;
    for (unsigned cycle = 0; cycle < 4; ++cycle) {
        for (double wait : {0., 0., 56.}) pacing.observe(wait, false);
        CHECK(pacing.limit(3) == 3);
        pacing.observe(cycle % 2 ? 5000 : 40, cycle % 2 == 0);
    }
    for (unsigned i = 0; i < 14; ++i) pacing.observe(0, false);
    pacing.observe(36, false);
    pacing.observe(36, false);
    CHECK(pacing.limit(3) == 3);
}

TEST_CASE("Only a rapid arrival after sustained slow isolated completions contracts early")
{
    JceWebGpuPacing pacing;
    pacing.automatic = true;
    for (int i = 0; i < 4; ++i) {
        pacing.submitted(i * 30, 1, false);
        pacing.admit(i * 30 + 7, 1, false);
        CHECK(pacing.limit(3) == 3);
        pacing.completed(i * 30 + 23);
    }
    pacing.submitted(120, 1, false);
    pacing.admit(127, 1, false);
    CHECK(pacing.limit(3) == 1);
    pacing.completed(143);
    for (int i = 0; i < 32; ++i) pacing.observe(0, false);
    CHECK(pacing.limit(3) == 3);
}

TEST_CASE("Isolated timing rejects slow arrivals, explicit limits, cold, overlapping and stale work")
{
    for (int condition = 0; condition < 9; ++condition) {
        JceWebGpuPacing pacing;
        pacing.automatic = condition != 0;
        for (int i = 0; i < 4; ++i) {
            pacing.submitted(i * 30, 1, i == 3 && condition == 1);
            if (i == 3 && condition == 2) pacing.submitted(i * 30 + 6, 2, false);
            pacing.completed(i * 30 + (condition == 3 ? 15 : condition == 4 ? 120 : 22));
        }
        const double start = condition == 5 ? 500 : 120;
        pacing.submitted(start, 1, condition == 6);
        pacing.admit(start + (condition == 7 ? 16 : 8), 1, condition == 8);
        CHECK(pacing.limit(3) == 3);
    }
}

TEST_CASE("Moderate queue pressure preserves overlap and never increases capacity")
{
    JceWebGpuPacing p;
    p.automatic = true;
    for (int i = 0; i < 16; ++i) p.observe(i % 2 ? 20 : 0, false);
    CHECK(p.limit(3, 3) == 2);
    CHECK(p.limit(3, 2) == 2);
    CHECK(p.limit(2, 2) == 2);
    CHECK(p.limit(1, 1) == 1);
    for (int i = 0; i < 64; ++i) p.observe(12, false);
    CHECK(p.limit(3, 2) == 2);
    p.automatic = false;
    CHECK(p.limit(3, 2) == 3);
    p.automatic = true;
    for (int i = 0; i < 31; ++i) p.observe(0, false);
    CHECK(p.limit(3, 1) == 2);
    p.observe(0, false);
    CHECK(p.limit(3, 1) == 3);
}

TEST_CASE("A stable single-frame queue reopens gradually and responds to overload")
{
    JceWebGpuPacing p;
    p.automatic = true;
    for (int i = 0; i < 16; ++i) p.observe(30, false);
    REQUIRE(p.limit(3, 1) == 1);
    for (int i = 0; i < 32; ++i) p.observe(i % 16 ? 12 : 35, false);
    CHECK(p.limit(3, 1) == 1);
    for (int i = 0; i < 31; ++i) p.observe(14, false);
    p.observe(12, true);
    for (int i = 0; i < 31; ++i) p.observe(14, false);
    CHECK(p.limit(3, 1) == 1);
    p.observe(14, false);
    CHECK(p.limit(3, 1) == 2);
    for (int i = 0; i < 32; ++i) p.observe(21, false);
    CHECK(p.limit(3, 2) == 1);
    for (int i = 0; i < 32; ++i) p.observe(13, false);
    CHECK(p.limit(3, 2) == 2);
    for (double wait : {0., 0., 45., 45.}) p.observe(wait, false);
    CHECK(p.limit(3, 2) == 1);
}

TEST_CASE("Paired completions below 32 ms must not alternate indefinitely with free submits")
{
    JceWebGpuPacing p;
    p.automatic = true;
    for (int i = 0; i < 16; ++i) p.observe(i % 2 ? 20 : 0, false);
    REQUIRE(p.limit(3) == 2);
    // One delayed completion is not enough evidence of batching.
    p.observe(25, false);
    p.observe(0, false);
    CHECK(p.limit(3) == 2);
    p.observe(0, false);
    p.observe(24, false);
    CHECK(p.limit(3, 2) == 1);
    // A single in-flight frame looks steady by construction. Do not
    // periodically reintroduce the same hitch under sustained pressure.
    for (int i = 0; i < 128; ++i) p.observe(13, false);
    CHECK(p.limit(3, 1) == 1);
    for (int i = 0; i < 32; ++i) p.observe(2, false);
    CHECK(p.limit(3) == 3);
    for (int i = 0; i < 16; ++i) p.observe(i % 2 ? 20 : 0, false);
    CHECK(p.limit(3) == 2);
}

TEST_CASE("Paired queue rejects partial burst evidence across background or pipeline work")
{
    JceWebGpuPacing p;
    p.automatic = true;
    for (int i = 0; i < 16; ++i) p.observe(i % 2 ? 20 : 0, false);
    REQUIRE(p.limit(3) == 2);
    for (double pause : {4000., 1.}) {
        p.observe(0, false);
        p.observe(25, false);
        p.observe(pause, pause == 1.);
    }
    p.observe(0, false);
    p.observe(26, false);
    CHECK(p.limit(3) == 2);
}

TEST_CASE("A faster producer overlaps a moderately busy GPU without filling the ring")
{
    JceWebGpuPacing p;
    p.automatic = true;
    double t = 0;
    for (double elapsed : {22., 16., 21., 19.}) {
        p.submitted(t, 1, false);
        p.admit(t + 6, 1, false);
        CHECK(p.limit(3) == 3);
        p.completed(t + elapsed);
        t += 30;
    }
    p.submitted(t, 1, false);
    p.admit(t + 10, 1, false);
    CHECK(p.limit(3) == 3);
    p.completed(t + 18);
    t += 30;
    p.submitted(t, 1, false);
    p.admit(t + 7, 1, false);
    CHECK(p.limit(3) == 2);
    CHECK(p.limit(1) == 1);
    for (int i = 0; i < 32; ++i) {
        p.observe(0, false);
        p.submitted(t += 30, 1, false);
        if (i < 31) p.admit(t + 7, 1, false);
        p.completed(t + 17);
    }
    CHECK(p.limit(3) == 3);
}

TEST_CASE("An interrupted service streak cannot restrict a later submission")
{
    for (int condition = 0; condition < 3; ++condition) {
        JceWebGpuPacing p;
        p.automatic = true;
        for (int i = 0; i < 4; ++i) {
            p.submitted(i * 30, 1, false);
            if (i == 2) p.observe(condition == 0 ? 0 : condition == 1 ? 500 : -1, condition == 0);
            p.completed(i * 30 + 18);
        }
        p.submitted(120, 1, false);
        p.admit(128, 1, false);
        CHECK(p.limit(3) == 3);
    }
}

TEST_CASE("Fresh overlap after idle ramps to two before a third submission")
{
    JceWebGpuPacing p;
    p.automatic = true;
    p.submitted(0, 1, false);
    p.completed(12);
    for (int i = 0; i < 15; ++i) p.observe(30, false);
    p.submitted(260, 1, false);
    p.admit(266, 1, false);
    CHECK(p.limit(3) == 3);
    p.submitted(267, 2, false);
    CHECK(p.limit(3, 2) == 2);
    CHECK(p.limit(1) == 1);
    CHECK(p.count == 0);
    p.observe(30, false);
    CHECK(p.limit(3) == 2);
    p.completed(302);
    for (int i = 0; i < 31; ++i) p.observe(1, false);
    CHECK(p.limit(3) == 3);
    // An ordinary overlapping pair cannot continually re-arm the ramp.
    p.submitted(310, 1, false);
    p.submitted(315, 2, false);
    CHECK(p.limit(3) == 3);
}

TEST_CASE("Recovery requires a drained queue and two warm, rapid submissions")
{
    for (unsigned mode = 0; mode < 8; ++mode) {
        JceWebGpuPacing p;
        p.automatic = mode != 0;
        if (mode != 1) {
            p.submitted(0, 1, false);
            p.completed(14);
        }
        const double t = mode == 2 ? 114 : 300;
        p.submitted(t, 1, mode == 3);
        if (mode == 4) p.completed(t + 4);
        p.submitted(t + (mode == 5 ? 10 : mode == 6 ? -1 : 6), mode == 4 ? 1 : 2, mode == 7);
        CHECK(p.limit(3) == 3);
    }
}

TEST_CASE("Only an automatic single-frame limit may record into a spare slot")
{
    JceWebGpuPacing p;
    for (unsigned flags=0; flags<32; ++flags) {
        p.automatic = (flags & 1) != 0;
        p.limited = (flags & 2) != 0;
        p.paired = (flags & 4) != 0;
        const bool cold = (flags & 8) != 0;
        const bool stable = (flags & 16) != 0;
        for (unsigned capacity=1; capacity<=3; ++capacity) {
            for (unsigned pending=0; pending<=capacity; ++pending) {
                const bool allowed = p.canEncodeOffscreen(capacity, pending, cold, stable);
                CHECK(allowed == (flags == 19 && capacity >= 2 && pending == 1));
                if (allowed) {
                    CHECK(p.limit(capacity, pending) == 1);
                    CHECK(pending < capacity);
                }
            }
        }
    }
}

TEST_CASE("Deferred browser work waits once before canvas use or an offscreen-only submit")
{
    for (unsigned views : {0u, 1u, 4u}) {
        JceWebGpuPacing::CanvasGate gate{true};
        unsigned step = 0;
        auto wait = [&]() { CHECK(step == 0); ++step; };
        auto acquire = [&]() { CHECK(step == 1); ++step; };
        // The command encoder may hold texture passes, never the current canvas.
        for (unsigned i=0; i<views; ++i) {
            gate.finish(wait, acquire);
            CHECK(step == 2);
        }
        gate.finish(wait, acquire);
        CHECK(step == 2);
        JceWebGpuPacing::CanvasGate immediate{false};
        immediate.finish(wait, acquire);
        CHECK(step == 2);
    }
}

TEST_CASE("Only leading empty canvas views may move past texture draws")
{
    using Order = JceWebGpuPacing::CanvasOrder;
    auto check = [](const char* keys, const char* expected, bool deferred = true) {
        unsigned count = 0;
        while (keys[count]) ++count;
        const auto order = Order::plan(deferred, count, [&](unsigned i) {
            switch (keys[i]) {
                case 't': return Order::Touch;
                case 'x': return Order::Texture;
                case 'c': return Order::Canvas;
                default: return Order::Barrier;
            }
        });
        for (unsigned i=0; i<count; ++i) {
            const unsigned n = order.source(i);
            REQUIRE(n < count);
            CHECK(n == unsigned(expected[i] - '0'));
        }
        CHECK(order.source(count) == count);
    };
    check("", "");
    check("t", "0");
    check("tt", "01");
    check("tcxx", "0123");
    check("ctxx", "0123");
    check("xctx", "0123");
    check("ttxxxcc", "2340156");
    check("ttxxxcc", "0123456", false);
    check("txxtxc", "120345");
    check("ttxx", "2301");
    check("ttxcx", "20134");
    check("tx!xc", "01234");
    check("!tx", "012");
}
