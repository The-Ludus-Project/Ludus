// Measure a saved diffraction World (issues 4165 and 4167) through the installed SDK: read its screens, point light and
// virtual detector from the authored file, measure them with the installed CPU reference, compare that with an exact
// solution, then run the installed Virtual detector graph and compare its raw cells with the CPU reference.
//
// The World reader accepts what those experiments hold: half-planes turned about Z only or one unturned planar mask,
// one point light and one detector without rotation or scale. The mixed experiment also has a built-in plane
// turned 90 degrees about X, and a translated Field. See mixed.cpp for the shared estimator control.
#include "experiment.h"
#include "renderer_composite.h"
#include <ludus/foundation/hash/sha256.hpp>

#include <ludus/content/render_graph_format/runtime_package.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/graphics/renderer/measurement.hpp>
#include <ludus/graphics/renderer/optical_slice.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <new>
#include <string_view>

namespace diffraction
{
namespace composite = ludus::shaders::renderer_composite;
constexpr int SKIPPED = 77;
constexpr uint64 TIMEOUT = 120 * time::NANOSECONDS_PER_SECOND;
constexpr usize MAX_WORLD_BYTES = usize{64} * 1024;
constexpr usize CELL_BUFFER_BYTES = usize{LUDUS_DETECTOR_MAX_CELLS} * LUDUS_DETECTOR_CELL_BYTES;
/// The default device's transfer ring holds this much per copy.
constexpr usize READBACK_BYTES = usize{192} * 1024;
constexpr float64 HALF_TURN_DEGREES = 180;
/// CPU against the exact solution: 0.012 / kL for each edge, and the transition function's accuracy.
constexpr float64 POINT_ERROR_SCALE = 0.012;
constexpr float64 EXACT_TOLERANCE = 1e-6;
/// GPU against CPU: the detector's parity contract.
constexpr float64 FIELD_TOLERANCE = 1.5e-3;
constexpr float64 POWER_TOLERANCE = 4e-3;
/// Reference cells of the middle row: each exact edge field costs milliseconds.
constexpr usize REFERENCE_COLUMN_STRIDE = 6;
/// The World's grid with more samples per cell needs fewer cells.
constexpr uint32 FOOTPRINT_CELLS = 61;
constexpr uint32 CALIBRATION_CELLS = 5;
constexpr float32 DETECTOR_SHIFT_WORLD = 0.1F;
constexpr float64 POSITION_TOLERANCE_WORLD = 1e-6;
/// About 25 cells for each fringe of the double slit.
constexpr uint32 PROFILE_CELLS = 801;
/// The light's place for the off-axis comparison. The screen and the detector stay where the World has them.
constexpr math::Vector3d OFF_AXIS_SOURCE_WORLD{0.03, 0.05, 0.5};
/// How far a power without interference must miss the measurement somewhere: over a hundred times any admitted error.
constexpr float64 MINIMUM_INTERFERENCE = 0.1;
constexpr float64 BOUNDARY_TOLERANCE_WORLD = 1e-7;

// A quad on the illuminated side of the saved knife-edge World blocks only some source connections.
constexpr StaticArray<math::Vector3, QUAD_VERTICES> BLOCKER_WORLD{
    {{0.025F, -0.025F, 0.25F}, {0.045F, -0.025F, 0.25F}, {0.045F, 0.025F, 0.25F}, {0.025F, 0.025F, 0.25F}}};
constexpr uint64 BLOCKER_ID = 100;
bool Refuse(std::string_view reason) noexcept
{
    LUDUS_LOG_ERROR(LOG_DIFFRACTION, "{}", reason);
    return false;
}
bool ReadNumber(JsonValue values, std::string_view key, float64& outNumber) noexcept
{
    return values.Get(key).Number(outNumber);
}
bool ReadCount(JsonValue values, std::string_view key, uint32& outCount) noexcept
{
    uint64 count = 0;
    if (values.Get(key).Integer(count) == false || count > LUDUS_DETECTOR_MAX_CELLS)
    {
        return false;
    }
    outCount = static_cast<uint32>(count);
    return true;
}
/// Only the built-in plane turns about X.
bool ReadPlacement(JsonValue transform, bool isPlane, Placement& outPlacement) noexcept
{
    Placement placement;
    if (ReadNumber(transform, "x", placement.PositionWorld.X) == false ||
        ReadNumber(transform, "y", placement.PositionWorld.Y) == false ||
        ReadNumber(transform, "z", placement.PositionWorld.Z) == false ||
        ReadNumber(transform, "rz", placement.TurnDegrees) == false)
    {
        return Refuse("A Transform has no numeric x, y, z or rz.");
    }
    for (const std::string_view key : {"rx", "ry"})
    {
        float64 angle = 0;
        constexpr float64 QUARTER_TURN = 90;
        const float64 expected = key == "rx" && isPlane == true ? QUARTER_TURN : 0;
        if (ReadNumber(transform, key, angle) == false || angle != expected)
        {
            return Refuse("Set rx to 90 for the receiver plane and keep other X and Y angles at zero.");
        }
    }
    for (const std::string_view key : {"sx", "sy", "sz"})
    {
        float64 scale = 0;
        if (ReadNumber(transform, key, scale) == false || scale != 1)
        {
            return Refuse("Keep the experiment's entities at scale 1.");
        }
    }
    outPlacement = placement;
    return true;
}
math::Vector3 ToFloat(math::Vector3d value) noexcept
{
    return {static_cast<float32>(value.X), static_cast<float32>(value.Y), static_cast<float32>(value.Z)};
}
bool AddScreen(const wave_test::Screen& screen, const Boundary& boundary, Experiment& inoutExperiment) noexcept
{
    usize& count = inoutExperiment.Reference.ScreenCount;
    if (count == wave_test::MAX_SCREENS)
    {
        return Refuse("Use at most four screen edges.");
    }
    inoutExperiment.Reference.Screens[count] = screen;
    inoutExperiment.Boundaries[count] = boundary;
    ++count;
    return true;
}
/// Read a mask's openings and add the half-plane beyond each of their ends.
bool ReadMask(JsonValue surface,
              const Placement& placement,
              renderer::AnalyticSurface& inoutScreen,
              Experiment& inoutExperiment) noexcept
{
    struct OpeningKeys final
    {
        std::string_view Begin;
        std::string_view End;
    };
    constexpr StaticArray<OpeningKeys, renderer::MAX_PLANAR_MASK_OPENINGS> KEYS{{
        {"opening1Begin", "opening1End"},
        {"opening2Begin", "opening2End"},
    }};
    bool isOpenBelow = true;
    bool isOpenAbove = true;
    renderer::PlanarMask& mask = inoutScreen.Mask;
    if (inoutExperiment.SurfaceCount != 0 || placement.TurnDegrees != 0 ||
        ReadCount(surface, "maskOpenings", mask.OpeningCount) == false || mask.OpeningCount == 0 ||
        mask.OpeningCount > KEYS.GetSize() || surface.Get("maskOpenBelow").Boolean(isOpenBelow) == false ||
        surface.Get("maskOpenAbove").Boolean(isOpenAbove) == false || isOpenBelow == true || isOpenAbove == true)
    {
        return Refuse("Use one unturned planar mask, whose openings have both ends, as the only screen.");
    }
    for (uint32 index = 0; index < mask.OpeningCount; ++index)
    {
        float64 begin = 0;
        float64 end = 0;
        if (ReadNumber(surface, KEYS[index].Begin, begin) == false ||
            ReadNumber(surface, KEYS[index].End, end) == false)
        {
            return Refuse("A planar mask's opening has no numeric ends.");
        }
        mask.Openings[index] = {static_cast<float32>(begin), static_cast<float32>(end)};
        const uint64 sourceId = inoutScreen.SourceId;
        if (AddScreen({ .EdgeXWorld = placement.PositionWorld.X + begin, .IsCoveringPositiveX = false },
                      { .SourceId = sourceId, .BoundaryId = 2 * index },
                      inoutExperiment) == false ||
            AddScreen({ .EdgeXWorld = placement.PositionWorld.X + end, .IsCoveringPositiveX = true },
                      { .SourceId = sourceId, .BoundaryId = 2 * index + 1 },
                      inoutExperiment) == false)
        {
            return false;
        }
    }
    inoutExperiment.Reference.OpeningCount = mask.OpeningCount;
    inoutScreen.Kind = renderer::AnalyticSurfaceKind::PlanarMask;
    inoutScreen.ShapeToWorld = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, ToFloat(placement.PositionWorld)};
    return true;
}
bool ReadScreen(JsonValue surface, const Placement& placement, uint64 sourceId, Experiment& inoutExperiment) noexcept
{
    std::string_view shape;
    bool isEnabled = false;
    if (surface.Get("shape").String(shape) == false || (shape != "halfPlane" && shape != "planarMask") ||
        surface.Get("enabled").Boolean(isEnabled) == false)
    {
        return Refuse("Use Half Plane or Planar Mask analytic surfaces only.");
    }
    if (isEnabled == false)
    {
        return true;
    }
    const bool isTurned = placement.TurnDegrees == HALF_TURN_DEGREES;
    if ((isTurned == false && placement.TurnDegrees != 0) || placement.PositionWorld.Z != 0 ||
        inoutExperiment.SurfaceCount == inoutExperiment.Surfaces.GetSize())
    {
        return Refuse("Use screens at z = 0, turned by 0 or 180 degrees.");
    }
    renderer::AnalyticSurface& screen = inoutExperiment.Surfaces[inoutExperiment.SurfaceCount];
    screen.SourceId = sourceId;
    if (shape == "planarMask")
    {
        if (ReadMask(surface, placement, screen, inoutExperiment) == false)
        {
            return false;
        }
        ++inoutExperiment.SurfaceCount;
        return true;
    }
    const float32 side = isTurned == true ? -1.0F : 1.0F;
    screen.Kind = renderer::AnalyticSurfaceKind::HalfPlane;
    screen.ShapeToWorld = {{{side, 0, 0}, {0, side, 0}, {0, 0, 1}}, ToFloat(placement.PositionWorld)};
    ++inoutExperiment.SurfaceCount;
    // A half-plane's only opening is x < 0, so its edge is that opening's upper end.
    return AddScreen({ .EdgeXWorld = placement.PositionWorld.X, .IsCoveringPositiveX = isTurned == false },
                     { .SourceId = sourceId, .BoundaryId = 1 },
                     inoutExperiment);
}
bool ReadLight(JsonValue light, const Placement& placement, uint64 sourceId, Experiment& inoutExperiment) noexcept
{
    std::string_view kind;
    bool isEnabled = false;
    float64 intensity = 0;
    if (inoutExperiment.HasLight == true || light.Get("kind").String(kind) == false || kind != "point" ||
        light.Get("enabled").Boolean(isEnabled) == false || isEnabled == false ||
        ReadNumber(light, "intensity", intensity) == false)
    {
        return Refuse("Use one enabled point light.");
    }
    inoutExperiment.Light.SourceId = sourceId;
    inoutExperiment.Light.Kind = renderer::LightKind::Point;
    inoutExperiment.Light.Intensity = static_cast<float32>(intensity);
    inoutExperiment.Light.Position = ToFloat(placement.PositionWorld);
    inoutExperiment.Reference.SourceWorld = placement.PositionWorld;
    inoutExperiment.HasLight = true;
    return true;
}
bool ReadDetector(JsonValue values, const Placement& placement, uint64 sourceId, Experiment& inoutExperiment) noexcept
{
    renderer::VirtualDetector& detector = inoutExperiment.Detector;
    float64 width = 0;
    float64 height = 0;
    float64 wavelength = 0;
    std::string_view geometry;
    if (inoutExperiment.HasDetector == true || placement.TurnDegrees != 0 ||
        ReadNumber(values, "width", width) == false || ReadNumber(values, "height", height) == false ||
        ReadNumber(values, "wavelength", wavelength) == false ||
        ReadCount(values, "columns", detector.Columns) == false || ReadCount(values, "rows", detector.Rows) == false ||
        ReadCount(values, "footprint", detector.FootprintSamples) == false ||
        values.Get("geometry").String(geometry) == false)
    {
        return Refuse("Use one unturned virtual detector with numeric settings.");
    }
    if (values.Get("response").Valid() == true)
    {
        std::string_view response;
        if (values.Get("response").String(response) == false || (response != "uniformV1" && response != "linearXV1"))
        {
            return Refuse("Use the uniformV1 or linearXV1 detector response.");
        }
        detector.Response = response == "linearXV1" ? renderer::VirtualDetectorResponse::LinearXV1
                                                    : renderer::VirtualDetectorResponse::UniformV1;
    }
    detector.SourceId = sourceId;
    detector.CenterWorld = ToFloat(placement.PositionWorld);
    detector.WidthWorld = static_cast<float32>(width);
    detector.HeightWorld = static_cast<float32>(height);
    detector.WavelengthWorld = static_cast<float32>(wavelength);
    detector.Geometry = geometry == "blockOnly" ? renderer::VirtualDetectorGeometry::BlockOnly
                                                : renderer::VirtualDetectorGeometry::Reject;
    inoutExperiment.Reference.WavelengthWorld = wavelength;
    inoutExperiment.HasDetector = true;
    return true;
}
bool LoadBytes(std::string_view directoryName,
               std::string_view filename,
               usize byteBudget,
               Array<uint8>& outBytes) noexcept
{
    filesystem::Directory directory;
    filesystem::File file;
    if (directory.Open(directoryName).Succeeded() == false || directory.OpenRead(filename, file).Succeeded() == false ||
        file.Size() > byteBudget || outBytes.TryResize(static_cast<usize>(file.Size())) == false)
    {
        return Refuse("Could not open an input file within its size limit.");
    }
    const filesystem::ReadResult read = file.ReadAt(0, MakeSpan(outBytes));
    return read.Outcome.Succeeded() == true && read.BytesRead == outBytes.GetSize();
}
bool LoadExperiment(std::string_view directory, std::string_view filename, Experiment& outExperiment) noexcept
{
    Array<uint8> bytes;
    parsing::JsonDocument document;
    parsing::ParseError error;
    if (LoadBytes(directory, filename, MAX_WORLD_BYTES, bytes) == false ||
        document.Read({reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()}, error) !=
            parsing::ParseStatus::Ok)
    {
        return Refuse("Could not read the World.");
    }
    const JsonValue entities = document.Root().Get("entities");
    for (usize index = 0; index < entities.Count(); ++index)
    {
        const JsonValue components = entities.At(index).Get("components");
        std::string_view id;
        if (entities.At(index).Get("id").String(id) == false)
        {
            return Refuse("Give each World entity an id.");
        }
        // Match the Editor's source identity even when entities change order.
        const Sha256Digest digest = ComputeSha256({reinterpret_cast<const uint8*>(id.data()), id.size()});
        uint64 sourceId = 0;
        for (usize i = 0; i < sizeof(sourceId); ++i)
        {
            sourceId |= static_cast<uint64>(digest.Bytes[i]) << (i * 8);
        }
        sourceId = sourceId == 0 ? 1 : sourceId;
        const JsonValue surface = components.Get("analyticSurface");
        const JsonValue light = components.Get("light");
        const JsonValue detector = components.Get("virtualDetector");
        Placement placement;
        if (components.MemberCount() != 2 ||
            ReadPlacement(components.Get("transform"), components.Get("renderable").Valid(), placement) == false ||
            (surface.Valid() == true && ReadScreen(surface, placement, sourceId, outExperiment) == false) ||
            (light.Valid() == true && ReadLight(light, placement, sourceId, outExperiment) == false) ||
            (detector.Valid() == true && ReadDetector(detector, placement, sourceId, outExperiment) == false) ||
            ReadMember(components, placement, sourceId, outExperiment) == false)
        {
            return Refuse("The World holds an entity that is not part of a diffraction experiment.");
        }
    }
    return outExperiment.HasLight == true && outExperiment.HasDetector == true &&
           outExperiment.Reference.ScreenCount > 0;
}
renderer::SceneShaderInputs MakeInputs(const Experiment& experiment) noexcept
{
    renderer::SceneShaderInputs inputs;
    inputs.Lights = {&experiment.Light, 1};
    inputs.AnalyticSurfaces = {experiment.Surfaces.GetData(), experiment.SurfaceCount};
    if (experiment.MeshCount != 0)
    {
        inputs.Materials = {experiment.Materials.GetData(), experiment.Materials.GetSize()};
    }
    inputs.DetectorOrNull = &experiment.Detector;
    if (experiment.HasField == true)
    {
        inputs.Fields = {&experiment.Field, 1};
    }
    return inputs;
}
/// The renderer must see every authored edge once, with its identity, place and opaque side.
bool CheckBoundaries(const Experiment& experiment) noexcept
{
    const renderer::SceneShaderInputs inputs = MakeInputs(experiment);
    usize boundary = 0;
    for (uint32 surface = 0; surface < experiment.SurfaceCount; ++surface)
    {
        const uint32 edgeCount = renderer::GetAnalyticEdgeCount(experiment.Surfaces[surface]);
        for (uint32 index = 0; index < edgeCount; ++index)
        {
            renderer::AnalyticEdge edge;
            if (boundary == experiment.Reference.ScreenCount ||
                renderer::TryGetAnalyticEdge(inputs.AnalyticSurfaces, surface, index, edge) == false)
            {
                return Refuse("The renderer has another number of screen edges than the World.");
            }
            const Boundary& expected = experiment.Boundaries[boundary];
            const wave_test::Screen& screen = experiment.Reference.Screens[boundary];
            const float64 opaqueSide = screen.IsCoveringPositiveX == true ? 1 : -1;
            if (edge.SourceId != expected.SourceId || edge.BoundaryId != expected.BoundaryId ||
                math::Abs(edge.PointWorld.X - screen.EdgeXWorld) > BOUNDARY_TOLERANCE_WORLD ||
                edge.OpaqueSideWorld.X * opaqueSide <= 0)
            {
                return Refuse("A screen edge has another identity, place or opaque side than the World.");
            }
            LUDUS_LOG_INFO(LOG_DIFFRACTION,
                           "Edge {}: surface {}, boundary {}, x = {} m, opaque toward x {}",
                           boundary,
                           edge.SourceId,
                           edge.BoundaryId,
                           edge.PointWorld.X,
                           opaqueSide);
            ++boundary;
        }
    }
    return boundary == experiment.Reference.ScreenCount;
}
bool MeasureReference(const Experiment& experiment, Cells& outCells) noexcept
{
    renderer::RenderGraphSceneDescription scene;
    scene.Inputs = MakeInputs(experiment);
    scene.HasMaterialInterface = true;
    return outCells.TryResize(usize{experiment.Detector.Columns} * experiment.Detector.Rows) == true &&
           renderer::MeasureVirtualDetector(scene, SCENE_BYTES, {outCells.GetData(), outCells.GetSize()}) ==
               Status::Ready;
}
/// Compare the middle row's fields and powers with the exact solution at receivers of its own.
bool CheckExact(const Experiment& experiment, const Cells& cells) noexcept
{
    const renderer::VirtualDetector& detector = experiment.Detector;
    const wave_test::ReceiverWindow window =
    {
        .CenterWorld = {static_cast<float64>(detector.CenterWorld.X),
                        static_cast<float64>(detector.CenterWorld.Y),
                        static_cast<float64>(detector.CenterWorld.Z)},
        .WidthWorld = static_cast<float64>(detector.WidthWorld),
        .HeightWorld = static_cast<float64>(detector.HeightWorld),
        .Columns = detector.Columns,
        .Rows = detector.Rows,
    };
    const float64 sourceDepth = experiment.Reference.SourceWorld.Z;
    const float64 windowDepth = -window.CenterWorld.Z;
    const float64 distanceWavenumber =
        2 * math::kPi / experiment.Reference.WavelengthWorld * sourceDepth * windowDepth / (sourceDepth + windowDepth);
    const float64 fieldBound = static_cast<float64>(experiment.Reference.ScreenCount) *
                               (POINT_ERROR_SCALE / distanceWavenumber + EXACT_TOLERANCE);
    const wave_test::CellSamples samples{ .AcrossX = detector.FootprintSamples, .AcrossY = detector.FootprintSamples };
    float64 largestField = 0;
    float64 largestPower = 0;
    float64 largestInterference = 0;
    const usize stride = window.Columns <= CALIBRATION_CELLS ? 1 : REFERENCE_COLUMN_STRIDE;
    for (usize column = 0; column < window.Columns; column += stride)
    {
        const wave_test::ReceiverCell position{ .Column = column, .Row = window.Rows / 2 };
        const VirtualDetectorCell& cell = cells[position.Row * window.Columns + column];
        const math::Vector3d centerWorld = ComputeReceiverCenter(window, position);
        const wave_test::WaveField expected = EvaluateScreensField(experiment.Reference, centerWorld);
        const float64 power = AverageScreensPower(experiment.Reference,
                                                  window,
                                                  position,
                                                  samples,
                                                  detector.Response == renderer::VirtualDetectorResponse::LinearXV1);
        const float64 powerError = math::Abs(cell.RelativePower - power);
        largestField = math::Max(largestField, wave_test::ComputeDistance(cell.Field, expected));
        largestPower = math::Max(largestPower, powerError);
        largestInterference =
            math::Max(largestInterference,
                      math::Abs(wave_test::ComputePower(cell.Field) -
                                wave_test::EvaluateIncoherentPower(experiment.Reference, centerWorld)));
        if (cell.Status != VirtualDetectorStatus::Measured ||
            powerError > fieldBound * (2 * math::Sqrt(power) + fieldBound))
        {
            return Refuse("The CPU reference's power disagrees with the exact solution.");
        }
    }
    LUDUS_LOG_INFO(LOG_DIFFRACTION,
                   "CPU against the exact solution, footprint {}: largest field error {}, power error {}, bound {}; "
                   "without interference the power misses by up to {}",
                   detector.FootprintSamples,
                   largestField,
                   largestPower,
                   fieldBound,
                   largestInterference);
    return largestField < fieldBound && largestInterference > MINIMUM_INTERFERENCE;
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
        LUDUS_LOG_ERROR(LOG_DIFFRACTION, "{} returned status {}", operation, static_cast<uint32>(status));
    }
    return status == Status::Ready;
}
/// Match the persistent output buffer by its declared byte capacity.
bool FindRecordBuffer(const renderer::RenderGraph& graph,
                      usize resourceCount,
                      usize capacity,
                      rhi::BufferHandle& outBuffer) noexcept
{
    usize matches = 0;
    for (usize resource = 0; resource < resourceCount; ++resource)
    {
        rhi::BufferHandle buffer;
        usize byteCount = 0;
        if (graph.GetPersistentBuffer(static_cast<uint32>(resource), buffer, byteCount) == Status::Ready &&
            byteCount == capacity)
        {
            outBuffer = buffer;
            ++matches;
        }
    }
    return matches == 1;
}
bool ReadBuffer(rhi::DeviceHandle device, rhi::BufferHandle buffer, Array<uint8>& outBytes) noexcept
{
    for (usize offset = 0; offset < outBytes.GetSize(); offset += READBACK_BYTES)
    {
        const usize size = math::Min(READBACK_BYTES, outBytes.GetSize() - offset);
        rhi::ReadbackTicket ticket;
        if (WaitUntilReady("reading cells", rhi::RequestBufferReadback(device, buffer, offset, size, ticket), [&] {
                static_cast<void>(rhi::PollLifetime(device));
                return rhi::GetStatus(device, ticket);
            }) == false)
        {
            return false;
        }
        const Status copied = rhi::CopyReadback(device, ticket, outBytes.GetData() + offset, size);
        if (rhi::Release(device, ticket) != Status::Ready || copied != Status::Ready)
        {
            return false;
        }
    }
    return true;
}
bool RenderAccepted(GraphRun& inoutRun) noexcept
{
    renderer::RenderGraph* graphOrNull = inoutRun.Activation.GetActiveOrNull();
    rhi::SubmissionToken completion;
    return graphOrNull != nullptr &&
           graphOrNull->Render(inoutRun.Surface, EXTENT, EXTENT, completion) == Status::Ready &&
           WaitUntilReady("drawing", Status::Pending, [&] { return rhi::GetStatus(inoutRun.Device, completion); }) ==
               true;
}

/// Draw the experiment from one camera and copy its raw records.
bool DrawRecords(GraphRun& inoutRun,
                 const Experiment& experiment,
                 const renderer::ViewDescription& camera,
                 usize capacity,
                 usize bytes,
                 Array<uint8>& outBytes) noexcept
{
    const renderer::SceneShaderInputs inputs = MakeInputs(experiment);
    renderer::RenderGraphReport report;
    const uint64 start = time::NowTicks();
    const Status updated = inoutRun.Activation.Update({&experiment.Blocker, experiment.MeshCount},
                                                      {&experiment.Item, experiment.MeshCount},
                                                      {&camera, 1},
                                                      ++inoutRun.Revision,
                                                      renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                      report,
                                                      &inputs);
    if (WaitUntilReady("publishing the World", updated, [&] {
            static_cast<void>(rhi::PollLifetime(inoutRun.Device));
            return inoutRun.Activation.Poll();
        }) == false)
    {
        return false;
    }
    const uint64 ready = time::NowTicks();
    if (RenderAccepted(inoutRun) == false)
    {
        return false;
    }
    const uint64 rendered = time::NowTicks();
    LUDUS_LOG_INFO(LOG_DIFFRACTION, "timing,{},{},{}", inoutRun.Revision, ready - start, rendered - ready);
    renderer::RenderGraph* graphOrNull = inoutRun.Activation.GetActiveOrNull();
    rhi::BufferHandle buffer;
    return graphOrNull != nullptr && FindRecordBuffer(*graphOrNull, inoutRun.ResourceCount, capacity, buffer) == true &&
           outBytes.TryResize(bytes) == true && ReadBuffer(inoutRun.Device, buffer, outBytes) == true;
}
bool DrawCells(GraphRun& inoutRun,
               const Experiment& experiment,
               const renderer::ViewDescription& camera,
               Array<uint8>& outBytes) noexcept
{
    const usize records = experiment.MeshCount == 0 && experiment.HasField == false
                              ? usize{experiment.Detector.Columns} * experiment.Detector.Rows
                              : LUDUS_SLICE_METHOD_COUNT;
    return DrawRecords(inoutRun, experiment, camera, CELL_BUFFER_BYTES, records * LUDUS_DETECTOR_CELL_BYTES, outBytes);
}
bool DecodeCell(const Array<uint8>& bytes, usize index, VirtualDetectorRecord& outRecord) noexcept
{
    return renderer::TryDecodeVirtualDetectorRecord(
        {bytes.GetData() + index * LUDUS_DETECTOR_CELL_BYTES, LUDUS_DETECTOR_CELL_BYTES},
        outRecord);
}
/// Draw from two cameras: every cell must match the CPU reference, and no value may follow the camera.
bool CheckGraph(GraphRun& inoutRun, const Experiment& experiment, const Cells& reference, Cells& outCells) noexcept
{
    renderer::ViewDescription front;
    front.OrthographicCamera = true;
    renderer::ViewDescription side = front;
    side.CameraPosition = {2, 1, 3};
    side.WorldToClip.Columns[0] = {0, 0.5F, 0, 0};
    side.WorldToClip.Columns[1] = {-0.5F, 0, 0, 0};
    Array<uint8> frontBytes;
    Array<uint8> sideBytes;
    if (DrawCells(inoutRun, experiment, front, frontBytes) == false ||
        DrawCells(inoutRun, experiment, side, sideBytes) == false || outCells.TryResize(reference.GetSize()) == false)
    {
        return Refuse("The installed graph did not draw the World.");
    }
    float64 largestField = 0;
    float64 largestPower = 0;
    for (usize index = 0; index < reference.GetSize(); ++index)
    {
        VirtualDetectorRecord first;
        VirtualDetectorRecord second;
        if (DecodeCell(frontBytes, index, first) == false || DecodeCell(sideBytes, index, second) == false ||
            first.Cell.Status != reference[index].Status || first.Columns != experiment.Detector.Columns ||
            first.Rows != experiment.Detector.Rows || first.Response != experiment.Detector.Response ||
            second.Response != first.Response || reference[index].Status != VirtualDetectorStatus::Measured)
        {
            return Refuse("Check the graph version, detector response, grid and unresolved cell statuses.");
        }
        const math::Vector3d offsetWorld = first.Cell.PositionWorld - reference[index].PositionWorld;
        if (math::Dot(offsetWorld, offsetWorld) >= POSITION_TOLERANCE_WORLD * POSITION_TOLERANCE_WORLD)
        {
            return Refuse("The graph sampled another position. Check the detector frame.");
        }
        if (second.Cell.Status != first.Cell.Status || second.Cell.RelativePower != first.Cell.RelativePower ||
            second.Cell.PositionWorld != first.Cell.PositionWorld ||
            wave_test::ComputeDistance(second.Cell.Field, first.Cell.Field) != 0)
        {
            return Refuse("A graph cell changed with the inspection camera.");
        }
        outCells[index] = first.Cell;
        largestField = math::Max(largestField, wave_test::ComputeDistance(first.Cell.Field, reference[index].Field));
        largestPower = math::Max(largestPower, math::Abs(first.Cell.RelativePower - reference[index].RelativePower));
    }
    LUDUS_LOG_INFO(LOG_DIFFRACTION,
                   "Graph against CPU, linear X {}, offset {} m, footprint {}: {} cells, largest field difference {}, "
                   "power difference {}",
                   experiment.Detector.Response == renderer::VirtualDetectorResponse::LinearXV1,
                   experiment.Detector.CenterWorld.X,
                   experiment.Detector.FootprintSamples,
                   reference.GetSize(),
                   largestField,
                   largestPower);
    return largestField < FIELD_TOLERANCE && largestPower < POWER_TOLERANCE;
}
bool StageGraph(std::string_view directory, std::string_view filename, GraphRun& outRun) noexcept
{
    Array<uint8> bytes;
    renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
    core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
    if (package.Get() == nullptr ||
        LoadBytes(directory, filename, ludus::content::render_graph_format::MAX_PACKAGE_BYTES, bytes) == false ||
        package->Decode(bytes) != renderer::RenderGraphPackageStatus::Ready)
    {
        return Refuse("Could not decode the graph package.");
    }
    outRun.UniformCount = package->GetPlan().Description.UniformValueCount;
    outRun.ResourceCount = package->GetPlan().Resources.GetSize();
    return outRun.Activation.Initialize(outRun.Device,
                                        package->GetInterfaceIdentity(),
                                        composite::Vertex(),
                                        composite::Fragment()) == Status::Ready &&
           outRun.Activation.Resize(EXTENT, EXTENT) == Status::Ready &&
           WaitUntilReady("staging the graph", outRun.Activation.Stage(Move(package)), [&] {
               static_cast<void>(rhi::PollLifetime(outRun.Device));
               return outRun.Activation.Poll();
           }) == true;
}
/// One file below its directory, which the engine's bounded reader takes apart.
struct InputFile final
{
    std::string_view Directory;
    std::string_view Name;
};
// Replay a calibrated two-band control, then try replacing it with the actual uncalibrated slice.
bool CheckMeasurement(const renderer::OpticalConnection& selected, const renderer::OpticalPower& slice) noexcept
{
    using Result = renderer::MeasurementStatus;
    using Units = renderer::MeasurementUnits;
    using Route = renderer::MeasurementRoute;
    constexpr uint32 SHORT_BAND_NANOMETERS = 450;
    constexpr uint32 LONG_BAND_NANOMETERS = 650;
    constexpr float64 SHORT_RESPONSE = 0.25;
    constexpr float64 LONG_RESPONSE = 1 - SHORT_RESPONSE;
    constexpr float64 EXPECTED_CHANNEL = 2 * SHORT_RESPONSE + 2 * 2 * LONG_RESPONSE;
    constexpr usize TERM_COUNT = 4;
    constexpr StaticArray<renderer::SensorBand, 2> BANDS{{
        {SHORT_BAND_NANOMETERS, 1, SHORT_RESPONSE},
        {LONG_BAND_NANOMETERS, 1, LONG_RESPONSE},
    }};
    constexpr StaticArray<renderer::SensorField, TERM_COUNT> TERMS{{
        {SHORT_BAND_NANOMETERS, 1, {1, 0}},
        {SHORT_BAND_NANOMETERS, 2, {-1, 0}},
        {LONG_BAND_NANOMETERS, 1, {1, 0}},
        {LONG_BAND_NANOMETERS, 1, {1, 0}},
    }};
    constexpr renderer::MeasurementDomain CAMERA{1, 1, 1, 1, Units::LinearChannel};
    constexpr renderer::MeasurementDomain DETECTOR{1, 1, 2, 2, Units::RelativePower};
    const renderer::MeasurementEvent event{selected.Receiver, selected.Emitter, 1, 0};
    const renderer::MeasurementAssignment original{event};
    const renderer::MeasurementAssignment replacement{event, renderer::MeasurementOwner::Replacement, 0};
    const StaticArray<renderer::MeasurementContribution, 2> routes{{
        {CAMERA, event, Route::NextEvent, 2, SHORT_RESPONSE},
        {CAMERA, event, Route::Continuation, 2 * 2, LONG_RESPONSE},
    }};
    renderer::MeasurementContribution calibrated;
    const renderer::MeasurementContribution optical{DETECTOR, event, Route::Independent, slice.Mean};
    float64 camera = 0;
    float64 sensor = 0;
    float64 detector = 0;
    if (ComposeMeasurement(CAMERA, {&original, 1}, routes, camera) != Result::Ready ||
        IntegrateSensorChannel(CAMERA, event, BANDS, TERMS, calibrated) != Result::Ready ||
        ComposeMeasurement(CAMERA, {&replacement, 1}, {&calibrated, 1}, sensor) != Result::Ready ||
        ComposeMeasurement(DETECTOR, {&replacement, 1}, {&optical, 1}, detector) != Result::Ready ||
        ComposeMeasurement(CAMERA, {&replacement, 1}, {&optical, 1}, camera) != Result::IncompatibleUnits)
    {
        return Refuse("Check the paired routes, channel calibration and independent detector output.");
    }
    const renderer::MeasurementEvent continued{selected.Receiver, selected.Emitter, 1, 1};
    const StaticArray<renderer::MeasurementAssignment, 2> owners{{replacement, {continued}}};
    constexpr usize CONTRIBUTIONS = 3;
    StaticArray<renderer::MeasurementContribution, CONTRIBUTIONS> contributions{{calibrated, routes[0], routes[1]}};
    contributions[1].Event = continued;
    contributions[2].Event = continued;
    float64 combined = 0;
    if (ComposeMeasurement(CAMERA, owners, contributions, combined) != Result::Ready || combined != camera + sensor)
    {
        return Refuse("Expected the calibrated replacement plus the continued vertex's paired routes.");
    }
    contributions[1].Event = event;
    if (ComposeMeasurement(CAMERA, owners, contributions, combined) != Result::Overlap || combined != camera + sensor)
    {
        return Refuse("An overlapping direct route must leave the accepted channel intact.");
    }
    LUDUS_LOG_INFO(LOG_DIFFRACTION, "channels,{},{},{},{}", camera, sensor, combined, detector);
    LUDUS_LOG_INFO(LOG_DIFFRACTION,
                   "Linear camera {} calibrated sensor {} separate relative power {}",
                   camera,
                   sensor,
                   detector);
    return camera == EXPECTED_CHANNEL && sensor == EXPECTED_CHANNEL && detector == slice.Mean;
}

bool MeasureSlice(Experiment& inoutExperiment, Powers& outPowers) noexcept
{
    inoutExperiment.Blocker.Geometry = {BLOCKER_WORLD.GetData(), QUAD_VERTICES, INDICES.GetData(), QUAD_INDICES};
    inoutExperiment.Item.SourceId = BLOCKER_ID;
    inoutExperiment.Item.MeshIndex = 0;
    inoutExperiment.MeshCount = 1;
    inoutExperiment.Detector.Columns = 1;
    inoutExperiment.Detector.Rows = 1;
    inoutExperiment.Detector.Geometry = renderer::VirtualDetectorGeometry::BlockOnly;
    renderer::RenderGraphSceneDescription scene;
    scene.Inputs = MakeInputs(inoutExperiment);
    scene.HasMaterialInterface = true;
    scene.Meshes = {&inoutExperiment.Blocker, 1};
    scene.Items = {&inoutExperiment.Item, 1};
    using Method = renderer::OpticalIntegration;
    constexpr StaticArray<Method, LUDUS_SLICE_METHOD_COUNT> METHODS{{Method::Slice, Method::Uniform, Method::Midpoint}};
    for (usize index = 0; index < METHODS.GetSize(); ++index)
    {
        if (renderer::MeasureOpticalPower(scene, SCENE_BYTES, METHODS[index], outPowers[index]) != Status::Ready)
        {
            return Refuse("Cannot measure the extended source on this bench.");
        }
        const renderer::OpticalPower& power = outPowers[index];
        LUDUS_LOG_INFO(LOG_DIFFRACTION,
                       "Method {} CPU {} second moment {} nulls {} without interference {}",
                       index,
                       power.Mean,
                       power.SecondMoment,
                       power.Nulls,
                       power.WithoutInterference);
    }
    // Apply the same absolute quadrature allowance and five-standard-error test as the source bench.
    constexpr float64 BOUNDARY_ERROR = 0.005;
    constexpr float64 STANDARD_ERRORS = 5;
    const float64 reference = outPowers[2].Mean;
    for (usize index = 0; index < 2; ++index)
    {
        const renderer::OpticalPower& power = outPowers[index];
        const float64 variance = power.SecondMoment - power.Mean * power.Mean;
        if (variance <= 0)
        {
            return Refuse("Expected nonconstant power on the mixed bench.");
        }
        const float64 tolerance = BOUNDARY_ERROR + STANDARD_ERRORS * math::Sqrt(variance / (LUDUS_SLICE_DRAWS - 1));
        if (math::Abs(power.Mean - reference) > tolerance ||
            math::Abs(power.WithoutInterference - reference) <= tolerance)
        {
            return Refuse("The estimate or its interference control disagrees with the knife-edge qualification.");
        }
    }
    const renderer::OpticalConnection selected{inoutExperiment.Light.SourceId,
                                               inoutExperiment.Detector.SourceId,
                                               true,
                                               true};
    return renderer::CheckOpticalOwnership(scene.Inputs, selected, {false, false, true}) ==
               renderer::OpticalOwnership::IncompatibleUnits &&
           CheckMeasurement(selected, outPowers[0]) == true;
}

bool CheckSlice(GraphRun& inoutRun, const Experiment& experiment, const Powers& powers) noexcept
{
    Array<uint8> records;
    renderer::ViewDescription camera;
    camera.OrthographicCamera = true;
    if (DrawCells(inoutRun, experiment, camera, records) == false)
    {
        return false;
    }
    for (usize index = 0; index < powers.GetSize(); ++index)
    {
        VirtualDetectorRecord record;
        if (DecodeCell(records, index, record) == false || record.SourceGeneration != inoutRun.Revision ||
            record.Cell.Status != VirtualDetectorStatus::Measured)
        {
            return Refuse("Unresolved or stale optical power record.");
        }
        const renderer::OpticalPower& power = powers[index];
        LUDUS_LOG_INFO(LOG_DIFFRACTION,
                       "gpu,{},{},{},{},{},{},{}",
                       inoutRun.Revision,
                       index,
                       record.Cell.RelativePower,
                       record.Cell.DiffractedField.Real,
                       record.Cell.DiffractedField.Imaginary,
                       record.Cell.Field.Real,
                       record.Cell.Field.Imaginary);
        const float64 probeError = wave_test::ComputeDistance(record.Cell.Field, power.Probe);
        const float64 meanError = math::Abs(record.Cell.RelativePower - power.Mean);
        const float64 momentError = math::Abs(record.Cell.DiffractedField.Real - power.SecondMoment);
        const float64 controlError = math::Abs(record.Cell.DiffractedField.Imaginary - power.WithoutInterference);
        LUDUS_LOG_INFO(LOG_DIFFRACTION,
                       "Method {} GPU power {}, errors field {} mean {} second {} control {}",
                       index,
                       record.Cell.RelativePower,
                       probeError,
                       meanError,
                       momentError,
                       controlError);
        if ((probeError <= FIELD_TOLERANCE && meanError <= POWER_TOLERANCE && momentError <= POWER_TOLERANCE &&
             controlError <= POWER_TOLERANCE) == false)
        {
            return Refuse("GPU coherent probe or raw power statistics differ from the CPU.");
        }
    }
    return true;
}

// Keep the saved half-plane's World identity and negative-X covered side. Switch only its representation.
// The Field moves from a clear position onto some incident legs and stays in both visibility collections.
bool CheckAdapters(GraphRun& inoutRun, const Experiment& saved) noexcept
{
    constexpr usize CORNERS = 3;
    constexpr StaticArray<math::Vector3, CORNERS> SCREEN_WORLD{{{-1, 0, 0}, {0, 1, 0}, {0, -1, 0}}};
    constexpr uint64 FIELD_ID = 4711;
    constexpr float32 BLOCKER_X_WORLD = 0.035F;
    constexpr float32 BLOCKER_Z_WORLD = 0.25F;
    constexpr math::Vector3 HALF_EXTENT_WORLD{0.01F, 0.025F, 0.001F};
    constexpr float64 MATCH = 1e-10;
    using Model = renderer::OpticalBoundaryModel;
    using Method = renderer::OpticalIntegration;
    constexpr StaticArray<Method, LUDUS_SLICE_METHOD_COUNT> METHODS{{Method::Slice, Method::Uniform, Method::Midpoint}};
    Experiment experiment = saved;
    experiment.HasField = true;
    experiment.Field.SourceId = FIELD_ID;
    experiment.Field.HalfExtent = HALF_EXTENT_WORLD;
    experiment.Item.SourceId = experiment.Surfaces[0].SourceId;
    experiment.Blocker.Geometry = {SCREEN_WORLD.GetData(), CORNERS, INDICES.GetData(), CORNERS};
    float64 clearPower = 0;
    for (const bool isBlocked : {false, true})
    {
        experiment.Field.FieldToWorld.Translation = {isBlocked == true ? BLOCKER_X_WORLD : 1, 0, BLOCKER_Z_WORLD};
        Powers reference{};
        for (const Model model : {Model::AnalyticLine, Model::MeshSegment})
        {
            experiment.SurfaceCount = model == Model::AnalyticLine ? 1 : 0;
            experiment.MeshCount = model == Model::MeshSegment ? 1 : 0;
            renderer::RenderGraphSceneDescription scene;
            scene.SourceGeneration = inoutRun.Revision + 1;
            scene.HasMaterialInterface = true;
            scene.Meshes = {&experiment.Blocker, experiment.MeshCount};
            scene.Items = {&experiment.Item, experiment.MeshCount};
            const renderer::OpticalBoundary boundary{{experiment.Item.SourceId, scene.SourceGeneration}, model};
            experiment.Field.IsBoundaryExcluded = false;
            scene.Inputs = MakeInputs(experiment);
            if (renderer::ValidateOpticalBoundary(scene, boundary) !=
                renderer::OpticalBoundaryStatus::MissingFieldBoundary)
            {
                return Refuse("Expected a missing Field edge adapter.");
            }
            experiment.Field.IsBoundaryExcluded = true;
            const renderer::OpticalBoundaryStatus admission = renderer::ValidateOpticalBoundary(scene, boundary);
            if (admission != renderer::OpticalBoundaryStatus::Ready)
            {
                LUDUS_LOG_INFO(LOG_DIFFRACTION, "{}", renderer::DescribeOpticalBoundary(admission));
                return false;
            }
            Powers powers{};
            for (usize index = 0; index < METHODS.GetSize(); ++index)
            {
                renderer::OpticalPower& power = powers[index];
                if (renderer::MeasureBoundaryPower(scene,
                                                   SCENE_BYTES,
                                                   boundary,
                                                   METHODS[index],
                                                   LUDUS_SLICE_KEY,
                                                   power) != Status::Ready)
                {
                    return Refuse("Cannot evaluate the bound optical connection.");
                }
                if (model == Model::AnalyticLine)
                {
                    reference[index] = power;
                }
                else if (math::Abs(reference[index].Mean - power.Mean) > MATCH ||
                         wave_test::ComputeDistance(reference[index].Probe, power.Probe) > MATCH ||
                         reference[index].Nulls != power.Nulls)
                {
                    return Refuse("Representation changed the matched interior field or area proposal.");
                }
            }
            LUDUS_LOG_INFO(LOG_DIFFRACTION,
                           "Mesh {} Field in beam {} CPU midpoint {}",
                           experiment.MeshCount,
                           isBlocked,
                           powers[2].Mean);
            if (CheckSlice(inoutRun, experiment, powers) == false)
            {
                return false;
            }
        }
        if (isBlocked == false)
        {
            clearPower = reference[2].Mean;
        }
        else if (clearPower - reference[2].Mean <= POWER_TOLERANCE)
        {
            return Refuse("Excluding diffraction also lost the Field shadow.");
        }
    }
    return true;
}

/// Measure one fine row across the saved window and write both measurements' raw cells, which plot.py reads.
bool WriteProfile(GraphRun& inoutRun, const Experiment& saved) noexcept
{
    Experiment experiment = saved;
    experiment.Detector.Columns = PROFILE_CELLS;
    experiment.Detector.Rows = 1;
    Cells reference;
    Cells graph;
    if (MeasureReference(experiment, reference) == false || CheckGraph(inoutRun, experiment, reference, graph) == false)
    {
        return false;
    }
    for (usize column = 0; column < reference.GetSize(); ++column)
    {
        const VirtualDetectorCell& cpu = reference[column];
        const VirtualDetectorCell& gpu = graph[column];
        const wave_test::WaveField exact = EvaluateScreensField(experiment.Reference, cpu.PositionWorld);
        LUDUS_LOG_INFO(LOG_DIFFRACTION,
                       "profile,{},{},{},{},{},{},{},{},{},{}",
                       cpu.PositionWorld.X,
                       cpu.Field.Real,
                       cpu.Field.Imaginary,
                       cpu.RelativePower,
                       gpu.Field.Real,
                       gpu.Field.Imaginary,
                       gpu.RelativePower,
                       exact.Real,
                       exact.Imaginary,
                       wave_test::EvaluateIncoherentPower(experiment.Reference, cpu.PositionWorld));
    }
    return true;
}
/// What a run measures and reports.
enum class RunMode : uint8
{
    MixedRgb,  ///< Record the shared path estimator through the mixed World edits.
    MixedWave, ///< Compare CPU and GPU detector measurements through the same edits.
    Compare,   ///< Check every experiment.
    Profile,   ///< Also write a fine row through the window's middle.
    Slice,     ///< Qualify the extended source instead.
};
int Run(const InputFile& package, const InputFile& world, RunMode mode) noexcept
{
    const bool isSlice = mode == RunMode::Slice;
    Experiment saved;
    if (LoadExperiment(world.Directory, world.Name, saved) == false)
    {
        return 1;
    }
    const bool isMixed = mode == RunMode::MixedRgb || mode == RunMode::MixedWave;
    Experiment finite = saved;
    finite.Detector.Columns = FOOTPRINT_CELLS;
    finite.Detector.Rows = FOOTPRINT_CELLS;
    finite.Detector.FootprintSamples = renderer::MAX_VIRTUAL_DETECTOR_FOOTPRINT_SAMPLES;
    Experiment offAxis = saved;
    offAxis.Light.Position = ToFloat(OFF_AXIS_SOURCE_WORLD);
    offAxis.Reference.SourceWorld = OFF_AXIS_SOURCE_WORLD;
    Experiment uniform = finite;
    uniform.Detector.Columns = CALIBRATION_CELLS;
    uniform.Detector.Rows = CALIBRATION_CELLS;
    uniform.Detector.Response = renderer::VirtualDetectorResponse::UniformV1;
    Experiment linear = uniform;
    linear.Detector.Response = renderer::VirtualDetectorResponse::LinearXV1;
    Experiment moved = linear;
    moved.Detector.CenterWorld.X += DETECTOR_SHIFT_WORLD;
    constexpr usize EXPERIMENT_COUNT = 6;
    StaticArray<Experiment, EXPERIMENT_COUNT> experiments{{saved, finite, offAxis, uniform, linear, moved}};
    StaticArray<Cells, EXPERIMENT_COUNT> references{};
    Powers powers{};
    for (usize index = 0; isMixed == false && index < experiments.GetSize(); ++index)
    {
        Experiment& experiment = experiments[index];
        if (isSlice == true)
        {
            if (MeasureSlice(experiment, powers) == false)
            {
                return 1;
            }
            break;
        }
        // The other experiments keep the saved screen.
        if ((index == 0 && CheckBoundaries(experiment) == false) ||
            MeasureReference(experiment, references[index]) == false ||
            CheckExact(experiment, references[index]) == false)
        {
            return 1;
        }
    }
    GraphRun run;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Storage.ResourcesPerGraph = renderer::VISIBILITY_GRAPH_RESOURCE_CAPACITY;
    rhi::StartupInfo failure;
    if (rhi::CreateDevice({}, { .Width = EXTENT, .Height = EXTENT }, description, run.Device, run.Surface, &failure) !=
        rhi::DeviceStatus::Ready)
    {
        LUDUS_LOG_INFO(LOG_DIFFRACTION, "[capability-unavailable:compute-storage] No GPU adapter");
        return failure.Error == rhi::StartupError::AdapterUnavailable ? SKIPPED : 1;
    }
    const uint64 stageStart = time::NowTicks();
    rhi::DeviceInfo info;
    if (rhi::GetDeviceInfo(run.Device, info) != rhi::DeviceStatus::Ready ||
        StageGraph(package.Directory, package.Name, run) == false)
    {
        return 1;
    }
    LUDUS_LOG_INFO(LOG_DIFFRACTION, "{} on adapter {}", world.Name, info.Adapter.Name.GetData());
    if (isMixed == true)
    {
        LUDUS_LOG_INFO(LOG_DIFFRACTION, "device,{},{}", time::NowTicks() - stageStart, info.Adapter.Name.GetData());
        return RunMixed(run, saved, mode == RunMode::MixedWave) == true ? 0 : 1;
    }
    if (isSlice == true)
    {
        return CheckSlice(run, experiments[0], powers) == true && CheckAdapters(run, experiments[0]) == true ? 0 : 1;
    }
    for (usize index = 0; index < experiments.GetSize(); ++index)
    {
        Cells cells;
        if (CheckGraph(run, experiments[index], references[index], cells) == false)
        {
            return 1;
        }
    }
    return mode != RunMode::Profile || WriteProfile(run, experiments[0]) == true ? 0 : 1;
}
} // namespace diffraction

int main(int argumentCount, char** arguments)
{
    using namespace diffraction;
    constexpr int ARGUMENT_COUNT = 5;
    RunMode mode = RunMode::Compare;
    if (argumentCount == ARGUMENT_COUNT + 1)
    {
        const std::string_view option{arguments[ARGUMENT_COUNT]};
        if (option == "--mixed-rgb" || option == "--mixed-wave")
        {
            mode = option == "--mixed-rgb" ? RunMode::MixedRgb : RunMode::MixedWave;
        }
        else
        {
            mode = option == "--slice" ? RunMode::Slice : (option == "--profile" ? RunMode::Profile : RunMode::Compare);
        }
    }
    if (argumentCount != ARGUMENT_COUNT && mode == RunMode::Compare)
    {
        return 1;
    }
    static_cast<void>(logging::LogSystem::Initialize({ .EnableFile = false, .Directory = {} }));
    const InputFile package{ .Directory = arguments[1], .Name = arguments[2] };
    const InputFile world{ .Directory = arguments[ARGUMENT_COUNT - 2], .Name = arguments[ARGUMENT_COUNT - 1] };
    const int result = Run(package, world, mode);
    rhi::Shutdown();
    static_cast<void>(logging::LogSystem::Shutdown());
    return result;
}
