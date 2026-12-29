// Run a graph that reads the planar mask and detector frame queries (issue 4166) from an installed SDK, and compare its
// raw GPU records with plane geometry written out by hand. The graph never calls the detector's field estimator.
#include "planar_screen_fixture.h"
#include "renderer_composite.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <new>
#include <string_view>

namespace
{
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace format = ludus::content::render_graph_format;
namespace composite = ludus::shaders::renderer_composite;
using Status = rhi::RasterStatus;
using Package = core::UniquePtr<renderer::RenderGraphPackage>;
constexpr logging::LogCategory LOG_MASK{"PlanarMask"};
constexpr uint32 EXTENT = 64;
// Software Vulkan can compile the contour query pipelines on first submission. Give the worker time to finish.
constexpr uint64 TIMEOUT = 300 * time::NANOSECONDS_PER_SECOND;
constexpr int SKIPPED = 77;

// The bench: a mask in z = 0 with openings between INNER_WORLD and OUTER_WORLD on both sides, a point light in front
// and one row of cells behind. A segment from a cell to the light meets the mask at a third of the cell's x.
constexpr uint32 CELL_COUNT = 64;
constexpr uint32 EDGE_COUNT = 4;
constexpr uint32 EDGE_RECORD_COUNT = 8;
constexpr float32 OUTER_WORLD = 0.12F;
constexpr float32 INNER_WORLD = 0.08F;
constexpr float32 LIGHT_Z_WORLD = 0.5F;
constexpr float32 DETECTOR_Z_WORLD = -1;
constexpr float32 DETECTOR_WIDTH_WORLD = 0.9F;
constexpr float32 DETECTOR_HEIGHT_WORLD = 0.05F;
constexpr float32 WAVELENGTH_WORLD = 0.005F;
constexpr uint64 MASK_SOURCE_ID = 100;
constexpr uint64 LIGHT_SOURCE_ID = 700;
constexpr uint64 DETECTOR_SOURCE_ID = 900;
constexpr float32 TOLERANCE_WORLD = 2e-6F;
/// SceneQuery::Surface and Miss of scene_shader.luslh.
constexpr uint32 QUERY_MISS = 0;
constexpr uint32 QUERY_SURFACE = 1;
constexpr StaticArray<float32, EDGE_COUNT> BOUNDARIES_WORLD{{-OUTER_WORLD, -INNER_WORLD, INNER_WORLD, OUTER_WORLD}};
/// The opaque side of each boundary along x.
constexpr StaticArray<float32, EDGE_COUNT> OPAQUE_SIDES{{-1, 1, -1, 1}};

struct UintWord final
{
    uint32 X = 0;
    uint32 Y = 0;
    uint32 Z = 0;
    uint32 W = 0;
};
/// PlanarMaskCellRecord of planar_mask_records.luslh.
struct CellRecord final
{
    UintWord Closest;
    UintWord Blocked;
    UintWord Mapping;
    math::Vector4 OriginAndMinimumWorld;
    math::Vector4 DirectionAndMaximumWorld;
    math::Vector4 LocalAndSweep;
    math::Vector4 CenterAndAreaWorld;
    math::Vector4 HalfAxisXAndWindowX;
    math::Vector4 HalfAxisYAndWindowY;
};
/// PlanarMaskEdgeRecord of planar_mask_records.luslh.
struct EdgeRecord final
{
    UintWord Identity;
    math::Vector4 PointAndBoundaryLocal;
    math::Vector4 TangentAndCountWorld;
    math::Vector4 OpaqueSideWorld;
};

bool IsNear(float32 actual, float32 expected) noexcept
{
    return math::Abs(actual - expected) <= TOLERANCE_WORLD;
}
bool IsOpenAt(float32 xWorld) noexcept
{
    return math::Abs(xWorld) > INNER_WORLD && math::Abs(xWorld) < OUTER_WORLD;
}

template <typename Poll>
bool WaitUntilReady(std::string_view operation, Status status, Poll poll) noexcept
{
    const uint64 start = time::NowTicks();
    while (status == Status::Pending && time::NowTicks() - start < TIMEOUT)
    {
        threading::SleepFor(time::Milliseconds(1));
        status = poll();
    }
    if (status != Status::Ready)
    {
        LUDUS_LOG_ERROR(LOG_MASK, "{} returned status {}", operation, static_cast<uint32>(status));
    }
    return status == Status::Ready;
}

Package LoadPackage(std::string_view directoryName, std::string_view filename) noexcept
{
    renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
    Package package{allocationOrNull};
    filesystem::Directory directory;
    filesystem::File file;
    Array<uint8> bytes;
    if (package.Get() == nullptr || directory.Open(directoryName).Succeeded() == false ||
        directory.OpenRead(filename, file).Succeeded() == false || file.Size() > format::MAX_PACKAGE_BYTES ||
        bytes.TryResize(static_cast<usize>(file.Size())) == false)
    {
        return {};
    }
    const filesystem::ReadResult read = file.ReadAt(0, MakeSpan(bytes));
    if (read.Outcome.Succeeded() == false || read.BytesRead != bytes.GetSize() ||
        package->Decode(bytes) != renderer::RenderGraphPackageStatus::Ready)
    {
        return {};
    }
    return package;
}

/// Copy the graph's one persistent buffer of this size.
template <typename Record, usize Count>
bool ReadRecords(rhi::DeviceHandle device,
                 const renderer::RenderGraph& graph,
                 uint32 resourceCount,
                 StaticArray<Record, Count>& outRecords) noexcept
{
    for (uint32 resource = 0; resource < resourceCount; ++resource)
    {
        rhi::BufferHandle buffer;
        usize byteCount = 0;
        if (graph.GetPersistentBuffer(resource, buffer, byteCount) != Status::Ready || byteCount != sizeof(outRecords))
        {
            continue;
        }
        rhi::ReadbackTicket ticket;
        const Status requested = rhi::RequestBufferReadback(device, buffer, 0, sizeof(outRecords), ticket);
        if (WaitUntilReady("readback", requested, [&] { return rhi::GetStatus(device, ticket); }) == false)
        {
            return false;
        }
        const Status copied =
            rhi::CopyReadback(device, ticket, reinterpret_cast<uint8*>(outRecords.GetData()), sizeof(outRecords));
        return rhi::Release(device, ticket) == Status::Ready && copied == Status::Ready;
    }
    LUDUS_LOG_ERROR(LOG_MASK, "The graph has no persistent buffer of {} bytes", sizeof(outRecords));
    return false;
}

/// Four boundaries of the only surface in ascending x, then four empty slots. The installed CPU reference agrees.
bool CheckEdges(const StaticArray<EdgeRecord, EDGE_RECORD_COUNT>& records,
                const renderer::AnalyticSurface& surface) noexcept
{
    for (uint32 index = 0; index < EDGE_RECORD_COUNT; ++index)
    {
        const EdgeRecord& record = records[index];
        renderer::AnalyticEdge edge;
        bool isEqual = record.Identity.W == (index < EDGE_COUNT ? 1U : 0U);
        if (index < EDGE_COUNT)
        {
            isEqual = isEqual == true && record.Identity.Y == index && record.Identity.Z == MASK_SOURCE_ID &&
                      IsNear(record.PointAndBoundaryLocal.X, BOUNDARIES_WORLD[index]) == true &&
                      IsNear(record.PointAndBoundaryLocal.Z, 0) == true &&
                      IsNear(math::Abs(record.TangentAndCountWorld.Y), 1) == true &&
                      IsNear(record.OpaqueSideWorld.X, OPAQUE_SIDES[index]) == true &&
                      renderer::TryGetAnalyticEdge({&surface, 1}, 0, index, edge) == true &&
                      edge.BoundaryId == record.Identity.Y &&
                      IsNear(static_cast<float32>(edge.PointWorld.X), BOUNDARIES_WORLD[index]) == true;
        }
        if (isEqual == false)
        {
            LUDUS_LOG_ERROR(LOG_MASK,
                            "Edge slot {}: valid {}, boundary {}, x {}, opaque side {}",
                            index,
                            record.Identity.W,
                            record.Identity.Y,
                            record.PointAndBoundaryLocal.X,
                            record.OpaqueSideWorld.X);
            return false;
        }
    }
    return true;
}

/// Every cell's footprint, inverse mapping and line of sight to the light.
bool CheckCells(const StaticArray<CellRecord, CELL_COUNT>& records, const renderer::AnalyticSurface& mask) noexcept
{
    constexpr float32 CELL_WIDTH_WORLD = DETECTOR_WIDTH_WORLD / static_cast<float32>(CELL_COUNT);
    // The mask divides the segment from the detector to the light in this ratio.
    constexpr float32 TOWARD_LIGHT = DETECTOR_Z_WORLD / (DETECTOR_Z_WORLD - LIGHT_Z_WORLD);
    uint32 openCells = 0;
    for (uint32 cell = 0; cell < CELL_COUNT; ++cell)
    {
        const CellRecord& record = records[cell];
        const float32 centerWorld = (static_cast<float32>(cell) + 0.5F) * CELL_WIDTH_WORLD - DETECTOR_WIDTH_WORLD / 2;
        const float32 pierceWorld = centerWorld * (1 - TOWARD_LIGHT);
        const bool isOpen = IsOpenAt(pierceWorld);
        const uint32 query = isOpen == true ? QUERY_MISS : QUERY_SURFACE;
        const float32 depthWorld = LIGHT_Z_WORLD - DETECTOR_Z_WORLD;
        const float32 distanceWorld = TOWARD_LIGHT * math::Sqrt(centerWorld * centerWorld + depthWorld * depthWorld);
        const auto toWorld = [](math::Vector4 value) noexcept -> math::Vector3d {
            return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
        };
        const renderer::AnalyticScreenSegment segment =
        {
            .OriginWorld = toWorld(record.OriginAndMinimumWorld),
            .DirectionWorld = toWorld(record.DirectionAndMaximumWorld),
            .MinDistanceWorld = static_cast<float64>(record.OriginAndMinimumWorld.W),
            .MaxDistanceWorld = static_cast<float64>(record.DirectionAndMaximumWorld.W),
        };
        renderer::AnalyticSurfaceHit hit;
        const bool isHit = renderer::TryTraceAnalyticSurfaces({&mask, 1},
                                                              segment.OriginWorld,
                                                              segment.DirectionWorld,
                                                              segment.MinDistanceWorld,
                                                              segment.MaxDistanceWorld,
                                                              hit);
        const bool isEqual =
            isHit == (isOpen == false) && renderer::IsAnalyticScreenSegmentBlocked({&mask, 1}, segment) == isHit &&
            (isHit == false || (hit.SourceId == record.Closest.Z && record.Blocked.W == 1 &&
                                IsNear(static_cast<float32>(hit.DistanceWorld), record.LocalAndSweep.Z) == true)) &&
            IsNear(record.CenterAndAreaWorld.X, centerWorld) == true &&
            IsNear(record.CenterAndAreaWorld.Z, DETECTOR_Z_WORLD) == true &&
            IsNear(record.CenterAndAreaWorld.W, CELL_WIDTH_WORLD * DETECTOR_HEIGHT_WORLD) == true &&
            IsNear(math::Abs(record.HalfAxisXAndWindowX.X), CELL_WIDTH_WORLD / 2) == true && record.Mapping.X == cell &&
            record.Mapping.Y == cell && record.Mapping.Z == 0 &&
            (cell >= EDGE_COUNT || (record.LocalAndSweep.W == BOUNDARIES_WORLD[cell] && record.Mapping.W == 0)) &&
            record.Mapping.W == (IsOpenAt(record.LocalAndSweep.W) == true ? 1U : 0U) && record.Closest.X == query &&
            record.Blocked.X == query && record.Blocked.Y == query && record.Blocked.Z == query &&
            (isOpen == true || IsNear(record.LocalAndSweep.Z, distanceWorld) == true);
        if (isEqual == false)
        {
            LUDUS_LOG_ERROR(LOG_MASK,
                            "Cell {} at x {} crosses the mask at {}: closest {}, visibility {}, screens {}, legs {}, "
                            "cells {} and {}, distance {} of {}",
                            cell,
                            record.CenterAndAreaWorld.X,
                            pierceWorld,
                            record.Closest.X,
                            record.Blocked.X,
                            record.Blocked.Y,
                            record.Mapping.Z,
                            record.Mapping.X,
                            record.Mapping.Y,
                            record.LocalAndSweep.Z,
                            distanceWorld);
            return false;
        }
        openCells += isOpen == true ? 1 : 0;
    }
    LUDUS_LOG_INFO(LOG_MASK, "{} of {} cells see the light through an opening", openCells, CELL_COUNT);
    // The middle cells face the opaque strip.
    return openCells > 0 && openCells < CELL_COUNT && records[CELL_COUNT / 2].Closest.X == QUERY_SURFACE;
}

bool CheckContourEdges(const StaticArray<EdgeRecord, EDGE_RECORD_COUNT>& edges,
                       BorrowedView<const renderer::AnalyticSurface> surfaces) noexcept
{
    const uint32 count = surfaces[0].Mask.SegmentCount;
    if (count != EDGE_COUNT && count != EDGE_RECORD_COUNT)
    {
        return false;
    }
    for (uint32 index = 0; index < EDGE_RECORD_COUNT; ++index)
    {
        const EdgeRecord& record = edges[index];
        if (index >= count)
        {
            if (record.Identity.W != 0)
            {
                return false;
            }
            continue;
        }
        renderer::AnalyticEdge owner;
        if (renderer::TryGetContourEdge(surfaces, { .SurfaceIndex = 0, .SegmentIndex = index }, owner) == false)
        {
            return false;
        }
        const renderer::AnalyticScreenSegment leg =
        {
            .OriginWorld = owner.PointWorld,
            .DirectionWorld = {0, 0, 1},
            .MaxDistanceWorld = 1,
        };
        const auto matches = [](math::Vector4 actual, math::Vector3d expected) noexcept {
            return IsNear(actual.X, static_cast<float32>(expected.X)) == true &&
                   IsNear(actual.Y, static_cast<float32>(expected.Y)) == true &&
                   IsNear(actual.Z, static_cast<float32>(expected.Z)) == true;
        };
        if (record.Identity.W != 1 || record.Identity.X != 0 || record.Identity.Y != index ||
            record.Identity.Z != MASK_SOURCE_ID || record.TangentAndCountWorld.W != static_cast<float32>(count) ||
            matches(record.PointAndBoundaryLocal, owner.PointWorld) == false ||
            IsNear(record.PointAndBoundaryLocal.W, static_cast<float32>(owner.LengthWorld)) == false ||
            matches(record.TangentAndCountWorld, owner.TangentWorld) == false ||
            matches(record.OpaqueSideWorld, owner.OpaqueSideWorld) == false || record.OpaqueSideWorld.W != 0 ||
            renderer::IsAnalyticScreenSegmentBlocked(surfaces, leg, &owner) == true)
        {
            LUDUS_LOG_ERROR(LOG_MASK,
                            "Invalid contour side {} of {}, owned leg {}",
                            index,
                            count,
                            record.OpaqueSideWorld.W);
            return false;
        }
    }
    return true;
}

bool CheckContours(const StaticArray<CellRecord, CELL_COUNT>& cells,
                   BorrowedView<const renderer::AnalyticSurface> surfaces,
                   bool isPlate) noexcept
{
    constexpr usize GRID = 4;
    constexpr StaticArray<float32, GRID> U{{0, 0.05F, 0.05F + 0.001F, 0.11F}};
    constexpr StaticArray<float32, GRID> V{{0, 0.03F, 0.03F + 0.001F, 0.03F - 0.001F}};
    constexpr usize RIM = 1;
    constexpr usize OUTSIDE_V = 2;
    constexpr usize OUTSIDE_PLATE = GRID - 1;
    for (uint32 index = 0; index < CELL_COUNT; ++index)
    {
        const CellRecord& record = cells[index];
        const usize column = index % GRID;
        const usize row = (index / GRID) % GRID;
        const usize quadrant = index / (GRID * GRID);
        const float32 x = quadrant % 2 == 0 ? U[column] : -U[column];
        const float32 y = quadrant < 2 ? V[row] : -V[row];
        const bool isOpening = column == 0 && row != RIM && row != OUTSIDE_V;
        const bool isClear = isOpening == true || (isPlate == true && column == OUTSIDE_PLATE);
        const bool hasBlocker = surfaces.GetSize() == 2 && x >= 0;
        const bool isBlocked = isClear == false || hasBlocker == true;
        const uint32 expected = isBlocked == true ? QUERY_SURFACE : QUERY_MISS;
        const renderer::AnalyticScreenSegment ray =
        {
            .OriginWorld = {static_cast<float64>(x), static_cast<float64>(y), -1},
            .DirectionWorld = {0, 0, 1},
            .MaxDistanceWorld = 2,
        };
        renderer::AnalyticSurfaceHit hit;
        const bool isHit = renderer::TryTraceAnalyticSurfaces(surfaces, ray.OriginWorld, ray.DirectionWorld, 0, 2, hit);
        const uint64 source = hasBlocker == true ? surfaces[1].SourceId : surfaces[0].SourceId;
        const float32 distance = hasBlocker == true ? 0.5F : 1.0F;
        if (record.OriginAndMinimumWorld.X != x || record.OriginAndMinimumWorld.Y != y || isHit != isBlocked ||
            renderer::IsAnalyticScreenSegmentBlocked(surfaces, ray) != isBlocked || record.Closest.X != expected ||
            record.Blocked.X != expected || record.Blocked.Y != expected ||
            record.Mapping.W != (isClear == true ? 1U : 0U) || record.Mapping.Z != 0 ||
            (isBlocked == true &&
             (hit.SourceId != source || record.Closest.Z != source || record.Blocked.W != 1 ||
              hit.DistanceWorld != static_cast<float64>(distance) || record.LocalAndSweep.Z != distance ||
              record.Closest.W != (hit.IsFrontFace == true ? 1U : 0U))))
        {
            LUDUS_LOG_ERROR(LOG_MASK,
                            "Contour probe {} failed at ({}, {}): hit {}, source {}, visibility {}, screen {}, owned "
                            "{}, membership {}, decode {}",
                            index,
                            x,
                            y,
                            record.Closest.X,
                            record.Closest.Z,
                            record.Blocked.X,
                            record.Blocked.Y,
                            record.Mapping.Z,
                            record.Mapping.W,
                            record.Blocked.W);
            return false;
        }
    }
    LUDUS_LOG_INFO(LOG_MASK,
                   "{} contour probes passed, plate {}, surfaces {}",
                   CELL_COUNT,
                   isPlate,
                   surfaces.GetSize());
    return true;
}

bool RunGraph(rhi::DeviceHandle device, rhi::SurfaceHandle surface, Package package) noexcept
{
    const uint32 resourceCount = static_cast<uint32>(package->GetPlan().Resources.GetSize());
    renderer::RenderGraphActivation activation;
    if (activation.Initialize(device, package->GetInterfaceIdentity(), composite::Vertex(), composite::Fragment()) !=
            Status::Ready ||
        activation.Resize(EXTENT, EXTENT) != Status::Ready ||
        WaitUntilReady("staging the package", activation.Stage(Move(package)), [&] { return activation.Poll(); }) ==
            false)
    {
        return false;
    }
    constexpr usize MAX_SURFACES = 2;
    StaticArray<renderer::AnalyticSurface, MAX_SURFACES> surfaces{{
        { .SourceId = MASK_SOURCE_ID, .Kind = renderer::AnalyticSurfaceKind::PlanarMask },
        { .SourceId = MASK_SOURCE_ID + 1, .Kind = renderer::AnalyticSurfaceKind::HalfPlane },
    }};
    surfaces[1].ShapeToWorld.Translation.Z = -0.5F;
    renderer::AnalyticSurface& mask = surfaces[0];
    renderer::DirectLight light;
    light.SourceId = LIGHT_SOURCE_ID;
    light.Kind = renderer::LightKind::Point;
    light.Position = {0, 0, LIGHT_Z_WORLD};
    renderer::VirtualDetector detector;
    detector.SourceId = DETECTOR_SOURCE_ID;
    detector.CenterWorld = {0, 0, DETECTOR_Z_WORLD};
    detector.WidthWorld = DETECTOR_WIDTH_WORLD;
    detector.HeightWorld = DETECTOR_HEIGHT_WORLD;
    detector.WavelengthWorld = WAVELENGTH_WORLD;
    detector.Columns = CELL_COUNT;
    detector.Rows = 1;
    renderer::SceneShaderInputs scene;
    scene.Lights = {&light, 1};
    scene.AnalyticSurfaces = {&mask, 1};
    scene.DetectorOrNull = &detector;
    renderer::ViewDescription camera;
    camera.OrthographicCamera = true;
    renderer::RenderGraphReport report;
    const BorrowedView<const renderer::RenderGraphItem> noItems{};
    uint64 revision = 0;
    enum class Fixture : uint8
    {
        Strips,
        Slits,
        Plane,
        Plate,
        Reversed,
        Blocker
    };
    for (const Fixture fixture :
         {Fixture::Strips, Fixture::Slits, Fixture::Plane, Fixture::Plate, Fixture::Reversed, Fixture::Blocker})
    {
        const bool isContour = fixture != Fixture::Strips && fixture != Fixture::Slits;
        const bool isPlate = fixture != Fixture::Plane;
        mask.ShapeToWorld.Columns[2].Z = fixture == Fixture::Reversed ? -1.0F : 1.0F;
        scene.AnalyticSurfaces = {surfaces.GetData(), fixture == Fixture::Blocker ? 2U : 1U};
        const bool isBuilt = isContour == true
                                 ? ludus::testing::screens::BuildRectangle(isPlate, mask.Mask)
                                 : ludus::testing::screens::BuildDoubleSlit(fixture == Fixture::Slits, mask.Mask);
        if (isBuilt == false)
        {
            return false;
        }
        ++revision;
        const Status updated = activation.Update({},
                                                 noItems,
                                                 {&camera, 1},
                                                 revision,
                                                 renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                 report,
                                                 &scene);
        if (WaitUntilReady("publishing the scene", updated, [&] { return activation.Poll(); }) == false)
        {
            return false;
        }
        renderer::RenderGraph* graphOrNull = activation.GetActiveOrNull();
        rhi::SubmissionToken completion;
        if (graphOrNull == nullptr || graphOrNull->Render(surface, EXTENT, EXTENT, completion) != Status::Ready ||
            WaitUntilReady("waiting for submission", Status::Pending, [&] {
                return rhi::GetStatus(device, completion);
            }) == false)
        {
            return false;
        }
        StaticArray<EdgeRecord, EDGE_RECORD_COUNT> edges{};
        StaticArray<CellRecord, CELL_COUNT> cells{};
        if (isContour == true)
        {
            if (ReadRecords(device, *graphOrNull, resourceCount, edges) == false ||
                CheckContourEdges(edges, scene.AnalyticSurfaces) == false ||
                ReadRecords(device, *graphOrNull, resourceCount, cells) == false ||
                CheckContours(cells, scene.AnalyticSurfaces, isPlate) == false)
            {
                return false;
            }
            continue;
        }
        if (ReadRecords(device, *graphOrNull, resourceCount, edges) == false ||
            ReadRecords(device, *graphOrNull, resourceCount, cells) == false || CheckEdges(edges, mask) == false ||
            CheckCells(cells, mask) == false)
        {
            return false;
        }
    }
    return true;
}

int Run(std::string_view directory, std::string_view filename) noexcept
{
    Package package = LoadPackage(directory, filename);
    if (package.Get() == nullptr)
    {
        LUDUS_LOG_ERROR(LOG_MASK, "Could not decode {}", filename);
        return 1;
    }
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::StartupInfo failure;
    if (rhi::CreateDevice({}, { .Width = EXTENT, .Height = EXTENT }, description, device, surface, &failure) !=
        rhi::DeviceStatus::Ready)
    {
        if (failure.Error != rhi::StartupError::AdapterUnavailable)
        {
            return 1;
        }
        LUDUS_LOG_INFO(LOG_MASK, "[capability-unavailable:compute-storage] No graphics adapter");
        return SKIPPED;
    }
    rhi::DeviceInfo info;
    if (rhi::GetDeviceInfo(device, info) != rhi::DeviceStatus::Ready)
    {
        return 1;
    }
    LUDUS_LOG_INFO(LOG_MASK, "Adapter {}", info.Adapter.Name.GetData());
    return RunGraph(device, surface, Move(package)) == true ? 0 : 1;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    constexpr int ARGUMENTS = 3;
    if (argumentCount != ARGUMENTS)
    {
        return 1;
    }
    static_cast<void>(logging::LogSystem::Initialize({ .EnableFile = false, .Directory = {} }));
    const int result = Run(arguments[1], arguments[2]);
    rhi::Shutdown();
    static_cast<void>(logging::LogSystem::Shutdown());
    return result;
}
