#pragma once

#include <ludus/foundation/geometry/distance.hpp>
#include <ludus/foundation/geometry/frame.hpp>
#include <ludus/foundation/geometry/track.hpp>

#include <ludus/gameplay/sequencer/binding.hpp>

namespace ludus::gameplay::sequencer
{
/// Immutable rail owning the prepared geometry, its distance map and optional transported frames.
/// Retain this owner unmoved while evaluating. Const sampling is allocation-free and can be concurrent.
/// Moving, replacing or destroying the rail requires synchronization with readers.
class PreparedCameraRail final
{
public:
    PreparedCameraRail() noexcept = default;                           ///< Construct an empty rail.
    PreparedCameraRail(PreparedCameraRail&& other) noexcept = default; ///< Transfer the rail; other becomes empty.
    PreparedCameraRail& operator=(PreparedCameraRail&& other) noexcept = default; ///< Release and take other's rail.
    PreparedCameraRail(const PreparedCameraRail&) = delete;                       ///< Rail snapshots are not copied.
    PreparedCameraRail& operator=(const PreparedCameraRail&) = delete;            ///< Rail snapshots are not copied.
    ~PreparedCameraRail() = default; ///< Release caches and geometry after readers have finished.

    /// Whether a prepared geometry snapshot and its distance map are present.
    [[nodiscard]] bool IsPrepared() const noexcept;
    /// Estimated total length in World units, or zero for an empty rail.
    [[nodiscard]] foundation::float64 GetLength() const noexcept;

private:
    friend foundation::geometry::GeometryStatus
    TryPrepareCameraRail(foundation::geometry::PreparedPath&& other,
                         const foundation::geometry::DistancePreparation& distance,
                         const foundation::geometry::FramePreparation* framesOrNull,
                         PreparedCameraRail& outRail,
                         foundation::geometry::GeometryDiagnostic* outDiagnosticOrNull) noexcept;

    friend SequenceStatus TryEvaluateSequenceRailCamera(const PreparedSequencePlan& plan,
                                                        SequenceTime time,
                                                        bool shouldLoop,
                                                        foundation::BorrowedView<const struct SequenceRailShot> shots,
                                                        const camera::PhysicalCameraView& view,
                                                        struct SequenceRailCameraSample& outSample) noexcept;

    foundation::geometry::PreparedPath mPath;
    foundation::geometry::PreparedDistanceMap mDistance;
    foundation::geometry::PreparedFrames mFrames;
};

/// Build caches from one prepared path and transfer that path into the rail only on success.
/// The path must be nonempty and its asset coordinates must be World coordinates in World units.
/// Pass frame settings to enable transported orientation, including the seed/up and seam policies.
/// @param other Prepared geometry snapshot, moved from only on Success.
/// @param distance Distance-map precision and work limits.
/// @param framesOrNull Optional settings, borrowed for preparation only.
/// @param outRail Replaced only on Success. A failed build preserves the old rail and source path.
/// @param outDiagnosticOrNull Optional first failed geometry operation's details.
/// @return A distance-map or frame preparation status. Preparation may allocate and has no thread affinity.
[[nodiscard]] foundation::geometry::GeometryStatus
TryPrepareCameraRail(foundation::geometry::PreparedPath&& other,
                     const foundation::geometry::DistancePreparation& distance,
                     const foundation::geometry::FramePreparation* framesOrNull,
                     PreparedCameraRail& outRail,
                     foundation::geometry::GeometryDiagnostic* outDiagnosticOrNull = nullptr) noexcept;

/// Adapt one selection interval. All pointed-to owners must stay alive and unmoved through evaluation.
/// With a rail, position comes from distance. Lens and, when selected, keyed rotation use the sequence sampler.
struct SequenceRailShot final
{
    const PreparedCameraRail* RailOrNull = nullptr; ///< Null uses the ordinary sequence camera for this interval.
    /// Optional time-to-distance track, in seconds from interval start and World units. Holds its endpoints.
    const foundation::geometry::PreparedTrack* TimingOrNull = nullptr;
    foundation::float64 StartDistance = 0.0; ///< Initial distance in World units when TimingOrNull is null.
    foundation::float64 Speed = 0.0; ///< World units per second when TimingOrNull is null. Negative travels backwards.
    /// Reject or Clamp at the distance endpoints. Wrap is valid only for closed geometry.
    foundation::geometry::BoundaryPolicy DistanceBoundary = foundation::geometry::BoundaryPolicy::Reject;
    bool ShouldUseTransportedFrame = false; ///< Aim local -Z at the geometric tangent, even when travelling backwards.
    /// Optional roll track in radians about the tangent, sampled at the same local seconds. Holds its endpoints.
    /// Valid with transported orientation. With no roll track, the authored roll is zero.
    const foundation::geometry::PreparedTrack* RollOrNull = nullptr;
};

/// Camera and evaluation identity at one absolute time. Compare identity across sequential samples to detect cuts.
struct SequenceRailCameraSample final
{
    camera::CameraSample Camera{};       ///< Valid world camera, with existing camera metadata retained.
    SequenceCameraSelection Selection{}; ///< Selected half-open interval and binding.
    foundation::uint64 LoopIndex = 0;    ///< Zero on the initial pass; changes when sequence time wraps.
    bool HasRail = false;                ///< Whether the selected interval used a rail.
    foundation::uint64 PathRevision = 0; ///< Owner-assigned revision of that rail, meaningful when HasRail is true.
    foundation::float64 RequestedDistance = 0.0; ///< World units before the distance boundary policy.
    foundation::float64 RequestedSpeed = 0.0;    ///< World units per second before the distance boundary policy.
};

/// Select and sample the cinematic camera at an absolute sequence time without advancing playback state.
/// A cut takes effect at its exact tick. A rail starts its local timing at its selection interval's start.
/// With looping, time at/after playback start wraps at the exclusive end, retaining fractional ticks.
/// Callers own history resets for explicit seeks, selection/loop changes and revision replacements.
/// @param plan Prepared plan retained for the call.
/// @param time Absolute proper-fraction time in sequence ticks.
/// @param shouldLoop Repeat the entire sequence range when true; otherwise reject times past the end.
/// @param shots Borrowed interval-indexed adapters. Empty uses ordinary cameras; otherwise supply one per interval.
/// @param view Viewport aspect and optional meter reading for a camera with physical settings.
/// @param outSample Replaced only on Success. Evaluation does not allocate or require thread affinity.
/// @return Success; ordinary camera or selection failures; ConflictingWriter for keyed position on a rail camera;
/// Unprepared for a missing rail cache or empty track; InvalidArgument for bad shot settings;
/// BudgetExceeded for distance inversion exhaustion; OutOfRange for unevaluable geometry or distance.
[[nodiscard]] SequenceStatus TryEvaluateSequenceRailCamera(const PreparedSequencePlan& plan,
                                                           SequenceTime time,
                                                           bool shouldLoop,
                                                           foundation::BorrowedView<const SequenceRailShot> shots,
                                                           const camera::PhysicalCameraView& view,
                                                           SequenceRailCameraSample& outSample) noexcept;

/// Sample the cinematic camera for the default view, as TryEvaluateSequenceCamera without a view does.
[[nodiscard]] SequenceStatus TryEvaluateSequenceRailCamera(const PreparedSequencePlan& plan,
                                                           SequenceTime time,
                                                           bool shouldLoop,
                                                           foundation::BorrowedView<const SequenceRailShot> shots,
                                                           SequenceRailCameraSample& outSample) noexcept;
} // namespace ludus::gameplay::sequencer
