// LA4 pack manifests and project selections: accepted sources, canonical writing and findings that name the property.
#include <ludus/content/environment_pack/environment_pack.h>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace
{
using namespace ludus::content::environment_pack;
using ludus::foundation::Array;
using ludus::foundation::uint8;

constexpr std::string_view MANIFEST = R"({
  "schema": 1,
  "id": "test.meadow",
  "version": "1.2.3",
  "name": "Test meadow",
  "profiles": ["native-desktop-1080p60", "web-desktop-1080p30"],
  "dependencies": [{"id": "test.ground", "version": "1.0.0"}],
  "definitions": ["biomes/meadow.biome.json"],
  "recipes": [],
  "palette": "meadow.biomepalette.json",
  "lods": [{"mesh": "mesh/a", "levels": [{"mesh": "mesh/b", "distance_metres": 20}]}],
  "materials": [{"mesh": "mesh/a", "material": "material/a"}],
  "climates": [{"id": "mild", "path": "climates/mild.luwth"}],
  "audio": [{"id": "wind", "resource": "sound/wind"}],
  "credits": [
    {
      "id": "ludus",
      "title": "Test meadow",
      "attribution": "The Ludus Project",
      "source": "Authored for this test",
      "license": "MIT",
      "notice": "LICENSE.txt",
      "redistribution": "with_notice"
    },
    {
      "id": "recording",
      "title": "Wind recording",
      "attribution": "A field recordist",
      "source": "https://example.com/wind",
      "license": "CC-BY-4.0",
      "redistribution": "permitted",
      "covers": ["sound/wind", "climate/mild"]
    }
  ]
})";

constexpr std::string_view PROJECT = R"({
  "schema": 1,
  "profile": "native-desktop-1080p60",
  "packs": [{"id": "test.meadow", "version": "1.0.0"}, {"id": "test.coast", "version": "0.3.1"}],
  "palette": "art/overrides.biomepalette.json"
})";

/// MANIFEST or PROJECT with one spelling replaced; the spelling must occur.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the source, then the spelling to replace.
std::string Replace(std::string_view source, std::string_view before, std::string_view after)
{
    std::string text(source);
    const std::string::size_type at = text.find(before);
    REQUIRE(at != std::string::npos);
    return text.replace(at, before.size(), after);
}

/// Read a manifest that must be rejected with one finding whose binding contains a spelling.
void RequireRejected(std::string_view text, PackFindingCode code, std::string_view binding)
{
    EnvironmentPackManifest manifest{};
    PackFindings findings{};
    REQUIRE(TryReadEnvironmentPack(text, manifest, findings) == PackStatus::Rejected);
    REQUIRE(findings.HasBlocking() == true);
    const PackFinding& finding = findings.Items[0];
    INFO(finding.Binding.GetView());
    INFO(finding.Message.View());
    CHECK(finding.Code == code);
    CHECK(finding.Binding.GetView().find(binding) != std::string_view::npos);
    CHECK(finding.Message.View().empty() == false);
    CHECK(finding.Repair.View().empty() == false);
    // A rejected source leaves the output unchanged.
    CHECK(manifest.Id.IsEmpty() == true);
}
} // namespace

TEST_CASE("A pack manifest reads every member", "[environment_pack]")
{
    EnvironmentPackManifest manifest{};
    PackFindings findings{};
    REQUIRE(TryReadEnvironmentPack(MANIFEST, manifest, findings) == PackStatus::Success);
    CHECK(findings.Items.IsEmpty() == true);
    CHECK(manifest.Id.GetView() == "test.meadow");
    CHECK(manifest.Version == PackVersion{ .Major = 1, .Minor = 2, .Patch = 3 });
    CHECK(manifest.Profiles.GetSize() == 2);
    REQUIRE(manifest.Dependencies.GetSize() == 1);
    CHECK(manifest.Dependencies[0].Id.GetView() == "test.ground");
    REQUIRE(manifest.Definitions.GetSize() == 1);
    CHECK(manifest.Palette.View() == "meadow.biomepalette.json");
    REQUIRE(manifest.Lods.GetSize() == 1);
    REQUIRE(manifest.Lods[0].Levels.GetSize() == 1);
    CHECK(manifest.Lods[0].Levels[0].Mesh.View() == "mesh/b");
    REQUIRE(manifest.Materials.GetSize() == 1);
    CHECK(manifest.Materials[0].Material.View() == "material/a");
    REQUIRE(manifest.Climates.GetSize() == 1);
    REQUIRE(manifest.Audio.GetSize() == 1);
    REQUIRE(manifest.Credits.GetSize() == 2);
    CHECK(manifest.Credits[0].Redistribution == PackRedistribution::WithNotice);
    CHECK(manifest.Credits[1].Covers.GetSize() == 2);
}

TEST_CASE("A malformed manifest names the property and a repair", "[environment_pack]")
{
    RequireRejected("{", PackFindingCode::MalformedSource, "");
    RequireRejected(Replace(MANIFEST, "\"schema\": 1", "\"schema\": 2"), PackFindingCode::UnsupportedSchema, "schema");
    RequireRejected(Replace(MANIFEST, "1.2.3", "1.02.3"), PackFindingCode::MalformedSource, "version");
    RequireRejected(Replace(MANIFEST, "1.2.3", "1.2"), PackFindingCode::MalformedSource, "version");
    RequireRejected(Replace(MANIFEST, "\"name\"", "\"nmae\""), PackFindingCode::MalformedSource, "nmae");
    RequireRejected(Replace(MANIFEST, "\"climates/mild.luwth\"", "\"../mild.luwth\""),
                    PackFindingCode::MalformedSource,
                    "climates[0].path");
    RequireRejected(Replace(MANIFEST, "\"permitted\"", "\"free\""),
                    PackFindingCode::MalformedSource,
                    "credits[1].redistribution");
    RequireRejected(Replace(MANIFEST, "      \"notice\": \"LICENSE.txt\",\n", ""),
                    PackFindingCode::MalformedSource,
                    "credits[0].notice");
}

TEST_CASE("A manifest rejects ambiguous identities and credits", "[environment_pack]")
{
    RequireRejected(Replace(MANIFEST, "web-desktop-1080p30", "native-desktop-1080p60"),
                    PackFindingCode::DuplicateIdentifier,
                    "profiles");
    RequireRejected(Replace(MANIFEST, "\"covers\": [\"sound/wind\", \"climate/mild\"]", "\"covers\": []"),
                    PackFindingCode::InvalidValue,
                    "credits");
    RequireRejected(Replace(MANIFEST, "\"climate/mild\"", "\"sound/wind\""),
                    PackFindingCode::DuplicateIdentifier,
                    "sound/wind");
    RequireRejected(Replace(MANIFEST, "\"test.ground\"", "\"test.meadow\""),
                    PackFindingCode::InvalidValue,
                    "dependencies");
}

TEST_CASE("Pack versions follow the compatibility rule", "[environment_pack]")
{
    const PackVersion minimum{ .Major = 1, .Minor = 2, .Patch = 3 };
    CHECK(DoesPackVersionSatisfy(minimum, minimum) == true);
    CHECK(DoesPackVersionSatisfy({ .Major = 1, .Minor = 3, .Patch = 0 }, minimum) == true);
    CHECK(DoesPackVersionSatisfy({ .Major = 1, .Minor = 2, .Patch = 2 }, minimum) == false);
    CHECK(DoesPackVersionSatisfy({ .Major = 2, .Minor = 0, .Patch = 0 }, minimum) == false);
    const PackVersion preview{ .Major = 0, .Minor = 3, .Patch = 1 };
    CHECK(DoesPackVersionSatisfy({ .Major = 0, .Minor = 3, .Patch = 2 }, preview) == true);
    CHECK(DoesPackVersionSatisfy({ .Major = 0, .Minor = 4, .Patch = 0 }, preview) == false);
    const PackVersionText text = FormatPackVersion(minimum);
    CHECK(text.GetView() == "1.2.3");
}

TEST_CASE("A project selection round-trips in canonical order", "[environment_pack]")
{
    EnvironmentProject project{};
    PackFindings findings{};
    REQUIRE(TryReadEnvironmentProject(PROJECT, project, findings) == PackStatus::Success);
    CHECK(project.Packs.GetSize() == 2);
    CHECK(project.Palette.View() == "art/overrides.biomepalette.json");
    Array<uint8> first;
    REQUIRE(TryWriteEnvironmentProject(project, first) == PackStatus::Success);
    const std::string_view text(reinterpret_cast<const char*>(first.GetData()), first.GetSize());
    CHECK(text.find("test.coast") < text.find("test.meadow"));
    CHECK(text.ends_with("}\n") == true);
    EnvironmentProject again{};
    Array<uint8> second;
    REQUIRE(TryReadEnvironmentProject(text, again, findings) == PackStatus::Success);
    REQUIRE(TryWriteEnvironmentProject(again, second) == PackStatus::Success);
    CHECK(first == second);

    REQUIRE(TryReadEnvironmentProject(Replace(PROJECT, "test.coast", "test.meadow"), again, findings) ==
            PackStatus::Rejected);
    CHECK(findings.Items[0].Code == PackFindingCode::DuplicateIdentifier);
}
