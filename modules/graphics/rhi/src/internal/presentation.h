#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/measurement.h>

namespace ludus::graphics::rhi::internal
{
/// Bracket a host clock reading with FoundationTime before submitting a drawable.
/// Return zero for an unreliable calibration or missing/invalid host timestamp.
[[nodiscard]] foundation::uint64 MapPresentationTime(foundation::uint64 before,
                                                     foundation::uint64 host,
                                                     foundation::uint64 after,
                                                     foundation::uint64 displayed) noexcept;
/// Convert a display-clock time through one simultaneous reading of both clocks. The display time may
/// lie on either side of the reading. Return zero when either reading or the display time is missing,
/// the uncertainty exceeds MAX_CLOCK_UNCERTAINTY_NANOSECONDS or the result is not representable.
[[nodiscard]] foundation::uint64 MapCalibratedTime(foundation::uint64 host,
                                                   foundation::uint64 display,
                                                   foundation::uint64 uncertainty,
                                                   foundation::uint64 displayed) noexcept;
/// Only the owner thread touches these records. Callbacks publish to independent storage.
struct PresentationHistory final
{
    foundation::uint64 Sequence = 0;
    foundation::StaticArray<PresentationFeedback, PRESENTATION_HISTORY_SIZE> Records{};

    void Reset() noexcept;
    void Resolve(foundation::uint64 submission,
                 foundation::time::Timestamp presentedTime,
                 PresentationState missing) noexcept;
    void FinishPending(PresentationState state) noexcept;
    PresentationFeedback& Begin(foundation::uint64 submission) noexcept;
    PresentationFeedback* FindPendingOrNull(foundation::uint64 submission) noexcept;
    [[nodiscard]] PresentationFeedback Read(foundation::uint64 submission) const noexcept;
};
[[nodiscard]] bool IsPresentationRequested() noexcept;
[[nodiscard]] PresentationHistory& GetPresentationHistory(foundation::usize slot) noexcept;
} // namespace ludus::graphics::rhi::internal

namespace ludus::graphics::rhi::backend
{
/// Drain completed observations without changing the active surface or waiting for a frame.
void PollPresentation(foundation::usize slot) noexcept;
} // namespace ludus::graphics::rhi::backend
