// Issue 4218. The same mapped sample pass as the Editor, against the independent diffraction World controls.
#include "slits.h"
#include "../../../modules/graphics/renderer/tests/wave_screens_reference.h"
#include "../slit_world.hpp"
#include "consumer.h"

#include <bit>

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>

namespace
{
using namespace external_inputs;
namespace screens = ludus::testing::screens;
namespace graph = ludus::render_graph_packages::slits;
using renderer::VirtualDetectorCell;
using renderer::VirtualDetectorStatus;
using screens::Node;
using screens::Operation;
using Progress = ludus::runtime::variables::Progress;

constexpr usize COLUMNS = 161;
constexpr usize CENTER = COLUMNS / 2;
constexpr usize SCENE_BYTES = usize{4} * 1024 * 1024;
constexpr usize EDGE_CAPACITY = 8;
// Pin the frozen pair during replacement and allow one transfer beyond the ordinary drawable pair.
constexpr usize BACKINGS = data::DEFAULT_BACKINGS_PER_STREAM + 1;
constexpr uint64 RESIDENT_LIMIT = BACKINGS * (data::WORLD_DATA_RECORDS_OFFSET + EDGE_CAPACITY * EDGE_BYTES);
constexpr usize DOUBLE_EDGES = 4;
constexpr usize THREE_OPENINGS = 3;
constexpr float32 WINDOW_WORLD = 0.8F;
constexpr float32 WAVELENGTH_WORLD = 0.005F;
constexpr float32 HALF_SLIT_WORLD = 0.025F;
constexpr float32 INNER_WORLD = 0.08F;
constexpr float32 OUTER_WORLD = 0.12F;
constexpr StaticArray<float32, DOUBLE_EDGES> EDGES{{-OUTER_WORLD, -INNER_WORLD, INNER_WORLD, OUTER_WORLD}};
constexpr StaticArray<float32, 2> SINGLE_EDGES{{-HALF_SLIT_WORLD, HALF_SLIT_WORLD}};
constexpr uint32 ALL = (1U << DOUBLE_EDGES) - 1;
constexpr uint32 OMIT_INNER = ALL ^ 2U;
constexpr float64 FIELD_ERROR = 0.0015;
constexpr float64 POWER_ERROR = 0.004;
constexpr float64 POSITION_ERROR_WORLD = 1e-6;
constexpr float64 PHASE_FLOOR = 0.05;
constexpr float64 PHASE_ERROR_RADIANS = 0.031;
constexpr int SKIPPED = 77;
using Cells = StaticArray<VirtualDetectorCell, COLUMNS>;
using Row = StaticArray<uint8, COLUMNS * LUDUS_DETECTOR_CELL_BYTES>;

constexpr usize SINGLE_NODES = 3;
constexpr StaticArray<Node, SINGLE_NODES> SINGLE{{
    { .Id = 1, .Operation = Operation::Plane },
    { .Id = 2, .Operation = Operation::Strip, .Width = 0.05 },
    { .Id = 3, .Operation = Operation::Difference, .First = 0, .Second = 1 },
}};
constexpr usize TWO_CUT_NODES = 5;
constexpr StaticArray<Node, TWO_CUT_NODES> TWO_CUTS{{
    { .Id = 1, .Operation = Operation::Plane },
    { .Id = 2, .Operation = Operation::Strip, .CentreU = -0.1, .Width = 0.04 },
    { .Id = 3, .Operation = Operation::Strip, .CentreU = 0.1, .Width = 0.04 },
    { .Id = 4, .Operation = Operation::Union, .First = 1, .Second = 2 },
    { .Id = 5, .Operation = Operation::Difference, .First = 0, .Second = 3 },
}};

// Freeze physical inputs, selected owners and the GPU publication together. Replaying never consults the live provider.
struct Frame final
{
    Array<renderer::AnalyticSurface> Surfaces;
    Array<renderer::WorldBoundaryOwner> Owners;
    renderer::RenderGraphExternalInput Input;
    uint32 Mask = 0;
    usize EdgeCount = 0;

    bool Freeze(screens::SlitWorld& inoutWorld, const data::WorldDataRecords& records) noexcept
    {
        if (inoutWorld.TryMakeSurfaces(Surfaces) == false ||
            inoutWorld.Boundaries.ResolveRows(records, Owners) != data::WorldDataStatus::Ready ||
            Owners.GetSize() != records.GetActiveCount() || records.OmittedCount != 0)
        {
            return false;
        }
        for (const renderer::WorldBoundaryOwner& owner : Owners)
        {
            if (inoutWorld.Boundaries.CheckOwner(owner) != renderer::WorldBoundaryLookup::Found)
            {
                return false;
            }
        }
        // A compacted row is not a bit number. Match the physical owner in this generation.
        for (uint32 index = 0; index < Surfaces.GetSize(); ++index)
        {
            for (uint32 local = 0; local < renderer::GetAnalyticEdgeCount(Surfaces[index]); ++local)
            {
                renderer::AnalyticEdge edge;
                if (EdgeCount >= EDGE_CAPACITY ||
                    renderer::TryGetAnalyticEdge({Surfaces.GetData(), Surfaces.GetSize()}, index, local, edge) == false)
                {
                    return false;
                }
                for (const renderer::WorldBoundaryOwner& owner : Owners)
                {
                    if (edge.SourceId == owner.SourceId && edge.BoundaryId == owner.BoundaryId)
                    {
                        Mask |= 1U << EdgeCount;
                    }
                }
                ++EdgeCount;
            }
        }
        return EdgeCount == records.ExtractedCount && static_cast<usize>(std::popcount(Mask)) == Owners.GetSize();
    }
};

template <typename T, usize N>
bool ReadBuffer(Consumer& inoutView, usize expectedBytes, StaticArray<T, N>& outRow) noexcept
{
    for (uint32 index = 0; index < graph::RESOURCES.GetSize(); ++index)
    {
        rhi::BufferHandle buffer;
        usize bytes = 0;
        if (inoutView.Activation.GetActiveOrNull()->GetPersistentBuffer(index, buffer, bytes) == RasterStatus::Ready &&
            bytes == expectedBytes)
        {
            return inoutView.Read(buffer, outRow);
        }
    }
    return Expect(false, "finding the raw detector buffer");
}

bool IsMatched(const VirtualDetectorCell& cpu, const VirtualDetectorCell& gpu) noexcept
{
    const math::Vector3d delta = gpu.PositionWorld - cpu.PositionWorld;
    // Argument of gpu * conjugate(cpu), continuous across the +/- pi cut. Phase is undefined at a null.
    const bool hasPhase = wave_test::ComputePower(cpu.Field) >= PHASE_FLOOR * PHASE_FLOOR;
    const float64 phase =
        hasPhase == false ? 0
                          : math::Atan2(gpu.Field.Imaginary * cpu.Field.Real - gpu.Field.Real * cpu.Field.Imaginary,
                                        gpu.Field.Real * cpu.Field.Real + gpu.Field.Imaginary * cpu.Field.Imaginary);
    return cpu.Status == gpu.Status && cpu.HasBlockedPath == gpu.HasBlockedPath &&
           cpu.IsDirectVisible == gpu.IsDirectVisible && cpu.HasOmittedEdges == gpu.HasOmittedEdges &&
           math::Dot(delta, delta) <= POSITION_ERROR_WORLD * POSITION_ERROR_WORLD &&
           wave_test::ComputeDistance(cpu.Field, gpu.Field) <= FIELD_ERROR &&
           wave_test::ComputeDistance(cpu.DiffractedField, gpu.DiffractedField) <= FIELD_ERROR &&
           math::Abs(cpu.RelativePower - gpu.RelativePower) <= POWER_ERROR && math::Abs(phase) <= PHASE_ERROR_RADIANS;
}

struct RawSample final
{
    math::Vector4 Values;
    StaticArray<uint32, ROW_WORDS> Header;
};
static_assert(sizeof(RawSample) == LUDUS_DETECTOR_SAMPLE_BYTES);

bool CheckFailedQuery(Consumer& inoutView, usize index) noexcept
{
    StaticArray<RawSample, COLUMNS + 1> samples{};
    if (ReadBuffer(inoutView, renderer::MAX_VIRTUAL_DETECTOR_SAMPLES * LUDUS_DETECTOR_SAMPLE_BYTES, samples) == false)
    {
        return false;
    }
    const RawSample& failed = samples[index];
    const uint32 status = (failed.Header[0] >> LUDUS_DETECTOR_HEADER_STATUS_SHIFT) & LUDUS_DETECTOR_HEADER_STATUS_MASK;
    return Expect(status == LUDUS_DETECTOR_STATUS_QUERY_FAILURE && failed.Values == math::Vector4{},
                  "failed selection or visibility yields an unresolved sample");
}

struct Detector final
{
    renderer::DirectLight Light;
    renderer::VirtualDetector Window;
    uint64 Generation = 0;

    Detector() noexcept
    {
        Light.SourceId = 700;
        Light.Kind = renderer::LightKind::Point;
        Light.Position = {0, 0, 0.5F};
        Light.WavelengthWorld = WAVELENGTH_WORLD;
        Window.SourceId = 900;
        Window.CenterWorld = {0, 0, -1};
        Window.WidthWorld = WINDOW_WORLD;
        Window.HeightWorld = WINDOW_WORLD / static_cast<float32>(COLUMNS);
        Window.Columns = COLUMNS;
        Window.WavelengthWorld = WAVELENGTH_WORLD;
    }

    bool Draw(Consumer& inoutView, const Frame& frame, renderer::SceneShaderInputs& inoutInputs) noexcept
    {
        inoutInputs.AnalyticSurfaces = {frame.Surfaces.GetData(), frame.Surfaces.GetSize()};
        inoutInputs.Lights = {&Light, 1};
        inoutView.ContentRevision = ++Generation;
        inoutView.SceneOrNull = &inoutInputs;
        const bool isDrawn = inoutView.Activation.SetExternalInput(graph::WORLD_RECORDS[0].Resource,
                                                                   frame.Input,
                                                                   frame.Input.GetRevision()) == RasterStatus::Ready &&
                             inoutView.Draw(Generation) == true;
        inoutView.SceneOrNull = nullptr;
        return isDrawn == true && inoutView.Activation.GetActiveOrNull()->GetSubmittedRaySamples() == 1;
    }

    template <usize N>
    bool Inspect(Consumer& inoutView, const Frame& frame, const StaticArray<float32, N>& positions) noexcept
    {
        StaticArray<RawSample, EDGE_CAPACITY> columns{};
        renderer::SceneShaderInputs inputs;
        if (Draw(inoutView, frame, inputs) == false ||
            ReadBuffer(inoutView, renderer::MAX_VIRTUAL_DETECTOR_SAMPLES * LUDUS_DETECTOR_SAMPLE_BYTES, columns) ==
                false)
        {
            return false;
        }
        for (usize i = 0; i < columns.GetSize(); ++i)
        {
            const math::Vector4 expected =
                i < N ? math::Vector4{positions[i], 1, i % 2 == 0 ? -1.F : 1.F, 0} : math::Vector4{};
            if (columns[i].Values != expected || columns[i].Header[0] != N || columns[i].Header[1] != EDGE_CAPACITY)
            {
                return Expect(false, "ordered oriented lines followed by empty columns");
            }
        }
        return true;
    }

    bool Measure(Consumer& inoutView,
                 const Frame& frame,
                 Cells& outCells,
                 VirtualDetectorStatus expected = VirtualDetectorStatus::Measured) noexcept
    {
        Row row{};
        Cells reference{};
        renderer::RenderGraphSceneDescription scene;
        scene.Inputs.DetectorOrNull = &Window;
        scene.HasMaterialInterface = true;
        if (Draw(inoutView, frame, scene.Inputs) == false ||
            ReadBuffer(inoutView, renderer::MAX_VIRTUAL_DETECTOR_CELLS * LUDUS_DETECTOR_CELL_BYTES, row) == false ||
            renderer::MeasureSelectedDetectorEdges(scene, SCENE_BYTES, frame.Mask, reference) != RasterStatus::Ready)
        {
            return Expect(false, "drawing and reading a new generation");
        }
        for (usize i = 0; i < COLUMNS; ++i)
        {
            renderer::VirtualDetectorRecord record;
            if (renderer::TryDecodeVirtualDetectorRecord(
                    {row.GetData() + i * LUDUS_DETECTOR_CELL_BYTES, LUDUS_DETECTOR_CELL_BYTES},
                    record) == false ||
                record.SourceGeneration != Generation || record.Columns != COLUMNS || record.Rows != 1)
            {
                return Expect(false, "decoding the current generation");
            }
            outCells[i] = record.Cell;
            if (record.Cell.Status != expected || IsMatched(reference[i], record.Cell) == false)
            {
                LUDUS_LOG_ERROR(LOG_INPUTS,
                                "Generation {} mask {} column {} CPU {} power {} GPU {} power {}",
                                Generation,
                                frame.Mask,
                                i,
                                static_cast<uint32>(reference[i].Status),
                                reference[i].RelativePower,
                                static_cast<uint32>(record.Cell.Status),
                                record.Cell.RelativePower);
                return false;
            }
        }
        return true;
    }
};

struct Presentation final
{
    screens::SlitWorld World;
    data::WorldDataSession Session;
    data::WorldDataPublisher Publisher;
    uint64 Tick = 0;

    bool Extract(Frame& outFrame, usize count, bool shouldHold = false) noexcept
    {
        if (Session.Present(++Tick) != Progress::Ready)
        {
            return Expect(false, Session.GetError(0).Message.View());
        }
        const data::WorldDataRecords records = Session.GetRecords(0);
        const uint64 revision = Session.GetRevision();
        if (records.Members.GetSize() != World.Entities.GetSize() || records.GetActiveCount() != count ||
            outFrame.Freeze(World, records) == false)
        {
            return Expect(false, "resolving the current World owners");
        }
        const data::WorldSceneInputVersion ready{revision, revision, revision, {}};
        StaticArray<data::WorldSceneInputVersion, data::WORLD_SCENE_INPUT_COUNT> inputs{{ready, ready, ready}};
        if (shouldHold == true)
        {
            inputs[static_cast<usize>(data::WorldSceneInput::Visibility)] = {};
        }
        const Progress submitted =
            Publisher.Submit({ .Revision = revision, .Records = {&records, 1}, .SceneInputs = inputs });
        if (shouldHold == true)
        {
            return Expect(submitted == Progress::Pending && Publisher.Advance() == Progress::Pending &&
                              Publisher.GetSnapshot().Get() != nullptr &&
                              Publisher.GetSnapshot()->GetRevision() < revision,
                          "holding the visibility upload while the new records transfer");
        }
        return (submitted == Progress::Ready || submitted == Progress::Pending) && Publish(outFrame);
    }

    bool Publish(Frame& inoutFrame) noexcept
    {
        const uint64 start = time::NowTicks();
        Progress state = Publisher.Advance();
        while (state == Progress::Pending && time::NowTicks() - start < TIMEOUT)
        {
            threading::YieldThread();
            state = Publisher.Advance();
        }
        const data::WorldDataPublicationCounters counters = Publisher.GetCounters();
        LUDUS_LOG_INFO(LOG_INPUTS,
                       "Revision {} edges {} selected {} publication {} ns resident {} bytes",
                       Session.GetRevision(),
                       inoutFrame.EdgeCount,
                       inoutFrame.Owners.GetSize(),
                       counters.LastLatencyNanoseconds,
                       Publisher.GetResidentBytes());
        const SharedPtr<const data::WorldDataSnapshot> snapshot = Publisher.GetSnapshot();
        return Expect(state == Progress::Ready && snapshot.Get() != nullptr &&
                          snapshot->GetRevision() == Session.GetRevision() &&
                          inoutFrame.Input.Import(snapshot, 0) == RasterStatus::Ready,
                      "publishing a frozen frame");
    }
};

bool MatchRows(const Cells& first, const Cells& second) noexcept
{
    for (usize i = 0; i < COLUMNS; ++i)
    {
        if (IsMatched(first[i], second[i]) == false)
        {
            return Expect(false, "equivalent constructions at the same physical positions");
        }
    }
    return true;
}

// Place receivers independently of both detectors. The point-source solution and incoherent control are those of #4167.
bool CheckControl(const Cells& cells, const Detector& detector, bool isDouble, bool shouldPlot) noexcept
{
    wave_test::ScreenBench bench;
    bench.SourceWorld = {static_cast<float64>(detector.Light.Position.X),
                         static_cast<float64>(detector.Light.Position.Y),
                         0.5};
    bench.WavelengthWorld = static_cast<float64>(WAVELENGTH_WORLD);
    bench.OpeningCount = isDouble == true ? 2 : 1;
    bench.ScreenCount = 2 * bench.OpeningCount;
    for (usize i = 0; i < bench.ScreenCount; ++i)
    {
        const float32 x = isDouble == true ? EDGES[i] : (i == 0 ? -HALF_SLIT_WORLD : HALF_SLIT_WORLD);
        bench.Screens[i] = {static_cast<float64>(x), i % 2 == 1};
    }
    const wave_test::ReceiverWindow window
    {
        .CenterWorld = {0, 0, -1},
        .WidthWorld = static_cast<float64>(WINDOW_WORLD),
        .HeightWorld = static_cast<float64>(detector.Window.HeightWorld),
        .Columns = COLUMNS,
    };
    const wave_test::CellSamples samples{detector.Window.FootprintSamples, detector.Window.FootprintSamples};
    constexpr float64 MINIMUM_INTERFERENCE = 0.1;
    constexpr usize REFERENCE_STRIDE = 8;
    constexpr float64 SINGLE_CROSSING = 0.075;
    constexpr float64 INNER_CROSSING = 0.24;
    constexpr float64 OUTER_CROSSING = 0.36;
    constexpr float64 PROJECTION = 3;
    float64 interference = 0;
    for (usize i = 0; i < COLUMNS; ++i)
    {
        const VirtualDetectorCell& cell = cells[i];
        const wave_test::ReceiverCell address{i, 0};
        const math::Vector3d point = wave_test::ComputeReceiverCenter(window, address);
        const float64 x = math::Abs(point.X + (PROJECTION - 1) * bench.SourceWorld.X);
        const bool isClear = isDouble == true ? x > INNER_CROSSING && x < OUTER_CROSSING : x < SINGLE_CROSSING;
        if (math::Abs(point.X - cell.PositionWorld.X) > POSITION_ERROR_WORLD || cell.IsDirectVisible != isClear)
        {
            return Expect(false, "geometric shadow crossings");
        }
        if (i % REFERENCE_STRIDE != 0 && shouldPlot == false)
        {
            continue;
        }
        const renderer::WaveField exact = wave_test::EvaluateScreensField(bench, point);
        const float64 power = samples.AcrossX == 1 ? wave_test::ComputePower(exact)
                                                   : wave_test::AverageScreensPower(bench, window, address, samples);
        const float64 incoherent = wave_test::EvaluateIncoherentPower(bench, point);
        interference = math::Max(interference, math::Abs(wave_test::ComputePower(cell.Field) - incoherent));
        if (wave_test::ComputeDistance(cell.Field, exact) > FIELD_ERROR ||
            math::Abs(cell.RelativePower - power) > POWER_ERROR)
        {
            return Expect(false, "independent edge sum and mean footprint power");
        }
        if (shouldPlot == true)
        {
            LUDUS_LOG_INFO(LOG_INPUTS,
                           "slit,{},{},{},{},{},{},{}",
                           bench.OpeningCount,
                           point.X,
                           cell.RelativePower,
                           power,
                           incoherent,
                           cell.Field.Real,
                           cell.Field.Imaginary);
        }
    }
    return Expect(interference > MINIMUM_INTERFERENCE, "the incoherent sum must fail");
}

bool CheckSelections(Presentation& inoutBench,
                     const WorldRecordLayout& layout,
                     const Frame& full,
                     Consumer& inoutView,
                     Detector& inoutDetector,
                     const Cells& all) noexcept
{
    data::WorldDataDeclaration declaration = screens::MakeBoundaryDeclaration(inoutBench.World, layout);
    constexpr usize KEPT = DOUBLE_EDGES - 1;
    StaticArray<data::WorldElementId, KEPT> ids{};
    usize next = 0;
    for (usize i = 0; i < DOUBLE_EDGES; ++i)
    {
        if ((OMIT_INNER & (1U << i)) != 0)
        {
            ids[next++] = {full.Owners[i].Entity.View(), full.Owners[i].Key};
        }
    }
    data::WorldDataError error;
    declaration.Elements.Filter.HasSubset = true;
    for (usize count : {KEPT, usize{0}})
    {
        Frame subset;
        Cells cells{};
        declaration.Elements.Filter.Subset = {ids.GetData(), count};
        if (inoutBench.Session.Replace(0, declaration, error) != data::WorldDataStatus::Ready ||
            inoutBench.Extract(subset, count) == false || subset.Mask != (count == 0 ? 0 : OMIT_INNER) ||
            inoutDetector.Measure(inoutView, subset, cells) == false)
        {
            return Expect(false, "measuring only the retained owners");
        }
        for (usize i = 0; i < COLUMNS; ++i)
        {
            const VirtualDetectorCell& cell = cells[i];
            if (cell.IsDirectVisible != all[i].IsDirectVisible || cell.HasOmittedEdges == false ||
                (count == 0 && cell.RelativePower != (cell.IsDirectVisible == true ? 1 : 0)))
            {
                return Expect(false, "filtering keeps the entire direct shadow");
            }
        }
        if (count == KEPT)
        {
            // Remove just the left inner edge's diffraction. Its half-plane transmits the straight path at
            // the left probe, while the path to the centre lies in its shadow.
            wave_test::ScreenBench reference;
            reference.SourceWorld = {0, 0, 0.5};
            reference.WavelengthWorld = static_cast<float64>(WAVELENGTH_WORLD);
            for (usize column : {COLUMNS / 8, CENTER})
            {
                const math::Vector3d point = all[column].PositionWorld;
                renderer::WaveField omitted = wave_test::EvaluateScreenField(reference, {-INNER_WORLD, true}, point);
                if (column != CENTER)
                {
                    omitted.Real -= 1;
                }
                const renderer::WaveField difference{all[column].Field.Real - cells[column].Field.Real,
                                                     all[column].Field.Imaginary - cells[column].Field.Imaginary};
                if (wave_test::ComputeDistance(omitted, difference) > FIELD_ERROR)
                {
                    return Expect(false, "only the omitted edge disappears");
                }
            }
        }
        if (cells[CENTER].RelativePower == all[CENTER].RelativePower)
        {
            return Expect(false, "the omitted edge changes the field");
        }
    }
    declaration.Elements.Filter = { .Predicates = screens::INFINITE_LINES };
    return inoutBench.Session.Replace(0, declaration, error) == data::WorldDataStatus::Ready;
}

bool CheckAnimation(Presentation& inoutBench,
                    Consumer& inoutView,
                    Detector& inoutDetector,
                    const Cells& original) noexcept
{
    // Publish the complete selection again before changing the geometry.
    Frame frozen;
    Cells cells{};
    if (inoutBench.Extract(frozen, DOUBLE_EDGES) == false || inoutDetector.Measure(inoutView, frozen, cells) == false ||
        MatchRows(original, cells) == false)
    {
        return false;
    }
    const uint64 previous = inoutBench.Publisher.GetSnapshot()->GetRevision();
    screens::ScreenEntity& entity = inoutBench.World.Entities[0];
    Node& cutter = entity.Screen.Nodes[1];
    Node& array = entity.Screen.Nodes[2];
    constexpr float64 OPENING = 0.05;
    constexpr float64 PITCH = 0.22;
    cutter.Width = OPENING;
    Frame next;
    if (inoutBench.Session.Invalidate() != Progress::Ready || inoutBench.Extract(next, DOUBLE_EDGES, true) == false)
    {
        return false;
    }
    const uint64 pending = inoutBench.Session.GetRevision();
    const data::WorldSceneInputVersion ready{pending, pending, pending, {}};
    inoutView.View.CameraPosition = {1, 2, 1};
    if (WaitUntilReady("resizing the inspection view",
                       inoutView.Activation.Resize(HEIGHT, WIDTH),
                       [&] { return inoutView.Activation.Poll(); }) == false ||
        inoutDetector.Measure(inoutView, frozen, cells) == false || MatchRows(original, cells) == false ||
        Expect(inoutBench.World.Boundaries.CheckOwner(frozen.Owners[0]) == renderer::WorldBoundaryLookup::Stale,
               "the live generation rejects the old owner") == false ||
        inoutBench.Publisher.GetSnapshot()->GetRevision() != previous ||
        inoutBench.Publisher.CompleteSceneInput(inoutBench.Publisher.GetPreparation().Id,
                                                data::WorldSceneInput::Visibility,
                                                ready) != Progress::Ready ||
        inoutBench.Publish(next) == false || inoutDetector.Measure(inoutView, next, cells) == false ||
        cells[CENTER].RelativePower == original[CENTER].RelativePower)
    {
        return Expect(false, "holding a frozen view across an upload and resize");
    }
    frozen = {};
    const Cells widened = cells;
    const uint64 revision = inoutBench.Publisher.GetSnapshot()->GetRevision();
    array.Pitch = OPENING;
    if (inoutBench.Session.Invalidate() != Progress::Ready ||
        inoutBench.Session.Present(++inoutBench.Tick) != Progress::Blocked ||
        inoutBench.Session.GetError(0).Message.Length == 0 ||
        inoutBench.Publisher.GetSnapshot()->GetRevision() != revision ||
        inoutDetector.Measure(inoutView, next, cells) == false || MatchRows(widened, cells) == false)
    {
        return Expect(false, "touching strict slits preserve the previous publication");
    }
    array.Pitch = PITCH;
    Frame spaced;
    if (inoutBench.Session.Invalidate() != Progress::Ready || inoutBench.Extract(spaced, DOUBLE_EDGES) == false ||
        inoutDetector.Measure(inoutView, spaced, cells) == false ||
        cells[CENTER].RelativePower == widened[CENTER].RelativePower)
    {
        return Expect(false, "a valid pitch recovers the measurement");
    }
    array.Count = THREE_OPENINGS;
    constexpr uint64 FIRST_INTERVAL_ID = 100;
    for (uint64 i = 0; i <= THREE_OPENINGS; ++i)
    {
        entity.Screen.IntervalSourceIds.Add(FIRST_INTERVAL_ID + i);
    }
    Frame three;
    return inoutBench.Session.Invalidate() == Progress::Ready &&
           inoutBench.Extract(three, 2 * THREE_OPENINGS) == true &&
           inoutDetector.Measure(inoutView, three, cells, VirtualDetectorStatus::EdgeCapacity) == true;
}

bool CheckBlocker(Frame& inoutFrame, Consumer& inoutView, Detector& inoutDetector) noexcept
{
    // The sphere sits halfway down the source leg to the leftmost edge. At x = 0 the direct path was already dark.
    constexpr float32 RADIUS_WORLD = 0.005F;
    constexpr float32 HALF_DEPTH_WORLD = 0.25F;
    renderer::AnalyticSurface sphere;
    sphere.SourceId = 800;
    sphere.ShapeToWorld = {{{RADIUS_WORLD, 0, 0}, {0, RADIUS_WORLD, 0}, {0, 0, RADIUS_WORLD}},
                           {-OUTER_WORLD / 2, 0, HALF_DEPTH_WORLD}};
    inoutFrame.Surfaces.Add(sphere);
    inoutDetector.Window.Geometry = renderer::VirtualDetectorGeometry::BlockOnly;
    Cells blocked{};
    if (inoutDetector.Measure(inoutView, inoutFrame, blocked) == false || blocked[CENTER].HasBlockedPath == false)
    {
        return Expect(false, "the separate blocker intercepts the first source leg");
    }
    inoutFrame.Surfaces.RemoveAt(inoutFrame.Surfaces.GetSize() - 1);
    inoutDetector.Window.Geometry = renderer::VirtualDetectorGeometry::Reject;
    renderer::RenderGraphSceneDescription scene;
    scene.Inputs.AnalyticSurfaces = {inoutFrame.Surfaces.GetData(), inoutFrame.Surfaces.GetSize()};
    scene.Inputs.Lights = {&inoutDetector.Light, 1};
    scene.Inputs.DetectorOrNull = &inoutDetector.Window;
    Cells withoutFirst{};
    return renderer::MeasureSelectedDetectorEdges(scene, SCENE_BYTES, ALL ^ 1U, withoutFirst) == RasterStatus::Ready &&
           Expect(wave_test::ComputeDistance(blocked[CENTER].Field, withoutFirst[CENTER].Field) <= FIELD_ERROR,
                  "a blocked leg contributes zero");
}

bool Run(Consumer& inoutView, const WorldRecordLayout& layout, bool shouldPlot) noexcept
{
    Presentation bench;
    Detector detector;
    if (bench.Publisher.Initialize(inoutView.Device,
                                   {
                                       .StreamCount = 1,
                                       .BackingsPerStream = BACKINGS,
                                       .MaxBufferBytes = RESIDENT_LIMIT,
                                   }) != RasterStatus::Ready)
    {
        return false;
    }
    screens::ScreenEntity& left = bench.World.Add("left");
    left.Screen.Kind = renderer::WorldScreenKind::HalfPlane;
    left.Screen.IsCoveredSideFlipped = true;
    left.Position.X = -HALF_SLIT_WORLD;
    screens::ScreenEntity& right = bench.World.Add("right");
    right.Screen.Kind = renderer::WorldScreenKind::HalfPlane;
    right.Position.X = HALF_SLIT_WORLD;
    const data::WorldDataDeclaration declaration = screens::MakeBoundaryDeclaration(bench.World, layout);
    data::WorldDataError error;
    if (bench.Session.Activate({&declaration, 1}, bench.World, nullptr, error) != data::WorldDataStatus::Ready)
    {
        return Expect(false, error.Message.View());
    }
    Cells baseline{};
    Cells cells{};
    {
        Frame halves;
        if (bench.Extract(halves, 2) == false || detector.Inspect(inoutView, halves, SINGLE_EDGES) == false ||
            detector.Measure(inoutView, halves, baseline) == false)
        {
            return false;
        }
        bench.World.Entities.Clear();
        screens::SetConstruction(bench.World.Add("screen"), SINGLE, SINGLE_NODES - 1, true);
        Frame cut;
        if (bench.Session.Invalidate() != Progress::Ready || bench.Extract(cut, 2) == false ||
            detector.Inspect(inoutView, cut, SINGLE_EDGES) == false ||
            detector.Measure(inoutView, cut, cells) == false || MatchRows(baseline, cells) == false ||
            CheckControl(cells, detector, false, shouldPlot) == false)
        {
            return Expect(false, "the 50 mm opening");
        }
    }
    {
        screens::SetConstruction(bench.World.Entities[0], TWO_CUTS, TWO_CUT_NODES - 1, true);
        Frame cuts;
        if (bench.Session.Invalidate() != Progress::Ready || bench.Extract(cuts, DOUBLE_EDGES) == false ||
            detector.Inspect(inoutView, cuts, EDGES) == false || detector.Measure(inoutView, cuts, baseline) == false)
        {
            return Expect(false, "two independent cutters");
        }
    }
    screens::SetDoubleSlit(bench.World.Entities[0]);
    Frame array;
    if (bench.Session.Invalidate() != Progress::Ready || bench.Extract(array, DOUBLE_EDGES) == false ||
        detector.Inspect(inoutView, array, EDGES) == false || detector.Measure(inoutView, array, cells) == false ||
        CheckFailedQuery(inoutView, COLUMNS) == false || MatchRows(baseline, cells) == false ||
        CheckControl(cells, detector, true, shouldPlot) == false ||
        CheckSelections(bench, layout, array, inoutView, detector, cells) == false)
    {
        return Expect(false, "the centred two-copy array");
    }
    constexpr math::Vector3 OFF_AXIS_WORLD{0.03F, 0.05F, 0.5F};
    detector.Light.Position = OFF_AXIS_WORLD;
    detector.Window.FootprintSamples = 2;
    Cells shifted{};
    if (detector.Measure(inoutView, array, shifted) == false || CheckControl(shifted, detector, true, false) == false)
    {
        return Expect(false, "off-axis source with finite footprints");
    }
    detector.Light.Position = {0, 0, 0.5F};
    detector.Window.FootprintSamples = 1;
    if (CheckBlocker(array, inoutView, detector) == false)
    {
        return false;
    }
    array = {};
    if (CheckAnimation(bench, inoutView, detector, cells) == false)
    {
        return false;
    }
    bench.World.Entities.Clear();
    screens::AddSeparateScreens(bench.World);
    Frame separate;
    if (bench.Session.Invalidate() != Progress::Ready || bench.Extract(separate, DOUBLE_EDGES) == false ||
        detector.Inspect(inoutView, separate, EDGES) == false ||
        detector.Measure(inoutView, separate, cells) == false || MatchRows(baseline, cells) == false)
    {
        return Expect(false, "two exterior half-planes and the opaque middle strip");
    }
    detector.Light.Position = OFF_AXIS_WORLD;
    detector.Window.FootprintSamples = 2;
    if (detector.Measure(inoutView, separate, cells) == false || MatchRows(shifted, cells) == false)
    {
        return false;
    }

    // Mapping transforms each point twice. Visibility composes the transforms first. At the left edge
    // (-0.12 + 0.01) + 0.01 differs from -0.12 + (0.01 + 0.01) in float32.
    separate = {};
    bench.World.Entities.Clear();
    screens::ScreenEntity& translated = bench.World.Add("screen");
    screens::SetDoubleSlit(translated);
    constexpr float32 OFFSET_WORLD = 0.01F;
    translated.Screen.ScreenToEntity.Translation.X = OFFSET_WORLD;
    translated.Position.X = OFFSET_WORLD;
    detector.Light.Position = {2 * OFFSET_WORLD, 0, 0.5F};
    detector.Window.CenterWorld.X = 2 * OFFSET_WORLD;
    detector.Window.FootprintSamples = 1;
    Frame placed;
    if (bench.Session.Invalidate() != Progress::Ready || bench.Extract(placed, DOUBLE_EDGES) == false ||
        detector.Measure(inoutView, placed, cells) == false ||
        wave_test::ComputeDistance(cells[CENTER].Field, baseline[CENTER].Field) > FIELD_ERROR)
    {
        return Expect(false, "screen and entity translations preserve the mapped detector");
    }

    // The tolerance must never choose between two plausible owners of the same oriented line.
    bench.World.Entities.Clear();
    bench.World.Add("a").Screen.Kind = renderer::WorldScreenKind::HalfPlane;
    screens::ScreenEntity& near = bench.World.Add("b");
    near.Screen.Kind = renderer::WorldScreenKind::HalfPlane;
    near.Position.X = static_cast<float32>(POSITION_ERROR_WORLD / 2);
    Frame ambiguous;
    renderer::SceneShaderInputs inputs;
    inputs.DetectorOrNull = &detector.Window;
    return bench.Session.Invalidate() == Progress::Ready && bench.Extract(ambiguous, 2) == true &&
           detector.Draw(inoutView, ambiguous, inputs) == true && CheckFailedQuery(inoutView, CENTER) == true;
}

int RunDevice(std::string_view path, bool shouldPlot) noexcept
{
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::StartupInfo failure;
    if (rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, device, surface, &failure) !=
        rhi::DeviceStatus::Ready)
    {
        if (failure.Error == rhi::StartupError::AdapterUnavailable)
        {
            LUDUS_LOG_INFO(LOG_INPUTS, "[capability-unavailable:compute-storage] No graphics adapter");
            return SKIPPED;
        }
        return 1;
    }
    rhi::DeviceInfo info;
    if (rhi::GetDeviceInfo(device, info) != rhi::DeviceStatus::Ready)
    {
        return 1;
    }
    LUDUS_LOG_INFO(LOG_INPUTS, "Adapter {}", info.Adapter.Name.GetData());
    const format::ShaderTarget target =
        info.Adapter.Identity.Api == rhi::Backend::Metal ? format::ShaderTarget::Metal : format::ShaderTarget::Spirv;
    const WorldRecordLayout* layoutOrNull = FindLayoutOrNull(graph::WORLD_RECORDS, EDGE_BYTES, target);
    Consumer view{device, surface, {}};
    return layoutOrNull != nullptr && layoutOrNull->Capacity == EDGE_CAPACITY && view.Load(path) == true &&
                   Run(view, *layoutOrNull, shouldPlot) == true
               ? 0
               : 1;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    constexpr int WITH_PROFILE = 3;
    const bool shouldPlot = argumentCount == WITH_PROFILE && std::string_view(arguments[2]) == "--profile";
    if (argumentCount != 2 && shouldPlot == false)
    {
        return 1;
    }
    static_cast<void>(logging::LogSystem::Initialize({ .EnableFile = false, .Directory = {} }));
    const int result = RunDevice(arguments[1], shouldPlot);
    rhi::Shutdown();
    static_cast<void>(logging::LogSystem::Shutdown());
    return result;
}
