// WB14 construction kit sources, merged-kit rules, placement and the World document.
#include <ludus/content/environment_pack/construction_kit.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace
{
using namespace ludus::content::environment_pack;
using Catch::Approx;
using ludus::foundation::Array;
using ludus::foundation::float64;
using ludus::foundation::uint8;
using ludus::foundation::usize;
using ludus::foundation::math::Vector3d;

constexpr float64 TOLERANCE_METRES = 1.0e-9;

/// A two-lane kit: a road that can rise, a path, an adapter between them, and a road variant that nobody can cross.
constexpr std::string_view KIT = R"({
  "schema": 1,
  "id": "test",
  "connectors": [
    {"id": "road", "width_metres": 6, "clear_height_metres": 4.5},
    {"id": "path", "width_metres": 2, "clear_height_metres": 2.5}
  ],
  "surfaces": [
    {"id": "stone", "material": "material/00000000-0000-4000-8000-000000000001"},
    {"id": "grass", "material": "material/00000000-0000-4000-8000-000000000002"}
  ],
  "pieces": [
    {
      "id": "road", "name": "Road", "role": "street",
      "bounds": {"minimum": [-3, -1, -4], "maximum": [3, 0, 4]},
      "grade_percent": {"minimum": -10, "maximum": 10},
      "styles": ["valley", "stone"],
      "access": [0, 0, 0],
      "sockets": [
        {"id": "start", "connector": "road", "position": [0, 0, 4], "facing_degrees": 0},
        {"id": "end", "connector": "road", "position": [0, 0, -4], "facing_degrees": 180}
      ],
      "parts": [
        {"mesh": "mesh/00000000-0000-4000-8000-000000000003", "surface": "stone", "collision": "solid"},
        {"mesh": "mesh/00000000-0000-4000-8000-000000000004", "surface": "grass", "collision": "none"}
      ]
    },
    {
      "id": "road.abandoned", "name": "Broken road", "role": "street",
      "bounds": {"minimum": [-3, -1, -4], "maximum": [3, 0, 4]},
      "grade_percent": {"minimum": -10, "maximum": 10},
      "condition": "abandoned", "variant_of": "road",
      "sockets": [
        {"id": "start", "connector": "road", "position": [0, 0, 4], "facing_degrees": 0},
        {"id": "end", "connector": "road", "position": [0, 0, -4], "facing_degrees": 180}
      ],
      "parts": [{"mesh": "mesh/00000000-0000-4000-8000-000000000005", "surface": "stone", "collision": "solid"}]
    },
    {
      "id": "bend", "name": "Bend", "role": "street",
      "bounds": {"minimum": [-3, -1, -3], "maximum": [6, 0, 6]},
      "access": [1.75, 0, 1.75],
      "sockets": [
        {"id": "start", "connector": "road", "position": [0, 0, 6], "facing_degrees": 0},
        {"id": "end", "connector": "road", "position": [6, 0, 0], "facing_degrees": 90}
      ],
      "parts": [{"mesh": "mesh/00000000-0000-4000-8000-000000000006", "surface": "stone", "collision": "solid"}]
    },
    {
      "id": "path", "name": "Path", "role": "trail",
      "bounds": {"minimum": [-1, -1, -2], "maximum": [1, 0, 2]},
      "access": [0, 0, 0],
      "sockets": [
        {"id": "start", "connector": "path", "position": [0, 0, 2], "facing_degrees": 0},
        {"id": "end", "connector": "path", "position": [0, 0, -2], "facing_degrees": 180}
      ],
      "parts": [{"mesh": "mesh/00000000-0000-4000-8000-000000000007", "surface": "grass", "collision": "solid"}]
    }
  ]
})";

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the old text, then the new.
std::string Replace(std::string_view source, std::string_view before, std::string_view after)
{
    std::string text(source);
    const std::string::size_type at = text.find(before);
    INFO(before);
    REQUIRE(at != std::string::npos);
    return text.replace(at, before.size(), after);
}

ConstructionKit ReadKit(std::string_view text)
{
    ConstructionKit kit{};
    PackFindings findings{};
    const PackStatus status = TryReadConstructionKit(text, kit, findings);
    if (findings.Items.IsEmpty() == false)
    {
        UNSCOPED_INFO(findings.Items[0].Binding.GetView());
        UNSCOPED_INFO(findings.Items[0].Message.View());
    }
    REQUIRE(status == PackStatus::Success);
    REQUIRE(ValidateConstructionKit(kit, findings) == PackStatus::Success);
    return kit;
}

KitAssembly ReadAssembly(std::string_view placements, std::string_view rest = {})
{
    const std::string text = R"({"schema": 1, "id": "sample", "name": "Sample", "placements": [)" +
                             std::string(placements) + "]" + std::string(rest) + "}";
    KitAssembly assembly{};
    PackFindings findings{};
    const PackStatus status = TryReadKitAssembly(text, assembly, findings);
    if (findings.Items.IsEmpty() == false)
    {
        UNSCOPED_INFO(findings.Items[0].Binding.GetView());
        UNSCOPED_INFO(findings.Items[0].Message.View());
    }
    REQUIRE(status == PackStatus::Success);
    return assembly;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the binding, then the message text.
void RequireFinding(const PackFindings& findings, PackFindingCode code, std::string_view binding, std::string_view text)
{
    REQUIRE(findings.Items.GetSize() == 1);
    const PackFinding& finding = findings.Items[0];
    INFO(finding.Binding.GetView());
    INFO(finding.Message.View());
    INFO(finding.Repair.View());
    CHECK(finding.Code == code);
    CHECK(finding.Binding.GetView() == binding);
    CHECK(finding.Message.View().find(text) != std::string_view::npos);
    CHECK(finding.Repair.View().empty() == false);
}

void CheckNear(const Vector3d& actual, const Vector3d& expected)
{
    CHECK(actual.X == Approx(expected.X).margin(TOLERANCE_METRES));
    CHECK(actual.Y == Approx(expected.Y).margin(TOLERANCE_METRES));
    CHECK(actual.Z == Approx(expected.Z).margin(TOLERANCE_METRES));
}

/// Two road pieces: the first rises by 10 percent, the second joins its upper end.
constexpr std::string_view RISE = R"(
    {"id": "low", "piece": "road", "position": [0, 0, 0], "grade_percent": 10},
    {"id": "high", "piece": "road", "socket": "start", "to": {"placement": "low", "socket": "end"}})";
} // namespace

TEST_CASE("A construction kit round-trips in canonical order", "[environment_pack][construction_kit]")
{
    const ConstructionKit kit = ReadKit(KIT);
    REQUIRE(kit.Pieces.GetSize() == 4);
    CHECK(kit.Pieces[0].MaximumGradePercent == 10);
    CHECK(kit.Pieces[0].Parts[0].IsSolid == true);
    CHECK(kit.Pieces[0].Parts[1].IsSolid == false);
    CHECK(kit.Pieces[1].Condition == KitCondition::Abandoned);
    CHECK(kit.Pieces[1].HasAccess == false);

    Array<uint8> first;
    REQUIRE(TryWriteConstructionKit(kit, first) == PackStatus::Success);
    const std::string_view text(reinterpret_cast<const char*>(first.GetData()), first.GetSize());
    // Definitions are ordered by ID, whatever the source order.
    CHECK(text.find("\"id\": \"bend\"") < text.find("\"id\": \"path\",\n      \"name\""));
    Array<uint8> second;
    REQUIRE(TryWriteConstructionKit(ReadKit(text), second) == PackStatus::Success);
    CHECK((first == second) == true);
}

TEST_CASE("A malformed kit names the property and a repair", "[environment_pack][construction_kit]")
{
    struct Case final
    {
        std::string_view Before;
        std::string_view After;
        PackFindingCode Code;
        std::string_view Binding;
    };
    const Case cases[] = {
        {R"("width_metres": 6)", R"("width_metres": 0)", PackFindingCode::InvalidValue, "connectors[0].width_metres"},
        {R"("minimum": [-3, -1, -4])", R"("minimum": [4, -1, -4])", PackFindingCode::InvalidValue, "pieces[0].bounds"},
        {R"("minimum": -10)", R"("minimum": 5)", PackFindingCode::InvalidValue, "pieces[0].grade_percent.minimum"},
        {R"("collision": "none")",
         R"("collision": "soft")",
         PackFindingCode::MalformedSource,
         "pieces[0].parts[1].collision"},
        {R"("condition": "abandoned", )", "", PackFindingCode::InvalidValue, "pieces[1].condition"},
        {R"("position": [0, 0, 4])",
         R"("position": [0, 0])",
         PackFindingCode::InvalidValue,
         "pieces[0].sockets[0].position"},
        {R"("id": "end", "connector": "road")",
         R"("id": "start", "connector": "road")",
         PackFindingCode::DuplicateIdentifier,
         "pieces[0].sockets[1]"},
        {R"("role": "street",)",
         R"("role": "street", "price": 3,)",
         PackFindingCode::MalformedSource,
         "pieces[0].price"},
    };
    for (const Case& test : cases)
    {
        INFO(test.After);
        ConstructionKit kit{};
        PackFindings findings{};
        CHECK(TryReadConstructionKit(Replace(KIT, test.Before, test.After), kit, findings) == PackStatus::Rejected);
        CHECK(kit.Pieces.IsEmpty() == true);
        REQUIRE(findings.Items.IsEmpty() == false);
        CHECK(findings.Items[0].Code == test.Code);
        CHECK(findings.Items[0].Binding.GetView() == test.Binding);
        CHECK(findings.Items[0].Repair.View().empty() == false);
    }
}

TEST_CASE("A merged kit resolves its references and keeps variant sockets", "[environment_pack][construction_kit]")
{
    PackFindings findings{};
    ConstructionKit kit = ReadKit(KIT);
    SECTION("a surface that no file defines")
    {
        REQUIRE(kit.Pieces[3].Parts[0].Surface.TryAssign("slate") == ludus::foundation::StringStatus::Ok);
        CHECK(ValidateConstructionKit(kit, findings) == PackStatus::Rejected);
        RequireFinding(findings, PackFindingCode::MissingReference, "pieces[path].parts", "no surface 'slate'");
    }
    SECTION("a variant with another connector")
    {
        REQUIRE(kit.Pieces[1].Sockets[1].Connector.TryAssign("path") == ludus::foundation::StringStatus::Ok);
        CHECK(ValidateConstructionKit(kit, findings) == PackStatus::Rejected);
        RequireFinding(findings,
                       PackFindingCode::IncompatibleConnector,
                       "pieces[road.abandoned].sockets[end]",
                       "'road' needs 'road' at (0, 0, -4) facing 180");
    }
    SECTION("a variant with a narrower grade range")
    {
        kit.Pieces[1].MaximumGradePercent = 5;
        CHECK(ValidateConstructionKit(kit, findings) == PackStatus::Rejected);
        RequireFinding(findings, PackFindingCode::InvalidValue, "pieces[road.abandoned].grade_percent", "every grade");
    }
    SECTION("two variants for one condition")
    {
        KitPiece copy = kit.Pieces[1];
        REQUIRE(copy.Id.TryAssign("road.broken") == ludus::foundation::StringStatus::Ok);
        REQUIRE(kit.Pieces.TryAdd(copy) == true);
        CHECK(ValidateConstructionKit(kit, findings) == PackStatus::Rejected);
        RequireFinding(findings, PackFindingCode::DuplicateIdentifier, "pieces[road.broken]", "'road.abandoned'");
    }
}

TEST_CASE("Attached pieces meet socket to socket at any yaw and grade", "[environment_pack][construction_kit]")
{
    const ConstructionKit kit = ReadKit(KIT);
    PackFindings findings{};
    KitLayout layout{};
    REQUIRE(PlaceKitAssembly(kit, ReadAssembly(RISE, R"(, "route": ["low", "high"])"), layout, findings) ==
            PackStatus::Success);
    REQUIRE(layout.Pieces.GetSize() == 2);
    // The lower piece rises 0.4 m towards its -Z end; the level piece continues from there.
    CheckNear(layout.Pieces[1].PositionWorld, {0, 0.4, -8});
    REQUIRE(layout.Walk.GetSize() == 3);
    CheckNear(layout.Walk[1], {0, 0.4, -4});
    CheckNear(layout.Walk[2], {0, 0.4, -8});

    // Four bends close a ring; the joint verifies it.
    constexpr std::string_view RING = R"(
        {"id": "a", "piece": "bend", "position": [2, 1, 3], "yaw_degrees": 30},
        {"id": "b", "piece": "bend", "socket": "start", "to": {"placement": "a", "socket": "end"}},
        {"id": "c", "piece": "bend", "socket": "start", "to": {"placement": "b", "socket": "end"}},
        {"id": "d", "piece": "bend", "socket": "start", "to": {"placement": "c", "socket": "end"}})";
    constexpr std::string_view CLOSED =
        R"(, "joints": [{"from": {"placement": "d", "socket": "end"}, "to": {"placement": "a", "socket": "start"}}])";
    REQUIRE(PlaceKitAssembly(kit, ReadAssembly(RING, CLOSED), layout, findings) == PackStatus::Success);
    CHECK(layout.Pieces[3].YawDegrees == Approx(120));
}

TEST_CASE("Placement chooses variants and keeps routes off impassable pieces", "[environment_pack][construction_kit]")
{
    const ConstructionKit kit = ReadKit(KIT);
    PackFindings findings{};
    KitLayout layout{};
    KitAssembly assembly = ReadAssembly(RISE, R"(, "condition": "abandoned")");
    assembly.Placements[1].HasCondition = true;
    REQUIRE(PlaceKitAssembly(kit, assembly, layout, findings) == PackStatus::Success);
    CHECK(kit.Pieces[layout.Pieces[0].Piece].Id.GetView() == "road.abandoned");
    CHECK(kit.Pieces[layout.Pieces[1].Piece].Id.GetView() == "road");

    const KitAssembly blocked = ReadAssembly(RISE, R"(, "condition": "abandoned", "route": ["low", "high"])");
    CHECK(PlaceKitAssembly(kit, blocked, layout, findings) == PackStatus::Rejected);
    RequireFinding(findings, PackFindingCode::InvalidValue, "route[0]", "'road.abandoned' has no access point");
    CHECK(layout.Pieces.GetSize() == 2);

    const KitAssembly missing =
        ReadAssembly(R"({"id": "path", "piece": "path", "position": [0, 0, 0], "condition": "worn"})");
    CHECK(PlaceKitAssembly(kit, missing, layout, findings) == PackStatus::Rejected);
    RequireFinding(findings, PackFindingCode::MissingReference, "placements[path].condition", "no worn variant");
}

TEST_CASE("An assembly that does not fit names both sockets and a repair", "[environment_pack][construction_kit]")
{
    const ConstructionKit kit = ReadKit(KIT);
    PackFindings findings{};
    KitLayout layout{};
    const auto reject = [&](std::string_view placements, std::string_view rest = {}) {
        CHECK(PlaceKitAssembly(kit, ReadAssembly(placements, rest), layout, findings) == PackStatus::Rejected);
        CHECK(layout.Pieces.IsEmpty() == true);
    };
    SECTION("an incompatible connector")
    {
        reject(R"({"id": "road", "piece": "road", "position": [0, 0, 0]},
                  {"id": "path", "piece": "path", "socket": "start", "to": {"placement": "road", "socket": "end"}},
                  {"id": "next", "piece": "path", "socket": "start", "to": {"placement": "path", "socket": "end"}})");
        // The piece attached to the rejected one adds no second finding.
        RequireFinding(findings,
                       PackFindingCode::IncompatibleConnector,
                       "placements[path]",
                       "'path' socket 'start' is path (2 x 2.5 m); 'road' socket 'end' is road (6 x 4.5 m)");
        CHECK(findings.Items[0].Repair.View().find("add a piece with both") != std::string_view::npos);
    }
    SECTION("an adapter in the kit")
    {
        ConstructionKit adapted = kit;
        KitPiece adapter = kit.Pieces[3];
        REQUIRE(adapter.Id.TryAssign("road-to-path") == ludus::foundation::StringStatus::Ok);
        REQUIRE(adapter.Sockets[0].Connector.TryAssign("road") == ludus::foundation::StringStatus::Ok);
        REQUIRE(adapted.Pieces.TryAdd(adapter) == true);
        const KitAssembly assembly = ReadAssembly(
            R"({"id": "road", "piece": "road", "position": [0, 0, 0]},
               {"id": "path", "piece": "path", "socket": "start", "to": {"placement": "road", "socket": "end"}})");
        CHECK(PlaceKitAssembly(adapted, assembly, layout, findings) == PackStatus::Rejected);
        REQUIRE(findings.Items.GetSize() == 1);
        CHECK(findings.Items[0].Repair.View().find("'road-to-path'") != std::string_view::npos);
    }
    SECTION("a grade beyond the piece's range")
    {
        reject(R"({"id": "steep", "piece": "road", "position": [0, 0, 0], "grade_percent": 12.5})");
        RequireFinding(findings,
                       PackFindingCode::InvalidValue,
                       "placements[steep].grade_percent",
                       "-10% to 10%, not 12.5%");
    }
    SECTION("a crossing that misses the far bank")
    {
        reject(R"({"id": "near", "piece": "road", "position": [0, 0, 0]},
                  {"id": "far", "piece": "road", "position": [0, 0.25, -8]})",
               R"(, "joints": [{"from": {"placement": "near", "socket": "end"},
                                "to": {"placement": "far", "socket": "start"}}])");
        RequireFinding(findings, PackFindingCode::IncompatibleConnector, "joints[0]", "0.25 m apart and 0 degrees");
    }
    SECTION("a target that comes later")
    {
        reject(R"({"id": "a", "piece": "road", "socket": "start", "to": {"placement": "b", "socket": "end"}},
                  {"id": "b", "piece": "road", "position": [0, 0, 0]})");
        RequireFinding(findings, PackFindingCode::MissingReference, "placements[a].to", "comes later: 'b'");
    }
    SECTION("a route over pieces that are not joined")
    {
        reject(R"({"id": "a", "piece": "road", "position": [0, 0, 0]},
                  {"id": "b", "piece": "road", "position": [0, 0, -8]})",
               R"(, "route": ["a", "b"])");
        RequireFinding(findings, PackFindingCode::MissingReference, "route[1]", "'a' and 'b' are not joined");
    }
}

TEST_CASE("An assembly source states one pose per placement", "[environment_pack][construction_kit]")
{
    KitAssembly assembly{};
    PackFindings findings{};
    constexpr std::string_view BOTH =
        R"({"schema": 1, "id": "sample", "name": "Sample", "placements": [{"id": "a", "piece": "road",
            "position": [0, 0, 0], "socket": "start", "to": {"placement": "b", "socket": "end"}}]})";
    CHECK(TryReadKitAssembly(BOTH, assembly, findings) == PackStatus::Rejected);
    RequireFinding(findings, PackFindingCode::MalformedSource, "placements[0]", "either 'position' or both");

    const KitAssembly source = ReadAssembly(RISE, R"(, "condition": "worn", "route": ["low", "high"])");
    Array<uint8> first;
    REQUIRE(TryWriteKitAssembly(source, first) == PackStatus::Success);
    REQUIRE(TryReadKitAssembly({reinterpret_cast<const char*>(first.GetData()), first.GetSize()}, assembly, findings) ==
            PackStatus::Success);
    Array<uint8> second;
    REQUIRE(TryWriteKitAssembly(assembly, second) == PackStatus::Success);
    CHECK((first == second) == true);
    CHECK(assembly.Condition == KitCondition::Worn);
    CHECK(assembly.Placements[1].IsAttached == true);
}

TEST_CASE("A placed assembly becomes a World with stable identities", "[environment_pack][construction_kit]")
{
    const ConstructionKit kit = ReadKit(KIT);
    const KitAssembly assembly = ReadAssembly(RISE, R"(, "route": ["low", "high"])");
    PackFindings findings{};
    KitLayout layout{};
    REQUIRE(PlaceKitAssembly(kit, assembly, layout, findings) == PackStatus::Success);
    const auto write = [&](const KitWorldOptions& options) {
        Array<uint8> bytes;
        REQUIRE(TryWriteKitWorld(kit, assembly, layout, options, bytes) == PackStatus::Success);
        return std::string(reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize());
    };
    const auto count = [](std::string_view text, std::string_view part) {
        usize found = 0;
        for (std::string_view::size_type at = text.find(part); at != std::string_view::npos;
             at = text.find(part, at + part.size()))
        {
            ++found;
        }
        return found;
    };
    const std::string plain = write({});
    CHECK(count(plain, "\"renderable\"") == 4);
    CHECK(count(plain, "\"staticCollider\"") == 2);
    CHECK(count(plain, "\"parent\": \"\"") == 2);
    CHECK(count(plain, "\"light\"") == 0);
    CHECK(write({}) == plain);
    const std::string complete = write({ .IdentitySeed = {}, .HasSun = true, .HasPlayer = true });
    CHECK(count(complete, "\"light\"") == 1);
    CHECK(count(complete, "\"firstPersonPlayer\"") == 1);
    // Another seed gives every entity another ID, so one World can hold the assembly twice.
    const std::string_view key = "\"id\": \"";
    const std::string seeded = write({ .IdentitySeed = "second" });
    for (std::string::size_type at = plain.find(key); at != std::string::npos; at = plain.find(key, at + key.size()))
    {
        CHECK(seeded.find(plain.substr(at + key.size(), plain.find('"', at + key.size()) - at - key.size())) ==
              std::string::npos);
    }

    KitLayout other = layout;
    other.Pieces[0].Piece = kit.Pieces.GetSize();
    Array<uint8> bytes;
    CHECK(TryWriteKitWorld(kit, assembly, other, {}, bytes) == PackStatus::InvalidArgument);
    CHECK(bytes.IsEmpty() == true);
}
