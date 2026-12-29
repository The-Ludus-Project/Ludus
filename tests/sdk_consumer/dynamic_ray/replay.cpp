#include "dynamic_motion.h"
#include "dynamic_query.h"
#include "dynamic_replay.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/ray_triangle.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/dynamic_ray_scene.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/rhi.h>
#include <ludus/runtime/resources/scene.h>

namespace ludus::testing::dynamic
{
Motion::Motion(const resources::SceneDefinition* worldOrNull)
{
    // The first two World placements share the source mesh. Attach a two-joint test surface to each
    // remaining placement. Its halves slide over one another at distinct depths, avoiding exact ties.
    for (usize i = 0; i < TRIANGLES; ++i)
    {
        const usize column = i % COLUMNS;
        const math::Vector3 baseMesh{static_cast<float32>(column) * CELL - 1,
                                     static_cast<float32>(i / COLUMNS) * CELL - 0.5F,
                                     (column < COLUMNS / 2 ? 0 : SEPARATION) + (column % 2 == 0 ? 0 : 2 * SEPARATION)};
        Positions[i * CORNERS] = baseMesh;
        Positions[i * CORNERS + 1] = baseMesh + math::Vector3{SIDE, 0, 0};
        Positions[i * CORNERS + 2] = baseMesh + math::Vector3{0, SIDE, 0};
        for (usize corner = 0; corner < CORNERS; ++corner)
        {
            const usize vertex = i * CORNERS + corner;
            Indices[vertex] = static_cast<uint32>(vertex);
            Skin[vertex].Palette[1] = 1;
            Skin[vertex].Weights[column < COLUMNS / 2 ? 0 : 1] = 1;
        }
    }
    for (usize i = 0; i < GEOMETRIES; ++i)
    {
        Geometry[i].Id = i + 1;
        Geometry[i].PositionsMesh = Positions;
        Geometry[i].Indices = Indices;
    }
    Geometry[1].Influences = Skin;
    Geometry[1].Palette = Palette;
    Geometry[1].MorphDeltasMesh = Deltas;
    Geometry[2].Influences = Skin;
    Other[1].Translation.Z = SEPARATION;
    Geometry[2].Palette = Other;
    for (usize i = 0; i < Items.GetSize(); ++i)
    {
        Items[i].SourceId = i + 1;
        Items[i].MeshToWorld.Translation.X = (static_cast<float32>(i) - 2) * 3;
    }
    if (worldOrNull != nullptr)
    {
        LUDUS_REQUIRE(worldOrNull->Objects.GetSize() == BASE_COUNT);
        for (const resources::SceneObject& object : worldOrNull->Objects)
        {
            bool isMatched = false;
            for (usize i = 0; i < BASE_COUNT; ++i)
            {
                if (Items[i].MeshToWorld.Translation.X == object.Transform.Translation.X)
                {
                    Items[i].SourceId = object.SourceId;
                    Items[i].MeshToWorld = object.Transform;
                    isMatched = true;
                }
            }
            LUDUS_REQUIRE(isMatched == true);
        }
        const resources::SceneMesh& mesh = worldOrNull->Meshes[worldOrNull->Objects[0].Mesh];
        Geometry[0].PositionsMesh = mesh.Positions;
        Geometry[0].Indices = mesh.Indices;
    }
    Items[MOVING].GeometryIndex = 1;
    Items[FIXED].GeometryIndex = 2;
}

DynamicRayFrame Motion::Apply(Step step, Route route, uint64 generation)
{
    Geometry[1].ShouldRebuild = false;
    if (step == Step::Move)
    {
        Items[0].MeshToWorld.Translation.X += CELL;
    }
    if (step >= Step::Small && step <= Step::Return)
    {
        float32 movement = 0;
        if (step == Step::Small)
        {
            movement = -CELL;
        }
        if (step == Step::Overlap)
        {
            movement = -1;
        }
        if (step == Step::Separate)
        {
            movement = 0.5F;
        }
        if (step == Step::HeldOut)
        {
            movement = -THRESHOLD_METRES;
        }
        Palette[1].Translation.X = movement;
        for (usize vertex = 0; vertex < VERTICES; ++vertex)
        {
            // Hold back a different fold. Only the outer rows of the right half slide past the left edge.
            const usize row = vertex / (COLUMNS * CORNERS);
            const bool isOuter = row < 2 || row >= ROWS - 2;
            const bool isFolded = step == Step::HeldOut && Positions[vertex].X >= 0 && isOuter == true;
            Deltas[vertex] = {isFolded == true ? -0.625F : 0, 0, movement * CELL};
        }
        Geometry[1].ShouldRebuild =
            route == Route::RebuildActor || (route == Route::Threshold && math::Abs(movement) >= THRESHOLD_METRES);
    }
    if (step == Step::Insert)
    {
        ++Count;
    }
    if (step == Step::Teleport)
    {
        Items[ADDED].MeshToWorld.Translation.X = FAR_X;
    }
    if (step == Step::Back)
    {
        Items[ADDED].MeshToWorld.Translation.X = 6;
    }
    if (step == Step::Remove)
    {
        --Count;
    }
    if (step == Step::Topology)
    {
        Geometry[1].Indices = {Indices.GetData(), LAST_PRIMITIVE};
    }
    if (step == Step::Mask)
    {
        Geometry[1].IsMasked = true;
        Items[MOVING].Opacity = 0;
    }
    if (step == Step::Reveal)
    {
        Items[MOVING].Opacity = 1;
    }
    if (step == Step::Mirror)
    {
        Items[1].MeshToWorld.Columns[0].X = -1;
        Items[1].MeshToWorld.Columns[2].Z = 0.001F;
    }
    if (step == Step::Rebase)
    {
        OriginWorld.X = REGION;
        for (DynamicRayInstance& item : Items)
        {
            item.RegionWorld.X = REGION;
        }
    }
    return {generation, Geometry, {Items.GetData(), Count}, OriginWorld, BYTE_LIMIT, route == Route::Rebuild};
}

void FillRays(Rays& outRays)
{
    LUDUS_REQUIRE(outRays.TryResize(RAYS) == true);
    constexpr usize TARGETS = BASE_COUNT + 2;
    constexpr StaticArray<float32, TARGETS> CENTERS{-6, -3, 0, 3, 6, FAR_X};
    for (usize i = 0; i < RAYS; ++i)
    {
        const usize lane = i % PRIMARY;
        const usize cell = lane % TRIANGLES;
        rhi::RayInput& ray = outRays[i];
        ray.Origin[0] =
            CENTERS[(lane / TRIANGLES) % CENTERS.GetSize()] + static_cast<float32>(cell % COLUMNS) * CELL - 1 + INSET;
        ray.Origin[1] = static_cast<float32>(cell / COLUMNS) * CELL - 0.5F + INSET + INSET * 0.5F;
        ray.Origin[2] = RAY_HEIGHT;
        ray.MaxDistance = RAY_HEIGHT * 2;
        ray.VisibilityOnly = i >= PRIMARY ? 1 : 0;
    }
}

} // namespace ludus::testing::dynamic

namespace ludus::testing
{
namespace
{
using namespace foundation;
using namespace graphics::renderer;
namespace rhi = graphics::rhi;
using Status = rhi::RasterStatus;
[[maybe_unused]] constexpr logging::LogCategory LOG_REPLAY{"RT3"};
constexpr int32 SKIPPED = 77;
constexpr uint64 WAIT_LIMIT = LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND;
using namespace dynamic;
void Trace(rhi::DeviceHandle device,
           rhi::RayQueryProgram program,
           const DynamicRayScene& scene,
           const Rays& rays,
           Results& outResults)
{
    rhi::RayQueryBatch batch;
    Status status = rhi::SubmitRayQueries(device, program, scene.GetScene(), rays.GetData(), rays.GetSize(), batch);
    const uint64 start = time::NowTicks();
    while (status == Status::Pending && time::NowTicks() - start < WAIT_LIMIT)
    {
        threading::YieldThread();
        status = rhi::GetStatus(device, batch);
    }
    LUDUS_REQUIRE(status == Status::Ready);
    LUDUS_REQUIRE(rhi::ReadRayResults(device, batch, outResults.GetData(), rays.GetSize()) == Status::Ready);
    LUDUS_REQUIRE(rhi::Destroy(device, batch) == Status::Ready);
}

struct Control final
{
    Results Hits;
    StaticArray<uint64, BASE_COUNT + 1> Ids{};
};

// While both actors are at their fixed poses, try one static BLAS for their combined surfaces. Keep
// rigid copies instanced. Split before animation or a topology edit. Charge regrouping to preparation.
struct StaticGroup final
{
    StaticArray<math::Vector3, VERTICES * 2> Positions{};
    StaticArray<uint32, VERTICES * 2> Indices{};
    StaticArray<DynamicRayGeometry, 2> Geometry{};
    StaticArray<DynamicRayInstance, BASE_COUNT> Items{};
    uint64 FixedId = 0;

    void Combine(const Motion& motion, DynamicRayFrame& inoutFrame)
    {
        FixedId = motion.Items[FIXED].SourceId;
        Geometry[0] = motion.Geometry[0];
        Geometry[1].Id = GEOMETRIES + 1;
        Geometry[1].PositionsMesh = Positions;
        Geometry[1].Indices = Indices;
        for (usize actor = MOVING; actor <= FIXED; ++actor)
        {
            const DynamicRayGeometry& input = motion.Geometry[motion.Items[actor].GeometryIndex];
            for (usize i = 0; i < VERTICES; ++i)
            {
                SkinnedVertex posed;
                const SkinnedVertex bind{ .Position = input.PositionsMesh[i] };
                LUDUS_REQUIRE(TrySkinVertex(input.Influences[i], input.Palette, bind, posed) == true);
                const usize offset = (actor - MOVING) * VERTICES + i;
                Positions[offset] = math::TransformPoint(motion.Items[actor].MeshToWorld, posed.Position);
                Indices[offset] = static_cast<uint32>(offset);
            }
        }
        for (usize i = 0; i < motion.Count - 1; ++i)
        {
            Items[i] = motion.Items[i == FIXED ? ADDED : i];
        }
        Items[MOVING].MeshToWorld = {};
        inoutFrame.Geometry = Geometry;
        inoutFrame.Instances = {Items.GetData(), motion.Count - 1};
    }
};

void CheckParity(const DynamicRayScene& scene, const Results& results, const Control& control, uint64 groupedId)
{
    const uint64 generation = scene.GetReport().Generation;
    for (usize i = 0; i < RAYS; ++i)
    {
        const rhi::RayResult& hit = results[i];
        const rhi::RayResult& expected = control.Hits[i];
        LUDUS_REQUIRE(hit.Hit == expected.Hit && hit.Hit == results[i % PRIMARY].Hit);
        if (i < PRIMARY && hit.Hit != 0)
        {
            LUDUS_REQUIRE(expected.Instance < control.Ids.GetSize());
            const bool isSecond = groupedId != 0 && hit.Instance == MOVING && hit.Primitive >= TRIANGLES;
            const uint64 source = isSecond == true ? groupedId : scene.GetSourceId(generation, hit.Instance);
            const usize primitive = isSecond == true ? hit.Primitive - TRIANGLES : hit.Primitive;
            LUDUS_REQUIRE(source == control.Ids[expected.Instance]);
            LUDUS_REQUIRE(primitive == expected.Primitive &&
                          math::Abs(hit.Distance - expected.Distance) < TOLERANCE_METRES);
        }
    }
}

// Independent of BLAS traversal, skinning and the RHI. Recover the posed vertices directly from the
// two translations and the morph. These two actors are spatially isolated from the rigid controls.
void CheckActors(const Motion& motion, const Rays& rays, const Results& hits)
{
    for (usize actor = MOVING; actor <= FIXED; ++actor)
    {
        const DynamicRayInstance& item = motion.Items[actor];
        const DynamicRayGeometry& geometry = motion.Geometry[item.GeometryIndex];
        for (usize lane = actor * TRIANGLES; lane < (actor + 1) * TRIANGLES; ++lane)
        {
            const rhi::RayInput& ray = rays[lane];
            const math::Vector3 originWorld{ray.Origin[0], ray.Origin[1], ray.Origin[2]};
            float32 closest = ray.MaxDistance;
            usize primitive = TRIANGLES;
            for (usize first = 0; first < geometry.Indices.GetSize(); first += CORNERS)
            {
                const usize joint = motion.Positions[first].X < 0 ? 0 : 1;
                const math::Vector3 shift = item.MeshToWorld.Translation + geometry.Palette[joint].Translation +
                                            (actor == MOVING ? motion.Deltas[first] : math::Vector3{});
                float32 distance = 0;
                math::Vector2 weights;
                if (math::TryIntersectRayTriangle(originWorld,
                                                  {0, 0, -1},
                                                  motion.Positions[first] + shift,
                                                  motion.Positions[first + 1] + shift,
                                                  motion.Positions[first + 2] + shift,
                                                  distance,
                                                  weights) == true &&
                    distance < closest && item.Opacity >= item.AlphaCutoff)
                {
                    primitive = first / CORNERS;
                    closest = distance;
                }
            }
            const rhi::RayResult& hit = hits[lane];
            LUDUS_REQUIRE((hit.Hit == 0) == (primitive == TRIANGLES));
            if (hit.Hit != 0)
            {
                LUDUS_REQUIRE(hit.Instance == actor && hit.Primitive == primitive &&
                              math::Abs(hit.Distance - closest) < TOLERANCE_METRES);
            }
        }
    }
}

void CheckWork(Step step, const DynamicRayReport& report, bool canUpdate)
{
    LUDUS_REQUIRE(report.PeakTotalBytes <= BYTE_LIMIT);
    if (step == Step::Initial)
    {
        LUDUS_REQUIRE(report.Built == GEOMETRIES && report.IsSceneBuilt == true);
    }
    else if ((step >= Step::Small && step <= Step::Return) || step == Step::Topology || step == Step::Mask)
    {
        LUDUS_REQUIRE(report.Reused == GEOMETRIES - 1 && report.IsSceneBuilt == true);
        const bool shouldRefit = canUpdate == true && step <= Step::Return;
        LUDUS_REQUIRE(report.Refitted == (shouldRefit == true ? 1U : 0U));
    }
    else
    {
        LUDUS_REQUIRE(report.Reused == GEOMETRIES);
        if (step == Step::Static || step == Step::Rebase)
        {
            LUDUS_REQUIRE(report.IsSceneBuilt == false && report.IsSceneRefitted == false);
        }
        else
        {
            const bool isTopology = step == Step::Insert || step == Step::Remove;
            LUDUS_REQUIRE(report.IsSceneRefitted == (canUpdate == true && isTopology == false));
        }
    }
}

using Controls = StaticArray<Control, STEPS>;

void RunRoute(rhi::DeviceHandle device,
              rhi::RayQueryProgram program,
              const resources::SceneDefinition* worldOrNull,
              const Rays& rays,
              Route route,
              bool canUpdate,
              Controls& inoutControls)
{
    DynamicRayScene scene(device);
    Motion motion(worldOrNull);
    Results hits;
    LUDUS_REQUIRE(hits.TryResize(RAYS) == true);
    StaticGroup group;
    uint64 generation = 0;
    for (usize index = 0; index < STEPS; ++index)
    {
        const Step step = static_cast<Step>(index);
        Control& control = inoutControls[index];
        if (step == Step::Remove)
        {
            // Reject a singular replacement after queuing it and prove the old instance still answers.
            DynamicRayFrame failed = motion.Apply(Step::Static, Route::Refit, ++generation);
            const math::Affine3 original = motion.Items[0].MeshToWorld;
            motion.Items[0].MeshToWorld.Columns[0] = {};
            LUDUS_REQUIRE(scene.Queue(failed) == Status::Pending);
            motion.Items[0].MeshToWorld = original;
            Trace(device, program, scene, rays, hits);
            CheckParity(scene, hits, inoutControls[index - 1], group.FixedId);
            Status rejected = Status::Pending;
            const uint64 queued = time::NowTicks();
            while (rejected == Status::Pending && time::NowTicks() - queued < WAIT_LIMIT)
            {
                threading::YieldThread();
                rejected = scene.Poll();
            }
            LUDUS_REQUIRE(rejected == Status::InvalidDescription);
            Trace(device, program, scene, rays, hits);
            CheckParity(scene, hits, inoutControls[index - 1], group.FixedId);
        }
        DynamicRayFrame frame = motion.Apply(step, route, ++generation);
        const uint64 start = time::NowTicks();
        group.FixedId = 0;
        if (route == Route::Grouped && (step < Step::Small || (step >= Step::Return && step < Step::Topology)))
        {
            group.Combine(motion, frame);
        }
        Status status = scene.Queue(frame);
        LUDUS_REQUIRE(status == Status::Pending);
        LUDUS_REQUIRE(scene.GetReport().Generation < generation);
        while (status == Status::Pending && time::NowTicks() - start < WAIT_LIMIT)
        {
            status = scene.Poll();
            if (status == Status::Pending)
            {
                threading::YieldThread();
            }
        }
        LUDUS_REQUIRE(status == Status::Ready);
        [[maybe_unused]] const uint64 ready = time::NowTicks();
        Trace(device, program, scene, rays, hits);
        [[maybe_unused]] const uint64 finished = time::NowTicks();
        const DynamicRayReport report = scene.GetReport();
        LUDUS_REQUIRE(report.Generation == generation);
        if (route == Route::Rebuild)
        {
            control.Hits = hits;
            for (usize i = 0; i < motion.Count; ++i)
            {
                control.Ids[i] = motion.Items[i].SourceId;
            }
            CheckActors(motion, rays, hits);
        }
        if (route == Route::Refit)
        {
            CheckWork(step, report, canUpdate);
        }
        CheckParity(scene, hits, control, group.FixedId);
        constexpr usize INSERT_RAY = BASE_COUNT * TRIANGLES + TRIANGLES / 2 + COLUMNS / 2;
        const bool isAtHome = step == Step::Insert || step == Step::Back;
        LUDUS_REQUIRE((hits[INSERT_RAY].Hit != 0) == isAtHome);
        LUDUS_REQUIRE((hits[INSERT_RAY + TRIANGLES].Hit != 0) == (step == Step::Teleport));
        LUDUS_LOG_INFO(LOG_REPLAY,
                       "frame {} {} {} {} {} {} {} {} {} {} {} {} {}",
                       static_cast<uint32>(route),
                       index,
                       report.Built,
                       report.Refitted,
                       report.Reused,
                       static_cast<uint32>(report.IsSceneBuilt),
                       static_cast<uint32>(report.IsSceneRefitted),
                       ready - start,
                       finished - ready,
                       finished - start,
                       report.PeakResidentBytes,
                       report.PeakScratchBytes,
                       report.PeakTotalBytes);
    }
}
} // namespace

int32 RunDynamicReplay(const resources::SceneDefinition* worldOrNull)
{
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Preferred.RayQueries = true;
    rhi::StartupInfo failure;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = 1, .Height = 1 }, description, device, surface, &failure);
    rhi::RayCapabilities capabilities;
    if ((started != rhi::DeviceStatus::Ready && (failure.Error == rhi::StartupError::InstanceUnavailable ||
                                                 failure.Error == rhi::StartupError::AdapterUnavailable)) ||
        (started == rhi::DeviceStatus::Ready && rhi::GetRayCapabilities(device, capabilities) == Status::Unsupported))
    {
        LUDUS_LOG_INFO(LOG_REPLAY, "[capability-unavailable:inline-ray-queries] RT3 requires native ray queries");
        rhi::Shutdown();
        return SKIPPED;
    }
    LUDUS_REQUIRE(started == rhi::DeviceStatus::Ready && capabilities.InlineQueries == true &&
                  capabilities.MaxRays >= RAYS);
    rhi::DeviceInfo information;
    LUDUS_REQUIRE(rhi::GetDeviceInfo(device, information) == rhi::DeviceStatus::Ready);
    LUDUS_LOG_INFO(LOG_REPLAY,
                   "device {} updates {}",
                   information.Adapter.Name.GetView(),
                   static_cast<uint32>(capabilities.Updates));
    rhi::RayQueryProgram program;
    LUDUS_REQUIRE(rhi::CreateRayQueryProgram(device, shaders::dynamic_query::Query(), program) == Status::Ready);
    Rays rays;
    FillRays(rays);
    Controls controls;
    for (const Route route : {Route::Rebuild, Route::Refit, Route::Threshold, Route::Grouped, Route::RebuildActor})
    {
        RunRoute(device, program, worldOrNull, rays, route, capabilities.Updates, controls);
    }
    LUDUS_REQUIRE(rhi::Destroy(device, program) == Status::Ready);
    rhi::Shutdown();
    return 0;
}
} // namespace ludus::testing
