#pragma once

#include "../rigid_qualification_support.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/foundation/memory/allocation_statistics.hpp>
#include <ludus/foundation/time/time.hpp>

namespace ludus::workload
{
using namespace sdk_rigid_test;
using foundation::AllocationStatistics;
using foundation::time::NowTicks;

LUDUS_INLINE AllocationStatistics ReadMemory() noexcept
{
    return foundation::GetAllocationStatistics(foundation::GetContainerAllocationDomain());
}

LUDUS_INLINE bool HasNoGrowth(const AllocationStatistics& before) noexcept
{
    const AllocationStatistics after = ReadMemory();
    return after.Validity == foundation::AccountingValidity::Valid && before.AllocationCount == after.AllocationCount &&
           before.FreeCount == after.FreeCount && before.FailureCount == after.FailureCount &&
           before.RejectedCount == after.RejectedCount;
}

// Each distribution contains 100 or 200 samples. Report nearest ranks and the single worst observation.
inline constexpr usize SAMPLES = 100;
struct Distribution final
{
    StaticArray<uint64, 2 * SAMPLES> Nanoseconds{};
    void Print(const char* name, usize count = SAMPLES) noexcept
    {
        foundation::Sort(Nanoseconds.GetData(), count, [](uint64 first, uint64 second) { return first < second; });
        std::cout << ' ' << name << "_ns=" << Nanoseconds[count / 2 - 1] << '/' << Nanoseconds[count * 95 / 100 - 1]
                  << '/' << Nanoseconds[count * 99 / 100 - 1] << '/' << Nanoseconds[count - 1];
    }
};

bool CheckMotion() noexcept;
bool CheckMeshes() noexcept;
bool CheckDynamics() noexcept;
} // namespace ludus::workload
