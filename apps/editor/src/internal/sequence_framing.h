#pragma once

#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/matrix.hpp>

namespace ludus::editor
{
/// Projected world bounds at one unjittered proof sample. Values use fractions of the output extent.
struct SequenceFraming final
{
    foundation::math::Vector3 SubjectToCameraWorld{};
    foundation::float32 CenterX = 0;
    foundation::float32 Width = 0;
    foundation::float32 Height = 0;
    bool HasBounds = false;
};

enum class SequenceScreenMotion : foundation::uint8
{
    Still,
    Left,
    Right,
};

/// Reject boxes straddling the eye plane. Keep unclipped extents to expose cropping.
[[nodiscard]] SequenceFraming MeasureSequenceFraming(const foundation::math::Aabb3& boundsWorld,
                                                     const foundation::math::Matrix4& worldToClip,
                                                     foundation::math::Vector3 cameraWorld) noexcept;
/// Unsigned change in subject viewing angle in radians between two valid samples.
[[nodiscard]] foundation::float32 MeasureSequenceViewChange(const SequenceFraming& before,
                                                            const SequenceFraming& after) noexcept;
/// Horizontal displacement of the projected center within one continuous shot.
[[nodiscard]] SequenceScreenMotion CompareSequenceMotion(const SequenceFraming& before,
                                                         const SequenceFraming& after) noexcept;
} // namespace ludus::editor
