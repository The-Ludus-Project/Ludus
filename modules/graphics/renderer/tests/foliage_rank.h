#pragma once

#include "../src/internal/foliage.h"
#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/foundation/time/time.hpp>

namespace ludus::graphics::renderer::testing
{
using namespace foundation;
/// Test-only candidate from the foliage design. Production retains the addressed random rank.
enum class RankMethod : uint8
{
    Random,
    Spread,
    Unwrapped
};

struct RankPoint final
{
    float32 DistanceSquared = 0;
    float32 Weight = 1;
    usize Index = 0;
};

inline float32 MeasureDistanceSquared(math::Vector3 a, math::Vector3 b, float32 width, bool shouldWrap)
{
    float32 x = math::Abs(a.X - b.X);
    float32 z = math::Abs(a.Z - b.Z);
    if (shouldWrap == true)
    {
        x = math::Min(x, width - x);
        z = math::Min(z, width - z);
    }
    return x * x + z * z;
}

/// Resolve equal scores by canonical placement order. Divide squared distance by local squared
/// spacing using the authored mask's density relative to full density.
inline void RankPage(BorrowedView<const FoliageStand::Root> roots,
                     float32 width,
                     bool hasRamp,
                     RankMethod method,
                     BorrowedView<RankPoint> scratch,
                     BorrowedView<float32> outRanks)
{
    for (usize i = 0; i < roots.GetSize(); ++i)
    {
        const float32 weight = hasRamp == true ? (roots[i].Transform.Translation.X + 10) / 18 : 1;
        scratch[i] = {roots[i].Rank, weight, i};
    }
    if (method == RankMethod::Random)
    {
        Sort(&scratch[0], roots.GetSize(), [](const RankPoint& a, const RankPoint& b) noexcept {
            return a.DistanceSquared == b.DistanceSquared ? a.Index < b.Index : a.DistanceSquared < b.DistanceSquared;
        });
    }
    for (usize step = 0; step < roots.GetSize(); ++step)
    {
        if (method != RankMethod::Random)
        {
            usize best = step;
            for (usize j = step; j < roots.GetSize(); ++j)
            {
                RankPoint& point = scratch[j];
                if (step != 0)
                {
                    const float32 square = MeasureDistanceSquared(roots[point.Index].Transform.Translation,
                                                                  roots[scratch[step - 1].Index].Transform.Translation,
                                                                  width,
                                                                  method == RankMethod::Spread);
                    point.DistanceSquared = math::Min(step == 1 ? square : point.DistanceSquared, square);
                }
                const float32 score = step == 0 ? -point.DistanceSquared : point.DistanceSquared * point.Weight;
                const float32 high =
                    step == 0 ? -scratch[best].DistanceSquared : scratch[best].DistanceSquared * scratch[best].Weight;
                if (score > high || (score == high && point.Index < scratch[best].Index))
                {
                    best = j;
                }
            }
            const RankPoint selected = scratch[best];
            scratch[best] = scratch[step];
            scratch[step] = selected;
        }
        outRanks[scratch[step].Index] = (static_cast<float32>(step) + 0.5F) / static_cast<float32>(roots.GetSize());
    }
}

inline SharedPtr<const FoliageStand> MakeRankedStand(const FoliageStand& source, RankMethod method)
{
    SharedPtr<FoliageStand> copy;
    REQUIRE(TryMakeShared(GetSystemAllocationDomain(), copy) == OwnershipStatus::Ok);
    copy->IsCosmetic = true;
    copy->Domain = source.Domain;
    REQUIRE(copy->Runs.TryAddRange(source.Runs.AsView()) == true);
    REQUIRE(copy->Roots.TryAddRange(source.Roots.AsView()) == true);
    Array<RankPoint> scratch;
    Array<float32> ranks;
    for (const FoliageStand::Run& run : source.Runs)
    {
        REQUIRE(scratch.TryResize(run.Count) == true);
        REQUIRE(ranks.TryResize(run.Count) == true);
        RankPage({source.Roots.GetData() + run.First, run.Count}, 4, true, method, scratch.AsView(), ranks.AsView());
        for (usize j = 0; j < run.Count; ++j)
        {
            copy->Roots[run.First + j].Rank = ranks[j];
        }
    }
    // Recompute isolated pages, in reverse order, using fresh output storage.
    for (usize end = source.Runs.GetSize(); end > 0; --end)
    {
        const FoliageStand::Run& run = source.Runs[end - 1];
        Array<float32> isolated;
        REQUIRE(isolated.TryResize(run.Count) == true);
        REQUIRE(scratch.TryResize(run.Count) == true);
        RankPage({source.Roots.GetData() + run.First, run.Count}, 4, true, method, scratch.AsView(), isolated.AsView());
        for (usize j = 0; j < run.Count; ++j)
        {
            CHECK(copy->Roots[run.First + j].Rank == isolated[j]);
        }
    }
    return copy;
}

inline void MeasureRankCost(const FoliageStand& stand)
{
    const FoliageStand::Run* largest = &stand.Runs[0];
    for (const FoliageStand::Run& run : stand.Runs)
    {
        if (run.Count > largest->Count)
        {
            largest = &run;
        }
    }
    Array<RankPoint> scratch;
    Array<float32> ranks;
    REQUIRE(scratch.TryResize(largest->Count) == true);
    REQUIRE(ranks.TryResize(largest->Count) == true);
    for (const RankMethod method : {RankMethod::Random, RankMethod::Spread, RankMethod::Unwrapped})
    {
        const uint64 start = time::NowTicks();
        RankPage({stand.Roots.GetData() + largest->First, largest->Count},
                 32,
                 false,
                 method,
                 scratch.AsView(),
                 ranks.AsView());
        const uint64 elapsed = time::NowTicks() - start;
        WARN("rank=" << static_cast<uint32>(method) << " roots=" << largest->Count << " ns=" << elapsed << " scratch="
                     << largest->Count * sizeof(RankPoint) << " output=" << largest->Count * sizeof(float32));
    }
}
} // namespace ludus::graphics::renderer::testing
