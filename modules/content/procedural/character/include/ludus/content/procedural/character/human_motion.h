#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/animation/clip.hpp>
#include <ludus/animation/status.hpp>
#include <ludus/content/content.h>
#include <ludus/content/procedural/character/human_rig.h>

namespace ludus::content::procedural
{
/// Input budget for one rest-relative motion document.
inline constexpr usize MAX_HUMAN_MOTION_BYTES = usize{256} * 1024;
/// Most pose samples per track in one motion.
inline constexpr usize MAX_HUMAN_MOTION_SAMPLES = 256;
/// Most authored contacts in one motion.
inline constexpr usize MAX_HUMAN_CONTACTS = 16;
/// Most matched times one evaluation samples.
inline constexpr uint32 MAX_HUMAN_EVALUATION_SAMPLES = 1024;

/// @brief A socket that the source motion keeps still in the world for part of the timeline.
struct HumanContact final
{
    /// Persistent ID of the held socket.
    uint64 SocketId = 0;
    /// First time of the contact, in seconds.
    foundation::float64 BeginSeconds = 0;
    /// Last time of the contact, in seconds.
    foundation::float64 EndSeconds = 0;
    /// Whether the socket also stays on the sole plane.
    bool IsGrounded = false;
};

/// @brief A motion cooked for one skeleton. Move-only.
struct HumanClip final
{
    /// Animation's validated clip, bound to one skeleton compatibility identity.
    animation::Clip Clip;
    /// The source motion's ID.
    ResourceId Motion;
    /// SHA-256 of the source motion document.
    GenerationDigest Source;
    /// Authored contacts in document order.
    foundation::Array<HumanContact> Contacts;
};

/// @brief How TryCookHumanClip satisfied a request.
enum class HumanClipOutcome : uint8
{
    /// The existing clip came from this motion and its skeleton is compatible, so it was kept.
    Reused,
    /// The motion was cooked for the rig's skeleton.
    Cooked,
};

/// @brief Why a motion was rejected or an evaluation failed. Subject names the track, socket, loop or level.
enum class HumanMotionIssue : uint8
{
    /// Accepted, or the failure is a capacity or allocation failure.
    None,
    /// The document is malformed, exceeds a schema limit or names an unknown joint or socket.
    InvalidDocument,
    /// The motion was authored for another rig or rig revision.
    StaleMotion,
    /// Animation rejected the cooked clip; Animation holds its status.
    InvalidClip,
    /// The clip was cooked for another skeleton. Cook the motion again for this rig.
    StaleClip,
    /// Animation could not sample or pose the clip; Animation holds its status.
    InvalidPose,
    /// Socket Subject slid by Value metres during an authored contact.
    ContactSlip,
    /// Socket Subject left the sole plane by Value metres during a grounded contact.
    GroundGap,
    /// Socket Subject moved Value metres away from the skinned surface it was placed on.
    SocketDrift,
    /// Joint loop Subject shrank to Value times its bind perimeter.
    CollapsedJoint,
    /// Joint loop Subject grew to Value times its bind perimeter.
    StretchedJoint,
    /// Vertex Element of level Subject lies Value metres outside the posed joint bounds.
    EscapedBounds,
    /// Removed vertex Element lies Value metres from the surface of level Subject.
    LevelTransition,
};

/// @brief Explains a rejected motion or evaluation. Fields an issue does not use stay at their defaults.
struct HumanMotionReport final
{
    /// What failed.
    HumanMotionIssue Issue = HumanMotionIssue::None;
    /// The track, socket, loop or level involved, if any.
    ResourceId Subject;
    /// The vertex involved, if any.
    uint32 Element = 0;
    /// Timeline position of the failure, in seconds.
    foundation::float64 TimeSeconds = 0;
    /// The measured value.
    foundation::float64 Value = 0;
    /// The declared limit Value broke, in the same unit.
    foundation::float64 Limit = 0;
    /// Animation's reason for InvalidClip, StaleClip and InvalidPose.
    animation::AnimationStatus Animation = animation::AnimationStatus::Success;
};

/// @brief The largest value of a measurement over the sampled times and when it occurred.
struct HumanMotionPeak final
{
    /// The measured value in metres.
    foundation::float64 Value = 0;
    /// Timeline position in seconds.
    foundation::float64 TimeSeconds = 0;
    /// The canonical vertex involved, if any.
    uint32 Element = 0;
};

/// @brief Deformation of one joint loop over the sampled times.
struct HumanLoopMeasurement final
{
    /// Smallest perimeter divided by the bind perimeter.
    foundation::float64 MinimumRatio = 1;
    /// Largest perimeter divided by the bind perimeter.
    foundation::float64 MaximumRatio = 1;
    /// Largest distance from a removed vertex that the joint influences to the coarsest level's surface.
    HumanMotionPeak LevelDistance;
};

/// @brief What an evaluation measured, all in metres in component or world space.
struct HumanMotionMeasurements final
{
    /// Number of matched times.
    uint32 SampleCount = 0;
    /// Movement during each contact, in the clip's contact order.
    foundation::StaticArray<HumanMotionPeak, MAX_HUMAN_CONTACTS> ContactSlip{};
    /// Distance from the sole plane during each grounded contact, in the clip's contact order.
    foundation::StaticArray<HumanMotionPeak, MAX_HUMAN_CONTACTS> GroundGap{};
    /// Distance between each socket's anchor and the skinned surface, in the rig's socket order.
    foundation::StaticArray<HumanMotionPeak, MAX_HUMAN_SOCKETS> SocketDrift{};
    /// Deformation of each joint loop, in the rig's loop order.
    foundation::StaticArray<HumanLoopMeasurement, MAX_HUMAN_JOINT_LOOPS> Loops{};
    /// Distance from the removed vertices to each level's surface, in level order; zero for the canonical mesh.
    foundation::StaticArray<HumanMotionPeak, MAX_HUMAN_LEVELS> LevelDistance{};
    /// Smallest corner of the posed joint bounds over the motion, without root travel.
    foundation::math::Vector3 BoundsMinimum;
    /// Largest corner of the posed joint bounds over the motion, without root travel.
    foundation::math::Vector3 BoundsMaximum;
    /// Largest distance of a skinned vertex outside the posed joint bounds of its level.
    HumanMotionPeak BoundsEscape;
};

/// @brief Cook a rest-relative motion for a rig, or keep a compatible clip.
///
/// A motion stores each joint's rotation relative to its rest pose, and its root offsets and travel in leg lengths.
/// Cooking composes those rotations with the rig's rest rotations and scales the root by the rig's leg length. When
/// inoutClip already came from this motion document and its skeleton compatibility identity equals the rig's, it is
/// kept. A clip for another skeleton is never relabelled.
/// @param motion UTF-8 motion document, at most MAX_HUMAN_MOTION_BYTES; borrowed during the call.
/// @param rig An accepted rig.
/// @param inoutClip Replaced only when Success reports HumanClipOutcome::Cooked.
/// @param outOutcome Replaced only on Success.
/// @param outReport Reset on Success; otherwise explains a domain failure.
/// @return Success; InvalidInput or ConstraintFailed with outReport set; CapacityExceeded; or OutOfMemory.
[[nodiscard]] GenerationStatus TryCookHumanClip(foundation::BorrowedView<const uint8> motion,
                                                const HumanRig& rig,
                                                HumanClip& inoutClip,
                                                HumanClipOutcome& outOutcome,
                                                HumanMotionReport& outReport) noexcept;

/// @brief Skin every level through a motion at matched times and check the rig's declared limits.
///
/// Samples sampleCount times spread evenly over the clip, including both ends, so two builds that evaluate the same
/// motion are compared at the same times. Contacts are measured in the world, with the clip's root travel applied.
/// @param rig An accepted rig.
/// @param clip A clip cooked for the rig's skeleton.
/// @param sampleCount Between 2 and MAX_HUMAN_EVALUATION_SAMPLES.
/// @param outMeasurements Replaced only on Success.
/// @param outReport Reset on Success; otherwise names the first broken limit and its worst value.
/// @return Success; InvalidInput for an unprepared input or sample count; ConstraintFailed with outReport set; or
///         OutOfMemory.
[[nodiscard]] GenerationStatus TryEvaluateHumanMotion(const HumanRig& rig,
                                                      const HumanClip& clip,
                                                      uint32 sampleCount,
                                                      HumanMotionMeasurements& outMeasurements,
                                                      HumanMotionReport& outReport) noexcept;
} // namespace ludus::content::procedural
