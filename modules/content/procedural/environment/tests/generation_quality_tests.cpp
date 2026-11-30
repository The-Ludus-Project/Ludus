// Placement quality across stages on the two-scope fixture (slice P1): two
// candidate revisions end with the same placement count as the accepted manifest,
// one because a keep-out removes a known placement and lets the one it outranked
// survive, the other because an author lock changes which of the two survives.
// Each layer's decision counts by rule, linked to its stage key and the staging
// run that executed it, show the difference the counts of placements hide; a
// reused layer reports its originating run, and a layer reused without recorded
// evidence is reported Missing. See
// docs/architecture/procedural-content-generation.md#p1-staged-scatter-generation.

// Thanks to Christian Bors, Theresia Gschwandtner and Silvia Miksch, "Capturing
// and Visualizing Provenance From Data Wrangling", IEEE Computer Graphics and
// Applications, 2019, pp. 61-75, for quality measures attached to transformation
// states, and to Carlos Scheidegger et al., "Tackling the Provenance Challenge
// One Layer at a Time", Concurrency and Computation: Practice and Experience,
// 2008, https://onlinelibrary.wiley.com/doi/full/10.1002/cpe.1237, whose VisTrails
// links each derived product to the workflow version that produced it.

#include "generation_fixture.h"

#include <ludus/content/procedural/environment/scatter_generation.h>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::content::procedural;
using namespace ludus::content::procedural::generation_fixture;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;

namespace
{
/// The widest tree variant, so a lock at a point of its cell still conflicts with its neighbour.
constexpr uint32 WIDEST_TREE_VARIANT = 1;
constexpr uint16 LOCKED_ROTATION = 0x1234;
constexpr uint16 LOCKED_SCALE = 1000;

/// A thinned room-A tree and the accepted tree that outranked it.
struct ThinnedPair final
{
    ScatterIdentity Thinned;
    ScatterPlacement Outranking;
};

[[nodiscard]] ScatterKeys MakeKeys()
{
    ScatterKeys keys;
    REQUIRE(TryMakeScatterKeys(golden::WORLD_SEED, golden::DOMAINS, keys) == ScatterStatus::Success);
    return keys;
}

/// Every thinned room-A tree whose first outranking candidate is accepted, in canonical order.
[[nodiscard]] Array<ThinnedPair> FindThinnedPairs(const TwoScopeFixture& fixture, const ScatterManifest& accepted)
{
    const ScatterRecipe& recipe = fixture.Scopes[0].Recipe;
    const ScatterKeys keys = MakeKeys();
    ScatterCellRange cells;
    REQUIRE(TryGetScatterCells(recipe, 0, cells) == ScatterStatus::Success);
    Array<ThinnedPair> pairs;
    for (int32 y = cells.MinimumY; y < cells.MaximumY; ++y)
    {
        for (int32 x = cells.MinimumX; x < cells.MaximumX; ++x)
        {
            for (uint16 k = 0; k < recipe.Layers[0].CandidatesPerCell; ++k)
            {
                const ScatterIdentity identity{ROOM_A,
                                               TREE_LAYER,
                                               static_cast<uint8>(k),
                                               static_cast<int16>(x),
                                               static_cast<int16>(y)};
                ScatterDecision decision;
                REQUIRE(TryExplainScatterCandidate(recipe, keys, 0, identity, decision) == ScatterStatus::Success);
                const ScatterPlacement* outrankingOrNull = accepted.FindPlacement(decision.Outranking);
                if (decision.Rule == ScatterDecisionRule::Conflict && outrankingOrNull != nullptr)
                {
                    pairs.Add({identity, *outrankingOrNull});
                }
            }
        }
    }
    REQUIRE(pairs.IsEmpty() == false);
    return pairs;
}

/// Whether the candidate exchanges exactly one placement for another: the outranking one removed and the thinned one
/// added, every other placement unchanged.
[[nodiscard]] bool IsExactExchange(const ScatterManifest& accepted,
                                   const ScatterCandidate& candidate,
                                   const ScatterGenerationInput& input,
                                   const ThinnedPair& pair,
                                   Array<ScatterChange>& outChanges)
{
    REQUIRE(TryCompareScatterManifests(accepted, candidate.Manifest, input, outChanges) == GenerationStatus::Success);
    return candidate.Manifest.Placements.GetSize() == accepted.Placements.GetSize() && outChanges.GetSize() == 2 &&
           outChanges[0].Kind == ScatterChangeKind::Removed && outChanges[0].Identity == pair.Outranking.Identity &&
           outChanges[1].Kind == ScatterChangeKind::Added && outChanges[1].Identity == pair.Thinned;
}

[[nodiscard]] const ScatterLayerEvidence&
FindEvidence(BorrowedView<const ScatterLayerEvidence> evidence, uint16 room, uint8 layer)
{
    for (const ScatterLayerEvidence& entry : evidence)
    {
        if (entry.Room == room && entry.Layer == layer)
        {
            return entry;
        }
    }
    FAIL("no evidence for the layer");
    return evidence[0];
}

[[nodiscard]] const ScatterQualityComparison&
FindComparison(const Array<ScatterQualityComparison>& comparisons, uint16 room, uint8 layer)
{
    for (const ScatterQualityComparison& comparison : comparisons)
    {
        if (comparison.Room == room && comparison.Layer == layer)
        {
            return comparison;
        }
    }
    FAIL("no comparison for the layer");
    return comparisons[0];
}

[[nodiscard]] BorrowedView<const ScatterLayerEvidence> ViewOf(const Array<ScatterLayerEvidence>& evidence)
{
    return {evidence.GetData(), evidence.GetSize()};
}

/// Which layers of room A an edit reaches.
enum class EditReach : uint8
{
    /// A lock of the tree layer: only that layer.
    TreeLayer,
    /// A keep-out: every layer of the room, since keep-outs are every layer's input.
    Room,
};

/// The layers the edit leaves alone are reused from the baseline run with its counts.
void RequireUnaffectedLayersReused(const ScatterCandidate& candidate,
                                   BorrowedView<const ScatterLayerEvidence> baseline,
                                   EditReach reach)
{
    for (const ScatterLayerEvidence& entry : candidate.Evidence)
    {
        if (entry.Room == ROOM_A && (reach == EditReach::Room || entry.Layer == TREE_LAYER))
        {
            REQUIRE(entry.Source == ScatterEvidenceSource::Executed);
            REQUIRE(entry.Revision == candidate.Revision);
            continue;
        }
        const ScatterLayerEvidence& before = FindEvidence(baseline, entry.Room, entry.Layer);
        REQUIRE(entry.Source == ScatterEvidenceSource::Reused);
        REQUIRE(entry.Revision == before.Revision);
        REQUIRE(entry.Key == before.Key);
        REQUIRE(entry.Counts == before.Counts);
    }
}

/// A clean cook of the same input gives the same manifest and the same counts, executed in its first run.
void RequireCleanCook(const ScatterCandidate& candidate, const ScatterGenerationInput& input)
{
    MemoryGenerationCacheStore store(CACHE_LIMITS);
    ScatterGenerationCoordinator coordinator(store);
    GenerationTrace trace(TRACE_CAPACITY);
    ScatterCandidate clean;
    REQUIRE(coordinator.TryStage(input, trace, clean) == candidate.Status);
    REQUIRE(clean.Manifest.Digest == candidate.Manifest.Digest);
    REQUIRE(clean.Evidence.GetSize() == candidate.Evidence.GetSize());
    for (usize i = 0; i < clean.Evidence.GetSize(); ++i)
    {
        REQUIRE(clean.Evidence[i].Source == ScatterEvidenceSource::Executed);
        REQUIRE(clean.Evidence[i].Revision == 1);
        REQUIRE(clean.Evidence[i].Key == candidate.Evidence[i].Key);
        REQUIRE(clean.Evidence[i].Counts == candidate.Evidence[i].Counts);
    }
}

/// Reject a candidate and check that the accepted manifest and its evidence are unchanged.
void RequireRejectionKeepsAccepted(ScatterGenerationCoordinator& inoutCoordinator,
                                   ScatterCandidate& inoutCandidate,
                                   const ScatterManifest& accepted,
                                   const Array<ScatterLayerEvidence>& acceptedEvidence)
{
    inoutCoordinator.Reject(inoutCandidate);
    REQUIRE(inoutCoordinator.GetAcceptedRevision() == 1);
    REQUIRE(inoutCoordinator.GetAccepted().Digest == accepted.Digest);
    const BorrowedView<const ScatterLayerEvidence> kept = inoutCoordinator.GetAcceptedEvidence();
    REQUIRE(kept.GetSize() == acceptedEvidence.GetSize());
    for (usize i = 0; i < kept.GetSize(); ++i)
    {
        REQUIRE(kept[i].Revision == acceptedEvidence[i].Revision);
        REQUIRE(kept[i].Counts == acceptedEvidence[i].Counts);
    }
}
} // namespace

TEST_CASE("Decision counts show where placement quality changed when the placement count did not",
          "[procedural][generation][quality]")
{
    MemoryGenerationCacheStore store(CACHE_LIMITS);
    ScatterGenerationCoordinator coordinator(store);
    TwoScopeFixture fixture;
    GenerationTrace trace(TRACE_CAPACITY);
    ScatterCandidate baseline;
    REQUIRE(coordinator.TryStage(fixture.Input, trace, baseline) == GenerationStatus::Success);
    REQUIRE(baseline.Revision == 1);
    for (const ScatterLayerEvidence& entry : baseline.Evidence)
    {
        REQUIRE(entry.Source == ScatterEvidenceSource::Executed);
        REQUIRE(entry.Revision == 1);
        REQUIRE(entry.Counts.Candidates == entry.Counts.Accepted + entry.Counts.LockOutsideRecipe +
                                               entry.Counts.OutsideRegion + entry.Counts.KeepOut +
                                               entry.Counts.Conflict);
    }
    REQUIRE(coordinator.TryPublish(fixture.Input, baseline) == GenerationStatus::Success);
    const ScatterManifest accepted = coordinator.GetAccepted();
    Array<ScatterLayerEvidence> acceptedEvidence;
    acceptedEvidence.AddRange(coordinator.GetAcceptedEvidence());
    const ScatterDecisionCounts before = FindEvidence(ViewOf(acceptedEvidence), ROOM_A, TREE_LAYER).Counts;
    const Array<ThinnedPair> pairs = FindThinnedPairs(fixture, accepted);

    SECTION("a keep-out removes a known placement and the one it outranked survives")
    {
        // Cover exactly an outranking tree's position, once per outranking tree: the first whose exchange with one
        // of the trees it outranked leaves every other placement.
        ScatterRectangle keepOut{};
        ScatterCandidate candidate;
        Array<ScatterChange> changes;
        const ThinnedPair* pairOrNull = nullptr;
        for (usize i = 0; i < pairs.GetSize() && pairOrNull == nullptr; ++i)
        {
            const ScatterPlacement& outranking = pairs[i].Outranking;
            bool isTried = false;
            for (usize earlier = 0; earlier < i; ++earlier)
            {
                isTried = isTried == true || pairs[earlier].Outranking.Identity == outranking.Identity;
            }
            if (isTried == true)
            {
                continue;
            }
            keepOut = {outranking.LatticeX, outranking.LatticeY, outranking.LatticeX + 1, outranking.LatticeY + 1};
            fixture.Scopes[0].Recipe.KeepOuts = {&keepOut, 1};
            REQUIRE(coordinator.TryStage(fixture.Input, trace, candidate) == GenerationStatus::Success);
            for (const ThinnedPair& pair : pairs)
            {
                if (pair.Outranking.Identity == outranking.Identity &&
                    IsExactExchange(accepted, candidate, fixture.Input, pair, changes) == true)
                {
                    pairOrNull = &pair;
                    break;
                }
            }
        }
        REQUIRE(pairOrNull != nullptr);
        // The removal is explained by the keep-out; the survivor is accepted.
        REQUIRE(changes[0].Decision.Stage == ScatterDecisionStage::Eligibility);
        REQUIRE(changes[0].Decision.Rule == ScatterDecisionRule::KeepOut);
        REQUIRE(changes[0].Decision.KeepOut == 0);

        Array<ScatterQualityComparison> comparisons;
        REQUIRE(TryCompareScatterQuality(coordinator.GetAcceptedEvidence(),
                                         ViewOf(candidate.Evidence),
                                         {changes.GetData(), changes.GetSize()},
                                         comparisons) == GenerationStatus::Success);
        REQUIRE(comparisons.GetSize() == candidate.Evidence.GetSize());
        const ScatterQualityComparison& trees = FindComparison(comparisons, ROOM_A, TREE_LAYER);
        REQUIRE(trees.HasAccepted == true);
        REQUIRE(trees.HasCandidate == true);
        REQUIRE(trees.Accepted.Revision == 1);
        REQUIRE(trees.Candidate.Source == ScatterEvidenceSource::Executed);
        REQUIRE(trees.Candidate.Revision == candidate.Revision);
        REQUIRE(trees.Candidate.Key != trees.Accepted.Key);
        // Same placements, but one keep-out exclusion replaces one thinning conflict.
        const ScatterDecisionCounts after = trees.Candidate.Counts;
        REQUIRE(after.Accepted == before.Accepted);
        REQUIRE(after.KeepOut == before.KeepOut + 1);
        REQUIRE(after.Conflict + 1 == before.Conflict);
        REQUIRE(after.AcceptedLocks == before.AcceptedLocks);
        REQUIRE(trees.IdentityCount == 2);
        REQUIRE(trees.OmittedIdentityCount == 0);
        REQUIRE(trees.Identities[0] == pairOrNull->Outranking.Identity);
        REQUIRE(trees.Identities[1] == pairOrNull->Thinned);
        for (const ScatterQualityComparison& comparison : comparisons)
        {
            if (comparison.Room != ROOM_A || comparison.Layer != TREE_LAYER)
            {
                REQUIRE(comparison.IdentityCount == 0);
                REQUIRE(comparison.Candidate.Counts == comparison.Accepted.Counts);
            }
        }
        RequireUnaffectedLayersReused(candidate, ViewOf(acceptedEvidence), EditReach::Room);
        RequireCleanCook(candidate, fixture.Input);
        RequireRejectionKeepsAccepted(coordinator, candidate, accepted, acceptedEvidence);
    }
    SECTION("an author lock changes which of two placements survives")
    {
        const int32 cellSize = fixture.RoomALayers[0].CellSize;
        ScatterPlacement lock{};
        ScatterCandidate candidate;
        Array<ScatterChange> changes;
        const ThinnedPair* pairOrNull = nullptr;
        for (const ThinnedPair& pair : pairs)
        {
            // Lock the thinned tree at the point of its cell nearest the tree that outranked it.
            const int32 cellX = static_cast<int32>(pair.Thinned.CellX) * cellSize;
            const int32 cellY = static_cast<int32>(pair.Thinned.CellY) * cellSize;
            lock = {pair.Thinned,
                    ludus::foundation::math::Clamp(pair.Outranking.LatticeX, cellX, cellX + cellSize - 1),
                    ludus::foundation::math::Clamp(pair.Outranking.LatticeY, cellY, cellY + cellSize - 1),
                    WIDEST_TREE_VARIANT,
                    LOCKED_ROTATION,
                    LOCKED_SCALE};
            fixture.Scopes[0].Locks = {&lock, 1};
            REQUIRE(coordinator.TryStage(fixture.Input, trace, candidate) == GenerationStatus::Success);
            if (IsExactExchange(accepted, candidate, fixture.Input, pair, changes) == true)
            {
                pairOrNull = &pair;
                break;
            }
        }
        REQUIRE(pairOrNull != nullptr);
        // The removal is explained by thinning against the lock.
        REQUIRE(changes[0].Decision.Stage == ScatterDecisionStage::Thinning);
        REQUIRE(changes[0].Decision.Rule == ScatterDecisionRule::Conflict);
        REQUIRE(changes[0].Decision.Outranking == lock.Identity);

        Array<ScatterQualityComparison> comparisons;
        REQUIRE(TryCompareScatterQuality(coordinator.GetAcceptedEvidence(),
                                         ViewOf(candidate.Evidence),
                                         {changes.GetData(), changes.GetSize()},
                                         comparisons) == GenerationStatus::Success);
        const ScatterQualityComparison& trees = FindComparison(comparisons, ROOM_A, TREE_LAYER);
        // The same counts by exclusion rule; only the survivor and its lock differ.
        const ScatterDecisionCounts after = trees.Candidate.Counts;
        REQUIRE(after.Accepted == before.Accepted);
        REQUIRE(after.Conflict == before.Conflict);
        REQUIRE(after.KeepOut == before.KeepOut);
        REQUIRE(after.AcceptedLocks == before.AcceptedLocks + 1);
        REQUIRE(trees.Candidate.Source == ScatterEvidenceSource::Executed);
        REQUIRE(trees.IdentityCount == 2);
        REQUIRE(trees.Identities[0] == pairOrNull->Outranking.Identity);
        REQUIRE(trees.Identities[1] == pairOrNull->Thinned);
        REQUIRE(AreEqual(*candidate.Manifest.FindPlacement(lock.Identity), lock) == true);
        RequireUnaffectedLayersReused(candidate, ViewOf(acceptedEvidence), EditReach::TreeLayer);
        RequireCleanCook(candidate, fixture.Input);
        RequireRejectionKeepsAccepted(coordinator, candidate, accepted, acceptedEvidence);
    }

    // After either rejection, restaging the accepted input reuses every layer with the baseline run's evidence.
    fixture.Scopes[0].Recipe.KeepOuts = {};
    fixture.Scopes[0].Locks = {};
    ScatterCandidate restaged;
    REQUIRE(coordinator.TryStage(fixture.Input, trace, restaged) == GenerationStatus::Success);
    REQUIRE(restaged.Manifest.Digest == accepted.Digest);
    for (const ScatterLayerEvidence& entry : restaged.Evidence)
    {
        REQUIRE(entry.Source == ScatterEvidenceSource::Reused);
        REQUIRE(entry.Revision == 1);
        REQUIRE(entry.Counts == FindEvidence(ViewOf(acceptedEvidence), entry.Room, entry.Layer).Counts);
    }
}

TEST_CASE("A layer reused without recorded evidence is reported as missing", "[procedural][generation][quality]")
{
    MemoryGenerationCacheStore store(CACHE_LIMITS);
    TwoScopeFixture fixture;
    GenerationTrace trace(TRACE_CAPACITY);
    ScatterGenerationCoordinator warm(store);
    ScatterCandidate first;
    REQUIRE(warm.TryStage(fixture.Input, trace, first) == GenerationStatus::Success);

    // A second coordinator over the same warm cache, as a reopened session, holds no evidence for those keys.
    ScatterGenerationCoordinator reopened(store);
    trace.Clear();
    ScatterCandidate candidate;
    REQUIRE(reopened.TryStage(fixture.Input, trace, candidate) == GenerationStatus::Success);
    REQUIRE(CountOutcome(trace, GenerationStageOutcome::CacheHit) == candidate.Evidence.GetSize());
    REQUIRE(candidate.Manifest.Digest == first.Manifest.Digest);
    for (usize i = 0; i < candidate.Evidence.GetSize(); ++i)
    {
        const ScatterLayerEvidence& entry = candidate.Evidence[i];
        REQUIRE(entry.Source == ScatterEvidenceSource::Missing);
        REQUIRE(entry.Revision == 0);
        REQUIRE(entry.Counts == ScatterDecisionCounts{});
        REQUIRE(entry.Key == first.Evidence[i].Key);
    }

    // Publishing keeps the gap visible on the accepted side; an executed layer then compares against it.
    REQUIRE(reopened.TryPublish(fixture.Input, candidate) == GenerationStatus::Success);
    constexpr uint16 EDITED_MAXIMUM_SCALE = 1150;
    fixture.RoomALayers[0].MaximumScale = EDITED_MAXIMUM_SCALE;
    ScatterCandidate edited;
    REQUIRE(reopened.TryStage(fixture.Input, trace, edited) == GenerationStatus::Success);
    Array<ScatterChange> changes;
    REQUIRE(TryCompareScatterManifests(reopened.GetAccepted(), edited.Manifest, fixture.Input, changes) ==
            GenerationStatus::Success);
    Array<ScatterQualityComparison> comparisons;
    REQUIRE(TryCompareScatterQuality(reopened.GetAcceptedEvidence(),
                                     ViewOf(edited.Evidence),
                                     {changes.GetData(), changes.GetSize()},
                                     comparisons) == GenerationStatus::Success);
    const ScatterQualityComparison& trees = FindComparison(comparisons, ROOM_A, TREE_LAYER);
    REQUIRE(trees.Accepted.Source == ScatterEvidenceSource::Missing);
    REQUIRE(trees.Candidate.Source == ScatterEvidenceSource::Executed);
    REQUIRE(trees.Candidate.Revision == edited.Revision);
    REQUIRE(FindComparison(comparisons, ROOM_B, TREE_LAYER).Candidate.Source == ScatterEvidenceSource::Missing);
    // A scale edit changes trees' scales and no tree's survival; the comparison lists the first changes and counts
    // the rest.
    usize changedTrees = 0;
    for (const ScatterChange& change : changes)
    {
        REQUIRE(change.Kind == ScatterChangeKind::Changed);
        changedTrees += change.Identity.Room == ROOM_A && change.Identity.Layer == TREE_LAYER ? 1 : 0;
    }
    REQUIRE(changedTrees > MAX_SCATTER_QUALITY_IDENTITIES);
    REQUIRE(trees.IdentityCount == MAX_SCATTER_QUALITY_IDENTITIES);
    REQUIRE(trees.IdentityCount + trees.OmittedIdentityCount == changedTrees);
    // The accepted side has no counts to compare, which the comparison shows rather than reporting zeros as found.
    REQUIRE(trees.Accepted.Counts == ScatterDecisionCounts{});
}

TEST_CASE("A quality comparison lists layers only one side has", "[procedural][generation][quality]")
{
    ScatterLayerEvidence accepted[2] = {};
    accepted[0].Room = ROOM_A;
    accepted[0].Layer = TREE_LAYER;
    accepted[1].Room = ROOM_A;
    accepted[1].Layer = STONE_LAYER;
    ScatterLayerEvidence candidate[1] = {};
    candidate[0].Room = ROOM_B;
    candidate[0].Layer = TREE_LAYER;
    const ScatterChange changes[] = {
        { .Kind = ScatterChangeKind::Removed, .Identity = {ROOM_A, STONE_LAYER, 0, 1, 1}, .Decision = {} },
    };
    Array<ScatterQualityComparison> comparisons;
    REQUIRE(TryCompareScatterQuality(BorrowedView<const ScatterLayerEvidence>(accepted),
                                     BorrowedView<const ScatterLayerEvidence>(candidate),
                                     BorrowedView<const ScatterChange>(changes),
                                     comparisons) == GenerationStatus::Success);
    REQUIRE(comparisons.GetSize() == 3);
    REQUIRE(comparisons[0].Room == ROOM_B);
    REQUIRE(comparisons[0].HasAccepted == false);
    REQUIRE(comparisons[0].HasCandidate == true);
    REQUIRE(comparisons[1].Layer == TREE_LAYER);
    REQUIRE(comparisons[1].HasCandidate == false);
    REQUIRE(comparisons[2].Layer == STONE_LAYER);
    REQUIRE(comparisons[2].IdentityCount == 1);
    Array<ScatterQualityComparison> untouched;
    untouched.Add({});
    REQUIRE(TryCompareScatterQuality(BorrowedView<const ScatterLayerEvidence>(nullptr, 1),
                                     BorrowedView<const ScatterLayerEvidence>(candidate),
                                     BorrowedView<const ScatterChange>(changes),
                                     untouched) == GenerationStatus::InvalidInput);
    REQUIRE(untouched.GetSize() == 1);
}
