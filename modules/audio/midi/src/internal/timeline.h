#pragma once

#include <ludus/audio/midi/score.h>

namespace ludus::audio::midi::internal
{
[[nodiscard]] bool IsCancelled(Cancellation cancellation) noexcept;
[[nodiscard]] Diagnostic BuildTimeline(Score& inoutScore, Cancellation cancellation) noexcept;
} // namespace ludus::audio::midi::internal
