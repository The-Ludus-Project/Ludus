#include "remote_latency_trace.hpp"

#include <ludus/network/replication/latency.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

namespace
{
using ludus::foundation::float64;
using namespace ludus::network;
using namespace ludus::network::test;

float64 MeasureError(float64 measured, float64 expected)
{
    return measured > expected ? measured - expected : expected - measured;
}

struct PresentationMetrics final
{
    StaticArray<float64, ROUTE_TICKS> Position{};
    float64 PeakAge = 0;
    float64 PeakErrorAtDisplayedTick = 0;
    float64 PeakErrorAtServerTick = 0;
    float64 PeakCorrection = 0;
    float64 SettlingTicks = 0;
    float64 PeakApplicationToFrameTicks = 0;
    uint32 Underflows = 0;
};

float64 BlendPosition(const ReplicationPresentation& presentation)
{
    const float64 earlier = presentation.Earlier.State[0];
    const float64 later = presentation.Later.State[0];
    return earlier + (later - earlier) * presentation.Fraction;
}

PresentationMetrics ReplayPresentation(const SnapshotTrace& trace, float64 phase)
{
    // Thanks to Anthony Steed, Introduction to Networked Graphics (SIGGRAPH Asia 2011,
    // part 3, slides 101–104). Buffer a fixed playout delay and measure its
    // age cost independently of interpolation error and underflow.
    ReplicationHistory history;
    PresentationMetrics metrics;
    usize nextApplication = 0;
    for (uint32 tick = FIRST_PRESENTATION_TICK; tick <= ROUTE_TICKS; ++tick)
    {
        const float64 frame = tick + phase;
        const float64 requested = frame - PLAYOUT_DELAY_TICKS;
        ReplicationPresentation before;
        const PresentationStatus beforeStatus = history.ReadPresentation(requested, before);
        while (nextApplication < trace.ApplicationCount &&
               static_cast<float64>(trace.Applications[nextApplication].ApplicationTick) <= frame)
        {
            const StateApplication& applied = trace.Applications[nextApplication];
            REQUIRE(history.Record(applied.Sample));
            ++nextApplication;
            if (tick > FIRST_PRESENTATION_TICK)
            {
                const float64 applicationToFrame = frame - static_cast<float64>(applied.ApplicationTick);
                if (applicationToFrame > metrics.PeakApplicationToFrameTicks)
                {
                    metrics.PeakApplicationToFrameTicks = applicationToFrame;
                }
            }
        }
        ReplicationPresentation presentation;
        const PresentationStatus status = history.ReadPresentation(requested, presentation);
        REQUIRE(status != PresentationStatus::Unavailable);
        metrics.Underflows += status == PresentationStatus::Underflow ? 1 : 0;
        const float64 position = BlendPosition(presentation);
        const float64 displayed =
            presentation.Earlier.Tick + (presentation.Later.Tick - presentation.Earlier.Tick) * presentation.Fraction;
        CAPTURE(frame, requested, displayed, position);
        CHECK(displayed <= frame);
        metrics.Position[tick - 1] = position;
        const float64 age = frame - displayed;
        const float64 displayedError = MeasureError(position, GetRoutePosition(displayed));
        const float64 currentError = MeasureError(position, GetRoutePosition(frame));
        if (age > metrics.PeakAge)
        {
            metrics.PeakAge = age;
        }
        if (displayedError > metrics.PeakErrorAtDisplayedTick)
        {
            metrics.PeakErrorAtDisplayedTick = displayedError;
        }
        if (currentError > metrics.PeakErrorAtServerTick)
        {
            metrics.PeakErrorAtServerTick = currentError;
        }
        if (beforeStatus != PresentationStatus::Unavailable)
        {
            const float64 correction = MeasureError(position, BlendPosition(before));
            if (correction > metrics.PeakCorrection)
            {
                metrics.PeakCorrection = correction;
            }
        }
        if (frame >= SETTLE_TICK && position != GetRoutePosition(SETTLE_TICK))
        {
            metrics.SettlingTicks = frame - SETTLE_TICK + 1;
        }
    }
    CHECK(metrics.Position.GetLast() == GetRoutePosition(ROUTE_TICKS));
    return metrics;
}

void ReportPresentation(const char* profile, const PresentationMetrics& first, const PresentationMetrics& second)
{
    float64 disagreement = 0;
    for (uint32 tick = FIRST_PRESENTATION_TICK; tick <= ROUTE_TICKS; ++tick)
    {
        const float64 error = MeasureError(first.Position[tick - 1], second.Position[tick - 1]);
        if (error > disagreement)
        {
            disagreement = error;
        }
    }
    INFO(profile << " disagreement=" << disagreement << " age=" << second.PeakAge << " underflows=" << second.Underflows
                 << " displayed error=" << second.PeakErrorAtDisplayedTick
                 << " server-now error=" << second.PeakErrorAtServerTick << " correction=" << second.PeakCorrection
                 << " settling ticks=" << second.SettlingTicks
                 << " application-to-frame ticks=" << second.PeakApplicationToFrameTicks);
    CHECK(second.PeakAge <= MAX_DISPLAY_AGE_TICKS);
    CHECK(second.Underflows <= MAX_PRESENTATION_UNDERFLOWS);
    CHECK(second.PeakErrorAtDisplayedTick <= MAX_DISPLAY_ERROR);
    CHECK(disagreement <= MAX_DISPLAY_ERROR);
}
} // namespace

TEST_CASE("Remote playout separates asymmetric packet arrival and frame phase", "[network][latency]")
{
    const RemoteTraces control = CollectRemoteTraces({});
    const RemoteTraces jittered = CollectRemoteTraces(ASYMMETRIC_LINK);
    LinkConfig reducedJitter = ASYMMETRIC_LINK;
    reducedJitter.JitterUs = 1;
    const RemoteTraces reduced = CollectRemoteTraces(reducedJitter);
    CHECK(control.StalePackets == 1);
    CHECK(jittered.StalePackets > reduced.StalePackets);
    CHECK(jittered.DroppedPackets == reduced.DroppedPackets);
    CHECK(jittered.DroppedPackets > 0);

    const PresentationMetrics controlFirst = ReplayPresentation(control.First, LATE_PRESENTATION_PHASE);
    const PresentationMetrics controlSecond = ReplayPresentation(control.Second, LATE_PRESENTATION_PHASE);
    const PresentationMetrics jitteredFirst = ReplayPresentation(jittered.First, LATE_PRESENTATION_PHASE);
    const PresentationMetrics jitteredSecond = ReplayPresentation(jittered.Second, LATE_PRESENTATION_PHASE);
    const PresentationMetrics earlyFirst = ReplayPresentation(jittered.First, EARLY_PRESENTATION_PHASE);
    const PresentationMetrics earlySecond = ReplayPresentation(jittered.Second, EARLY_PRESENTATION_PHASE);
    ReportPresentation("No loss with a deliberately stale control", controlFirst, controlSecond);
    ReportPresentation("Asymmetric loss and jitter, late presentation", jitteredFirst, jitteredSecond);
    ReportPresentation("Same packet arrivals, early presentation", earlyFirst, earlySecond);
    ReportPresentation("Same drops with reduced jitter",
                       ReplayPresentation(reduced.First, LATE_PRESENTATION_PHASE),
                       ReplayPresentation(reduced.Second, LATE_PRESENTATION_PHASE));
    CHECK(controlFirst.PeakErrorAtDisplayedTick == 0);
    CHECK(controlSecond.PeakErrorAtDisplayedTick == 0);
    CHECK(jitteredSecond.Position != earlySecond.Position);
    CHECK(jitteredSecond.PeakApplicationToFrameTicks == LATE_PRESENTATION_PHASE);
    CHECK(earlySecond.PeakApplicationToFrameTicks == 1 + EARLY_PRESENTATION_PHASE);
}
