#pragma once

// Staged scatter generation: the first consumer of the procedural generation
// executor of slice P1 (Ludus::ProceduralCore's GenerationCoordinator). Each room is
// an independently keyed scope and each of its layers a pure, cached stage whose
// kernel reads only its own parameter bytes, its author locks included. A request
// stages a candidate manifest; the coordinator publishes it only when it succeeded,
// satisfies every author lock, was staged against the current accepted revision and
// from the current authored input. Comparison explains each removed placement by its
// first responsible stage and input, and a pending candidate's override conflicts are
// reported by placement and property. Each layer's candidates are counted by the rule
// that decided them, and those counts are kept as evidence of the staging run that
// executed the layer, so a reused layer reports its originating run.
// Contracts: docs/architecture/procedural-content-generation.md#p1-staged-scatter-generation.

// Thanks to Christian Bors, Theresia Gschwandtner and Silvia Miksch, "Capturing
// and Visualizing Provenance From Data Wrangling", IEEE Computer Graphics and
// Applications, 2019, pp. 61-75,
// https://www.cvast.tuwien.ac.at/sites/default/files/2019-09/CG%26ASI-2019-04-0039.R2_Bors.pdf,
// who attach data-quality measures to each state of a transformation history.
// Ludus attaches decision counts to each layer stage result instead of to a
// table state, and links a reused result to the staging run that produced it.

#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/core/generation_bytes.h>
#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/content/procedural/core/generation_executor.h>
#include <ludus/content/procedural/core/generation_trace.h>
#include <ludus/content/procedural/environment/scatter.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/sorted_map.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::content::procedural
{
/// Persistent operator ID of the scatter layer stage; part of every scatter cache key.
inline constexpr uint32 SCATTER_LAYER_OPERATOR = 1;
/// Schema of a cached scatter layer product: a count, then fixed-width placement records.
inline constexpr uint32 SCATTER_LAYER_PRODUCT_SCHEMA = 1;
/// Version of the scatter layer stage's parameter encoding: the operator version of every scatter layer stage.
inline constexpr uint32 SCATTER_GENERATION_VERSION = 3;
/// Version of the request encoding that TryComputeScatterInputDigest digests.
inline constexpr uint32 SCATTER_INPUT_DIGEST_VERSION = 1;
/// Most scopes in one request.
inline constexpr usize MAX_SCATTER_GENERATION_SCOPES = 64;
/// Most author locks in one scope; equal to the layer bound, so every layer's share of a scope's locks fits it.
inline constexpr usize MAX_SCATTER_SCOPE_LOCKS = MAX_SCATTER_LAYER_LOCKS;
/// Most candidates one layer may evaluate; bounds the scratch a layer stage reserves.
inline constexpr usize MAX_SCATTER_LAYER_CANDIDATES = 1U << 20U;
/// Most layer stage results whose decision counts one coordinator keeps as evidence.
inline constexpr usize MAX_SCATTER_EVIDENCE_ENTRIES = 1024;
/// Most changed placement identities one quality comparison lists per layer; the rest are counted.
inline constexpr usize MAX_SCATTER_QUALITY_IDENTITIES = 8;

/// @brief One independently keyed scope: a room's recipe and its author locks.
struct ScatterScope final
{
    /// The room's recipe; its Room identifies the scope. Its layers' Locks must be empty: Locks below supplies them.
    /// Borrows its arrays from the caller.
    ScatterRecipe Recipe;
    /// @brief Placements the author locked, at most MAX_SCATTER_SCOPE_LOCKS, each in this scope's room with a distinct
    ///        identity, in any order.
    ///
    /// Each layer's locks enter its thinning as ScatterLayer::Locks and are part of its stage parameters, so editing
    /// a lock reruns only its layer. A candidate satisfies a lock when it contains a placement with the same identity
    /// and exactly these values; an unsatisfied lock, such as one in a keep-out or naming a removed layer, is a
    /// conflict that blocks publication. Borrowed.
    foundation::BorrowedView<const ScatterPlacement> Locks;
};

/// @brief A generation request over one or more scopes.
struct ScatterGenerationInput final
{
    /// The session's recorded root seed.
    uint64 WorldSeed = 0;
    /// Domain IDs from the game's random domain manifest.
    ScatterDomains Domains;
    /// Scopes in strictly ascending room order, 1 through MAX_SCATTER_GENERATION_SCOPES. Borrowed.
    foundation::BorrowedView<const ScatterScope> Scopes;
};

/// @brief One layer product of a manifest.
struct ScatterManifestLayer final
{
    /// The scope's room.
    uint16 Room = 0;
    /// The layer's authored ID.
    uint8 Layer = 0;
    /// Cache key: digest of every input the product depends on.
    GenerationDigest Key;
    /// Digest of the product's canonical bytes.
    GenerationDigest Output;
    /// Index of the layer's first placement in ScatterManifest::Placements.
    usize FirstPlacement = 0;
    /// Number of the layer's placements.
    usize PlacementCount = 0;
};

/// @brief The generated placements of every requested scope, with their provenance.
struct ScatterManifest final
{
    /// Layer products in scope order, then recipe layer order.
    foundation::Array<ScatterManifestLayer> Layers;
    /// Each layer's placements in canonical order, concatenated in Layers order.
    foundation::Array<ScatterPlacement> Placements;
    /// The generation manifest digest (TryComputeGenerationManifestDigest) over the layer stages; equal digests mean
    /// equal manifests.
    GenerationDigest Digest;

    /// @brief The placement with an identity, or null when the manifest has none. O(layers + log placements).
    [[nodiscard]] const ScatterPlacement* FindPlacement(ScatterIdentity identity) const noexcept;
};

/// @brief An author lock that a candidate does not satisfy.
struct ScatterLockConflict final
{
    /// The locked placement.
    ScatterPlacement Lock;
    /// Whether the candidate has no placement with the lock's identity.
    bool IsMissing = false;
    /// Why the candidate lacks the identity, when IsMissing; otherwise accepted.
    ScatterDecision Decision;
    /// The candidate's placement with the lock's identity, when not IsMissing.
    ScatterPlacement Generated;
};

/// @brief Where a layer's decision counts come from.
enum class ScatterEvidenceSource : uint8
{
    /// The layer ran in this staging run, which recorded its counts.
    Executed,
    /// The layer came from the cache; its counts are those an earlier staging run recorded for the same stage key.
    Reused,
    /// The layer came from the cache and the coordinator holds no counts for its key, for example after a session
    /// reopened a persistent cache or the evidence bound was reached.
    Missing,
};

/// @brief The decision counts of one layer stage result, linked to the stage, scope, input and staging run.
struct ScatterLayerEvidence final
{
    /// The scope's room.
    uint16 Room = 0;
    /// The layer's authored ID: the stage.
    uint8 Layer = 0;
    /// The layer stage's cache key: the digest of every input the layer depends on.
    GenerationDigest Key;
    /// Where Counts come from.
    ScatterEvidenceSource Source = ScatterEvidenceSource::Missing;
    /// The candidate revision (ScatterCandidate::Revision) of the staging run that executed the layer and recorded
    /// Counts; zero when Missing.
    uint64 Revision = 0;
    /// The layer's candidates by deciding rule; zero when Missing.
    ScatterDecisionCounts Counts;
};

/// @brief A staged generation result awaiting publication or rejection.
struct ScatterCandidate final
{
    /// Success when the candidate may be published; otherwise why staging failed.
    GenerationStatus Status = GenerationStatus::NotReady;
    /// The accepted revision the candidate was staged against.
    uint64 BaseRevision = 0;
    /// TryComputeScatterInputDigest of the request it was staged from; zero unless Manifest is set.
    GenerationDigest Input;
    /// The request's author locks, in room, layer and canonical identity order; empty unless Manifest is set.
    foundation::Array<ScatterPlacement> Locks;
    /// The generated manifest; empty unless Status is Success or ConstraintFailed.
    ScatterManifest Manifest;
    /// Unsatisfied author locks; nonempty exactly when Status is ConstraintFailed.
    foundation::Array<ScatterLockConflict> Conflicts;
    /// The staged layer stage products that publication accepts with the manifest; empty when Manifest is.
    GenerationCandidate Generation;
    /// This staging run's revision: one more than the coordinator's previous run, starting at 1.
    uint64 Revision = 0;
    /// Decision counts of each manifest layer, in Manifest.Layers order; empty when Manifest is.
    foundation::Array<ScatterLayerEvidence> Evidence;
};

/// @brief How a placement differs between two manifests.
enum class ScatterChangeKind : uint8
{
    /// The accepted manifest has the identity and the candidate does not.
    Removed,
    /// The candidate has the identity and the accepted manifest does not.
    Added,
    /// Both have the identity with different values.
    Changed,
};

/// @brief One difference between an accepted manifest and a candidate, by persistent placement identity.
struct ScatterChange final
{
    /// The kind of difference.
    ScatterChangeKind Kind = ScatterChangeKind::Removed;
    /// The placement's persistent identity.
    ScatterIdentity Identity;
    /// For Removed, the first stage and the input or rule that excluded the placement; otherwise accepted.
    ScatterDecision Decision;
};

/// @brief One layer's decision counts in the accepted manifest beside a candidate's, with the identities that changed.
struct ScatterQualityComparison final
{
    /// The scope's room.
    uint16 Room = 0;
    /// The layer's authored ID.
    uint8 Layer = 0;
    /// Whether the accepted manifest has the layer.
    bool HasAccepted = false;
    /// The accepted layer's evidence, when HasAccepted.
    ScatterLayerEvidence Accepted;
    /// Whether the candidate has the layer.
    bool HasCandidate = false;
    /// The candidate layer's evidence, when HasCandidate.
    ScatterLayerEvidence Candidate;
    /// The first IdentityCount changes of the layer, in comparison order; their kinds and decisions are in the
    /// changes compared.
    foundation::StaticArray<ScatterIdentity, MAX_SCATTER_QUALITY_IDENTITIES> Identities{};
    /// Entries of Identities in use.
    usize IdentityCount = 0;
    /// Changes of the layer beyond MAX_SCATTER_QUALITY_IDENTITIES.
    usize OmittedIdentityCount = 0;
};

/// @brief The overridden property of a placement on which a pending candidate and the authored locks disagree.
enum class ScatterOverrideProperty : uint8
{
    /// The author removed the placement's lock after the candidate was staged with it.
    Lock,
    /// The candidate has no placement with the locked identity.
    Presence,
    /// The lattice position differs.
    Position,
    /// The variant differs.
    Variant,
    /// The rotation differs.
    Rotation,
    /// The scale differs.
    Scale,
};

/// @brief A placement property on which a candidate disagrees with the current author locks.
struct ScatterOverrideConflict final
{
    /// The placement's persistent identity.
    ScatterIdentity Identity;
    /// The disagreeing property.
    ScatterOverrideProperty Property = ScatterOverrideProperty::Presence;
    /// Whether the current input locks the identity; false exactly for ScatterOverrideProperty::Lock.
    bool HasAuthored = false;
    /// The current lock, the authored value, when HasAuthored.
    ScatterPlacement Authored;
    /// Whether the candidate has a placement with the identity; false exactly for ScatterOverrideProperty::Presence
    /// and for a removed lock whose placement the candidate lacks.
    bool HasCandidate = false;
    /// The candidate's placement, when HasCandidate.
    ScatterPlacement Candidate;
};

/// @brief The kernel of every scatter layer stage.
///
/// It decodes the stage's parameters (seed, domains, room, the layer, its locks, region and keep-outs written by
/// TryAddScatterStages) and generates or validates the layer from them alone. Holds reusable scratch storage.
/// Single-owner; not thread-safe.
class ScatterLayerKernel final : public GenerationStageKernel
{
public:
    /// @brief The decision counts of one layer the kernel generated.
    struct ExecutedCounts final
    {
        /// The stage's room.
        uint16 Room = 0;
        /// The stage's layer.
        uint8 Layer = 0;
        /// Its candidates by deciding rule.
        ScatterDecisionCounts Counts;
    };

    /// @copydoc GenerationStageKernel::TryExecute
    /// @return Success; InvalidInput for malformed parameters; CapacityExceeded when the layer exceeds
    ///         MAX_SCATTER_LAYER_CANDIDATES; OutOfMemory; or SearchExhausted when a bounded draw is exhausted.
    [[nodiscard]] GenerationStatus TryExecute(const GenerationStage& stage,
                                              GenerationInputProducts inputs,
                                              GenerationByteWriter& outProduct) noexcept override;
    /// @brief Check a cached layer product: identities in the stage's room and layer, strictly canonical order, and
    ///        candidate, variant and scale in range.
    [[nodiscard]] bool IsValidProduct(const GenerationStage& stage,
                                      GenerationInputProducts inputs,
                                      foundation::BorrowedView<const uint8> product) noexcept override;

    /// @brief The counts of each layer TryExecute generated since ClearExecutedCounts, in execution order.
    ///
    /// Recording never fails generation: counts that cannot be stored are dropped. Valid until the next TryExecute
    /// or ClearExecutedCounts.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const ExecutedCounts> GetExecutedCounts() const noexcept
    {
        return {mExecutedCounts.GetData(), mExecutedCounts.GetSize()};
    }
    /// Forget the recorded counts.
    LUDUS_INLINE void ClearExecutedCounts() noexcept
    {
        mExecutedCounts.Clear();
    }

private:
    [[nodiscard]] bool tryDecodeParameters(const GenerationStage& stage) noexcept;

    foundation::Array<ScatterVariant> mVariants;
    foundation::Array<ScatterRectangle> mKeepOuts;
    foundation::Array<ScatterPlacement> mLocks;
    ScatterLayer mLayer;
    ScatterRecipe mRecipe;
    ScatterKeys mKeys;
    foundation::Array<ScatterPlacement> mScratch;
    foundation::Array<ScatterPlacement> mPlacements;
    foundation::Array<ExecutedCounts> mExecutedCounts;
};

/// @brief Append one stage per layer of every scope of a request to a plan, in scope then recipe layer order.
///
/// Each stage's Scope is its room and its Stage the layer ID. Its parameters encode every input the layer depends
/// on: SCATTER_LAYOUT_VERSION, the seed, domain IDs, room, the layer's own fields and variants, its locks in
/// canonical order, the region and the keep-outs. Other layers and their locks are excluded, so editing them never
/// invalidates it. Scatter stages have no upstream inputs.
/// @param input The request; validated by this call.
/// @param inoutKernel The kernel of the appended stages; borrowed and must outlive every request using the plan.
/// @param inoutPlan Receives the stages; unchanged on failure.
/// @return Success, InvalidInput or OutOfMemory.
[[nodiscard]] GenerationStatus TryAddScatterStages(const ScatterGenerationInput& input,
                                                   ScatterLayerKernel& inoutKernel,
                                                   foundation::Array<GenerationStage>& inoutPlan) noexcept;

/// @brief Decode a scatter layer product's placements.
///
/// Checks the record count against the byte length and strictly canonical identity order within one room and layer;
/// range checks against a recipe are the kernel's IsValidProduct.
/// @param product The product's canonical bytes.
/// @param outPlacements Replaced on success; unchanged on failure.
/// @return False when the bytes are not a well-formed layer product or allocation fails.
[[nodiscard]] bool TryReadScatterLayerProduct(foundation::BorrowedView<const uint8> product,
                                              foundation::Array<ScatterPlacement>& outPlacements) noexcept;

/// @brief Stages scatter candidates through a validated product cache and owns the accepted manifest.
///
/// Staging, caching, the trace, revisions and publication are the shared GenerationCoordinator's; this coordinator
/// adds the typed manifest and author locks. The accepted manifest changes only through TryPublish. Staging never
/// changes it, whatever the outcome. The coordinator borrows the cache store, which must outlive it. Single-owner;
/// not thread-safe.
class ScatterGenerationCoordinator final
{
public:
    /// Create a coordinator with an empty accepted manifest at revision zero.
    explicit ScatterGenerationCoordinator(GenerationCacheStore& inoutCacheStore) noexcept;

    /// @brief Generate a candidate for every requested scope.
    ///
    /// Each layer product is read from the cache when its key matches a validated entry and generated otherwise;
    /// a corrupt entry is discarded and rebuilt. A failure to store a product never changes the result. Every layer
    /// evaluation is recorded in the trace. The run takes the next candidate revision. Each executed layer's
    /// decision counts are kept as evidence under its stage key, up to MAX_SCATTER_EVIDENCE_ENTRIES keys; a reused
    /// layer reports the evidence kept for its key, or Missing. Evidence never changes the manifest.
    /// @param input The request; validated by this call.
    /// @param inoutTrace Receives one record per evaluated layer.
    /// @param outCandidate Replaced on every call; its Status equals the return value.
    /// @return Success; InvalidInput for an invalid request; CapacityExceeded when a layer exceeds
    ///         MAX_SCATTER_LAYER_CANDIDATES; OutOfMemory; SearchExhausted when a bounded draw is exhausted; or
    ///         ConstraintFailed when the manifest was generated but does not satisfy every lock.
    [[nodiscard]] GenerationStatus
    TryStage(const ScatterGenerationInput& input, GenerationTrace& inoutTrace, ScatterCandidate& outCandidate) noexcept;

    /// @brief Make a successful candidate the accepted manifest and advance the revision.
    ///
    /// The candidate must have been staged from exactly the current authored input: an edit made while it was
    /// pending, such as a changed author lock, makes it stale. TryFindScatterOverrideConflicts names the lock edits by
    /// placement and property; staging the current input again keeps the authored values and reuses every unaffected
    /// cached product.
    /// @param current The current authored request; validated by this call.
    /// @param inoutCandidate Emptied and marked NotReady on success; unchanged on failure.
    /// @return Success; NotReady when the candidate did not stage successfully; InvalidInput for an invalid current
    ///         request; StaleCandidate when it was staged against an older revision or from another input; or
    ///         OutOfMemory. The accepted manifest is unchanged on failure.
    [[nodiscard]] GenerationStatus TryPublish(const ScatterGenerationInput& current,
                                              ScatterCandidate& inoutCandidate) noexcept;

    /// Discard a candidate without changing the accepted manifest; it becomes empty and NotReady.
    void Reject(ScatterCandidate& inoutCandidate) noexcept;

    /// The accepted manifest; valid until the next successful TryPublish.
    [[nodiscard]] LUDUS_INLINE const ScatterManifest& GetAccepted() const noexcept
    {
        return mAccepted;
    }
    /// Revision of the accepted manifest; zero before the first publication.
    [[nodiscard]] LUDUS_INLINE uint64 GetAcceptedRevision() const noexcept
    {
        return mGeneration.GetAcceptedRevision();
    }
    /// The accepted manifest's layer evidence, as its candidate reported it; valid until the next successful
    /// TryPublish.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const ScatterLayerEvidence> GetAcceptedEvidence() const noexcept
    {
        return {mAcceptedEvidence.GetData(), mAcceptedEvidence.GetSize()};
    }

private:
    /// Evidence kept for one layer stage key.
    struct KeptEvidence final
    {
        /// The candidate revision of the run that last executed the key's layer.
        uint64 Revision = 0;
        /// That run's counts, which are a function of the key's inputs.
        ScatterDecisionCounts Counts;
    };

    [[nodiscard]] GenerationStatus tryCollectEvidence(ScatterCandidate& inoutCandidate) noexcept;

    GenerationCoordinator mGeneration;
    ScatterLayerKernel mKernel;
    ScatterManifest mAccepted;
    foundation::Array<ScatterLayerEvidence> mAcceptedEvidence;
    foundation::SortedMap<GenerationDigest, KeptEvidence, GenerationDigestLess> mEvidence;
    uint64 mCandidateRevision = 0;
};

/// @brief Digest a request's canonical encoding: seed, domains, and each scope's room, region, keep-outs, layers and
///        locks in canonical order. Equal digests mean the same authored input.
/// @param input The request; validated by this call.
/// @param outDigest Replaced on success; unchanged on failure.
/// @return Success, InvalidInput or OutOfMemory.
[[nodiscard]] GenerationStatus TryComputeScatterInputDigest(const ScatterGenerationInput& input,
                                                            GenerationDigest& outDigest) noexcept;

/// @brief Digest the layer products of one scope of a manifest, as TryComputeGenerationManifestDigest does for a whole
///        manifest.
///
/// Stage keys depend only on each layer's own inputs, so the digest equals that of a manifest staged from a request
/// with this scope alone. A game that keeps one room's accepted placements records it to identify them.
/// @param manifest The manifest.
/// @param room The scope's room.
/// @param outDigest Replaced on success; unchanged on failure.
/// @return Success; InvalidInput when the manifest has no layer of the room; or OutOfMemory.
[[nodiscard]] GenerationStatus
TryComputeScatterScopeDigest(const ScatterManifest& manifest, uint16 room, GenerationDigest& outDigest) noexcept;

/// @brief List the placement properties on which a staged candidate disagrees with the current author locks.
///
/// For every identity the current input locks, the candidate's placement must exist (Presence) and match the lock's
/// position, variant, rotation and scale; each differing property is one conflict. A lock the candidate was staged
/// with and the current input no longer holds is a Lock conflict, since the candidate's values may come from it.
/// Conflicts follow room, layer and canonical identity order, then the property order of ScatterOverrideProperty.
/// A candidate staged from the current input has a conflict only for a lock it does not satisfy.
/// @param candidate A candidate whose Status is Success or ConstraintFailed.
/// @param current The current authored request; validated by this call.
/// @param outConflicts Replaced on success; unchanged on failure.
/// @return Success; NotReady when the candidate has no manifest; InvalidInput; or OutOfMemory.
[[nodiscard]] GenerationStatus
TryFindScatterOverrideConflicts(const ScatterCandidate& candidate,
                                const ScatterGenerationInput& current,
                                foundation::Array<ScatterOverrideConflict>& outConflicts) noexcept;

/// @brief Compare an accepted manifest with a candidate by persistent placement identity.
///
/// Removed and Changed entries follow the accepted manifest's order, then Added entries follow the candidate's.
/// A removed placement is explained against the candidate's input: a missing scope or layer, or the kernel's first
/// responsible stage and input (TryExplainScatterCandidate).
/// @param accepted The accepted manifest.
/// @param candidate The candidate manifest, generated from candidateInput.
/// @param candidateInput The request that produced the candidate; validated by this call.
/// @param outChanges Replaced on success; unchanged on failure.
/// @return Success, InvalidInput, OutOfMemory or SearchExhausted.
[[nodiscard]] GenerationStatus TryCompareScatterManifests(const ScatterManifest& accepted,
                                                          const ScatterManifest& candidate,
                                                          const ScatterGenerationInput& candidateInput,
                                                          foundation::Array<ScatterChange>& outChanges) noexcept;

/// @brief Set each layer's accepted decision counts beside the candidate's, with the identities that changed in it.
///
/// One comparison per layer: the candidate's layers in order, then accepted layers the candidate lacks. Each lists
/// the first MAX_SCATTER_QUALITY_IDENTITIES changes of its room and layer, in the order of `changes`, and counts the
/// rest. Two layers with equal placement counts can differ in their counts by reason and in their identities.
/// @param accepted The accepted manifest's evidence (ScatterGenerationCoordinator::GetAcceptedEvidence).
/// @param candidate The candidate's evidence (ScatterCandidate::Evidence).
/// @param changes TryCompareScatterManifests of the same accepted manifest and candidate.
/// @param outComparisons Replaced on success; unchanged on failure.
/// @return Success; InvalidInput for an invalid view; or OutOfMemory.
[[nodiscard]] GenerationStatus
TryCompareScatterQuality(foundation::BorrowedView<const ScatterLayerEvidence> accepted,
                         foundation::BorrowedView<const ScatterLayerEvidence> candidate,
                         foundation::BorrowedView<const ScatterChange> changes,
                         foundation::Array<ScatterQualityComparison>& outComparisons) noexcept;
} // namespace ludus::content::procedural
