#pragma once

#include "character_motion.h"

#include <ludus/animation/skin_binding.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/memory/allocation_statistics.hpp>
#include <ludus/foundation/time/time.hpp>

namespace ludus::character_demo::qualification
{
namespace math = foundation::math;
using animation::AnimationStatus;
using foundation::Array;
using foundation::BorrowedView;
using foundation::StaticArray;
using foundation::time::Now;
inline constexpr foundation::logging::LogCategory LOG{"AnimationA6"};
inline constexpr usize BLOCK_WIDTH = 4;
inline constexpr usize MAX_SAMPLES = 960;
inline constexpr usize PERCENT = 100;
inline constexpr usize TAIL = 95;

[[nodiscard]] inline bool IsSameEvent(const animation::ClipEvent& left, const animation::ClipEvent& right) noexcept
{
    return left.EventId == right.EventId && left.Cycle == right.Cycle && left.InstanceId == right.InstanceId &&
           left.TimeSeconds == right.TimeSeconds && left.Direction == right.Direction &&
           left.ActivationId == right.ActivationId;
}

/// Preallocated nearest-rank timings. Only sort after the timed interval.
struct Samples final
{
    StaticArray<uint64, MAX_SAMPLES> Values{};
    usize Count = 0;

    void Add(uint64 nanoseconds) noexcept
    {
        LUDUS_ASSERT(Count < MAX_SAMPLES);
        Values[Count++] = nanoseconds;
    }

    uint64 GetTail() noexcept
    {
        foundation::Sort(Values.GetData(), Count, [](uint64 left, uint64 right) noexcept { return left < right; });
        return Count == 0 ? 0 : Values[(Count * TAIL - 1) / PERCENT];
    }
};

/// Snapshot at quiescent frame boundaries, including worker allocations.
struct Memory final
{
    foundation::AllocationStatistics Containers =
        foundation::GetAllocationStatistics(foundation::GetContainerAllocationDomain());
    foundation::AllocationStatistics System =
        foundation::GetAllocationStatistics(foundation::GetSystemAllocationDomain());

    [[nodiscard]] bool IsUnchanged() const noexcept
    {
        const Memory after;
        const auto isStable = [](const foundation::AllocationStatistics& before,
                                 const foundation::AllocationStatistics& current) noexcept {
            return current.Validity == foundation::AccountingValidity::Valid &&
                   before.AllocationCount == current.AllocationCount && before.FreeCount == current.FreeCount &&
                   before.FailureCount == current.FailureCount && before.RejectedCount == current.RejectedCount;
        };
        return isStable(Containers, after.Containers) && isStable(System, after.System);
    }
};

/// Experimental kernel. The result is unpublished scratch, discarded on any failure.
[[nodiscard]] bool TryBuildBlocks(const animation::SkinBinding& binding,
                                  const animation::ComponentPose& pose,
                                  BorrowedView<math::Affine3> outCandidate) noexcept;
[[nodiscard]] bool TryOffsets(const animation::SkinBinding& binding,
                              const animation::ComponentPose& pose,
                              BorrowedView<const math::Affine3> expected) noexcept;
[[nodiscard]] bool TryQualifyRanges() noexcept;
} // namespace ludus::character_demo::qualification
