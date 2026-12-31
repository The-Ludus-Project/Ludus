#include "player_simulation.h"
#include "player_voxel_record.h"
#include "player_voxels.h"
#include "voxel_physics_fixture.h"
#include "walk_trial.h"

#include <ludus/content/content.h>
#include <ludus/content/scene_format/playable_world.h>
#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_surface.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>
#include <ludus/gameplay/playable_world/playable_voxel.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <voxel_face_lists.h>

#include <span>
#include <string>
#include <string_view>

namespace ludus::first_person
{
namespace
{
using namespace foundation;
namespace course = voxel_physics_fixture;
namespace voxel = content::voxel;
namespace renderer = graphics::renderer;
using gameplay::traversal::StaticColliderInstance;
using gameplay::traversal::WalkingController;
using gameplay::voxel::VoxelSimulationStatus;

constexpr float64 TICK_SECONDS = 1.0 / content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND;
constexpr float64 EYE_HEIGHT_METRES = 1.6;
constexpr float64 LANE_Z = 2;
constexpr float64 BOX_HALF_METRES = 0.2;
constexpr uint16 SPARE_MATERIAL = 4; ///< In the palette, but no cell uses it at the start.

/// A mounted Play World whose only object is the voxel course.
struct Course final
{
    Array<PlayerVoxelGrid> Grids;
    Array<voxel::VoxelMaterialMesh> Meshes;
    cooked_scene::CookedSceneInputs Scene;
    PlayerSimulation Session;
    WalkingController Walk;
    math::Vector3d EyeWorld;
};

void OpenCourse(Course& outCourse, math::Vector3d eyeWorld)
{
    PlayerVoxelGrid source;
    source.Entity = "course";
    REQUIRE(course::MakeCourse(source.Grid) == true);
    REQUIRE(source.Grid.Palette.TryResize(SPARE_MATERIAL) == true);
    voxel::VoxelChunkMeshCache cache;
    REQUIRE(cache.TryBuild(source.Grid).IsSuccess() == true);
    REQUIRE(voxel::TryBuildVoxelMaterialMeshes(cache, outCourse.Meshes) == true);
    for (usize index = 0; index < outCourse.Meshes.GetSize(); ++index)
    {
        const voxel::VoxelMaterialMesh& mesh = outCourse.Meshes[index];
        renderer::RenderGraphMesh record;
        record.Geometry.Positions = mesh.PositionGrid.GetData();
        record.Geometry.VertexCount = mesh.PositionGrid.GetSize();
        record.Geometry.Indices = mesh.Indices.GetData();
        record.Geometry.IndexCount = mesh.Indices.GetSize();
        renderer::RenderGraphItem item;
        item.SourceId = index + 1;
        item.MeshIndex = static_cast<uint32>(index);
        REQUIRE(outCourse.Scene.Meshes.TryAdd(record) == true);
        REQUIRE(outCourse.Scene.Items.TryAdd(item) == true);
        REQUIRE(outCourse.Scene.Materials.TryAdd(renderer::SceneShaderMaterial{}) == true);
        REQUIRE(source.Objects.TryAdd({ .ObjectIndex = index, .Material = mesh.Material }) == true);
    }
    REQUIRE(outCourse.Grids.TryAdd(Move(source)) == true);

    Array<StaticColliderInstance> colliders;
    PlayerVoxels& voxels = outCourse.Session.Voxels;
    REQUIRE(voxels.TryInitialize(outCourse.Grids, 1) == true);
    REQUIRE(voxels.TryAppendColliders(colliders) == true);
    REQUIRE(outCourse.Walk.Start(colliders.AsView(), eyeWorld) == WalkingController::StartStatus::Ready);
    voxels.ReleaseColliders();
    REQUIRE(voxels.Open(outCourse.Grids.AsView(), outCourse.Scene) == true);
    const PlayableSnapshot snapshot;
    REQUIRE(outCourse.Session.Start(snapshot.Atmosphere) == true);
    outCourse.EyeWorld = eyeWorld;
}

/// Advance the session clock and the player together, as the player's frame loop does.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): how long, then how fast.
void Advance(Course& inoutCourse, usize ticks, float64 speedX = 0)
{
    for (usize tick = 0; tick < ticks; ++tick)
    {
        REQUIRE(inoutCourse.Session.AdvanceScriptedTick() == true);
        inoutCourse.EyeWorld = inoutCourse.Walk.Advance({speedX, 0, 0}, TICK_SECONDS, false);
    }
}

PlayerVoxelEdit Edit(Course& inoutCourse, const voxel::VoxelEditRequest& request)
{
    return inoutCourse.Session.Voxels.TryEdit(inoutCourse.Session.GetTick(),
                                              0,
                                              request,
                                              inoutCourse.Walk,
                                              inoutCourse.Scene);
}

/// Require that the scene draws exactly the faces of the simulation's published cells.
void RequireDrawnCells(Course& inoutCourse)
{
    Array<voxel::VoxelMaterialMesh> drawn;
    for (usize index = 0; index < SPARE_MATERIAL; ++index)
    {
        // The three used materials come first, then the item that Open added for the spare one.
        const renderer::RenderGraphItem& item = inoutCourse.Scene.Items[index];
        if (item.IsIntentionallyExcluded == true)
        {
            continue;
        }
        const renderer::MeshDescription& geometry = inoutCourse.Scene.Meshes[item.MeshIndex].Geometry;
        voxel::VoxelMaterialMesh mesh;
        mesh.Material = index < inoutCourse.Meshes.GetSize() ? inoutCourse.Meshes[index].Material
                                                             : static_cast<uint16>(SPARE_MATERIAL);
        REQUIRE(mesh.PositionGrid.TryAddRange({geometry.Positions, geometry.VertexCount}) == true);
        REQUIRE(mesh.NormalGrid.TryAddRange({geometry.Normals, geometry.VertexCount}) == true);
        REQUIRE(mesh.Uv.TryAddRange({geometry.Texcoords, geometry.VertexCount}) == true);
        REQUIRE(mesh.Indices.TryAddRange({geometry.Indices, geometry.IndexCount}) == true);
        REQUIRE(drawn.TryAdd(Move(mesh)) == true);
    }
    voxel::tests::RequireSameFaces(drawn.AsView(), inoutCourse.Session.Voxels.GetSimulationOrNull(0)->GetMeshes());
}

float64 GetBoxHeight(const Course& course, usize box)
{
    return course.Session.Voxels.GetBoxes()[box].State.Pose.PositionWorld.Y;
}
} // namespace

TEST_CASE("Play boxes and the player rest on, climb and lose edited voxels on the session clock",
          "[playable-world][voxel]")
{
    Course play;
    OpenCourse(play, {3, course::FLOOR_METRES + EYE_HEIGHT_METRES, LANE_Z});
    PlayerVoxels& voxels = play.Session.Voxels;
    const usize itemCount = play.Scene.Items.GetSize();
    const usize materialCount = play.Scene.Materials.GetSize();
    CHECK(voxels.GetRevision() == 1);
    CHECK(voxels.SyncBoxes(play.Scene) == false);

    // One box over the seam at cell 16, one on the step.
    constexpr float64 SEAM_X = 16 * course::CELL_METRES;
    constexpr float64 STEP_X = (course::STEP_FIRST_X + 4) * course::CELL_METRES;
    constexpr math::Vector3d HALF_EXTENTS{BOX_HALF_METRES, BOX_HALF_METRES, BOX_HALF_METRES};
    REQUIRE(voxels.TryDropBox(0, {SEAM_X, 1.5, 1}, HALF_EXTENTS) == VoxelSimulationStatus::Success);
    REQUIRE(voxels.TryDropBox(0, {STEP_X, 1.5, 1}, HALF_EXTENTS) == VoxelSimulationStatus::Success);
    CHECK(voxels.SyncBoxes(play.Scene) == true);
    Advance(play, 120);
    CHECK(GetBoxHeight(play, 0) == Catch::Approx(course::FLOOR_METRES + BOX_HALF_METRES).margin(0.01));
    CHECK(GetBoxHeight(play, 1) ==
          Catch::Approx(course::FLOOR_METRES + course::CELL_METRES + BOX_HALF_METRES).margin(0.01));
    CHECK(voxels.SyncBoxes(play.Scene) == true);

    // Removing the floor on both sides of the seam drops the first box and leaves the second alone.
    const float64 restingHeight = GetBoxHeight(play, 1);
    const uint64 revision = play.Session.GetGeometryRevision();
    const PlayerVoxelEdit removed = Edit(play,
                                         {
                                             .Operation = voxel::VoxelEditOperation::Remove,
                                             .Box =
                                             {
                                                 .Minimum = { .X = 14, .Y = 0, .Z = 2 },
                                                 .Maximum = { .X = 17, .Y = 1, .Z = 5 },
                                             },
                                         });
    REQUIRE(removed.Edit.Status == VoxelSimulationStatus::Success);
    CHECK(removed.Edit.RebuiltColliderCount == 2);
    CHECK(play.Session.GetGeometryRevision() == revision + 1);
    Advance(play, 60);
    CHECK(GetBoxHeight(play, 0) < 0);
    CHECK(GetBoxHeight(play, 1) == Catch::Approx(restingHeight).margin(0.001));

    // The player falls through a hole of its own.
    const float64 standingHeight = play.EyeWorld.Y;
    REQUIRE(Edit(play,
                 {
                     .Operation = voxel::VoxelEditOperation::Remove,
                     .Box =
                     {
                         .Minimum = { .X = 9, .Y = 0, .Z = 5 },
                         .Maximum = { .X = 14, .Y = 1, .Z = 10 },
                     },
                 })
                .Edit.Status == VoxelSimulationStatus::Success);
    Advance(play, 30);
    CHECK(play.EyeWorld.Y < standingHeight - 0.5);

    // Every edit kept the scene's tables, so no renderer resource had to grow.
    CHECK(play.Scene.Items.GetSize() == itemCount);
    CHECK(play.Scene.Materials.GetSize() == materialCount);
}

TEST_CASE("Play rejects a voxel edit that would fill the player or a box", "[playable-world][voxel]")
{
    Course play;
    OpenCourse(play, {3, course::FLOOR_METRES + EYE_HEIGHT_METRES, LANE_Z});
    PlayerVoxels& voxels = play.Session.Voxels;
    REQUIRE(voxels.TryDropBox(0, {5, 1, LANE_Z}, {BOX_HALF_METRES, BOX_HALF_METRES, BOX_HALF_METRES}) ==
            VoxelSimulationStatus::Success);
    Advance(play, 60);
    const uint64 hash = voxels.GetSimulationOrNull(0)->ComputeStateHash();
    const uint64 revision = voxels.GetRevision();
    constexpr usize OCCUPIED_EDITS = 2;
    // Around the player's feet, then around the box.
    constexpr StaticArray<uint32, OCCUPIED_EDITS> FIRST_CELLS{{11, 19}};
    for (const uint32 first : FIRST_CELLS)
    {
        const PlayerVoxelEdit rejected = Edit(play,
                                              {
                                                  .Operation = voxel::VoxelEditOperation::Add,
                                                  .Box =
                                                  {
                                                      .Minimum = { .X = first, .Y = 2, .Z = 7 },
                                                      .Maximum = { .X = first + 1, .Y = 3, .Z = 8 },
                                                  },
                                                  .Material = SPARE_MATERIAL,
                                              });
        CHECK(rejected.Edit.Status == VoxelSimulationStatus::Occupied);
        CHECK(voxels.GetRevision() == revision);
        CHECK(voxels.GetSimulationOrNull(0)->ComputeStateHash() == hash);
    }

    // The same cells one step away are free. They block the player and show the palette entry's hidden item.
    const usize hiddenItem = play.Meshes.GetSize();
    REQUIRE(play.Scene.Items[hiddenItem].IsIntentionallyExcluded == true);
    const PlayerVoxelEdit added = Edit(play,
                                       {
                                           .Operation = voxel::VoxelEditOperation::Add,
                                           .Box =
                                           {
                                               .Minimum = { .X = 15, .Y = 2, .Z = 0 },
                                               .Maximum = { .X = 16, .Y = 9, .Z = 15 },
                                           },
                                           .Material = SPARE_MATERIAL,
                                       });
    REQUIRE(added.Edit.Status == VoxelSimulationStatus::Success);
    CHECK(play.Scene.Items[hiddenItem].IsIntentionallyExcluded == false);
    Advance(play, 120, 2);
    CHECK(play.EyeWorld.X < 15 * course::CELL_METRES);
    CHECK(play.EyeWorld.X > 14 * course::CELL_METRES - 0.5);

    const PlayerVoxelEdit unknown = Edit(play,
                                         {
                                             .Operation = voxel::VoxelEditOperation::Add,
                                             .Box =
                                             {
                                                 .Minimum = { .X = 20, .Y = 6 },
                                                 .Maximum = { .X = 20, .Y = 6 },
                                             },
                                             .Material = SPARE_MATERIAL + 1,
                                         });
    CHECK(unknown.Edit.Status == VoxelSimulationStatus::InvalidArgument);
}

TEST_CASE("Play draws exactly the published cells after edits across chunk seams", "[playable-world][voxel]")
{
    Course play;
    OpenCourse(play, {3, course::FLOOR_METRES + EYE_HEIGHT_METRES, LANE_Z});
    PlayerVoxels& voxels = play.Session.Voxels;
    RequireDrawnCells(play);
    // Cells on both sides of the seam at cell 32, in the step and above it.
    const voxel::VoxelCellBox above
    {
        .Minimum = { .X = 30, .Y = 3, .Z = 1 },
        .Maximum = { .X = 33, .Y = 4, .Z = 4 },
    };
    const voxel::VoxelCellBox step
    {
        .Minimum = { .X = 31, .Y = 1, .Z = 2 },
        .Maximum = { .X = 32, .Y = 2, .Z = 3 },
    };
    const auto requireEdit = [&](const voxel::VoxelEditRequest& request) {
        const uint64 revision = voxels.GetRevision();
        const PlayerVoxelEdit edit = Edit(play, request);
        REQUIRE(edit.Edit.Status == VoxelSimulationStatus::Success);
        REQUIRE(edit.Edit.RebuiltMeshCount == 2);
        CHECK(voxels.GetRevision() == revision + 1);
        RequireDrawnCells(play);
    };
    requireEdit({ .Operation = voxel::VoxelEditOperation::Add, .Box = above, .Material = SPARE_MATERIAL });
    requireEdit({ .Operation = voxel::VoxelEditOperation::Paint, .Box = step, .Material = SPARE_MATERIAL });
    requireEdit({ .Operation = voxel::VoxelEditOperation::Remove, .Box = step });
    requireEdit({ .Operation = voxel::VoxelEditOperation::Add, .Box = step, .Material = course::WALL_MATERIAL });

    // Refused by the simulation, and refused by the player whose feet are in the cells.
    const uint64 revision = voxels.GetRevision();
    CHECK(Edit(play, { .Operation = voxel::VoxelEditOperation::Add, .Box = above, .Material = SPARE_MATERIAL })
              .Edit.Status == VoxelSimulationStatus::InvalidEdit);
    const voxel::VoxelCellBox feet
    {
        .Minimum = { .X = 11, .Y = 2, .Z = 7 },
        .Maximum = { .X = 12, .Y = 3, .Z = 8 },
    };
    CHECK(Edit(play, { .Operation = voxel::VoxelEditOperation::Add, .Box = feet, .Material = SPARE_MATERIAL })
              .Edit.Status == VoxelSimulationStatus::Occupied);
    CHECK(voxels.GetRevision() == revision);
    RequireDrawnCells(play);

    // The spare material's last faces are gone, so its item hides again.
    requireEdit({ .Operation = voxel::VoxelEditOperation::Remove, .Box = above });
    CHECK(play.Scene.Items[play.Meshes.GetSize()].IsIntentionallyExcluded == true);
}

TEST_CASE("Play names the runs of each drawn mesh that an edit changed", "[playable-world][voxel]")
{
    Course play;
    OpenCourse(play, {3, course::FLOOR_METRES + EYE_HEIGHT_METRES, LANE_Z});
    usize identifiedCount = 0;
    for (const ludus::graphics::renderer::RenderGraphMesh& mesh : play.Scene.Meshes)
    {
        if (mesh.Content.Identity == 0)
        {
            continue;
        }
        ++identifiedCount;
        CHECK(mesh.Content.Revision == 1);
        for (const ludus::graphics::renderer::RenderGraphMesh& other : play.Scene.Meshes)
        {
            CHECK((&other == &mesh || other.Content.Identity != mesh.Content.Identity));
        }
    }
    CHECK(identifiedCount > 0);
    const usize spareMesh = play.Scene.Items[play.Meshes.GetSize()].MeshIndex;
    CHECK(play.Scene.Meshes[spareMesh].Content.Identity == 0);

    const voxel::VoxelCellBox box
    {
        .Minimum = { .X = 30, .Y = 3, .Z = 1 },
        .Maximum = { .X = 33, .Y = 4, .Z = 4 },
    };
    REQUIRE(Edit(play,
                 {
                     .Operation = voxel::VoxelEditOperation::Add,
                     .Box = box,
                     .Material = SPARE_MATERIAL,
                 })
                .Edit.Status == VoxelSimulationStatus::Success);
    const ludus::graphics::renderer::RenderGraphMesh& spare = play.Scene.Meshes[spareMesh];
    const uint64 identity = spare.Content.Identity;
    CHECK(identity != 0);
    CHECK(spare.Content.Revision == 2);
    CHECK(spare.Content.BaseRevision == 1);
    usize listedIndices = 0;
    for (const ludus::graphics::renderer::RenderGraphMeshRange& run : spare.Content.Indices)
    {
        CHECK(run.Revision == 2);
        listedIndices += run.Count;
    }
    CHECK(listedIndices == spare.Geometry.IndexCount);

    // Without faces the item is excluded and draws no named content. With faces again, it is the same mesh.
    REQUIRE(Edit(play, { .Operation = voxel::VoxelEditOperation::Remove, .Box = box }).Edit.Status ==
            VoxelSimulationStatus::Success);
    CHECK(play.Scene.Meshes[spareMesh].Content.Identity == 0);
    REQUIRE(Edit(play,
                 {
                     .Operation = voxel::VoxelEditOperation::Add,
                     .Box = box,
                     .Material = SPARE_MATERIAL,
                 })
                .Edit.Status == VoxelSimulationStatus::Success);
    CHECK(play.Scene.Meshes[spareMesh].Content.Identity == identity);
    CHECK(play.Scene.Meshes[spareMesh].Content.Revision == 4);
}

TEST_CASE("A walk plan edits voxels and drops boxes, and the record keeps what they did", "[playable-world][voxel]")
{
    constexpr std::string_view PLAN =
        R"({"version":1,"steps":[)"
        R"({"dropBox":[6,1.5,1],"grid":0,"halfExtents":[0.2,0.2,0.2]},)"
        R"({"waitTicks":90},)"
        R"({"editVoxels":"remove","grid":0,"minimum":[22,0,2],"maximum":[23,1,5]},)"
        R"({"editVoxels":"add","grid":0,"minimum":[11,2,7],"maximum":[12,3,8],"material":4},)"
        R"({"waitTicks":2}]})";
    Course play;
    OpenCourse(play, {3, course::FLOOR_METRES + EYE_HEIGHT_METRES, LANE_Z});
    WalkTrial walk;
    REQUIRE(walk.ReadPlan(PLAN) == true);
    PlayerVoxelRecord record;
    CHECK(record.IsEmpty() == true);
    constexpr usize MAX_TICKS = 200;
    for (usize tick = 0; tick < MAX_TICKS && walk.GetOutcome() == WalkOutcome::Walking; ++tick)
    {
        const WalkControls controls = walk.Sample({ .EyeWorld = play.EyeWorld, .Yaw = 0, .SpeedMetresPerSecond = 4 });
        REQUIRE(record.Apply(controls.Voxels, play.Session.GetTick(), play.Session.Voxels, play.Walk, play.Scene) ==
                true);
        // Only the first renderer step after an edit counts, and only for the edit that changed the World.
        record.RecordUpdate(static_cast<float64>(tick + 1));
        Advance(play, 1);
    }
    REQUIRE(walk.GetOutcome() == WalkOutcome::Reached);
    Array<uint8> bytes;
    REQUIRE(record.TryWrite(play.Session.Voxels, bytes) == true);
    parsing::JsonDocument document;
    parsing::ParseError error;
    REQUIRE(document.Read({reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()}, error) ==
            parsing::ParseStatus::Ok);
    const parsing::JsonValue root = document.Root();
    REQUIRE(root.Get("edits").Count() == 2);
    std::string_view status;
    REQUIRE(root.Get("edits").At(0).Get("status").String(status) == true);
    CHECK(status == "success");
    REQUIRE(root.Get("edits").At(1).Get("status").String(status) == true);
    CHECK(status == "occupied");
    float64 firstMilliseconds = 0;
    float64 secondMilliseconds = 1;
    REQUIRE(root.Get("edits").At(0).Get("rendererMilliseconds").Number(firstMilliseconds) == true);
    REQUIRE(root.Get("edits").At(1).Get("rendererMilliseconds").Number(secondMilliseconds) == true);
    constexpr float64 MILLISECONDS_PER_SECOND = 1000;
    // The drop, 90 ticks of waiting, then the edit.
    CHECK(firstMilliseconds > 90 * MILLISECONDS_PER_SECOND);
    CHECK(firstMilliseconds < 95 * MILLISECONDS_PER_SECOND);
    CHECK(secondMilliseconds == 0);
    REQUIRE(root.Get("drops").Count() == 1);
    REQUIRE(root.Get("drops").At(0).Get("status").String(status) == true);
    CHECK(status == "success");
    CHECK(root.Get("boxes").Count() == 1);

    for (const std::string_view invalid : {
             std::string_view{R"({"version":1,"steps":[{"waitTicks":0}]})"},
             std::string_view{R"({"version":1,"steps":[{"waitTicks":2,"grid":0}]})"},
             std::string_view{R"({"version":1,"steps":[{"dropBox":[0,1,0],"grid":0,"halfExtents":[0,1,1]}]})"},
             std::string_view{R"({"version":1,"steps":[{"dropBox":[0,1],"grid":0,"halfExtents":[1,1,1]}]})"},
             std::string_view{
                 R"({"version":1,"steps":[{"dropBox":[0,1,0],"grid":0,"halfExtents":[1,1,1],"velocity":[99,0,0]}]})"},
             std::string_view{
                 R"({"version":1,"steps":[{"editVoxels":"dig","grid":0,"minimum":[0,0,0],"maximum":[1,1,1]}]})"},
             std::string_view{
                 R"({"version":1,"steps":[{"editVoxels":"add","grid":0,"minimum":[0,0,0],"maximum":[1,1,1]}]})"},
             std::string_view{
                 R"({"version":1,"steps":[{"editVoxels":"remove","grid":99,"minimum":[0,0,0],"maximum":[1,1,1]}]})"},
         })
    {
        INFO(invalid);
        CHECK(walk.ReadPlan(invalid) == false);
    }
}

namespace
{
/// Parts of a snapshot's voxel records that the decoder checks against each other.
struct RecordParts final
{
    std::string Digest;
    std::string Palette = "[1,2]";
    std::string ColliderFlag = "false";
    std::string Extra;
    usize ByteCount = 0;
};

std::string EncodeDigest(const Array<uint8>& bytes)
{
    constexpr std::string_view DIGITS = "0123456789abcdef";
    constexpr uint8 HIGH_SHIFT = 4;
    constexpr uint8 LOW_MASK = 15;
    std::string text;
    for (const uint8 byte : content::Hash({bytes.GetData(), bytes.GetSize()}).Data)
    {
        text += DIGITS[byte >> HIGH_SHIFT];
        text += DIGITS[byte & LOW_MASK];
    }
    return text;
}

bool ReadRecord(const RecordParts& parts, const Array<uint8>& bytes, Array<PlayerVoxelGrid>& outGrids)
{
    const std::string text =
        R"({"objects":[{"entity":"room","staticCollider":true},{"entity":"course","staticCollider":)" +
        parts.ColliderFlag +
        R"(},{"entity":"course","staticCollider":false}],"voxelGrids":[{"entity":"course",)"
        R"("objectToWorld":[1,0,0,0,1,0,0,0,1,5,0,-2],"bytes":)" +
        std::to_string(parts.ByteCount) + R"(,"sha256":")" + parts.Digest + R"(","palette":)" + parts.Palette +
        parts.Extra + "}]}";
    parsing::JsonDocument document;
    parsing::ParseError error;
    REQUIRE(document.Read(text, error) == parsing::ParseStatus::Ok);
    resources::SceneDefinition scene;
    constexpr usize OBJECTS = 3;
    REQUIRE(scene.Objects.TryResize(OBJECTS) == true);
    return TryReadPlayableVoxels(document.Root().Get("voxelGrids"),
                                 document.Root().Get("objects"),
                                 scene,
                                 bytes.AsView(),
                                 outGrids);
}
} // namespace

TEST_CASE("Snapshot voxel records match their cells, digest and drawn objects", "[playable-world][voxel]")
{
    voxel::VoxelGrid grid;
    REQUIRE(course::MakeCourse(grid) == true);
    Array<uint8> bytes;
    REQUIRE(voxel::TryCookVoxelGrid(grid, bytes).IsSuccess() == true);
    RecordParts valid;
    valid.Digest = EncodeDigest(bytes);
    valid.ByteCount = bytes.GetSize();
    Array<PlayerVoxelGrid> grids;
    REQUIRE(ReadRecord(valid, bytes, grids) == true);
    REQUIRE(grids.GetSize() == 1);
    CHECK(grids[0].ObjectToWorld.Translation == math::Vector3{5, 0, -2});
    CHECK(grids[0].Grid.SizeX == course::SIZE_X);
    REQUIRE(grids[0].Objects.GetSize() == 2);
    CHECK(grids[0].Objects[1].ObjectIndex == 2);
    CHECK(grids[0].Objects[1].Material == 2);

    const auto requireRejected = [&](const RecordParts& parts, const Array<uint8>& payload) {
        Array<PlayerVoxelGrid> output;
        CHECK(ReadRecord(parts, payload, output) == false);
        CHECK(output.IsEmpty() == true);
    };
    for (const std::string_view palette : {"[1]", "[1,2,3]", "[1,1]", "[0,1]", "[1,9]", "null"})
    {
        INFO(palette);
        RecordParts parts = valid;
        parts.Palette = palette;
        requireRejected(parts, bytes);
    }
    RecordParts colliding = valid;
    colliding.ColliderFlag = "true";
    requireRejected(colliding, bytes);
    RecordParts unknown = valid;
    unknown.Extra = R"(,"note":1)";
    requireRejected(unknown, bytes);
    RecordParts shortened = valid;
    --shortened.ByteCount;
    requireRejected(shortened, bytes);
    Array<uint8> changed;
    REQUIRE(changed.TryAddRange(bytes.AsView()) == true);
    changed[changed.GetSize() - 1] ^= 1;
    requireRejected(valid, changed);
    Array<uint8> longer;
    REQUIRE(longer.TryAddRange(bytes.AsView()) == true);
    REQUIRE(longer.TryAdd(uint8{0}) == true);
    requireRejected(valid, longer);
}
} // namespace ludus::first_person
