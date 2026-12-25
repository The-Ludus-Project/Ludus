// WB08 habitat survey: scores every planning node for each species and site rule, and measures the ground along the
// edges between nodes. A node reads only its own samples and the samples along its edges, so tiles agree exactly.
#include <ludus/content/procedural/biome/habitat_plan.h>

#include "internal/habitat_layers.h"
#include "internal/habitat_order.h"
#include "internal/habitat_regions.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural
{
namespace
{
namespace math = foundation::math;
using foundation::Array;
using foundation::BorrowedView;
using foundation::StaticArray;
using terrain::TerrainSampleAddress;
using terrain::TerrainSampleRegion;

/// Square metres in one hectare.
constexpr float64 SQUARE_METRES_PER_HECTARE = 10000.0;

[[nodiscard]] bool IsInside(const TerrainSampleRegion& region, TerrainSampleAddress sample) noexcept
{
    return sample.X >= region.Minimum.X && sample.X <= region.Maximum.X && sample.Z >= region.Minimum.Z &&
           sample.Z <= region.Maximum.Z;
}

[[nodiscard]] bool IsInside(const TerrainSampleRegion& outer, const TerrainSampleRegion& inner) noexcept
{
    return inner.Minimum.X <= inner.Maximum.X && inner.Minimum.Z <= inner.Maximum.Z &&
           IsInside(outer, inner.Minimum) == true && IsInside(outer, inner.Maximum) == true;
}

[[nodiscard]] bool AreAddressesEqual(TerrainSampleAddress left, TerrainSampleAddress right) noexcept
{
    return left.X == right.X && left.Z == right.Z;
}

/// Smallest multiple of stride that is at least value.
[[nodiscard]] int64 RoundUpToMultiple(int64 value, int64 stride) noexcept
{
    const int64 remainder = value % stride;
    return remainder > 0 ? value + (stride - remainder) : value - remainder;
}

/// Row-major index of a sample inside a region that contains it.
[[nodiscard]] usize GetRegionIndex(const TerrainSampleRegion& region, TerrainSampleAddress sample) noexcept
{
    const usize columns = static_cast<usize>(region.Maximum.X - region.Minimum.X) + 1;
    return static_cast<usize>(sample.Z - region.Minimum.Z) * columns + static_cast<usize>(sample.X - region.Minimum.X);
}

/// Values of every input at one node.
struct NodeInputs final
{
    StaticArray<float64, ENVIRONMENT_FIELD_CHANNEL_COUNT> Values{};
    StaticArray<bool, ENVIRONMENT_FIELD_CHANNEL_COUNT> IsNeutralFallback{};
    float64 WaterDistanceMetres = 0;
    float64 CoverFraction = 0;
    BiomeSampleWeights Biomes{};
};

/// A suitability with its biome preferences resolved against the bound classification.
struct ResolvedSuitability final
{
    const HabitatSuitability* SourceOrNull = nullptr; ///< Nonnull once resolved.
    Array<uint32> BiomeUnits; ///< Preference per biome of the classification; empty when biomes do not matter.
};

/// Evaluates the factors of one suitability in order, lowering inoutScore. inoutFactor counts the factors, and
/// inspectOrNull receives each of them.
void EvaluateFactors(const ResolvedSuitability& suitability,
                     const Array<HabitatFactor>& factors,
                     const NodeInputs& inputs,
                     usize& inoutFactor,
                     HabitatScore& inoutScore,
                     Array<HabitatInspectedFactor>* inspectOrNull) noexcept
{
    const usize curveCount = suitability.SourceOrNull->Curves.GetSize();
    const usize count = curveCount + (suitability.SourceOrNull->Biomes.IsEmpty() == true ? 0 : 1);
    for (usize i = 0; i < count; ++i)
    {
        const HabitatFactor& factor = factors[inoutFactor];
        HabitatInspectedFactor inspected{};
        inspected.Factor = factor;
        uint32 units = HABITAT_SCORE_UNITS;
        switch (factor.Source)
        {
            case HabitatFactorSource::Field:
                inspected.Value = inputs.Values[static_cast<usize>(factor.Channel)];
                inspected.IsNeutralFallback = inputs.IsNeutralFallback[static_cast<usize>(factor.Channel)];
                break;
            case HabitatFactorSource::WaterDistance:
                inspected.Value = inputs.WaterDistanceMetres;
                break;
            case HabitatFactorSource::CoverFraction:
                inspected.Value = inputs.CoverFraction;
                break;
            case HabitatFactorSource::Biome: {
                uint64 sum = 0;
                for (usize weight = 0; weight < inputs.Biomes.WeightCount; ++weight)
                {
                    const BiomeWeight& share = inputs.Biomes.Weights[weight];
                    sum += static_cast<uint64>(share.Units) * suitability.BiomeUnits[share.Biome];
                }
                units = static_cast<uint32>(sum / BIOME_WEIGHT_UNITS);
                inspected.Suitability = static_cast<float64>(units) / static_cast<float64>(HABITAT_SCORE_UNITS);
                inspected.Value = inspected.Suitability;
                break;
            }
        }
        if (i < curveCount && factor.IsBound == true)
        {
            inspected.Suitability =
                EvaluateBiomeSuitability(suitability.SourceOrNull->Curves[i].Curve, inspected.Value);
            units = QuantizeHabitatSuitability(inspected.Suitability);
        }
        if (units < inoutScore.Units)
        {
            inoutScore = { .Units = static_cast<uint16>(units), .Limit = static_cast<uint8>(inoutFactor) };
        }
        if (inspectOrNull != nullptr)
        {
            inspectOrNull->Add(inspected);
        }
        ++inoutFactor;
    }
}

/// Reads the inputs of nodes and scores every layer of one planner over one set of sources.
class NodeScorer final
{
public:
    NodeScorer(const HabitatPlanner& planner,
               const EnvironmentFieldSet& fieldSet,
               const HabitatSources& sources) noexcept
        : mPlanner(planner), mFieldSet(fieldSet), mSources(sources)
    {
    }

    [[nodiscard]] const Array<HabitatLayer>& GetLayers() const noexcept
    {
        return mLayers;
    }

    [[nodiscard]] uint8 GetBoundSources() const noexcept
    {
        return mBoundSources;
    }

    /// Checks that every required input is bound and covers support, and resolves biome names.
    [[nodiscard]] HabitatStatus Prepare(const TerrainSampleRegion& support, HabitatFailure& outFailure) noexcept
    {
        mBoundSources = static_cast<uint8>((mSources.ClassificationOrNull != nullptr ? HABITAT_CLASSIFICATION_BIT : 0) |
                                           (mSources.WaterOrNull != nullptr ? HABITAT_WATER_BIT : 0) |
                                           (mSources.CoverOrNull != nullptr ? HABITAT_COVER_BIT : 0));
        if (TryCollectHabitatLayers(mPlanner.GetRecipe(), mBoundSources, mLayers) == false)
        {
            return FailHabitatAllocation(outFailure);
        }
        HabitatStatus status = checkChannels(outFailure);
        if (status == HabitatStatus::Success)
        {
            status = checkOptionalSources(support, outFailure);
        }
        if (status == HabitatStatus::Success)
        {
            status = resolveBiomes(outFailure);
        }
        return status;
    }

    [[nodiscard]] HabitatStatus
    ReadInputs(TerrainSampleAddress sample, NodeInputs& outInputs, HabitatFailure& outFailure) const noexcept
    {
        float64 x = 0;
        float64 z = 0;
        EnvironmentFieldStatus status = mFieldSet.TryGetSampleWorldPosition(sample, x, z);
        for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
        {
            const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(index);
            if (mPlanner.IsChannelUsed(channel) == false || status != EnvironmentFieldStatus::Success)
            {
                continue;
            }
            EnvironmentScalarSample scalar{};
            status = IsEnvironmentClimateChannel(channel) == true
                         ? mFieldSet.TrySampleScalar(channel, x, z, scalar)
                         : mFieldSet.TryReadGridSampleScalar(channel, sample, scalar);
            outInputs.Values[index] = static_cast<float64>(scalar.Value);
            outInputs.IsNeutralFallback[index] = scalar.IsNeutralFallback;
            if (status != EnvironmentFieldStatus::Success)
            {
                BiomeMessageBuffer message{};
                AppendBiomeText(message, "The source of ");
                AppendBiomeText(message, GetEnvironmentFieldChannelName(channel));
                AppendBiomeText(message, " does not cover every planning node.");
                return FailHabitat(HabitatStatus::OutsideDomain,
                                   message.GetView(),
                                   "Extend that source over the whole terrain.",
                                   outFailure);
            }
        }
        if (mSources.WaterOrNull != nullptr)
        {
            const usize index = GetRegionIndex(mSources.WaterOrNull->GetRegion(), sample);
            outInputs.WaterDistanceMetres = static_cast<float64>(mSources.WaterOrNull->GetDistancesMetres()[index]);
        }
        if (mSources.CoverOrNull != nullptr)
        {
            const usize index = GetRegionIndex(mSources.CoverOrNull->Region, sample);
            outInputs.CoverFraction = static_cast<float64>(mSources.CoverOrNull->Fraction[index]);
            // The negated comparison also rejects a non-finite fraction.
            if ((outInputs.CoverFraction >= 0 && outInputs.CoverFraction <= 1) == false)
            {
                return FailHabitat(HabitatStatus::InvalidArgument,
                                   "A cover fraction lies outside 0 to 1.",
                                   "Supply cover as a fraction of the ground, from 0 to 1.",
                                   outFailure);
            }
        }
        if (mPlanner.IsClassificationUsed() == true)
        {
            const bool isRead = mSources.ClassificationOrNull->TryGetSample(sample, outInputs.Biomes);
            static_cast<void>(isRead);
        }
        return HabitatStatus::Success;
    }

    /// Scores a layer. A site rule starts from the general score of its species, which precedes it.
    [[nodiscard]] HabitatScore Score(usize layer,
                                     const HabitatScore& speciesScore,
                                     const NodeInputs& inputs,
                                     Array<HabitatInspectedFactor>* inspectOrNull) const noexcept
    {
        const HabitatLayer& source = mLayers[layer];
        HabitatScore score{ .Units = static_cast<uint16>(HABITAT_SCORE_UNITS), .Limit = HABITAT_NO_FACTOR };
        usize factor = 0;
        if (source.RuleOrNull == nullptr)
        {
            EvaluateFactors(mResolved[layer], source.Factors, inputs, factor, score, inspectOrNull);
            return score;
        }
        // The species' own factors lead the rule's list; their minimum is already known.
        score = speciesScore;
        factor = source.Factors.GetSize() - GetOwnFactorCount(source.RuleOrNull->Suitability);
        EvaluateFactors(mResolved[layer], source.Factors, inputs, factor, score, inspectOrNull);
        return score;
    }

    [[nodiscard]] static usize GetOwnFactorCount(const HabitatSuitability& suitability) noexcept
    {
        return suitability.Curves.GetSize() + (suitability.Biomes.IsEmpty() == true ? 0 : 1);
    }

private:
    [[nodiscard]] HabitatStatus checkChannels(HabitatFailure& outFailure) const noexcept
    {
        for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
        {
            const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(index);
            const EnvironmentFieldDescriptor& descriptor = mFieldSet.GetDescriptor(channel);
            if (mPlanner.IsChannelUsed(channel) == false || descriptor.IsBound == true ||
                descriptor.MissingPolicy.Kind == EnvironmentFieldMissingPolicyKind::OptionalNeutral)
            {
                continue;
            }
            BiomeMessageBuffer message{};
            AppendBiomeText(message, "Species '");
            AppendBiomeText(message, findReader(channel));
            AppendBiomeText(message, "' reads ");
            AppendBiomeText(message, GetEnvironmentFieldChannelName(channel));
            AppendBiomeText(message, ", which has no bound source.");
            return FailHabitat(HabitatStatus::MissingRequiredSource,
                               message.GetView(),
                               IsEnvironmentDrainageChannel(channel) == true
                                   ? "Build the fields with drainage enabled, or remove the curve."
                                   : "Bind the source of that field, or remove the curve.",
                               outFailure);
        }
        return HabitatStatus::Success;
    }

    /// First species with a curve over the channel.
    [[nodiscard]] std::string_view findReader(EnvironmentFieldChannel channel) const noexcept
    {
        for (const HabitatLayer& layer : mLayers)
        {
            for (const HabitatFactor& factor : layer.Factors)
            {
                if (factor.Source == HabitatFactorSource::Field && factor.Channel == channel)
                {
                    return layer.ProfileOrNull->Id.GetView();
                }
            }
        }
        return {};
    }

    [[nodiscard]] HabitatStatus checkOptionalSources(const TerrainSampleRegion& support,
                                                     HabitatFailure& outFailure) const noexcept
    {
        if (mPlanner.IsClassificationUsed() == true)
        {
            if (mSources.ClassificationOrNull == nullptr)
            {
                return FailHabitat(HabitatStatus::MissingRequiredSource,
                                   "A species lists biome preferences, but no biome classification is bound.",
                                   "Choose a biome recipe, or remove 'biomes' from the profile.",
                                   outFailure);
            }
            if (mSources.ClassificationOrNull->IsEmpty() == true ||
                IsInside(mSources.ClassificationOrNull->GetRegion(), support) == false)
            {
                return FailHabitat(HabitatStatus::OutsideDomain,
                                   "The biome classification does not cover the surveyed region.",
                                   "Classify the whole region first.",
                                   outFailure);
            }
        }
        if (mSources.WaterOrNull == nullptr && mPlanner.GetRecipe().HasDrainageWater == true)
        {
            return FailHabitat(HabitatStatus::MissingRequiredSource,
                               "The recipe finds water in the terrain's drainage, but no water is bound.",
                               "Build it with TryBuildHabitatDrainageWater, or remove drainage_water.",
                               outFailure);
        }
        if (mSources.WaterOrNull != nullptr && (mSources.WaterOrNull->GetDistancesMetres().IsEmpty() == true ||
                                                IsInside(mSources.WaterOrNull->GetRegion(), support) == false))
        {
            return FailHabitat(HabitatStatus::OutsideDomain,
                               "The water does not cover the surveyed region.",
                               "Build the water for this terrain.",
                               outFailure);
        }
        if (mSources.CoverOrNull != nullptr)
        {
            const HabitatCover& cover = *mSources.CoverOrNull;
            if (IsInside(cover.Region, support) == false || cover.Fraction.IsValid() == false ||
                cover.Fraction.GetSize() != GetRegionIndex(cover.Region, cover.Region.Maximum) + 1)
            {
                return FailHabitat(HabitatStatus::OutsideDomain,
                                   "The vegetation cover does not cover the surveyed region.",
                                   "Supply one fraction for every sample of its region, covering the terrain.",
                                   outFailure);
            }
        }
        return HabitatStatus::Success;
    }

    [[nodiscard]] HabitatStatus resolveBiomes(HabitatFailure& outFailure) noexcept
    {
        for (const HabitatLayer& layer : mLayers)
        {
            ResolvedSuitability resolved{};
            resolved.SourceOrNull =
                layer.RuleOrNull == nullptr ? &layer.ProfileOrNull->Suitability : &layer.RuleOrNull->Suitability;
            if (resolved.SourceOrNull->Biomes.IsEmpty() == false)
            {
                const BorrowedView<const BiomeIdentifier> biomes = mSources.ClassificationOrNull->GetBiomes();
                if (resolved.BiomeUnits.TryResize(biomes.GetSize()) == false)
                {
                    return FailHabitatAllocation(outFailure);
                }
                for (const HabitatBiomePreference& preference : resolved.SourceOrNull->Biomes)
                {
                    usize biome = 0;
                    while (biome < biomes.GetSize() && biomes[biome].GetView() != preference.Biome.GetView())
                    {
                        ++biome;
                    }
                    if (biome == biomes.GetSize())
                    {
                        BiomeMessageBuffer message{};
                        AppendBiomeText(message, "Species '");
                        AppendBiomeText(message, layer.ProfileOrNull->Id.GetView());
                        AppendBiomeText(message, "' prefers biome '");
                        AppendBiomeText(message, preference.Biome.GetView());
                        AppendBiomeText(message, "', which the classification does not enable.");
                        return FailHabitat(HabitatStatus::InvalidArgument,
                                           message.GetView(),
                                           "Enable the biome in the biome recipe, or correct the profile.",
                                           outFailure);
                    }
                    resolved.BiomeUnits[biome] = QuantizeHabitatSuitability(preference.Suitability);
                }
            }
            if (mResolved.TryAdd(foundation::Move(resolved)) == false)
            {
                return FailHabitatAllocation(outFailure);
            }
        }
        return HabitatStatus::Success;
    }

    const HabitatPlanner& mPlanner;
    const EnvironmentFieldSet& mFieldSet;
    const HabitatSources& mSources;
    Array<HabitatLayer> mLayers;
    Array<ResolvedSuitability> mResolved;
    uint8 mBoundSources = 0;
};

/// Measures the ground along edges from the elevation samples of a support region.
class EdgeProbe final
{
public:
    EdgeProbe(const HabitatLattice& lattice,
              const TerrainSampleRegion& support,
              const HabitatWater* waterOrNull) noexcept
        : mLattice(lattice), mSupport(support), mWaterOrNull(waterOrNull)
    {
    }

    [[nodiscard]] HabitatStatus Prepare(const EnvironmentFieldSet& fieldSet, HabitatFailure& outFailure) noexcept
    {
        if (mElevationMetres.TryResize(GetRegionIndex(mSupport, mSupport.Maximum) + 1) == false)
        {
            return FailHabitatAllocation(outFailure);
        }
        usize index = 0;
        for (int64 z = mSupport.Minimum.Z; z <= mSupport.Maximum.Z; ++z)
        {
            for (int64 x = mSupport.Minimum.X; x <= mSupport.Maximum.X; ++x)
            {
                EnvironmentScalarSample sample{};
                if (fieldSet.TryReadGridSampleScalar(EnvironmentFieldChannel::Elevation, { .X = x, .Z = z }, sample) !=
                    EnvironmentFieldStatus::Success)
                {
                    return FailHabitat(HabitatStatus::InsufficientSupport,
                                       "The fields do not reach the neighbouring planning nodes.",
                                       "Build the tile's fields over TryGetSupportRegion of the region.",
                                       outFailure);
                }
                mElevationMetres[index] = sample.Value;
                ++index;
            }
        }
        return HabitatStatus::Success;
    }

    /// Whether the edge ends on the terrain; then its steepest step, and whether it touches water. Every sample along
    /// the edge counts, so a ditch or cliff narrower than the stride is not skipped.
    [[nodiscard]] bool
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the start, then the step from it.
    Measure(TerrainSampleAddress start, HabitatStep step, float32& outGrade, bool& outIsWet) const noexcept
    {
        const int64 stride = mLattice.Stride;
        const TerrainSampleAddress end{ .X = start.X + step.X * stride, .Z = start.Z + step.Z * stride };
        if (IsInside(mLattice.Domain, end) == false)
        {
            return false;
        }
        const float64 alongX = static_cast<float64>(step.X) * mLattice.SampleSpacingXMetres;
        const float64 alongZ = static_cast<float64>(step.Z) * mLattice.SampleSpacingZMetres;
        const float64 length = math::Sqrt(alongX * alongX + alongZ * alongZ);
        float64 steepest = 0;
        outIsWet = isWet(start);
        TerrainSampleAddress current = start;
        for (int64 i = 0; i < stride; ++i)
        {
            const TerrainSampleAddress next{ .X = current.X + step.X, .Z = current.Z + step.Z };
            const float64 rise = static_cast<float64>(getElevation(next)) - static_cast<float64>(getElevation(current));
            steepest = math::Max(steepest, math::Abs(rise) / length);
            // A diagonal step also passes between its two side samples, so a stream one sample wide cannot be missed.
            outIsWet = outIsWet == true || isWet(next) == true || isWet({ .X = next.X, .Z = current.Z }) == true ||
                       isWet({ .X = current.X, .Z = next.Z }) == true;
            current = next;
        }
        outGrade = static_cast<float32>(steepest);
        return true;
    }

private:
    [[nodiscard]] float32 getElevation(TerrainSampleAddress sample) const noexcept
    {
        return mElevationMetres[GetRegionIndex(mSupport, sample)];
    }

    [[nodiscard]] bool isWet(TerrainSampleAddress sample) const noexcept
    {
        return mWaterOrNull != nullptr &&
               mWaterOrNull->GetDistancesMetres()[GetRegionIndex(mWaterOrNull->GetRegion(), sample)] == 0;
    }

    const HabitatLattice& mLattice;
    TerrainSampleRegion mSupport;
    const HabitatWater* mWaterOrNull;
    Array<float32> mElevationMetres;
};

/// Planning nodes of a field set's complete domain.
[[nodiscard]] HabitatStatus TryMakeLattice(const HabitatRecipe& recipe,
                                           const EnvironmentFieldSet& fieldSet,
                                           HabitatLattice& outLattice,
                                           HabitatFailure& outFailure) noexcept
{
    if (fieldSet.HasTerrain() == false)
    {
        return FailHabitat(HabitatStatus::MissingRequiredSource,
                           "The fields hold no terrain.",
                           "Bind a terrain before planning habitat.",
                           outFailure);
    }
    const EnvironmentFieldDescriptor& elevation = fieldSet.GetDescriptor(EnvironmentFieldChannel::Elevation);
    HabitatLattice lattice{};
    lattice.Domain = fieldSet.GetDomainRegion();
    lattice.Stride = recipe.SampleStride;
    lattice.SampleSpacingXMetres = static_cast<float64>(elevation.SpacingXMetres);
    lattice.SampleSpacingZMetres = static_cast<float64>(elevation.SpacingZMetres);
    const int64 stride = recipe.SampleStride;
    lattice.First =
    {
        .X = RoundUpToMultiple(lattice.Domain.Minimum.X, stride),
        .Z = RoundUpToMultiple(lattice.Domain.Minimum.Z, stride),
    };
    if (fieldSet.TryGetSampleWorldPosition(lattice.Domain.Minimum, lattice.DomainXMetres, lattice.DomainZMetres) !=
            EnvironmentFieldStatus::Success ||
        lattice.First.X > lattice.Domain.Maximum.X || lattice.First.Z > lattice.Domain.Maximum.Z)
    {
        return FailHabitat(HabitatStatus::InvalidArgument,
                           "The sample stride is larger than the terrain.",
                           "Reduce sample_stride.",
                           outFailure);
    }
    const uint64 columns = static_cast<uint64>((lattice.Domain.Maximum.X - lattice.First.X) / stride) + 1;
    const uint64 rows = static_cast<uint64>((lattice.Domain.Maximum.Z - lattice.First.Z) / stride) + 1;
    if (columns > MAX_HABITAT_NODES || rows > MAX_HABITAT_NODES || columns * rows > MAX_HABITAT_NODES)
    {
        // Nodes fall with the square of the stride, so the rounded-up ratio always fits.
        const float64 ratio =
            static_cast<float64>(columns) * static_cast<float64>(rows) / static_cast<float64>(MAX_HABITAT_NODES);
        BiomeMessageBuffer message{};
        AppendBiomeText(message, "The terrain has ");
        AppendBiomeUnsigned(message, columns);
        AppendBiomeText(message, " by ");
        AppendBiomeUnsigned(message, rows);
        AppendBiomeText(message, " planning nodes; at most ");
        AppendBiomeUnsigned(message, MAX_HABITAT_NODES);
        AppendBiomeText(message, " are supported.");
        BiomeMessageBuffer repair{};
        AppendBiomeText(repair, "Set sample_stride to ");
        AppendBiomeNumber(repair, math::Ceil(static_cast<float64>(stride) * math::Sqrt(ratio)) + 1);
        AppendBiomeText(repair, " or more.");
        return FailHabitat(HabitatStatus::LimitExceeded, message.GetView(), repair.GetView(), outFailure);
    }
    lattice.Columns = static_cast<uint32>(columns);
    lattice.Rows = static_cast<uint32>(rows);
    outLattice = lattice;
    return HabitatStatus::Success;
}

[[nodiscard]] HabitatStatus CheckRegion(const HabitatPlanner& planner,
                                        const EnvironmentFieldSet& fieldSet,
                                        const TerrainSampleRegion& region,
                                        HabitatLattice& outLattice,
                                        HabitatFailure& outFailure) noexcept
{
    if (planner.GetRecipe().Id.IsEmpty() == true)
    {
        return FailHabitat(HabitatStatus::InvalidArgument,
                           "The planner holds no recipe.",
                           "Create it from a valid recipe first.",
                           outFailure);
    }
    const HabitatStatus status = TryMakeLattice(planner.GetRecipe(), fieldSet, outLattice, outFailure);
    if (status == HabitatStatus::Success && IsInside(outLattice.Domain, region) == false)
    {
        return FailHabitat(HabitatStatus::InvalidArgument,
                           "The region is inverted or lies outside the terrain.",
                           "Survey a region inside the terrain's domain.",
                           outFailure);
    }
    return status;
}
} // namespace

uint32 QuantizeHabitatSuitability(float64 suitability) noexcept
{
    return static_cast<uint32>(
        math::Floor(math::Clamp(suitability, 0.0, 1.0) * static_cast<float64>(HABITAT_SCORE_UNITS) + 0.5));
}

bool TryCollectHabitatLayers(const HabitatRecipe& recipe, uint8 boundSources, Array<HabitatLayer>& outLayers) noexcept
{
    const auto addFactors = // ludus-style: inferred-type: closure
        [boundSources](const HabitatSuitability& suitability, bool isSiteFactor, Array<HabitatFactor>& inoutFactors) {
            bool isAdded = true;
            for (const HabitatCurve& curve : suitability.Curves)
            {
                const bool isUnbound =
                    (curve.Source == HabitatFactorSource::WaterDistance && (boundSources & HABITAT_WATER_BIT) == 0) ||
                    (curve.Source == HabitatFactorSource::CoverFraction && (boundSources & HABITAT_COVER_BIT) == 0);
                isAdded = isAdded == true && inoutFactors.TryAdd(
                {
                    .Source = curve.Source,
                    .Channel = curve.Curve.Channel,
                    .IsSiteFactor = isSiteFactor,
                    .IsBound = isUnbound == false,
                }) == true;
            }
            if (suitability.Biomes.IsEmpty() == false)
            {
                isAdded = isAdded == true && inoutFactors.TryAdd(
                {
                    .Source = HabitatFactorSource::Biome,
                    .Channel = EnvironmentFieldChannel::Elevation,
                    .IsSiteFactor = isSiteFactor,
                    .IsBound = true,
                }) == true;
            }
            return isAdded;
        };
    outLayers.Clear();
    for (usize index = 0; index < recipe.Species.GetSize(); ++index)
    {
        const HabitatSpecies& species = recipe.Species[index];
        HabitatLayer habitat{};
        habitat.Species = index;
        habitat.ProfileOrNull = &species;
        habitat.MinimumUnits = math::Max(QuantizeHabitatSuitability(species.MinimumSuitability), uint32{1});
        if (addFactors(species.Suitability, false, habitat.Factors) == false || outLayers.TryAdd(habitat) == false)
        {
            return false;
        }
        for (const HabitatSiteRule& rule : species.Sites)
        {
            HabitatLayer site = habitat;
            site.RuleOrNull = &rule;
            site.MinimumUnits = math::Max(habitat.MinimumUnits, QuantizeHabitatSuitability(rule.MinimumSuitability));
            if (addFactors(rule.Suitability, true, site.Factors) == false ||
                outLayers.TryAdd(foundation::Move(site)) == false)
            {
                return false;
            }
        }
    }
    return true;
}

HabitatStatus
FailHabitat(HabitatStatus status,
            // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): message and next step are named texts.
            std::string_view message,
            std::string_view nextStep,
            HabitatFailure& outFailure) noexcept
{
    BiomeMessageBuffer text{};
    AppendBiomeText(text, message);
    SetBiomeMessage(outFailure.Message, text);
    BiomeMessageBuffer repair{};
    AppendBiomeText(repair, nextStep);
    SetBiomeMessage(outFailure.Repair, repair);
    return status;
}

HabitatStatus FailHabitatAllocation(HabitatFailure& outFailure) noexcept
{
    return FailHabitat(HabitatStatus::AllocationFailed,
                       "Storage for the habitat plan could not be allocated.",
                       "Increase sample_stride or free memory.",
                       outFailure);
}

std::string_view GetHabitatFactorName(const HabitatFactor& factor) noexcept
{
    if (factor.Source == HabitatFactorSource::Biome)
    {
        return "biome";
    }
    HabitatCurve curve{};
    curve.Source = factor.Source;
    curve.Curve.Channel = factor.Channel;
    return GetHabitatCurveName(curve);
}

TerrainSampleAddress HabitatLattice::GetNodeSample(usize node) const noexcept
{
    LUDUS_ASSERT(node < GetNodeCount());
    const int64 stride = Stride;
    return
    {
        .X = First.X + static_cast<int64>(node % Columns) * stride,
        .Z = First.Z + static_cast<int64>(node / Columns) * stride,
    };
}

HabitatPoint HabitatLattice::GetSamplePosition(TerrainSampleAddress sample) const noexcept
{
    return
    {
        .XMetres = DomainXMetres + static_cast<float64>(sample.X - Domain.Minimum.X) * SampleSpacingXMetres,
        .ZMetres = DomainZMetres + static_cast<float64>(sample.Z - Domain.Minimum.Z) * SampleSpacingZMetres,
    };
}

usize HabitatLattice::FindNearestNode(float64 xMetres, float64 zMetres) const noexcept
{
    if (GetNodeCount() == 0)
    {
        return HABITAT_NO_INDEX;
    }
    const float64 sampleX = (xMetres - DomainXMetres) / SampleSpacingXMetres;
    const float64 sampleZ = (zMetres - DomainZMetres) / SampleSpacingZMetres;
    const float64 lastX = static_cast<float64>(Domain.Maximum.X - Domain.Minimum.X);
    const float64 lastZ = static_cast<float64>(Domain.Maximum.Z - Domain.Minimum.Z);
    // The negated comparison also rejects a non-finite position.
    if ((sampleX >= 0 && sampleX <= lastX && sampleZ >= 0 && sampleZ <= lastZ) == false)
    {
        return HABITAT_NO_INDEX;
    }
    const float64 stride = static_cast<float64>(Stride);
    const float64 column = math::Floor((sampleX - static_cast<float64>(First.X - Domain.Minimum.X)) / stride + 0.5);
    const float64 row = math::Floor((sampleZ - static_cast<float64>(First.Z - Domain.Minimum.Z)) / stride + 0.5);
    const usize nodeColumn = static_cast<usize>(math::Clamp(column, 0.0, static_cast<float64>(Columns - 1)));
    const usize nodeRow = static_cast<usize>(math::Clamp(row, 0.0, static_cast<float64>(Rows - 1)));
    return nodeRow * Columns + nodeColumn;
}

float64 HabitatLattice::GetNodeHectares() const noexcept
{
    const float64 stride = static_cast<float64>(Stride);
    return SampleSpacingXMetres * stride * SampleSpacingZMetres * stride / SQUARE_METRES_PER_HECTARE;
}

bool HabitatLattice::IsSameAs(const HabitatLattice& other) const noexcept
{
    return AreAddressesEqual(Domain.Minimum, other.Domain.Minimum) == true &&
           AreAddressesEqual(Domain.Maximum, other.Domain.Maximum) == true && Stride == other.Stride &&
           SampleSpacingXMetres == other.SampleSpacingXMetres && SampleSpacingZMetres == other.SampleSpacingZMetres &&
           DomainXMetres == other.DomainXMetres && DomainZMetres == other.DomainZMetres;
}

HabitatStatus HabitatPlanner::TryGetSupportRegion(const EnvironmentFieldSet& fieldSet,
                                                  const TerrainSampleRegion& region,
                                                  TerrainSampleRegion& outSupport,
                                                  HabitatFailure& outFailure) const noexcept
{
    outFailure = {};
    HabitatLattice lattice{};
    const HabitatStatus status = CheckRegion(*this, fieldSet, region, lattice, outFailure);
    if (status != HabitatStatus::Success)
    {
        return status;
    }
    const int64 stride = lattice.Stride;
    // Compare distances to the domain, so an address near the signed limits cannot overflow.
    TerrainSampleRegion support = region;
    support.Minimum.X -= math::Min(stride, region.Minimum.X - lattice.Domain.Minimum.X);
    support.Minimum.Z -= math::Min(stride, region.Minimum.Z - lattice.Domain.Minimum.Z);
    support.Maximum.X += math::Min(stride, lattice.Domain.Maximum.X - region.Maximum.X);
    support.Maximum.Z += math::Min(stride, lattice.Domain.Maximum.Z - region.Maximum.Z);
    outSupport = support;
    return HabitatStatus::Success;
}

HabitatStatus HabitatPlanner::TrySurvey(const EnvironmentFieldSet& fieldSet,
                                        const HabitatSources& sources,
                                        const TerrainSampleRegion& region,
                                        HabitatSurvey& outSurvey,
                                        HabitatFailure& outFailure) const noexcept
{
    TerrainSampleRegion support{};
    HabitatStatus status = TryGetSupportRegion(fieldSet, region, support, outFailure);
    if (status != HabitatStatus::Success)
    {
        return status;
    }
    if (IsInside(fieldSet.GetGridRegion(), support) == false)
    {
        return FailHabitat(HabitatStatus::InsufficientSupport,
                           "The fields do not reach the neighbouring planning nodes.",
                           "Build the tile's fields over TryGetSupportRegion of the region.",
                           outFailure);
    }
    HabitatSurvey survey;
    status = TryMakeLattice(mRecipe, fieldSet, survey.mLattice, outFailure);
    NodeScorer scorer(*this, fieldSet, sources);
    if (status == HabitatStatus::Success)
    {
        status = scorer.Prepare(support, outFailure);
    }
    EdgeProbe probe(survey.mLattice, support, sources.WaterOrNull);
    if (status == HabitatStatus::Success)
    {
        status = probe.Prepare(fieldSet, outFailure);
    }
    if (status != HabitatStatus::Success)
    {
        return status;
    }
    const HabitatLattice& lattice = survey.mLattice;
    const int64 stride = lattice.Stride;
    survey.mRegion = region;
    survey.mPlannerDigest = mDigest;
    survey.mBoundSources = scorer.GetBoundSources();
    const TerrainSampleAddress first
    {
        .X = RoundUpToMultiple(region.Minimum.X, stride),
        .Z = RoundUpToMultiple(region.Minimum.Z, stride),
    };
    if (first.X <= region.Maximum.X && first.Z <= region.Maximum.Z)
    {
        survey.mFirstColumn = static_cast<usize>((first.X - lattice.First.X) / stride);
        survey.mFirstRow = static_cast<usize>((first.Z - lattice.First.Z) / stride);
        survey.mColumns = static_cast<usize>((region.Maximum.X - first.X) / stride) + 1;
        survey.mRows = static_cast<usize>((region.Maximum.Z - first.Z) / stride) + 1;
    }
    const usize nodeCount = survey.GetNodeCount();
    const Array<HabitatLayer>& layers = scorer.GetLayers();
    if (survey.mScores.TryResize(nodeCount * layers.GetSize()) == false ||
        survey.mEdgeGrades.TryResize(nodeCount * HABITAT_FORWARD_EDGE_COUNT) == false ||
        survey.mWetEdges.TryResize(nodeCount) == false)
    {
        return FailHabitatAllocation(outFailure);
    }
    for (usize node = 0; node < nodeCount; ++node)
    {
        const TerrainSampleAddress sample
        {
            .X = first.X + static_cast<int64>(node % survey.mColumns) * stride,
            .Z = first.Z + static_cast<int64>(node / survey.mColumns) * stride,
        };
        NodeInputs inputs{};
        status = scorer.ReadInputs(sample, inputs, outFailure);
        if (status != HabitatStatus::Success)
        {
            return status;
        }
        HabitatScore speciesScore{};
        for (usize layer = 0; layer < layers.GetSize(); ++layer)
        {
            const HabitatScore score = scorer.Score(layer, speciesScore, inputs, nullptr);
            speciesScore = layers[layer].RuleOrNull == nullptr ? score : speciesScore;
            survey.mScores[layer * nodeCount + node] = score;
        }
        for (usize edge = 0; edge < HABITAT_FORWARD_EDGE_COUNT; ++edge)
        {
            float32 grade = 0;
            bool isWet = false;
            const bool isOnTerrain = probe.Measure(sample, HABITAT_FORWARD_STEPS[edge], grade, isWet);
            survey.mEdgeGrades[node * HABITAT_FORWARD_EDGE_COUNT + edge] = isOnTerrain == true ? grade : -1.0F;
            survey.mWetEdges[node] = static_cast<uint8>(survey.mWetEdges[node] | (isWet == true ? 1U << edge : 0U));
        }
    }
    outSurvey = foundation::Move(survey);
    return HabitatStatus::Success;
}

HabitatStatus HabitatPlanner::TryInspect(const EnvironmentFieldSet& fieldSet,
                                         const HabitatSources& sources,
                                         usize species,
                                         HabitatPoint positionMetres,
                                         HabitatInspection& outInspection,
                                         HabitatFailure& outFailure) const noexcept
{
    outFailure = {};
    if (species >= mRecipe.Species.GetSize())
    {
        return FailHabitat(HabitatStatus::InvalidArgument,
                           "The species index names no species.",
                           "Choose a species of the recipe.",
                           outFailure);
    }
    HabitatLattice lattice{};
    HabitatStatus status = TryMakeLattice(mRecipe, fieldSet, lattice, outFailure);
    if (status != HabitatStatus::Success)
    {
        return status;
    }
    const usize node = lattice.FindNearestNode(positionMetres.XMetres, positionMetres.ZMetres);
    if (node == HABITAT_NO_INDEX || IsInside(fieldSet.GetGridRegion(), lattice.GetNodeSample(node)) == false)
    {
        return FailHabitat(HabitatStatus::OutsideDomain,
                           "The position lies outside the terrain.",
                           "Choose a position on the terrain.",
                           outFailure);
    }
    HabitatInspection inspection{};
    inspection.Sample = lattice.GetNodeSample(node);
    inspection.PositionMetres = lattice.GetSamplePosition(inspection.Sample);
    NodeScorer scorer(*this, fieldSet, sources);
    NodeInputs inputs{};
    status = scorer.Prepare({ .Minimum = inspection.Sample, .Maximum = inspection.Sample }, outFailure);
    if (status == HabitatStatus::Success)
    {
        status = scorer.ReadInputs(inspection.Sample, inputs, outFailure);
    }
    if (status != HabitatStatus::Success)
    {
        return status;
    }
    const Array<HabitatLayer>& layers = scorer.GetLayers();
    for (usize layer = 0; layer < layers.GetSize(); ++layer)
    {
        if (layers[layer].Species != species)
        {
            continue;
        }
        const HabitatSiteRule* const ruleOrNull = layers[layer].RuleOrNull;
        HabitatInspectedScore score{};
        score.Id = ruleOrNull == nullptr ? layers[layer].ProfileOrNull->Id : ruleOrNull->Id;
        score.MinimumUnits = layers[layer].MinimumUnits;
        if (ruleOrNull == nullptr)
        {
            score.Score = scorer.Score(layer, {}, inputs, &score.Factors);
            inspection.Habitat = foundation::Move(score);
            continue;
        }
        score.Factors = inspection.Habitat.Factors;
        score.Score = scorer.Score(layer, inspection.Habitat.Score, inputs, &score.Factors);
        if (inspection.Sites.TryAdd(foundation::Move(score)) == false)
        {
            return FailHabitatAllocation(outFailure);
        }
    }
    for (const HabitatNoSpawnRegion& region : mRecipe.NoSpawn)
    {
        if (inspection.NoSpawn.IsEmpty() == true &&
            IsHabitatSpeciesListed(region.Species, mRecipe.Species[species].Id.GetView()) == true &&
            IsInsideNoSpawn(region, inspection.PositionMetres.XMetres, inspection.PositionMetres.ZMetres) == true)
        {
            inspection.NoSpawn = region.Id;
        }
    }
    outInspection = foundation::Move(inspection);
    return HabitatStatus::Success;
}

BiomeStatus HabitatPlanAccess::Compile(const HabitatRecipe& recipe,
                                       HabitatPlanner& outPlanner,
                                       BiomeDiagnostics& outDiagnostics) noexcept
{
    const BiomeStatus validation = ValidateHabitatRecipe(recipe, outDiagnostics);
    if (validation != BiomeStatus::Success)
    {
        return validation;
    }
    if (outDiagnostics.Items.IsEmpty() == false)
    {
        return BiomeStatus::InvalidSource;
    }
    HabitatPlanner planner;
    planner.mRecipe = recipe;
    SortHabitatRecipe(planner.mRecipe);
    Array<HabitatLayer> layers;
    if (TryCollectHabitatLayers(planner.mRecipe, 0, layers) == false)
    {
        return BiomeStatus::AllocationFailed;
    }
    for (const HabitatLayer& layer : layers)
    {
        for (const HabitatFactor& factor : layer.Factors)
        {
            if (factor.Source == HabitatFactorSource::Field)
            {
                planner.mIsChannelUsed[static_cast<usize>(factor.Channel)] = true;
            }
            planner.mIsClassificationUsed =
                planner.mIsClassificationUsed == true || factor.Source == HabitatFactorSource::Biome;
        }
    }
    // The canonical source spells everything that can affect a plan once the revision and names are neutral.
    HabitatRecipe neutral = planner.mRecipe;
    neutral.Revision = 1;
    for (HabitatSpecies& species : neutral.Species)
    {
        species.DisplayName = {};
    }
    Array<uint8> source;
    const BiomeStatus status = TryWriteHabitatRecipeSource(neutral, source);
    if (status != BiomeStatus::Success)
    {
        return status;
    }
    GenerationByteWriter writer;
    writer.WriteUInt32(HABITAT_PLAN_VERSION);
    writer.WriteDigest(ComputeGenerationDigest(source.AsView()));
    if (writer.HasFailed() == true)
    {
        return BiomeStatus::AllocationFailed;
    }
    planner.mDigest = writer.ComputeDigest();
    outPlanner = foundation::Move(planner);
    return BiomeStatus::Success;
}

BiomeStatus TryCreateHabitatPlanner(const HabitatRecipe& recipe,
                                    HabitatPlanner& outPlanner,
                                    BiomeDiagnostics& outDiagnostics) noexcept
{
    return HabitatPlanAccess::Compile(recipe, outPlanner, outDiagnostics);
}
} // namespace ludus::content::procedural
