#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/gameplay/camera/tracking.hpp>

namespace ludus::gameplay::camera::testing
{
/// Consecutive samples of one recorded handheld camera move, about 100 per second for four seconds.
inline constexpr foundation::usize HANDHELD_SAMPLE_COUNT = 400;
/// Values per recorded sample: time, position X, Y, Z and orientation X, Y, Z, W.
inline constexpr foundation::usize HANDHELD_FIELD_COUNT = 8;
/// Recorded values in ten-thousandths of a second, a metre or a unit quaternion component.
extern const foundation::StaticArray<foundation::int32, HANDHELD_SAMPLE_COUNT * HANDHELD_FIELD_COUNT> HANDHELD_TRACE;

/// One recorded pose in Ludus axes, with its time since the first sample.
[[nodiscard]] TrackingSample MakeHandheldSample(foundation::usize index) noexcept;
} // namespace ludus::gameplay::camera::testing
