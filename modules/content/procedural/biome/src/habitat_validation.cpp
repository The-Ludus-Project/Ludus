// WB08 habitat recipe validation. Findings name entries by ID, so they do not depend on authoring order.
#include <ludus/content/procedural/biome/habitat_recipe.h>

#include "internal/biome_domain.h"
#include "internal/biome_findings.h"
#include "internal/habitat_regions.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural
{
namespace
{
namespace math = foundation::math;
using foundation::Array;

/// Whether a number lies in [minimum, maximum]; false for a non-finite number.
[[nodiscard]] bool IsWithin(float64 value, float64 minimum, float64 maximum) noexcept
{
    return value >= minimum && value <= maximum;
}

[[nodiscard]] BiomePropertyPath MakeMemberPath(const BiomePropertyPath& parent, std::string_view member) noexcept
{
    BiomePropertyPath path = parent;
    if (path.IsEmpty() == false)
    {
        AppendBiomeText(path, ".");
    }
    AppendBiomeText(path, member);
    return path;
}

/// "parent.set[name]"
[[nodiscard]] BiomePropertyPath
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the set name precedes the entry name, as in the path.
MakeEntryPath(const BiomePropertyPath& parent, std::string_view set, std::string_view name) noexcept
{
    BiomePropertyPath path = MakeMemberPath(parent, set);
    AppendBiomeText(path, "[");
    AppendBiomeText(path, name);
    AppendBiomeText(path, "]");
    return path;
}

/// Index of the entry with an ID, or BIOME_NO_INDEX.
template <typename EntryType>
[[nodiscard]] usize FindEntry(const Array<EntryType>& entries, std::string_view id) noexcept
{
    for (usize i = 0; i < entries.GetSize(); ++i)
    {
        if (entries[i].Id.GetView() == id)
        {
            return i;
        }
    }
    return BIOME_NO_INDEX;
}

class HabitatValidator final
{
public:
    explicit HabitatValidator(const HabitatRecipe& recipe) noexcept : mRecipe(recipe) {}

    [[nodiscard]] BiomeStatus Run(BiomeDiagnostics& outDiagnostics) noexcept
    {
        checkRoot();
        for (usize i = 0; i < mRecipe.Species.GetSize(); ++i)
        {
            checkSpecies(checkEntryId({}, "species", mRecipe.Species, i), mRecipe.Species[i]);
        }
        for (usize i = 0; i < mRecipe.AuthoredSites.GetSize(); ++i)
        {
            checkAuthoredSite(checkEntryId({}, "authored_sites", mRecipe.AuthoredSites, i), mRecipe.AuthoredSites[i]);
        }
        for (usize i = 0; i < mRecipe.NoSpawn.GetSize(); ++i)
        {
            checkNoSpawn(checkEntryId({}, "no_spawn", mRecipe.NoSpawn, i), mRecipe.NoSpawn[i]);
        }
        for (usize i = 0; i < mRecipe.Barriers.GetSize(); ++i)
        {
            checkBarrier(checkEntryId({}, "barriers", mRecipe.Barriers, i), mRecipe.Barriers[i]);
        }
        checkRemovedSites();
        return mFindings.Finish(outDiagnostics);
    }

private:
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): message and next step are distinct named texts.
    void report(BiomeDiagnosticCode code,
                const BiomePropertyPath& path,
                std::string_view message,
                std::string_view nextStep) noexcept
    {
        mFindings.Report(code, path.GetView(), message, nextStep);
    }

    void reportValue(const BiomePropertyPath& path, std::string_view message, std::string_view nextStep) noexcept
    {
        report(BiomeDiagnosticCode::InvalidValue, path, message, nextStep);
    }

    /// Reports a number outside [minimum, maximum], naming the value and the range.
    void checkRange(const BiomePropertyPath& parent,
                    std::string_view member,
                    float64 value,
                    float64 minimum,
                    float64 maximum) noexcept
    {
        if (IsWithin(value, minimum, maximum) == true)
        {
            return;
        }
        BiomeMessageBuffer message{};
        AppendBiomeText(message, "The value ");
        AppendBiomeNumber(message, value);
        AppendBiomeText(message, " lies outside its range.");
        BiomeMessageBuffer nextStep{};
        AppendBiomeText(nextStep, "Use a value from ");
        AppendBiomeNumber(nextStep, minimum);
        AppendBiomeText(nextStep, " to ");
        AppendBiomeNumber(nextStep, maximum);
        AppendBiomeText(nextStep, ".");
        reportValue(MakeMemberPath(parent, member), message.GetView(), nextStep.GetView());
    }

    /// Reports a number outside (0, maximum].
    void
    checkPositive(const BiomePropertyPath& parent, std::string_view member, float64 value, float64 maximum) noexcept
    {
        if (value > 0 && value <= maximum)
        {
            return;
        }
        BiomeMessageBuffer nextStep{};
        AppendBiomeText(nextStep, "Use a value above 0 and at most ");
        AppendBiomeNumber(nextStep, maximum);
        AppendBiomeText(nextStep, ".");
        reportValue(MakeMemberPath(parent, member), "The value must be positive and bounded.", nextStep.GetView());
    }

    /// Checks an entry's ID and returns its path, named by ID when the ID is usable.
    template <typename EntryType>
    [[nodiscard]] BiomePropertyPath checkEntryId(const BiomePropertyPath& parent,
                                                 std::string_view set,
                                                 const Array<EntryType>& entries,
                                                 usize index) noexcept
    {
        const std::string_view id = entries[index].Id.GetView();
        if (IsBiomeIdentifier(id) == false)
        {
            BiomeMessageBuffer digits{};
            AppendBiomeUnsigned(digits, index);
            const BiomePropertyPath path = MakeEntryPath(parent, set, digits.GetView());
            report(BiomeDiagnosticCode::InvalidIdentifier,
                   MakeMemberPath(path, "id"),
                   "The ID is empty or uses characters outside a-z, 0-9, '_', '.' and '-'.",
                   "Give the entry an ID that starts with a lower-case letter.");
            return path;
        }
        const BiomePropertyPath path = MakeEntryPath(parent, set, id);
        if (FindEntry(entries, id) < index)
        {
            report(BiomeDiagnosticCode::DuplicateIdentifier,
                   MakeMemberPath(path, "id"),
                   "Two entries share this ID.",
                   "Rename one of them; IDs identify sites and constraints across derivations.");
        }
        return path;
    }

    void checkRoot() noexcept
    {
        if (IsBiomeIdentifier(mRecipe.Id.GetView()) == false)
        {
            mFindings.Report(BiomeDiagnosticCode::InvalidIdentifier,
                             "id",
                             "The recipe ID is empty or uses characters outside a-z, 0-9, '_', '.' and '-'.",
                             "Give the recipe an ID that starts with a lower-case letter.");
        }
        if (mRecipe.Revision == 0)
        {
            mFindings.Report(BiomeDiagnosticCode::InvalidValue,
                             "revision",
                             "The revision is zero.",
                             "Set the revision to at least one.");
        }
        checkRange({}, "sample_stride", mRecipe.SampleStride, 1, MAX_HABITAT_SAMPLE_STRIDE);
        if (mRecipe.HasDrainageWater == false)
        {
            return;
        }
        BiomePropertyPath water{};
        AppendBiomeText(water, "drainage_water");
        checkRange(water,
                   "minimum_upslope_hectares",
                   mRecipe.DrainageWater.MinimumUpslopeHectares,
                   0,
                   MAX_UPSLOPE_HECTARES);
        checkRange(water,
                   "minimum_depth_metres",
                   mRecipe.DrainageWater.MinimumDepthMetres,
                   0,
                   MAX_HABITAT_DISTANCE_METRES);
        if (mRecipe.DrainageWater.MinimumUpslopeHectares == 0 && mRecipe.DrainageWater.MinimumDepthMetres == 0)
        {
            reportValue(water,
                        "Neither streams nor lakes are enabled.",
                        "Set minimum_upslope_hectares or minimum_depth_metres above 0, or remove drainage_water.");
        }
    }

    void checkCurve(const BiomePropertyPath& parent, const Array<HabitatCurve>& curves, usize index) noexcept
    {
        const HabitatCurve& curve = curves[index];
        const std::string_view name = GetHabitatCurveName(curve);
        const BiomePropertyPath path = MakeEntryPath(parent, "suitability", name);
        for (usize i = 0; i < index; ++i)
        {
            if (GetHabitatCurveName(curves[i]) == name)
            {
                report(BiomeDiagnosticCode::DuplicateIdentifier,
                       path,
                       "Two curves read this input.",
                       "Keep one curve for each input.");
                break;
            }
        }
        bool isCompatible = false;
        std::string_view units = "metres";
        switch (curve.Source)
        {
            case HabitatFactorSource::Field: {
                if (curve.Curve.Channel == EnvironmentFieldChannel::Aspect ||
                    curve.Curve.Channel == EnvironmentFieldChannel::DrainageFlowDirection)
                {
                    report(BiomeDiagnosticCode::IncompatibleUnits,
                           path,
                           "The field is a direction, which flat ground does not define.",
                           "Read terrain.exposure for sheltered or sunny ground instead.");
                    return;
                }
                BiomeCurveUnits canonical = BiomeCurveUnits::Metres;
                if (TryGetBiomeCanonicalCurveUnits(GetEnvironmentFieldChannelUnits(curve.Curve.Channel), canonical) ==
                    true)
                {
                    units = GetBiomeCurveUnitsName(canonical);
                }
                isCompatible = IsBiomeCurveUnitsCompatible(curve.Curve.Channel, curve.Curve.Units);
                break;
            }
            case HabitatFactorSource::WaterDistance:
                isCompatible = curve.Curve.Units == BiomeCurveUnits::Metres;
                break;
            case HabitatFactorSource::CoverFraction:
                units = "unit_fraction or percent";
                isCompatible =
                    curve.Curve.Units == BiomeCurveUnits::UnitFraction || curve.Curve.Units == BiomeCurveUnits::Percent;
                break;
            case HabitatFactorSource::Biome:
                break;
        }
        if (isCompatible == false)
        {
            const BiomeMessageBuffer message =
                JoinText("Units '", GetBiomeCurveUnitsName(curve.Curve.Units), "' cannot measure this input.");
            const BiomeMessageBuffer nextStep = JoinText("Use ", units, " and check the point values.");
            report(BiomeDiagnosticCode::IncompatibleUnits,
                   MakeMemberPath(path, "units"),
                   message.GetView(),
                   nextStep.GetView());
            return;
        }
        checkPoints(MakeMemberPath(path, "points"), curve.Curve);
    }

    void checkPoints(const BiomePropertyPath& path, const BiomeSuitabilityCurve& curve) noexcept
    {
        const usize count = curve.Points.GetSize();
        if (count < 2)
        {
            report(BiomeDiagnosticCode::InvalidCurve,
                   path,
                   "A curve needs at least two points.",
                   "Add a point, or remove the curve.");
            return;
        }
        const ValueDomain domain = GetValueDomain(curve.Units);
        bool hasSuitability = false;
        for (usize i = 0; i < count; ++i)
        {
            const BiomeCurvePoint& point = curve.Points[i];
            if (math::IsFinite(point.Value) == false || IsInDomain(domain, point.Value) == false)
            {
                report(BiomeDiagnosticCode::InvalidCurve,
                       path,
                       "A point value lies outside the range of its units.",
                       "Correct the value or the units.");
                return;
            }
            if (IsWithin(point.Suitability, 0, 1) == false)
            {
                report(BiomeDiagnosticCode::InvalidCurve,
                       path,
                       "A suitability lies outside 0 to 1.",
                       "Use suitabilities from 0 to 1.");
                return;
            }
            const bool isDescending = i > 0 && point.Value < curve.Points[i - 1].Value;
            const bool isTripled = i > 1 && point.Value == curve.Points[i - 2].Value;
            if (isDescending == true || isTripled == true)
            {
                report(BiomeDiagnosticCode::InvalidCurve,
                       path,
                       "Points must ascend by value, with at most two at one value.",
                       "Order the points by value; two equal values make a step.");
                return;
            }
            hasSuitability = hasSuitability == true || point.Suitability > 0;
        }
        if (hasSuitability == false)
        {
            report(BiomeDiagnosticCode::InvalidCurve,
                   path,
                   "Every point has suitability 0, so no ground can qualify.",
                   "Raise the suitability where the species belongs.");
        }
    }

    void checkSuitability(const BiomePropertyPath& path, const HabitatSuitability& suitability) noexcept
    {
        for (usize i = 0; i < suitability.Curves.GetSize(); ++i)
        {
            checkCurve(path, suitability.Curves, i);
        }
        for (usize i = 0; i < suitability.Biomes.GetSize(); ++i)
        {
            const HabitatBiomePreference& preference = suitability.Biomes[i];
            const BiomePropertyPath entry = MakeEntryPath(path, "biomes", preference.Biome.GetView());
            if (IsBiomeIdentifier(preference.Biome.GetView()) == false)
            {
                report(BiomeDiagnosticCode::InvalidIdentifier,
                       entry,
                       "The biome ID is empty or malformed.",
                       "Name a biome of the bound classification.");
            }
            for (usize j = 0; j < i; ++j)
            {
                if (suitability.Biomes[j].Biome.GetView() == preference.Biome.GetView())
                {
                    report(BiomeDiagnosticCode::DuplicateIdentifier,
                           entry,
                           "The biome is listed twice.",
                           "Remove the repeated entry.");
                    break;
                }
            }
            checkRange(entry, "suitability", preference.Suitability, 0, 1);
        }
    }

    void checkSpecies(const BiomePropertyPath& path, const HabitatSpecies& species) noexcept
    {
        checkPositive(path, "minimum_suitability", species.MinimumSuitability, 1);
        checkSuitability(path, species.Suitability);
        checkRange(path, "maximum_population", species.MaximumPopulation, 0, MAX_HABITAT_POPULATION);
        const BiomePropertyPath movement = MakeMemberPath(path, "movement");
        const float64 slope = species.Movement.MaximumSlopeDegrees;
        if ((slope > 0 && slope < BIOME_MAX_SLOPE_DEGREES) == false)
        {
            reportValue(MakeMemberPath(movement, "maximum_slope_degrees"),
                        "The slope limit must lie between 0 and 90 degrees.",
                        "Use the steepest slope the species climbs, for example 35.");
        }
        checkRange(movement, "reluctance", species.Movement.Reluctance, 0, MAX_HABITAT_RELUCTANCE);
        bool hasRefuge = false;
        for (usize i = 0; i < species.Sites.GetSize(); ++i)
        {
            const HabitatSiteRule& rule = species.Sites[i];
            hasRefuge = hasRefuge == true || rule.Kind == HabitatSiteKind::Refuge;
            checkSiteRule(checkEntryId(path, "sites", species.Sites, i), rule);
        }
        if (hasRefuge == false)
        {
            report(BiomeDiagnosticCode::MissingReference,
                   MakeMemberPath(path, "sites"),
                   "The species has no refuge rule, so no habitat can count as reachable.",
                   "Add a site rule of kind refuge.");
        }
        for (usize i = 0; i < species.Corridors.GetSize(); ++i)
        {
            checkCorridorRule(checkEntryId(path, "corridors", species.Corridors, i), species, species.Corridors[i]);
        }
    }

    void checkSiteRule(const BiomePropertyPath& path, const HabitatSiteRule& rule) noexcept
    {
        if (rule.Seasons == 0 || rule.Seasons > HABITAT_ALL_SEASONS)
        {
            reportValue(MakeMemberPath(path, "seasons"),
                        "The site is used in no season.",
                        "List at least one season, or remove 'seasons' for a site used all year.");
        }
        checkPositive(path, "minimum_suitability", rule.MinimumSuitability, 1);
        checkSuitability(path, rule.Suitability);
        checkRange(path, "density_per_hectare", rule.DensityPerHectare, 0, MAX_HABITAT_DENSITY_PER_HECTARE);
        checkPositive(path, "spacing_metres", rule.SpacingMetres, MAX_HABITAT_DISTANCE_METRES);
        checkPositive(path, "radius_metres", rule.RadiusMetres, MAX_HABITAT_DISTANCE_METRES);
        checkRange(path, "maximum_sites", rule.MaximumSites, 1, MAX_HABITAT_SITES_PER_RULE);
    }

    void checkCorridorRule(const BiomePropertyPath& path,
                           const HabitatSpecies& species,
                           const HabitatCorridorRule& rule) noexcept
    {
        checkSiteReference(MakeMemberPath(path, "from"), species, rule.From.GetView());
        checkSiteReference(MakeMemberPath(path, "to"), species, rule.To.GetView());
        if (rule.From.GetView() == rule.To.GetView())
        {
            reportValue(MakeMemberPath(path, "to"),
                        "The corridor starts and ends at the same site rule.",
                        "Name two different site rules, for example a feeding rule and a refuge rule.");
        }
        checkPositive(path, "maximum_length_metres", rule.MaximumLengthMetres, MAX_HABITAT_DISTANCE_METRES);
    }

    void
    checkSiteReference(const BiomePropertyPath& path, const HabitatSpecies& species, std::string_view site) noexcept
    {
        if (FindEntry(species.Sites, site) == BIOME_NO_INDEX)
        {
            const BiomeMessageBuffer message = JoinText("The species has no site rule named '", site, "'.");
            report(BiomeDiagnosticCode::MissingReference,
                   path,
                   message.GetView(),
                   "Name one of the species' site rules.");
        }
    }

    void checkSpeciesReference(const BiomePropertyPath& path, std::string_view species) noexcept
    {
        if (FindEntry(mRecipe.Species, species) == BIOME_NO_INDEX)
        {
            const BiomeMessageBuffer message = JoinText("The recipe has no species named '", species, "'.");
            report(BiomeDiagnosticCode::MissingReference, path, message.GetView(), "Name a species of this recipe.");
        }
    }

    void checkSpeciesSet(const BiomePropertyPath& path, const Array<BiomeIdentifier>& species) noexcept
    {
        for (const BiomeIdentifier& id : species)
        {
            checkSpeciesReference(MakeEntryPath(path, "species", id.GetView()), id.GetView());
        }
    }

    [[nodiscard]] bool checkPosition(const BiomePropertyPath& path, float64 xMetres, float64 zMetres) noexcept
    {
        if (math::IsFinite(xMetres) == true && math::IsFinite(zMetres) == true)
        {
            return true;
        }
        reportValue(path, "The position is not finite.", "Write the position as finite World metres.");
        return false;
    }

    void checkAuthoredSite(const BiomePropertyPath& path, const HabitatAuthoredSite& site) noexcept
    {
        checkSpeciesReference(MakeMemberPath(path, "species"), site.Species.GetView());
        const usize speciesIndex = FindEntry(mRecipe.Species, site.Species.GetView());
        if (speciesIndex != BIOME_NO_INDEX)
        {
            checkSiteReference(MakeMemberPath(path, "site"), mRecipe.Species[speciesIndex], site.Site.GetView());
        }
        checkRange(path, "capacity", site.Capacity, 0, MAX_HABITAT_POPULATION);
        const BiomePropertyPath positionPath = MakeMemberPath(path, "position_metres");
        if (checkPosition(positionPath, site.XMetres, site.ZMetres) == false)
        {
            return;
        }
        for (const HabitatNoSpawnRegion& region : mRecipe.NoSpawn)
        {
            if (IsHabitatSpeciesListed(region.Species, site.Species.GetView()) == true &&
                IsInsideNoSpawn(region, site.XMetres, site.ZMetres) == true)
            {
                const BiomeMessageBuffer message =
                    JoinText("The site lies in the no-spawn region '", region.Id.GetView(), "'.");
                reportValue(positionPath,
                            message.GetView(),
                            "Move the site, shrink the region, or list only other species in the region.");
                break;
            }
        }
    }

    void checkNoSpawn(const BiomePropertyPath& path, const HabitatNoSpawnRegion& region) noexcept
    {
        checkSpeciesSet(path, region.Species);
        const BiomePropertyPath boundsPath = MakeMemberPath(path, "maximum_metres");
        if (checkPosition(boundsPath, region.MinimumXMetres, region.MinimumZMetres) == true &&
            checkPosition(boundsPath, region.MaximumXMetres, region.MaximumZMetres) == true &&
            (region.MaximumXMetres < region.MinimumXMetres || region.MaximumZMetres < region.MinimumZMetres))
        {
            reportValue(boundsPath,
                        "The maximum corner lies below the minimum corner.",
                        "Swap the corners so that maximum_metres is at least minimum_metres on both axes.");
        }
    }

    void checkBarrier(const BiomePropertyPath& path, const HabitatBarrier& barrier) noexcept
    {
        checkSpeciesSet(path, barrier.Species);
        const BiomePropertyPath pointsPath = MakeMemberPath(path, "points_metres");
        if (barrier.Points.GetSize() < 2)
        {
            reportValue(pointsPath, "A barrier needs at least two points.", "Add a point, or remove the barrier.");
        }
        for (const HabitatPoint& point : barrier.Points)
        {
            if (checkPosition(pointsPath, point.XMetres, point.ZMetres) == false)
            {
                break;
            }
        }
    }

    void checkRemovedSites() noexcept
    {
        for (usize i = 0; i < mRecipe.RemovedSites.GetSize(); ++i)
        {
            for (usize j = 0; j < i; ++j)
            {
                if (mRecipe.RemovedSites[i] == mRecipe.RemovedSites[j])
                {
                    const HabitatSiteKeyText key = GetHabitatSiteKeyText(mRecipe.RemovedSites[i]);
                    report(BiomeDiagnosticCode::DuplicateIdentifier,
                           MakeEntryPath({}, "removed_sites", key.GetView()),
                           "The site is removed twice.",
                           "Remove the repeated key.");
                    break;
                }
            }
        }
    }

    /// Largest stream threshold, in hectares: the area of a 1000 km square.
    static constexpr float64 MAX_UPSLOPE_HECTARES = 1.0e8;

    const HabitatRecipe& mRecipe;
    RecipeFindings mFindings;
};

[[nodiscard]] bool IsSuitabilityBounded(const HabitatSuitability& suitability) noexcept
{
    return suitability.Curves.GetSize() <= MAX_HABITAT_CURVES &&
           suitability.Biomes.GetSize() <= MAX_HABITAT_BIOME_PREFERENCES;
}

[[nodiscard]] bool IsRecipeBounded(const HabitatRecipe& recipe) noexcept
{
    bool isBounded = recipe.Species.GetSize() <= MAX_HABITAT_SPECIES &&
                     recipe.AuthoredSites.GetSize() <= MAX_HABITAT_AUTHORED_SITES &&
                     recipe.NoSpawn.GetSize() <= MAX_HABITAT_NO_SPAWN_REGIONS &&
                     recipe.Barriers.GetSize() <= MAX_HABITAT_BARRIERS &&
                     recipe.RemovedSites.GetSize() <= MAX_HABITAT_REMOVED_SITES;
    for (const HabitatSpecies& species : recipe.Species)
    {
        isBounded = isBounded == true && species.Sites.GetSize() <= MAX_HABITAT_SITE_RULES &&
                    species.Corridors.GetSize() <= MAX_HABITAT_CORRIDOR_RULES &&
                    IsSuitabilityBounded(species.Suitability) == true;
        for (const HabitatSiteRule& rule : species.Sites)
        {
            isBounded = isBounded == true && IsSuitabilityBounded(rule.Suitability) == true;
        }
    }
    for (const HabitatNoSpawnRegion& region : recipe.NoSpawn)
    {
        isBounded = isBounded == true && region.Species.GetSize() <= MAX_HABITAT_SPECIES;
    }
    for (const HabitatBarrier& barrier : recipe.Barriers)
    {
        isBounded = isBounded == true && barrier.Species.GetSize() <= MAX_HABITAT_SPECIES &&
                    barrier.Points.GetSize() <= MAX_HABITAT_BARRIER_POINTS;
    }
    return isBounded;
}
} // namespace

BiomeStatus ValidateHabitatRecipe(const HabitatRecipe& recipe, BiomeDiagnostics& outDiagnostics) noexcept
{
    if (IsRecipeBounded(recipe) == false)
    {
        return BiomeStatus::InvalidArgument;
    }
    HabitatValidator validator(recipe);
    return validator.Run(outDiagnostics);
}
} // namespace ludus::content::procedural
