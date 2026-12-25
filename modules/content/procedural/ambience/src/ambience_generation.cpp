#include <ludus/content/procedural/ambience/ambience_generation.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural
{
namespace math = foundation::math;
using ambience::AmbienceZone;
using ambience::AmbienceZoneId;
using ambience::AmbienceZoneOrigin;
using ambience::AmbienceZoneProperty;
using ambience::AmbienceZones;

namespace
{
constexpr uint32 DECIMAL_BASE = 10;

[[nodiscard]] bool IsLatticeValid(const AmbienceTerrainLattice& lattice) noexcept
{
    return lattice.Columns >= ambience::MIN_AMBIENCE_GRID_SAMPLES && lattice.Columns <= MAX_AMBIENCE_LATTICE_SAMPLES &&
           lattice.Rows >= ambience::MIN_AMBIENCE_GRID_SAMPLES && lattice.Rows <= MAX_AMBIENCE_LATTICE_SAMPLES &&
           math::IsFinite(lattice.OriginXWorld) == true && math::IsFinite(lattice.OriginZWorld) == true &&
           math::IsFinite(lattice.SpacingXMetres) == true && math::IsFinite(lattice.SpacingZMetres) == true &&
           lattice.SpacingXMetres > 0 && lattice.SpacingZMetres > 0;
}

/// Samples of one axis that a stored sample stands for.
struct SampleRange final
{
    usize First = 0; ///< First lattice sample.
    usize Last = 0;  ///< Last lattice sample, at least First.
};

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): an index, then the size of each lattice.
[[nodiscard]] SampleRange GetSampleRange(uint32 stored, uint32 storedCount, uint32 latticeCount) noexcept
{
    constexpr float64 HALF = 0.5;
    const float64 stride = static_cast<float64>(latticeCount - 1) / static_cast<float64>(storedCount - 1);
    const float64 centre = static_cast<float64>(stored) * stride;
    const float64 reach = stride * HALF;
    const float64 first = -math::Floor(reach - centre);
    const float64 last = math::Floor(centre + reach);
    return
    {
        .First = static_cast<usize>(math::Max(first, 0.0)),
        .Last = static_cast<usize>(math::Min(last, static_cast<float64>(latticeCount - 1))),
    };
}

/// Coverage of a zone at one lattice sample, in [0, 1].
class CoverageSource
{
public:
    CoverageSource() noexcept = default;
    CoverageSource(const CoverageSource&) = delete;
    CoverageSource& operator=(const CoverageSource&) = delete;
    [[nodiscard]] virtual float64 GetCoverage(usize sample) const noexcept = 0;

protected:
    ~CoverageSource() noexcept = default;
};

class BiomeCoverageSource final : public CoverageSource
{
public:
    BiomeCoverageSource(foundation::BorrowedView<const BiomeSampleWeights> samples, usize biome) noexcept
        : mSamples(samples), mBiome(biome)
    {
    }
    [[nodiscard]] float64 GetCoverage(usize sample) const noexcept override
    {
        return static_cast<float64>(mSamples[sample].GetUnits(mBiome)) / BIOME_WEIGHT_UNITS;
    }

private:
    foundation::BorrowedView<const BiomeSampleWeights> mSamples;
    usize mBiome;
};

class WaterCoverageSource final : public CoverageSource
{
public:
    WaterCoverageSource(foundation::BorrowedView<const float64> distancesMetres, float64 reachMetres) noexcept
        : mDistancesMetres(distancesMetres), mReachMetres(reachMetres)
    {
    }
    [[nodiscard]] float64 GetCoverage(usize sample) const noexcept override
    {
        return math::SmoothStep01(1 - (mDistancesMetres[sample] / mReachMetres));
    }

private:
    foundation::BorrowedView<const float64> mDistancesMetres;
    float64 mReachMetres;
};

/// Place an empty coverage grid over the lattice, with at most MAX_AMBIENCE_GRID_SAMPLES samples per axis.
[[nodiscard]] bool TryPrepareGrid(const AmbienceTerrainLattice& lattice, ambience::AmbienceGrid& outGrid) noexcept
{
    outGrid.Columns = math::Min(lattice.Columns, ambience::MAX_AMBIENCE_GRID_SAMPLES);
    outGrid.Rows = math::Min(lattice.Rows, ambience::MAX_AMBIENCE_GRID_SAMPLES);
    outGrid.OriginXWorld = lattice.OriginXWorld;
    outGrid.OriginZWorld = lattice.OriginZWorld;
    outGrid.SpacingXMetres = lattice.SpacingXMetres * (lattice.Columns - 1) / (outGrid.Columns - 1);
    outGrid.SpacingZMetres = lattice.SpacingZMetres * (lattice.Rows - 1) / (outGrid.Rows - 1);
    outGrid.Coverage.Clear();
    return outGrid.Coverage.TryResize(static_cast<usize>(outGrid.Columns) * outGrid.Rows, 0);
}

/// Average the source over the area of each stored sample. Returns the covered area in square metres.
[[nodiscard]] float64 FillGrid(const AmbienceTerrainLattice& lattice,
                               const CoverageSource& source,
                               ambience::AmbienceGrid& inoutGrid) noexcept
{
    constexpr float64 HALF = 0.5;
    float64 total = 0;
    for (uint32 row = 0; row < inoutGrid.Rows; ++row)
    {
        const SampleRange rows = GetSampleRange(row, inoutGrid.Rows, lattice.Rows);
        for (uint32 column = 0; column < inoutGrid.Columns; ++column)
        {
            const SampleRange columns = GetSampleRange(column, inoutGrid.Columns, lattice.Columns);
            float64 sum = 0;
            for (usize z = rows.First; z <= rows.Last; ++z)
            {
                for (usize x = columns.First; x <= columns.Last; ++x)
                {
                    sum += source.GetCoverage((z * lattice.Columns) + x);
                }
            }
            const usize count = (rows.Last - rows.First + 1) * (columns.Last - columns.First + 1);
            const float64 coverage = math::Clamp(sum / static_cast<float64>(count), 0.0, 1.0);
            const float64 stored = math::Floor((coverage * ambience::AMBIENCE_FULL_COVERAGE) + HALF);
            inoutGrid.Coverage[(static_cast<usize>(row) * inoutGrid.Columns) + column] = static_cast<uint8>(stored);
            total += stored / ambience::AMBIENCE_FULL_COVERAGE;
        }
    }
    return total * inoutGrid.SpacingXMetres * inoutGrid.SpacingZMetres;
}

template <usize CAPACITY>
void AssignText(foundation::StaticString<CAPACITY>& outText, std::string_view text) noexcept
{
    const foundation::StringStatus status = outText.TryAssign(text);
    LUDUS_ASSERT(status == foundation::StringStatus::Ok);
    static_cast<void>(status);
}

/// Name of a biome's zone: the definition's display name, or its ID.
[[nodiscard]] std::string_view GetBiomeName(foundation::BorrowedView<const BiomeDefinition> definitions,
                                            const BiomeIdentifier& biome) noexcept
{
    for (const BiomeDefinition& definition : definitions)
    {
        if (definition.Id.GetView() == biome.GetView() && definition.DisplayName.IsEmpty() == false)
        {
            return definition.DisplayName.GetView();
        }
    }
    return biome.GetView();
}

/// Copy one field when an author changed it.
template <typename ValueType>
void KeepField(const AmbienceZone& previous,
               AmbienceZoneProperty property,
               const ValueType& value,
               ValueType& outValue) noexcept
{
    if (previous.IsOverridden(property) == true)
    {
        outValue = value;
    }
}

/// Copy the fields an author changed onto a zone that was generated again. Shape is handled by the caller.
void KeepOverrides(const AmbienceZone& previous, AmbienceZone& inoutZone) noexcept
{
    inoutZone.Overrides = previous.Overrides;
    KeepField(previous, AmbienceZoneProperty::Name, previous.Name, inoutZone.Name);
    KeepField(previous, AmbienceZoneProperty::Enabled, previous.IsEnabled, inoutZone.IsEnabled);
    KeepField(previous, AmbienceZoneProperty::Silence, previous.IsSilence, inoutZone.IsSilence);
    KeepField(previous, AmbienceZoneProperty::Cue, previous.Cue, inoutZone.Cue);
    KeepField(previous, AmbienceZoneProperty::Gain, previous.Gain, inoutZone.Gain);
    KeepField(previous, AmbienceZoneProperty::Priority, previous.Priority, inoutZone.Priority);
    KeepField(previous, AmbienceZoneProperty::Fade, previous.FadeMilliseconds, inoutZone.FadeMilliseconds);
    KeepField(previous, AmbienceZoneProperty::Transmission, previous.Transmission, inoutZone.Transmission);
    KeepField(previous, AmbienceZoneProperty::Hours, previous.Hours, inoutZone.Hours);
    KeepField(previous, AmbienceZoneProperty::Weather, previous.Weather, inoutZone.Weather);
}

/// Builds the new zones and their report.
class ZoneGeneration final
{
public:
    ZoneGeneration(const AmbienceGenerationInputs& inputs,
                   const AmbienceZones& previous,
                   AmbienceGenerationReport& inoutReport) noexcept
        : mInputs(inputs), mPrevious(previous), mReport(inoutReport)
    {
    }

    [[nodiscard]] AmbienceGenerationStatus Run(AmbienceZones& outZones) noexcept
    {
        AmbienceGenerationStatus status = addBiomes();
        status = status == AmbienceGenerationStatus::Success ? addWater() : status;
        status = status == AmbienceGenerationStatus::Success ? addMissingSources() : status;
        status = status == AmbienceGenerationStatus::Success ? addAuthorZones() : status;
        if (status != AmbienceGenerationStatus::Success)
        {
            return status;
        }
        const ambience::AmbienceGeneration& settings = *mInputs.SettingsOrNull;
        mZones.Generation.IsPresent = true;
        mZones.Generation.Terrain = settings.Terrain;
        mZones.Generation.Recipe = settings.Recipe;
        mZones.Generation.ShouldIncludeWater = settings.ShouldIncludeWater;
        mZones.Generation.WaterReachMetres = settings.WaterReachMetres;
        if (mZones.Generation.Removed.TryAddRange(settings.Removed.AsView()) == false)
        {
            return AmbienceGenerationStatus::AllocationFailed;
        }
        outZones = foundation::Move(mZones);
        return AmbienceGenerationStatus::Success;
    }

private:
    [[nodiscard]] const AmbienceZone* findPreviousOrNull(std::string_view zoneId) const noexcept
    {
        for (const AmbienceZone& zone : mPrevious.Zones)
        {
            if (zone.Id.GetView() == zoneId)
            {
                return &zone;
            }
        }
        return nullptr;
    }

    [[nodiscard]] bool isRemoved(std::string_view zoneId) const noexcept
    {
        for (const AmbienceZoneId& removed : mInputs.SettingsOrNull->Removed)
        {
            if (removed.GetView() == zoneId)
            {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] AmbienceGenerationStatus
    report(const AmbienceZoneId& zoneId, AmbienceGenerationAction action, float64 area) noexcept
    {
        return mReport.Entries.TryAdd({ .Zone = zoneId, .Action = action, .CoveredSquareMetres = area }) == true
                   ? AmbienceGenerationStatus::Success
                   : AmbienceGenerationStatus::AllocationFailed;
    }

    [[nodiscard]] AmbienceGenerationStatus addZone(AmbienceZone& inoutZone) noexcept
    {
        if (mZones.Zones.GetSize() == ambience::MAX_AMBIENCE_ZONES)
        {
            static_cast<void>(mReport.Message.Set("The generated and added zones together exceed 32."));
            static_cast<void>(
                mReport.Repair.Set("Remove zones you do not need, or use a biome recipe with fewer biomes."));
            return AmbienceGenerationStatus::LimitExceeded;
        }
        return mZones.Zones.TryAdd(foundation::Move(inoutZone)) == true ? AmbienceGenerationStatus::Success
                                                                        : AmbienceGenerationStatus::AllocationFailed;
    }

    /// Finish one source: fill its grid, keep author changes, and add or skip the zone.
    [[nodiscard]] AmbienceGenerationStatus addSource(AmbienceZone& inoutZone, const CoverageSource& source) noexcept
    {
        const AmbienceZone* const previousOrNull = findPreviousOrNull(inoutZone.Id.GetView());
        if (previousOrNull == nullptr && isRemoved(inoutZone.Id.GetView()) == true)
        {
            return report(inoutZone.Id, AmbienceGenerationAction::SkippedRemoved, 0);
        }
        inoutZone.Shape = ambience::AmbienceShapeKind::Grid;
        if (TryPrepareGrid(mInputs.Lattice, inoutZone.Grid) == false)
        {
            return AmbienceGenerationStatus::AllocationFailed;
        }
        const float64 area = FillGrid(mInputs.Lattice, source, inoutZone.Grid);
        const bool hasOverrides = previousOrNull != nullptr && previousOrNull->Overrides != 0;
        if (area <= 0 && hasOverrides == false)
        {
            return report(inoutZone.Id, AmbienceGenerationAction::Empty, 0);
        }
        AmbienceGenerationAction action = AmbienceGenerationAction::Created;
        if (previousOrNull != nullptr)
        {
            action = hasOverrides == true ? AmbienceGenerationAction::KeptOverrides : AmbienceGenerationAction::Updated;
            KeepOverrides(*previousOrNull, inoutZone);
            if (previousOrNull->IsOverridden(AmbienceZoneProperty::Shape) == true &&
                tryKeepShape(*previousOrNull, inoutZone) == false)
            {
                return AmbienceGenerationStatus::AllocationFailed;
            }
        }
        const AmbienceGenerationStatus status = report(inoutZone.Id, action, area);
        return status == AmbienceGenerationStatus::Success ? addZone(inoutZone) : status;
    }

    [[nodiscard]] static bool tryKeepShape(const AmbienceZone& previous, AmbienceZone& inoutZone) noexcept
    {
        AmbienceZone copy;
        if (ambience::TryCopyAmbienceZone(previous, copy) != ambience::AmbienceStatus::Success)
        {
            return false;
        }
        inoutZone.Shape = copy.Shape;
        inoutZone.Box = copy.Box;
        inoutZone.Grid = foundation::Move(copy.Grid);
        return true;
    }

    [[nodiscard]] AmbienceGenerationStatus addBiomes() noexcept
    {
        if (mInputs.ClassificationOrNull == nullptr)
        {
            return AmbienceGenerationStatus::Success;
        }
        const BiomeClassification& classification = *mInputs.ClassificationOrNull;
        for (usize i = 0; i < classification.GetBiomes().GetSize(); ++i)
        {
            const BiomeIdentifier& biome = classification.GetBiomes()[i];
            AmbienceZone zone;
            AssignText(zone.Id, AMBIENCE_BIOME_ZONE_PREFIX);
            const foundation::StringStatus appended = zone.Id.TryAppend(biome.GetView());
            LUDUS_ASSERT(appended == foundation::StringStatus::Ok);
            static_cast<void>(appended);
            AssignText(zone.Name, GetBiomeName(mInputs.Definitions, biome));
            zone.Origin = AmbienceZoneOrigin::Biome;
            const AmbienceGenerationStatus status =
                addSource(zone, BiomeCoverageSource(classification.GetSamples(), i));
            if (status != AmbienceGenerationStatus::Success)
            {
                return status;
            }
        }
        return AmbienceGenerationStatus::Success;
    }

    [[nodiscard]] AmbienceGenerationStatus addWater() noexcept
    {
        if (hasWater() == false)
        {
            return AmbienceGenerationStatus::Success;
        }
        foundation::Array<float64> distances;
        if (TryComputeAmbienceDistances(mInputs.Lattice, mInputs.WetSamples, distances) == false)
        {
            return AmbienceGenerationStatus::AllocationFailed;
        }
        AmbienceZone zone;
        AssignText(zone.Id, AMBIENCE_WATER_ZONE_ID);
        AssignText(zone.Name, "Water");
        zone.Origin = AmbienceZoneOrigin::Water;
        zone.Priority = AMBIENCE_WATER_PRIORITY;
        zone.Transmission = AMBIENCE_WATER_TRANSMISSION;
        return addSource(zone, WaterCoverageSource(distances.AsView(), mInputs.SettingsOrNull->WaterReachMetres));
    }

    [[nodiscard]] bool hasWater() const noexcept
    {
        return mInputs.SettingsOrNull->ShouldIncludeWater == true && mInputs.WetSamples.GetSize() > 0;
    }

    /// Whether this generation considered the source of an existing zone.
    [[nodiscard]] bool hasSource(const AmbienceZoneId& zoneId) const noexcept
    {
        for (const AmbienceGenerationEntry& entry : mReport.Entries)
        {
            if (entry.Zone.GetView() == zoneId.GetView())
            {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] AmbienceGenerationStatus addMissingSources() noexcept
    {
        for (const AmbienceZone& previous : mPrevious.Zones)
        {
            if (previous.Origin == AmbienceZoneOrigin::Author || hasSource(previous.Id) == true)
            {
                continue;
            }
            const bool shouldKeep = previous.Overrides != 0;
            AmbienceGenerationStatus status =
                report(previous.Id,
                       shouldKeep == true ? AmbienceGenerationAction::SourceMissing : AmbienceGenerationAction::Dropped,
                       0);
            if (status == AmbienceGenerationStatus::Success && shouldKeep == true)
            {
                AmbienceZone zone;
                const bool isCopied =
                    ambience::TryCopyAmbienceZone(previous, zone) == ambience::AmbienceStatus::Success;
                const bool isPlaced = previous.IsOverridden(AmbienceZoneProperty::Shape) == true ||
                                      TryPrepareGrid(mInputs.Lattice, zone.Grid) == true;
                status =
                    isCopied == true && isPlaced == true ? addZone(zone) : AmbienceGenerationStatus::AllocationFailed;
            }
            if (status != AmbienceGenerationStatus::Success)
            {
                return status;
            }
        }
        return AmbienceGenerationStatus::Success;
    }

    [[nodiscard]] AmbienceGenerationStatus addAuthorZones() noexcept
    {
        for (const AmbienceZone& previous : mPrevious.Zones)
        {
            if (previous.Origin != AmbienceZoneOrigin::Author)
            {
                continue;
            }
            AmbienceZone zone;
            if (ambience::TryCopyAmbienceZone(previous, zone) != ambience::AmbienceStatus::Success)
            {
                return AmbienceGenerationStatus::AllocationFailed;
            }
            const AmbienceGenerationStatus status = addZone(zone);
            if (status != AmbienceGenerationStatus::Success)
            {
                return status;
            }
        }
        return AmbienceGenerationStatus::Success;
    }

    const AmbienceGenerationInputs& mInputs;
    const AmbienceZones& mPrevious;
    AmbienceGenerationReport& mReport;
    AmbienceZones mZones;
};

[[nodiscard]] AmbienceGenerationStatus Fail(AmbienceGenerationReport& outReport,
                                            AmbienceGenerationStatus status,
                                            // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): what, then the fix.
                                            std::string_view message,
                                            std::string_view repair) noexcept
{
    outReport.Entries.Clear();
    static_cast<void>(outReport.Message.Set(message));
    static_cast<void>(outReport.Repair.Set(repair));
    return status;
}

/// Whether an author's zone uses an ID that belongs to generated zones.
[[nodiscard]] bool HasReservedAuthorId(const AmbienceZones& zones) noexcept
{
    for (const AmbienceZone& zone : zones.Zones)
    {
        if (zone.Origin == AmbienceZoneOrigin::Author &&
            (zone.Id.GetView() == AMBIENCE_WATER_ZONE_ID ||
             zone.Id.GetView().substr(0, AMBIENCE_BIOME_ZONE_PREFIX.size()) == AMBIENCE_BIOME_ZONE_PREFIX))
        {
            return true;
        }
    }
    return false;
}
} // namespace

std::string_view GetAmbienceActionName(AmbienceGenerationAction action) noexcept
{
    switch (action)
    {
        case AmbienceGenerationAction::Created:
            return "Created";
        case AmbienceGenerationAction::Updated:
            return "Updated";
        case AmbienceGenerationAction::KeptOverrides:
            return "Updated, kept your changes";
        case AmbienceGenerationAction::Empty:
            return "Not on this terrain";
        case AmbienceGenerationAction::SourceMissing:
            return "Source missing, kept your changes";
        case AmbienceGenerationAction::Dropped:
            return "Source missing, removed";
        case AmbienceGenerationAction::SkippedRemoved:
            return "Skipped, you removed it";
    }
    return {};
}

AmbienceGenerationStatus TryGenerateAmbienceZones(const AmbienceGenerationInputs& inputs,
                                                  const AmbienceZones& previous,
                                                  AmbienceZones& outZones,
                                                  AmbienceGenerationReport& outReport) noexcept
{
    outReport = {};
    ambience::AmbienceDiagnostic diagnostic{};
    if (ambience::ValidateAmbienceZones(previous, diagnostic) != ambience::AmbienceStatus::Success)
    {
        return Fail(outReport,
                    AmbienceGenerationStatus::InvalidArgument,
                    diagnostic.Message.View(),
                    diagnostic.Repair.View());
    }
    if (HasReservedAuthorId(previous) == true)
    {
        return Fail(outReport,
                    AmbienceGenerationStatus::InvalidArgument,
                    "A zone added by hand has the ID of a generated zone.",
                    "Remove that zone and add it again.");
    }
    const usize samples = static_cast<usize>(inputs.Lattice.Columns) * inputs.Lattice.Rows;
    const bool isClassified =
        inputs.ClassificationOrNull == nullptr || inputs.ClassificationOrNull->GetSamples().GetSize() == samples;
    const bool isReachValid = inputs.SettingsOrNull != nullptr && inputs.SettingsOrNull->WaterReachMetres > 0 &&
                              inputs.SettingsOrNull->WaterReachMetres <= ambience::MAX_AMBIENCE_WATER_REACH_METRES;
    if (IsLatticeValid(inputs.Lattice) == false || isClassified == false || isReachValid == false ||
        (inputs.WetSamples.GetSize() != 0 && inputs.WetSamples.GetSize() != samples))
    {
        return Fail(outReport,
                    AmbienceGenerationStatus::InvalidArgument,
                    "The terrain, biomes and water do not describe the same ground, or the water distance is invalid.",
                    "Choose the terrain again and set a water distance above 0 and up to 1000 metres.");
    }
    if (inputs.ClassificationOrNull == nullptr &&
        (inputs.WetSamples.GetSize() == 0 || inputs.SettingsOrNull->ShouldIncludeWater == false))
    {
        return Fail(outReport,
                    AmbienceGenerationStatus::NoSource,
                    "There is nothing to generate zones from.",
                    "Choose a biome recipe, or include water on a terrain that has rivers or lakes.");
    }
    AmbienceZones zones;
    const AmbienceGenerationStatus status = ZoneGeneration(inputs, previous, outReport).Run(zones);
    if (status == AmbienceGenerationStatus::AllocationFailed)
    {
        return Fail(outReport,
                    status,
                    "Memory for the ambience zones could not be allocated.",
                    "Close other documents and try again.");
    }
    if (status == AmbienceGenerationStatus::Success)
    {
        outZones = foundation::Move(zones);
    }
    return status;
}

AmbienceZone MakeAmbienceShelter(const math::Vector3d& minimumWorld,
                                 const math::Vector3d& maximumWorld,
                                 const AmbienceZones& zones) noexcept
{
    AmbienceZone zone;
    AssignText(zone.Name, "Shelter");
    zone.IsSilence = true;
    zone.Priority = AMBIENCE_SHELTER_PRIORITY;
    zone.Transmission = AMBIENCE_SHELTER_TRANSMISSION;
    zone.Shape = ambience::AmbienceShapeKind::Box;
    zone.Box.MinimumWorld = minimumWorld;
    zone.Box.MaximumWorld = maximumWorld;
    // One more number than there are zones always leaves a free one.
    for (usize number = 1; number <= zones.Zones.GetSize() + 1; ++number)
    {
        AssignText(zone.Id, AMBIENCE_AUTHOR_ZONE_PREFIX);
        foundation::StaticArray<char, 2> digits{};
        usize first = digits.GetSize();
        for (usize rest = number; rest > 0 && first > 0; rest /= DECIMAL_BASE)
        {
            --first;
            digits[first] = static_cast<char>('0' + static_cast<char>(rest % DECIMAL_BASE));
        }
        const foundation::StringStatus status = zone.Id.TryAppend({digits.GetData() + first, digits.GetSize() - first});
        LUDUS_ASSERT(status == foundation::StringStatus::Ok);
        static_cast<void>(status);
        bool isUsed = false;
        for (const AmbienceZone& other : zones.Zones)
        {
            isUsed = isUsed == true || other.Id.GetView() == zone.Id.GetView();
        }
        if (isUsed == false)
        {
            break;
        }
    }
    return zone;
}
} // namespace ludus::content::procedural
