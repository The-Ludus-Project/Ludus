#include "internal/human_population.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/random_domains.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <ludus/content/procedural/character/human_face.h>
#include <ludus/content/procedural/core/generation_executor.h>

namespace ludus::content::procedural
{
namespace
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::StaticArray;
using namespace foundation::math;
using Presets = BorrowedView<const HumanPreset>;

constexpr uint32 FACE_DOMAIN = 0x48464143;     // HFAC
constexpr uint32 STYLE_DOMAIN = 0x48535459;    // HSTY
constexpr uint32 COSMETIC_DOMAIN = 0x48434F53; // HCOS
constexpr RandomDomain DOMAINS[] = {{FACE_DOMAIN, "human face"},
                                    {STYLE_DOMAIN, "human style"},
                                    {COSMETIC_DOMAIN, "human cosmetic"}};
static_assert(CheckRandomDomains(DOMAINS, RandomDomainOwner::Engine).Status == MathStatus::Success);
constexpr uint32 LAST_OCCURRENCE = 0xffffffffU;

const HumanPreset* FindPreset(Presets presets, uint32 id) noexcept
{
    for (const HumanPreset& preset : presets)
    {
        if (preset.Id == id)
        {
            return &preset;
        }
    }
    return nullptr;
}

bool ArePresetsValid(Presets presets, usize byteLimit) noexcept
{
    if (presets.IsValid() == false || presets.IsEmpty() == true || presets.GetSize() > MAX_HUMAN_PRESETS)
    {
        return false;
    }
    for (const HumanPreset& preset : presets)
    {
        if (preset.Id == 0 || FindPreset(presets, preset.Id) != &preset || preset.Recipe.IsValid() == false ||
            preset.Recipe.IsEmpty() == true || preset.Recipe.GetSize() > byteLimit)
        {
            return false;
        }
    }
    return true;
}

bool IsValidPlan(const HumanPopulationPlan& plan) noexcept
{
    if (plan.Revision == 0 || plan.AssignmentLimit > MAX_HUMAN_ASSIGNMENTS ||
        ArePresetsValid(plan.Bodies, MAX_HUMAN_RECIPE_BYTES) == false ||
        ArePresetsValid(plan.Faces, MAX_HUMAN_FACE_RECIPE_BYTES) == false || plan.Styles.IsValid() == false ||
        plan.Styles.IsEmpty() == true || plan.Styles.GetSize() > MAX_HUMAN_STYLES || plan.Stages.IsValid() == false ||
        plan.Stages.GetSize() > MAX_HUMAN_PRESETS || plan.Family.Maps.IsValid() == false ||
        plan.Family.Maps.GetSize() > MAX_HUMAN_MAPS)
    {
        return false;
    }
    for (usize i = 0; i < plan.Stages.GetSize(); ++i)
    {
        const HumanAdultStage& stage = plan.Stages[i];
        if (ValidId(stage.Name.View()) == false || FindPreset(plan.Bodies, stage.Baseline) == nullptr ||
            FindPreset(plan.Bodies, stage.Variant) == nullptr)
        {
            return false;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (plan.Stages[j].Baseline == stage.Baseline && plan.Stages[j].Name.View() == stage.Name.View())
            {
                return false;
            }
        }
    }
    for (usize i = 0; i < plan.Styles.GetSize(); ++i)
    {
        const HumanStyle& style = plan.Styles[i];
        if (style.Id == 0 || style.Weight == 0 || IsFinite(style.MinimumStature) == false ||
            IsFinite(style.MaximumStature) == false || style.MinimumStature < 0 ||
            (style.MaximumStature != 0 && style.MaximumStature < style.MinimumStature) ||
            ArePresetsValid(style.Cosmetics, MAX_HUMAN_APPEARANCE_BYTES) == false)
        {
            return false;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (plan.Styles[j].Id == style.Id)
            {
                return false;
            }
        }
    }
    return true;
}

bool TryDraw(Presets presets, RandomKey key, uint64 person, uint32 occurrence, uint32& outId) noexcept
{
    StaticArray<uint32, MAX_HUMAN_PRESETS> ids{};
    for (usize i = 0; i < presets.GetSize(); ++i)
    {
        ids[i] = presets[i].Id;
    }
    foundation::Sort(ids.GetData(), presets.GetSize(), [](uint32 a, uint32 b) noexcept { return a < b; });
    RandomAddress address;
    uint32 index = 0;
    if (TryMakeRandomAddress({person, occurrence, 0}, address) != MathStatus::Success ||
        TrySampleBounded(key, address, static_cast<uint32>(presets.GetSize()), index) != MathStatus::Success)
    {
        return false;
    }
    outId = ids[index];
    return true;
}

uint32 ResolveBuild(const HumanPopulationPlan& plan, const HumanPersonRecipe& recipe) noexcept
{
    if (recipe.Stage.Length == 0)
    {
        return recipe.Body;
    }
    for (const HumanAdultStage& stage : plan.Stages)
    {
        if (stage.Baseline == recipe.Body && stage.Name.View() == recipe.Stage.View())
        {
            return stage.Variant;
        }
    }
    return 0;
}

struct PreparedPerson final
{
    HumanFaceInputs Inputs;
    HumanFace Face;
};

GenerationStatus TryPreparePerson(const HumanPopulationPlan& plan,
                                  RandomKey key,
                                  GenerationCacheStore& inoutCache,
                                  GenerationTrace& inoutTrace,
                                  HumanResident& inoutPerson,
                                  PreparedPerson& outPrepared,
                                  HumanAppearanceReport& outDetail) noexcept
{
    const HumanPersonRecipe& recipe = inoutPerson.Recipe;
    inoutPerson.Body = ResolveBuild(plan, recipe);
    inoutPerson.Face = recipe.LockedFace;
    if (inoutPerson.Face == 0 && TryDraw(plan.Faces, key, recipe.Id, 0, inoutPerson.Face) == false)
    {
        return GenerationStatus::SearchExhausted;
    }
    const HumanPreset* bodyOrNull = FindPreset(plan.Bodies, inoutPerson.Body);
    const HumanPreset* faceOrNull = FindPreset(plan.Faces, inoutPerson.Face);
    if (bodyOrNull == nullptr || faceOrNull == nullptr)
    {
        return GenerationStatus::InvalidInput;
    }
    outPrepared.Inputs = plan.Family.Face;
    outPrepared.Inputs.BodyRecipe = bodyOrNull->Recipe;
    outPrepared.Inputs.Recipe = faceOrNull->Recipe;
    GenerationCoordinator coordinator{inoutCache};
    const GenerationStatus status =
        TryCookHumanFace(outPrepared.Inputs, coordinator, inoutTrace, outPrepared.Face, outDetail.Face);
    if (status != GenerationStatus::Success)
    {
        outDetail.Issue = HumanAppearanceIssue::InvalidFace;
        outDetail.Document = HumanAppearanceDocument::Face;
        return status;
    }
    inoutPerson.Stature = outPrepared.Face.Body.Measurements.Stature;
    inoutPerson.Build = outPrepared.Face.Body.Definition;
    inoutPerson.Identity = outPrepared.Face.Definition;
    return GenerationStatus::Success;
}

GenerationStatus TryDress(const HumanPopulationPlan& plan,
                          const PreparedPerson& prepared,
                          RandomKey key,
                          GenerationCacheStore& inoutCache,
                          GenerationTrace& inoutTrace,
                          HumanResident& inoutPerson,
                          HumanAppearanceReport& outDetail) noexcept
{
    for (const HumanStyle& style : plan.Styles)
    {
        if (style.Id != inoutPerson.Style)
        {
            continue;
        }
        if (TryDraw(style.Cosmetics,
                    key,
                    inoutPerson.Recipe.Id,
                    inoutPerson.Recipe.CosmeticReroll,
                    inoutPerson.Cosmetic) == false)
        {
            return GenerationStatus::SearchExhausted;
        }
        HumanAppearanceInputs inputs = plan.Family;
        inputs.Face = prepared.Inputs;
        const HumanPreset* cosmeticOrNull = FindPreset(style.Cosmetics, inoutPerson.Cosmetic);
        LUDUS_ASSERT(cosmeticOrNull != nullptr);
        inputs.Appearance = cosmeticOrNull->Recipe;
        GenerationCoordinator coordinator{inoutCache};
        HumanAppearance appearance;
        const GenerationStatus status =
            TryCookHumanAppearance(inputs, prepared.Face, coordinator, inoutTrace, appearance, outDetail);
        inoutPerson.Appearance = appearance.Definition;
        return status;
    }
    return GenerationStatus::InvalidInput;
}

bool IsFirstAppearance(const HumanPopulation& candidate, usize index) noexcept
{
    for (usize i = 0; i < index; ++i)
    {
        if (candidate.People[i].Appearance == candidate.People[index].Appearance)
        {
            return false;
        }
    }
    return true;
}

GenerationStatus TryResolve(const HumanPopulationPlan& plan,
                            BorrowedView<const HumanPersonRecipe> people,
                            GenerationCacheStore& inoutCache,
                            GenerationTrace& inoutTrace,
                            HumanPopulation& outCandidate,
                            HumanPopulationReport& inoutReport,
                            GenerationCancellation cancellation) noexcept
{
    if (people.GetSize() > MAX_HUMAN_PEOPLE)
    {
        return GenerationStatus::CapacityExceeded;
    }
    if (people.IsValid() == false || people.IsEmpty() == true || IsValidPlan(plan) == false)
    {
        return GenerationStatus::InvalidInput;
    }
    RandomKey faceKey;
    RandomKey styleKey;
    RandomKey cosmeticKey;
    if (TryMakeRandomKey(plan.Seed, FACE_DOMAIN, faceKey) != MathStatus::Success ||
        TryMakeRandomKey(plan.Seed, STYLE_DOMAIN, styleKey) != MathStatus::Success ||
        TryMakeRandomKey(plan.Seed, COSMETIC_DOMAIN, cosmeticKey) != MathStatus::Success)
    {
        return GenerationStatus::InvalidInput;
    }
    Array<HumanStyle> styles;
    Array<PreparedPerson> prepared;
    if (styles.TryAddRange(plan.Styles) == false || prepared.TryResize(people.GetSize()) == false ||
        outCandidate.People.TryResize(people.GetSize()) == false ||
        outCandidate.Counts.TryResize(styles.GetSize()) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    foundation::Sort(styles.GetData(), styles.GetSize(), [](const HumanStyle& a, const HumanStyle& b) noexcept {
        return a.Id < b.Id;
    });
    for (usize i = 0; i < people.GetSize(); ++i)
    {
        outCandidate.People[i].Recipe = people[i];
    }
    foundation::Sort(outCandidate.People.GetData(),
                     people.GetSize(),
                     [](const HumanResident& a, const HumanResident& b) noexcept { return a.Recipe.Id < b.Recipe.Id; });
    uint64 previous = 0;
    for (usize i = 0; i < people.GetSize(); ++i)
    {
        HumanResident& person = outCandidate.People[i];
        inoutReport.Person = person.Recipe.Id;
        if (person.Recipe.Id == previous)
        {
            return GenerationStatus::InvalidInput;
        }
        previous = person.Recipe.Id;
        if (cancellation.IsRequested() == true)
        {
            return GenerationStatus::Cancelled;
        }
        const GenerationStatus status =
            TryPreparePerson(plan, faceKey, inoutCache, inoutTrace, person, prepared[i], inoutReport.Detail);
        if (status != GenerationStatus::Success)
        {
            return status;
        }
    }
    if (cancellation.IsRequested() == true)
    {
        return GenerationStatus::Cancelled;
    }
    const GenerationStatus assignment =
        human::TryAssignStyles(styles, styleKey, plan.AssignmentLimit, outCandidate, inoutReport);
    if (assignment != GenerationStatus::Success)
    {
        return assignment;
    }
    for (usize i = 0; i < people.GetSize(); ++i)
    {
        HumanResident& person = outCandidate.People[i];
        inoutReport.Person = person.Recipe.Id;
        inoutReport.Style = person.Style;
        if (cancellation.IsRequested() == true)
        {
            return GenerationStatus::Cancelled;
        }
        const GenerationStatus status =
            TryDress(plan, prepared[i], cosmeticKey, inoutCache, inoutTrace, person, inoutReport.Detail);
        if (status != GenerationStatus::Success)
        {
            return status;
        }
        if (IsFirstAppearance(outCandidate, i) == true)
        {
            ++outCandidate.DistinctAppearances;
        }
    }
    inoutReport.Person = 0;
    inoutReport.Style = 0;
    return human::TryEncodePopulation(plan, outCandidate);
}
} // namespace

bool TryRerollHumanCosmetic(HumanPersonRecipe& inoutRecipe) noexcept
{
    if (inoutRecipe.CosmeticReroll == LAST_OCCURRENCE)
    {
        return false;
    }
    ++inoutRecipe.CosmeticReroll;
    return true;
}

GenerationStatus TryCookHumanPopulation(const HumanPopulationPlan& plan,
                                        BorrowedView<const HumanPersonRecipe> people,
                                        GenerationCacheStore& inoutCache,
                                        GenerationTrace& inoutTrace,
                                        HumanPopulation& inoutPopulation,
                                        HumanPopulationReport& outReport,
                                        GenerationCancellation cancellation) noexcept
{
    outReport = {};
    HumanPopulation candidate;
    const GenerationStatus status =
        TryResolve(plan, people, inoutCache, inoutTrace, candidate, outReport, cancellation);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    usize old = 0;
    for (const HumanResident& person : candidate.People)
    {
        while (old < inoutPopulation.People.GetSize() && inoutPopulation.People[old].Recipe.Id < person.Recipe.Id)
        {
            ++old;
        }
        if (old < inoutPopulation.People.GetSize() && inoutPopulation.People[old].Recipe.Id == person.Recipe.Id &&
            inoutPopulation.People[old].Style != person.Style &&
            outReport.ChangedStyles.TryAdd(person.Recipe.Id) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }
    inoutPopulation = foundation::Move(candidate);
    return GenerationStatus::Success;
}
} // namespace ludus::content::procedural
