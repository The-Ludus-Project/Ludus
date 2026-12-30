#include "region/crossing.h"
#include "region/region_world.h"

#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/time/time.hpp>

namespace
{
using namespace ludus::world_demo::region;
using ludus::foundation::Array;
using ludus::foundation::float64;
namespace time = ludus::foundation::time;

float64 MeasureMilliseconds(time::Timestamp start, time::Timestamp end)
{
    constexpr float64 PER_SECOND = 1000;
    time::Duration elapsed;
    REQUIRE(time::TryElapsed(start, end, elapsed) == time::TimeStatus::Ok);
    return time::ToSeconds(elapsed) * PER_SECOND;
}
/// The fastest of several equal runs. Other programs only lengthen a run, so this is the closest to its own cost.
class FastestRun final
{
public:
    void Add(float64 milliseconds)
    {
        mMilliseconds = mHasRun == true && mMilliseconds < milliseconds ? mMilliseconds : milliseconds;
        mHasRun = true;
    }

    [[nodiscard]] float64 GetMilliseconds() const
    {
        return mMilliseconds;
    }

private:
    float64 mMilliseconds = 0;
    bool mHasRun = false;
};
} // namespace

// Prints the figures of docs/architecture/procedural-content-generation.md#p5-regional-planning-and-streamed-execution.
TEST_CASE("Region cost report", "[.report]")
{
    constexpr usize RUNS = 1001;
    Crossing draft;
    REQUIRE(draft.Prepare() == true);
    const auto report = [](const char* name, const RegionPlan& plan, const FastestRun& fastest) {
        usize bytes = 0;
        for (const Array<uint8>& product : plan.Products)
        {
            bytes += product.GetSize();
        }
        WARN(name << ": settled " << plan.Work.SettledStates << ", peak unit " << plan.Work.PeakUnitStates
                  << ", executed " << plan.Work.Executed << ", reused " << plan.Work.Reused << ", rejected "
                  << plan.Work.RejectedInterfaces << ", route cost " << plan.RouteCost << ", bytes " << bytes
                  << ", fastest ms " << fastest.GetMilliseconds());
    };
    const auto measure = [&](const char* name) {
        WARN(name);
        RegionPlan plan;
        FastestRun serial;
        for (usize i = 0; i < RUNS; ++i)
        {
            const time::Timestamp start = time::Now();
            REQUIRE(TryPlanRegionSerial(draft.Input, draft.Tiles, plan) == GenerationStatus::Success);
            serial.Add(MeasureMilliseconds(start, time::Now()));
        }
        report("serial", plan, serial);
        MemoryGenerationCacheStore warm(CACHE_LIMITS);
        for (const bool isWarm : {false, true})
        {
            FastestRun streamed;
            FastestRun longest;
            for (usize i = 0; i < RUNS; ++i)
            {
                MemoryGenerationCacheStore cold(CACHE_LIMITS);
                RegionPlanner planner(isWarm == true ? warm : cold);
                float64 total = 0;
                float64 peak = 0;
                const auto add = [&](time::Timestamp start) {
                    const float64 elapsed = MeasureMilliseconds(start, time::Now());
                    total += elapsed;
                    peak = elapsed > peak ? elapsed : peak;
                };
                time::Timestamp start = time::Now();
                REQUIRE(planner.TryBegin(draft.Input) == GenerationStatus::Success);
                add(start);
                for (const terrain::TerrainTile& tile : draft.Tiles)
                {
                    start = time::Now();
                    REQUIRE(planner.TryArrive(tile) == GenerationStatus::Success);
                    add(start);
                }
                while (planner.GetProgress() == RegionProgress::Working)
                {
                    start = time::Now();
                    (void)planner.Step();
                    add(start);
                }
                REQUIRE(planner.GetProgress() == RegionProgress::Ready);
                streamed.Add(total);
                longest.Add(peak);
                if (i + 1 == RUNS)
                {
                    report(isWarm == true ? "streamed again" : "streamed", planner.GetPreview(), streamed);
                }
            }
            WARN("  longest call, fastest ms " << longest.GetMilliseconds());
        }
    };
    measure("Authored region");
    draft.CloseNearCrossingFromEast();
    measure("One common crossing");
}
