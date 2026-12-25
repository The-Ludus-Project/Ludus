// WB08 habitat plan: joins surveys into one terrain, then derives sites, reachability, population limits and
// corridors. Every choice is ordered by value and then by identity or node, so the plan depends only on the inputs.
#include <ludus/content/procedural/biome/habitat_plan.h>

#include "internal/habitat_layers.h"
#include "internal/habitat_movement.h"
#include "internal/habitat_regions.h"

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <bit>

namespace ludus::content::procedural
{
namespace
{
namespace math = foundation::math;
using foundation::Array;
using foundation::BorrowedView;
using terrain::TerrainSampleAddress;

/// Kinds of identity, so a site and a corridor never share a key.
constexpr uint8 PROPOSED_SITE_IDENTITY = 1;
constexpr uint8 AUTHORED_SITE_IDENTITY = 2;
constexpr uint8 CORRIDOR_IDENTITY = 3;
constexpr uint8 TIE_BREAK_IDENTITY = 4;
/// Marks a node outside every survey, or without a group or owner.
constexpr uint32 NONE = 0xFFFFFFFFU;
/// Added before a capacity is rounded down, so ground that supports exactly n animals is not counted as n - 1.
constexpr float64 CAPACITY_TOLERANCE = 1.0e-6;
constexpr uint32 KEY_HALF_BITS = 32;

void WriteText(GenerationByteWriter& inoutWriter, std::string_view text) noexcept
{
    inoutWriter.WriteUInt32(static_cast<uint32>(text.size()));
    for (const char character : text)
    {
        inoutWriter.WriteUInt8(static_cast<uint8>(character));
    }
}

void WriteNumber(GenerationByteWriter& inoutWriter, float64 value) noexcept
{
    // Negative zero encodes as positive zero so equal values digest equally.
    inoutWriter.WriteUInt64(std::bit_cast<uint64>(value == 0.0 ? 0.0 : value));
}

void WriteAddress(GenerationByteWriter& inoutWriter, TerrainSampleAddress sample) noexcept
{
    inoutWriter.WriteUInt64(std::bit_cast<uint64>(sample.X));
    inoutWriter.WriteUInt64(std::bit_cast<uint64>(sample.Z));
}

/// First eight digest bytes as a little-endian number.
[[nodiscard]] uint64 GetKey(const GenerationDigest& digest) noexcept
{
    GenerationByteReader reader({digest.Data, GENERATION_DIGEST_BYTES});
    return reader.ReadUInt64();
}

/// Starts an identity shared by every key: the plan version, what is named, and whose it is.
void WriteIdentity(GenerationByteWriter& inoutWriter,
                   uint8 kind,
                   // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): species, then its rule.
                   std::string_view species,
                   std::string_view rule) noexcept
{
    inoutWriter.Clear();
    inoutWriter.WriteUInt32(HABITAT_PLAN_VERSION);
    inoutWriter.WriteUInt8(kind);
    WriteText(inoutWriter, species);
    WriteText(inoutWriter, rule);
}

[[nodiscard]] int64 DivideDown(int64 value, int64 divisor) noexcept
{
    const int64 quotient = value / divisor;
    return value % divisor < 0 ? quotient - 1 : quotient;
}

[[nodiscard]] float64 GetSquaredDistance(const HabitatPoint& left, const HabitatPoint& right) noexcept
{
    const float64 x = left.XMetres - right.XMetres;
    const float64 z = left.ZMetres - right.ZMetres;
    return x * x + z * z;
}

/// The best node of one site cell.
struct Candidate final
{
    uint32 Node = NONE;
    uint32 Units = 0;
    uint32 TieBreak = 0;
};

/// Size of a site cell in planning nodes.
struct SiteCells final
{
    int64 X = 1;
    int64 Z = 1;
};

/// Highest score first; the seed, and then the row order, choose among equal scores.
[[nodiscard]] bool IsBetter(const Candidate& left, const Candidate& right) noexcept
{
    if (left.Units != right.Units)
    {
        return left.Units > right.Units;
    }
    return left.TieBreak != right.TieBreak ? left.TieBreak < right.TieBreak : left.Node < right.Node;
}
} // namespace

class HabitatPlanAccess::Builder final
{
public:
    explicit Builder(const HabitatPlanner& planner) noexcept : mPlanner(planner), mRecipe(planner.GetRecipe()) {}

    [[nodiscard]] HabitatStatus
    Run(BorrowedView<const HabitatSurvey> surveys, HabitatPlan& outPlan, HabitatFailure& outFailure) noexcept
    {
        HabitatStatus status = joinSurveys(surveys, outFailure);
        if (status == HabitatStatus::Success)
        {
            status = locateAuthoredSites(outFailure);
        }
        if (status != HabitatStatus::Success)
        {
            return status;
        }
        if (derive() == false)
        {
            return FailHabitatAllocation(outFailure);
        }
        outPlan = foundation::Move(mPlan);
        return HabitatStatus::Success;
    }

private:
    /// What the plan needs about one species while it is derived.
    struct SpeciesState final
    {
        usize Species = 0;
        usize HabitatLayerIndex = 0;
        Array<uint8> IsNoSpawn; ///< Per node.
        Array<uint32> Labels;   ///< Component of each node with barriers.
        Array<uint8> HasRefuge; ///< Per component label.
        usize FirstRule = 0;    ///< Index of the species' first rule in the plan.
        usize FirstSite = 0;    ///< Index of its first site in the plan.
    };

    [[nodiscard]] HabitatStatus joinSurveys(BorrowedView<const HabitatSurvey> surveys,
                                            HabitatFailure& outFailure) noexcept
    {
        if (surveys.IsValid() == false || surveys.IsEmpty() == true || mRecipe.Id.IsEmpty() == true)
        {
            return FailHabitat(HabitatStatus::InvalidArgument,
                               "There is no survey to plan from.",
                               "Survey the terrain with this planner first.",
                               outFailure);
        }
        const HabitatSurvey& first = surveys[0];
        const HabitatLattice& lattice = first.mLattice;
        for (const HabitatSurvey& survey : surveys)
        {
            if (survey.mPlannerDigest != mPlanner.GetDigest() || survey.mBoundSources != first.mBoundSources ||
                survey.mLattice.IsSameAs(lattice) == false)
            {
                return FailHabitat(HabitatStatus::InconsistentSurveys,
                                   "The surveys come from different recipes, terrains or bound sources.",
                                   "Survey every tile again with this planner and the same sources.",
                                   outFailure);
            }
        }
        mPlan.mLattice = lattice;
        const usize nodeCount = lattice.GetNodeCount();
        Array<uint8> isCovered;
        if (TryCollectHabitatLayers(mRecipe, first.mBoundSources, mLayers) == false ||
            mScores.TryResize(nodeCount * mLayers.GetSize()) == false ||
            mEdgeGrades.TryResize(nodeCount * HABITAT_FORWARD_EDGE_COUNT) == false ||
            mWetEdges.TryResize(nodeCount) == false || isCovered.TryResize(nodeCount) == false)
        {
            return FailHabitatAllocation(outFailure);
        }
        for (const HabitatSurvey& survey : surveys)
        {
            if (copySurvey(survey, isCovered) == false)
            {
                return FailHabitat(HabitatStatus::InconsistentSurveys,
                                   "Two surveys disagree on a planning node they share.",
                                   "Survey every tile again from the same terrain and sources.",
                                   outFailure);
            }
        }
        usize missing = 0;
        for (const uint8 covered : isCovered)
        {
            missing += covered == 0 ? 1 : 0;
        }
        if (missing > 0)
        {
            BiomeMessageBuffer message{};
            AppendBiomeText(message, "The surveys miss ");
            AppendBiomeUnsigned(message, missing);
            AppendBiomeText(message, " of ");
            AppendBiomeUnsigned(message, nodeCount);
            AppendBiomeText(message, " planning nodes.");
            return FailHabitat(HabitatStatus::IncompleteCoverage,
                               message.GetView(),
                               "Survey the remaining tiles; a plan needs the whole terrain.",
                               outFailure);
        }
        return HabitatStatus::Success;
    }

    /// Copies a survey's nodes; false when a node already holds different values.
    [[nodiscard]] bool copySurvey(const HabitatSurvey& survey, Array<uint8>& inoutIsCovered) noexcept
    {
        const usize surveyNodes = survey.GetNodeCount();
        const usize nodeCount = inoutIsCovered.GetSize();
        for (usize local = 0; local < surveyNodes; ++local)
        {
            const usize node = (survey.mFirstRow + local / survey.mColumns) * mPlan.mLattice.Columns +
                               survey.mFirstColumn + local % survey.mColumns;
            const bool isShared = inoutIsCovered[node] != 0;
            inoutIsCovered[node] = 1;
            bool isEqual = true;
            for (usize layer = 0; layer < mLayers.GetSize(); ++layer)
            {
                HabitatScore& stored = mScores[layer * nodeCount + node];
                const HabitatScore& score = survey.mScores[layer * surveyNodes + local];
                isEqual = isEqual == true && stored == score;
                stored = score;
            }
            for (usize edge = 0; edge < HABITAT_FORWARD_EDGE_COUNT; ++edge)
            {
                float32& stored = mEdgeGrades[node * HABITAT_FORWARD_EDGE_COUNT + edge];
                const float32 grade = survey.mEdgeGrades[local * HABITAT_FORWARD_EDGE_COUNT + edge];
                isEqual = isEqual == true && stored == grade;
                stored = grade;
            }
            isEqual = isEqual == true && mWetEdges[node] == survey.mWetEdges[local];
            mWetEdges[node] = survey.mWetEdges[local];
            if (isShared == true && isEqual == false)
            {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] HabitatStatus locateAuthoredSites(HabitatFailure& outFailure) noexcept
    {
        for (const HabitatAuthoredSite& site : mRecipe.AuthoredSites)
        {
            const usize node = mPlan.mLattice.FindNearestNode(site.XMetres, site.ZMetres);
            if (node == HABITAT_NO_INDEX)
            {
                BiomeMessageBuffer message{};
                AppendBiomeText(message, "The authored site '");
                AppendBiomeText(message, site.Id.GetView());
                AppendBiomeText(message, "' lies outside the terrain.");
                return FailHabitat(HabitatStatus::OutsideDomain,
                                   message.GetView(),
                                   "Move the site onto the terrain, or remove it.",
                                   outFailure);
            }
            if (mAuthoredNodes.TryAdd(static_cast<uint32>(node)) == false)
            {
                return FailHabitatAllocation(outFailure);
            }
        }
        return HabitatStatus::Success;
    }

    /// Runs every stage; false when storage is unavailable.
    [[nodiscard]] bool derive() noexcept
    {
        const usize nodeCount = mPlan.mLattice.GetNodeCount();
        if (mPlan.mNodes.TryResize(nodeCount * mRecipe.Species.GetSize()) == false ||
            mIsRemovalMatched.TryResize(mRecipe.RemovedSites.GetSize()) == false)
        {
            return false;
        }
        for (const HabitatBarrier& barrier : mRecipe.Barriers)
        {
            if (mPlan.mBarriers.TryAdd(barrier.Id) == false)
            {
                return false;
            }
        }
        usize layer = 0;
        for (usize species = 0; species < mRecipe.Species.GetSize(); ++species)
        {
            if (deriveSpecies(species, layer) == false)
            {
                return false;
            }
            layer += 1 + mRecipe.Species[species].Sites.GetSize();
        }
        for (usize i = 0; i < mRecipe.RemovedSites.GetSize(); ++i)
        {
            if (mIsRemovalMatched[i] == 0 && mPlan.mUnmatchedRemovals.TryAdd(mRecipe.RemovedSites[i]) == false)
            {
                return false;
            }
        }
        return writeDigest();
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the species, then its layer.
    [[nodiscard]] bool deriveSpecies(usize species, usize layer) noexcept
    {
        const HabitatSpecies& profile = mRecipe.Species[species];
        SpeciesState state{};
        state.Species = species;
        state.HabitatLayerIndex = layer;
        state.FirstRule = mPlan.mRules.GetSize();
        state.FirstSite = mPlan.mSites.GetSize();
        HabitatMovementGraph graph(mPlan.mLattice, profile, mRecipe.Barriers);
        if (markNoSpawn(profile, state) == false || graph.TryBuild(mEdgeGrades, mWetEdges) == false ||
            graph.TryLabelComponents(HabitatBarrierMode::Respect, state.Labels) == false ||
            state.HasRefuge.TryResize(mPlan.mLattice.GetNodeCount()) == false)
        {
            return false;
        }
        HabitatSpeciesSummary summary{};
        summary.Id = profile.Id;
        if (summarizeLayer(layer, state, summary.Habitat) == false)
        {
            return false;
        }
        for (usize rule = 0; rule < profile.Sites.GetSize(); ++rule)
        {
            if (deriveRule(rule, state) == false)
            {
                return false;
            }
        }
        markReachability(state, summary);
        if (mPlan.mSpecies.TryAdd(foundation::Move(summary)) == false || deriveGroups(state, graph) == false)
        {
            return false;
        }
        for (const HabitatCorridorRule& corridor : profile.Corridors)
        {
            if (deriveCorridors(corridor, state, graph) == false)
            {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool markNoSpawn(const HabitatSpecies& profile, SpeciesState& inoutState) noexcept
    {
        const HabitatLattice& lattice = mPlan.mLattice;
        if (inoutState.IsNoSpawn.TryResize(lattice.GetNodeCount()) == false)
        {
            return false;
        }
        for (const HabitatNoSpawnRegion& region : mRecipe.NoSpawn)
        {
            if (IsHabitatSpeciesListed(region.Species, profile.Id.GetView()) == false)
            {
                continue;
            }
            for (usize node = 0; node < lattice.GetNodeCount(); ++node)
            {
                const HabitatPoint position = getNodePosition(node);
                if (IsInsideNoSpawn(region, position.XMetres, position.ZMetres) == true)
                {
                    inoutState.IsNoSpawn[node] = 1;
                }
            }
        }
        return true;
    }

    [[nodiscard]] bool
    summarizeLayer(usize layer, const SpeciesState& state, HabitatScoreSummary& outSummary) const noexcept
    {
        const HabitatLayer& source = mLayers[layer];
        outSummary.MinimumUnits = source.MinimumUnits;
        for (const HabitatFactor& factor : source.Factors)
        {
            if (outSummary.Factors.TryAdd({ .Factor = factor, .LimitedNodes = 0 }) == false)
            {
                return false;
            }
        }
        const BorrowedView<const HabitatScore> scores = getScores(layer);
        usize best = 0;
        for (usize node = 0; node < scores.GetSize(); ++node)
        {
            const HabitatScore& score = scores[node];
            best = score.Units > scores[best].Units ? node : best;
            if (score.Units >= source.MinimumUnits)
            {
                ++outSummary.SuitableNodes;
                outSummary.NoSpawnNodes += state.IsNoSpawn[node];
            }
            else
            {
                // A score below its positive minimum always has a limiting factor.
                ++outSummary.Factors[score.Limit].LimitedNodes;
            }
        }
        outSummary.Best = scores[best];
        outSummary.BestSample = mPlan.mLattice.GetNodeSample(best);
        return true;
    }

    [[nodiscard]] BorrowedView<const HabitatScore> getScores(usize layer) const noexcept
    {
        const usize nodeCount = mPlan.mLattice.GetNodeCount();
        return {mScores.GetData() + layer * nodeCount, nodeCount};
    }

    [[nodiscard]] HabitatPoint getNodePosition(usize node) const noexcept
    {
        return mPlan.mLattice.GetSamplePosition(mPlan.mLattice.GetNodeSample(node));
    }

    /// Whether a rule may use a node: suitable ground outside every no-spawn region.
    [[nodiscard]] bool isNodeUsable(usize layer, usize node, const SpeciesState& state) const noexcept
    {
        return getScores(layer)[node].Units >= mLayers[layer].MinimumUnits && state.IsNoSpawn[node] == 0;
    }

    [[nodiscard]] bool deriveRule(usize rule, SpeciesState& inoutState) noexcept
    {
        const HabitatSpecies& profile = mRecipe.Species[inoutState.Species];
        const HabitatSiteRule& source = profile.Sites[rule];
        const usize layer = inoutState.HabitatLayerIndex + 1 + rule;
        HabitatRuleSummary summary{};
        summary.Species = inoutState.Species;
        summary.Id = source.Id;
        summary.Kind = source.Kind;
        summary.Seasons = source.Seasons;
        const usize ruleIndex = mPlan.mRules.GetSize();
        Array<HabitatSite> sites;
        if (summarizeLayer(layer, inoutState, summary.Ground) == false ||
            addAuthoredSites(profile, ruleIndex, layer, sites, summary) == false ||
            addProposedSites(rule, ruleIndex, layer, inoutState, sites, summary) == false)
        {
            return false;
        }
        foundation::Sort(sites.GetData(), sites.GetSize(), [](const HabitatSite& left, const HabitatSite& right) {
            return left.Key != right.Key ? left.Key < right.Key
                                         : left.AuthoredId.GetView() < right.AuthoredId.GetView();
        });
        for (HabitatSite& site : sites)
        {
            const usize node = mPlan.mLattice.FindNearestNode(site.PositionMetres.XMetres, site.PositionMetres.ZMetres);
            site.Group = inoutState.Labels[node];
            if (source.Kind == HabitatSiteKind::Refuge)
            {
                inoutState.HasRefuge[site.Group] = 1;
            }
        }
        if (measureCapacity(source, layer, inoutState, sites) == false ||
            mPlan.mRules.TryAdd(foundation::Move(summary)) == false ||
            mPlan.mSites.TryAddRange(sites.AsView()) == false)
        {
            return false;
        }
        return true;
    }

    [[nodiscard]] bool
    addAuthoredSites(const HabitatSpecies& profile,
                     // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the rule, then its layer.
                     usize ruleIndex,
                     usize layer,
                     Array<HabitatSite>& inoutSites,
                     HabitatRuleSummary& inoutSummary) noexcept
    {
        for (usize i = 0; i < mRecipe.AuthoredSites.GetSize(); ++i)
        {
            const HabitatAuthoredSite& authored = mRecipe.AuthoredSites[i];
            if (authored.Species.GetView() != profile.Id.GetView() ||
                authored.Site.GetView() != inoutSummary.Id.GetView())
            {
                continue;
            }
            // The seed is left out: a new seed proposes other sites but keeps every authored one.
            WriteIdentity(mWriter, AUTHORED_SITE_IDENTITY, profile.Id.GetView(), authored.Site.GetView());
            WriteText(mWriter, authored.Id.GetView());
            HabitatSite site{};
            site.Key = GetKey(mWriter.ComputeDigest());
            site.Species = inoutSummary.Species;
            site.Rule = ruleIndex;
            site.IsAuthored = true;
            site.AuthoredId = authored.Id;
            site.Sample = mPlan.mLattice.GetNodeSample(mAuthoredNodes[i]);
            site.PositionMetres = { .XMetres = authored.XMetres, .ZMetres = authored.ZMetres };
            site.Score = getScores(layer)[mAuthoredNodes[i]];
            site.IsSuitable = site.Score.Units >= mLayers[layer].MinimumUnits;
            site.Capacity = authored.HasCapacity == true ? authored.Capacity : UNMEASURED_CAPACITY;
            ++inoutSummary.AuthoredSites;
            if (inoutSites.TryAdd(site) == false)
            {
                return false;
            }
        }
        return mWriter.HasFailed() == false;
    }

    /// The best usable node of every site cell. Cells lie on global addresses, so a repaint moves only sites whose own
    /// cell changed.
    [[nodiscard]] bool collectCandidates(const HabitatSiteRule& source,
                                         usize layer,
                                         const SpeciesState& state,
                                         Array<Candidate>& outCandidates,
                                         SiteCells& outCells) noexcept
    {
        const HabitatLattice& lattice = mPlan.mLattice;
        const float64 stride = static_cast<float64>(lattice.Stride);
        outCells.X = getCellNodes(source.SpacingMetres, lattice.SampleSpacingXMetres * stride);
        outCells.Z = getCellNodes(source.SpacingMetres, lattice.SampleSpacingZMetres * stride);
        const int64 firstNodeX = DivideDown(lattice.First.X, lattice.Stride);
        const int64 firstNodeZ = DivideDown(lattice.First.Z, lattice.Stride);
        const int64 firstCellX = DivideDown(firstNodeX, outCells.X);
        const int64 firstCellZ = DivideDown(firstNodeZ, outCells.Z);
        const usize columns = static_cast<usize>(
            DivideDown(firstNodeX + static_cast<int64>(lattice.Columns) - 1, outCells.X) - firstCellX + 1);
        const usize rows = static_cast<usize>(
            DivideDown(firstNodeZ + static_cast<int64>(lattice.Rows) - 1, outCells.Z) - firstCellZ + 1);
        WriteIdentity(mWriter, TIE_BREAK_IDENTITY, mRecipe.Species[state.Species].Id.GetView(), source.Id.GetView());
        mWriter.WriteUInt32(mRecipe.Seed);
        const math::RandomKey tieKey{ .Value = GetKey(mWriter.ComputeDigest()) };
        Array<Candidate> best;
        if (best.TryResize(columns * rows) == false)
        {
            return false;
        }
        for (usize node = 0; node < lattice.GetNodeCount(); ++node)
        {
            if (isNodeUsable(layer, node, state) == false)
            {
                continue;
            }
            const int64 nodeX = firstNodeX + static_cast<int64>(node % lattice.Columns);
            const int64 nodeZ = firstNodeZ + static_cast<int64>(node / lattice.Columns);
            const usize cell = static_cast<usize>(DivideDown(nodeZ, outCells.Z) - firstCellZ) * columns +
                               static_cast<usize>(DivideDown(nodeX, outCells.X) - firstCellX);
            Candidate candidate{};
            candidate.Node = static_cast<uint32>(node);
            candidate.Units = getScores(layer)[node].Units;
            if (best[cell].Node != NONE && candidate.Units < best[cell].Units)
            {
                continue;
            }
            const uint64 scope = (static_cast<uint64>(static_cast<uint32>(nodeZ)) << KEY_HALF_BITS) |
                                 static_cast<uint64>(static_cast<uint32>(nodeX));
            candidate.TieBreak = math::SampleUInt32(tieKey, { .Scope = scope, .Event = 0, .Dimension = 0 });
            if (best[cell].Node == NONE || IsBetter(candidate, best[cell]) == true)
            {
                best[cell] = candidate;
            }
        }
        for (const Candidate& candidate : best)
        {
            if (candidate.Node != NONE && outCandidates.TryAdd(candidate) == false)
            {
                return false;
            }
        }
        foundation::Sort(outCandidates.GetData(), outCandidates.GetSize(), IsBetter);
        return mWriter.HasFailed() == false;
    }

    /// Nodes along one axis of a cell whose diagonal neighbours may still hold sites a spacing apart.
    [[nodiscard]] static int64 getCellNodes(float64 spacingMetres, float64 nodeSpacingMetres) noexcept
    {
        return math::Max(static_cast<int64>(math::Floor(spacingMetres / nodeSpacingMetres)), int64{1});
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): profile, plan and layer indices.
    [[nodiscard]] bool addProposedSites(usize rule,
                                        usize ruleIndex,
                                        usize layer,
                                        const SpeciesState& state,
                                        Array<HabitatSite>& inoutSites,
                                        HabitatRuleSummary& inoutSummary) noexcept
    {
        const HabitatSpecies& profile = mRecipe.Species[state.Species];
        const HabitatSiteRule& source = profile.Sites[rule];
        const float64 spacingSquared = source.SpacingMetres * source.SpacingMetres;
        Array<Candidate> candidates;
        SiteCells cells{};
        if (collectCandidates(source, layer, state, candidates, cells) == false)
        {
            return false;
        }
        for (const Candidate& candidate : candidates)
        {
            HabitatSite site{};
            site.Sample = mPlan.mLattice.GetNodeSample(candidate.Node);
            site.PositionMetres = mPlan.mLattice.GetSamplePosition(site.Sample);
            site.Key = getProposedKey(profile, source, site.Sample, cells);
            if (takeRemoval(site.Key) == true)
            {
                ++inoutSummary.RemovedSites;
                continue;
            }
            bool isTooClose = false;
            for (const HabitatSite& other : inoutSites)
            {
                isTooClose = isTooClose == true ||
                             GetSquaredDistance(site.PositionMetres, other.PositionMetres) < spacingSquared;
            }
            if (isTooClose == true)
            {
                ++inoutSummary.TooCloseCandidates;
                continue;
            }
            if (inoutSummary.ProposedSites == source.MaximumSites)
            {
                ++inoutSummary.OverLimitCandidates;
                continue;
            }
            site.Species = state.Species;
            site.Rule = ruleIndex;
            site.Score = getScores(layer)[candidate.Node];
            site.Capacity = UNMEASURED_CAPACITY;
            ++inoutSummary.ProposedSites;
            if (inoutSites.TryAdd(site) == false)
            {
                return false;
            }
        }
        return mWriter.HasFailed() == false;
    }

    /// Identity of a proposal: its rule and site cell, so it survives small moves inside the cell.
    [[nodiscard]] uint64 getProposedKey(const HabitatSpecies& profile,
                                        const HabitatSiteRule& source,
                                        TerrainSampleAddress sample,
                                        const SiteCells& cells) noexcept
    {
        const int64 stride = mPlan.mLattice.Stride;
        WriteIdentity(mWriter, PROPOSED_SITE_IDENTITY, profile.Id.GetView(), source.Id.GetView());
        mWriter.WriteUInt32(mRecipe.Seed);
        WriteAddress(mWriter,
                     {
                         .X = DivideDown(DivideDown(sample.X, stride), cells.X),
                         .Z = DivideDown(DivideDown(sample.Z, stride), cells.Z),
                     });
        return GetKey(mWriter.ComputeDigest());
    }

    /// Whether the recipe removes a key; the match is recorded.
    [[nodiscard]] bool takeRemoval(uint64 key) noexcept
    {
        for (usize i = 0; i < mRecipe.RemovedSites.GetSize(); ++i)
        {
            if (mRecipe.RemovedSites[i] == key)
            {
                mIsRemovalMatched[i] = 1;
                return true;
            }
        }
        return false;
    }

    /// Give every usable node within a radius to its nearest connected site, then turn the ground into animals.
    [[nodiscard]] bool measureCapacity(const HabitatSiteRule& source,
                                       usize layer,
                                       const SpeciesState& state,
                                       Array<HabitatSite>& inoutSites) const noexcept
    {
        const HabitatLattice& lattice = mPlan.mLattice;
        const usize nodeCount = lattice.GetNodeCount();
        Array<uint32> owners;
        Array<float64> distances;
        Array<uint64> groundUnits;
        if (owners.TryResize(nodeCount, NONE) == false || distances.TryResize(nodeCount) == false ||
            groundUnits.TryResize(inoutSites.GetSize()) == false)
        {
            return false;
        }
        const float64 radiusSquared = source.RadiusMetres * source.RadiusMetres;
        const float64 nodeSpacingX = lattice.SampleSpacingXMetres * static_cast<float64>(lattice.Stride);
        const float64 nodeSpacingZ = lattice.SampleSpacingZMetres * static_cast<float64>(lattice.Stride);
        for (usize index = 0; index < inoutSites.GetSize(); ++index)
        {
            const HabitatSite& site = inoutSites[index];
            const usize center = getNode(site.Sample);
            const usize reachX = static_cast<usize>(math::Floor(source.RadiusMetres / nodeSpacingX)) + 1;
            const usize reachZ = static_cast<usize>(math::Floor(source.RadiusMetres / nodeSpacingZ)) + 1;
            const usize column = center % lattice.Columns;
            const usize row = center / lattice.Columns;
            const usize lastRow = math::Min(row + reachZ, static_cast<usize>(lattice.Rows) - 1);
            const usize lastColumn = math::Min(column + reachX, static_cast<usize>(lattice.Columns) - 1);
            for (usize z = row > reachZ ? row - reachZ : 0; z <= lastRow; ++z)
            {
                for (usize x = column > reachX ? column - reachX : 0; x <= lastColumn; ++x)
                {
                    const usize node = z * lattice.Columns + x;
                    // Measured from the site's node, so an authored site always owns the ground it stands on.
                    const float64 distance = GetSquaredDistance(getNodePosition(node), getNodePosition(center));
                    if (distance > radiusSquared || state.Labels[node] != site.Group ||
                        isNodeUsable(layer, node, state) == false ||
                        (owners[node] != NONE && distances[node] <= distance))
                    {
                        continue;
                    }
                    owners[node] = static_cast<uint32>(index);
                    distances[node] = distance;
                }
            }
        }
        for (usize node = 0; node < nodeCount; ++node)
        {
            if (owners[node] != NONE)
            {
                groundUnits[owners[node]] += getScores(layer)[node].Units;
            }
        }
        for (usize index = 0; index < inoutSites.GetSize(); ++index)
        {
            if (inoutSites[index].Capacity != UNMEASURED_CAPACITY)
            {
                continue;
            }
            const float64 hectares = static_cast<float64>(groundUnits[index]) /
                                     static_cast<float64>(HABITAT_SCORE_UNITS) * lattice.GetNodeHectares();
            const float64 animals = math::Floor(hectares * source.DensityPerHectare + CAPACITY_TOLERANCE);
            inoutSites[index].Capacity =
                static_cast<uint32>(math::Min(animals, static_cast<float64>(MAX_HABITAT_POPULATION)));
        }
        return true;
    }

    /// Node of a sample on the lattice.
    [[nodiscard]] usize getNode(TerrainSampleAddress sample) const noexcept
    {
        const HabitatLattice& lattice = mPlan.mLattice;
        const int64 stride = lattice.Stride;
        return static_cast<usize>((sample.Z - lattice.First.Z) / stride) * lattice.Columns +
               static_cast<usize>((sample.X - lattice.First.X) / stride);
    }

    void markReachability(const SpeciesState& state, HabitatSpeciesSummary& inoutSummary) noexcept
    {
        const usize nodeCount = mPlan.mLattice.GetNodeCount();
        const BorrowedView<const HabitatScore> scores = getScores(state.HabitatLayerIndex);
        for (usize node = 0; node < nodeCount; ++node)
        {
            HabitatNode& result = mPlan.mNodes[state.Species * nodeCount + node];
            result.Score = scores[node];
            if (scores[node].Units < mLayers[state.HabitatLayerIndex].MinimumUnits)
            {
                result.State = HabitatNodeState::Unsuitable;
            }
            else if (state.IsNoSpawn[node] != 0)
            {
                result.State = HabitatNodeState::NoSpawn;
            }
            else if (state.HasRefuge[state.Labels[node]] != 0)
            {
                result.State = HabitatNodeState::Reachable;
                ++inoutSummary.ReachableNodes;
            }
            else
            {
                result.State = HabitatNodeState::Disconnected;
                ++inoutSummary.DisconnectedNodes;
            }
        }
        for (usize i = state.FirstSite; i < mPlan.mSites.GetSize(); ++i)
        {
            mPlan.mSites[i].IsConnected = state.HasRefuge[mPlan.mSites[i].Group] != 0;
        }
    }

    /// Lowest season capacity of one group over the species' rules.
    void limitGroup(const SpeciesState& state, HabitatGroup& inoutGroup) const noexcept
    {
        bool hasLimit = false;
        for (usize index = 0; index < BIOME_SEASON_COUNT; ++index)
        {
            const BiomeSeason season = static_cast<BiomeSeason>(index);
            foundation::StaticArray<uint32, HABITAT_SITE_KIND_COUNT> capacities{};
            foundation::StaticArray<bool, HABITAT_SITE_KIND_COUNT> isActive{};
            for (usize rule = state.FirstRule; rule < mPlan.mRules.GetSize(); ++rule)
            {
                if (IsHabitatSeasonIncluded(mPlan.mRules[rule].Seasons, season) == true)
                {
                    isActive[static_cast<usize>(mPlan.mRules[rule].Kind)] = true;
                }
            }
            for (usize i = state.FirstSite; i < mPlan.mSites.GetSize(); ++i)
            {
                const HabitatSite& site = mPlan.mSites[i];
                const HabitatRuleSummary& rule = mPlan.mRules[site.Rule];
                if (site.Group == inoutGroup.Id && IsHabitatSeasonIncluded(rule.Seasons, season) == true)
                {
                    capacities[static_cast<usize>(rule.Kind)] += site.Capacity;
                }
            }
            for (usize kind = 0; kind < HABITAT_SITE_KIND_COUNT; ++kind)
            {
                if (isActive[kind] == true && (hasLimit == false || capacities[kind] < inoutGroup.PopulationLimit))
                {
                    hasLimit = true;
                    inoutGroup.PopulationLimit = capacities[kind];
                    inoutGroup.LimitSeason = season;
                    inoutGroup.LimitKind = static_cast<HabitatSiteKind>(kind);
                    inoutGroup.RefugeCapacity = capacities[static_cast<usize>(HabitatSiteKind::Refuge)];
                    inoutGroup.FeedingCapacity = capacities[static_cast<usize>(HabitatSiteKind::Feeding)];
                }
            }
        }
        if (inoutGroup.HasRefuge == false)
        {
            inoutGroup.PopulationLimit = 0;
        }
    }

    [[nodiscard]] bool deriveGroups(const SpeciesState& state, const HabitatMovementGraph& graph) noexcept
    {
        const usize nodeCount = mPlan.mLattice.GetNodeCount();
        HabitatSpeciesSummary& summary = mPlan.mSpecies[state.Species];
        Array<uint32> groupOfLabel;
        Array<HabitatGroup> groups;
        if (groupOfLabel.TryResize(nodeCount, NONE) == false)
        {
            return false;
        }
        const auto findOrAddGroup = // ludus-style: inferred-type: closure
            [&](usize node) -> HabitatGroup* {
            const uint32 label = state.Labels[node];
            if (groupOfLabel[label] == NONE)
            {
                HabitatGroup group{};
                group.Species = state.Species;
                group.Id = label;
                group.Anchor = mPlan.mLattice.GetNodeSample(node);
                group.HasRefuge = state.HasRefuge[label] != 0;
                groupOfLabel[label] = static_cast<uint32>(groups.GetSize());
                if (groups.TryAdd(group) == false)
                {
                    return nullptr;
                }
            }
            return &groups[groupOfLabel[label]];
        };
        const BorrowedView<const HabitatNode> nodes = mPlan.GetNodes(state.Species);
        for (usize node = 0; node < nodeCount; ++node)
        {
            if (nodes[node].State != HabitatNodeState::Reachable && nodes[node].State != HabitatNodeState::Disconnected)
            {
                continue;
            }
            HabitatGroup* const groupOrNull = findOrAddGroup(node);
            if (groupOrNull == nullptr)
            {
                return false;
            }
            ++groupOrNull->EligibleNodes;
        }
        for (usize i = state.FirstSite; i < mPlan.mSites.GetSize(); ++i)
        {
            if (findOrAddGroup(getNode(mPlan.mSites[i].Sample)) == nullptr)
            {
                return false;
            }
        }
        // Groups with a refuge lead by identity; disconnected ones follow by size, so the bound drops the smallest.
        foundation::Sort(groups.GetData(), groups.GetSize(), [](const HabitatGroup& left, const HabitatGroup& right) {
            if (left.HasRefuge != right.HasRefuge)
            {
                return left.HasRefuge;
            }
            if (left.HasRefuge == false && left.EligibleNodes != right.EligibleNodes)
            {
                return left.EligibleNodes > right.EligibleNodes;
            }
            return left.Id < right.Id;
        });
        uint64 populationLimit = 0;
        const usize firstGroup = mPlan.mGroups.GetSize();
        for (HabitatGroup& group : groups)
        {
            summary.DisconnectedGroupCount += group.HasRefuge == false && group.EligibleNodes > 0 ? 1 : 0;
            if (group.HasRefuge == false && summary.DisconnectedGroupCount > MAX_HABITAT_DISCONNECTED_GROUPS)
            {
                continue;
            }
            limitGroup(state, group);
            populationLimit += group.PopulationLimit;
            if (mPlan.mGroups.TryAdd(group) == false)
            {
                return false;
            }
        }
        const uint32 maximum = mRecipe.Species[state.Species].MaximumPopulation;
        summary.IsLimitedByMaximum = populationLimit > maximum;
        summary.PopulationLimit = summary.IsLimitedByMaximum == true ? maximum : static_cast<uint32>(populationLimit);
        return graph.HasBlockedEdges() == false || findGroupBarriers(state, graph, firstGroup) == true;
    }

    /// Names a barrier along each disconnected group that would reach a refuge without barriers.
    [[nodiscard]] bool
    findGroupBarriers(const SpeciesState& state, const HabitatMovementGraph& graph, usize firstGroup) noexcept
    {
        const usize nodeCount = mPlan.mLattice.GetNodeCount();
        Array<uint32> openLabels;
        Array<uint8> hasOpenRefuge;
        if (graph.TryLabelComponents(HabitatBarrierMode::Ignore, openLabels) == false ||
            hasOpenRefuge.TryResize(nodeCount) == false)
        {
            return false;
        }
        for (usize node = 0; node < nodeCount; ++node)
        {
            if (state.HasRefuge[state.Labels[node]] != 0)
            {
                hasOpenRefuge[openLabels[node]] = 1;
            }
        }
        for (usize i = firstGroup; i < mPlan.mGroups.GetSize(); ++i)
        {
            HabitatGroup& group = mPlan.mGroups[i];
            // A component's label is its lowest node.
            if (group.HasRefuge == true || hasOpenRefuge[openLabels[group.Id]] == 0)
            {
                continue;
            }
            for (uint32 node = group.Id; node < nodeCount && group.Barrier == HABITAT_NO_INDEX; ++node)
            {
                if (state.Labels[node] != group.Id)
                {
                    continue;
                }
                const uint32 neighbour = graph.FindBlockedNeighbour(node);
                HabitatPoint crossing{};
                if (neighbour != node && state.Labels[neighbour] != group.Id)
                {
                    group.Barrier = graph.FindBarrier(node, neighbour, crossing);
                }
            }
        }
        return true;
    }

    [[nodiscard]] usize findRule(const SpeciesState& state, std::string_view id) const noexcept
    {
        usize rule = state.FirstRule;
        while (mPlan.mRules[rule].Id.GetView() != id)
        {
            // Validation guarantees that the referenced rule exists.
            ++rule;
        }
        return rule;
    }

    [[nodiscard]] bool deriveCorridors(const HabitatCorridorRule& source,
                                       const SpeciesState& state,
                                       const HabitatMovementGraph& graph) noexcept
    {
        const HabitatSpecies& profile = mRecipe.Species[state.Species];
        const usize fromRule = findRule(state, source.From.GetView());
        const usize toRule = findRule(state, source.To.GetView());
        Array<uint32> destinations;
        Array<usize> starts;
        for (usize i = state.FirstSite; i < mPlan.mSites.GetSize(); ++i)
        {
            const HabitatSite& site = mPlan.mSites[i];
            if ((site.Rule == toRule && destinations.TryAdd(static_cast<uint32>(getNode(site.Sample))) == false) ||
                (site.Rule == fromRule && starts.TryAdd(i) == false))
            {
                return false;
            }
        }
        HabitatCorridor corridor{};
        corridor.Species = state.Species;
        corridor.Rule = source.Id;
        corridor.Season = source.Season;
        corridor.MaximumLengthMetres = source.MaximumLengthMetres;
        corridor.Reason = HabitatCorridorReason::NoSite;
        WriteIdentity(mWriter, CORRIDOR_IDENTITY, profile.Id.GetView(), source.Id.GetView());
        if (starts.IsEmpty() == true)
        {
            // One result still records that the movement was asked for and cannot start.
            corridor.Key = GetKey(mWriter.ComputeDigest());
            return mWriter.HasFailed() == false && mPlan.mCorridors.TryAdd(foundation::Move(corridor)) == true;
        }
        const BorrowedView<const HabitatScore> scores = getScores(state.HabitatLayerIndex);
        Array<uint64> costs;
        Array<uint64> openCosts;
        if (graph.TryComputeCosts(destinations.AsView(), scores, HabitatBarrierMode::Respect, costs) == false ||
            (graph.HasBlockedEdges() == true &&
             graph.TryComputeCosts(destinations.AsView(), scores, HabitatBarrierMode::Ignore, openCosts) == false))
        {
            return false;
        }
        for (const usize start : starts)
        {
            HabitatCorridor result = corridor;
            WriteIdentity(mWriter, CORRIDOR_IDENTITY, profile.Id.GetView(), source.Id.GetView());
            mWriter.WriteUInt64(mPlan.mSites[start].Key);
            result.Key = GetKey(mWriter.ComputeDigest());
            result.FromSite = start;
            if (destinations.IsEmpty() == false &&
                routeCorridor(toRule, state, graph, costs, openCosts, result) == false)
            {
                return false;
            }
            if (mWriter.HasFailed() == true || mPlan.mCorridors.TryAdd(foundation::Move(result)) == false)
            {
                return false;
            }
        }
        return true;
    }

    /// Decides one corridor from the costs with barriers and, when a barrier matters, without them.
    [[nodiscard]] bool routeCorridor(usize toRule,
                                     const SpeciesState& state,
                                     const HabitatMovementGraph& graph,
                                     const Array<uint64>& costs,
                                     const Array<uint64>& openCosts,
                                     HabitatCorridor& inoutCorridor) const noexcept
    {
        const uint32 start = static_cast<uint32>(getNode(mPlan.mSites[inoutCorridor.FromSite].Sample));
        const bool isReached = costs[start] != HABITAT_UNREACHABLE;
        const bool isObstructed = openCosts.IsEmpty() == false && openCosts[start] < costs[start];
        if (isObstructed == true)
        {
            Array<uint32> nodes;
            if (traceRoute(start,
                           toRule,
                           state,
                           graph,
                           openCosts,
                           HabitatBarrierMode::Ignore,
                           nodes,
                           inoutCorridor.BlockedRoute) == false)
            {
                return false;
            }
            for (usize i = 1; i < nodes.GetSize() && inoutCorridor.Barrier == HABITAT_NO_INDEX; ++i)
            {
                inoutCorridor.Barrier = graph.FindBarrier(nodes[i - 1], nodes[i], inoutCorridor.CrossingMetres);
            }
        }
        if (isReached == false)
        {
            inoutCorridor.Reason =
                isObstructed == true ? HabitatCorridorReason::Barrier : HabitatCorridorReason::Ground;
            return true;
        }
        Array<uint32> nodes;
        if (traceRoute(start, toRule, state, graph, costs, HabitatBarrierMode::Respect, nodes, inoutCorridor.Route) ==
            false)
        {
            return false;
        }
        if (inoutCorridor.Route.LengthMetres > inoutCorridor.MaximumLengthMetres)
        {
            inoutCorridor.Reason = HabitatCorridorReason::TooLong;
            return true;
        }
        inoutCorridor.Status = isObstructed == true ? HabitatCorridorStatus::Alternate : HabitatCorridorStatus::Open;
        inoutCorridor.Reason = HabitatCorridorReason::None;
        return true;
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the start node, then the rule it leads to.
    [[nodiscard]] bool traceRoute(uint32 start,
                                  usize toRule,
                                  const SpeciesState& state,
                                  const HabitatMovementGraph& graph,
                                  const Array<uint64>& costs,
                                  HabitatBarrierMode mode,
                                  Array<uint32>& outNodes,
                                  HabitatRoute& outRoute) const noexcept
    {
        if (graph.TryTraceRoute(start,
                                costs.AsView(),
                                getScores(state.HabitatLayerIndex),
                                mode,
                                outNodes,
                                outRoute.LengthMetres) == false)
        {
            return false;
        }
        for (const uint32 node : outNodes)
        {
            if (outRoute.Nodes.TryAdd(mPlan.mLattice.GetNodeSample(node)) == false)
            {
                return false;
            }
        }
        for (usize i = state.FirstSite; i < mPlan.mSites.GetSize() && outRoute.ToSite == HABITAT_NO_INDEX; ++i)
        {
            if (mPlan.mSites[i].Rule == toRule && getNode(mPlan.mSites[i].Sample) == outNodes.GetLast())
            {
                outRoute.ToSite = i;
            }
        }
        return true;
    }

    static void writeRoute(GenerationByteWriter& inoutWriter, const HabitatRoute& route) noexcept
    {
        inoutWriter.WriteUInt64(route.ToSite);
        WriteNumber(inoutWriter, route.LengthMetres);
        inoutWriter.WriteUInt32(static_cast<uint32>(route.Nodes.GetSize()));
        for (const TerrainSampleAddress& node : route.Nodes)
        {
            WriteAddress(inoutWriter, node);
        }
    }

    [[nodiscard]] bool writeDigest() noexcept
    {
        GenerationByteWriter& writer = mWriter;
        writer.Clear();
        writer.WriteUInt32(HABITAT_PLAN_VERSION);
        writer.WriteDigest(mPlanner.GetDigest());
        const HabitatLattice& lattice = mPlan.mLattice;
        WriteAddress(writer, lattice.Domain.Minimum);
        WriteAddress(writer, lattice.Domain.Maximum);
        for (const float64 number :
             {lattice.SampleSpacingXMetres, lattice.SampleSpacingZMetres, lattice.DomainXMetres, lattice.DomainZMetres})
        {
            WriteNumber(writer, number);
        }
        for (const HabitatNode& node : mPlan.mNodes)
        {
            writer.WriteUInt16(node.Score.Units);
            writer.WriteUInt8(node.Score.Limit);
            writer.WriteUInt8(static_cast<uint8>(node.State));
        }
        for (const HabitatSpeciesSummary& species : mPlan.mSpecies)
        {
            writer.WriteUInt32(species.PopulationLimit);
            writer.WriteUInt64(species.DisconnectedGroupCount);
        }
        writer.WriteUInt32(static_cast<uint32>(mPlan.mSites.GetSize()));
        for (const HabitatSite& site : mPlan.mSites)
        {
            writer.WriteUInt64(site.Key);
            writer.WriteUInt32(static_cast<uint32>(site.Rule));
            WriteAddress(writer, site.Sample);
            writer.WriteUInt16(site.Score.Units);
            writer.WriteUInt32(site.Capacity);
            writer.WriteUInt32(site.Group);
            writer.WriteUInt8(site.IsConnected == true ? 1 : 0);
        }
        writer.WriteUInt32(static_cast<uint32>(mPlan.mGroups.GetSize()));
        for (const HabitatGroup& group : mPlan.mGroups)
        {
            writer.WriteUInt32(group.Id);
            writer.WriteUInt64(group.EligibleNodes);
            writer.WriteUInt32(group.PopulationLimit);
            writer.WriteUInt64(group.Barrier);
        }
        writer.WriteUInt32(static_cast<uint32>(mPlan.mCorridors.GetSize()));
        for (const HabitatCorridor& corridor : mPlan.mCorridors)
        {
            writer.WriteUInt64(corridor.Key);
            writer.WriteUInt8(static_cast<uint8>(corridor.Status));
            writer.WriteUInt8(static_cast<uint8>(corridor.Reason));
            writer.WriteUInt64(corridor.Barrier);
            writeRoute(writer, corridor.Route);
            writeRoute(writer, corridor.BlockedRoute);
        }
        mPlan.mDigest = writer.ComputeDigest();
        return writer.HasFailed() == false;
    }

    /// Marks a derived capacity that has not been measured; above every valid capacity.
    static constexpr uint32 UNMEASURED_CAPACITY = 0xFFFFFFFFU;

    const HabitatPlanner& mPlanner;
    const HabitatRecipe& mRecipe;
    Array<HabitatLayer> mLayers;
    Array<HabitatScore> mScores;
    Array<float32> mEdgeGrades;
    Array<uint8> mWetEdges;
    Array<uint32> mAuthoredNodes;
    Array<uint8> mIsRemovalMatched;
    GenerationByteWriter mWriter;
    HabitatPlan mPlan;
};

HabitatStatus HabitatPlanner::TryPlan(BorrowedView<const HabitatSurvey> surveys,
                                      HabitatPlan& outPlan,
                                      HabitatFailure& outFailure) const noexcept
{
    outFailure = {};
    HabitatPlanAccess::Builder builder(*this);
    return builder.Run(surveys, outPlan, outFailure);
}

BorrowedView<const HabitatNode> HabitatPlan::GetNodes(usize species) const noexcept
{
    if (species >= mNodes.GetSize() / math::Max(mLattice.GetNodeCount(), usize{1}))
    {
        return {};
    }
    return {mNodes.GetData() + species * mLattice.GetNodeCount(), mLattice.GetNodeCount()};
}

std::string_view GetHabitatNodeStateName(HabitatNodeState state) noexcept
{
    switch (state)
    {
        case HabitatNodeState::Unsuitable:
            return "unsuitable";
        case HabitatNodeState::NoSpawn:
            return "no_spawn";
        case HabitatNodeState::Disconnected:
            return "disconnected";
        case HabitatNodeState::Reachable:
            return "reachable";
    }
    return "unknown";
}

std::string_view GetHabitatCorridorStatusName(HabitatCorridorStatus status) noexcept
{
    switch (status)
    {
        case HabitatCorridorStatus::Open:
            return "open";
        case HabitatCorridorStatus::Alternate:
            return "alternate";
        case HabitatCorridorStatus::Unresolved:
            return "unresolved";
    }
    return "unknown";
}

std::string_view GetHabitatCorridorReasonName(HabitatCorridorReason reason) noexcept
{
    switch (reason)
    {
        case HabitatCorridorReason::None:
            return "none";
        case HabitatCorridorReason::NoSite:
            return "no_site";
        case HabitatCorridorReason::Barrier:
            return "barrier";
        case HabitatCorridorReason::Ground:
            return "slope_or_water";
        case HabitatCorridorReason::TooLong:
            return "too_long";
    }
    return "unknown";
}
} // namespace ludus::content::procedural
