#include "internal/presentation.h"
#include "internal/device.h"
#include "internal/measurement.h"
#include <ludus/foundation/base/checked_integer.hpp>

namespace ludus::graphics::rhi::internal
{
using foundation::uint64;
uint64 MapPresentationTime(uint64 before, uint64 host, uint64 after, uint64 displayed) noexcept
{
    if (host == 0 || displayed < host || after < before || after - before > MAX_CLOCK_UNCERTAINTY_NANOSECONDS)
    {
        return 0;
    }
    uint64 result = 0;
    return foundation::core::TryAdd(before + (after - before) / 2, displayed - host, result) == true ? result : 0;
}
uint64 MapCalibratedTime(uint64 host, uint64 display, uint64 uncertainty, uint64 displayed) noexcept
{
    if (host == 0 || display == 0 || displayed == 0 || uncertainty > MAX_CLOCK_UNCERTAINTY_NANOSECONDS)
    {
        return 0;
    }
    uint64 result = 0;
    const bool isRepresentable = displayed < display ? foundation::core::TrySubtract(host, display - displayed, result)
                                                     : foundation::core::TryAdd(host, displayed - display, result);
    return isRepresentable == true ? result : 0;
}
void PresentationHistory::Reset() noexcept
{
    static DeviceOwnerSequence sequences;
    Sequence = sequences.Take();
    Records = {};
}
PresentationFeedback& PresentationHistory::Begin(uint64 submission) noexcept
{
    PresentationFeedback& record = Records[submission % PRESENTATION_HISTORY_SIZE];
    record = { .Submission = submission, .Sequence = Sequence, .State = PresentationState::Pending };
    return record;
}
PresentationFeedback* PresentationHistory::FindPendingOrNull(uint64 submission) noexcept
{
    PresentationFeedback& record = Records[submission % PRESENTATION_HISTORY_SIZE];
    return record.Submission == submission && record.State == PresentationState::Pending ? &record : nullptr;
}
void PresentationHistory::Resolve(uint64 submission,
                                  foundation::time::Timestamp presentedTime,
                                  PresentationState missing) noexcept
{
    PresentationFeedback* recordOrNull = FindPendingOrNull(submission);
    if (recordOrNull != nullptr)
    {
        recordOrNull->PresentedTime = presentedTime;
        recordOrNull->State = presentedTime.Nanoseconds == 0 ? missing : PresentationState::Available;
    }
}
void PresentationHistory::FinishPending(PresentationState state) noexcept
{
    for (PresentationFeedback& record : Records)
    {
        if (record.State == PresentationState::Pending)
        {
            record.State = state;
        }
    }
}
PresentationFeedback PresentationHistory::Read(uint64 submission) const noexcept
{
    const PresentationFeedback& record = Records[submission % PRESENTATION_HISTORY_SIZE];
    if (submission != 0 && record.Submission == submission)
    {
        return record;
    }
    return { .Submission = submission, .Sequence = Sequence };
}
} // namespace ludus::graphics::rhi::internal
