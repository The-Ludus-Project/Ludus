#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/hash/hash.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/animation/clip.hpp>
#include <ludus/animation/modifiers.hpp>
#include <ludus/animation/skeleton.hpp>
#include <ludus/animation/status.hpp>

namespace ludus::animation::cook
{
/// One authored stance on a horizontal floor. World is relative to the initial trajectory frame.
struct FootPlant final
{
    foundation::uint64 AnkleId = 0;               ///< Target ankle. Its parent and grandparent are the knee and hip.
    foundation::uint32 FirstKey = 0;              ///< Inclusive source sample index.
    foundation::uint32 LastKey = 0;               ///< Inclusive source sample index, greater than FirstKey.
    foundation::math::Vector3 SoleLocal{};        ///< Sole point in the target ankle frame, metres.
    foundation::math::Vector3 AnchorWorld{};      ///< Fixed position of the sole after correction, metres.
    foundation::math::Vector3 PoleWorld{0, 0, 1}; ///< Unit preferred knee bend direction.
};

/// Explicit same-hierarchy mapping for one step. Both rigs use metre units and rest as the retarget reference.
struct StepProfile final
{
    ClipIdentity Identity{}; ///< Caller-owned profile ID and revision. Revise when any mapping or policy changes.
    foundation::Fingerprint128 SourceRig{}; ///< Expected source skeleton compatibility.
    foundation::Fingerprint128 TargetRig{}; ///< Expected target skeleton compatibility.
    foundation::BorrowedView<const foundation::uint64> SourceIds{nullptr,
                                                                 0}; ///< Source joint IDs in target skeleton order.
    foundation::float32 TravelScale = 1; ///< Positive multiplier for the extracted trajectory and pelvis offsets.
    FootPlant Plant{};                   ///< The target sole to measure, also for the uncorrected comparison.
    bool ShouldPlant = true; ///< Solve the stance with a level, forward-facing ankle. False bakes only basis transfer.
};

/// Target-local result and provenance. The runtime needs only the prepared clip.
struct RetargetedStep final
{
    Clip Motion;           ///< Owned clamp clip with the source timeline and events.
    ClipIdentity Source{}; ///< Original clip ID and revision.
    foundation::Fingerprint128
        SourceFingerprint{}; ///< Original motion content, including source skeleton compatibility.
    ClipIdentity Profile{};  ///< Profile ID and revision used to bake Motion.
    FootPlant Contact{};     ///< Target interval, socket and measured onset position, in the initial trajectory frame.
    foundation::float32 PeakHeight = 0; ///< Largest absolute vertical deviation from the requested floor in metres.
    foundation::float32 PeakSlip = 0;   ///< Largest horizontal displacement from the measured onset in metres.
    bool WasCorrected = false;          ///< True if the two-bone correction was requested and passed.
};

/// Repair location for failed bakes. Joint IDs use the indicated skeleton's stable namespace.
struct StepDiagnostic final
{
    foundation::uint64 SourceId = 0;           ///< Source joint for a binding or track error, zero if inapplicable.
    foundation::uint64 TargetId = 0;           ///< Target joint or ankle for a rejected contact, zero if inapplicable.
    foundation::uint32 Key = 0;                ///< Failed sample, or the preceding key for a failed midpoint.
    SolveResult Solve = SolveResult::Inactive; ///< Solver outcome if a contact solve was rejected.
};

/// @brief Bake a rigid, fully sampled clamped step with planar root travel and a single stance.
///
/// Each mapped joint carries its rest-relative rotation about corresponding local axes. Only the root
/// can translate relative to rest. The corrected ankle must reach its anchor at keys and remain within
/// 1 mm at half keys. Use a denser source or reposition the anchor if the contact fails.
/// At most 1,048,576 dense local samples (joint count times key count) are admitted.
/// Inputs are borrowed for this synchronous, allocating offline operation. No thread affinity.
/// @param sourceRig Prepared source skeleton.
/// @param source Prepared clip with an explicit duration key.
/// @param targetRig Prepared skeleton with the same mapped parents and unit scale.
/// @param profile Versioned correspondence and contact. The caller owns SourceIds for the call.
/// @param identity Nonzero output authoring ID and the caller's bake revision.
/// @param outStep Replaced only after clip preparation and target-space checks succeed.
/// @param outDiagnostic Reset on success. On failure identifies the rejected binding or contact where applicable.
/// @return Success, an Animation validation or allocation failure, or OutOfRange for an unsatisfied stance.
[[nodiscard]] AnimationStatus TryRetargetStep(const Skeleton& sourceRig,
                                              const Clip& source,
                                              const Skeleton& targetRig,
                                              const StepProfile& profile,
                                              ClipIdentity identity,
                                              RetargetedStep& outStep,
                                              StepDiagnostic& outDiagnostic) noexcept;
} // namespace ludus::animation::cook
