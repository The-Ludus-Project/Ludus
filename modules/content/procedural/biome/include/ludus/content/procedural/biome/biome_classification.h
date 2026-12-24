#pragma once

// Environment generation slice EG2: deterministic biome classification over the EG0 shared fields.
//
// A classification recipe enables definitions of a biome library, names an optional fallback for unmatched ground and
// constrains regions by hand. Each lattice sample scores every enabled definition (weight times suitability), applies
// the region constraints, normalizes the surviving scores into integer weight units and feathers the boundaries
// between regions over the definitions' transition widths. A sample's result depends only on the recipe and the static
// fields within the transition reach, so tiles, job order and incremental updates agree with one clean cook.
// Runtime weather is not an input. Contract:
// docs/architecture/environment-generation.md#biome-classification-eg2-implemented.

#include <ludus/foundation/base/core.h>

#include <ludus/content/content.h>
#include <ludus/content/procedural/biome/biome_definition.h>
#include <ludus/content/procedural/core/generation_bytes.h>
#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <string_view>

namespace ludus::content::procedural
{
using foundation::core::uint16;

/// Version of the classification rules and digest encoding; it enters every classifier and result digest.
inline constexpr uint32 BIOME_CLASSIFICATION_VERSION = 1;
/// Units a sample's weights sum to. A power of two, so an exact half stays exact.
inline constexpr uint32 BIOME_WEIGHT_UNITS = uint32{1} << 15U;
/// Most biomes stored for one sample; the smallest shares beyond it are dropped and the rest normalized again.
inline constexpr usize MAX_BIOME_SAMPLE_WEIGHTS = 8;
/// Most manual region constraints in one recipe.
inline constexpr usize MAX_BIOME_CONSTRAINTS = 256;
/// Largest transition reach on one axis, in lattice samples.
inline constexpr uint32 MAX_BIOME_TRANSITION_SAMPLES = 256;
/// Biome index of a sample that no enabled definition or fallback covers.
inline constexpr uint16 BIOME_NO_REGION = 0xFFFF;

/// @brief What a manual region constraint does to the samples it contains.
enum class BiomeConstraintKind : uint8
{
    Lock,    ///< "lock": the region is exactly the named biome, whatever the fields say.
    Exclude, ///< "exclude": the named biome cannot appear; the remaining candidates are classified normally.
};

/// @brief One authored rectangle that overrides classification.
///
/// Bounds are inclusive World metres. Among overlapping locks the highest priority applies, then the lowest ID. Every
/// exclusion containing a sample applies; a lock wins over an exclusion of its biome.
struct BiomeRegionConstraint final
{
    BiomeIdentifier Id{};                                 ///< Stable identity, unique within the recipe.
    BiomeConstraintKind Kind = BiomeConstraintKind::Lock; ///< Effect inside the bounds.
    BiomeIdentifier Biome{};                              ///< Enabled biome that is locked or excluded.
    int32 Priority = 0;                                   ///< Order among overlapping locks; higher first.
    float64 MinimumXMetres = 0;                           ///< Western bound.
    float64 MinimumZMetres = 0;                           ///< Northern bound (World North is -Z).
    float64 MaximumXMetres = 0;                           ///< Eastern bound, at least MinimumXMetres.
    float64 MaximumZMetres = 0;                           ///< Southern bound, at least MinimumZMetres.
};

/// @brief Authored classification settings for one biome library. Biomes and Constraints are sets.
struct BiomeClassificationRecipe final
{
    BiomeIdentifier Id{};                      ///< Recipe identity.
    uint32 Revision = 1;                       ///< Author revision, at least one; not part of the digest.
    foundation::Array<BiomeIdentifier> Biomes; ///< Enabled definitions; empty enables the whole library.
    /// Enabled biome that covers samples where nothing scores; empty reports those samples as uncovered.
    BiomeIdentifier Fallback{};
    /// Whether FlatAspectSuitability is authored. A recipe enabling a curve over terrain.aspect must author it.
    bool HasFlatAspectSuitability = false;
    /// Suitability of every terrain.aspect curve where the ground is flat and has no downhill direction, in [0, 1].
    float64 FlatAspectSuitability = 1;
    foundation::Array<BiomeRegionConstraint> Constraints; ///< At most MAX_BIOME_CONSTRAINTS manual regions.
};

/// Source spelling of a constraint kind, for example "lock".
[[nodiscard]] std::string_view GetBiomeConstraintKindName(BiomeConstraintKind kind) noexcept;
/// Parse a constraint kind spelling; false and outKind unchanged for an unknown name.
[[nodiscard]] bool TryParseBiomeConstraintKind(std::string_view name, BiomeConstraintKind& outKind) noexcept;

/// @brief Validate a recipe against its library.
///
/// Findings target BiomePropertyKind::Recipe, name the property (for example "constraints[ridge].biome") and describe
/// the next step; they have no automatic repair. Their order does not depend on authoring order.
/// @param definitions Library; its own findings come from ValidateBiomeLibrary.
/// @param recipe Recipe to check.
/// @param outDiagnostics Replaced on success; empty when the recipe is valid.
/// @return Success when validation ran; InvalidArgument or AllocationFailed otherwise.
[[nodiscard]] BiomeStatus ValidateBiomeClassificationRecipe(foundation::BorrowedView<const BiomeDefinition> definitions,
                                                            const BiomeClassificationRecipe& recipe,
                                                            BiomeDiagnostics& outDiagnostics) noexcept;

/// @brief Outcome of a classification, inspection, update or comparison.
enum class BiomeClassificationStatus : uint8
{
    Success,               ///< Completed; the outputs are written.
    InvalidArgument,       ///< The classifier is empty, or a region is inverted or outside the field set.
    MissingRequiredSource, ///< An enabled curve reads a required channel with no bound source.
    OutsideDomain,         ///< An input, such as a climate domain, does not cover the terrain.
    InsufficientSupport,   ///< The field set lacks samples within the transition reach of the region.
    LimitExceeded,         ///< A transition reaches further than MAX_BIOME_TRANSITION_SAMPLES at this spacing.
    IncompatibleUpdate,    ///< The base result does not match the base fields, region, lattice or classifier.
    AllocationFailed,      ///< Storage could not be allocated.
};

/// @brief Cause and next step of a failed classification; empty text on success.
struct BiomeClassificationFailure final
{
    bool HasChannel = false;                                              ///< Whether Channel names the input at fault.
    EnvironmentFieldChannel Channel = EnvironmentFieldChannel::Elevation; ///< Input at fault.
    BiomeIdentifier Biome{};                                              ///< First enabled biome that reads Channel.
    content::MessageText Message{};                                       ///< What is wrong.
    content::MessageText Repair{};                                        ///< Concrete next step.
};

/// @brief One biome's share of a sample.
struct BiomeWeight final
{
    uint16 Biome = BIOME_NO_REGION; ///< Index into the classification's biomes, which are ordered by ID.
    uint16 Units = 0;               ///< Share in [1, BIOME_WEIGHT_UNITS].

    /// Whether both fields are equal.
    [[nodiscard]] friend bool operator==(const BiomeWeight&, const BiomeWeight&) noexcept = default;
};

/// @brief Classification of one lattice sample.
struct BiomeSampleWeights final
{
    /// Feathered shares ordered by biome. They sum to BIOME_WEIGHT_UNITS, or the list is empty when uncovered.
    foundation::StaticArray<BiomeWeight, MAX_BIOME_SAMPLE_WEIGHTS> Weights{};
    /// Biome of the region that contains the sample, for single-choice outputs: the highest share before feathering,
    /// and the lowest ID among equal shares. BIOME_NO_REGION when uncovered.
    uint16 Region = BIOME_NO_REGION;
    uint8 WeightCount = 0;      ///< Valid entries of Weights.
    bool IsTie = false;         ///< Whether stable ID order chose Region among equal shares.
    bool IsFallback = false;    ///< Whether nothing scored and the recipe's fallback applies.
    bool IsLocked = false;      ///< Whether a lock applies; feathering then leaves the sample unchanged.
    bool IsConstrained = false; ///< Whether an exclusion removed a biome that would have covered the sample.
    bool IsTruncated = false;   ///< Whether shares beyond MAX_BIOME_SAMPLE_WEIGHTS were dropped.

    /// Whether no enabled biome or fallback covers the sample.
    [[nodiscard]] LUDUS_INLINE bool IsUncovered() const noexcept
    {
        return Region == BIOME_NO_REGION;
    }
    /// Share of a biome in units; zero when absent.
    [[nodiscard]] uint32 GetUnits(usize biome) const noexcept;
    /// Whether every field and every valid weight is equal.
    [[nodiscard]] friend bool operator==(const BiomeSampleWeights&, const BiomeSampleWeights&) noexcept = default;
};

/// @brief Totals of one biome over a classification.
struct BiomeCoverage final
{
    uint64 RegionSamples = 0; ///< Samples whose Region is the biome.
    uint64 WeightUnits = 0;   ///< Sum of the biome's shares; divide by BIOME_WEIGHT_UNITS for equivalent samples.
};

/// @brief Sample counts of a classification.
struct BiomeClassificationSummary final
{
    uint64 UncoveredSamples = 0;                    ///< Samples without any biome.
    terrain::TerrainSampleAddress FirstUncovered{}; ///< First uncovered sample by Z, then X; zero when none.
    uint64 FallbackSamples = 0;                     ///< Samples covered by the fallback.
    uint64 TieSamples = 0;                          ///< Samples whose region was chosen by ID order.
    uint64 LockedSamples = 0;                       ///< Samples inside an applied lock.
    uint64 ConstrainedSamples = 0;                  ///< Samples where an exclusion removed a scoring biome.
    uint64 TruncatedSamples = 0;                    ///< Samples that dropped shares.
};

/// @brief Immutable weights of one lattice region. Move-only owner; reads are safe from several threads.
class BiomeClassification final
{
public:
    /// Create an empty classification without allocation.
    BiomeClassification() noexcept = default;
    /// Transfer the samples, leaving the source empty.
    BiomeClassification(BiomeClassification&& other) noexcept = default;
    /// Replace this result by transfer, leaving a distinct source empty.
    BiomeClassification& operator=(BiomeClassification&& other) noexcept = default;

    /// Whether no region has been classified.
    [[nodiscard]] LUDUS_INLINE bool IsEmpty() const noexcept
    {
        return mSamples.IsEmpty();
    }
    /// Inclusive lattice samples covered; meaningless when empty.
    [[nodiscard]] LUDUS_INLINE const terrain::TerrainSampleRegion& GetRegion() const noexcept
    {
        return mRegion;
    }
    /// Enabled biome IDs in stable order; BiomeWeight::Biome indexes them. Valid while this owner lives unchanged.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const BiomeIdentifier> GetBiomes() const noexcept
    {
        return {mBiomes.GetData(), mBiomes.GetSize()};
    }
    /// Samples in row-major order, +X fastest. Valid while this owner lives unchanged.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const BiomeSampleWeights> GetSamples() const noexcept
    {
        return {mSamples.GetData(), mSamples.GetSize()};
    }
    /// Totals per biome, in GetBiomes() order. Valid while this owner lives unchanged.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const BiomeCoverage> GetCoverage() const noexcept
    {
        return {mCoverage.GetData(), mCoverage.GetSize()};
    }
    /// Counts of uncovered, tied, locked and other notable samples.
    [[nodiscard]] LUDUS_INLINE const BiomeClassificationSummary& GetSummary() const noexcept
    {
        return mSummary;
    }
    /// Digest of the classifier that produced the result.
    [[nodiscard]] LUDUS_INLINE const GenerationDigest& GetClassifierDigest() const noexcept
    {
        return mClassifierDigest;
    }
    /// BiomeClassifier::ComputeInputKey of the producing field set.
    [[nodiscard]] LUDUS_INLINE const GenerationDigest& GetInputKey() const noexcept
    {
        return mInputKey;
    }
    /// SHA-256 of the region, biome IDs and every sample; equal results have equal digests however they were produced.
    [[nodiscard]] LUDUS_INLINE const GenerationDigest& GetDigest() const noexcept
    {
        return mDigest;
    }
    /// @brief Read one sample.
    /// @param sample Global lattice address.
    /// @param outWeights Written only when the address lies inside GetRegion().
    /// @return Whether the sample was read.
    [[nodiscard]] bool TryGetSample(terrain::TerrainSampleAddress sample,
                                    BiomeSampleWeights& outWeights) const noexcept;

private:
    friend struct BiomeClassificationAccess;

    terrain::TerrainSampleRegion mRegion{};
    foundation::Array<BiomeIdentifier> mBiomes;
    foundation::Array<BiomeSampleWeights> mSamples;
    foundation::Array<BiomeCoverage> mCoverage;
    BiomeClassificationSummary mSummary{};
    GenerationDigest mClassifierDigest{};
    GenerationDigest mInputKey{};
    GenerationDigest mDigest{};
};

/// @brief One input value at an inspected sample, in the channel's EG0 units.
struct BiomeInspectedInput final
{
    EnvironmentFieldChannel Channel = EnvironmentFieldChannel::Elevation; ///< Channel an enabled curve reads.
    float64 Value = 0;                                                    ///< Sampled value; zero for flat aspect.
    bool IsNeutralFallback = false; ///< Whether the source is unbound and Value is its declared neutral value.
    bool IsFlatAspect = false;      ///< Whether the ground is flat, so the recipe's flat aspect suitability applies.
};

/// @brief One curve's factor at an inspected sample.
struct BiomeInspectedFactor final
{
    EnvironmentFieldChannel Channel = EnvironmentFieldChannel::Elevation; ///< Channel of the curve.
    float64 Suitability = 0;                                              ///< Factor in [0, 1].
};

/// @brief How one enabled biome fared at an inspected sample.
struct BiomeInspectedCandidate final
{
    BiomeIdentifier Biome{};                                                ///< Definition ID.
    float64 Weight = 0;                                                     ///< Authored relative weight.
    foundation::FixedArray<BiomeInspectedFactor, MAX_BIOME_CURVES> Factors; ///< Curve factors in channel order.
    float64 Score = 0;            ///< Weight times every factor, before constraints.
    BiomeIdentifier ExcludedBy{}; ///< Exclusion that removed the biome here; empty when none.
    uint32 ProposedUnits = 0;     ///< Share after constraints and normalization, before feathering.
    uint32 FinalUnits = 0;        ///< Feathered share, as stored in the classification.
};

/// @brief Why one lattice sample is classified as it is.
struct BiomeInspection final
{
    terrain::TerrainSampleAddress Sample{};                ///< Inspected lattice sample.
    float64 WorldXMetres = 0;                              ///< World X of the sample.
    float64 WorldZMetres = 0;                              ///< World Z of the sample.
    BiomeSampleWeights Result{};                           ///< Stored classification; Region names the winning rule.
    BiomeIdentifier LockedBy{};                            ///< Lock that decides the sample; empty when none.
    foundation::Array<BiomeInspectedInput> Inputs;         ///< Every channel an enabled curve reads, in order.
    foundation::Array<BiomeInspectedCandidate> Candidates; ///< Every enabled biome, in ID order.
};

/// @brief Difference between two classifications of one region.
struct BiomeClassificationChange final
{
    uint64 ChangedSamples = 0;                    ///< Samples whose stored result differs.
    terrain::TerrainSampleRegion ChangedRegion{}; ///< Bounds of those samples; meaningful when ChangedSamples > 0.
};

/// @brief What an incremental update reevaluated and changed.
struct BiomeUpdateReport final
{
    /// Channels whose sampled values differ somewhere in the classification's support, by EnvironmentFieldChannel.
    foundation::StaticArray<bool, ENVIRONMENT_FIELD_CHANNEL_COUNT> ChangedInputs{};
    bool HasInputChange = false;                    ///< Whether any sampled input differs.
    terrain::TerrainSampleRegion InputRegion{};     ///< Bounds of differing inputs, meaningful when HasInputChange.
    uint64 EvaluatedSamples = 0;                    ///< Samples classified again; zero when none needed it.
    terrain::TerrainSampleRegion EvaluatedRegion{}; ///< InputRegion grown by the transition reach, when nonzero.
    BiomeClassificationChange Change{};             ///< Samples whose result changed.
};

/// @brief A validated recipe over resolved definitions, ready to classify. Move-only and immutable once created.
///
/// Every method is const and keeps no shared state, so tiles may be classified concurrently from one field set.
class BiomeClassifier final
{
public:
    /// Create an empty classifier, which classifies nothing.
    BiomeClassifier() noexcept = default;
    /// Transfer the compiled rules, leaving the source empty.
    BiomeClassifier(BiomeClassifier&& other) noexcept = default;
    /// Replace the compiled rules by transfer, leaving a distinct source empty.
    BiomeClassifier& operator=(BiomeClassifier&& other) noexcept = default;

    /// Enabled, base-resolved definitions in ID order. Valid while this owner lives unchanged.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const BiomeDefinition> GetBiomes() const noexcept
    {
        return {mBiomes.GetData(), mBiomes.GetSize()};
    }
    /// Digest of everything that can affect a result: IDs, weights, curves, transitions, fallback, flat aspect
    /// suitability and constraints. Names, revisions, palette slots and authoring order do not enter it.
    [[nodiscard]] LUDUS_INLINE const GenerationDigest& GetDigest() const noexcept
    {
        return mDigest;
    }
    /// Whether an enabled curve reads the channel.
    [[nodiscard]] LUDUS_INLINE bool IsChannelUsed(EnvironmentFieldChannel channel) const noexcept
    {
        return mIsChannelUsed[static_cast<usize>(channel)];
    }
    /// Farthest distance, in metres, at which one sample can influence another through a transition.
    [[nodiscard]] LUDUS_INLINE float64 GetTransitionReachMetres() const noexcept
    {
        return mReachMetres;
    }

    /// @brief Cache key of a field set as this classifier sees it.
    ///
    /// Covers the classifier digest, the lattice and the digests of the channels it reads. Weather ticks and channels
    /// no enabled curve reads leave it unchanged.
    [[nodiscard]] GenerationDigest ComputeInputKey(const EnvironmentFieldSet& fieldSet) const noexcept;

    /// @brief Field samples needed to classify a region: the region grown by the transition reach, clipped to the
    /// terrain domain.
    /// @param fieldSet Any field set of the terrain, including the tile itself.
    /// @param region Inclusive samples to classify, inside the terrain domain.
    /// @param outSupport Region a tile field set must cover; written only on Success.
    /// @param outFailure Replaced; names the reason on failure.
    /// @return Success, InvalidArgument, MissingRequiredSource without terrain, or LimitExceeded.
    [[nodiscard]] BiomeClassificationStatus TryGetSupportRegion(const EnvironmentFieldSet& fieldSet,
                                                                const terrain::TerrainSampleRegion& region,
                                                                terrain::TerrainSampleRegion& outSupport,
                                                                BiomeClassificationFailure& outFailure) const noexcept;

    /// @brief Classify a lattice region.
    /// @param fieldSet Fields covering TryGetSupportRegion of the region; borrowed for the call.
    /// @param region Inclusive samples to classify.
    /// @param outClassification Replaced only on Success. Uncovered samples are not a failure; see its summary.
    /// @param outFailure Replaced; names the reason and a next step on failure.
    [[nodiscard]] BiomeClassificationStatus TryClassify(const EnvironmentFieldSet& fieldSet,
                                                        const terrain::TerrainSampleRegion& region,
                                                        BiomeClassification& outClassification,
                                                        BiomeClassificationFailure& outFailure) const noexcept;

    /// @brief Explain the classification of the lattice sample nearest to a World position.
    /// @param fieldSet Fields covering the sample's transition reach; borrowed for the call.
    /// @param worldXMetres World X position in metres.
    /// @param worldZMetres World Z position in metres.
    /// @param outInspection Replaced only on Success; Result equals the stored sample of TryClassify.
    /// @param outFailure Replaced; names the reason and a next step on failure.
    [[nodiscard]] BiomeClassificationStatus TryInspect(const EnvironmentFieldSet& fieldSet,
                                                       float64 worldXMetres,
                                                       float64 worldZMetres,
                                                       BiomeInspection& outInspection,
                                                       BiomeClassificationFailure& outFailure) const noexcept;

    /// @brief Reclassify only what a change to the fields can reach.
    ///
    /// Compares the sampled inputs of both field sets, so an edit to a climate normal is bounded by the samples it
    /// reaches. The result equals TryClassify of the updated fields, sample for sample and digest for digest.
    /// @param base Result of this classifier over baseFields.
    /// @param baseFields Field set that produced base.
    /// @param updatedFields Field set after the change, on the same lattice and World origin.
    /// @param outClassification Replaced only on Success; may not alias base.
    /// @param outReport Written only on Success.
    /// @param outFailure Replaced; names the reason and a next step on failure.
    [[nodiscard]] BiomeClassificationStatus TryUpdate(const BiomeClassification& base,
                                                      const EnvironmentFieldSet& baseFields,
                                                      const EnvironmentFieldSet& updatedFields,
                                                      BiomeClassification& outClassification,
                                                      BiomeUpdateReport& outReport,
                                                      BiomeClassificationFailure& outFailure) const noexcept;

private:
    friend struct BiomeClassificationAccess;

    /// A constraint with its biome resolved to an index, in application order.
    struct CompiledConstraint final
    {
        BiomeRegionConstraint Source{}; ///< Authored constraint.
        uint16 Biome = BIOME_NO_REGION; ///< Index of its biome in GetBiomes().
    };

    foundation::Array<BiomeDefinition> mBiomes;
    foundation::Array<CompiledConstraint> mConstraints;
    foundation::Array<float64> mPairWidthsMetres;
    foundation::StaticArray<bool, ENVIRONMENT_FIELD_CHANNEL_COUNT> mIsChannelUsed{};
    GenerationDigest mDigest{};
    float64 mFlatAspectSuitability = 1;
    float64 mReachMetres = 0;
    uint16 mFallback = BIOME_NO_REGION;
};

/// @brief Validate a library and recipe and compile them into a classifier.
/// @param definitions Library in any order; every definition is validated, including disabled ones.
/// @param recipe Recipe to compile.
/// @param outClassifier Replaced only on Success.
/// @param outDiagnostics Replaced with the library's findings, or the recipe's when the library is valid.
/// @return Success; InvalidSource with findings; InvalidArgument beyond a bound; or AllocationFailed.
[[nodiscard]] BiomeStatus TryCreateBiomeClassifier(foundation::BorrowedView<const BiomeDefinition> definitions,
                                                   const BiomeClassificationRecipe& recipe,
                                                   BiomeClassifier& outClassifier,
                                                   BiomeDiagnostics& outDiagnostics) noexcept;

/// @brief Compare two classifications of the same region, matching biomes by ID.
///
/// Shows the affected region of any change, including an edited recipe or constraint.
/// @param before Result before the change.
/// @param after Result after the change.
/// @param outChange Written only on Success.
/// @return Success, or InvalidArgument when either result is empty or the regions differ.
[[nodiscard]] BiomeClassificationStatus TryCompareBiomeClassifications(const BiomeClassification& before,
                                                                       const BiomeClassification& after,
                                                                       BiomeClassificationChange& outChange) noexcept;
} // namespace ludus::content::procedural
