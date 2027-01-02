#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>

#include <ludus/content/content.h>
#include <ludus/content/procedural/character/human_appearance.h>
#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/content/procedural/core/generation_trace.h>

namespace ludus::content::procedural
{
/// Maximum people in one assignment and maximum search depth.
inline constexpr usize MAX_HUMAN_PEOPLE = 64;
/// Maximum style groups per population.
inline constexpr usize MAX_HUMAN_STYLES = 16;
/// Maximum entries in each body, face, adult stage or per-style cosmetic list.
inline constexpr usize MAX_HUMAN_PRESETS = 32;
/// Hard limit on tentative unlocked style assignments, including retries.
inline constexpr uint32 MAX_HUMAN_ASSIGNMENTS = 65536;

/// One stable nonzero catalog ID and its borrowed H1, H2 or H3 JSON recipe.
struct HumanPreset final
{
    uint32 Id = 0;                                ///< Unique within this list. Never reuse a retired ID.
    foundation::BorrowedView<const uint8> Recipe; ///< Validated by the corresponding cook when selected.
};

/// Absolute adult build for one named stage of one baseline. Face controls stay independent.
struct HumanAdultStage final
{
    ResourceId Name;     ///< Project stage name, unique per baseline body.
    uint32 Baseline = 0; ///< Body preset this variant was authored for.
    uint32 Variant = 0;  ///< Body preset to evaluate instead of accumulating earlier edits.
};

/// A style group with inclusive fit limits and one or more H3 appearances.
struct HumanStyle final
{
    uint32 Id = 0;                                         ///< Persistent nonzero style ID.
    uint16 Weight = 1;                                     ///< Positive relative draw weight before enforcing quotas.
    bool HasQuota = false;                                 ///< Enforce exactly Quota people including locks.
    uint32 Quota = 0;                                      ///< Zero with HasQuota set excludes this style.
    foundation::float64 MinimumStature = 0;                ///< Lower fit bound in metres.
    foundation::float64 MaximumStature = 0;                ///< Upper fit bound in metres, zero for no upper bound.
    foundation::BorrowedView<const HumanPreset> Cosmetics; ///< Stable IDs within this style.
};

/// Shared, immutable project inputs for a roster. Keep all views alive for the call.
struct HumanPopulationPlan final
{
    uint64 Seed = 0;              ///< Root seed for addressed draws.
    uint64 Revision = 0;          ///< Nonzero project revision covering catalogs, quotas, stages and family assets.
    HumanAppearanceInputs Family; ///< Shared H1–H3 documents and maps. All three recipe fields are replaced.
    foundation::BorrowedView<const HumanPreset> Bodies;     ///< Approved baseline and age builds.
    foundation::BorrowedView<const HumanPreset> Faces;      ///< Identity controls.
    foundation::BorrowedView<const HumanAdultStage> Stages; ///< Named adult variants.
    foundation::BorrowedView<const HumanStyle> Styles;      ///< Weighted distribution with optional exact counts.
    uint32 AssignmentLimit = MAX_HUMAN_ASSIGNMENTS;         ///< Work budget, independent of the seed.
};

/// Persistent project data. Games join their own records by Id.
struct HumanPersonRecipe final
{
    uint64 Id = 0;             ///< Unique nonzero persistent identity, also the random scope.
    uint32 Body = 0;           ///< Saved baseline build ID, unchanged by aging.
    uint32 LockedFace = 0;     ///< Explicit face preset, zero to draw. Copy a resolved face here to pin it.
    uint32 LockedStyle = 0;    ///< Explicit group, zero for automatic assignment.
    uint32 CosmeticReroll = 0; ///< Only the cosmetic draw reads this occurrence.
    ResourceId Stage;          ///< Empty for the baseline, otherwise a stage declared for Body.
};

/// Advance just the cosmetic occurrence. Returns false at exhaustion and leaves the recipe unchanged.
[[nodiscard]] bool TryRerollHumanCosmetic(HumanPersonRecipe& inoutRecipe) noexcept;

/// Accepted choices and fingerprints of the actual H1–H3 products.
struct HumanResident final
{
    HumanPersonRecipe Recipe;        ///< Saved inputs, including locks.
    uint32 Body = 0;                 ///< Evaluated build at Recipe.Stage.
    uint32 Face = 0;                 ///< Identity preset, whether drawn or locked.
    uint32 Style = 0;                ///< Assigned style group.
    uint32 Cosmetic = 0;             ///< H3 preset within Style.
    foundation::float64 Stature = 0; ///< Measured metres used for fit.
    GenerationDigest Build;          ///< Evaluated body definition.
    GenerationDigest Identity;       ///< Combined body and face definition.
    GenerationDigest Appearance;     ///< Bound geometry and materials, independent of the person's ID.
};

/// One measured group, including groups with no assignments.
struct HumanStyleCount final
{
    uint32 Style = 0; ///< Stable style ID.
    usize Count = 0;  ///< Accepted people.
};

/// A complete accepted population. Owns its data independently of the cache and plan.
struct HumanPopulation final
{
    foundation::Array<HumanResident> People;   ///< Sorted by persistent ID.
    foundation::Array<HumanStyleCount> Counts; ///< Sorted by style ID.
    usize DistinctAppearances = 0;             ///< Number of different H3 definition digests.
    foundation::Array<uint8> Snapshot;         ///< Canonical save bytes for TryLoadHumanPopulation.
};

/// Why a candidate was rejected or how its distribution changed.
struct HumanPopulationReport final
{
    uint64 Person = 0;                       ///< Affected person, zero for a group or plan failure.
    uint32 Style = 0;                        ///< Affected style, zero for a roster-wide conflict.
    usize Required = 0;                      ///< Exact demand or number of forced assignments.
    usize Available = 0;                     ///< Eligible people or slots left by the quota.
    uint32 Attempts = 0;                     ///< Tentative assignments consumed, including backtracking.
    HumanAppearanceReport Detail;            ///< H1–H3 rejection, including nested face and body diagnostics.
    foundation::Array<uint64> ChangedStyles; ///< Existing people reassigned on success, in ID order.
};

/// Resolve a nonempty roster in stable order, reserving locks before bounded search.
/// Keep the plan and people alive through the call. Cache and trace are single-owner scratch and can
/// change on failure. Replaces inoutPopulation only on Success. The report describes this attempt.
/// InvalidInput rejects duplicate or missing IDs, ConstraintFailed proves an unmet constraint,
/// SearchExhausted leaves feasibility unknown. Also propagates capacity, allocation and cook failures.
/// The cancellation is polled on this thread before each person's body and face, before the styles are assigned and
/// before each person's appearance. A requested stop returns Cancelled.
[[nodiscard]] GenerationStatus TryCookHumanPopulation(const HumanPopulationPlan& plan,
                                                      foundation::BorrowedView<const HumanPersonRecipe> people,
                                                      GenerationCacheStore& inoutCache,
                                                      GenerationTrace& inoutTrace,
                                                      HumanPopulation& inoutPopulation,
                                                      HumanPopulationReport& outReport,
                                                      GenerationCancellation cancellation = {}) noexcept;

/// Replay saved recipes with the original seed and project revision. Rechecks fit and every resolved
/// fingerprint before replacing inoutPopulation. InvalidInput rejects corrupt or stale bytes.
/// Borrowing, scratch, output preservation and other statuses follow TryCookHumanPopulation.
[[nodiscard]] GenerationStatus TryLoadHumanPopulation(const HumanPopulationPlan& plan,
                                                      foundation::BorrowedView<const uint8> snapshot,
                                                      GenerationCacheStore& inoutCache,
                                                      GenerationTrace& inoutTrace,
                                                      HumanPopulation& inoutPopulation,
                                                      HumanPopulationReport& outReport) noexcept;
} // namespace ludus::content::procedural
