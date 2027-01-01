#include "two_room_fixture.h"

#include "../shaders/probe_volume_layout.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_lit.h"
#include "renderer_lit_shadow.h"
#include "renderer_output.h"
#include "renderer_reference.h"
#include "renderer_reference_reduce.h"
#include "renderer_shadow.h"

#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/scene_format/material.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/jobs.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/static_lighting.hpp>
#include <ludus/runtime/resources/scene.h>

#include <catch2/catch_test_macros.hpp>

namespace ludus::renderer_tests
{
namespace
{
namespace rr = graphics::renderer;
namespace rhi = graphics::rhi;
namespace format = content::scene_format;
using Status = rhi::RasterStatus;

constexpr usize QUAD_CORNERS = 4;
constexpr usize AXIS_COUNT = 3;
constexpr uint64 TIMEOUT_NANOSECONDS = LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND;
constexpr uint64 LIGHT_SOURCE_ID = 1;
constexpr uint64 ROOM_SOURCE_ID = 2;
constexpr math::Vector3 LIGHT_POSITION_WORLD{-2.4F, 1.9F, -1.1F};
constexpr float32 LIGHT_CANDELA = 40;
constexpr float32 LIGHT_RANGE_METRES = 20;

constexpr math::Vector3 ROOM_UPPER_WORLD{
    ROOM_LOWER_WORLD.X + 24 * PROBE_SPACING_METRES,  // ludus-style: magic-number PROBE_COUNTS[0]
    ROOM_LOWER_WORLD.Y + 6 * PROBE_SPACING_METRES,   // ludus-style: magic-number PROBE_COUNTS[1]
    ROOM_LOWER_WORLD.Z + 16 * PROBE_SPACING_METRES}; // ludus-style: magic-number PROBE_COUNTS[2]
constexpr float32 DOORWAY_HALF_WIDTH_METRES = .6F;
constexpr float32 DOORWAY_HEIGHT_METRES = 2;
// The door runs inside the wall plane and is thicker and wider than the doorway, so the closed pose leaves no gap.
constexpr float32 DOOR_HALF_THICKNESS_METRES = .05F;
constexpr float32 DOOR_HALF_WIDTH_METRES = .7F;
constexpr float32 DOOR_HEIGHT_METRES = 2.1F;
constexpr float32 OPEN_DOOR_Z_WORLD = 1.9F;
constexpr float32 HALF_CLOSED_DOOR_Z_WORLD = .7F;

float32 GetAxis(math::Vector3 value, usize axis) noexcept
{
    return axis == 0 ? value.X : (axis == 1 ? value.Y : value.Z);
}

void SetAxis(math::Vector3& outValue, usize axis, float32 component) noexcept
{
    (axis == 0 ? outValue.X : (axis == 1 ? outValue.Y : outValue.Z)) = component;
}

/// Six quads of a box. Normals point outwards, or into the box for a room.
void AddBox(math::Vector3 lowerWorld, math::Vector3 upperWorld, bool isRoom, TwoRoomGeometry& inoutGeometry)
{
    for (usize axis = 0; axis < AXIS_COUNT; ++axis)
    {
        const usize next = (axis + 1) % AXIS_COUNT;
        const usize last = (axis + 2) % AXIS_COUNT;
        for (usize side = 0; side < 2; ++side)
        {
            const bool isNormalPositive = (side == 1) != isRoom;
            math::Vector3 normalWorld{};
            SetAxis(normalWorld, axis, isNormalPositive == true ? 1.F : -1.F);
            const uint32 first = static_cast<uint32>(inoutGeometry.PositionsWorld.GetSize());
            for (usize corner = 0; corner < QUAD_CORNERS; ++corner)
            {
                // (0, 0), (1, 0), (1, 1), (0, 1): counterclockwise about the positive axis.
                const bool isNextUpper = corner == 1 || corner == 2;
                const bool isLastUpper = corner >= 2;
                math::Vector3 cornerWorld{};
                SetAxis(cornerWorld, axis, GetAxis(side == 1 ? upperWorld : lowerWorld, axis));
                SetAxis(cornerWorld, next, GetAxis(isNextUpper == true ? upperWorld : lowerWorld, next));
                SetAxis(cornerWorld, last, GetAxis(isLastUpper == true ? upperWorld : lowerWorld, last));
                REQUIRE(inoutGeometry.PositionsWorld.TryAdd(cornerWorld) == true);
                REQUIRE(inoutGeometry.NormalsWorld.TryAdd(normalWorld) == true);
            }
            constexpr uint32 LAST_CORNER = QUAD_CORNERS - 1;
            const uint32 second = isNormalPositive == true ? 1 : 2;
            const uint32 third = isNormalPositive == true ? 2 : 1;
            const uint32 fourth = isNormalPositive == true ? 2 : LAST_CORNER;
            const uint32 fifth = isNormalPositive == true ? LAST_CORNER : 2;
            for (const uint32 corner : {uint32{0}, second, third, uint32{0}, fourth, fifth})
            {
                REQUIRE(inoutGeometry.Indices.TryAdd(first + corner) == true);
            }
        }
    }
}

template <typename Handle>
void WaitUntilReady(rr::Renderer& inoutRenderer, Handle handle, Status status)
{
    const uint64 startedTicks = time::NowTicks();
    while (status == Status::Pending && time::NowTicks() - startedTicks < TIMEOUT_NANOSECONDS)
    {
        threading::SleepFor(time::Milliseconds(1));
        status = inoutRenderer.GetStatus(handle);
    }
    REQUIRE(status == Status::Ready);
}

void InitializeSession(rhi::DeviceHandle device,
                       rr::ReferenceTraversal traversal,
                       rr::Renderer& inoutRenderer,
                       rr::MaterialProgram& outProgram)
{
    constexpr usize REFERENCE_BUDGET_BYTES = usize{64} * 1024 * 1024;
    constexpr uint32 CPU_TILE_PIXELS = 256;
    REQUIRE(inoutRenderer.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
            Status::Ready);
    const rr::ReferenceRenderingOptions options{traversal,
                                                REFERENCE_BUDGET_BYTES,
                                                0,
                                                CPU_TILE_PIXELS,
                                                REFERENCE_BUDGET_BYTES};
    const Status enabled = traversal == rr::ReferenceTraversal::CpuOracle
                               ? inoutRenderer.EnableReferenceRendering(rhi::ShaderDescription{}, options)
                               : inoutRenderer.EnableReferenceRendering(shaders::renderer_reference::Compute(),
                                                                        shaders::renderer_reference_reduce::Compute(),
                                                                        options);
    REQUIRE(enabled == Status::Ready);
    REQUIRE(inoutRenderer.InitializeViews(shaders::renderer_composite::Vertex(),
                                          shaders::renderer_composite::Fragment()) == Status::Ready);
    REQUIRE(inoutRenderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                             shaders::renderer_output::Fragment(),
                                             shaders::renderer_shadow::Fragment()) == Status::Ready);
    const Status prewarmed = inoutRenderer.PrewarmLitProgram(shaders::renderer_lit::Vertex(),
                                                             shaders::renderer_lit::Fragment(),
                                                             shaders::renderer_lit_shadow::Fragment(),
                                                             outProgram);
    WaitUntilReady(inoutRenderer, outProgram, prewarmed);
}

rr::Snapshot CreateRoomSnapshot(rr::Renderer& inoutRenderer, rr::MaterialProgram program, const TwoRoomGeometry& rooms)
{
    rr::MeshDescription description{rooms.PositionsWorld.GetData(),
                                    rooms.PositionsWorld.GetSize(),
                                    rooms.Indices.GetData(),
                                    rooms.Indices.GetSize()};
    description.Normals = rooms.NormalsWorld.GetData();
    rr::SceneItem item;
    item.SourceId = ROOM_SOURCE_ID;
    WaitUntilReady(inoutRenderer, item.Geometry, inoutRenderer.CreateMesh(description, item.Geometry));
    rr::LitMaterialDescription material;
    material.Surface.Tint = {LAMBERT_ALBEDO, LAMBERT_ALBEDO, LAMBERT_ALBEDO, 1};
    material.Roughness = 1;
    material.Scattering.Model = format::MaterialModel::Diffuse;
    rr::LightSelection selection;
    const Status created = inoutRenderer.CreateLitMaterial(program, material, item.Surface, selection);
    WaitUntilReady(inoutRenderer, item.Surface, created);
    rr::Snapshot snapshot;
    REQUIRE(inoutRenderer.CreateSnapshot(&item, 1, snapshot) == Status::Ready);
    REQUIRE(inoutRenderer.Release(item.Surface) == Status::Ready);
    REQUIRE(inoutRenderer.Release(item.Geometry) == Status::Ready);
    return snapshot;
}

constexpr uint32 PIXELS_PER_RECEIVER = 16;
using ReferencePixels = StaticArray<rr::ReferencePixel, RECEIVER_COUNT * PIXELS_PER_RECEIVER>;

void TraceReference(rr::Renderer& inoutRenderer,
                    rr::MaterialProgram program,
                    rhi::SurfaceHandle surface,
                    const TwoRoomGeometry& geometry,
                    const rr::ReferenceCaptureDescription& description,
                    ReferencePixels& outPixels)
{
    rr::Snapshot snapshot = CreateRoomSnapshot(inoutRenderer, program, geometry);
    rr::ReferenceCapture capture;
    Status status = inoutRenderer.BeginReferenceCapture(snapshot, description, capture);
    REQUIRE((status == Status::Ready || status == Status::Pending));
    status = Status::Pending;
    const uint64 startedTicks = time::NowTicks();
    while (status == Status::Pending && time::NowTicks() - startedTicks < TIMEOUT_NANOSECONDS)
    {
        status = inoutRenderer.AdvanceReferenceCapture(capture, surface);
    }
    REQUIRE(status == Status::Ready);
    rr::ReferenceCaptureInfo info;
    REQUIRE(inoutRenderer.GetReferenceCaptureInfo(capture, info) == Status::Ready);
    REQUIRE(info.InvalidContributions == 0);
    REQUIRE(inoutRenderer.CopyReferencePixels(capture, outPixels.GetData(), outPixels.GetSize()) == Status::Ready);
    REQUIRE(inoutRenderer.Release(capture) == Status::Ready);
    REQUIRE(inoutRenderer.Release(snapshot) == Status::Ready);
}

ReceiverRadiances AverageReceivers(const ReferencePixels& pixels)
{
    ReceiverRadiances radiances{};
    for (usize pixel = 0; pixel < pixels.GetSize(); ++pixel)
    {
        // The receiver's Lambertian reflectance scales the radiance that arrives.
        radiances[pixel / PIXELS_PER_RECEIVER] += static_cast<float64>(pixels[pixel].Indirect.X) /
                                                  (static_cast<float64>(LAMBERT_ALBEDO) * PIXELS_PER_RECEIVER);
    }
    return radiances;
}
} // namespace

void BuildTwoRooms(DoorPose pose, TwoRoomGeometry& outGeometry)
{
    outGeometry = {};
    AddBox(ROOM_LOWER_WORLD, ROOM_UPPER_WORLD, true, outGeometry);
    AddBox({-WALL_HALF_THICKNESS_METRES, ROOM_LOWER_WORLD.Y, ROOM_LOWER_WORLD.Z},
           {WALL_HALF_THICKNESS_METRES, ROOM_UPPER_WORLD.Y, -DOORWAY_HALF_WIDTH_METRES},
           false,
           outGeometry);
    AddBox({-WALL_HALF_THICKNESS_METRES, ROOM_LOWER_WORLD.Y, DOORWAY_HALF_WIDTH_METRES},
           {WALL_HALF_THICKNESS_METRES, ROOM_UPPER_WORLD.Y, ROOM_UPPER_WORLD.Z},
           false,
           outGeometry);
    AddBox({-WALL_HALF_THICKNESS_METRES, DOORWAY_HEIGHT_METRES, -DOORWAY_HALF_WIDTH_METRES},
           {WALL_HALF_THICKNESS_METRES, ROOM_UPPER_WORLD.Y, DOORWAY_HALF_WIDTH_METRES},
           false,
           outGeometry);
    const float32 doorZWorld = pose == DoorPose::Open         ? OPEN_DOOR_Z_WORLD
                               : pose == DoorPose::HalfClosed ? HALF_CLOSED_DOOR_Z_WORLD
                                                              : 0;
    AddBox({-DOOR_HALF_THICKNESS_METRES, ROOM_LOWER_WORLD.Y, doorZWorld - DOOR_HALF_WIDTH_METRES},
           {DOOR_HALF_THICKNESS_METRES, DOOR_HEIGHT_METRES, doorZWorld + DOOR_HALF_WIDTH_METRES},
           false,
           outGeometry);
}

rr::DirectLight MakeTwoRoomLight() noexcept
{
    rr::DirectLight light;
    light.SourceId = LIGHT_SOURCE_ID;
    light.Kind = rr::LightKind::Point;
    light.Position = LIGHT_POSITION_WORLD;
    light.Intensity = LIGHT_CANDELA;
    light.Range = LIGHT_RANGE_METRES;
    return light;
}

StaticArray<RoomReceiver, RECEIVER_COUNT> MakeRoomReceivers() noexcept
{
    // Distances from the divider's centre plane, and rows away from and in front of the doorway, in metres. The first
    // two columns lie between the divider and the nearest probes.
    constexpr StaticArray<float32, 5> FLOOR_DISTANCES{{.08F, .15F, .45F, 1.05F, 2.1F}};
    constexpr StaticArray<float32, 3> FLOOR_ROWS{{-1.3F, .17F, 2.75F}};
    constexpr StaticArray<float32, 3> WALL_ROWS{{-1.3F, -.9F, 2.75F}};
    constexpr float32 WALL_RECEIVER_HEIGHT_METRES = 1.3F;
    StaticArray<RoomReceiver, RECEIVER_COUNT> receivers{};
    usize index = 0;
    for (const float32 side : {-1.F, 1.F})
    {
        for (const float32 row : FLOOR_ROWS)
        {
            for (const float32 distance : FLOOR_DISTANCES)
            {
                RoomReceiver& receiver = receivers[index];
                const float32 offsetWorld = side * distance;
                receiver.PositionWorld = math::Vector3{offsetWorld, 0, row};
                receiver.NormalWorld = math::Vector3{0, 1, 0};
                receiver.IsInDarkRoom = side > 0;
                ++index;
            }
        }
        for (const float32 row : WALL_ROWS)
        {
            RoomReceiver& receiver = receivers[index];
            const float32 offsetWorld = side * WALL_HALF_THICKNESS_METRES;
            receiver.PositionWorld = math::Vector3{offsetWorld, WALL_RECEIVER_HEIGHT_METRES, row};
            receiver.NormalWorld = math::Vector3{side, 0, 0};
            receiver.IsInDarkRoom = side > 0;
            ++index;
        }
    }
    return receivers;
}

void RoomReferenceTracer::Initialize(rhi::DeviceHandle device, rhi::SurfaceHandle surface)
{
    mSurface = surface;
    InitializeSession(device, rr::ReferenceTraversal::CpuOracle, mCpu.Renderer, mCpu.Program);
    InitializeSession(device, rr::ReferenceTraversal::GpuCompute, mGpu.Renderer, mGpu.Program);
}

void RoomReferenceTracer::Capture(const TwoRoomGeometry& geometry,
                                  const StaticArray<RoomReceiver, RECEIVER_COUNT>& receivers,
                                  RoomReference& outReference)
{
    constexpr float32 SENSOR_DISTANCE_METRES = .01F;
    constexpr uint32 SAMPLES = 256;
    constexpr uint64 SEED = 2386;
    StaticArray<rr::ReferenceProbeRay, RECEIVER_COUNT * PIXELS_PER_RECEIVER> rays{};
    for (usize pixel = 0; pixel < rays.GetSize(); ++pixel)
    {
        const RoomReceiver& receiver = receivers[pixel / PIXELS_PER_RECEIVER];
        rays[pixel].OriginWorld = receiver.PositionWorld + receiver.NormalWorld * SENSOR_DISTANCE_METRES;
        rays[pixel].DirectionWorld = -receiver.NormalWorld;
    }
    const rr::DirectLight light = MakeTwoRoomLight();
    rr::ReferenceCaptureDescription description;
    description.Width = PIXELS_PER_RECEIVER;
    description.Height = RECEIVER_COUNT;
    description.OrthographicCamera = true;
    description.ProbeRays = {rays.GetData(), rays.GetSize()};
    description.TargetSamples = SAMPLES;
    // Two scattering events: the receiver and one bounce, the live field's integral.
    description.MaxDepth = 2;
    description.Seed = SEED;
    description.Lights = &light;
    description.LightCount = 1;
    ReferencePixels cpu{};
    ReferencePixels gpu{};
    TraceReference(mCpu.Renderer, mCpu.Program, mSurface, geometry, description, cpu);
    TraceReference(mGpu.Renderer, mGpu.Program, mSurface, geometry, description, gpu);
    outReference = { .Cpu = AverageReceivers(cpu), .Gpu = AverageReceivers(gpu) };
    for (usize pixel = 0; pixel < cpu.GetSize(); ++pixel)
    {
        outReference.MaximumParityError =
            math::Max(outReference.MaximumParityError, math::Length(cpu[pixel].Radiance - gpu[pixel].Radiance));
    }
}

void BakeTwoRooms(const TwoRoomGeometry& geometry, RoomBake& outBake)
{
    constexpr uint32 BAKE_WORKERS = 4;
    resources::SceneDefinition scene;
    REQUIRE(scene.Materials.TryResize(1) == true);
    REQUIRE(scene.Meshes.TryResize(1) == true);
    REQUIRE(scene.Objects.TryResize(1) == true);
    REQUIRE(scene.Lights.TryResize(1) == true);
    resources::SceneMesh& mesh = scene.Meshes[0];
    REQUIRE(mesh.Positions.TryAddRange(geometry.PositionsWorld.AsView()) == true);
    REQUIRE(mesh.Normals.TryAddRange(geometry.NormalsWorld.AsView()) == true);
    REQUIRE(mesh.Texcoords.TryResize(geometry.PositionsWorld.GetSize()) == true);
    REQUIRE(mesh.Indices.TryAddRange(geometry.Indices.AsView()) == true);
    scene.Objects[0].SourceId = ROOM_SOURCE_ID;
    const rr::DirectLight light = MakeTwoRoomLight();
    scene.Lights[0].SourceId = light.SourceId;
    scene.Lights[0].IntensityRgb = light.Color * light.Intensity;
    scene.Lights[0].PositionWorld = light.Position;
    scene.Lights[0].Range = light.Range;
    rr::StaticLightingSurfaceDescription surface;
    surface.Tint = {LAMBERT_ALBEDO, LAMBERT_ALBEDO, LAMBERT_ALBEDO, 1};
    surface.Roughness = 1;
    surface.Scattering.Model = format::MaterialModel::Diffuse;
    rr::StaticLightingBakeDescription description;
    description.SamplesPerTriangle = 1; // The unused surface charts.
    description.MaxDepth = 2;
    description.SceneRevision = 1;
    description.DependencyRevision = 1;
    description.Surfaces = {&surface, 1};
    description.AnalyticLightIds = {&light.SourceId, 1};
    constexpr StaticArray<uint32, AXIS_COUNT> FIRST_PROBE{{6, 0, 4}};
    constexpr StaticArray<uint32, AXIS_COUNT> BAKED_COUNTS{
        {rr::MAX_GI_PROBE_AXIS_COUNT, PROBE_COUNTS[1], rr::MAX_GI_PROBE_AXIS_COUNT}};
    static_assert(FIRST_PROBE[0] + BAKED_COUNTS[0] <= PROBE_COUNTS[0]);
    static_assert(FIRST_PROBE[2] + BAKED_COUNTS[2] <= PROBE_COUNTS[2]);
    for (usize axis = 0; axis < AXIS_COUNT; ++axis)
    {
        const float32 offsetInCells = static_cast<float32>(FIRST_PROBE[axis]) + .5F;
        SetAxis(description.ProbeGrid.OriginWorld,
                axis,
                GetAxis(ROOM_LOWER_WORLD, axis) + offsetInCells * PROBE_SPACING_METRES);
    }
    description.ProbeGrid.Spacing = PROBE_SPACING_METRES;
    description.ProbeGrid.Counts = BAKED_COUNTS;
    threading::JobSystem jobs;
    REQUIRE(jobs.Initialize({ .WorkerCount = BAKE_WORKERS }) == threading::JobStatus::Ok);
    rr::StaticLightingBake bake;
    REQUIRE(bake.Submit(jobs, scene, description) == Status::Pending);
    REQUIRE(bake.Finish() == Status::Ready);
    rr::StaticGiProbeAtlas atlas;
    REQUIRE(bake.GetProbeAtlas(atlas) == Status::Ready);
    outBake.Pixels.Clear();
    REQUIRE(outBake.Pixels.TryAddRange(atlas.Pixels) == true);
    outBake.Grid = atlas.Grid;
    outBake.IrradianceScale = atlas.IrradianceScale;
}

namespace
{
constexpr float32 BYTE_MAXIMUM = 255;

float32 ReadBakeChannel(const RoomBake& bake, usize probe, usize texel, usize channel) noexcept
{
    const usize offset = (probe * LUDUS_GI_PROBE_TEXELS + texel) * format::TEXEL_BYTES + channel;
    return static_cast<float32>(bake.Pixels[offset]) / BYTE_MAXIMUM;
}

/// ComputeGiProbeVisibility of renderer_lit.luslh.
float32 ComputeBakeVisibility(const RoomBake& bake, usize probe, math::Vector3 offsetInCells) noexcept
{
    const math::Vector3 magnitude{math::Abs(offsetInCells.X), math::Abs(offsetInCells.Y), math::Abs(offsetInCells.Z)};
    usize axis = magnitude.Y >= magnitude.Z ? 1 : 2;
    if (magnitude.X >= magnitude.Y && magnitude.X >= magnitude.Z)
    {
        axis = 0;
    }
    const float32 distanceInCells = GetAxis(magnitude, axis);
    if (distanceInCells == 0)
    {
        return 1;
    }
    const usize face = 2 * axis + (GetAxis(offsetInCells, axis) < 0 ? 1 : 0);
    constexpr float32 LAST_TEXEL = LUDUS_GI_PROBE_FACE_WIDTH - 1;
    StaticArray<float32, 2> fraction{};
    StaticArray<usize, 2> texel{};
    for (usize i = 0; i < texel.GetSize(); ++i)
    {
        const float32 uv = GetAxis(offsetInCells, (axis + 1 + i) % AXIS_COUNT) / distanceInCells * .5F + .5F;
        const float32 footprint = math::Clamp(uv * LUDUS_GI_PROBE_FACE_WIDTH - .5F, 0.F, LAST_TEXEL);
        texel[i] = static_cast<usize>(footprint);
        fraction[i] = footprint - static_cast<float32>(texel[i]);
    }
    const usize faceTexel =
        LUDUS_GI_PROBE_FACES + face * LUDUS_GI_PROBE_FACE_TEXELS + texel[1] * LUDUS_GI_PROBE_FACE_WIDTH + texel[0];
    float32 coverage = 0;
    for (usize tap = 0; tap < QUAD_CORNERS; ++tap)
    {
        const float32 depthInCells = ReadBakeChannel(bake, probe, faceTexel, tap) * LUDUS_GI_PROBE_DEPTH_CELLS;
        if (depthInCells >= distanceInCells - LUDUS_GI_PROBE_DEPTH_BIAS_CELLS)
        {
            coverage += (tap % 2 == 1 ? fraction[0] : 1 - fraction[0]) * (tap / 2 == 1 ? fraction[1] : 1 - fraction[1]);
        }
    }
    return math::Clamp((coverage - LUDUS_GI_PROBE_MIN_VISIBLE_COVERAGE) / (1 - LUDUS_GI_PROBE_MIN_VISIBLE_COVERAGE),
                       0.F,
                       1.F);
}
} // namespace

float64 ReadRoomBake(const RoomBake& bake, const RoomReceiver& receiver) noexcept
{
    constexpr usize PROBE_CORNERS = 8;
    constexpr usize VALIDITY_CHANNEL = format::TEXEL_BYTES - 1;
    const math::Vector3 positionInGrid = (receiver.PositionWorld - bake.Grid.OriginWorld) / bake.Grid.Spacing;
    StaticArray<usize, AXIS_COUNT> first{};
    math::Vector3 clampedInGrid{};
    for (usize axis = 0; axis < AXIS_COUNT; ++axis)
    {
        // The baked lookup rejects receivers outside the probe hull. The live lookup clamps them, so clamp here too:
        // otherwise every floor receiver, half a cell below the lowest probes, would be dark.
        const float32 last = static_cast<float32>(bake.Grid.Counts[axis] - 1);
        const float32 coordinate = math::Clamp(GetAxis(positionInGrid, axis), 0.F, last);
        first[axis] = math::Min(static_cast<usize>(coordinate), static_cast<usize>(bake.Grid.Counts[axis]) - 2);
        SetAxis(clampedInGrid, axis, coordinate);
    }
    float64 sum = 0;
    float64 total = 0;
    for (usize corner = 0; corner < PROBE_CORNERS; ++corner)
    {
        float32 weight = 1;
        math::Vector3 cellInGrid{};
        StaticArray<usize, AXIS_COUNT> cell{};
        for (usize axis = 0; axis < AXIS_COUNT; ++axis)
        {
            const usize offset = corner >> axis & 1;
            cell[axis] = first[axis] + offset;
            const float32 fraction = GetAxis(clampedInGrid, axis) - static_cast<float32>(first[axis]);
            weight *= offset == 1 ? fraction : 1 - fraction;
            SetAxis(cellInGrid, axis, static_cast<float32>(cell[axis]));
        }
        const usize probe = cell[0] + bake.Grid.Counts[0] * (cell[1] + bake.Grid.Counts[1] * cell[2]);
        if (weight <= 0 || ReadBakeChannel(bake, probe, 0, VALIDITY_CHANNEL) == 0)
        {
            continue;
        }
        weight *= ComputeBakeVisibility(bake, probe, positionInGrid - cellInGrid);
        float32 irradiance = 0;
        for (usize axis = 0; axis < AXIS_COUNT; ++axis)
        {
            const float32 cosine = GetAxis(receiver.NormalWorld, axis);
            irradiance += ReadBakeChannel(bake, probe, 2 * axis + (cosine < 0 ? 1 : 0), 0) * cosine * cosine;
        }
        sum += static_cast<float64>(weight) * static_cast<float64>(irradiance);
        total += static_cast<float64>(weight);
    }
    return total > 0 ? sum * static_cast<float64>(bake.IrradianceScale) / (total * math::kPi) : 0;
}
} // namespace ludus::renderer_tests
