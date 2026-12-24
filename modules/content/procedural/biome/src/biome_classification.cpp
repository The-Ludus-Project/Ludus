// EG2 biome classification. Each sample is scored on its own ("proposal"); boundaries are then feathered from the
// exact nearest proposal of every neighbouring region within the transition reach. Both steps read only global
// lattice addresses and static fields, so the result of a sample does not depend on the tile that computes it.
#include <ludus/content/procedural/biome/biome_classification.h>

#include "internal/biome_recipe_order.h"
#include "internal/biome_text.h"

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <bit>

namespace ludus::content::procedural
{
namespace
{
namespace math = foundation::math;
using foundation::Array;
using foundation::BorrowedView;
using foundation::FixedArray;
using foundation::StaticArray;
using terrain::TerrainSampleAddress;
using terrain::TerrainSampleRegion;

/// How strongly a region is authored. A sample blends toward regions of its own or a higher level only, so a
/// feather never dilutes a constraint.
enum class RegionLevel : uint8
{
    Free,        ///< Classified from the fields alone.
    Constrained, ///< An exclusion removed a scoring biome.
    Locked,      ///< A lock decides the sample.
};
constexpr usize REGION_LEVEL_COUNT = static_cast<usize>(RegionLevel::Locked) + 1;

/// Marks a sample without a region, or a column without a sample of a region.
constexpr uint32 NONE = 0xFFFFFFFFU;

/// Share of a biome before quantization.
struct BiomeShare final
{
    uint16 Biome = 0;
    float64 Value = 0;
};
using BiomeShares = FixedArray<BiomeShare, MAX_BIOME_LIBRARY_DEFINITIONS>;

/// Values of every used channel at one lattice sample.
struct SampleInputs final
{
    StaticArray<float64, ENVIRONMENT_FIELD_CHANNEL_COUNT> Values{};
    StaticArray<bool, ENVIRONMENT_FIELD_CHANNEL_COUNT> IsNeutralFallback{};
    bool IsAspectFlat = false;
    float64 WorldXMetres = 0;
    float64 WorldZMetres = 0;
};

struct GridSize final
{
    usize Columns = 0;
    usize Rows = 0;
};

[[nodiscard]] bool IsRegionValid(const TerrainSampleRegion& region) noexcept
{
    return region.Minimum.X <= region.Maximum.X && region.Minimum.Z <= region.Maximum.Z;
}

[[nodiscard]] bool IsInside(const TerrainSampleRegion& region, TerrainSampleAddress sample) noexcept
{
    return sample.X >= region.Minimum.X && sample.X <= region.Maximum.X && sample.Z >= region.Minimum.Z &&
           sample.Z <= region.Maximum.Z;
}

[[nodiscard]] bool IsInside(const TerrainSampleRegion& outer, const TerrainSampleRegion& inner) noexcept
{
    return IsInside(outer, inner.Minimum) == true && IsInside(outer, inner.Maximum) == true;
}

[[nodiscard]] bool AreRegionsEqual(const TerrainSampleRegion& left, const TerrainSampleRegion& right) noexcept
{
    return left.Minimum.X == right.Minimum.X && left.Minimum.Z == right.Minimum.Z &&
           left.Maximum.X == right.Maximum.X && left.Maximum.Z == right.Maximum.Z;
}

/// The part of a region grown by a halo that lies inside bounds, which contains the region.
[[nodiscard]] TerrainSampleRegion
GrowRegion(const TerrainSampleRegion& region, TerrainSampleAddress halo, const TerrainSampleRegion& bounds) noexcept
{
    // Compare distances to the bounds, so an address near the signed limits cannot overflow.
    TerrainSampleRegion grown = region;
    grown.Minimum.X -= math::Min(halo.X, region.Minimum.X - bounds.Minimum.X);
    grown.Minimum.Z -= math::Min(halo.Z, region.Minimum.Z - bounds.Minimum.Z);
    grown.Maximum.X += math::Min(halo.X, bounds.Maximum.X - region.Maximum.X);
    grown.Maximum.Z += math::Min(halo.Z, bounds.Maximum.Z - region.Maximum.Z);
    return grown;
}

[[nodiscard]] GridSize GetGridSize(const TerrainSampleRegion& region) noexcept
{
    return
    {
        .Columns = static_cast<usize>(region.Maximum.X - region.Minimum.X) + 1,
        .Rows = static_cast<usize>(region.Maximum.Z - region.Minimum.Z) + 1,
    };
}

/// Row-major index of a sample inside a region.
[[nodiscard]] usize GetSampleIndex(const TerrainSampleRegion& region, TerrainSampleAddress sample) noexcept
{
    return static_cast<usize>(sample.Z - region.Minimum.Z) * GetGridSize(region).Columns +
           static_cast<usize>(sample.X - region.Minimum.X);
}

void IncludeSample(TerrainSampleAddress sample, bool isFirst, TerrainSampleRegion& inoutRegion) noexcept
{
    if (isFirst == true)
    {
        inoutRegion = { .Minimum = sample, .Maximum = sample };
        return;
    }
    inoutRegion.Minimum.X = math::Min(inoutRegion.Minimum.X, sample.X);
    inoutRegion.Minimum.Z = math::Min(inoutRegion.Minimum.Z, sample.Z);
    inoutRegion.Maximum.X = math::Max(inoutRegion.Maximum.X, sample.X);
    inoutRegion.Maximum.Z = math::Max(inoutRegion.Maximum.Z, sample.Z);
}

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

/// Fills a failure and returns its status.
[[nodiscard]] BiomeClassificationStatus
Fail(BiomeClassificationStatus status,
     // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the message and next step are distinct named texts.
     std::string_view message,
     std::string_view nextStep,
     BiomeClassificationFailure& outFailure) noexcept
{
    BiomeMessageBuffer text{};
    AppendBiomeText(text, message);
    SetBiomeMessage(outFailure.Message, text);
    BiomeMessageBuffer repair{};
    AppendBiomeText(repair, nextStep);
    SetBiomeMessage(outFailure.Repair, repair);
    return status;
}

[[nodiscard]] BiomeClassificationStatus FailAllocation(BiomeClassificationFailure& outFailure) noexcept
{
    return Fail(BiomeClassificationStatus::AllocationFailed,
                "Storage for the classification could not be allocated.",
                "Classify smaller tiles or free memory.",
                outFailure);
}

/// Definition width toward a neighbour, and whether the definition lists that neighbour.
[[nodiscard]] float64
GetAuthoredWidth(const BiomeDefinition& definition, std::string_view neighbour, bool& outIsListed) noexcept
{
    for (const BiomeTransition& transition : definition.Transitions)
    {
        if (transition.Neighbour.GetView() == neighbour)
        {
            outIsListed = true;
            return transition.WidthMetres;
        }
    }
    outIsListed = false;
    return definition.TransitionWidthMetres;
}

/// Blend width of a pair: the larger listed width, or the larger default when neither lists the other.
[[nodiscard]] float64 GetPairWidth(const BiomeDefinition& left, const BiomeDefinition& right) noexcept
{
    bool isLeftListed = false;
    bool isRightListed = false;
    const float64 leftWidth = GetAuthoredWidth(left, right.Id.GetView(), isLeftListed);
    const float64 rightWidth = GetAuthoredWidth(right, left.Id.GetView(), isRightListed);
    if (isLeftListed == isRightListed)
    {
        return math::Max(leftWidth, rightWidth);
    }
    return isLeftListed == true ? leftWidth : rightWidth;
}

/// Normalize positive shares, ordered by biome, into units that sum exactly to BIOME_WEIGHT_UNITS.
///
/// Each share takes the floor of its exact units; the remaining units go to the largest fractions, and to the lower ID
/// among equal fractions. Shares beyond the stored capacity are dropped first, smallest and then highest ID.
void SetWeights(BiomeShares& inoutShares, BiomeSampleWeights& inoutSample) noexcept
{
    inoutSample.Weights = {};
    inoutSample.WeightCount = 0;
    if (inoutShares.GetSize() > MAX_BIOME_SAMPLE_WEIGHTS)
    {
        foundation::Sort(inoutShares.GetData(),
                         inoutShares.GetSize(),
                         [](const BiomeShare& left, const BiomeShare& right) {
                             return left.Value != right.Value ? left.Value > right.Value : left.Biome < right.Biome;
                         });
        while (inoutShares.GetSize() > MAX_BIOME_SAMPLE_WEIGHTS)
        {
            inoutShares.RemoveLast();
        }
        foundation::Sort(inoutShares.GetData(),
                         inoutShares.GetSize(),
                         [](const BiomeShare& left, const BiomeShare& right) { return left.Biome < right.Biome; });
        inoutSample.IsTruncated = true;
    }
    float64 total = 0;
    for (const BiomeShare& share : inoutShares)
    {
        total += share.Value;
    }
    StaticArray<uint32, MAX_BIOME_SAMPLE_WEIGHTS> units{};
    StaticArray<float64, MAX_BIOME_SAMPLE_WEIGHTS> remainders{};
    uint32 assigned = 0;
    for (usize i = 0; i < inoutShares.GetSize(); ++i)
    {
        const float64 exact = inoutShares[i].Value / total * static_cast<float64>(BIOME_WEIGHT_UNITS);
        const float64 whole = math::Floor(exact);
        units[i] = static_cast<uint32>(whole);
        remainders[i] = exact - whole;
        assigned += units[i];
    }
    while (assigned < BIOME_WEIGHT_UNITS)
    {
        usize largest = 0;
        for (usize i = 1; i < inoutShares.GetSize(); ++i)
        {
            largest = remainders[i] > remainders[largest] ? i : largest;
        }
        ++units[largest];
        // Negative after its turn, so every share receives at most one unit before any receives a second.
        remainders[largest] -= 1.0;
        ++assigned;
    }
    for (usize i = 0; i < inoutShares.GetSize(); ++i)
    {
        if (units[i] > 0)
        {
            inoutSample.Weights[inoutSample.WeightCount] =
            {
                .Biome = inoutShares[i].Biome,
                .Units = static_cast<uint16>(units[i]),
            };
            ++inoutSample.WeightCount;
        }
    }
}

[[nodiscard]] RegionLevel GetLevel(const BiomeSampleWeights& sample) noexcept
{
    if (sample.IsLocked == true)
    {
        return RegionLevel::Locked;
    }
    return sample.IsConstrained == true ? RegionLevel::Constrained : RegionLevel::Free;
}

/// Falls from one at distance zero to zero at the radius, with zero slope at both ends.
[[nodiscard]] float64 EvaluateFeather(float64 distanceMetres, float64 radiusMetres) noexcept
{
    return 1.0 - math::SmoothStep01(distanceMetres / radiusMetres);
}
} // namespace

struct BiomeClassificationAccess final
{
    /// Proposals of a window and the lattice they lie on.
    struct ProposalWindow final
    {
        TerrainSampleRegion Region{};
        Array<BiomeSampleWeights> Samples;
        float64 SpacingXMetres = 0;
        float64 SpacingZMetres = 0;
    };

    /// Regions present in a window, and the region of each sample.
    struct RegionMap final
    {
        struct Entry final
        {
            uint16 Biome = 0;
            RegionLevel Level = RegionLevel::Free;
        };
        Array<Entry> Entries;     ///< Ordered by biome, then level.
        Array<uint32> SampleSlot; ///< Entry index of each window sample, or NONE.
    };

    [[nodiscard]] static BiomeClassificationStatus FailChannel(const BiomeClassifier& classifier,
                                                               const EnvironmentFieldSet& fieldSet,
                                                               EnvironmentFieldChannel channel,
                                                               EnvironmentFieldStatus fieldStatus,
                                                               BiomeClassificationFailure& outFailure) noexcept
    {
        outFailure.HasChannel = true;
        outFailure.Channel = channel;
        for (const BiomeDefinition& biome : classifier.mBiomes)
        {
            for (const BiomeSuitabilityCurve& curve : biome.Suitability)
            {
                if (curve.Channel == channel && outFailure.Biome.IsEmpty() == true)
                {
                    outFailure.Biome = biome.Id;
                }
            }
        }
        const std::string_view name = GetEnvironmentFieldChannelName(channel);
        BiomeMessageBuffer message{};
        BiomeMessageBuffer repair{};
        if (fieldStatus == EnvironmentFieldStatus::MissingRequiredSource)
        {
            AppendBiomeText(message, "Biome '");
            AppendBiomeText(message, outFailure.Biome.GetView());
            AppendBiomeText(message, "' reads ");
            AppendBiomeText(message, name);
            AppendBiomeText(message, ", which has no bound source.");
            AppendBiomeText(repair, "Bind ");
            AppendBiomeText(repair, fieldSet.GetDescriptor(channel).SourceName.GetView());
            AppendBiomeText(repair, ", or declare a neutral value for the channel.");
            return Fail(BiomeClassificationStatus::MissingRequiredSource,
                        message.GetView(),
                        repair.GetView(),
                        outFailure);
        }
        AppendBiomeText(message, "The source of ");
        AppendBiomeText(message, name);
        AppendBiomeText(message, " does not cover every terrain sample.");
        AppendBiomeText(repair, "Extend the domain of ");
        AppendBiomeText(repair, fieldSet.GetDescriptor(channel).SourceName.GetView());
        AppendBiomeText(repair, " over the terrain and the transition reach around it.");
        return Fail(BiomeClassificationStatus::OutsideDomain, message.GetView(), repair.GetView(), outFailure);
    }

    [[nodiscard]] static BiomeClassificationStatus CheckSources(const BiomeClassifier& classifier,
                                                                const EnvironmentFieldSet& fieldSet,
                                                                BiomeClassificationFailure& outFailure) noexcept
    {
        if (classifier.mBiomes.IsEmpty() == true)
        {
            return Fail(BiomeClassificationStatus::InvalidArgument,
                        "The classifier holds no biome.",
                        "Create it from a valid library and recipe first.",
                        outFailure);
        }
        if (fieldSet.HasTerrain() == false)
        {
            return FailChannel(classifier,
                               fieldSet,
                               EnvironmentFieldChannel::Elevation,
                               EnvironmentFieldStatus::MissingRequiredSource,
                               outFailure);
        }
        for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
        {
            const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(index);
            const EnvironmentFieldDescriptor& descriptor = fieldSet.GetDescriptor(channel);
            if (classifier.mIsChannelUsed[index] == true && descriptor.IsBound == false &&
                descriptor.MissingPolicy.Kind == EnvironmentFieldMissingPolicyKind::Required)
            {
                return FailChannel(classifier,
                                   fieldSet,
                                   channel,
                                   EnvironmentFieldStatus::MissingRequiredSource,
                                   outFailure);
            }
        }
        return BiomeClassificationStatus::Success;
    }

    /// Transition reach in whole samples on each axis.
    [[nodiscard]] static BiomeClassificationStatus GetHalo(const BiomeClassifier& classifier,
                                                           const EnvironmentFieldSet& fieldSet,
                                                           TerrainSampleAddress& outHalo,
                                                           BiomeClassificationFailure& outFailure) noexcept
    {
        const EnvironmentFieldDescriptor& elevation = fieldSet.GetDescriptor(EnvironmentFieldChannel::Elevation);
        const float64 haloX = math::Ceil(classifier.mReachMetres / static_cast<float64>(elevation.SpacingXMetres));
        const float64 haloZ = math::Ceil(classifier.mReachMetres / static_cast<float64>(elevation.SpacingZMetres));
        const float64 limit = static_cast<float64>(MAX_BIOME_TRANSITION_SAMPLES);
        if (haloX > limit || haloZ > limit)
        {
            BiomeMessageBuffer message{};
            AppendBiomeText(message, "A transition reaches ");
            AppendBiomeNumber(message, classifier.mReachMetres);
            AppendBiomeText(message, " m, or ");
            AppendBiomeNumber(message, math::Max(haloX, haloZ));
            AppendBiomeText(message, " samples; at most ");
            AppendBiomeUnsigned(message, MAX_BIOME_TRANSITION_SAMPLES);
            AppendBiomeText(message, " are supported.");
            BiomeMessageBuffer repair{};
            AppendBiomeText(repair, "Reduce the widest transition so it reaches at most ");
            AppendBiomeNumber(repair,
                              limit *
                                  static_cast<float64>(math::Min(elevation.SpacingXMetres, elevation.SpacingZMetres)));
            AppendBiomeText(repair, " m, or classify at a coarser sample spacing.");
            return Fail(BiomeClassificationStatus::LimitExceeded, message.GetView(), repair.GetView(), outFailure);
        }
        outHalo = { .X = static_cast<int64>(haloX), .Z = static_cast<int64>(haloZ) };
        return BiomeClassificationStatus::Success;
    }

    [[nodiscard]] static EnvironmentFieldStatus ReadInputs(const BiomeClassifier& classifier,
                                                           const EnvironmentFieldSet& fieldSet,
                                                           TerrainSampleAddress sample,
                                                           SampleInputs& outInputs,
                                                           EnvironmentFieldChannel& outFailedChannel) noexcept
    {
        outFailedChannel = EnvironmentFieldChannel::Elevation;
        EnvironmentFieldStatus status =
            fieldSet.TryGetSampleWorldPosition(sample, outInputs.WorldXMetres, outInputs.WorldZMetres);
        for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT && status == EnvironmentFieldStatus::Success;
             ++index)
        {
            if (classifier.mIsChannelUsed[index] == false)
            {
                continue;
            }
            const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(index);
            outFailedChannel = channel;
            if (channel == EnvironmentFieldChannel::Aspect)
            {
                EnvironmentAspectSample aspect{};
                status = fieldSet.TryReadGridSampleAspect(sample, aspect);
                outInputs.Values[index] = static_cast<float64>(aspect.Radians);
                outInputs.IsNeutralFallback[index] = aspect.IsNeutralFallback;
                outInputs.IsAspectFlat = aspect.IsDefined == false;
                continue;
            }
            EnvironmentScalarSample scalar{};
            status = IsEnvironmentClimateChannel(channel) == true
                         ? fieldSet.TrySampleScalar(channel, outInputs.WorldXMetres, outInputs.WorldZMetres, scalar)
                         : fieldSet.TryReadGridSampleScalar(channel, sample, scalar);
            outInputs.Values[index] = static_cast<float64>(scalar.Value);
            outInputs.IsNeutralFallback[index] = scalar.IsNeutralFallback;
        }
        return status;
    }

    [[nodiscard]] static float64 EvaluateCurve(const BiomeClassifier& classifier,
                                               const BiomeSuitabilityCurve& curve,
                                               const SampleInputs& inputs) noexcept
    {
        if (curve.Channel == EnvironmentFieldChannel::Aspect && inputs.IsAspectFlat == true)
        {
            return classifier.mFlatAspectSuitability;
        }
        return EvaluateBiomeSuitability(curve, inputs.Values[static_cast<usize>(curve.Channel)]);
    }

    /// Unconstrained score of one biome.
    [[nodiscard]] static float64
    EvaluateScore(const BiomeClassifier& classifier, usize biome, const SampleInputs& inputs) noexcept
    {
        const BiomeDefinition& definition = classifier.mBiomes[biome];
        float64 score = definition.Weight;
        for (const BiomeSuitabilityCurve& curve : definition.Suitability)
        {
            if (score <= 0)
            {
                return 0;
            }
            score *= EvaluateCurve(classifier, curve, inputs);
        }
        return score;
    }

    /// First constraint in application order of a kind that contains the sample, or null. A null biome matches any.
    [[nodiscard]] static const BiomeClassifier::CompiledConstraint* FindConstraint(const BiomeClassifier& classifier,
                                                                                   BiomeConstraintKind kind,
                                                                                   uint16 biome,
                                                                                   const SampleInputs& inputs) noexcept
    {
        for (const BiomeClassifier::CompiledConstraint& constraint : classifier.mConstraints)
        {
            const BiomeRegionConstraint& source = constraint.Source;
            if (source.Kind == kind && (biome == BIOME_NO_REGION || constraint.Biome == biome) &&
                inputs.WorldXMetres >= source.MinimumXMetres && inputs.WorldXMetres <= source.MaximumXMetres &&
                inputs.WorldZMetres >= source.MinimumZMetres && inputs.WorldZMetres <= source.MaximumZMetres)
            {
                return &constraint;
            }
        }
        return nullptr;
    }

    [[nodiscard]] static bool
    IsExcluded(const BiomeClassifier& classifier, uint16 biome, const SampleInputs& inputs) noexcept
    {
        return FindConstraint(classifier, BiomeConstraintKind::Exclude, biome, inputs) != nullptr;
    }

    static void SetSingleBiome(uint16 biome, BiomeSampleWeights& inoutSample) noexcept
    {
        inoutSample.Region = biome;
        inoutSample.Weights = {};
        inoutSample.Weights[0] = { .Biome = biome, .Units = static_cast<uint16>(BIOME_WEIGHT_UNITS) };
        inoutSample.WeightCount = 1;
    }

    /// Classify one sample without feathering.
    [[nodiscard]] static BiomeSampleWeights Propose(const BiomeClassifier& classifier,
                                                    const SampleInputs& inputs) noexcept
    {
        BiomeSampleWeights sample{};
        const BiomeClassifier::CompiledConstraint* const lockOrNull =
            FindConstraint(classifier, BiomeConstraintKind::Lock, BIOME_NO_REGION, inputs);
        if (lockOrNull != nullptr)
        {
            sample.IsLocked = true;
            SetSingleBiome(lockOrNull->Biome, sample);
            return sample;
        }
        BiomeShares shares;
        float64 total = 0;
        for (usize index = 0; index < classifier.mBiomes.GetSize(); ++index)
        {
            const uint16 biome = static_cast<uint16>(index);
            const float64 score = EvaluateScore(classifier, index, inputs);
            if (score <= 0)
            {
                continue;
            }
            if (IsExcluded(classifier, biome, inputs) == true)
            {
                sample.IsConstrained = true;
                continue;
            }
            const bool isAdded = shares.TryAdd({ .Biome = biome, .Value = score });
            static_cast<void>(isAdded);
            total += score;
        }
        if (shares.IsEmpty() == true)
        {
            if (classifier.mFallback == BIOME_NO_REGION)
            {
                return sample;
            }
            if (IsExcluded(classifier, classifier.mFallback, inputs) == true)
            {
                sample.IsConstrained = true;
                return sample;
            }
            sample.IsFallback = true;
            SetSingleBiome(classifier.mFallback, sample);
            return sample;
        }
        // Compare shares at the stored precision, so scores that differ only by rounding tie instead of picking an
        // arbitrary side. Shares are in ID order; the first of equal shares wins.
        float64 best = -1;
        for (BiomeShare& share : shares)
        {
            const float64 rounded = math::Floor(share.Value / total * static_cast<float64>(BIOME_WEIGHT_UNITS) + 0.5);
            if (rounded > best)
            {
                best = rounded;
                sample.Region = share.Biome;
                sample.IsTie = false;
            }
            else if (rounded == best)
            {
                sample.IsTie = true;
            }
        }
        SetWeights(shares, sample);
        return sample;
    }

    [[nodiscard]] static BiomeClassificationStatus ProposeWindow(const BiomeClassifier& classifier,
                                                                 const EnvironmentFieldSet& fieldSet,
                                                                 const TerrainSampleRegion& region,
                                                                 ProposalWindow& outWindow,
                                                                 BiomeClassificationFailure& outFailure) noexcept
    {
        const EnvironmentFieldDescriptor& elevation = fieldSet.GetDescriptor(EnvironmentFieldChannel::Elevation);
        const GridSize size = GetGridSize(region);
        outWindow.Region = region;
        outWindow.SpacingXMetres = static_cast<float64>(elevation.SpacingXMetres);
        outWindow.SpacingZMetres = static_cast<float64>(elevation.SpacingZMetres);
        if (outWindow.Samples.TryResize(size.Columns * size.Rows) == false)
        {
            return FailAllocation(outFailure);
        }
        usize index = 0;
        for (int64 z = region.Minimum.Z; z <= region.Maximum.Z; ++z)
        {
            for (int64 x = region.Minimum.X; x <= region.Maximum.X; ++x)
            {
                SampleInputs inputs{};
                EnvironmentFieldChannel channel = EnvironmentFieldChannel::Elevation;
                const EnvironmentFieldStatus status =
                    ReadInputs(classifier, fieldSet, { .X = x, .Z = z }, inputs, channel);
                if (status != EnvironmentFieldStatus::Success)
                {
                    return FailChannel(classifier, fieldSet, channel, status, outFailure);
                }
                outWindow.Samples[index] = Propose(classifier, inputs);
                ++index;
            }
        }
        return BiomeClassificationStatus::Success;
    }

    [[nodiscard]] static bool
    TryMapRegions(const BiomeClassifier& classifier, const ProposalWindow& window, RegionMap& outMap) noexcept
    {
        Array<uint32> slots;
        if (slots.TryResize(classifier.mBiomes.GetSize() * REGION_LEVEL_COUNT, NONE) == false ||
            outMap.SampleSlot.TryResize(window.Samples.GetSize(), NONE) == false)
        {
            return false;
        }
        for (usize i = 0; i < window.Samples.GetSize(); ++i)
        {
            const BiomeSampleWeights& sample = window.Samples[i];
            if (sample.IsUncovered() == false)
            {
                outMap.SampleSlot[i] =
                    static_cast<uint32>(sample.Region * REGION_LEVEL_COUNT) + static_cast<uint32>(GetLevel(sample));
                slots[outMap.SampleSlot[i]] = 0;
            }
        }
        for (usize key = 0; key < slots.GetSize(); ++key)
        {
            if (slots[key] == NONE)
            {
                continue;
            }
            slots[key] = static_cast<uint32>(outMap.Entries.GetSize());
            if (outMap.Entries.TryAdd(
            {
                .Biome = static_cast<uint16>(key / REGION_LEVEL_COUNT),
                .Level = static_cast<RegionLevel>(key % REGION_LEVEL_COUNT),
            }) == false)
            {
                return false;
            }
        }
        for (uint32& slot : outMap.SampleSlot)
        {
            slot = slot == NONE ? NONE : slots[slot];
        }
        return true;
    }

    /// For one window row, find each region's nearest row in every column, preferring north at equal distance.
    static void FindNearestRows(
        const ProposalWindow& window,
        const RegionMap& map,
        // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the row is a position and haloRows a distance.
        usize row,
        usize haloRows,
        Array<uint32>& inoutNearestRow,
        Array<bool>& inoutIsPresent) noexcept
    {
        const GridSize size = GetGridSize(window.Region);
        for (uint32& nearest : inoutNearestRow)
        {
            nearest = NONE;
        }
        for (bool& isPresent : inoutIsPresent)
        {
            isPresent = false;
        }
        const auto visitRow = [&](usize candidateRow) noexcept { // ludus-style: inferred-type: closure
            for (usize column = 0; column < size.Columns; ++column)
            {
                const uint32 slot = map.SampleSlot[candidateRow * size.Columns + column];
                if (slot == NONE)
                {
                    continue;
                }
                uint32& nearest = inoutNearestRow[static_cast<usize>(slot) * size.Columns + column];
                if (nearest == NONE)
                {
                    nearest = static_cast<uint32>(candidateRow);
                    inoutIsPresent[slot] = true;
                }
            }
        };
        visitRow(row);
        for (usize offset = 1; offset <= haloRows; ++offset)
        {
            if (offset <= row)
            {
                visitRow(row - offset);
            }
            if (row + offset < size.Rows)
            {
                visitRow(row + offset);
            }
        }
    }

    /// Radius at which a sample of one region feels another; zero when it does not.
    [[nodiscard]] static float64 GetInfluenceRadius(const BiomeClassifier& classifier,
                                                    const RegionMap::Entry& own,
                                                    const RegionMap::Entry& other) noexcept
    {
        if (other.Level < own.Level)
        {
            return 0;
        }
        const float64 width =
            classifier.mPairWidthsMetres[static_cast<usize>(own.Biome) * classifier.mBiomes.GetSize() + other.Biome];
        // Peers share the width across their boundary. An authored region keeps its boundary, so the blend toward it
        // lies entirely outside and takes the whole width.
        return other.Level == own.Level ? width * 0.5 : width;
    }

    static void AccumulateShares(const BiomeSampleWeights& source,
                                 float64 mass,
                                 StaticArray<float64, MAX_BIOME_LIBRARY_DEFINITIONS>& inoutTotals) noexcept
    {
        for (usize i = 0; i < source.WeightCount; ++i)
        {
            inoutTotals[source.Weights[i].Biome] += mass * static_cast<float64>(source.Weights[i].Units);
        }
    }

    /// Feather the proposals of a window into the final weights of the region it surrounds.
    [[nodiscard]] static BiomeClassificationStatus Feather(const BiomeClassifier& classifier,
                                                           const EnvironmentFieldSet& fieldSet,
                                                           const ProposalWindow& window,
                                                           TerrainSampleAddress halo,
                                                           const TerrainSampleRegion& region,
                                                           Array<BiomeSampleWeights>& outSamples,
                                                           BiomeClassificationFailure& outFailure) noexcept
    {
        const GridSize windowSize = GetGridSize(window.Region);
        const GridSize regionSize = GetGridSize(region);
        RegionMap map;
        Array<uint32> nearestRow;
        Array<bool> isPresent;
        if (TryMapRegions(classifier, window, map) == false ||
            outSamples.TryResize(regionSize.Columns * regionSize.Rows) == false ||
            nearestRow.TryResize(map.Entries.GetSize() * windowSize.Columns) == false ||
            isPresent.TryResize(map.Entries.GetSize()) == false)
        {
            return FailAllocation(outFailure);
        }
        const usize offsetX = static_cast<usize>(region.Minimum.X - window.Region.Minimum.X);
        const usize offsetZ = static_cast<usize>(region.Minimum.Z - window.Region.Minimum.Z);
        for (usize regionRow = 0; regionRow < regionSize.Rows; ++regionRow)
        {
            const usize row = regionRow + offsetZ;
            FindNearestRows(window, map, row, static_cast<usize>(halo.Z), nearestRow, isPresent);
            for (usize regionColumn = 0; regionColumn < regionSize.Columns; ++regionColumn)
            {
                const usize column = regionColumn + offsetX;
                const usize index = row * windowSize.Columns + column;
                BiomeSampleWeights& result = outSamples[regionRow * regionSize.Columns + regionColumn];
                result = window.Samples[index];
                if (result.IsUncovered() == true || result.IsLocked == true)
                {
                    continue;
                }
                const uint32 ownSlot = map.SampleSlot[index];
                StaticArray<float64, MAX_BIOME_LIBRARY_DEFINITIONS> totals{};
                bool isFeathered = false;
                for (usize slot = 0; slot < map.Entries.GetSize(); ++slot)
                {
                    if (slot == ownSlot || isPresent[slot] == false)
                    {
                        continue;
                    }
                    const float64 radius = GetInfluenceRadius(classifier, map.Entries[ownSlot], map.Entries[slot]);
                    usize nearest = 0;
                    float64 distance = 0;
                    if (radius <= 0 ||
                        TryFindNearest(window,
                                       {nearestRow.GetData() + slot * windowSize.Columns, windowSize.Columns},
                                       { .Columns = column, .Rows = row },
                                       radius,
                                       nearest,
                                       distance) == false)
                    {
                        continue;
                    }
                    if (isFeathered == false)
                    {
                        AccumulateShares(result, 1.0, totals);
                        isFeathered = true;
                    }
                    const float64 feather = EvaluateFeather(distance, radius);
                    // Toward an authored region the share itself follows the feather: mass t / (1 - t) against one.
                    const float64 mass =
                        map.Entries[slot].Level == map.Entries[ownSlot].Level ? feather : feather / (1.0 - feather);
                    AccumulateShares(window.Samples[nearest], mass, totals);
                    result.IsTruncated = result.IsTruncated == true || window.Samples[nearest].IsTruncated == true;
                }
                if (isFeathered == true)
                {
                    SetFeathered(classifier,
                                 fieldSet,
                                 {
                                     .X = region.Minimum.X + static_cast<int64>(regionColumn),
                                     .Z = region.Minimum.Z + static_cast<int64>(regionRow),
                                 },
                                 totals,
                                 result);
                }
            }
        }
        return BiomeClassificationStatus::Success;
    }

    /// Nearest sample of a region to a window sample, strictly within a radius. Equal distances resolve to the
    /// northern and then the western sample, which does not depend on the window.
    [[nodiscard]] static bool TryFindNearest(
        const ProposalWindow& window,
        BorrowedView<const uint32> nearestRowByColumn,
        GridSize position,
        float64 radiusMetres,
        // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the radius is an input and the last two are outputs.
        usize& outIndex,
        float64& outDistanceMetres) noexcept
    {
        const usize reach = static_cast<usize>(math::Ceil(radiusMetres / window.SpacingXMetres));
        const usize first = position.Columns > reach ? position.Columns - reach : 0;
        const usize last = math::Min(position.Columns + reach, nearestRowByColumn.GetSize() - 1);
        float64 bestSquared = radiusMetres * radiusMetres;
        uint32 bestRow = NONE;
        usize bestColumn = 0;
        for (usize column = first; column <= last; ++column)
        {
            const uint32 row = nearestRowByColumn[column];
            if (row == NONE)
            {
                continue;
            }
            const float64 deltaX =
                (static_cast<float64>(column) - static_cast<float64>(position.Columns)) * window.SpacingXMetres;
            const float64 deltaZ =
                (static_cast<float64>(row) - static_cast<float64>(position.Rows)) * window.SpacingZMetres;
            const float64 squared = deltaX * deltaX + deltaZ * deltaZ;
            if (squared < bestSquared || (squared == bestSquared && bestRow != NONE && row < bestRow))
            {
                bestSquared = squared;
                bestRow = row;
                bestColumn = column;
            }
        }
        if (bestRow == NONE)
        {
            return false;
        }
        outIndex = static_cast<usize>(bestRow) * nearestRowByColumn.GetSize() + bestColumn;
        outDistanceMetres = math::Sqrt(bestSquared);
        return true;
    }

    /// Quantize accumulated shares, keeping excluded biomes out of the sample.
    static void SetFeathered(const BiomeClassifier& classifier,
                             const EnvironmentFieldSet& fieldSet,
                             TerrainSampleAddress sample,
                             const StaticArray<float64, MAX_BIOME_LIBRARY_DEFINITIONS>& totals,
                             BiomeSampleWeights& inoutResult) noexcept
    {
        SampleInputs position{};
        // The proposal of this sample already read its position successfully.
        const EnvironmentFieldStatus status =
            fieldSet.TryGetSampleWorldPosition(sample, position.WorldXMetres, position.WorldZMetres);
        static_cast<void>(status);
        BiomeShares shares;
        for (usize index = 0; index < classifier.mBiomes.GetSize(); ++index)
        {
            const uint16 biome = static_cast<uint16>(index);
            if (totals[index] > 0 && IsExcluded(classifier, biome, position) == false)
            {
                const bool isAdded = shares.TryAdd({ .Biome = biome, .Value = totals[index] });
                static_cast<void>(isAdded);
            }
        }
        SetWeights(shares, inoutResult);
    }

    [[nodiscard]] static BiomeClassificationStatus ClassifySamples(const BiomeClassifier& classifier,
                                                                   const EnvironmentFieldSet& fieldSet,
                                                                   const TerrainSampleRegion& region,
                                                                   Array<BiomeSampleWeights>& outSamples,
                                                                   BiomeClassificationFailure& outFailure) noexcept
    {
        TerrainSampleRegion support{};
        BiomeClassificationStatus status = classifier.TryGetSupportRegion(fieldSet, region, support, outFailure);
        if (status != BiomeClassificationStatus::Success)
        {
            return status;
        }
        if (IsInside(fieldSet.GetGridRegion(), support) == false)
        {
            return Fail(BiomeClassificationStatus::InsufficientSupport,
                        "The field set does not cover the transition reach around the region.",
                        "Build the tile's fields over the region that TryGetSupportRegion returns.",
                        outFailure);
        }
        TerrainSampleAddress halo{};
        status = GetHalo(classifier, fieldSet, halo, outFailure);
        ProposalWindow window;
        if (status == BiomeClassificationStatus::Success)
        {
            status = ProposeWindow(classifier, fieldSet, support, window, outFailure);
        }
        if (status == BiomeClassificationStatus::Success)
        {
            status = Feather(classifier, fieldSet, window, halo, region, outSamples, outFailure);
        }
        return status;
    }

    /// Derive the totals and digest of a result whose samples are complete.
    [[nodiscard]] static bool TryFinalize(const BiomeClassifier& classifier,
                                          const EnvironmentFieldSet& fieldSet,
                                          const TerrainSampleRegion& region,
                                          BiomeClassification& inoutResult) noexcept
    {
        inoutResult.mRegion = region;
        inoutResult.mSummary = {};
        inoutResult.mClassifierDigest = classifier.mDigest;
        inoutResult.mInputKey = classifier.ComputeInputKey(fieldSet);
        if (inoutResult.mCoverage.TryResize(classifier.mBiomes.GetSize()) == false)
        {
            return false;
        }
        GenerationByteWriter writer;
        writer.WriteUInt32(BIOME_CLASSIFICATION_VERSION);
        WriteAddress(writer, region.Minimum);
        WriteAddress(writer, region.Maximum);
        writer.WriteUInt32(static_cast<uint32>(classifier.mBiomes.GetSize()));
        for (const BiomeDefinition& biome : classifier.mBiomes)
        {
            WriteText(writer, biome.Id.GetView());
            if (inoutResult.mBiomes.TryAdd(biome.Id) == false)
            {
                return false;
            }
        }
        const usize columns = GetGridSize(region).Columns;
        BiomeClassificationSummary& summary = inoutResult.mSummary;
        for (usize i = 0; i < inoutResult.mSamples.GetSize(); ++i)
        {
            const BiomeSampleWeights& sample = inoutResult.mSamples[i];
            if (sample.IsUncovered() == true)
            {
                if (summary.UncoveredSamples == 0)
                {
                    summary.FirstUncovered =
                    {
                        .X = region.Minimum.X + static_cast<int64>(i % columns),
                        .Z = region.Minimum.Z + static_cast<int64>(i / columns),
                    };
                }
                ++summary.UncoveredSamples;
            }
            else
            {
                ++inoutResult.mCoverage[sample.Region].RegionSamples;
            }
            summary.FallbackSamples += sample.IsFallback == true ? 1U : 0U;
            summary.TieSamples += sample.IsTie == true ? 1U : 0U;
            summary.LockedSamples += sample.IsLocked == true ? 1U : 0U;
            summary.ConstrainedSamples += sample.IsConstrained == true ? 1U : 0U;
            summary.TruncatedSamples += sample.IsTruncated == true ? 1U : 0U;
            writer.WriteUInt16(sample.Region);
            for (const bool isSet :
                 {sample.IsTie, sample.IsFallback, sample.IsLocked, sample.IsConstrained, sample.IsTruncated})
            {
                writer.WriteUInt8(isSet == true ? 1 : 0);
            }
            writer.WriteUInt8(sample.WeightCount);
            for (usize entry = 0; entry < sample.WeightCount; ++entry)
            {
                const BiomeWeight& weight = sample.Weights[entry];
                writer.WriteUInt16(weight.Biome);
                writer.WriteUInt16(weight.Units);
                inoutResult.mCoverage[weight.Biome].WeightUnits += weight.Units;
            }
        }
        if (writer.HasFailed() == true)
        {
            return false;
        }
        inoutResult.mDigest = writer.ComputeDigest();
        return true;
    }

    [[nodiscard]] static BiomeClassificationStatus Classify(const BiomeClassifier& classifier,
                                                            const EnvironmentFieldSet& fieldSet,
                                                            const TerrainSampleRegion& region,
                                                            BiomeClassification& outClassification,
                                                            BiomeClassificationFailure& outFailure) noexcept
    {
        BiomeClassification result;
        const BiomeClassificationStatus status =
            ClassifySamples(classifier, fieldSet, region, result.mSamples, outFailure);
        if (status != BiomeClassificationStatus::Success)
        {
            return status;
        }
        if (TryFinalize(classifier, fieldSet, region, result) == false)
        {
            return FailAllocation(outFailure);
        }
        outClassification = foundation::Move(result);
        return BiomeClassificationStatus::Success;
    }

    [[nodiscard]] static BiomeClassificationStatus FindInputChanges(const BiomeClassifier& classifier,
                                                                    const EnvironmentFieldSet& baseFields,
                                                                    const EnvironmentFieldSet& updatedFields,
                                                                    const TerrainSampleRegion& support,
                                                                    BiomeUpdateReport& inoutReport,
                                                                    BiomeClassificationFailure& outFailure) noexcept
    {
        for (int64 z = support.Minimum.Z; z <= support.Maximum.Z; ++z)
        {
            for (int64 x = support.Minimum.X; x <= support.Maximum.X; ++x)
            {
                const TerrainSampleAddress sample{ .X = x, .Z = z };
                SampleInputs before{};
                SampleInputs after{};
                EnvironmentFieldChannel channel = EnvironmentFieldChannel::Elevation;
                EnvironmentFieldStatus status = ReadInputs(classifier, baseFields, sample, before, channel);
                if (status != EnvironmentFieldStatus::Success)
                {
                    return FailChannel(classifier, baseFields, channel, status, outFailure);
                }
                status = ReadInputs(classifier, updatedFields, sample, after, channel);
                if (status != EnvironmentFieldStatus::Success)
                {
                    return FailChannel(classifier, updatedFields, channel, status, outFailure);
                }
                bool hasChange = false;
                for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
                {
                    const bool isFlatChanged = index == static_cast<usize>(EnvironmentFieldChannel::Aspect) &&
                                               before.IsAspectFlat != after.IsAspectFlat;
                    if (before.Values[index] != after.Values[index] || isFlatChanged == true)
                    {
                        inoutReport.ChangedInputs[index] = true;
                        hasChange = true;
                    }
                }
                if (hasChange == true)
                {
                    IncludeSample(sample, inoutReport.HasInputChange == false, inoutReport.InputRegion);
                    inoutReport.HasInputChange = true;
                }
            }
        }
        return BiomeClassificationStatus::Success;
    }

    /// The part of a region within the halo of another; false when they are farther apart.
    [[nodiscard]] static bool TryGetReached(const TerrainSampleRegion& source,
                                            TerrainSampleAddress halo,
                                            const TerrainSampleRegion& region,
                                            TerrainSampleRegion& outReached) noexcept
    {
        // Both lie in one support window, so the sums stay near valid lattice addresses.
        const TerrainSampleRegion reached
        {
            .Minimum =
            {
                .X = math::Max(source.Minimum.X - halo.X, region.Minimum.X),
                .Z = math::Max(source.Minimum.Z - halo.Z, region.Minimum.Z),
            },
            .Maximum =
            {
                .X = math::Min(source.Maximum.X + halo.X, region.Maximum.X),
                .Z = math::Min(source.Maximum.Z + halo.Z, region.Maximum.Z),
            },
        };
        if (IsRegionValid(reached) == false)
        {
            return false;
        }
        outReached = reached;
        return true;
    }

    [[nodiscard]] static BiomeStatus TryCompile(BorrowedView<const BiomeDefinition> definitions,
                                                const BiomeClassificationRecipe& recipe,
                                                BiomeClassifier& outClassifier) noexcept
    {
        BiomeClassifier compiled;
        for (usize i = 0; i < definitions.GetSize(); ++i)
        {
            if (IsBiomeEnabled(recipe, definitions[i].Id.GetView()) == false)
            {
                continue;
            }
            BiomeDefinition resolved{};
            const BiomeStatus status = TryResolveBiomeDefinition(definitions, i, resolved);
            if (status != BiomeStatus::Success)
            {
                return status;
            }
            if (compiled.mBiomes.TryAdd(foundation::Move(resolved)) == false)
            {
                return BiomeStatus::AllocationFailed;
            }
        }
        foundation::Sort(compiled.mBiomes.GetData(),
                         compiled.mBiomes.GetSize(),
                         [](const BiomeDefinition& left, const BiomeDefinition& right) {
                             return IsIdentifierBefore(left.Id, right.Id);
                         });
        const auto findBiome = [&compiled](std::string_view id) noexcept { // ludus-style: inferred-type: closure
            for (usize i = 0; i < compiled.mBiomes.GetSize(); ++i)
            {
                if (compiled.mBiomes[i].Id.GetView() == id)
                {
                    return static_cast<uint16>(i);
                }
            }
            return BIOME_NO_REGION;
        };
        compiled.mFallback = recipe.Fallback.IsEmpty() == true ? BIOME_NO_REGION : findBiome(recipe.Fallback.GetView());
        compiled.mFlatAspectSuitability = recipe.FlatAspectSuitability;
        for (const BiomeRegionConstraint& constraint : recipe.Constraints)
        {
            if (compiled.mConstraints.TryAdd(
            {
                .Source = constraint,
                .Biome = findBiome(constraint.Biome.GetView()),
            }) == false)
            {
                return BiomeStatus::AllocationFailed;
            }
        }
        foundation::Sort(
            compiled.mConstraints.GetData(),
            compiled.mConstraints.GetSize(),
            [](const BiomeClassifier::CompiledConstraint& left, const BiomeClassifier::CompiledConstraint& right) {
                return left.Source.Priority != right.Source.Priority
                           ? left.Source.Priority > right.Source.Priority
                           : IsIdentifierBefore(left.Source.Id, right.Source.Id);
            });
        const usize count = compiled.mBiomes.GetSize();
        if (compiled.mPairWidthsMetres.TryResize(count * count) == false)
        {
            return BiomeStatus::AllocationFailed;
        }
        float64 widest = 0;
        for (usize i = 0; i < count; ++i)
        {
            for (usize j = 0; j < count; ++j)
            {
                const float64 width = GetPairWidth(compiled.mBiomes[i], compiled.mBiomes[j]);
                compiled.mPairWidthsMetres[i * count + j] = width;
                // A region meets itself only across an authored boundary.
                widest = i == j && compiled.mConstraints.IsEmpty() == true ? widest : math::Max(widest, width);
            }
            for (const BiomeSuitabilityCurve& curve : compiled.mBiomes[i].Suitability)
            {
                compiled.mIsChannelUsed[static_cast<usize>(curve.Channel)] = true;
            }
        }
        compiled.mReachMetres = compiled.mConstraints.IsEmpty() == true ? widest * 0.5 : widest;
        if (TryComputeDigest(compiled) == false)
        {
            return BiomeStatus::AllocationFailed;
        }
        outClassifier = foundation::Move(compiled);
        return BiomeStatus::Success;
    }

    [[nodiscard]] static bool TryComputeDigest(BiomeClassifier& inoutClassifier) noexcept
    {
        GenerationByteWriter writer;
        writer.WriteUInt32(BIOME_CLASSIFICATION_VERSION);
        writer.WriteUInt32(static_cast<uint32>(inoutClassifier.mBiomes.GetSize()));
        for (const BiomeDefinition& biome : inoutClassifier.mBiomes)
        {
            WriteText(writer, biome.Id.GetView());
            WriteNumber(writer, biome.Weight);
            writer.WriteUInt32(static_cast<uint32>(biome.Suitability.GetSize()));
            for (const BiomeSuitabilityCurve& curve : biome.Suitability)
            {
                WriteText(writer, GetEnvironmentFieldChannelName(curve.Channel));
                WriteText(writer, GetBiomeCurveUnitsName(curve.Units));
                writer.WriteUInt32(static_cast<uint32>(curve.Points.GetSize()));
                for (const BiomeCurvePoint& point : curve.Points)
                {
                    WriteNumber(writer, point.Value);
                    WriteNumber(writer, point.Suitability);
                }
            }
        }
        for (const float64 width : inoutClassifier.mPairWidthsMetres)
        {
            WriteNumber(writer, width);
        }
        writer.WriteUInt16(inoutClassifier.mFallback);
        WriteNumber(writer, inoutClassifier.mFlatAspectSuitability);
        writer.WriteUInt32(static_cast<uint32>(inoutClassifier.mConstraints.GetSize()));
        for (const BiomeClassifier::CompiledConstraint& constraint : inoutClassifier.mConstraints)
        {
            WriteText(writer, constraint.Source.Id.GetView());
            WriteText(writer, GetBiomeConstraintKindName(constraint.Source.Kind));
            writer.WriteUInt16(constraint.Biome);
            writer.WriteInt32(constraint.Source.Priority);
            WriteNumber(writer, constraint.Source.MinimumXMetres);
            WriteNumber(writer, constraint.Source.MinimumZMetres);
            WriteNumber(writer, constraint.Source.MaximumXMetres);
            WriteNumber(writer, constraint.Source.MaximumZMetres);
        }
        if (writer.HasFailed() == true)
        {
            return false;
        }
        inoutClassifier.mDigest = writer.ComputeDigest();
        return true;
    }

    [[nodiscard]] static BiomeClassificationStatus Inspect(const BiomeClassifier& classifier,
                                                           const EnvironmentFieldSet& fieldSet,
                                                           TerrainSampleAddress sample,
                                                           BiomeInspection& inoutInspection,
                                                           BiomeClassificationFailure& outFailure) noexcept
    {
        Array<BiomeSampleWeights> stored;
        const BiomeClassificationStatus classified =
            ClassifySamples(classifier, fieldSet, { .Minimum = sample, .Maximum = sample }, stored, outFailure);
        if (classified != BiomeClassificationStatus::Success)
        {
            return classified;
        }
        SampleInputs inputs{};
        EnvironmentFieldChannel channel = EnvironmentFieldChannel::Elevation;
        const EnvironmentFieldStatus status = ReadInputs(classifier, fieldSet, sample, inputs, channel);
        if (status != EnvironmentFieldStatus::Success)
        {
            return FailChannel(classifier, fieldSet, channel, status, outFailure);
        }
        const BiomeSampleWeights proposal = Propose(classifier, inputs);
        inoutInspection.Sample = sample;
        inoutInspection.WorldXMetres = inputs.WorldXMetres;
        inoutInspection.WorldZMetres = inputs.WorldZMetres;
        inoutInspection.Result = stored[0];
        const BiomeClassifier::CompiledConstraint* const lockOrNull =
            FindConstraint(classifier, BiomeConstraintKind::Lock, BIOME_NO_REGION, inputs);
        if (lockOrNull != nullptr)
        {
            inoutInspection.LockedBy = lockOrNull->Source.Id;
        }
        for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
        {
            if (classifier.mIsChannelUsed[index] == false)
            {
                continue;
            }
            const EnvironmentFieldChannel used = static_cast<EnvironmentFieldChannel>(index);
            if (inoutInspection.Inputs.TryAdd(
            {
                .Channel = used,
                .Value = inputs.Values[index],
                .IsNeutralFallback = inputs.IsNeutralFallback[index],
                .IsFlatAspect = used == EnvironmentFieldChannel::Aspect && inputs.IsAspectFlat == true,
            }) == false)
            {
                return FailAllocation(outFailure);
            }
        }
        for (usize index = 0; index < classifier.mBiomes.GetSize(); ++index)
        {
            const BiomeDefinition& definition = classifier.mBiomes[index];
            BiomeInspectedCandidate candidate{};
            candidate.Biome = definition.Id;
            candidate.Weight = definition.Weight;
            candidate.Score = EvaluateScore(classifier, index, inputs);
            candidate.ProposedUnits = proposal.GetUnits(index);
            candidate.FinalUnits = stored[0].GetUnits(index);
            for (const BiomeSuitabilityCurve& curve : definition.Suitability)
            {
                const bool isAdded = candidate.Factors.TryAdd(
                    { .Channel = curve.Channel, .Suitability = EvaluateCurve(classifier, curve, inputs) });
                static_cast<void>(isAdded);
            }
            const BiomeClassifier::CompiledConstraint* const exclusionOrNull =
                FindConstraint(classifier, BiomeConstraintKind::Exclude, static_cast<uint16>(index), inputs);
            if (exclusionOrNull != nullptr)
            {
                candidate.ExcludedBy = exclusionOrNull->Source.Id;
            }
            if (inoutInspection.Candidates.TryAdd(candidate) == false)
            {
                return FailAllocation(outFailure);
            }
        }
        return BiomeClassificationStatus::Success;
    }

    [[nodiscard]] static BiomeClassificationStatus Update(const BiomeClassifier& classifier,
                                                          const BiomeClassification& base,
                                                          const EnvironmentFieldSet& baseFields,
                                                          const EnvironmentFieldSet& updatedFields,
                                                          BiomeClassification& outClassification,
                                                          BiomeUpdateReport& outReport,
                                                          BiomeClassificationFailure& outFailure) noexcept
    {
        const TerrainSampleRegion region = base.mRegion;
        TerrainSampleRegion support{};
        TerrainSampleAddress halo{};
        BiomeClassificationStatus status = classifier.TryGetSupportRegion(updatedFields, region, support, outFailure);
        if (status == BiomeClassificationStatus::Success)
        {
            status = GetHalo(classifier, updatedFields, halo, outFailure);
        }
        if (status != BiomeClassificationStatus::Success)
        {
            return status;
        }
        if (IsInside(baseFields.GetGridRegion(), support) == false ||
            IsInside(updatedFields.GetGridRegion(), support) == false)
        {
            return Fail(BiomeClassificationStatus::InsufficientSupport,
                        "The field sets do not cover the transition reach around the region.",
                        "Build both over the region that TryGetSupportRegion returns.",
                        outFailure);
        }
        BiomeUpdateReport report{};
        status = FindInputChanges(classifier, baseFields, updatedFields, support, report, outFailure);
        if (status != BiomeClassificationStatus::Success)
        {
            return status;
        }
        BiomeClassification updated;
        if (updated.mSamples.TryAddRange(base.GetSamples()) == false)
        {
            return FailAllocation(outFailure);
        }
        TerrainSampleRegion reached{};
        if (report.HasInputChange == true && TryGetReached(report.InputRegion, halo, region, reached) == true)
        {
            Array<BiomeSampleWeights> samples;
            status = ClassifySamples(classifier, updatedFields, reached, samples, outFailure);
            if (status != BiomeClassificationStatus::Success)
            {
                return status;
            }
            report.EvaluatedRegion = reached;
            report.EvaluatedSamples = samples.GetSize();
            const GridSize size = GetGridSize(reached);
            for (usize i = 0; i < samples.GetSize(); ++i)
            {
                const TerrainSampleAddress sample
                {
                    .X = reached.Minimum.X + static_cast<int64>(i % size.Columns),
                    .Z = reached.Minimum.Z + static_cast<int64>(i / size.Columns),
                };
                BiomeSampleWeights& stored = updated.mSamples[GetSampleIndex(region, sample)];
                if (stored != samples[i])
                {
                    IncludeSample(sample, report.Change.ChangedSamples == 0, report.Change.ChangedRegion);
                    ++report.Change.ChangedSamples;
                    stored = samples[i];
                }
            }
        }
        if (TryFinalize(classifier, updatedFields, region, updated) == false)
        {
            return FailAllocation(outFailure);
        }
        outClassification = foundation::Move(updated);
        outReport = report;
        return BiomeClassificationStatus::Success;
    }
};

uint32 BiomeSampleWeights::GetUnits(usize biome) const noexcept
{
    for (usize i = 0; i < WeightCount; ++i)
    {
        if (Weights[i].Biome == biome)
        {
            return Weights[i].Units;
        }
    }
    return 0;
}

bool BiomeClassification::TryGetSample(TerrainSampleAddress sample, BiomeSampleWeights& outWeights) const noexcept
{
    if (IsEmpty() == true || IsInside(mRegion, sample) == false)
    {
        return false;
    }
    outWeights = mSamples[GetSampleIndex(mRegion, sample)];
    return true;
}

GenerationDigest BiomeClassifier::ComputeInputKey(const EnvironmentFieldSet& fieldSet) const noexcept
{
    GenerationByteWriter writer;
    writer.WriteUInt32(BIOME_CLASSIFICATION_VERSION);
    writer.WriteDigest(mDigest);
    // Constraints and transitions depend on where the lattice lies in the World even when no curve reads elevation.
    const EnvironmentFieldDescriptor& elevation = fieldSet.GetDescriptor(EnvironmentFieldChannel::Elevation);
    WriteNumber(writer, static_cast<float64>(elevation.SpacingXMetres));
    WriteNumber(writer, static_cast<float64>(elevation.SpacingZMetres));
    WriteAddress(writer, elevation.Extent.OriginSample);
    writer.WriteUInt32(elevation.Extent.Columns);
    writer.WriteUInt32(elevation.Extent.Rows);
    WriteNumber(writer, elevation.Extent.MinimumXMetres);
    WriteNumber(writer, elevation.Extent.MinimumZMetres);
    for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
    {
        if (mIsChannelUsed[index] == false)
        {
            continue;
        }
        const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(index);
        const EnvironmentFieldDescriptor& descriptor = fieldSet.GetDescriptor(channel);
        WriteText(writer, GetEnvironmentFieldChannelName(channel));
        writer.WriteUInt8(descriptor.IsBound == true ? 1 : 0);
        writer.WriteDigest(fieldSet.GetChannelDigest(channel));
        WriteNumber(writer,
                    descriptor.IsBound == true ? 0.0 : static_cast<float64>(descriptor.MissingPolicy.NeutralValue));
    }
    return writer.HasFailed() == true ? ComputeGenerationDigest({}) : writer.ComputeDigest();
}

BiomeClassificationStatus BiomeClassifier::TryGetSupportRegion(const EnvironmentFieldSet& fieldSet,
                                                               const TerrainSampleRegion& region,
                                                               TerrainSampleRegion& outSupport,
                                                               BiomeClassificationFailure& outFailure) const noexcept
{
    outFailure = {};
    BiomeClassificationStatus status = BiomeClassificationAccess::CheckSources(*this, fieldSet, outFailure);
    if (status != BiomeClassificationStatus::Success)
    {
        return status;
    }
    if (IsRegionValid(region) == false || IsInside(fieldSet.GetDomainRegion(), region) == false)
    {
        return Fail(BiomeClassificationStatus::InvalidArgument,
                    "The region is inverted or lies outside the terrain domain.",
                    "Choose samples inside the terrain.",
                    outFailure);
    }
    TerrainSampleAddress halo{};
    status = BiomeClassificationAccess::GetHalo(*this, fieldSet, halo, outFailure);
    if (status == BiomeClassificationStatus::Success)
    {
        outSupport = GrowRegion(region, halo, fieldSet.GetDomainRegion());
    }
    return status;
}

BiomeClassificationStatus BiomeClassifier::TryClassify(const EnvironmentFieldSet& fieldSet,
                                                       const TerrainSampleRegion& region,
                                                       BiomeClassification& outClassification,
                                                       BiomeClassificationFailure& outFailure) const noexcept
{
    outFailure = {};
    return BiomeClassificationAccess::Classify(*this, fieldSet, region, outClassification, outFailure);
}

BiomeClassificationStatus BiomeClassifier::TryInspect(const EnvironmentFieldSet& fieldSet,
                                                      float64 worldXMetres,
                                                      float64 worldZMetres,
                                                      BiomeInspection& outInspection,
                                                      BiomeClassificationFailure& outFailure) const noexcept
{
    outFailure = {};
    BiomeClassificationStatus status = BiomeClassificationAccess::CheckSources(*this, fieldSet, outFailure);
    if (status != BiomeClassificationStatus::Success)
    {
        return status;
    }
    TerrainSampleAddress sample{};
    if (fieldSet.TryFindNearestGridSample(worldXMetres, worldZMetres, sample) != EnvironmentFieldStatus::Success)
    {
        return Fail(BiomeClassificationStatus::InvalidArgument,
                    "The position lies outside the terrain samples of the field set.",
                    "Pick a position on the terrain.",
                    outFailure);
    }
    BiomeInspection inspection;
    status = BiomeClassificationAccess::Inspect(*this, fieldSet, sample, inspection, outFailure);
    if (status == BiomeClassificationStatus::Success)
    {
        outInspection = foundation::Move(inspection);
    }
    return status;
}

BiomeClassificationStatus BiomeClassifier::TryUpdate(const BiomeClassification& base,
                                                     const EnvironmentFieldSet& baseFields,
                                                     const EnvironmentFieldSet& updatedFields,
                                                     BiomeClassification& outClassification,
                                                     BiomeUpdateReport& outReport,
                                                     BiomeClassificationFailure& outFailure) const noexcept
{
    outFailure = {};
    BiomeClassificationStatus status = BiomeClassificationAccess::CheckSources(*this, baseFields, outFailure);
    if (status == BiomeClassificationStatus::Success)
    {
        status = BiomeClassificationAccess::CheckSources(*this, updatedFields, outFailure);
    }
    if (status != BiomeClassificationStatus::Success)
    {
        return status;
    }
    const EnvironmentFieldDescriptor& before = baseFields.GetDescriptor(EnvironmentFieldChannel::Elevation);
    const EnvironmentFieldDescriptor& after = updatedFields.GetDescriptor(EnvironmentFieldChannel::Elevation);
    if (base.IsEmpty() == true || base.GetClassifierDigest() != mDigest ||
        base.GetInputKey() != ComputeInputKey(baseFields) || before.SpacingXMetres != after.SpacingXMetres ||
        before.SpacingZMetres != after.SpacingZMetres || before.Extent.MinimumXMetres != after.Extent.MinimumXMetres ||
        before.Extent.MinimumZMetres != after.Extent.MinimumZMetres ||
        AreRegionsEqual(baseFields.GetGridRegion(), updatedFields.GetGridRegion()) == false ||
        AreRegionsEqual(baseFields.GetDomainRegion(), updatedFields.GetDomainRegion()) == false)
    {
        return Fail(BiomeClassificationStatus::IncompatibleUpdate,
                    "The base result comes from other rules, fields or another lattice.",
                    "Classify the updated fields from scratch.",
                    outFailure);
    }
    return BiomeClassificationAccess::Update(*this,
                                             base,
                                             baseFields,
                                             updatedFields,
                                             outClassification,
                                             outReport,
                                             outFailure);
}

BiomeStatus TryCreateBiomeClassifier(BorrowedView<const BiomeDefinition> definitions,
                                     const BiomeClassificationRecipe& recipe,
                                     BiomeClassifier& outClassifier,
                                     BiomeDiagnostics& outDiagnostics) noexcept
{
    BiomeDiagnostics findings;
    BiomeStatus status = ValidateBiomeLibrary(definitions, findings);
    if (status == BiomeStatus::Success && findings.Items.IsEmpty() == true)
    {
        status = ValidateBiomeClassificationRecipe(definitions, recipe, findings);
    }
    if (status != BiomeStatus::Success)
    {
        return status;
    }
    const bool isValid = findings.Items.IsEmpty();
    outDiagnostics.Items.Swap(findings.Items);
    outDiagnostics.OmittedCount = findings.OmittedCount;
    return isValid == true ? BiomeClassificationAccess::TryCompile(definitions, recipe, outClassifier)
                           : BiomeStatus::InvalidSource;
}

BiomeClassificationStatus TryCompareBiomeClassifications(const BiomeClassification& before,
                                                         const BiomeClassification& after,
                                                         BiomeClassificationChange& outChange) noexcept
{
    if (before.IsEmpty() == true || after.IsEmpty() == true ||
        AreRegionsEqual(before.GetRegion(), after.GetRegion()) == false)
    {
        return BiomeClassificationStatus::InvalidArgument;
    }
    // Both lists are ordered by ID, so remapping an index keeps the order of a sample's weights.
    StaticArray<uint16, MAX_BIOME_LIBRARY_DEFINITIONS> remap{};
    for (usize i = 0; i < before.GetBiomes().GetSize(); ++i)
    {
        remap[i] = BIOME_NO_REGION;
        for (usize j = 0; j < after.GetBiomes().GetSize(); ++j)
        {
            if (before.GetBiomes()[i].GetView() == after.GetBiomes()[j].GetView())
            {
                remap[i] = static_cast<uint16>(j);
            }
        }
    }
    BiomeClassificationChange change{};
    const TerrainSampleRegion& region = before.GetRegion();
    const usize columns = GetGridSize(region).Columns;
    for (usize i = 0; i < before.GetSamples().GetSize(); ++i)
    {
        BiomeSampleWeights left = before.GetSamples()[i];
        const bool wasUncovered = left.IsUncovered();
        bool isRemoved = false;
        if (wasUncovered == false)
        {
            left.Region = remap[left.Region];
            isRemoved = left.Region == BIOME_NO_REGION;
        }
        for (usize entry = 0; entry < left.WeightCount; ++entry)
        {
            left.Weights[entry].Biome = remap[left.Weights[entry].Biome];
            isRemoved = isRemoved == true || left.Weights[entry].Biome == BIOME_NO_REGION;
        }
        if (isRemoved == true || left != after.GetSamples()[i])
        {
            IncludeSample(
                {
                    .X = region.Minimum.X + static_cast<int64>(i % columns),
                    .Z = region.Minimum.Z + static_cast<int64>(i / columns),
                },
                change.ChangedSamples == 0,
                change.ChangedRegion);
            ++change.ChangedSamples;
        }
    }
    outChange = change;
    return BiomeClassificationStatus::Success;
}
} // namespace ludus::content::procedural
