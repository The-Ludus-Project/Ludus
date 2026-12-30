// The shipped village kit in clean projects: measured dimensions, both sample assemblies walked from end to end, a
// project's own facade and surfaces, incompatible connectors, and the closure, credits and storage of an installation.
#include "environment_workspace.h"

#include <ludus/content/environment_pack/construction_kit.h>
#include <ludus/gameplay/traversal/walking_controller.h>

#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <string>
#include <string_view>

namespace
{
using namespace ludus::content::environment_pack;
using namespace ludus::content::environment_pack::tests;
namespace content = ludus::content;
namespace math = ludus::foundation::math;
namespace traversal = ludus::gameplay::traversal;
using Catch::Approx;
using ludus::foundation::Array;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::uint32;
using ludus::foundation::usize;

constexpr std::string_view LOCK = "environment-packs/environment.lock.json";
constexpr std::string_view KIT_SOURCE = "ludus.village/village.kit.json";
constexpr std::string_view VALLEY_SOURCE = "ludus.village/assemblies/valley.kitassembly.json";
/// Documented in docs/development/village-construction-kit.md#storage.
constexpr usize STORAGE_BUDGET_BYTES = usize{2} * 1024 * 1024;

/// Positions and triangles of a stored mesh.
struct Mesh final
{
    Array<math::Vector3> Positions;
    Array<uint32> Indices;
};

math::Vector3d Widen(const math::Vector3& value)
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

EnvironmentProjectSource SelectVillage()
{
    return MakeSelection({MakeRequirement("ludus.village", { .Major = 1 })});
}

InstalledKit ReadKit(const std::string& project)
{
    InstalledKit installed{};
    PackFindings findings{};
    const PackStatus status = ReadInstalledKit(project, installed, findings);
    if (findings.Items.IsEmpty() == false)
    {
        UNSCOPED_INFO(findings.Items[0].Message.View());
    }
    REQUIRE(status == PackStatus::Success);
    return installed;
}

KitLayout Place(const ConstructionKit& kit, const KitAssembly& assembly)
{
    KitLayout layout{};
    PackFindings findings{};
    REQUIRE(PlaceKitAssembly(kit, assembly, layout, findings) == PackStatus::Success);
    return layout;
}

const KitPiece& FindPiece(const ConstructionKit& kit, std::string_view id)
{
    for (const KitPiece& piece : kit.Pieces)
    {
        if (piece.Id.GetView() == id)
        {
            return piece;
        }
    }
    INFO(id);
    REQUIRE(false);
    return kit.Pieces[0];
}

const KitSurface& FindSurface(const ConstructionKit& kit, std::string_view id)
{
    for (const KitSurface& surface : kit.Surfaces)
    {
        if (surface.Id.GetView() == id)
        {
            return surface;
        }
    }
    INFO(id);
    REQUIRE(false);
    return kit.Surfaces[0];
}

/// Text value of a member that follows a position in an installed catalog, which is written without spaces.
std::string FindMember(const std::string& text, std::string_view member, std::string::size_type from)
{
    const std::string key = "\"" + std::string(member) + "\":\"";
    const std::string::size_type begin = text.find(key, from) + key.size();
    return text.substr(begin, text.find('"', begin) - begin);
}

/// Read a mesh from a project's asset store: vertex and index counts, 48-byte vertices that begin with the position,
/// then the indices, all little-endian (modules/content/scene_cook/src/scene_assets.cpp).
Mesh ReadMesh(const std::string& project, const std::string& catalog, std::string_view id)
{
    constexpr usize HEADER_BYTES = 2 * sizeof(uint32);
    constexpr usize VERTEX_BYTES = 48;
    const std::string::size_type at = catalog.find("\"" + std::string(id) + "\":{");
    INFO(id);
    REQUIRE(at != std::string::npos);
    const std::string bytes = ReadText(Join(project, FindMember(catalog, "path", at)));
    uint32 counts[2]{};
    REQUIRE(bytes.size() > HEADER_BYTES);
    std::memcpy(counts, bytes.data(), HEADER_BYTES);
    REQUIRE(bytes.size() == HEADER_BYTES + counts[0] * VERTEX_BYTES + counts[1] * sizeof(uint32));
    Mesh mesh{};
    REQUIRE(mesh.Positions.TryResize(counts[0]) == true);
    REQUIRE(mesh.Indices.TryResize(counts[1]) == true);
    for (usize i = 0; i < counts[0]; ++i)
    {
        std::memcpy(&mesh.Positions[i], bytes.data() + HEADER_BYTES + i * VERTEX_BYTES, 3 * sizeof(float32));
    }
    std::memcpy(mesh.Indices.GetData(),
                bytes.data() + HEADER_BYTES + counts[0] * VERTEX_BYTES,
                counts[1] * sizeof(uint32));
    return mesh;
}

/// Walk a character along an assembly's route over the installed collision meshes.
void WalkRoute(const std::string& project, const ConstructionKit& kit, const KitLayout& layout)
{
    constexpr float64 EYE_METRES = traversal::WalkingBodyDimensions::DEFAULT_EYE_HEIGHT_METRES;
    constexpr float64 SPAWN_CLEARANCE_METRES = 0.02;
    constexpr float64 SPEED_METRES_PER_SECOND = 3;
    constexpr float64 FRAME_SECONDS = 1.0 / 60;
    constexpr float64 ARRIVAL_METRES = 0.1;
    constexpr float64 FLOOR_TOLERANCE_METRES = 0.25;
    const std::string catalog = ReadText(Join(project, "assets/catalog.json"));
    Array<Mesh> meshes;
    Array<const KitPlacedPiece*> owners;
    for (const KitPlacedPiece& placed : layout.Pieces)
    {
        for (const KitPart& part : kit.Pieces[placed.Piece].Parts)
        {
            if (part.IsSolid == true)
            {
                Mesh mesh = ReadMesh(project, catalog, part.Mesh.View());
                for (math::Vector3& position : mesh.Positions)
                {
                    const math::Vector3d world = TransformKitPoint(placed, Widen(position));
                    position = {static_cast<float32>(world.X),
                                static_cast<float32>(world.Y),
                                static_cast<float32>(world.Z)};
                }
                const bool isAdded = meshes.TryAdd(std::move(mesh));
                REQUIRE(isAdded == true);
            }
        }
    }
    Array<traversal::StaticColliderInstance> instances;
    for (const Mesh& mesh : meshes)
    {
        REQUIRE(instances.TryAdd(
        {
            .PositionsMesh = mesh.Positions.AsView(),
            .TriangleIndices = mesh.Indices.AsView(),
        }) == true);
    }
    REQUIRE(layout.Walk.IsEmpty() == false);
    traversal::WalkingController controller;
    const math::Vector3d start = layout.Walk[0] + math::Vector3d{0, EYE_METRES + SPAWN_CLEARANCE_METRES, 0};
    REQUIRE(controller.Start(instances.AsView(), start) == traversal::WalkingController::StartStatus::Ready);
    math::Vector3d feet = layout.Walk[0];
    for (usize i = 1; i < layout.Walk.GetSize(); ++i)
    {
        const math::Vector3d target = layout.Walk[i];
        INFO("walk point " << i << " of " << layout.Walk.GetSize() << " at " << target.X << ", " << target.Y << ", "
                           << target.Z);
        math::Vector3d toTarget{target.X - feet.X, 0, target.Z - feet.Z};
        // Twice the direct time covers steps and the slower approach.
        usize frames = static_cast<usize>(2 * math::Length(toTarget) / (SPEED_METRES_PER_SECOND * FRAME_SECONDS)) + 60;
        while (math::Length(toTarget) > ARRIVAL_METRES && frames > 0)
        {
            const float64 speed = math::Min(SPEED_METRES_PER_SECOND, math::Length(toTarget) / FRAME_SECONDS);
            const traversal::WalkingUpdate update =
                controller.Advance({ .VelocityWorld = toTarget * (speed / math::Length(toTarget)) }, FRAME_SECONDS);
            feet = update.FeetWorld;
            toTarget = {target.X - feet.X, 0, target.Z - feet.Z};
            --frames;
        }
        INFO("reached " << feet.X << ", " << feet.Y << ", " << feet.Z);
        REQUIRE(math::Length(toTarget) <= ARRIVAL_METRES);
        REQUIRE(math::Abs(feet.Y - target.Y) <= FLOOR_TOLERANCE_METRES);
    }
}

/// Write a project's own kit file and select it.
EnvironmentProjectSource SelectOwnKit(const std::string& project, const std::string& kit)
{
    WriteText(Join(project, "own.kit.json"), kit);
    EnvironmentProjectSource source = SelectVillage();
    content::ResourcePath path{};
    REQUIRE(path.Set("own.kit.json") == true);
    REQUIRE(source.Project.Kits.TryAdd(path) == true);
    return source;
}

/// A facade of the project's own mesh. `door` is the connector of its entrance.
std::string MakeOwnFacade(std::string_view mesh, std::string_view material, std::string_view door)
{
    return R"({"schema": 1, "id": "own", "surfaces": [{"id": "plaster", "material": ")" + std::string(material) +
           R"("}, {"id": "own.wall", "material": ")" + std::string(material) +
           R"("}], "pieces": [{"id": "cottage.facade", "name": "Own facade", "role": "facade",
             "bounds": {"minimum": [-0.5, 0, -0.5], "maximum": [0.5, 0, 0.5]}, "access": [0, 0, 0.15],
             "sockets": [{"id": "mount", "connector": "facade", "position": [0, 0, 0], "facing_degrees": 180},
                         {"id": "door", "connector": ")" +
           std::string(door) + R"(", "position": [0, 0, 0.3], "facing_degrees": 0}],
             "parts": [{"mesh": ")" +
           std::string(mesh) + R"(", "surface": "own.wall", "collision": "solid"}]}]})";
}
} // namespace

TEST_CASE("Every village piece has the bounds, sockets and levels it documents", "[environment_pack][village]")
{
    const Workspace workspace;
    const std::string project = workspace.GetProject("first");
    RequireInstalled(Install(workspace.GetLibrary(), project, SelectVillage()));
    const InstalledKit installed = ReadKit(project);
    const std::string catalog = ReadText(Join(project, "assets/catalog.json"));
    const std::string lock = ReadText(Join(project, LOCK));
    REQUIRE(installed.Kit.Pieces.IsEmpty() == false);
    for (const KitPiece& piece : installed.Kit.Pieces)
    {
        INFO(piece.Id.GetView());
        math::Vector3d low{1.0e9, 1.0e9, 1.0e9};
        math::Vector3d high = low * -1.0;
        for (const KitPart& part : piece.Parts)
        {
            for (const math::Vector3& position : ReadMesh(project, catalog, part.Mesh.View()).Positions)
            {
                const math::Vector3d point = Widen(position);
                low = {math::Min(low.X, point.X), math::Min(low.Y, point.Y), math::Min(low.Z, point.Z)};
                high = {math::Max(high.X, point.X), math::Max(high.Y, point.Y), math::Max(high.Z, point.Z)};
            }
        }
        CHECK(math::Length(low - piece.MinimumPiece) < KIT_JOINT_TOLERANCE_METRES);
        CHECK(math::Length(high - piece.MaximumPiece) < KIT_JOINT_TOLERANCE_METRES);
        CHECK(piece.Styles.IsEmpty() == false);
        CHECK(lock.find("\"pieces[" + std::string(piece.Id.GetView()) + "]\"") != std::string::npos);
    }
    // Large pieces have a coarser level, and the lock records it with the mesh it replaces.
    const std::string bridge(FindPiece(installed.Kit, "crossing.bridge").Parts[1].Mesh.View());
    CHECK(lock.find("\"lods[" + bridge + "]\"") != std::string::npos);
}

TEST_CASE("A character walks both village samples from end to end", "[environment_pack][village]")
{
    const Workspace workspace;
    const std::string project = workspace.GetProject("first");
    RequireInstalled(Install(workspace.GetLibrary(), project, SelectVillage()));
    const InstalledKit installed = ReadKit(project);
    REQUIRE(installed.Assemblies.GetSize() == 2);
    const KitAssembly& valley = installed.Assemblies[0];
    const KitAssembly& abandoned = installed.Assemblies[1];
    REQUIRE(valley.Id.GetView() == "valley");
    REQUIRE(abandoned.Id.GetView() == "valley.abandoned");
    const KitLayout intactLayout = Place(installed.Kit, valley);
    const KitLayout abandonedLayout = Place(installed.Kit, abandoned);
    // Both samples hold the same places; only the condition of the pieces differs, so nothing moves.
    REQUIRE(intactLayout.Pieces.GetSize() == abandonedLayout.Pieces.GetSize());
    usize variantCount = 0;
    for (usize i = 0; i < intactLayout.Pieces.GetSize(); ++i)
    {
        CHECK(math::Length(intactLayout.Pieces[i].PositionWorld - abandonedLayout.Pieces[i].PositionWorld) <
              KIT_JOINT_TOLERANCE_METRES);
        variantCount += intactLayout.Pieces[i].Piece != abandonedLayout.Pieces[i].Piece ? 1 : 0;
    }
    CHECK(variantCount > intactLayout.Pieces.GetSize() / 2);

    // The intact route enters a house and crosses the bridge; the abandoned one fords the stream beside the ruin.
    WalkRoute(project, installed.Kit, intactLayout);
    WalkRoute(project, installed.Kit, abandonedLayout);
}

TEST_CASE("A project replaces a facade and the surfaces of its own village only", "[environment_pack][village]")
{
    const Workspace workspace;
    const std::string first = workspace.GetProject("first");
    const std::string second = workspace.GetProject("second");
    RequireInstalled(Install(workspace.GetLibrary(), second, SelectVillage()));
    const content::Digest unchanged = HashTree(second);

    const std::string mesh = ImportOwnAsset(first, "mesh/");
    const std::string material = ImportOwnAsset(first, "material/");
    const EnvironmentProjectSource source = SelectOwnKit(first, MakeOwnFacade(mesh, material, "entry"));
    RequireInstalled(Install(workspace.GetLibrary(), first, source));

    const InstalledKit own = ReadKit(first);
    const InstalledKit shipped = ReadKit(second);
    CHECK(FindPiece(own.Kit, "cottage.facade").Parts[0].Mesh.View() == mesh);
    CHECK(FindSurface(own.Kit, "plaster").Material.View() == material);
    CHECK(FindSurface(own.Kit, "roof").Material.View() == FindSurface(shipped.Kit, "roof").Material.View());
    CHECK(FindPiece(own.Kit, "cottage.facade.worn").Parts[0].Mesh.View() ==
          FindPiece(shipped.Kit, "cottage.facade.worn").Parts[0].Mesh.View());
    CHECK(own.Kit.Pieces.GetSize() == shipped.Kit.Pieces.GetSize());
    // The samples still fit around the replacement.
    CHECK(Place(own.Kit, own.Assemblies[0]).Pieces.GetSize() == own.Assemblies[0].Placements.GetSize());
    CHECK(HashTree(second) == unchanged);

    // Installing again changes neither project.
    const content::Digest settled = HashTree(first);
    RequireInstalled(Install(workspace.GetLibrary(), first, ReadSource(first)));
    RequireInstalled(Install(workspace.GetLibrary(), second, ReadSource(second)));
    CHECK(HashTree(first) == settled);
    CHECK(HashTree(second) == unchanged);
}

TEST_CASE("A connector that does not fit is rejected before installation", "[environment_pack][village]")
{
    const Workspace workspace;
    const std::string project = workspace.GetProject("first");
    SECTION("in a project's replacement piece")
    {
        const std::string mesh = ImportOwnAsset(project, "mesh/");
        const std::string material = ImportOwnAsset(project, "material/");
        RequireRejected(workspace,
                        SelectOwnKit(project, MakeOwnFacade(mesh, material, "trail")),
                        PackFindingCode::IncompatibleConnector,
                        "pieces[cottage.facade].sockets[door]",
                        "'cottage.facade' needs 'entry'");
    }
    SECTION("in an assembly")
    {
        ReplaceInFile(Join(workspace.GetLibrary(), VALLEY_SOURCE),
                      R"("piece": "trail.curve")",
                      R"("piece": "street.curve")");
        RequireRejected(workspace,
                        SelectVillage(),
                        PackFindingCode::IncompatibleConnector,
                        "assemblies[valley]: placements[ford-turn]",
                        "'street.curve' socket 'start' is street (6 x 4.5 m); 'street.to-trail' socket 'end' is trail");
    }
    SECTION("in the dimensions of a shared connector")
    {
        RequireRejected(workspace,
                        SelectOwnKit(project,
                                     R"({"schema": 1, "id": "own", "connectors": [{"id": "street", "width_metres": 5,
                                         "clear_height_metres": 4.5}]})"),
                        PackFindingCode::IncompatibleConnector,
                        "connectors[street]",
                        "5 x 4.5 m here and 6 x 4.5 m in ludus.village");
    }
    SECTION("while a missing mesh names its piece")
    {
        ReplaceInFile(Join(workspace.GetLibrary(), KIT_SOURCE), "\"mesh\": \"mesh/", "\"mesh\": \"mesh/0");
        const Outcome outcome = Install(workspace.GetLibrary(), project, SelectVillage());
        REQUIRE(outcome.Status == PackStatus::Rejected);
        CHECK(outcome.Findings.Items[0].Binding.GetView().find("pieces[") != std::string_view::npos);
    }
}

TEST_CASE("The village installs a closed, credited set of assets within its storage budget",
          "[environment_pack][village]")
{
    const Workspace workspace;
    const std::string project = workspace.GetProject("first");
    const Outcome outcome = Install(workspace.GetLibrary(), project, SelectVillage());
    RequireInstalled(outcome);
    REQUIRE(outcome.Resolution.Packs.GetSize() == 1);
    // The project needs nothing but its own files after the library is gone.
    const std::string catalog = ReadText(Join(project, "assets/catalog.json"));
    usize assetBytes = 0;
    for (const content::scene_cook::AssetClosureRecord& record : outcome.Resolution.Packs[0].Resources)
    {
        const std::string::size_type at = catalog.find("\"" + std::string(record.Resource.View()) + "\":{");
        INFO(record.Resource.View());
        REQUIRE(at != std::string::npos);
        assetBytes += ReadText(Join(project, FindMember(catalog, "path", at))).size();
    }
    usize generatedBytes = 0;
    for (const EnvironmentOutputFile& file : outcome.Resolution.Files)
    {
        generatedBytes += file.Bytes.GetSize();
    }
    UNSCOPED_INFO("asset bytes " << assetBytes << ", generated bytes " << generatedBytes);
    CHECK(assetBytes + generatedBytes < STORAGE_BUDGET_BYTES);
    const std::string credits = ReadText(Join(project, "environment-packs/credits/CREDITS.txt"));
    CHECK(credits.find("Village and route construction kit") != std::string::npos);
    CHECK(credits.find("The Ludus Project") != std::string::npos);
    CHECK(outcome.Findings.Items.IsEmpty() == true);
    // Every stored resource of the pack is in use: nothing is shipped that no piece needs.
    const std::string packCatalog = ReadText(Join(workspace.GetLibrary(), "ludus.village/assets/catalog.json"));
    usize packCount = 0;
    for (std::string::size_type at = packCatalog.find("\"sha256\""); at != std::string::npos;
         at = packCatalog.find("\"sha256\"", at + 1))
    {
        ++packCount;
    }
    CHECK(packCount == outcome.Resolution.Packs[0].Resources.GetSize());
}
