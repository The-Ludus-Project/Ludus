#pragma once

// World building slice WB08: habitat suitability, refuges, feeding sites, population limits and seasonal corridors.
//
// A HabitatPlanner scores every planning node of a terrain for each species of a habitat recipe, tile by tile
// (TrySurvey), and then derives one plan over the complete domain (TryPlan). Eligibility, the score of the ground, is
// kept apart from reachability, whether that ground connects to a refuge over slopes, water and barriers. The plan is
// data for authors and later population work: it places nothing and does not verify movement against collision.
// Contract: docs/architecture/environment-generation.md#wildlife-habitat-and-corridors-wb08-implemented.
//
// Thanks to the U.S. Fish and Wildlife Service, "Standards for the Development of Habitat Suitability Index Models"
// (103 ESM, 1981), for suitability graphs over single habitat variables that combine into one index from 0 to 1. Ludus
// combines them by their minimum, so every score names its limiting factor. Thanks to Frank Adriaensen and co-authors,
// "The application of 'least-cost' modelling as a functional landscape model", Landscape and Urban Planning 64(4),
// 2003, pp. 233-247 (https://doi.org/10.1016/S0169-2046(02)00242-6), for least-cost connections between habitat over
// resisting ground. Ludus uses integer costs, so tiles, machines and repeated cooks choose the same route.

#include <ludus/foundation/base/core.h>

#include <ludus/content/content.h>
#include <ludus/content/procedural/biome/biome_classification.h>
#include <ludus/content/procedural/biome/habitat_recipe.h>
#include <ludus/content/procedural/core/generation_bytes.h>
#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::content::procedural
{
/// Version of the scoring, selection and routing rules; it enters every site key and plan digest.
inline constexpr uint32 HABITAT_PLAN_VERSION = 1;
/// Units of a full score.
inline constexpr uint32 HABITAT_SCORE_UNITS = BIOME_WEIGHT_UNITS;
/// Most planning nodes in one plan: 512 by 512.
inline constexpr usize MAX_HABITAT_NODES = usize{1} << 18U;
/// Factor index of a score that nothing limits.
inline constexpr uint8 HABITAT_NO_FACTOR = 0xFF;
/// Index of an absent site, barrier or group.
inline constexpr usize HABITAT_NO_INDEX = BIOME_NO_INDEX;
/// Distance reported where the terrain holds no water at all, in metres.
inline constexpr float32 HABITAT_NO_WATER_DISTANCE_METRES = 1.0e9F;
/// Most disconnected groups listed for one species, largest first; the rest are only counted.
inline constexpr usize MAX_HABITAT_DISCONNECTED_GROUPS = 32;

/// @brief Outcome of a habitat operation.
enum class HabitatStatus : uint8
{
    Success,               ///< Completed; the outputs are written.
    InvalidArgument,       ///< The planner is empty, a region is inverted or outside the field set, or a view is bad.
    MissingRequiredSource, ///< A curve or preference reads a required input that is not bound.
    OutsideDomain,         ///< An input or authored site does not lie on the terrain, or does not cover it.
    InsufficientSupport,   ///< The fields lack samples between the region's planning nodes.
    LimitExceeded,         ///< The terrain has more than MAX_HABITAT_NODES planning nodes at this stride.
    InconsistentSurveys,   ///< Surveys come from different inputs, or disagree on a shared node.
    IncompleteCoverage,    ///< The surveys do not cover the terrain.
    AllocationFailed,      ///< Storage could not be allocated.
};

/// @brief Cause and next step of a failed habitat operation; empty text on success.
struct HabitatFailure final
{
    content::MessageText Message{}; ///< What is wrong, with the input or counts involved.
    content::MessageText Repair{};  ///< Concrete next step.
};

/// @brief Water of one complete terrain domain: which samples are wet and how far every sample is from water.
///
/// Move-only and immutable once built. Distances are exact between lattice samples, so tiles share their values.
class HabitatWater final
{
public:
    /// Create empty water, which covers no sample.
    HabitatWater() noexcept = default;
    /// Transfer the samples, leaving the source empty.
    HabitatWater(HabitatWater&& other) noexcept = default;
    /// Replace the samples by transfer, leaving a distinct source empty.
    HabitatWater& operator=(HabitatWater&& other) noexcept = default;

    /// Inclusive samples covered: the complete domain of the terrain it was built for.
    [[nodiscard]] LUDUS_INLINE const terrain::TerrainSampleRegion& GetRegion() const noexcept
    {
        return mRegion;
    }
    /// Distance to the nearest wet sample in metres, row-major with +X fastest: zero on water and
    /// HABITAT_NO_WATER_DISTANCE_METRES when no sample is wet. Valid while this owner lives unchanged.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const float32> GetDistancesMetres() const noexcept
    {
        return {mDistancesMetres.GetData(), mDistancesMetres.GetSize()};
    }
    /// Number of wet samples.
    [[nodiscard]] LUDUS_INLINE uint64 GetWetSampleCount() const noexcept
    {
        return mWetSampleCount;
    }

private:
    friend struct HabitatWaterAccess;

    terrain::TerrainSampleRegion mRegion{};
    foundation::Array<float32> mDistancesMetres;
    uint64 mWetSampleCount = 0;
};

/// @brief Measure the distance to water from a mask of wet samples.
/// @param fieldSet Any field set of the terrain, for its domain and spacing.
/// @param wetSamples One nonzero byte per wet sample of the complete domain, row-major with +X fastest; borrowed for
/// the call.
/// @param outWater Replaced only on Success.
/// @param outFailure Replaced; names the reason and a next step on failure.
/// @return Success, MissingRequiredSource without terrain, InvalidArgument for a mask of another size, or
/// AllocationFailed.
[[nodiscard]] HabitatStatus TryBuildHabitatWater(const EnvironmentFieldSet& fieldSet,
                                                 foundation::BorrowedView<const uint8> wetSamples,
                                                 HabitatWater& outWater,
                                                 HabitatFailure& outFailure) noexcept;

/// @brief Find streams and lakes in the terrain's drainage and measure the distance to them.
/// @param fieldSet Fields of the complete domain with drainage bound.
/// @param settings Thresholds, normally HabitatRecipe::DrainageWater.
/// @param outWater Replaced only on Success. Terrain without water is not a failure.
/// @param outFailure Replaced; names the reason and a next step on failure.
/// @return Success, MissingRequiredSource without drainage, InsufficientSupport for a tile, or AllocationFailed.
[[nodiscard]] HabitatStatus TryBuildHabitatDrainageWater(const EnvironmentFieldSet& fieldSet,
                                                         const HabitatDrainageWater& settings,
                                                         HabitatWater& outWater,
                                                         HabitatFailure& outFailure) noexcept;

/// @brief Borrowed vegetation cover of one lattice region.
struct HabitatCover final
{
    terrain::TerrainSampleRegion Region{};            ///< Inclusive samples covered.
    foundation::BorrowedView<const float32> Fraction; ///< Cover in [0, 1], row-major with +X fastest.
};

/// @brief Optional inputs beside the terrain fields. Each is borrowed for the call; a null input is unbound.
struct HabitatSources final
{
    /// Biome weights; required only when a species lists biome preferences.
    const BiomeClassification* ClassificationOrNull = nullptr;
    /// Water; unbound water ignores water.distance curves and blocks no movement. Required when the recipe authors
    /// drainage_water.
    const HabitatWater* WaterOrNull = nullptr;
    /// Vegetation cover; unbound cover ignores cover.fraction curves.
    const HabitatCover* CoverOrNull = nullptr;
};

/// @brief One input of a score. A species' factors come first; a site rule appends its own.
struct HabitatFactor final
{
    HabitatFactorSource Source = HabitatFactorSource::Field;              ///< Input kind.
    EnvironmentFieldChannel Channel = EnvironmentFieldChannel::Elevation; ///< Field of Source Field.
    bool IsSiteFactor = false; ///< Whether the site rule, rather than the species, adds the factor.
    bool IsBound = true;       ///< Whether the input was available; an unbound factor never limits a score.
};

/// Name of a factor: a field name such as "terrain.slope", "water.distance", "cover.fraction" or "biome".
[[nodiscard]] std::string_view GetHabitatFactorName(const HabitatFactor& factor) noexcept;

/// @brief Score of one node for a species or site rule.
struct HabitatScore final
{
    uint16 Units = 0;                ///< Smallest factor in HABITAT_SCORE_UNITS.
    uint8 Limit = HABITAT_NO_FACTOR; ///< First factor with that value; HABITAT_NO_FACTOR for a full score.

    /// Whether both fields are equal.
    [[nodiscard]] friend bool operator==(const HabitatScore&, const HabitatScore&) noexcept = default;
};

class HabitatPlanner;

/// @brief Planning nodes of a terrain: every sample whose global address is a multiple of the stride on both axes.
struct HabitatLattice final
{
    terrain::TerrainSampleRegion Domain{}; ///< Complete terrain domain in samples.
    terrain::TerrainSampleAddress First{}; ///< Sample of node (0, 0).
    uint32 Stride = 1;                     ///< Samples between nodes.
    uint32 Columns = 0;                    ///< Nodes along +X.
    uint32 Rows = 0;                       ///< Nodes along +Z.
    float64 SampleSpacingXMetres = 0;      ///< Distance between samples along X.
    float64 SampleSpacingZMetres = 0;      ///< Distance between samples along Z.
    float64 DomainXMetres = 0;             ///< World X of the domain's minimum sample.
    float64 DomainZMetres = 0;             ///< World Z of the domain's minimum sample.

    /// Number of nodes.
    [[nodiscard]] LUDUS_INLINE usize GetNodeCount() const noexcept
    {
        return static_cast<usize>(Columns) * Rows;
    }
    /// Global sample of a node index, which counts row by row with +X fastest.
    [[nodiscard]] terrain::TerrainSampleAddress GetNodeSample(usize node) const noexcept;
    /// World position of a sample.
    [[nodiscard]] HabitatPoint GetSamplePosition(terrain::TerrainSampleAddress sample) const noexcept;
    /// Node nearest to a World position, or HABITAT_NO_INDEX outside the terrain. A midpoint resolves toward +X, +Z.
    [[nodiscard]] usize FindNearestNode(float64 xMetres, float64 zMetres) const noexcept;
    /// Ground one node stands for, in hectares.
    [[nodiscard]] float64 GetNodeHectares() const noexcept;
    /// Whether two lattices describe the same nodes at the same World positions.
    [[nodiscard]] bool IsSameAs(const HabitatLattice& other) const noexcept;
};

/// @brief Scores and ground of the planning nodes inside one lattice region. Move-only and immutable once made.
class HabitatSurvey final
{
public:
    /// Create an empty survey.
    HabitatSurvey() noexcept = default;
    /// Transfer the samples, leaving the source empty.
    HabitatSurvey(HabitatSurvey&& other) noexcept = default;
    /// Replace the samples by transfer, leaving a distinct source empty.
    HabitatSurvey& operator=(HabitatSurvey&& other) noexcept = default;

    /// Region that was surveyed, in samples.
    [[nodiscard]] LUDUS_INLINE const terrain::TerrainSampleRegion& GetRegion() const noexcept
    {
        return mRegion;
    }
    /// Planning nodes stored; zero for a region that falls between nodes.
    [[nodiscard]] LUDUS_INLINE usize GetNodeCount() const noexcept
    {
        return mColumns * mRows;
    }

private:
    friend class HabitatPlanner;
    friend struct HabitatPlanAccess;

    HabitatLattice mLattice{};
    terrain::TerrainSampleRegion mRegion{};
    GenerationDigest mPlannerDigest{};
    usize mFirstColumn = 0; ///< Column of the first stored node in mLattice.
    usize mFirstRow = 0;
    usize mColumns = 0;
    usize mRows = 0;
    uint8 mBoundSources = 0;                 ///< Bit per bound optional source.
    foundation::Array<HabitatScore> mScores; ///< Layer by layer, node by node.
    foundation::Array<float32> mEdgeGrades;  ///< Steepest step along each of a node's forward edges.
    foundation::Array<uint8> mWetEdges;      ///< Bit per forward edge that touches water.
};

/// @brief What one node offers a species.
enum class HabitatNodeState : uint8
{
    Unsuitable,   ///< The score lies below the species minimum.
    NoSpawn,      ///< Suitable, but inside a no-spawn region.
    Disconnected, ///< Eligible, but no refuge of the species can be reached from it.
    Reachable,    ///< Eligible and connected to a refuge.
};

/// Name of a node state for reports, for example "disconnected".
[[nodiscard]] std::string_view GetHabitatNodeStateName(HabitatNodeState state) noexcept;

/// @brief One node of a species' map.
struct HabitatNode final
{
    HabitatScore Score{};                                  ///< Species score and its limiting factor.
    HabitatNodeState State = HabitatNodeState::Unsuitable; ///< Eligibility and reachability.
};

/// @brief Nodes that one factor keeps below a minimum score.
struct HabitatFactorCount final
{
    HabitatFactor Factor{};  ///< Input.
    uint64 LimitedNodes = 0; ///< Unsuitable nodes for which this factor is the limit.
};

/// @brief Why ground does or does not qualify for a species or site rule.
struct HabitatScoreSummary final
{
    uint32 MinimumUnits = 0;                       ///< Score a node must reach.
    uint64 SuitableNodes = 0;                      ///< Nodes that reach it.
    uint64 NoSpawnNodes = 0;                       ///< Suitable nodes excluded by a no-spawn region.
    HabitatScore Best{};                           ///< Highest score anywhere, first in row order.
    terrain::TerrainSampleAddress BestSample{};    ///< Where it occurs.
    foundation::Array<HabitatFactorCount> Factors; ///< Every factor, with the nodes it limits.
};

/// @brief Habitat and population of one species.
struct HabitatSpeciesSummary final
{
    BiomeIdentifier Id{};              ///< Species.
    HabitatScoreSummary Habitat{};     ///< Scores of its general habitat.
    uint64 ReachableNodes = 0;         ///< Eligible nodes connected to a refuge.
    uint64 DisconnectedNodes = 0;      ///< Eligible nodes without one.
    uint64 DisconnectedGroupCount = 0; ///< Separate areas those nodes form.
    uint32 PopulationLimit = 0;        ///< Sum of its groups' limits, at most the authored maximum.
    bool IsLimitedByMaximum = false;   ///< Whether the authored maximum lowered the limit.
};

/// @brief How one site rule produced its sites.
struct HabitatRuleSummary final
{
    usize Species = 0;                              ///< Index into GetSpecies().
    BiomeIdentifier Id{};                           ///< Site rule.
    HabitatSiteKind Kind = HabitatSiteKind::Refuge; ///< Use of the site.
    uint8 Seasons = 0;                              ///< Seasons in which it is used.
    HabitatScoreSummary Ground{};                   ///< Scores of its ground.
    uint32 AuthoredSites = 0;                       ///< Sites placed by hand.
    uint32 ProposedSites = 0;                       ///< Sites the planner chose.
    uint32 RemovedSites = 0;                        ///< Proposals the recipe removes.
    uint32 TooCloseCandidates = 0;                  ///< Candidates within the spacing of a better or authored site.
    uint32 OverLimitCandidates = 0;                 ///< Candidates beyond the rule's maximum number of sites.
};

/// @brief One refuge or feeding site.
struct HabitatSite final
{
    uint64 Key = 0;                         ///< Stable identity; see GetHabitatSiteKeyText.
    usize Species = 0;                      ///< Index into GetSpecies().
    usize Rule = 0;                         ///< Index into GetRules().
    bool IsAuthored = false;                ///< Whether the recipe places it.
    BiomeIdentifier AuthoredId{};           ///< Authored identity; empty for a proposal.
    terrain::TerrainSampleAddress Sample{}; ///< Planning node.
    HabitatPoint PositionMetres{};          ///< Authored position, or the node's position.
    HabitatScore Score{};                   ///< Score of the rule at the node.
    bool IsSuitable = true;                 ///< False for an authored site whose ground scores below the minimum.
    uint32 Capacity = 0;                    ///< Animals supported.
    bool IsConnected = false;               ///< Whether a refuge can be reached; always true for a refuge.
    uint32 Group = 0;                       ///< Identity shared by sites that can reach one another.
};

/// @brief One connected area of a species' eligible habitat.
struct HabitatGroup final
{
    usize Species = 0;                             ///< Index into GetSpecies().
    uint32 Id = 0;                                 ///< Matches HabitatSite::Group.
    terrain::TerrainSampleAddress Anchor{};        ///< First eligible node or site in row order.
    uint64 EligibleNodes = 0;                      ///< Eligible nodes it contains.
    bool HasRefuge = false;                        ///< Whether it contains a refuge; without one its limit is zero.
    uint32 RefugeCapacity = 0;                     ///< Refuge capacity in the limiting season.
    uint32 FeedingCapacity = 0;                    ///< Feeding capacity in the limiting season.
    BiomeSeason LimitSeason = BiomeSeason::Spring; ///< Season with the lowest capacity.
    HabitatSiteKind LimitKind = HabitatSiteKind::Refuge; ///< Kind of site that sets the limit.
    uint32 PopulationLimit = 0;                          ///< Animals the group supports all year.
    usize Barrier = HABITAT_NO_INDEX; ///< Barrier that cuts the group off from a refuge, when one does.
};

/// @brief Outcome of one corridor.
enum class HabitatCorridorStatus : uint8
{
    Open,       ///< The cheapest route is free.
    Alternate,  ///< A barrier crosses the cheapest route; the plan holds a way around it.
    Unresolved, ///< No acceptable route exists; Reason says why.
};

/// @brief Why a corridor is unresolved.
enum class HabitatCorridorReason : uint8
{
    None,    ///< The corridor has a route.
    NoSite,  ///< The rule it starts from, or leads to, has no site.
    Barrier, ///< Barriers separate the sites; without them a route exists.
    Ground,  ///< Slopes or water separate the sites even without barriers.
    TooLong, ///< The cheapest route is longer than the authored maximum.
};

/// Name of a corridor status for reports, for example "alternate".
[[nodiscard]] std::string_view GetHabitatCorridorStatusName(HabitatCorridorStatus status) noexcept;
/// Name of an unresolved reason for reports, for example "barrier".
[[nodiscard]] std::string_view GetHabitatCorridorReasonName(HabitatCorridorReason reason) noexcept;

/// @brief A route over planning nodes.
struct HabitatRoute final
{
    usize ToSite = HABITAT_NO_INDEX;                        ///< Destination, an index into GetSites().
    float64 LengthMetres = 0;                               ///< Horizontal length.
    foundation::Array<terrain::TerrainSampleAddress> Nodes; ///< From start to destination; empty without a route.
};

/// @brief One seasonal corridor from one site. Eligibility for planning, not verified movement.
struct HabitatCorridor final
{
    uint64 Key = 0;                           ///< Stable identity from the species, corridor rule and starting site.
    usize Species = 0;                        ///< Index into GetSpecies().
    BiomeIdentifier Rule{};                   ///< Corridor rule.
    BiomeSeason Season = BiomeSeason::Autumn; ///< Season of the movement.
    float64 MaximumLengthMetres = 0;          ///< Authored maximum.
    usize FromSite = HABITAT_NO_INDEX; ///< Starting site, or HABITAT_NO_INDEX when the rule it starts from has none.
    HabitatCorridorStatus Status = HabitatCorridorStatus::Unresolved; ///< Outcome.
    HabitatCorridorReason Reason = HabitatCorridorReason::None;       ///< Why it is unresolved.
    HabitatRoute Route{};             ///< Cheapest route that respects barriers; kept when it is too long.
    HabitatRoute BlockedRoute{};      ///< Cheapest route without barriers, when a barrier crosses it.
    usize Barrier = HABITAT_NO_INDEX; ///< First barrier across BlockedRoute, an index into GetBarriers().
    HabitatPoint CrossingMetres{};    ///< Where that barrier crosses it.
};

/// @brief Habitat, sites, population limits and corridors of one terrain. Move-only and immutable once made.
class HabitatPlan final
{
public:
    /// Create an empty plan.
    HabitatPlan() noexcept = default;
    /// Transfer the plan, leaving the source empty.
    HabitatPlan(HabitatPlan&& other) noexcept = default;
    /// Replace the plan by transfer, leaving a distinct source empty.
    HabitatPlan& operator=(HabitatPlan&& other) noexcept = default;

    /// Planning nodes.
    [[nodiscard]] LUDUS_INLINE const HabitatLattice& GetLattice() const noexcept
    {
        return mLattice;
    }
    /// Species in ID order.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const HabitatSpeciesSummary> GetSpecies() const noexcept
    {
        return {mSpecies.GetData(), mSpecies.GetSize()};
    }
    /// Site rules by species, then ID.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const HabitatRuleSummary> GetRules() const noexcept
    {
        return {mRules.GetData(), mRules.GetSize()};
    }
    /// Sites by rule, then key.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const HabitatSite> GetSites() const noexcept
    {
        return {mSites.GetData(), mSites.GetSize()};
    }
    /// Groups by species: those with a refuge by ID, then the largest disconnected ones.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const HabitatGroup> GetGroups() const noexcept
    {
        return {mGroups.GetData(), mGroups.GetSize()};
    }
    /// Corridors by species, corridor rule and starting site.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const HabitatCorridor> GetCorridors() const noexcept
    {
        return {mCorridors.GetData(), mCorridors.GetSize()};
    }
    /// Barrier IDs in order, for HabitatCorridor::Barrier and HabitatGroup::Barrier.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const BiomeIdentifier> GetBarriers() const noexcept
    {
        return {mBarriers.GetData(), mBarriers.GetSize()};
    }
    /// Removed keys that match no proposal, for example after the ground or the seed changed.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const uint64> GetUnmatchedRemovals() const noexcept
    {
        return {mUnmatchedRemovals.GetData(), mUnmatchedRemovals.GetSize()};
    }
    /// Every node of one species, row by row with +X fastest; an empty view for a bad index.
    [[nodiscard]] foundation::BorrowedView<const HabitatNode> GetNodes(usize species) const noexcept;
    /// SHA-256 of the lattice and every node, site, group and corridor; equal plans have equal digests however their
    /// surveys were tiled.
    [[nodiscard]] LUDUS_INLINE const GenerationDigest& GetDigest() const noexcept
    {
        return mDigest;
    }

private:
    friend struct HabitatPlanAccess;

    HabitatLattice mLattice{};
    foundation::Array<HabitatSpeciesSummary> mSpecies;
    foundation::Array<HabitatRuleSummary> mRules;
    foundation::Array<HabitatSite> mSites;
    foundation::Array<HabitatGroup> mGroups;
    foundation::Array<HabitatCorridor> mCorridors;
    foundation::Array<BiomeIdentifier> mBarriers;
    foundation::Array<uint64> mUnmatchedRemovals;
    foundation::Array<HabitatNode> mNodes;
    GenerationDigest mDigest{};
};

/// @brief One factor of an inspected node.
struct HabitatInspectedFactor final
{
    HabitatFactor Factor{};         ///< Input.
    float64 Value = 0;              ///< Sampled value in canonical units; the weighted suitability for Biome.
    float64 Suitability = 1;        ///< Suitability in [0, 1].
    bool IsNeutralFallback = false; ///< Whether Value is the declared neutral value of an unbound field.
};

/// @brief Score of a species or site rule at an inspected node.
struct HabitatInspectedScore final
{
    BiomeIdentifier Id{};                              ///< Species or site rule.
    uint32 MinimumUnits = 0;                           ///< Score it must reach.
    HabitatScore Score{};                              ///< Its score; Limit indexes Factors.
    foundation::Array<HabitatInspectedFactor> Factors; ///< Every factor in order.
};

/// @brief Why one node scores as it does for one species.
struct HabitatInspection final
{
    terrain::TerrainSampleAddress Sample{};         ///< Planning node nearest to the requested position.
    HabitatPoint PositionMetres{};                  ///< Its World position.
    HabitatInspectedScore Habitat{};                ///< The species' general habitat.
    foundation::Array<HabitatInspectedScore> Sites; ///< Every site rule of the species, in ID order.
    BiomeIdentifier NoSpawn{};                      ///< First no-spawn region containing the node; empty when none.
};

/// @brief A validated habitat recipe, ready to survey and plan. Move-only and immutable once created.
///
/// Every method is const and keeps no shared state, so tiles may be surveyed concurrently.
class HabitatPlanner final
{
public:
    /// Create an empty planner, which plans nothing.
    HabitatPlanner() noexcept = default;
    /// Transfer the recipe, leaving the source empty.
    HabitatPlanner(HabitatPlanner&& other) noexcept = default;
    /// Replace the recipe by transfer, leaving a distinct source empty.
    HabitatPlanner& operator=(HabitatPlanner&& other) noexcept = default;

    /// The recipe with its sets in ID order. Valid while this owner lives unchanged.
    [[nodiscard]] LUDUS_INLINE const HabitatRecipe& GetRecipe() const noexcept
    {
        return mRecipe;
    }
    /// Digest of the plan version and everything in the recipe except its revision and display names.
    [[nodiscard]] LUDUS_INLINE const GenerationDigest& GetDigest() const noexcept
    {
        return mDigest;
    }
    /// Whether a curve reads the channel; a caller computes drainage or loads a climate only when needed.
    [[nodiscard]] LUDUS_INLINE bool IsChannelUsed(EnvironmentFieldChannel channel) const noexcept
    {
        return mIsChannelUsed[static_cast<usize>(channel)];
    }
    /// Whether any species lists biome preferences, so a classification must be bound.
    [[nodiscard]] LUDUS_INLINE bool IsClassificationUsed() const noexcept
    {
        return mIsClassificationUsed;
    }

    /// @brief Field samples needed to survey a region: the region grown by one stride, clipped to the domain.
    /// @param fieldSet Any field set of the terrain.
    /// @param region Inclusive samples to survey, inside the domain.
    /// @param outSupport Region a tile field set must cover; written only on Success.
    /// @param outFailure Replaced; names the reason and a next step on failure.
    [[nodiscard]] HabitatStatus TryGetSupportRegion(const EnvironmentFieldSet& fieldSet,
                                                    const terrain::TerrainSampleRegion& region,
                                                    terrain::TerrainSampleRegion& outSupport,
                                                    HabitatFailure& outFailure) const noexcept;

    /// @brief Score the planning nodes of one region.
    /// @param fieldSet Fields covering TryGetSupportRegion of the region; borrowed for the call.
    /// @param sources Optional biome, water and cover inputs covering the same samples.
    /// @param region Inclusive samples to survey. Tiles may share samples, and need not align with the stride.
    /// @param outSurvey Replaced only on Success.
    /// @param outFailure Replaced; names the reason and a next step on failure.
    [[nodiscard]] HabitatStatus TrySurvey(const EnvironmentFieldSet& fieldSet,
                                          const HabitatSources& sources,
                                          const terrain::TerrainSampleRegion& region,
                                          HabitatSurvey& outSurvey,
                                          HabitatFailure& outFailure) const noexcept;

    /// @brief Derive the plan of a terrain from surveys that together cover it.
    /// @param surveys Surveys of this planner over the same inputs, in any order.
    /// @param outPlan Replaced only on Success. Missing sites and unresolved corridors are results, not failures.
    /// @param outFailure Replaced; names the reason and a next step on failure.
    [[nodiscard]] HabitatStatus TryPlan(foundation::BorrowedView<const HabitatSurvey> surveys,
                                        HabitatPlan& outPlan,
                                        HabitatFailure& outFailure) const noexcept;

    /// @brief Explain the scores of the planning node nearest to a World position.
    /// @param fieldSet Fields storing that node; borrowed for the call.
    /// @param sources The inputs the plan was surveyed with.
    /// @param species Index of the species in GetRecipe().
    /// @param positionMetres World position on the terrain.
    /// @param outInspection Replaced only on Success; its scores equal the survey's.
    /// @param outFailure Replaced; names the reason and a next step on failure.
    [[nodiscard]] HabitatStatus TryInspect(const EnvironmentFieldSet& fieldSet,
                                           const HabitatSources& sources,
                                           usize species,
                                           HabitatPoint positionMetres,
                                           HabitatInspection& outInspection,
                                           HabitatFailure& outFailure) const noexcept;

private:
    friend struct HabitatPlanAccess;

    HabitatRecipe mRecipe;
    foundation::StaticArray<bool, ENVIRONMENT_FIELD_CHANNEL_COUNT> mIsChannelUsed{};
    bool mIsClassificationUsed = false;
    GenerationDigest mDigest{};
};

/// @brief Validate a recipe and compile it into a planner.
/// @param recipe Recipe to compile; an empty species list is valid and yields an empty plan.
/// @param outPlanner Replaced only on Success.
/// @param outDiagnostics Replaced with the recipe's findings.
/// @return Success; InvalidSource with findings; InvalidArgument beyond a bound; or AllocationFailed.
[[nodiscard]] BiomeStatus TryCreateHabitatPlanner(const HabitatRecipe& recipe,
                                                  HabitatPlanner& outPlanner,
                                                  BiomeDiagnostics& outDiagnostics) noexcept;
} // namespace ludus::content::procedural
