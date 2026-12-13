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
