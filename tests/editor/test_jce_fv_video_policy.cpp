#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>
#include "viewers/jce_fv_video_policy.h"
#include <limits>

TEST_CASE("Ordinary playback advances before checking output readiness")
{
    int advances = 0, checks = 0;
    for (const bool picture_available : {false, true}) {
        const bool ready = fv_video_tick_transport(false, [&]() {
            ++advances;
        }, [&]() {
            CHECK(advances == checks + 1);
            ++checks;
            return picture_available;
        });
        CHECK(ready == picture_available);
    }
    CHECK(advances == 2);
    CHECK(checks == 2);
}

TEST_CASE("An existing buffered seek or nonquiescent voice prevents normal advance")
{
    int advances = 0, admissions = 0;
    CHECK_FALSE(fv_video_tick_transport(true, [&]() { ++advances; }, [&]() {
        ++admissions;
        // Existing reconciler can reject preroll or quiescence even with a picture.
        return false;
    }));
    CHECK(advances == 0);
    CHECK(admissions == 1);
    bool settled = false;
    CHECK(fv_video_tick_transport(true, [&]() {
        CHECK(settled);
        ++advances;
    }, [&]() {
        settled = true;
        return true;
    }));
    CHECK(advances == 1);
}

TEST_CASE("Settle never advances toward future PCM or invalid clocks")
{
    CHECK(fv_video_consumed_settle_delta(.04, .04, 1.0 / 60.0) == 0.0);
    CHECK(fv_video_consumed_settle_delta(.04, .03, 1.0 / 60.0) == 0.0);
    CHECK(fv_video_consumed_settle_delta(.04, .05, 0.0) == 0.0);
    CHECK(fv_video_consumed_settle_delta(.04,
        std::numeric_limits<double>::quiet_NaN(), .02) == 0.0);
    CHECK(fv_video_consumed_settle_delta(
        std::numeric_limits<double>::infinity(), .05, .02) == 0.0);
    CHECK(fv_video_consumed_settle_delta(.04, .05, .02) == doctest::Approx(.01));
    CHECK(fv_video_consumed_settle_delta(.04, 9.0, .02) == .02);
}
