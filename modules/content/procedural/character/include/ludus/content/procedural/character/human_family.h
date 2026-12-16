#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/procedural/core/generation_executor.h>

namespace ludus::content::procedural
{
/// Input budget for one UTF-8 family manifest.
inline constexpr usize MAX_HUMAN_MANIFEST_BYTES = usize{16} * 1024;
/// Input budget for the neutral mesh JSON connected to the family.
inline constexpr usize MAX_HUMAN_MESH_BYTES = usize{256} * 1024;
/// Maximum ordered positions and UV pairs per neutral mesh.
inline constexpr usize MAX_HUMAN_VERTICES = 2048;
/// Maximum triangles in the neutral surface.
inline constexpr usize MAX_HUMAN_TRIANGLES = 4096;
/// Maximum absolute deviation of the barycentric sum from one.
inline constexpr foundation::float64 HUMAN_WEIGHT_TOLERANCE = 1e-9;

/// Surface positions in family-space metres (+Y up, +Z forward, +X person's left).
struct HumanInspection final
{
    /// Crown point in the neutral pose.
    foundation::math::Vector3d Crown;
    /// Contact on the horizontal sole plane.
    foundation::math::Vector3d Sole;
    /// Subject's left shoulder.
    foundation::math::Vector3d LeftShoulder;
    /// Subject's right shoulder.
    foundation::math::Vector3d RightShoulder;
    /// Surface guide for the left eye.
    foundation::math::Vector3d LeftEye;
    /// Surface guide for the right eye.
    foundation::math::Vector3d RightEye;
    /// Crown height above the sole plane in metres.
    foundation::float64 Stature = 0;
    /// Euclidean distance between the two shoulder landmarks in metres.
    foundation::float64 ShoulderBreadth = 0;
    /// Euclidean distance between eye guides in metres.
    foundation::float64 EyeSeparation = 0;
};

/// Validate and cook a version-one human family, publishing its inspection through the procedural coordinator.
/// Both JSON byte views must remain alive and immutable during the call. Use a dedicated, single-owner coordinator.
/// On Success the accepted product identifies the canonical manifest and contains the six evaluated positions.
/// On malformed input, correspondence failure, capacity or executor error, the inspection and accepted generation
/// stay unchanged. The trace may record a failed request. See docs/architecture/human-character-generation.md.
[[nodiscard]] GenerationStatus TryCookHumanFamily(foundation::BorrowedView<const uint8> manifest,
                                                  foundation::BorrowedView<const uint8> mesh,
                                                  GenerationCoordinator& inoutCoordinator,
                                                  GenerationTrace& inoutTrace,
                                                  HumanInspection& outInspection) noexcept;
} // namespace ludus::content::procedural
