#pragma once

// Shared World-demo and SDK-replay model for Generation P3 (character families,
// reusable wardrobe outfits and chassis physical compatibility).
// Contract: docs/architecture/procedural-content-generation.md#p3-character-families-and-chassis-assembly.

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/animation/clip.hpp>
#include <ludus/content/procedural/character/aquatic_family.h>
#include <ludus/content/procedural/core/generation_bytes.h>
#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/content/procedural/spatial/chassis_assembly.h>
#include <ludus/content/procedural/spatial/wardrobe_assembly.h>

#include <string_view>

namespace ludus::world_demo::assembly
{
using namespace ludus::content::procedural;

/// Player-facing outfit choice IDs for the P3 wardrobe fixture.
inline constexpr uint32 OUTFIT_COASTAL_SCOUT = 1;
/// Second outfit choice ID selecting three internal slots and reusing the harness part.
inline constexpr uint32 OUTFIT_DEEP_SEA_GUARD = 2;
/// Deliberately absent outfit choice used to exercise fallback and explicit errors.
inline constexpr uint32 OUTFIT_MISSING_CHOICE = 404;

/// Internal runtime slot IDs resolved by one player outfit choice.
inline constexpr uint32 SLOT_TORSO = 1;
/// Shared harness slot reused by both outfits.
inline constexpr uint32 SLOT_HARNESS = 2;
/// Optional dorsal crest slot selected by the deep-sea guard outfit.
inline constexpr uint32 SLOT_CREST = 3;

/// Shared material IDs.
inline constexpr uint32 MATERIAL_SLATE_SHARED = 10;
/// Override dye material ID (uses an extra texture so worst-case cost rises).
inline constexpr uint32 MATERIAL_AMBER_OVERRIDE = 20;
/// Second compatible override dye material ID.
inline constexpr uint32 MATERIAL_KELP_OVERRIDE = 30;
/// Intentionally missing material ID used to trigger binding repair diagnostics.
inline constexpr uint32 MATERIAL_MISSING = 999;

/// Shared harness part ID reused in both outfits.
inline constexpr uint32 PART_HARNESS_CORE = 2001;

/// Rig compatibility bitmask shared by the aquatic character family and wardrobe fixture.
inline constexpr uint64 RIG_MASK_AQUATIC = 1ULL << 0;

/// Aquatic variant presets for the shared-rig swim contract check.
enum class AquaticPreset : uint8
{
    /// Shallow, agile body variant.
    ReefRunner,
    /// Deep-bodied, broad-fin variant.
    DeepKeel,
    /// Deliberate out-of-range body depth used to verify limit reporting and preservation.
    OversizedDepth,
};

/// Saved game-owned outfit choice and per-slot overrides.
struct SavedOutfitState final
{
    /// Active player-facing outfit choice ID.
    uint32 ChoiceId = OUTFIT_COASTAL_SCOUT;
    /// Optional explicit material override for SLOT_HARNESS (zero inherits shared material).
    uint32 HarnessOverrideMaterialId = 0;

    /// Exact equality.
    [[nodiscard]] friend constexpr bool operator==(const SavedOutfitState&, const SavedOutfitState&) noexcept = default;
};

/// Build the authored shape parameters for one aquatic preset.
[[nodiscard]] AquaticShapeParameters MakeAquaticParameters(AquaticPreset preset) noexcept;

/// Build the P3 two-outfit wardrobe catalog on the aquatic rig sockets.
[[nodiscard]] WardrobeCatalog MakeWardrobeCatalog(bool isPartsReversed, bool hasFallback) noexcept;

/// Build the P3 modular scout chassis family specification.
[[nodiscard]] ChassisFamilySpec MakeChassisSpec(bool hasDecorativeEdit, bool shouldViolateGroundClearance) noexcept;

/// Return human-readable display name for a wardrobe material ID.
[[nodiscard]] std::string_view GetMaterialDisplayName(uint32 materialId) noexcept;

/// Return human-readable display name for a wardrobe slot ID.
[[nodiscard]] std::string_view GetSlotDisplayName(uint32 slotId) noexcept;

/// Return human-readable display name for a wardrobe part ID.
[[nodiscard]] std::string_view GetPartDisplayName(uint32 partId) noexcept;

/// Holds the accepted P3 character, wardrobe and chassis state alongside rejected/pending candidates,
/// with undo/redo for game-owned outfit choices and binding repairs.
class AssemblySession final
{
public:
    /// Construct and initialize accepted default variants (ReefRunner, Coastal Scout, valid chassis).
    AssemblySession() noexcept;

    /// Populate accepted default products; returns Success when the fixture is ready.
    [[nodiscard]] GenerationStatus Initialize() noexcept;

    /// Stage and apply a wardrobe outfit choice or override; preserves accepted view on failure.
    [[nodiscard]] GenerationStatus StageWardrobe(uint32 choiceId,
                                                 uint32 harnessOverrideMaterialId,
                                                 bool isPartsReversed,
                                                 bool shouldRecordUndo) noexcept;

    /// Commit the last staged valid wardrobe candidate into the accepted state.
    [[nodiscard]] GenerationStatus AcceptWardrobeCandidate() noexcept;

    /// Clear any pending/rejected wardrobe diagnostic while retaining the accepted view.
    void DiscardWardrobeCandidate() noexcept;

    /// Repair a broken binding using the selected compatible material in one undoable edit.
    [[nodiscard]] GenerationStatus RepairAndAcceptHarnessMaterial(uint32 compatibleMaterialId) noexcept;

    /// Undo the previous wardrobe edit and restage the accepted state.
    [[nodiscard]] bool TryUndoWardrobe() noexcept;

    /// Redo a previously undone wardrobe edit and restage the accepted state.
    [[nodiscard]] bool TryRedoWardrobe() noexcept;

    /// Evaluate a missing outfit choice with or without the authored fallback.
    [[nodiscard]] GenerationStatus
    ProbeMissingChoice(bool hasFallback, ResolvedWardrobe& outResolved, WardrobeDiagnostic& outDiagnostic) noexcept;

    /// Stage one aquatic variant against the shared rig and swim loop; preserves accepted on failure.
    [[nodiscard]] GenerationStatus StageAquaticVariant(AquaticPreset preset) noexcept;

    /// Evaluate chassis assembly with optional decorative edit or clearance fault.
    [[nodiscard]] GenerationStatus StageChassis(bool hasDecorativeEdit, bool shouldViolateGroundClearance) noexcept;

    /// Save accepted outfit choice, resolved wardrobe, aquatic variant and chassis to a directory.
    [[nodiscard]] bool TrySave(std::string_view directory) const noexcept;

    /// Reload saved P3 products from a directory into this session.
    [[nodiscard]] bool TryLoad(std::string_view directory) noexcept;

    /// Current accepted wardrobe product.
    [[nodiscard]] LUDUS_INLINE const ResolvedWardrobe& GetAcceptedWardrobe() const noexcept
    {
        return mAcceptedWardrobe;
    }
    /// Current accepted outfit choice and overrides.
    [[nodiscard]] LUDUS_INLINE const SavedOutfitState& GetAcceptedOutfitState() const noexcept
    {
        return mAcceptedOutfitState;
    }
    /// Most recent wardrobe candidate diagnostic (cleared on acceptance/discard).
    [[nodiscard]] LUDUS_INLINE const WardrobeDiagnostic& GetWardrobeDiagnostic() const noexcept
    {
        return mWardrobeDiagnostic;
    }
    /// Most recent wardrobe cook stage execution stats.
    [[nodiscard]] LUDUS_INLINE const WardrobeCookStats& GetLastWardrobeStats() const noexcept
    {
        return mLastWardrobeStats;
    }
    /// Most expensive outfit choice ID and its cost summary list.
    [[nodiscard]] LUDUS_INLINE uint32 GetWorstOutfitChoiceId() const noexcept
    {
        return mWorstOutfitChoiceId;
    }
    /// Cost summaries for all outfits in the fixture.
    [[nodiscard]] LUDUS_INLINE const foundation::Array<WardrobeCostSummary>& GetOutfitCosts() const noexcept
    {
        return mOutfitCosts;
    }
    /// Whether undo is currently available.
    [[nodiscard]] LUDUS_INLINE bool CanUndo() const noexcept
    {
        return mUndoStack.GetSize() > 0;
    }
    /// Whether redo is currently available.
    [[nodiscard]] LUDUS_INLINE bool CanRedo() const noexcept
    {
        return mRedoStack.GetSize() > 0;
    }
    /// Whether a valid wardrobe candidate differs from or is awaiting acceptance.
    [[nodiscard]] LUDUS_INLINE bool HasPendingWardrobeCandidate() const noexcept
    {
        return mHasPendingWardrobe;
    }
    /// Current accepted aquatic variant.
    [[nodiscard]] LUDUS_INLINE const AquaticVariantCook& GetAcceptedAquatic() const noexcept
    {
        return mAcceptedAquatic;
    }
    /// Baseline ReefRunner variant kept for trajectory comparison.
    [[nodiscard]] LUDUS_INLINE const AquaticVariantCook& GetBaselineAquatic() const noexcept
    {
        return mBaselineAquatic;
    }
    /// Shared swim loop clip.
    [[nodiscard]] LUDUS_INLINE const animation::Clip& GetSwimClip() const noexcept
    {
        return mSwimClip;
    }
    /// Most recent swim evaluation of the accepted aquatic variant.
    [[nodiscard]] LUDUS_INLINE const AquaticSwimEvaluation& GetAcceptedSwim() const noexcept
    {
        return mAcceptedSwim;
    }
    /// Most recent aquatic diagnostic (nonempty after rejected out-of-range variant).
    [[nodiscard]] LUDUS_INLINE const AquaticDiagnostic& GetAquaticDiagnostic() const noexcept
    {
        return mAquaticDiagnostic;
    }
    /// Current accepted chassis assembly.
    [[nodiscard]] LUDUS_INLINE const CookedChassisAssembly& GetAcceptedChassis() const noexcept
    {
        return mAcceptedChassis;
    }
    /// Most recent chassis diagnostic.
    [[nodiscard]] LUDUS_INLINE const ChassisDiagnostic& GetChassisDiagnostic() const noexcept
    {
        return mChassisDiagnostic;
    }
    /// Whether the most recent wardrobe candidate had an error.
    [[nodiscard]] LUDUS_INLINE bool HasWardrobeError() const noexcept
    {
        return mHasWardrobeError;
    }
    /// Whether the most recent aquatic candidate had an error.
    [[nodiscard]] LUDUS_INLINE bool HasAquaticError() const noexcept
    {
        return mHasAquaticError;
    }
    /// Whether the most recent chassis candidate had an error.
    [[nodiscard]] LUDUS_INLINE bool HasChassisError() const noexcept
    {
        return mHasChassisError;
    }

private:
    MemoryGenerationCacheStore mWardrobeCache;
    SavedOutfitState mAcceptedOutfitState;
    SavedOutfitState mCandidateOutfitState;
    ResolvedWardrobe mAcceptedWardrobe;
    ResolvedWardrobe mCandidateWardrobe;
    WardrobeDiagnostic mWardrobeDiagnostic;
    WardrobeCookStats mLastWardrobeStats;
    foundation::Array<WardrobeCostSummary> mOutfitCosts;
    uint32 mWorstOutfitChoiceId = 0;
    foundation::Array<SavedOutfitState> mUndoStack;
    foundation::Array<SavedOutfitState> mRedoStack;
    bool mHasPendingWardrobe = false;
    bool mHasWardrobeError = false;

    AquaticVariantCook mBaselineAquatic;
    AquaticVariantCook mAcceptedAquatic;
    animation::Clip mSwimClip;
    AquaticSwimEvaluation mAcceptedSwim;
    AquaticDiagnostic mAquaticDiagnostic;
    bool mHasAquaticError = false;

    CookedChassisAssembly mAcceptedChassis;
    ChassisDiagnostic mChassisDiagnostic;
    bool mHasChassisError = false;
};
} // namespace ludus::world_demo::assembly
