// Plans the crossing fixture with one unit of work per animation frame, in both arrival orders, and compares every
// cooked tile with the serial baseline. See
// docs/architecture/procedural-content-generation.md#p5-regional-planning-and-streamed-execution.
#include "region/crossing.h"
#include "region/region_world.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/time/time.hpp>

#include <emscripten.h>
#include <new>

namespace
{
using namespace ludus::world_demo::region;
using ludus::foundation::float64;
using ludus::foundation::int32;
namespace time = ludus::foundation::time;

/// Frames between the first and the second tile, so the planner has to wait for its neighbor.
constexpr uint32 ARRIVAL_DELAY = 12;
/// More frames than any accepted run needs.
constexpr uint32 MAX_FRAMES = 200;

// clang-format off
EM_JS(void, Report, (int32 hasPassed, uint32 frames, uint32 units, uint32 waits, float64 longest, float64 total), {
    const text = (hasPassed ? 'Passed' : 'Failed') + ': ' + frames + ' frames, ' + units + ' planning units, ' + waits
        + ' frames waiting for a tile, longest unit ' + longest.toFixed(3) + ' ms, all units ' + total.toFixed(3)
        + ' ms';
    console.log('LUDUS_WEB_REGION_RESULT ' + text);
    if (typeof document !== 'undefined') {
        const status = document.getElementById('status');
        status.dataset.state = hasPassed ? 'passed' : 'failed';
        status.textContent = text;
    }
});
// clang-format on

struct Trial final
{
    Crossing Draft;
    RegionPlan Serial;
    // One cache per arrival order, so the second does not reuse the first one's stages.
    MemoryGenerationCacheStore WestCache{CACHE_LIMITS};
    MemoryGenerationCacheStore EastCache{CACHE_LIMITS};
    RegionPlanner WestFirst{WestCache};
    RegionPlanner EastFirst{EastCache};
    usize First = 0;
    uint32 Frames = 0;
    uint32 OrderFrames = 0;
    uint32 Units = 0;
    uint32 Waits = 0;
    float64 Longest = 0;
    float64 Total = 0;
};

ludus::foundation::UniquePtr<Trial> gTrial;

bool AreProductsEqual(const RegionPlan& left, const RegionPlan& right)
{
    if (left.Products.GetSize() != right.Products.GetSize())
    {
        return false;
    }
    for (usize tile = 0; tile < left.Products.GetSize(); ++tile)
    {
        if (left.Products[tile].GetSize() != right.Products[tile].GetSize())
        {
            return false;
        }
        for (usize i = 0; i < left.Products[tile].GetSize(); ++i)
        {
            if (left.Products[tile][i] != right.Products[tile][i])
            {
                return false;
            }
        }
    }
    return true;
}

RegionPlanner& GetPlanner(Trial& inoutTrial)
{
    return inoutTrial.First == 0 ? inoutTrial.WestFirst : inoutTrial.EastFirst;
}

bool BeginOrder(Trial& inoutTrial, usize first)
{
    inoutTrial.First = first;
    inoutTrial.OrderFrames = 0;
    RegionPlanner& planner = GetPlanner(inoutTrial);
    return planner.TryBegin(inoutTrial.Draft.Input) == GenerationStatus::Success &&
           planner.TryArrive(inoutTrial.Draft.Tiles[first]) == GenerationStatus::Success;
}

void Finish(bool hasPassed)
{
    const Trial& trial = *gTrial;
    Report(hasPassed == true ? 1 : 0, trial.Frames, trial.Units, trial.Waits, trial.Longest, trial.Total);
    emscripten_cancel_main_loop();
    emscripten_force_exit(hasPassed == true ? 0 : 1);
}

void Frame()
{
    Trial& trial = *gTrial;
    RegionPlanner& planner = GetPlanner(trial);
    ++trial.Frames;
    ++trial.OrderFrames;
    if (trial.Frames > MAX_FRAMES)
    {
        Finish(false);
        return;
    }
    if (trial.OrderFrames == ARRIVAL_DELAY &&
        planner.TryArrive(trial.Draft.Tiles[1 - trial.First]) != GenerationStatus::Success)
    {
        Finish(false);
        return;
    }
    if (planner.GetProgress() == RegionProgress::Waiting)
    {
        ++trial.Waits;
        return;
    }
    const time::Timestamp start = time::Now();
    const RegionProgress progress = planner.Step();
    time::Duration elapsed;
    if (time::TryElapsed(start, time::Now(), elapsed) != time::TimeStatus::Ok || progress == RegionProgress::Failed)
    {
        Finish(false);
        return;
    }
    constexpr float64 MILLISECONDS_PER_SECOND = 1000;
    const float64 milliseconds = time::ToSeconds(elapsed) * MILLISECONDS_PER_SECOND;
    ++trial.Units;
    trial.Total += milliseconds;
    trial.Longest = milliseconds > trial.Longest ? milliseconds : trial.Longest;
    if (progress != RegionProgress::Ready)
    {
        return;
    }
    if (AreProductsEqual(planner.GetPreview(), trial.Serial) == false)
    {
        Finish(false);
        return;
    }
    if (trial.First == 0)
    {
        if (BeginOrder(trial, 1) == false)
        {
            Finish(false);
        }
        return;
    }
    // Load the result as the game does.
    const RegionPlan& plan = planner.GetPreview();
    RegionWorld world;
    Finish(trial.Waits > 0 && world.TryOpen(MakeManifest(plan), START) == true &&
           world.TryLoadTile(plan.Products[1]) == true && world.TryLoadTile(plan.Products[0]) == true);
}
} // namespace

int main()
{
    gTrial.Reset(new (std::nothrow) Trial);
    if (gTrial.Get() == nullptr || gTrial->Draft.Prepare() == false ||
        TryPlanRegionSerial(gTrial->Draft.Input, gTrial->Draft.Tiles, gTrial->Serial) != GenerationStatus::Success ||
        BeginOrder(*gTrial, 0) == false)
    {
        return 1;
    }
    emscripten_set_main_loop(Frame, 0, true);
    return 0;
}
