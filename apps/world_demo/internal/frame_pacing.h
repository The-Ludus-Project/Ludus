#pragma once
#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/measurement.h>
#include <ludus/platform/frame_pacing.h>
namespace ludus::world_demo
{
using foundation::uint32;
using foundation::uint64;
using foundation::usize;
/// Largest --pacing-report run; each record is retained until the report is summarized.
inline constexpr usize MAXIMUM_PACING_RECORDS = 100'000;
/// One outer-loop iteration of a --pacing-report run.
struct PacingRecord final
{
    platform::PaceResult Pace;
    /// Reading taken when EndFrame returned for this iteration's frame; meaningful when HasPresented.
    foundation::time::Timestamp PresentReturn;
    bool HasPresented = false;
    foundation::time::Timestamp CpuStart{};
    graphics::rhi::PresentationFeedback Display{};
    bool IsFinal = false;
    bool HasSkippedIterations = false;
};
/// Nearest-rank percentiles of one interval series, in nanoseconds.
struct IntervalDistribution final
{
    usize Count = 0;
    uint64 Minimum = 0;
    uint64 Median = 0;
    uint64 Percentile90 = 0;
    uint64 Percentile99 = 0;
    uint64 Maximum = 0;
    uint64 Mean = 0;
};
/// Summary of a --pacing-report run.
struct PacingSummary final
{
    usize Frames = 0;
    usize Waited = 0;
    usize Late = 0;
    usize Rescheduled = 0;
    usize PresentationPaced = 0;
    /// Baselines, incomplete waits, invalid clocks, regressions and overflows.
    usize Other = 0;
    uint64 EarlyWakes = 0;
    /// Wake minus target for Waited frames: operating-system wake-up lateness.
    IntervalDistribution WakeLateness;
    /// Wake-to-wake intervals between consecutive paced frames.
    IntervalDistribution FrameStart;
    /// EndFrame-return intervals between consecutive presented frames (CPU side, not scanout).
    IntervalDistribution PresentReturn;
    /// Only adjacent, observed submissions from the same surface sequence.
    IntervalDistribution Presented;
    IntervalDistribution Refresh;
    usize VariableRefresh = 0;
};
/// Bounded per-frame pacing measurements for the world reference --pacing-report option.
class PacingReport final
{
public:
    /// Reserve storage for `frames` records and drop earlier records.
    /// Hold reservedSubmissions slots for frames that submit, even during prolonged preparation.
    /// @return false for invalid counts or if the bounded allocation fails.
    [[nodiscard]] bool Reserve(usize frames, usize reservedSubmissions = 0) noexcept;
    /// Append one record; records beyond the reserved capacity are counted as dropped.
    void Record(const PacingRecord& record) noexcept;
    /// Revisit recent pending observations, retaining the CPU readings at their original indices.
    void Poll(graphics::rhi::DeviceHandle device, graphics::rhi::SurfaceHandle surface) noexcept;
    [[nodiscard]] LUDUS_INLINE const foundation::Array<PacingRecord>& GetRecords() const noexcept
    {
        return mRecords;
    }
    /// Compute the summary. Allocates scratch storage proportional to the record count.
    /// @return false when scratch storage cannot be allocated; outSummary is then unchanged.
    [[nodiscard]] bool Summarize(PacingSummary& outSummary) const noexcept;
    [[nodiscard]] LUDUS_INLINE usize GetDroppedRecords() const noexcept
    {
        return mDropped;
    }

private:
    foundation::Array<PacingRecord> mRecords;
    foundation::StaticArray<usize, graphics::rhi::PRESENTATION_HISTORY_SIZE> mPending{};
    usize mPendingCount = 0;
    usize mLimit = 0;
    usize mReservedSubmissions = 0;
    bool mHasSkippedIterations = false;
    usize mDropped = 0;
};
} // namespace ludus::world_demo
