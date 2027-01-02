#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/sequence_content/camera_take.h>
#include <ludus/foundation/containers/array.hpp>

namespace ludus::content::sequence_content::internal
{
using foundation::float64;

/// One tracked take sample placed in the World and on the sequence clock.
struct CameraTakePose final
{
    uint64 CaptureUs = 0;
    uint64 Tick = 0;
    uint64 Origin = 0;
    usize Segment = 0;                    ///< Unbroken run of tracking. Nothing blends across segments.
    gameplay::camera::CameraPose Raw{};   ///< Recorded lens pose in World space.
    gameplay::camera::CameraPose Shown{}; ///< Pose after stabilization, equal to Raw without it.
};

/// Evaluate every tracked sample as live tracking would and split the path at losses, long intervals and new origins.
/// Fills outPoses and the counts, gaps and timing of outReport.
[[nodiscard]] SequenceContentStatus BuildCameraTakePath(const CameraTake& take,
                                                        const CameraTakeImport& settings,
                                                        uint32 ticksPerSecond,
                                                        foundation::Array<CameraTakePose>& outPoses,
                                                        CameraTakeReport& outReport,
                                                        SequenceContentError& outError) noexcept;

/// Smooth Raw into Shown within each segment, keeping segment ends and capture times.
void StabilizeCameraTakePath(uint64 smoothingUs, foundation::Array<CameraTakePose>& inoutPoses) noexcept;

/// Compare the recorded and stabilized paths with the take's marks and fit the tracking scale.
[[nodiscard]] SequenceContentStatus MeasureCameraTakeMarks(const CameraTake& take,
                                                           const CameraTakeImport& settings,
                                                           const foundation::Array<CameraTakePose>& poses,
                                                           CameraTakeReport& inoutReport,
                                                           SequenceContentError& outError) noexcept;

/// Angle in radians between two unit rotations, accurate for small angles.
[[nodiscard]] float64 MeasureAngle(const foundation::math::Quaternion& left,
                                   const foundation::math::Quaternion& right) noexcept;
} // namespace ludus::content::sequence_content::internal
