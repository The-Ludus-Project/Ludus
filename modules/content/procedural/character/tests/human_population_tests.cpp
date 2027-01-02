#include <ludus/content/procedural/character/human_population.h>

#include "human_test_support.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/content/content.h>
#include <ludus/content/procedural/core/generation_cache.h>

#include <string_view>
#include <utility>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::content::procedural;
using namespace ludus::content::procedural::human_test;
using ludus::content::Bytes;
using ludus::content::ReadFile;
using ludus::content::ResourcePath;
using ludus::content::Status;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::StaticArray;

constexpr usize PEOPLE = 4;
constexpr usize BUILDS = 5;
constexpr usize CHOICES = 2;
constexpr uint32 COAT = 10;
constexpr uint32 SHIRT = 20;
constexpr uint64 SEED = 17;
constexpr GenerationCacheLimits LIMITS{128, usize{32} << 20U};
constexpr usize TRACE_CAPACITY = 128;
constexpr std::string_view MIDDLE = R"({"schema":1,"controls":{"soft-tissue":0.2},"measurements":{}})";
constexpr std::string_view LATER = R"({"schema":1,"controls":{"height":-0.1,"soft-tissue":0.4},"measurements":{}})";

Bytes Load(std::string_view path)
{
    Bytes bytes;
    INFO(path);
    REQUIRE(ReadFile(".", path, MAX_HUMAN_MAP_BYTES, bytes) == Status::Ok);
    return bytes;
}

void CheckEqual(const HumanPopulation& actual, const HumanPopulation& expected)
{
    REQUIRE(actual.People.GetSize() == expected.People.GetSize());
    for (usize i = 0; i < actual.People.GetSize(); ++i)
    {
        const HumanResident& a = actual.People[i];
        const HumanResident& b = expected.People[i];
        CHECK(a.Recipe.Id == b.Recipe.Id);
        CHECK(a.Recipe.Stage.View() == b.Recipe.Stage.View());
        CHECK(a.Recipe.Body == b.Recipe.Body);
        CHECK(a.Recipe.LockedFace == b.Recipe.LockedFace);
        CHECK(a.Recipe.LockedStyle == b.Recipe.LockedStyle);
        CHECK(a.Recipe.CosmeticReroll == b.Recipe.CosmeticReroll);
        CHECK(a.Body == b.Body);
        CHECK(a.Face == b.Face);
        CHECK(a.Style == b.Style);
        CHECK(a.Cosmetic == b.Cosmetic);
        CHECK(a.Build == b.Build);
        CHECK(a.Identity == b.Identity);
        CHECK(a.Appearance == b.Appearance);
        CHECK(a.Stature == b.Stature);
    }
    REQUIRE(actual.Counts.GetSize() == expected.Counts.GetSize());
    for (usize i = 0; i < actual.Counts.GetSize(); ++i)
    {
        CHECK(actual.Counts[i].Style == expected.Counts[i].Style);
        CHECK(actual.Counts[i].Count == expected.Counts[i].Count);
    }
    CHECK(actual.DistinctAppearances == expected.DistinctAppearances);
    REQUIRE(actual.Snapshot.GetSize() == expected.Snapshot.GetSize());
    CHECK(ComputeGenerationDigest(actual.Snapshot) == ComputeGenerationDigest(expected.Snapshot));
}

struct Market
{
    Bytes Family = Load("family.json");
    Bytes Mesh = Load("mesh.json");
    Bytes Body = Load("body.json");
    Bytes Targets = Load("targets.json");
    Bytes Face = Load("face.json");
    Bytes FaceTargets = Load("face-targets.json");
    Bytes Surface = Load("surface.json");
    Bytes Layout = Load("surface-mesh.json");
    Bytes Neutral = Load("builds/neutral.json");
    Bytes Tall = Load("builds/tall.json");
    Bytes Short = Load("builds/short.json");
    Bytes First = Load("faces/a.json");
    Bytes Second = Load("faces/b.json");
    Bytes Marked = Load("appearances/marked.json");
    Bytes Dark = Load("appearances/marked-dark.json");
    Bytes Plain = Load("appearances/plain.json");
    Array<ResourcePath> Files;
    Array<Bytes> MapBytes;
    Array<HumanMapInput> Maps;
    StaticArray<HumanPreset, BUILDS> Bodies{{{1, Borrow(View(Neutral))},
                                             {2, Borrow(View(Tall))},
                                             {3, Borrow(View(Short))},
                                             {4, Borrow(MIDDLE)},
                                             {5, Borrow(LATER)}}};
    StaticArray<HumanPreset, CHOICES> Faces{{{1, Borrow(View(First))}, {2, Borrow(View(Second))}}};
    StaticArray<HumanPreset, CHOICES> Cosmetics{{{1, Borrow(View(Marked))}, {2, Borrow(View(Dark))}}};
    HumanPreset PlainLook{1, Borrow(View(Plain))};
    StaticArray<HumanStyle, CHOICES> Styles{
        {{COAT, 2, true, 2, 0, 0, Cosmetics}, {SHIRT, 1, true, 2, 0, 0, {&PlainLook, 1}}}};
    StaticArray<HumanAdultStage, CHOICES> Stages{};
    StaticArray<HumanPersonRecipe, PEOPLE> Recipes{
        {{11, 1, 1, COAT, 0, {}}, {22, 2, 0, 0, 0, {}}, {33, 3, 0, 0, 0, {}}, {44, 1, 2, 0, 0, {}}}};
    HumanPopulationPlan Plan;
    MemoryGenerationCacheStore Cache{LIMITS};
    GenerationTrace Trace{TRACE_CAPACITY};
    HumanPopulation Accepted;
    HumanPopulationReport Report;

    Market()
    {
        REQUIRE(TryListHumanMaps(Borrow(View(Surface)), Files, Report.Detail) == GenerationStatus::Success);
        REQUIRE(MapBytes.TryResize(Files.GetSize()));
        for (usize i = 0; i < Files.GetSize(); ++i)
        {
            MapBytes[i] = Load(Files[i].View());
            REQUIRE(Maps.TryAdd({Files[i].View(), Borrow(View(MapBytes[i]))}));
        }
        REQUIRE(Stages[0].Name.Set("middle"));
        Stages[0].Baseline = 1;
        Stages[0].Variant = 4;
        REQUIRE(Stages[1].Name.Set("later"));
        Stages[1].Baseline = 1;
        Stages[1].Variant = 5;
        Plan.Seed = SEED;
        Plan.Revision = 1;
        Plan.Family.Face = {Borrow(View(Family)),
                            Borrow(View(Mesh)),
                            Borrow(View(Face)),
                            Borrow(View(FaceTargets)),
                            {},
                            Borrow(View(Body)),
                            Borrow(View(Targets)),
                            {}};
        Plan.Family.Surface = Borrow(View(Surface));
        Plan.Family.SurfaceMesh = Borrow(View(Layout));
        Plan.Family.Maps = Maps;
        Plan.Bodies = Bodies;
        Plan.Faces = Faces;
        Plan.Styles = Styles;
        Plan.Stages = Stages;
    }

    GenerationStatus Cook(HumanPopulation& inoutPopulation)
    {
        Trace.Clear();
        const GenerationStatus status = TryCookHumanPopulation(Plan, Recipes, Cache, Trace, inoutPopulation, Report);
        UNSCOPED_INFO("person " << Report.Person << ", style " << Report.Style << ", appearance "
                                << static_cast<int>(Report.Detail.Issue) << ", face "
                                << static_cast<int>(Report.Detail.Face.Issue) << ", body "
                                << static_cast<int>(Report.Detail.Face.Body.Issue));
        return status;
    }
};

TEST_CASE_METHOD(Market,
                 "Population replays exact quotas and adult stages across permutations, caches and saves",
                 "[population]")
{
    REQUIRE(Cook(Accepted) == GenerationStatus::Success);
    REQUIRE(Accepted.People.GetSize() == PEOPLE);
    REQUIRE(Accepted.Counts.GetSize() == CHOICES);
    CHECK(Accepted.Counts[0].Style == COAT);
    CHECK(Accepted.Counts[0].Count == 2);
    CHECK(Accepted.Counts[1].Style == SHIRT);
    CHECK(Accepted.Counts[1].Count == 2);
    CHECK(Accepted.DistinctAppearances == PEOPLE);
    CHECK(Accepted.People[0].Style == COAT);
    CHECK(Accepted.People[0].Face == 1);
    HumanPopulation stepped;
    Recipes[0].Stage = Stages[0].Name;
    REQUIRE(Cook(stepped) == GenerationStatus::Success);
    CHECK(stepped.People[0].Body == 4);
    CHECK(stepped.People[0].Build != Accepted.People[0].Build);
    Recipes[0] = stepped.People[0].Recipe;
    Recipes[0].Stage = Stages[1].Name;
    REQUIRE(Cook(stepped) == GenerationStatus::Success);
    CHECK(stepped.People[0].Body == 5);
    CHECK(stepped.People[0].Recipe.Body == 1);
    CHECK(stepped.People[0].Face == 1);
    CHECK(stepped.People[0].Style == COAT);
    CHECK(stepped.People[0].Stature < Accepted.People[0].Stature);
    CHECK(stepped.People[0].Appearance != Accepted.People[0].Appearance);
    CHECK(stepped.DistinctAppearances == PEOPLE);

    Recipes[0] = Accepted.People[0].Recipe;
    Recipes[0].Stage = Stages[1].Name;
    std::swap(Recipes[0], Recipes[3]);
    std::swap(Faces[0], Faces[1]);
    std::swap(Cosmetics[0], Cosmetics[1]);
    std::swap(Bodies[0], Bodies[4]);
    std::swap(Styles[0], Styles[1]);
    std::swap(Stages[0], Stages[1]);
    HumanPopulation direct;
    REQUIRE(Cook(direct) == GenerationStatus::Success);
    CheckEqual(direct, stepped);
    REQUIRE(Trace.GetRecords().IsEmpty() == false);
    for (const GenerationStageRecord& record : Trace.GetRecords())
    {
        CHECK(record.Outcome == GenerationStageOutcome::CacheHit);
    }
    MemoryGenerationCacheStore fresh{{0, 0}};
    HumanPopulation loaded;
    REQUIRE(TryLoadHumanPopulation(Plan, direct.Snapshot, fresh, Trace, loaded, Report) == GenerationStatus::Success);
    CHECK(fresh.GetEntryCount() == 0);
    CheckEqual(loaded, stepped);
}

TEST_CASE_METHOD(Market,
                 "Population rejects impossible and incomplete searches without replacing the roster",
                 "[population]")
{
    REQUIRE(Cook(Accepted) == GenerationStatus::Success);
    const GenerationDigest saved = ComputeGenerationDigest(Accepted.Snapshot);
    const StaticArray<HumanPersonRecipe, PEOPLE> original = Recipes;
    const auto checkRejection = [&](GenerationStatus expected) {
        CHECK(Cook(Accepted) == expected);
        CHECK(ComputeGenerationDigest(Accepted.Snapshot) == saved);
        Recipes = original;
    };

    Recipes[1].LockedStyle = COAT;
    Recipes[2].LockedStyle = COAT;
    checkRejection(GenerationStatus::ConstraintFailed);
    CHECK(Report.Style == COAT);
    CHECK(Report.Required == 3);
    CHECK(Report.Available == 2);
    CHECK(Report.Attempts == 0);

    Recipes[0].LockedStyle = 0;
    Styles[0].MinimumStature = 1.9;
    checkRejection(GenerationStatus::ConstraintFailed);
    CHECK(Report.Style == COAT);
    CHECK(Report.Required == 2);
    CHECK(Report.Available == 1);

    // The baseline fits. The later build must recheck the same locked coat.
    Styles[0].MinimumStature = 1.75;
    Recipes[0].Stage = Stages[1].Name;
    checkRejection(GenerationStatus::ConstraintFailed);
    CHECK(Report.Person == 11);
    CHECK(Report.Style == COAT);
    Styles[0].MinimumStature = 0;

    Plan.AssignmentLimit = 1;
    checkRejection(GenerationStatus::SearchExhausted);
    CHECK(Report.Attempts == 1);
    Plan.AssignmentLimit = MAX_HUMAN_ASSIGNMENTS;

    Recipes[1].Id = Recipes[0].Id;
    checkRejection(GenerationStatus::InvalidInput);
    CHECK(Report.Person == 11);
    Recipes[0].LockedFace = 99;
    checkRejection(GenerationStatus::InvalidInput);
    CHECK(Report.Person == 11);
    Recipes[0].LockedStyle = 99;
    checkRejection(GenerationStatus::InvalidInput);
    CHECK(Report.Style == 99);
    Recipes[1].Stage = Stages[0].Name;
    checkRejection(GenerationStatus::InvalidInput);
    CHECK(Report.Person == 22);

    // Reject in H3 after earlier residents have completed their appearance cooks.
    Recipes[3].LockedStyle = SHIRT;
    PlainLook.Recipe = Borrow("{}");
    checkRejection(GenerationStatus::InvalidInput);
    CHECK(Report.Detail.Issue == HumanAppearanceIssue::InvalidDocument);
    PlainLook.Recipe = Borrow(View(Plain));

    ++Plan.Revision;
    CHECK(TryLoadHumanPopulation(Plan, Accepted.Snapshot, Cache, Trace, Accepted, Report) ==
          GenerationStatus::InvalidInput);
    --Plan.Revision;
    CHECK(TryLoadHumanPopulation(Plan,
                                 {Accepted.Snapshot.GetData(), Accepted.Snapshot.GetSize() - 1},
                                 Cache,
                                 Trace,
                                 Accepted,
                                 Report) == GenerationStatus::InvalidInput);
    Faces[0].Recipe = Faces[1].Recipe;
    CHECK(TryLoadHumanPopulation(Plan, Accepted.Snapshot, Cache, Trace, Accepted, Report) ==
          GenerationStatus::InvalidInput);
    CHECK(ComputeGenerationDigest(Accepted.Snapshot) == saved);
    CHECK(Accepted.People[0].Face == 1);
    CHECK(Accepted.Counts[0].Count == 2);
    CHECK(Accepted.DistinctAppearances == PEOPLE);
}

TEST_CASE_METHOD(Market, "Cosmetic rerolls preserve identity, gameplay joins and every other person", "[population]")
{
    struct GameRecord final
    {
        uint64 Person;
        uint32 Skill;
    };
    constexpr StaticArray<GameRecord, PEOPLE> GAME{{{44, 6}, {33, 3}, {22, 8}, {11, 7}}};
    REQUIRE(Cook(Accepted) == GenerationStatus::Success);
    const auto readSkill = [&](uint64 person) {
        for (const GameRecord& record : GAME)
        {
            if (record.Person == person)
            {
                return record.Skill;
            }
        }
        return uint32{0};
    };
    HumanPopulation changed;
    REQUIRE(TryRerollHumanCosmetic(Recipes[0]));
    REQUIRE(Cook(changed) == GenerationStatus::Success);
    REQUIRE(Report.ChangedStyles.IsEmpty());
    CHECK(changed.People[0].Recipe.CosmeticReroll == 1);
    CHECK(changed.People[0].Cosmetic != Accepted.People[0].Cosmetic);
    CHECK(changed.People[0].Appearance != Accepted.People[0].Appearance);
    for (usize i = 0; i < PEOPLE; ++i)
    {
        const HumanResident& before = Accepted.People[i];
        const HumanResident& after = changed.People[i];
        CHECK(after.Recipe.Id == before.Recipe.Id);
        CHECK(readSkill(before.Recipe.Id) != 0);
        CHECK(readSkill(after.Recipe.Id) == readSkill(before.Recipe.Id));
        CHECK(after.Style == before.Style);
        CHECK(after.Face == before.Face);
        CHECK(after.Build == before.Build);
        CHECK(after.Identity == before.Identity);
        if (i != 0)
        {
            CHECK(after.Recipe.CosmeticReroll == 0);
            CHECK(after.Appearance == before.Appearance);
        }
    }
    HumanPopulation reloaded;
    REQUIRE(TryLoadHumanPopulation(Plan, changed.Snapshot, Cache, Trace, reloaded, Report) ==
            GenerationStatus::Success);
    CheckEqual(reloaded, changed);
    Recipes[0].CosmeticReroll = 0xffffffffU;
    CHECK(TryRerollHumanCosmetic(Recipes[0]) == false);
    CHECK(Recipes[0].CosmeticReroll == 0xffffffffU);
}

TEST_CASE_METHOD(Market, "Adding a person reports changed assignments and preserves resolved locks", "[population]")
{
    Styles[1].HasQuota = false;
    REQUIRE(Cook(Accepted) == GenerationStatus::Success);
    uint64 otherCoat = 0;
    for (const HumanResident& resident : Accepted.People)
    {
        if (resident.Style == COAT && resident.Recipe.Id != 11)
        {
            otherCoat = resident.Recipe.Id;
        }
    }
    REQUIRE(otherCoat != 0);
    Array<HumanPersonRecipe> larger;
    REQUIRE(larger.TryAddRange(Recipes));
    larger[1].LockedFace = Accepted.People[1].Face;
    REQUIRE(larger.TryAdd({55, 1, 0, COAT, 0, {}}));
    REQUIRE(TryCookHumanPopulation(Plan, larger, Cache, Trace, Accepted, Report) == GenerationStatus::Success);
    REQUIRE(Report.ChangedStyles.GetSize() == 1);
    CHECK(Report.ChangedStyles[0] == otherCoat);
    CHECK(Accepted.People[1].Face == larger[1].LockedFace);
    CHECK(Accepted.People[0].Style == COAT);
    CHECK(Accepted.Counts[0].Count == 2);
    CHECK(Accepted.Counts[1].Count == 3);
}
TEST_CASE_METHOD(Market, "Population backtracks when a later person only fits the preferred group", "[population]")
{
    // Person 22 prefers a coat. Person 33 is too short for a shirt and needs the last coat.
    Styles[1].MinimumStature = 1.7;
    REQUIRE(Cook(Accepted) == GenerationStatus::Success);
    CHECK(Report.Attempts > PEOPLE - 1);
    CHECK(Accepted.People[1].Style == SHIRT);
    CHECK(Accepted.People[2].Style == COAT);
    CHECK(Accepted.Counts[0].Count == 2);

    // Two people can share an actual appearance independently of their IDs.
    Recipes[3].Body = Recipes[1].Body;
    Recipes[3].LockedFace = Accepted.People[1].Face;
    REQUIRE(Cook(Accepted) == GenerationStatus::Success);
    CHECK(Accepted.People[1].Appearance == Accepted.People[3].Appearance);
    CHECK(Accepted.DistinctAppearances == PEOPLE - 1);
}

TEST_CASE_METHOD(Market, "A cancelled population stops at the next person and keeps the accepted one", "[population]")
{
    REQUIRE(Cook(Accepted) == GenerationStatus::Success);
    const GenerationDigest before = ComputeGenerationDigest(Accepted.Snapshot);
    Recipes[0].Stage = Stages[0].Name;
    // One poll before each face, one before the styles and one before each appearance.
    constexpr uint32 POLLS = (2 * PEOPLE) + 1;
    struct Countdown final
    {
        uint32 Allowed = 0;
        uint32 Polls = 0;
    };
    const auto cook = [&](Countdown& inoutCountdown) {
        Trace.Clear();
        const GenerationCancellation cancellation{[](void* contextOrNull) noexcept {
                                                      Countdown& countdown = *static_cast<Countdown*>(contextOrNull);
                                                      ++countdown.Polls;
                                                      return countdown.Polls > countdown.Allowed;
                                                  },
                                                  &inoutCountdown};
        return TryCookHumanPopulation(Plan, Recipes, Cache, Trace, Accepted, Report, cancellation);
    };
    for (uint32 allowed = 0; allowed < POLLS; ++allowed)
    {
        CAPTURE(allowed);
        Countdown countdown{allowed, 0};
        CHECK(cook(countdown) == GenerationStatus::Cancelled);
        CHECK(countdown.Polls == allowed + 1);
        CHECK(Trace.GetRecords().IsEmpty() == (allowed == 0));
        CHECK(ComputeGenerationDigest(Accepted.Snapshot) == before);
    }
    Countdown countdown{POLLS, 0};
    CHECK(cook(countdown) == GenerationStatus::Success);
    CHECK(countdown.Polls == POLLS);
    CHECK(ComputeGenerationDigest(Accepted.Snapshot) != before);
}

TEST_CASE_METHOD(Market, "Population bounds and duplicate choices reject before execution", "[population]")
{
    StaticArray<HumanPersonRecipe, MAX_HUMAN_PEOPLE + 1> tooMany{};
    CHECK(TryCookHumanPopulation(Plan, tooMany, Cache, Trace, Accepted, Report) == GenerationStatus::CapacityExceeded);
    CHECK(TryCookHumanPopulation(Plan, {nullptr, 1}, Cache, Trace, Accepted, Report) == GenerationStatus::InvalidInput);
    Plan.AssignmentLimit = MAX_HUMAN_ASSIGNMENTS + 1;
    CHECK(Cook(Accepted) == GenerationStatus::InvalidInput);
    Plan.AssignmentLimit = MAX_HUMAN_ASSIGNMENTS;
    Cosmetics[1].Id = Cosmetics[0].Id;
    CHECK(Cook(Accepted) == GenerationStatus::InvalidInput);
    CHECK(Trace.GetRecords().IsEmpty());
    CHECK(Accepted.People.IsEmpty());
}
} // namespace
