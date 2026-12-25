// Ambience zone coverage, time and weather responses, checks that name the zone to repair, and the JSON form.
#include <ludus/content/ambience/ambience_zones.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <string_view>

namespace
{
using namespace ludus::content::ambience;
using namespace ludus::foundation;
using Catch::Matchers::WithinAbs;

constexpr float64 TOLERANCE = 1.0e-5;

template <usize CAPACITY>
void Assign(StaticString<CAPACITY>& outText, std::string_view text)
{
    REQUIRE(outText.TryAssign(text) == StringStatus::Ok);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the zone, then the cue it plays.
AmbienceZone MakeBoxZone(std::string_view zoneId, std::string_view cue)
{
    AmbienceZone zone;
    Assign(zone.Id, zoneId);
    Assign(zone.Name, zoneId);
    REQUIRE(zone.Cue.Set(cue) == true);
    zone.Box = { .MinimumWorld = {-5, 0, -5}, .MaximumWorld = {5, 4, 5}, .FadeMetres = 2 };
    return zone;
}

AmbienceZone MakeGridZone()
{
    AmbienceZone zone = MakeBoxZone("biome.forest", "music/forest");
    zone.Origin = AmbienceZoneOrigin::Biome;
    zone.Shape = AmbienceShapeKind::Grid;
    zone.Grid.OriginXWorld = 100;
    zone.Grid.OriginZWorld = -20;
    zone.Grid.SpacingXMetres = 10;
    zone.Grid.SpacingZMetres = 20;
    zone.Grid.Columns = 3;
    zone.Grid.Rows = 2;
    for (const uint8 coverage : {uint8{255}, uint8{0}, uint8{51}, uint8{255}, uint8{0}, uint8{51}})
    {
        REQUIRE(zone.Grid.Coverage.TryAdd(coverage) == true);
    }
    return zone;
}

AmbienceZones MakeZones()
{
    AmbienceZones zones;
    AmbienceZone forest = MakeGridZone();
    forest.Gain = 0.3;
    forest.SetOverridden(AmbienceZoneProperty::Cue, true);
    forest.SetOverridden(AmbienceZoneProperty::Gain, true);
    forest.Hours = { .IsEnabled = true, .StartHour = 20, .EndHour = 5, .FadeHours = 1.5 };
    REQUIRE(zones.Zones.TryAdd(Move(forest)) == true);
    AmbienceZone shelter = MakeBoxZone("author.1", "music/room");
    shelter.IsSilence = true;
    shelter.Priority = 50;
    shelter.Transmission = 0.1;
    shelter.Weather =
    {
        .IsEnabled = true,
        .Channel = AmbienceWeatherChannel::Wind,
        .From = 2,
        .To = 12,
    };
    REQUIRE(zones.Zones.TryAdd(Move(shelter)) == true);
    AmbienceZone unbound = MakeBoxZone("author.2", "");
    REQUIRE(zones.Zones.TryAdd(Move(unbound)) == true);
    zones.Generation.IsPresent = true;
    Assign(zones.Generation.Terrain, "terrain-key");
    Assign(zones.Generation.Recipe, "biomes/\xEC\x88\xB2.biomerecipe.json");
    zones.Generation.WaterReachMetres = 12.5;
    AmbienceZoneId removed;
    Assign(removed, "biome.desert");
    REQUIRE(zones.Generation.Removed.TryAdd(removed) == true);
    return zones;
}

std::string_view ViewText(const Array<uint8>& bytes)
{
    return {reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()};
}

AmbienceDiagnostic Diagnose(const AmbienceZones& zones)
{
    AmbienceDiagnostic diagnostic{};
    CHECK(ValidateAmbienceZones(zones, diagnostic) == AmbienceStatus::Invalid);
    CHECK(diagnostic.Message.Length > 0);
    CHECK(diagnostic.Repair.Length > 0);
    return diagnostic;
}
} // namespace

TEST_CASE("Box coverage is complete inside and fades out over its distance", "[content][ambience]")
{
    AmbienceZone zone = MakeBoxZone("author.1", "music/room");
    CHECK(SampleAmbienceCoverage(zone, {0, 2, 0}) == 1);
    CHECK(SampleAmbienceCoverage(zone, {5, 4, 5}) == 1);
    CHECK_THAT(SampleAmbienceCoverage(zone, {6, 2, 0}), WithinAbs(0.5, TOLERANCE));
    CHECK_THAT(SampleAmbienceCoverage(zone, {0, 5, 0}), WithinAbs(0.5, TOLERANCE));
    CHECK(SampleAmbienceCoverage(zone, {7, 2, 0}) == 0);
    CHECK(SampleAmbienceCoverage(zone, {6.5, 2, 6.5}) == 0);
    zone.Box.FadeMetres = 0;
    CHECK(SampleAmbienceCoverage(zone, {5.001, 2, 0}) == 0);
    const float64 zero = 0;
    CHECK(SampleAmbienceCoverage(zone, {zero / zero, 2, 0}) == 0);
}

TEST_CASE("Grid coverage interpolates, ignores height and fades out over one spacing", "[content][ambience]")
{
    const AmbienceZone zone = MakeGridZone();
    CHECK(SampleAmbienceCoverage(zone, {100, 500, -20}) == 1);
    CHECK_THAT(SampleAmbienceCoverage(zone, {105, 0, -10}), WithinAbs(0.5, TOLERANCE));
    CHECK_THAT(SampleAmbienceCoverage(zone, {120, 0, 0}), WithinAbs(0.2, TOLERANCE));
    CHECK_THAT(SampleAmbienceCoverage(zone, {95, 0, -20}), WithinAbs(0.5, TOLERANCE));
    CHECK_THAT(SampleAmbienceCoverage(zone, {100, 0, 10}), WithinAbs(0.5, TOLERANCE));
    CHECK(SampleAmbienceCoverage(zone, {90, 0, -20}) == 0);
    CHECK(SampleAmbienceCoverage(zone, {130, 0, -20}) == 0);
    AmbienceZone empty = MakeBoxZone("biome.none", "");
    empty.Shape = AmbienceShapeKind::Grid;
    CHECK(SampleAmbienceCoverage(empty, {0, 0, 0}) == 0);
}

TEST_CASE("Day and night responses that share their hours always add up to one", "[content][ambience]")
{
    const AmbienceHours day{ .IsEnabled = true, .StartHour = 6, .EndHour = 20, .FadeHours = 2 };
    const AmbienceHours night{ .IsEnabled = true, .StartHour = 20, .EndHour = 6, .FadeHours = 2 };
    for (uint32 quarter = 0; quarter < 96; ++quarter)
    {
        const float64 hour = static_cast<float64>(quarter) / 4;
        INFO("hour " << hour);
        CHECK_THAT(SampleAmbienceHours(day, hour) + SampleAmbienceHours(night, hour), WithinAbs(1, TOLERANCE));
    }
    CHECK(SampleAmbienceHours(day, 12) == 1);
    CHECK(SampleAmbienceHours(day, 0) == 0);
    CHECK_THAT(SampleAmbienceHours(day, 6), WithinAbs(0.5, TOLERANCE));
    CHECK(SampleAmbienceHours(night, 23.5) == 1);
    CHECK(SampleAmbienceHours(night, 1) == 1);
    CHECK(SampleAmbienceHours({}, 3) == 1);
    CHECK(SampleAmbienceHours({ .IsEnabled = true, .StartHour = 8, .EndHour = 9, .FadeHours = 0 }, 8) == 1);
    CHECK(SampleAmbienceHours({ .IsEnabled = true, .StartHour = 8, .EndHour = 9, .FadeHours = 0 }, 9) == 0);
}

TEST_CASE("The solar hour follows J2000 noon and longitude", "[content][ambience]")
{
    CHECK_THAT(ComputeAmbienceSolarHour(0, 0), WithinAbs(12, TOLERANCE));
    CHECK_THAT(ComputeAmbienceSolarHour(0.25, 0), WithinAbs(18, TOLERANCE));
    CHECK_THAT(ComputeAmbienceSolarHour(0, 90), WithinAbs(18, TOLERANCE));
    CHECK_THAT(ComputeAmbienceSolarHour(-10, -180), WithinAbs(0, TOLERANCE));
    CHECK_THAT(ComputeAmbienceSolarHour(9000.75, 127), WithinAbs(14.4666667, 1.0e-3));
}

TEST_CASE("Weather raises or lowers a zone", "[content][ambience]")
{
    AmbienceWeather rain{ .IsEnabled = true, .Channel = AmbienceWeatherChannel::Precipitation, .From = 0.2, .To = 0.6 };
    CHECK(SampleAmbienceWeather(rain, { .Precipitation = 0.1 }) == 0);
    CHECK_THAT(SampleAmbienceWeather(rain, { .Precipitation = 0.4 }), WithinAbs(0.5, TOLERANCE));
    CHECK(SampleAmbienceWeather(rain, { .Precipitation = 1 }) == 1);
    const AmbienceWeather birds{ .IsEnabled = true, .Channel = AmbienceWeatherChannel::Wind, .From = 10, .To = 2 };
    CHECK(SampleAmbienceWeather(birds, { .WindSpeed = 0 }) == 1);
    CHECK(SampleAmbienceWeather(birds, { .WindSpeed = 15 }) == 0);
    CHECK(SampleAmbienceWeather({}, { .WindSpeed = 15 }) == 1);
}

TEST_CASE("Zones survive a round trip with equal bytes", "[content][ambience]")
{
    const AmbienceZones zones = MakeZones();
    Array<uint8> bytes;
    REQUIRE(TryWriteAmbienceZones(zones, AmbienceDocumentKind::Authored, bytes) == AmbienceStatus::Success);
    AmbienceZones read;
    AmbienceDiagnostic diagnostic{};
    REQUIRE(TryParseAmbienceZones(ViewText(bytes), read, diagnostic) == AmbienceStatus::Success);
    REQUIRE(read.Zones.GetSize() == 3);
    CHECK(read.Zones[0].IsOverridden(AmbienceZoneProperty::Gain) == true);
    CHECK(read.Zones[0].IsOverridden(AmbienceZoneProperty::Fade) == false);
    CHECK(read.Zones[0].Gain == 0.3);
    CHECK(read.Zones[0].Hours.StartHour == 20);
    CHECK(read.Zones[0].Grid.Coverage == zones.Zones[0].Grid.Coverage);
    CHECK(read.Zones[1].Weather.Channel == AmbienceWeatherChannel::Wind);
    CHECK(read.Generation.Recipe.GetView() == zones.Generation.Recipe.GetView());
    CHECK(read.Generation.Removed.GetSize() == 1);
    Array<uint8> again;
    REQUIRE(TryWriteAmbienceZones(read, AmbienceDocumentKind::Authored, again) == AmbienceStatus::Success);
    CHECK(again == bytes);
}

TEST_CASE("A prepared document keeps only what is heard", "[content][ambience]")
{
    Array<uint8> bytes;
    REQUIRE(TryWriteAmbienceZones(MakeZones(), AmbienceDocumentKind::Prepared, bytes) == AmbienceStatus::Success);
    AmbienceZones read;
    AmbienceDiagnostic diagnostic{};
    REQUIRE(TryParseAmbienceZones(ViewText(bytes), read, diagnostic) == AmbienceStatus::Success);
    REQUIRE(read.Zones.GetSize() == 2);
    CHECK(read.Zones[0].Overrides == 0);
    CHECK(read.Zones[1].IsSilence == true);
    CHECK(read.Zones[1].Cue.Length == 0);
    CHECK(read.Generation.IsPresent == false);
}

TEST_CASE("Checks name the zone and field to repair", "[content][ambience]")
{
    AmbienceZones zones = MakeZones();
    AmbienceDiagnostic diagnostic{};
    REQUIRE(ValidateAmbienceZones(zones, diagnostic) == AmbienceStatus::Success);
    CHECK(diagnostic.Message.Length == 0);

    SECTION("gain")
    {
        zones.Zones[1].Gain = 1.5;
        diagnostic = Diagnose(zones);
        CHECK(diagnostic.ZoneIndex == 1);
        CHECK(diagnostic.Zone.GetView() == "author.1");
        CHECK(diagnostic.Property == AmbienceZoneProperty::Gain);
    }
    SECTION("a fade that would click")
    {
        zones.Zones[1].FadeMilliseconds = MIN_AMBIENCE_ZONE_FADE_MILLISECONDS - 1;
        CHECK(Diagnose(zones).Property == AmbienceZoneProperty::Fade);
    }
    SECTION("cue")
    {
        REQUIRE(zones.Zones[2].Cue.Set("Not A Cue") == true);
        diagnostic = Diagnose(zones);
        CHECK(diagnostic.ZoneIndex == 2);
        CHECK(diagnostic.Property == AmbienceZoneProperty::Cue);
    }
    SECTION("hours")
    {
        zones.Zones[0].Hours.EndHour = zones.Zones[0].Hours.StartHour;
        CHECK(Diagnose(zones).Property == AmbienceZoneProperty::Hours);
        zones.Zones[0].Hours = { .IsEnabled = true, .StartHour = 8, .EndHour = 9, .FadeHours = 1.5 };
        CHECK(Diagnose(zones).Property == AmbienceZoneProperty::Hours);
    }
    SECTION("weather")
    {
        zones.Zones[1].Weather.To = zones.Zones[1].Weather.From;
        CHECK(Diagnose(zones).Property == AmbienceZoneProperty::Weather);
    }
    SECTION("shape")
    {
        zones.Zones[1].Box.MaximumWorld.Y = zones.Zones[1].Box.MinimumWorld.Y;
        CHECK(Diagnose(zones).Property == AmbienceZoneProperty::Shape);
        zones.Zones[1].Box.MaximumWorld.Y = 4;
        zones.Zones[0].Grid.Columns = 4;
        CHECK(Diagnose(zones).ZoneIndex == 0);
    }
    SECTION("duplicate IDs")
    {
        zones.Zones[2].Id = zones.Zones[1].Id;
        CHECK(Diagnose(zones).ZoneIndex == 2);
    }
    SECTION("cue budget")
    {
        for (usize i = zones.Zones.GetSize(); i <= MAX_AMBIENCE_CUES + 1; ++i)
        {
            const char letter = static_cast<char>('a' + static_cast<char>(i));
            AmbienceZone zone = MakeBoxZone(std::string_view(&letter, 1), std::string_view(&letter, 1));
            REQUIRE(zones.Zones.TryAdd(Move(zone)) == true);
        }
        diagnostic = Diagnose(zones);
        CHECK(diagnostic.Property == AmbienceZoneProperty::Cue);
        CHECK(diagnostic.ZoneIndex == MAX_AMBIENCE_CUES + 1);
    }
}

TEST_CASE("Malformed documents leave the previous zones and name the zone", "[content][ambience]")
{
    AmbienceZones zones = MakeZones();
    AmbienceDiagnostic diagnostic{};
    CHECK(TryParseAmbienceZones("{", zones, diagnostic) == AmbienceStatus::Invalid);
    CHECK(TryParseAmbienceZones(R"({"schema":2,"zones":[],"generation":null})", zones, diagnostic) ==
          AmbienceStatus::Invalid);
    CHECK(TryParseAmbienceZones(R"({"schema":1,"zones":[],"generation":null,"extra":1})", zones, diagnostic) ==
          AmbienceStatus::Invalid);
    constexpr std::string_view BAD_COVERAGE =
        R"({"schema":1,"zones":[{"id":"water","name":"Water","origin":"water","overrides":[],"enabled":true,)"
        R"("silence":false,"cue":"","gain":1,"priority":0,"fadeMilliseconds":2000,"transmission":0,"hours":null,)"
        R"("weather":null,"shape":{"grid":{"originX":0,"originZ":0,"spacingX":1,"spacingZ":1,"columns":2,"rows":2,)"
        R"("coverage":["00FF","00ff"]}}}],"generation":null})";
    CHECK(TryParseAmbienceZones(BAD_COVERAGE, zones, diagnostic) == AmbienceStatus::Invalid);
    CHECK(diagnostic.Zone.GetView() == "water");
    CHECK(diagnostic.Property == AmbienceZoneProperty::Shape);
    CHECK(diagnostic.Repair.Length > 0);
    CHECK(zones.Zones.GetSize() == 3);
}

TEST_CASE("The largest grid stays inside the string limit of a World document", "[content][ambience]")
{
    // The Editor's World reader accepts strings of up to 2048 bytes.
    constexpr usize WORLD_STRING_BYTES = 2048;
    AmbienceZones zones;
    AmbienceZone zone;
    REQUIRE(zone.Id.TryAssign("water") == StringStatus::Ok);
    REQUIRE(zone.Name.TryAssign("Water") == StringStatus::Ok);
    zone.Origin = AmbienceZoneOrigin::Water;
    zone.Shape = AmbienceShapeKind::Grid;
    zone.Grid.Columns = MAX_AMBIENCE_GRID_SAMPLES;
    zone.Grid.Rows = MAX_AMBIENCE_GRID_SAMPLES;
    REQUIRE(zone.Grid.Coverage.TryResize(usize{MAX_AMBIENCE_GRID_SAMPLES} * MAX_AMBIENCE_GRID_SAMPLES, 128) == true);
    REQUIRE(zones.Zones.TryAdd(Move(zone)) == true);
    Array<uint8> bytes;
    REQUIRE(TryWriteAmbienceZones(zones, AmbienceDocumentKind::Authored, bytes) == AmbienceStatus::Success);
    parsing::JsonLimits limits{};
    limits.MaxStringBytes = WORLD_STRING_BYTES;
    parsing::JsonDocument document;
    parsing::ParseError error;
    CHECK(document.Read({reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()}, error, limits) ==
          parsing::ParseStatus::Ok);
}
