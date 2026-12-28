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
constexpr uint64 TIMEOUT = 120 * time::NANOSECONDS_PER_SECOND;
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
        threading::YieldThread();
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
    renderer::AnalyticSurface mask;
    mask.SourceId = MASK_SOURCE_ID;
    mask.Kind = renderer::AnalyticSurfaceKind::PlanarMask;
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
    for (const bool isCut : {false, true})
    {
        if (ludus::testing::screens::BuildDoubleSlit(isCut, mask.Mask) == false)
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
