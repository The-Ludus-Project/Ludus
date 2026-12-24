// The climate profiles that ship with the engine and the Editor stay readable and within the weather format's limits.
#include <ludus/content/procedural/climate/climate_generation.h>

#include <test_files.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace
{
using namespace ludus::content::procedural;

/// Read one shipped profile file.
[[nodiscard]] ludus::foundation::String ReadShippedProfile(std::string_view name)
{
    constexpr std::string_view DIRECTORY = LUDUS_CLIMATE_PROFILES_DIR "/";
    ludus::foundation::String path;
    REQUIRE(path.TryAppend(DIRECTORY) == ludus::foundation::StringStatus::Ok);
    REQUIRE(path.TryAppend(name) == ludus::foundation::StringStatus::Ok);
    REQUIRE(path.TryAppend(".climateprofile.json") == ludus::foundation::StringStatus::Ok);
    ludus::foundation::String text;
    REQUIRE(ludus::test_support::ReadFile(path.GetView(), text) == true);
    return text;
}

TEST_CASE("Every shipped profile fits the weather format with the default regions", "[content][procedural][climate]")
{
    // Two regions 3 km apart in height exceed what a generated terrain reaches, so ordinary terrain fits as well.
    ClimateZones zones;
    REQUIRE(zones.TryAdd({}) == true);
    REQUIRE(zones[0].Name.TryAssign("Surroundings") == ludus::foundation::StringStatus::Ok);
    zones[0].BoundsWorld = { .MinimumX = -100, .MinimumZ = -100, .MaximumX = 100, .MaximumZ = 100 };
    for (uint32 key = 1; key <= DEFAULT_CLIMATE_REGIONS; ++key)
    {
        ClimateZone zone{};
        zone.Key = key;
        const std::string_view name = key == 1 ? "High ground" : "Shaded ground";
        REQUIRE(zone.Name.TryAssign(name) == ludus::foundation::StringStatus::Ok);
        const ludus::foundation::float64 west = key == 1 ? -80 : 20;
        zone.BoundsWorld = { .MinimumX = west, .MinimumZ = -50, .MaximumX = west + 50, .MaximumZ = 50 };
        zone.FeatherMetres = 10;
        zone.HeightMetres = key == 1 ? 3000 : 0;
        zone.ExposureDeparture = key == 1 ? 0 : -0.5;
        zone.HasTerrainEvidence = true;
        REQUIRE(zones.TryAdd(zone) == true);
    }
    for (const std::string_view name : {"temperate_maritime", "cold_continental", "hot_desert"})
    {
        INFO(name);
        const ludus::foundation::String source = ReadShippedProfile(name);
        ClimateProfile profile{};
        ClimateProfileFailure profileFailure{};
        const ClimateProfileStatus status = TryReadClimateProfile(source.GetView(), profile, profileFailure);
        INFO(profileFailure.Property.GetView() << ": " << profileFailure.Message.View());
        REQUIRE(status == ClimateProfileStatus::Success);
        // The profiles state no source, so their values stay visible as assumptions.
        CHECK(profile.NormalsSource.IsEmpty() == true);
        for (uint32 start = 0; start < profile.Seasons.GetSize(); ++start)
        {
            GeneratedClimate climate{};
            ClimateGenerationFailure failure{};
            const ClimateGenerationStatus generated = TryGenerateClimate(profile,
                                                                         zones,
                                                                         {
                                                                             .TicksPerSecond = 60,
                                                                             .DomainWorld = zones[0].BoundsWorld,
                                                                             .StartSeason = start,
                                                                             .SeasonTicks = 14400,
                                                                             .BlendTicks = 900,
                                                                         },
                                                                         climate,
                                                                         failure);
            INFO(failure.Message.View());
            REQUIRE(generated == ClimateGenerationStatus::Success);
            ludus::foundation::Array<ludus::foundation::uint8> bytes;
            CHECK(TryCookGeneratedClimate(climate, bytes).Status ==
                  ludus::content::weather::ClimateCookStatus::Success);
        }
    }
}
} // namespace
