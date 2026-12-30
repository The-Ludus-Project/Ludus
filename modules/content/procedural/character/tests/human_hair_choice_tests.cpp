// What the neutral adult's hair library offers and how a choice is checked before it is cooked. The geometry each
// choice leads to is covered by human_hair_tests.cpp.

#include "human_test_support.h"

#include <ludus/content/procedural/character/human_hair_choice.h>

#include <ludus/content/content.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <string_view>

namespace ludus::content::procedural::human_test
{
namespace
{
constexpr std::string_view HAIR_LIBRARY = "hair.json";
constexpr std::string_view BOB_RECIPE = "hairstyles/bob.json";
constexpr std::string_view BEARD_RECIPE = "hairstyles/cropped-beard.json";
constexpr std::string_view RECEDING_BOB_RECIPE = "hairstyles/receding-bob.json";
constexpr std::string_view BARE_FACE = R"("facial-hair": {"excluded": true})";

Bytes Read(std::string_view path)
{
    Bytes bytes;
    REQUIRE(ReadFile(".", path, MAX_HUMAN_HAIR_BYTES, bytes) == Status::Ok);
    return bytes;
}

GenerationStatus Check(const Bytes& recipe, HumanHairReport& outReport)
{
    const Bytes library = Read(HAIR_LIBRARY);
    return TryCheckHumanHairRecipe(Borrow(View(library)), Borrow(View(recipe)), outReport);
}

struct ExpectedStyle final
{
    std::string_view Id;
    HumanHairRegion Region = HumanHairRegion::Scalp;
};
} // namespace

TEST_CASE("The hair catalogue lists every choice in authored order", "[hair]")
{
    const Bytes library = Read(HAIR_LIBRARY);
    HumanHairCatalogue catalogue;
    HumanHairReport report;
    REQUIRE(TryReadHumanHairCatalogue(Borrow(View(library)), catalogue, report) == GenerationStatus::Success);
    CHECK(report.Issue == HumanHairIssue::None);

    REQUIRE(catalogue.Hairlines.GetSize() == 2);
    CHECK(catalogue.Hairlines[0].View() == "full");
    CHECK(catalogue.Hairlines[1].View() == "receding");

    constexpr foundation::StaticArray<ExpectedStyle, 8> STYLES{{
        {"cropped", HumanHairRegion::Scalp},
        {"bob", HumanHairRegion::Scalp},
        {"natural-brows", HumanHairRegion::Brows},
        {"fine-brows", HumanHairRegion::Brows},
        {"short-lashes", HumanHairRegion::Lashes},
        {"long-lashes", HumanHairRegion::Lashes},
        {"short-beard", HumanHairRegion::FacialHair},
        {"full-beard", HumanHairRegion::FacialHair},
    }};
    REQUIRE(catalogue.Styles.GetSize() == STYLES.GetSize());
    for (usize i = 0; i < STYLES.GetSize(); ++i)
    {
        CAPTURE(i);
        CHECK(catalogue.Styles[i].Id.View() == STYLES[i].Id);
        CHECK(catalogue.Styles[i].Region == STYLES[i].Region);
        CHECK(catalogue.Styles[i].Revision == 1);
    }

    constexpr foundation::StaticArray<std::string_view, 5> DYES{{"black", "brown", "auburn", "blonde", "grey"}};
    REQUIRE(catalogue.Dyes.GetSize() == DYES.GetSize());
    for (usize i = 0; i < DYES.GetSize(); ++i)
    {
        CHECK(catalogue.Dyes[i].Id.View() == DYES[i]);
        CHECK(catalogue.Dyes[i].Roughness > 0);
    }
}

TEST_CASE("A rejected hair library leaves the catalogue unchanged", "[hair]")
{
    const Bytes library = Read(HAIR_LIBRARY);
    HumanHairCatalogue catalogue;
    HumanHairReport report;
    REQUIRE(TryReadHumanHairCatalogue(Borrow(View(library)), catalogue, report) == GenerationStatus::Success);

    CHECK(TryReadHumanHairCatalogue(Borrow("{}"), catalogue, report) == GenerationStatus::InvalidInput);
    CHECK(report.Issue == HumanHairIssue::InvalidDocument);
    CHECK(report.Document == HumanHairDocument::Library);
    CHECK(catalogue.Styles.GetSize() == 8);

    Bytes oversized;
    REQUIRE(oversized.Resize(MAX_HUMAN_HAIR_BYTES + 1));
    CHECK(TryReadHumanHairCatalogue(Borrow(View(oversized)), catalogue, report) == GenerationStatus::CapacityExceeded);
    CHECK(catalogue.Dyes.GetSize() == 5);
}

TEST_CASE("Compatible hair recipes pass the check", "[hair]")
{
    HumanHairReport report;
    CHECK(Check(Read(BOB_RECIPE), report) == GenerationStatus::Success);
    CHECK(report.Issue == HumanHairIssue::None);
    CHECK(Check(Read(BEARD_RECIPE), report) == GenerationStatus::Success);
    CHECK(report.Issue == HumanHairIssue::None);
}

TEST_CASE("The hair check names the blocking style and repairs only unlocked regions", "[hair]")
{
    const Bytes bob = Read(BOB_RECIPE);
    const Bytes unlockedBeard =
        Replace(View(bob),
                BARE_FACE,
                R"("facial-hair": {"style": "full-beard", "fitRevision": 1, "locked": false, "dye": "auburn"})");
    HumanHairReport report;

    // The bob is locked, so only the beard may change.
    REQUIRE(Check(unlockedBeard, report) == GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanHairIssue::ConflictingStyles);
    CHECK(report.Region == HumanHairRegion::FacialHair);
    CHECK(report.Style.View() == "full-beard");
    CHECK(report.OtherRegion == HumanHairRegion::Scalp);
    CHECK(report.OtherStyle.View() == "bob");
    CHECK(report.RepairStyle.View() == "short-beard");

    const Bytes lockedBeard = Replace(View(unlockedBeard),
                                      R"("full-beard", "fitRevision": 1, "locked": false)",
                                      R"("full-beard", "fitRevision": 1, "locked": true)");
    REQUIRE(Check(lockedBeard, report) == GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanHairIssue::ConflictingStyles);
    CHECK(report.RepairStyle.View().empty() == true);

    const Bytes unlockedBob = Replace(View(lockedBeard),
                                      R"("bob", "fitRevision": 1, "locked": true)",
                                      R"("bob", "fitRevision": 1, "locked": false)");
    REQUIRE(Check(unlockedBob, report) == GenerationStatus::ConstraintFailed);
    CHECK(report.Region == HumanHairRegion::Scalp);
    CHECK(report.OtherStyle.View() == "full-beard");
    CHECK(report.RepairStyle.View() == "cropped");
}

TEST_CASE("The hair check offers a hairline that carries the style", "[hair]")
{
    HumanHairReport report;
    REQUIRE(Check(Read(RECEDING_BOB_RECIPE), report) == GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanHairIssue::IncompatibleHairline);
    CHECK(report.Region == HumanHairRegion::Scalp);
    CHECK(report.Coverage.View() == "temples");
    CHECK(report.RepairHairline.View() == "full");
}

TEST_CASE("The hair check explains names and revisions the library does not have", "[hair]")
{
    const Bytes bob = Read(BOB_RECIPE);
    HumanHairReport report;

    CHECK(Check(Replace(View(bob), R"("style": "bob")", R"("style": "mohawk")"), report) != GenerationStatus::Success);
    CHECK(report.Issue == HumanHairIssue::UnknownStyle);
    CHECK(report.Style.View() == "mohawk");

    CHECK(Check(Replace(View(bob), R"("dye": "black")", R"("dye": "teal")"), report) != GenerationStatus::Success);
    CHECK(report.Issue == HumanHairIssue::UnknownDye);
    CHECK(report.Region == HumanHairRegion::Lashes);
    CHECK(report.Dye.View() == "teal");

    CHECK(Check(Replace(View(bob), R"("hairline": "full")", R"("hairline": "widow")"), report) !=
          GenerationStatus::Success);
    CHECK(report.Issue == HumanHairIssue::UnknownHairline);
    CHECK(report.Hairline.View() == "widow");

    CHECK(Check(Replace(View(bob), R"("bob", "fitRevision": 1)", R"("bob", "fitRevision": 2)"), report) !=
          GenerationStatus::Success);
    CHECK(report.Issue == HumanHairIssue::StaleFit);
    CHECK(report.RepairRevision == 1);
}
} // namespace ludus::content::procedural::human_test
