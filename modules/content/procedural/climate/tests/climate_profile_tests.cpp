// EG5 climate profile tests: the strict reader, its bounds and the messages that name a property and a next step.
#include <ludus/content/procedural/climate/climate_profile.h>

#include "climate_test_profile.h"

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::content::procedural;
using climate_test::PROFILE_TEXT;
using climate_test::ReplaceText;

TEST_CASE("A climate profile reads its seasons, states and terrain response", "[content][procedural][climate]")
{
    ClimateProfile profile{};
    ClimateProfileFailure failure{};
    REQUIRE(TryReadClimateProfile(PROFILE_TEXT, profile, failure) == ClimateProfileStatus::Success);
    CHECK(failure.Message.View().empty() == true);
    CHECK(profile.Name.GetView() == "Test valley");
    CHECK(profile.NormalsSource.IsEmpty() == true);
    CHECK(profile.TemperaturePerKilometre == -6.5);
    CHECK(profile.TemperaturePerExposure == 6.0);
    REQUIRE(profile.Seasons.GetSize() == 2);
    CHECK(profile.Seasons[0].Name.GetView() == "Winter");
    CHECK(profile.Seasons[0].WindFromDegrees == 0.0);
    REQUIRE(profile.Seasons[0].States.GetSize() == 2);
    CHECK(profile.Seasons[0].States[1].TemperatureCelsius == -8.0);
    CHECK(profile.Seasons[1].States[1].PrecipitationMillimetresPerHour == 10.0);
}

TEST_CASE("A climate profile failure names the property and keeps the output", "[content][procedural][climate]")
{
    struct Case final
    {
        std::string_view Original;
        std::string_view Replacement;
        ClimateProfileStatus Status = ClimateProfileStatus::Success;
        std::string_view Property;
    };
    const Case cases[] = {
        {"\"schema\": 1", "\"schema\": 2", ClimateProfileStatus::UnsupportedSchema, "schema"},
        {"\"Winter\"", "\"\"", ClimateProfileStatus::InvalidValue, "seasons[0].name"},
        {"\"Summer\"", "\"Winter\"", ClimateProfileStatus::InvalidValue, "seasons[1].name"},
        {"\"Snow\"", "\"Cold\"", ClimateProfileStatus::InvalidValue, "seasons[0].states[1].name"},
        {"\"Snow\"",
         "\"A state name that is too long\"",
         ClimateProfileStatus::CapacityExceeded,
         "seasons[0].states[1].name"},
        {"\"share\": 3", "\"share\": 0", ClimateProfileStatus::InvalidValue, "seasons[0].states[0].share"},
        {"\"windFrom\": 0", "\"windFrom\": \"north\"", ClimateProfileStatus::MalformedSource, "seasons[0].windFrom"},
        {"\"windFrom\": 0", "\"windToward\": 0", ClimateProfileStatus::MalformedSource, "seasons[0].windToward"},
        {"\"precipitation\": 10",
         "\"precipitation\": -1",
         ClimateProfileStatus::InvalidValue,
         "seasons[1].states[1].precipitation"},
        {"\"schema\": 1", "\"schema\" 1", ClimateProfileStatus::MalformedSource, ""},
    };
    for (const Case& item : cases)
    {
        INFO(item.Replacement);
        const climate_test::ProfileText text = ReplaceText(PROFILE_TEXT, item.Original, item.Replacement);
        ClimateProfile profile{};
        REQUIRE(profile.Name.TryAssign("kept") == ludus::foundation::StringStatus::Ok);
        ClimateProfileFailure failure{};
        CHECK(TryReadClimateProfile(text.GetView(), profile, failure) == item.Status);
        CHECK(failure.Property.GetView() == item.Property);
        CHECK(failure.Message.View().empty() == false);
        CHECK(failure.Repair.View().empty() == false);
        CHECK(profile.Name.GetView() == "kept");
    }
}
} // namespace
