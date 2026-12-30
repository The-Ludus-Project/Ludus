#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/procedural/character/human_face.h>

namespace ludus::content::procedural
{
/// Maximum UTF-8 bytes in one authored dialogue clip.
inline constexpr usize MAX_HUMAN_DIALOGUE_BYTES = usize{16} * 1024;
/// Mapping 1 uses this many frames per second. Fractional frames are valid sample times.
inline constexpr uint32 HUMAN_DIALOGUE_RATE = 30;
/// Last admissible frame index for an offline close-up.
inline constexpr uint32 MAX_HUMAN_DIALOGUE_FRAME = 10 * HUMAN_DIALOGUE_RATE;

/// One offline sample. All points include the head turn, in family metres (+X person's left).
struct HumanDialoguePose final
{
    /// Owned surface in the input family's vertex order, including the stationary neck seam.
    foundation::Array<foundation::math::Vector3d> Points;
    /// Posed H2 anchors in HumanFaceFeature order.
    foundation::StaticArray<foundation::math::Vector3d, HUMAN_FACE_FEATURE_COUNT> Features{};
    /// Centre of the left iris on the globe, including gaze.
    foundation::math::Vector3d LeftIris;
    /// Centre of the right iris on the globe, including gaze.
    foundation::math::Vector3d RightIris;
    /// Midpoint of the left eyebrow.
    foundation::math::Vector3d LeftBrow;
    /// Midpoint of the right eyebrow.
    foundation::math::Vector3d RightBrow;
    /// Head-local measurements before applying yaw.
    HumanFaceMeasurements Measurements;
    /// Head-local feature checks and turned surface checks.
    HumanFaceQuality Quality;
    /// Inclusive end of the authored clip in frames.
    uint32 LastFrame = 0;
};

/// Sample a mapping-1 clip on the neutral-adult H2 head. Inputs and clip bytes must stay alive
/// and unchanged during this call. Supply the inputs and accepted identity from TryCookHumanFace.
/// Frame zero is the start. Curves interpolate linearly and hold their endpoints. Missing tracks
/// are neutral. See docs/architecture/phone-performance-capture.md for names, ranges and coordinates.
/// Returns Success only after validating the entire mapping and the sampled geometry. Otherwise
/// outPose and identity stay unchanged. outReport identifies a bad pose control, identity mismatch
/// or geometry failure. Oversized documents return CapacityExceeded. This allocates offline.
[[nodiscard]] GenerationStatus TrySampleHumanDialogue(const HumanFaceInputs& inputs,
                                                      const HumanFace& identity,
                                                      foundation::BorrowedView<const uint8> clip,
                                                      foundation::float64 frame,
                                                      HumanDialoguePose& outPose,
                                                      HumanFaceReport& outReport) noexcept;
} // namespace ludus::content::procedural
