#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/gameplay/sequencer/binding.hpp>

/// @file
/// Value-only scene overrides sampled from a prepared sequence.
///
/// A PreparedSequenceScene pairs one PreparedSequencePlan with the parent
/// relationships and base transforms of the catalog it was resolved against.
/// TryExtractSequenceOverrides samples every binding at one absolute time and
/// composes parents before children, so an adapter can apply one complete packet
/// to a candidate extraction. Nothing here reads or writes a World. See
/// docs/architecture/sequencer-cinematics.md, "Extract object overrides".
namespace ludus::gameplay::sequencer
{
/// Default largest accepted float32 position spacing for animated objects, in world units (1/256, about 4 mm
/// when a unit is a metre). Composed positions stay inside it up to 65,536 units from the World origin.
inline constexpr foundation::float64 DEFAULT_SEQUENCE_POSITION_RESOLUTION_WORLD = 1.0 / 256.0;

/// Admission policy for preparing a scene extraction.
struct SequenceExtractionSettings final
{
    /// Limits of the definition and its sampler.
    SequenceDefinitionLimits Limits{};
    /// Largest accepted spacing of float32 world positions for an object whose position is animated; positive.
    foundation::float64 PositionResolutionWorld = DEFAULT_SEQUENCE_POSITION_RESOLUTION_WORLD;
};

/// The complete sampled values of one affected catalog target.
struct SequenceTargetOverride final
{
    /// Index in the catalog's targets.
    foundation::usize TargetIndex = SEQUENCE_NO_INDEX;
    /// Composed parent-to-world transform at the sampled time; identity for a root.
    foundation::math::Affine3 ParentToWorld{};
    /// Composed local-to-world transform, keeping any shear produced by scaled parents.
    foundation::math::Affine3 LocalToWorld{};
    /// Whether the target or one of its ancestors has an animated transform.
    bool HasTransform = false;
    /// Whether an enabled track writes the target's own render inclusion. Visibility is not inherited.
    bool HasVisibility = false;
    /// Sampled render inclusion, or the base value when HasVisibility is false.
    bool IsVisible = true;
};

namespace detail
{
struct SequenceSceneStorage;
}

/// Immutable move-only pairing of a plan with the hierarchy its object overrides need.
///
/// Owns copies of everything it samples and keeps no pointer to the definition or
/// catalog. Const queries are safe concurrently while the owner stays alive and
/// unmoved; replacement requires external synchronization with its readers.
class PreparedSequenceScene final
{
public:
    PreparedSequenceScene() noexcept;  ///< Construct an unprepared owner without allocation.
    ~PreparedSequenceScene() noexcept; ///< Release the owned revision; no readers may remain.
    PreparedSequenceScene(PreparedSequenceScene&& other) noexcept; ///< Transfer ownership; other becomes unprepared.
    PreparedSequenceScene&
    operator=(PreparedSequenceScene&& other) noexcept;            ///< Release this revision and take other's.
    PreparedSequenceScene(const PreparedSequenceScene&) = delete; ///< Revisions are not implicitly copied.
    PreparedSequenceScene& operator=(const PreparedSequenceScene&) = delete; ///< Revisions are not implicitly copied.

    /// Whether an accepted revision is owned.
    [[nodiscard]] bool IsPrepared() const noexcept;
    /// The resolved plan, for camera selection and sampling; unprepared when this is.
    [[nodiscard]] const PreparedSequencePlan& GetPlan() const noexcept;
    /// Number of targets every extraction writes; zero when unprepared or camera-only.
    [[nodiscard]] foundation::usize GetOverrideCount() const noexcept;

private:
    friend SequenceStatus TryPrepareSequenceScene(const SequenceDefinition& definition,
                                                  const SequenceSceneCatalog& catalog,
                                                  const SequenceExtractionSettings& settings,
                                                  PreparedSequenceScene& outScene,
                                                  SequenceDiagnostic& outDiagnostic) noexcept;
    friend SequenceStatus
    TryExtractSequenceOverrides(const PreparedSequenceScene& scene,
                                SequenceTime time,
                                foundation::BorrowedView<SequenceTargetOverride> outOverrides) noexcept;
    foundation::UniquePtr<detail::SequenceSceneStorage> mStorage;
};

/// Resolve a definition against one scene revision and freeze the hierarchy its overrides need.
///
/// Affected targets are those with an active object binding and every descendant of a target whose
/// transform is animated. Only bound targets need an exact local TRS; an unbound ancestor or
/// descendant may use any finite TransformTRS, including negative scale. Float32 positions are
/// checked over every key: when an animated object's composed coordinate can reach a magnitude whose
/// float32 spacing exceeds the requested resolution, preparation fails and names the responsible track.
/// @param definition Borrowed definition; nothing is retained after return.
/// @param catalog Borrowed targets of one scene revision; nothing is retained after return.
/// @param settings Admission policy.
/// @param outScene Replaced only on Success; any accepted revision is preserved on every failure.
/// @param outDiagnostic Replaced on every call; names the failing binding, track(s) or target.
/// @return Success; any TryPrepareSequencePlan failure; InvalidArgument for a nonpositive resolution or a
/// nonfinite base transform; ParentCycle; OutOfRange for a coordinate beyond float32; or
/// InsufficientPrecision with AchievableResolutionWorld. Cold path; allocates; no thread affinity.
[[nodiscard]] SequenceStatus TryPrepareSequenceScene(const SequenceDefinition& definition,
                                                     const SequenceSceneCatalog& catalog,
                                                     const SequenceExtractionSettings& settings,
                                                     PreparedSequenceScene& outScene,
                                                     SequenceDiagnostic& outDiagnostic) noexcept;

/// Sample every affected target at one absolute time, independently of earlier calls.
/// @param scene Prepared owner retained for the call.
/// @param time Proper-fraction authored ticks; the same time always writes the same values.
/// @param outOverrides Exactly GetOverrideCount() caller-owned entries, written completely on Success and
/// unchanged on failure. Parents precede their children; the order is fixed for one prepared scene.
/// @return Success; Unprepared; or InvalidArgument for an improper time or a view of another size.
/// Allocation-free; no thread affinity.
[[nodiscard]] SequenceStatus
TryExtractSequenceOverrides(const PreparedSequenceScene& scene,
                            SequenceTime time,
                            foundation::BorrowedView<SequenceTargetOverride> outOverrides) noexcept;
} // namespace ludus::gameplay::sequencer
