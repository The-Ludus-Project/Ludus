// A detached host for the same graph and three-vector mapping as the Editor. The order of the slit surfaces
// deliberately opposes World key order, so interpreting a row index as an owner would select the wrong edge.
#include "consumer.h"
#include "edge_knife.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>
#include <ludus/graphics/renderer/world_optics.hpp>

namespace external_inputs
{
namespace identity = ludus::content::identity_records;
namespace packages = ludus::render_graph_packages;
namespace
{
using Progress = ludus::runtime::variables::Progress;
using renderer::AnalyticSurfaceKind;
using renderer::VirtualDetectorStatus;
constexpr uint32 COLUMNS = 65;
constexpr uint32 CENTER = COLUMNS / 2;
constexpr float32 HALF_SLIT = 0.025F;
constexpr float32 WINDOW = 0.8F;
constexpr float32 WAVELENGTH = 0.005F;
constexpr usize SCENE_BYTES = usize{4} * 1024 * 1024;
// The detector's transition approximation and admitted binary32 phase error, as in render_graph_virtual_detector_tests.
constexpr float64 FIELD_TOLERANCE = 0.0015;
constexpr float64 POWER_TOLERANCE = 0.004;
constexpr float64 POSITION_TOLERANCE = 0.000001;
constexpr usize SURFACES = renderer::MAX_VIRTUAL_DETECTOR_EDGES + 1;
constexpr std::string_view SCHEMA = R"({"id":"bench","components":[{"id":"knife","properties":[]},
{"id":"edge","properties":[]}]})";
constexpr std::string_view KNIFE = R"({"version":1,"schema":"bench","entities":[
{"id":"right","components":{"knife":{},"edge":{}}}]})";
constexpr std::string_view SLIT = R"({"version":1,"schema":"bench","entities":[
{"id":"right","components":{"knife":{},"edge":{}}},{"id":"left","components":{"knife":{},"edge":{}}}]})";
constexpr std::string_view LEFT = R"({"version":1,"schema":"bench","entities":[
{"id":"right","components":{"knife":{}}},{"id":"left","components":{"knife":{},"edge":{}}}]})";
constexpr std::string_view DIRECT = R"({"version":1,"schema":"bench","entities":[
{"id":"right","components":{"knife":{}}},{"id":"left","components":{"knife":{}}}]})";

constexpr StaticArray<data::WorldDataColumn, EDGE_FIELDS> COLUMNS_WORLD{{
    {
        .Input = {"OriginWorld", HostType::Float32, VECTOR_WIDTH, "m", "World"},
        .Kind = data::WorldDataColumnKind::PositionWorld,
    },
    {
        .Input = {"DirectionWorld", HostType::Float32, VECTOR_WIDTH, {}, "World"},
        .Kind = data::WorldDataColumnKind::AxisYWorld,
    },
    {
        .Input = {"CoveredDirectionWorld", HostType::Float32, VECTOR_WIDTH, {}, "World"},
        .Kind = data::WorldDataColumnKind::AxisXWorld,
    },
}};
constexpr StaticArray<WorldRecordMapping, EDGE_FIELDS> MAPPINGS{{
    { .Destination = "OriginWorld", .Unit = "m", .Space = "World" },
    { .Destination = "DirectionWorld", .Space = "World" },
    { .Destination = "CoveredDirectionWorld", .Space = "World" },
}};

// A capture owns the physical inputs as well as the imported record array.
struct Frame final
{
    StaticArray<renderer::AnalyticSurface, SURFACES> Screens{};
    usize Count = 1;
    renderer::DirectLight Light;
    renderer::VirtualDetector Detector;
    renderer::RenderGraphExternalInput Edges;
    uint64 Revision = 1;
    uint32 Mask = 1;
    VirtualDetectorStatus ExpectedCenter = VirtualDetectorStatus::Measured;

    Frame() noexcept
    {
        for (usize index = 0; index < SURFACES; ++index)
        {
            Screens[index].SourceId = index + 1;
            Screens[index].Kind = AnalyticSurfaceKind::HalfPlane;
        }
        Light.SourceId = SURFACES + 1;
        Light.Kind = renderer::LightKind::Point;
        Light.Position = {0, 0, 0.5F};
        Light.WavelengthWorld = WAVELENGTH;
        Detector.SourceId = SURFACES + 2;
        Detector.CenterWorld = {0, 0, -1};
        Detector.WidthWorld = WINDOW;
        Detector.HeightWorld = WINDOW;
        Detector.Columns = COLUMNS;
        Detector.WavelengthWorld = WAVELENGTH;
    }

    [[nodiscard]] renderer::SceneShaderInputs Inputs() const noexcept
    {
        renderer::SceneShaderInputs inputs;
        inputs.AnalyticSurfaces = {Screens.GetData(), Count};
        inputs.Lights = {&Light, 1};
        inputs.DetectorOrNull = &Detector;
        return inputs;
    }
};

class Bench final : public data::AuthoredWorldSource
{
public:
    Frame Current;
    bool Load(std::string_view text) noexcept
    {
        parsing::ParseError error;
        identity::IdentityRecordError problem;
        return mSchema.Read(SCHEMA, error) == parsing::ParseStatus::Ok &&
               mWorld.Read(text, error) == parsing::ParseStatus::Ok &&
               Bind(mWorld.Root(), mSchema.Root(), problem) == identity::IdentityRecordStatus::Success;
    }
    data::WorldDataStatus ReadPose(std::string_view key, math::Affine3& outEntityToWorld) noexcept override
    {
        if (key != "left" && key != "right")
        {
            return data::WorldDataStatus::Unresolved;
        }
        outEntityToWorld = Current.Screens[key == "left" ? 1 : 0].ShapeToWorld;
        return data::WorldDataStatus::Ready;
    }

private:
    parsing::JsonDocument mSchema;
    parsing::JsonDocument mWorld;
};

using Row = StaticArray<uint8, COLUMNS * LUDUS_DETECTOR_CELL_BYTES>;
// Verify identity and the actual packed rows before asking the shader to select any boundaries.
bool CheckMapping(const Frame& frame, const data::WorldDataRecords& records) noexcept
{
    renderer::RenderGraphSceneDescription scene;
    scene.Inputs = frame.Inputs();
    scene.SourceGeneration = frame.Revision;
    if (records.GetActiveCount() != static_cast<usize>(std::popcount(frame.Mask)) || records.Stride != EDGE_BYTES)
    {
        return false;
    }
    for (usize index = 0; index < frame.Count; ++index)
    {
        if ((frame.Mask & (1U << index)) == 0)
        {
            continue;
        }
        usize row = 0;
        renderer::WorldKnifeEdge edge;
        if (records.FindRow(index == 0 ? "right" : "left", row) == false ||
            renderer::TryGetWorldKnifeEdge(scene, {frame.Screens[index].SourceId, frame.Revision}, edge) == false)
        {
            return false;
        }
        usize offset = row * records.Stride;
        for (math::Vector3 vector : {edge.OriginWorld, edge.DirectionWorld, edge.CoveredDirectionWorld})
        {
            usize component = offset;
            for (float32 expected : {vector.X, vector.Y, vector.Z})
            {
                uint32 word = 0;
                if (core::TryReadLittleEndian({records.Bytes.GetDataOrNull() + component, sizeof(word)}, word) ==
                        false ||
                    std::bit_cast<float32>(word) != expected)
                {
                    return false;
                }
                component += sizeof(word);
            }
            offset += ROW_WORDS * sizeof(uint32);
        }
    }
    return true;
}

bool ReadRow(Consumer& inoutGraph, Row& outRow) noexcept
{
    for (uint32 index = 0; index < packages::edge_knife::RESOURCES.GetSize(); ++index)
    {
        rhi::BufferHandle buffer;
        usize bytes = 0;
        if (inoutGraph.Activation.GetActiveOrNull()->GetPersistentBuffer(index, buffer, bytes) == RasterStatus::Ready &&
            bytes == renderer::MAX_VIRTUAL_DETECTOR_CELLS * LUDUS_DETECTOR_CELL_BYTES)
        {
            return inoutGraph.Read(buffer, outRow);
        }
    }
    return Expect(false, "finding the raw detector cells");
}

bool IsNear(renderer::WaveField a, renderer::WaveField b) noexcept
{
    const float64 x = a.Real - b.Real;
    const float64 y = a.Imaginary - b.Imaginary;
    return x * x + y * y < FIELD_TOLERANCE * FIELD_TOLERANCE;
}

bool CheckFrame(Consumer& inoutGraph, const Frame& frame, const WorldRecordLayout& layout) noexcept
{
    renderer::RenderGraphSceneDescription scene;
    scene.Inputs = frame.Inputs();
    scene.HasMaterialInterface = true;
    StaticArray<renderer::VirtualDetectorCell, COLUMNS> cells{};
    Row row{};
    const bool hasProvider = frame.Edges.IsPublished();
    if (hasProvider == true &&
        inoutGraph.Activation.SetExternalInput(layout.Resource, frame.Edges, frame.Edges.GetRevision()) !=
            RasterStatus::Ready)
    {
        return Expect(false, "binding the selected blades");
    }
    inoutGraph.ContentRevision = frame.Revision;
    inoutGraph.SceneOrNull = &scene.Inputs;
    const bool isDrawn = inoutGraph.Draw(frame.Revision);
    inoutGraph.SceneOrNull = nullptr;
    if (isDrawn == false ||
        Expect(inoutGraph.Activation.GetActiveOrNull()->GetSubmittedRaySamples() == 1, "fresh accumulation") == false ||
        ReadRow(inoutGraph, row) == false ||
        renderer::MeasureSelectedDetectorEdges(scene, SCENE_BYTES, frame.Mask, cells) != RasterStatus::Ready)
    {
        return Expect(false, "measuring both paths");
    }
    for (usize index = 0; index < COLUMNS; ++index)
    {
        renderer::VirtualDetectorRecord record;
        if (renderer::TryDecodeVirtualDetectorRecord(
                {row.GetData() + index * LUDUS_DETECTOR_CELL_BYTES, LUDUS_DETECTOR_CELL_BYTES},
                record) == false)
        {
            return Expect(false, "decoding a measured cell");
        }
        const renderer::VirtualDetectorCell& gpu = record.Cell;
        const renderer::VirtualDetectorCell& cpu = cells[index];
        const math::Vector3d delta = gpu.PositionWorld - cpu.PositionWorld;
        const bool isMatched = hasProvider == false
                                   ? gpu.Status == VirtualDetectorStatus::QueryFailure && gpu.RelativePower == 0
                                   : gpu.Status == cpu.Status && gpu.HasOmittedEdges == cpu.HasOmittedEdges &&
                                         gpu.IsDirectVisible == cpu.IsDirectVisible &&
                                         gpu.HasBlockedPath == cpu.HasBlockedPath &&
                                         IsNear(gpu.Field, cpu.Field) == true &&
                                         IsNear(gpu.DiffractedField, cpu.DiffractedField) == true &&
                                         math::Abs(gpu.RelativePower - cpu.RelativePower) < POWER_TOLERANCE;
        if (isMatched == false || record.SourceGeneration != frame.Revision || record.Columns != COLUMNS ||
            record.Rows != 1 || record.Response != frame.Detector.Response ||
            (hasProvider == true && index == CENTER && gpu.Status != frame.ExpectedCenter) ||
            math::Dot(delta, delta) >= POSITION_TOLERANCE * POSITION_TOLERANCE)
        {
            LUDUS_LOG_ERROR(LOG_INPUTS,
                            "Frame {} cell {} generation {} GPU status {} power {}, CPU status {} power {}",
                            frame.Revision,
                            index,
                            record.SourceGeneration,
                            static_cast<uint32>(gpu.Status),
                            gpu.RelativePower,
                            static_cast<uint32>(cpu.Status),
                            cpu.RelativePower);
            return false;
        }
        if (index == CENTER)
        {
            LUDUS_LOG_INFO(LOG_INPUTS,
                           "Frame {} mask {} center ({}, {}) power {} status {} omitted {}",
                           frame.Revision,
                           frame.Mask,
                           gpu.Field.Real,
                           gpu.Field.Imaginary,
                           gpu.RelativePower,
                           static_cast<uint32>(gpu.Status),
                           gpu.HasOmittedEdges);
        }
    }
    return true;
}
} // namespace

bool RunKnife(rhi::DeviceHandle device,
              rhi::SurfaceHandle surface,
              format::ShaderTarget target,
              std::string_view path) noexcept
{
    const WorldRecordLayout* layoutOrNull = FindLayoutOrNull(packages::edge_knife::WORLD_RECORDS, EDGE_BYTES, target);
    Consumer live{device, surface, {}};
    Consumer second{device, surface, {}};
    Bench bench;
    data::WorldDataDeclaration declaration;
    data::WorldDataSession session;
    data::WorldDataPublisher publisher;
    data::WorldDataError error;
    if (layoutOrNull == nullptr || live.Load(path) == false || second.Load(path) == false ||
        bench.Load(KNIFE) == false || declaration.Query.Component.Set("knife") == false ||
        declaration.Query.Tag.Set("edge") == false ||
        publisher.Initialize(device, { .StreamCount = 1 }) != RasterStatus::Ready)
    {
        return Expect(false, "creating the knife bench");
    }
    declaration.Layout = *layoutOrNull;
    declaration.Query.Capacity = CAPACITY;
    declaration.Columns = COLUMNS_WORLD;
    declaration.Mappings = MAPPINGS;
    Frame& current = bench.Current;
    live.Activation.SetMissingExternalInput(renderer::RenderGraphMissingExternalInput::UseEmpty);
    if (session.Activate({&declaration, 1}, bench, nullptr, error) != data::WorldDataStatus::Ready ||
        CheckFrame(live, current, *layoutOrNull) == false)
    {
        return Expect(false, "refusing a missing provider");
    }
    uint64 tick = 0;
    Frame capture;
    const auto present = [&](std::string_view world, bool shouldDelay) {
        if (tick != 0)
        {
            const StaticArray<data::WorldChange, 2> changes{{
                { .Entity = "right", .Kind = data::WorldChangeKind::Structure },
                { .Entity = "left", .Kind = data::WorldChangeKind::Structure },
            }};
            if (bench.Load(world) == false || session.Commit(changes) != Progress::Ready)
            {
                return false;
            }
        }
        if (session.Present(++tick) != Progress::Ready)
        {
            return Expect(false, session.GetError(0).Message.View());
        }
        const data::WorldDataRecords records = session.GetRecords(0);
        const uint64 revision = session.GetRevision();
        current.Revision = revision + 1;
        if (Expect(CheckMapping(current, records), "mapped count and World directions") == false)
        {
            return false;
        }
        const data::WorldSceneInputVersion ready{revision, revision, revision, {}};
        StaticArray<data::WorldSceneInputVersion, data::WORLD_SCENE_INPUT_COUNT> versions{{ready, ready, ready}};
        if (shouldDelay == true)
        {
            versions[static_cast<usize>(data::WorldSceneInput::Sensor)] = {};
        }
        Progress state = publisher.Submit({ .Revision = revision, .Records = {&records, 1}, .SceneInputs = versions });
        if (shouldDelay == true)
        {
            if (state != Progress::Pending || publisher.Advance() != Progress::Pending ||
                publisher.GetSnapshot().Get() == nullptr ||
                publisher.GetSnapshot()->GetRevision() != capture.Revision - 1 ||
                CheckFrame(second, capture, *layoutOrNull) == false)
            {
                return Expect(false, "retaining the prior frame while the sensor is late");
            }
            if (publisher.CompleteSceneInput(publisher.GetPreparation().Id, data::WorldSceneInput::Sensor, ready) !=
                Progress::Ready)
            {
                return false;
            }
        }
        const uint64 start = time::NowTicks();
        while (state == Progress::Pending && time::NowTicks() - start < TIMEOUT)
        {
            threading::YieldThread();
            state = publisher.Advance();
        }
        const SharedPtr<const data::WorldDataSnapshot> snapshot = publisher.GetSnapshot();
        if (state != Progress::Ready || snapshot.Get() == nullptr || snapshot->GetRevision() != revision ||
            current.Edges.Import(snapshot, 0) != RasterStatus::Ready)
        {
            return Expect(false, "publishing a coherent World snapshot");
        }
        if (shouldDelay == false)
        {
            const data::WorldDataPublicationCounters before = publisher.GetCounters();
            if (publisher.Submit({ .Revision = revision, .Records = {&records, 1}, .SceneInputs = versions }) !=
                    Progress::Ready ||
                publisher.GetCounters().Reused != before.Reused + 1 ||
                publisher.GetCounters().UploadBytes != before.UploadBytes)
            {
                return Expect(false, "reusing a static frame without an upload");
            }
        }
        return CheckFrame(live, current, *layoutOrNull);
    };
    if (present(KNIFE, false) == false)
    {
        return false;
    }
    current.Screens[0].ShapeToWorld.Columns[0] = {0, 1, 0};
    current.Screens[0].ShapeToWorld.Columns[1] = {-1, 0, 0};
    current.Screens[0].ShapeToWorld.Translation.X = HALF_SLIT;
    if (present(KNIFE, false) == false)
    {
        return false;
    }
    capture = current;
    Row captured{};
    if (ReadRow(live, captured) == false)
    {
        return false;
    }
    second.View.CameraPosition = {1, 2, 1};
    if (second.Activation.Resize(HEIGHT, WIDTH) != RasterStatus::Ready)
    {
        return Expect(false, "resizing the second view");
    }
    current.Screens[0].ShapeToWorld = {};
    current.Screens[0].ShapeToWorld.Translation.X = HALF_SLIT;
    current.Detector.CenterWorld.X = HALF_SLIT;
    current.Detector.AxisXWorld = {0, 1, 0};
    current.Detector.AxisYWorld = {-1, 0, 0};
    current.Light.Position.Y = HALF_SLIT;
    if (present(KNIFE, true) == false)
    {
        return false;
    }
    Row replay{};
    if (ReadRow(second, replay) == false || Expect(replay == captured, "camera and resize invariance") == false)
    {
        return false;
    }
    current.Detector.AxisXWorld = {1, 0, 0};
    current.Detector.AxisYWorld = {0, 1, 0};
    current.Light.Position.Y = 0;
    current.Detector.CenterWorld.X = 0;
    current.Count = 2;
    current.Screens[1].ShapeToWorld.Translation.X = -HALF_SLIT;
    current.Screens[1].ShapeToWorld.Columns[0] = {-1, 0, 0};
    current.Mask = 3;
    if (present(SLIT, false) == false)
    {
        return false;
    }
    current.Mask = 2;
    current.Detector.Response = renderer::VirtualDetectorResponse::LinearXV1;
    if (present(LEFT, false) == false)
    {
        return false;
    }
    current.Mask = 0;
    if (present(DIRECT, false) == false)
    {
        return false;
    }
    current.Mask = 2;
    current.Screens[0].ShapeToWorld.Translation = {-HALF_SLIT, 0, -0.5F};
    current.ExpectedCenter = VirtualDetectorStatus::MultipleDiffraction;
    if (present(LEFT, false) == false)
    {
        return false;
    }
    current.Count = SURFACES;
    current.ExpectedCenter = VirtualDetectorStatus::EdgeCapacity;
    return present(LEFT, false) == true && ReadRow(second, replay) == true &&
           Expect(replay == captured, "retaining the animated capture through later edits");
}
} // namespace external_inputs
