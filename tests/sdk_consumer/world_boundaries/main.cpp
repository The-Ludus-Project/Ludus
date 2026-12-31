// Send the boundaries of evaluated World screens to an installed graph and compare them with the visibility of the same
// frame (issue 4217). Two views share each publication and draw while a screen, its topology and the sensor change.
#include "../slit_world.hpp"
#include "aperture.hpp"
#include "renderer_composite.h"
#include "world_boundaries.h"
#include "world_contours.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/external_input.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/runtime/world_data_publication/publisher.hpp>

#include <bit>
#include <new>
#include <string_view>

namespace
{
using namespace ludus::testing::screens;
namespace rhi = ludus::graphics::rhi;
namespace format = ludus::content::render_graph_format;
namespace composite = ludus::shaders::renderer_composite;
namespace packages = ludus::render_graph_packages;
using Status = rhi::RasterStatus;
using Progress = ludus::runtime::variables::Progress;
using data::WorldChangeKind;
using renderer::WorldBoundaryLookup;

constexpr logging::LogCategory LOG_BOUNDARIES{"WorldBoundaries"};
constexpr uint64 TIMEOUT = 120 * time::NANOSECONDS_PER_SECOND;
constexpr int SKIPPED = 77;
// Values main.lurender.json authors.
constexpr uint32 EXTENT = 8;
constexpr usize CAPACITY = 8;
constexpr usize CELL_COUNT = 64;

constexpr usize SLIT_EDGES = 4;
constexpr usize EDGE_BYTES = 48;
constexpr usize ROW_BYTES = 16;
constexpr float32 LIGHT_Z_WORLD = 2;
constexpr float32 DETECTOR_Z_WORLD = -2;
constexpr float32 DETECTOR_WIDTH_WORLD = 0.9F;
constexpr float32 DETECTOR_HEIGHT_WORLD = 0.05F;
constexpr float32 WAVELENGTH_WORLD = 0.005F;
constexpr uint64 LIGHT_SOURCE_ID = 700;
constexpr uint64 DETECTOR_SOURCE_ID = 900;
constexpr float32 TOLERANCE_WORLD = 2e-6F;
/// SceneQuery::Miss and Surface of scene_shader.luslh.
constexpr uint32 QUERY_MISS = 0;
constexpr uint32 QUERY_SURFACE = 1;

/// BoundaryProbeRecord of boundary_probe.luslh.
struct ProbeRecord final
{
    ProbeWord Counts;
    ProbeWord OriginAndCovered;
    ProbeWord DirectionAndOpen;
    ProbeWord CoveredDirection;
    math::Vector4 OriginAndMinimumWorld;
    math::Vector4 DirectionAndMaximumWorld;
};
using ProbeRecords = StaticArray<ProbeRecord, CELL_COUNT>;

bool Expect(bool isMet, std::string_view what) noexcept
{
    if (isMet == false)
    {
        LUDUS_LOG_ERROR(LOG_BOUNDARIES, "Failed: {}", what);
    }
    return isMet;
}

template <typename Poll>
bool WaitUntilReady(std::string_view operation, Status status, Poll poll) noexcept
{
    const uint64 start = time::NowTicks();
    while ((status == Status::Pending || status == Status::NotReady) && time::NowTicks() - start < TIMEOUT)
    {
        threading::YieldThread();
        status = poll();
    }
    if (status != Status::Ready)
    {
        LUDUS_LOG_ERROR(LOG_BOUNDARIES, "{} returned status {}", operation, static_cast<uint32>(status));
    }
    return status == Status::Ready;
}

math::Vector3d ToDouble(math::Vector4 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

/// Records and visibility of one World state. A view draws them together or keeps its previous pair.
struct WorldPair final
{
    renderer::RenderGraphExternalInput Input;
    data::WorldDataCapture Records;
    Array<renderer::AnalyticSurface> Surfaces;
};

bool CopyPair(const WorldPair& source, WorldPair& outPair) noexcept
{
    outPair.Input = source.Input;
    outPair.Surfaces.Clear();
    outPair.Surfaces.AddRange({source.Surfaces.GetData(), source.Surfaces.GetSize()});
    return outPair.Records.TryCopy(source.Records.GetRecords());
}

/// One view of the World through its own activation of the graph.
struct View final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    /// Sensor center, which moves independently of the World.
    float32 SensorX = 0;
    renderer::RenderGraphActivation Activation{};
    uint64 Revision = 0;

    [[nodiscard]] bool Load(std::string_view path) noexcept
    {
        const usize separator = path.find_last_of('/');
        filesystem::Directory directory;
        filesystem::File file;
        Array<uint8> bytes;
        renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
        core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
        if (package.Get() == nullptr || separator == std::string_view::npos ||
            directory.Open(path.substr(0, separator)).Succeeded() == false ||
            directory.OpenRead(path.substr(separator + 1), file).Succeeded() == false ||
            file.Size() > format::MAX_PACKAGE_BYTES || bytes.TryResize(static_cast<usize>(file.Size())) == false)
        {
            return Expect(false, path);
        }
        const filesystem::ReadResult read = file.ReadAt(0, MakeSpan(bytes));
        if (Expect(read.Outcome.Succeeded() == true && read.BytesRead == bytes.GetSize() &&
                       package->Decode(bytes) == renderer::RenderGraphPackageStatus::Ready,
                   "decoding the package") == false ||
            Expect(Activation.Initialize(Device,
                                         package->GetInterfaceIdentity(),
                                         composite::Vertex(),
                                         composite::Fragment()) == Status::Ready &&
                       Activation.Resize(EXTENT, EXTENT) == Status::Ready,
                   "initializing a view") == false)
        {
            return false;
        }
        const Status staged = Activation.Stage(Move(package));
        const uint64 start = time::NowTicks();
        while (Activation.GetReport().Candidate == renderer::RenderGraphCandidateState::Preparing &&
               Activation.GetReport().IsCandidateSetupReady == false && time::NowTicks() - start < TIMEOUT)
        {
            static_cast<void>(Activation.Poll());
            threading::YieldThread();
        }
        return Expect((staged == Status::Pending || staged == Status::Ready) &&
                          Activation.GetReport().Candidate != renderer::RenderGraphCandidateState::Failed,
                      "preparing the graph");
    }

    /// Bind a pair and the current sensor in one update, draw a sample and compare what the shader observed.
    [[nodiscard]] bool Check(const WorldPair& pair, ProbeRecords& outProbe) noexcept
    {
        const data::WorldDataRecords records = pair.Records.GetRecords();
        if (Expect(Activation.SetExternalInput(packages::world_boundaries::WORLD_RECORDS[0].Resource,
                                               pair.Input,
                                               records.Version) == Status::Ready,
                   "binding the boundary records") == false ||
            draw(pair.Surfaces) == false || read(packages::world_boundaries::RESOURCES.GetSize(), outProbe) == false)
        {
            return false;
        }
        renderer::RenderGraphExternalInputState bound;
        return Expect(Activation.GetActiveOrNull()->GetExternalInputState(0, bound) == true &&
                          bound.Revision == records.Version && bound.Activation == records.Activation,
                      "the view reads the records of its scene") == true &&
               checkRows(records, outProbe) == true && checkRays(pair, outProbe) == true;
    }

    [[nodiscard]] bool ProbeContours(const Snapshot& snapshot, const Layouts& layouts, ContourProbes& outProbe) noexcept
    {
        for (usize stream = 0; stream < PROJECTIONS; ++stream)
        {
            renderer::RenderGraphExternalInput input;
            if (input.Import(snapshot, stream) != Status::Ready ||
                Activation.SetExternalInput(layouts[stream].Resource, input, snapshot->GetStream(stream).Version) !=
                    Status::Ready)
            {
                return Expect(false, "binding both contour projections");
            }
        }
        return draw(GetScene(snapshot).Surfaces, true) == true &&
               read(packages::world_contours::RESOURCES.GetSize(), outProbe) == true;
    }

private:
    [[nodiscard]] bool draw(BorrowedView<const renderer::AnalyticSurface> surfaces, bool isContour = false) noexcept
    {
        renderer::DirectLight light;
        light.SourceId = LIGHT_SOURCE_ID;
        light.Kind = renderer::LightKind::Point;
        light.Position = {0, 0, isContour == true ? SOURCE_Z_WORLD : LIGHT_Z_WORLD};
        renderer::VirtualDetector detector;
        detector.SourceId = DETECTOR_SOURCE_ID;
        detector.CenterWorld = {SensorX, 0, isContour == true ? SENSOR_Z_WORLD : DETECTOR_Z_WORLD};
        constexpr float32 APERTURE_DETECTOR_SIZE_WORLD = 0.8F;
        detector.WidthWorld = isContour == true ? APERTURE_DETECTOR_SIZE_WORLD : DETECTOR_WIDTH_WORLD;
        detector.HeightWorld = isContour == true ? APERTURE_DETECTOR_SIZE_WORLD : DETECTOR_HEIGHT_WORLD;
        detector.WavelengthWorld = WAVELENGTH_WORLD;
        detector.Columns = CELL_COUNT;
        detector.Rows = 1;
        renderer::SceneShaderInputs scene;
        scene.Lights = {&light, 1};
        scene.AnalyticSurfaces = surfaces;
        scene.DetectorOrNull = &detector;
        if (isContour == true &&
            renderer::ResolveVirtualDetectorSource(scene).Status != renderer::VirtualDetectorStatus::UnmodelledGeometry)
        {
            return Expect(false, "refusing an unbounded-line field estimate for a finite screen");
        }
        renderer::ViewDescription camera;
        camera.OrthographicCamera = true;
        renderer::RenderGraphReport report;
        const BorrowedView<const renderer::RenderGraphItem> noItems{};
        const Status updated = Activation.Update({},
                                                 noItems,
                                                 {&camera, 1},
                                                 ++Revision,
                                                 renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                 report,
                                                 &scene);
        rhi::SubmissionToken completion;
        return WaitUntilReady("publishing the scene", updated, [&] { return Activation.Poll(); }) == true &&
               Expect(Activation.GetActiveOrNull() != nullptr &&
                          Activation.GetActiveOrNull()->Render(Surface, EXTENT, EXTENT, completion) == Status::Ready,
                      "rendering") == true &&
               WaitUntilReady("waiting for a submission", Status::Pending, [&] {
                   return rhi::GetStatus(Device, completion);
               });
    }

    template <typename Records>
    [[nodiscard]] bool read(usize resourceCount, Records& outProbe) noexcept
    {
        for (uint32 resource = 0; resource < resourceCount; ++resource)
        {
            rhi::BufferHandle buffer;
            usize byteCount = 0;
            if (Activation.GetActiveOrNull()->GetPersistentBuffer(resource, buffer, byteCount) != Status::Ready ||
                byteCount != sizeof(outProbe))
            {
                continue;
            }
            rhi::ReadbackTicket ticket;
            const Status requested = rhi::RequestBufferReadback(Device, buffer, 0, sizeof(outProbe), ticket);
            if (WaitUntilReady("readback", requested, [&] { return rhi::GetStatus(Device, ticket); }) == false)
            {
                return false;
            }
            const Status copied =
                rhi::CopyReadback(Device, ticket, reinterpret_cast<uint8*>(outProbe.GetData()), sizeof(outProbe));
            return Expect(rhi::Release(Device, ticket) == Status::Ready && copied == Status::Ready, "readback");
        }
        return Expect(false, "the graph has a probe buffer");
    }

    /// Every load equals the packed bytes, and rows past the active count read zero. Each row separates an opaque side
    /// from an open one in the scene of the same frame.
    [[nodiscard]] static bool checkRows(const data::WorldDataRecords& records, const ProbeRecords& probe) noexcept
    {
        const usize count = records.GetActiveCount();
        const ProbeWord& counts = probe[0].Counts;
        bool isEqual = counts.Vector[0] == count && counts.Vector[1] == CAPACITY && counts.Vector[2] == EDGE_BYTES &&
                       records.Stride == EDGE_BYTES;
        for (usize row = 0; row < CAPACITY; ++row)
        {
            const StaticArray<const ProbeWord*, BOUNDARY_COLUMN_COUNT> words{{
                &probe[row].OriginAndCovered,
                &probe[row].DirectionAndOpen,
                &probe[row].CoveredDirection,
            }};
            for (usize field = 0; field < words.GetSize(); ++field)
            {
                for (usize lane = 0; lane < VECTOR_WIDTH; ++lane)
                {
                    uint32 expected = 0;
                    const usize offset = row * EDGE_BYTES + field * ROW_BYTES + lane * sizeof(uint32);
                    if (row < count &&
                        core::TryReadLittleEndian({records.Bytes.GetDataOrNull() + offset, sizeof(uint32)}, expected) ==
                            false)
                    {
                        return Expect(false, "reading the packed records");
                    }
                    isEqual = isEqual == true && words[field]->Vector[lane] == expected;
                }
            }
            isEqual = isEqual == true &&
                      probe[row].OriginAndCovered.Last == (row < count ? QUERY_SURFACE : QUERY_MISS) &&
                      probe[row].DirectionAndOpen.Last == QUERY_MISS;
            if (isEqual == false)
            {
                LUDUS_LOG_ERROR(LOG_BOUNDARIES,
                                "Row {} of {}: {} active on the GPU, covered side {}, open side {}",
                                row,
                                count,
                                counts.Vector[0],
                                probe[row].OriginAndCovered.Last,
                                probe[row].DirectionAndOpen.Last);
                return false;
            }
        }
        return true;
    }

    /// The rays start at the moved sensor and stop at the surfaces of the pair, as the CPU reference traces them.
    [[nodiscard]] bool checkRays(const WorldPair& pair, const ProbeRecords& probe) const noexcept
    {
        constexpr float32 CELL_WIDTH_WORLD = DETECTOR_WIDTH_WORLD / static_cast<float32>(CELL_COUNT);
        for (usize cell = 0; cell < CELL_COUNT; ++cell)
        {
            const ProbeRecord& record = probe[cell];
            const float32 centerWorld =
                SensorX + (static_cast<float32>(cell) + 0.5F) * CELL_WIDTH_WORLD - DETECTOR_WIDTH_WORLD / 2;
            renderer::AnalyticSurfaceHit hit;
            const bool isBlocked =
                renderer::TryTraceAnalyticSurfaces({pair.Surfaces.GetData(), pair.Surfaces.GetSize()},
                                                   ToDouble(record.OriginAndMinimumWorld),
                                                   ToDouble(record.DirectionAndMaximumWorld),
                                                   static_cast<float64>(record.OriginAndMinimumWorld.W),
                                                   static_cast<float64>(record.DirectionAndMaximumWorld.W),
                                                   hit);
            if (math::Abs(record.OriginAndMinimumWorld.X - centerWorld) > TOLERANCE_WORLD ||
                record.Counts.Last != (isBlocked == true ? QUERY_SURFACE : QUERY_MISS))
            {
                LUDUS_LOG_ERROR(LOG_BOUNDARIES,
                                "Cell {} at x {}, expected {}: visibility {}, blocked on the CPU {}",
                                cell,
                                record.OriginAndMinimumWorld.X,
                                centerWorld,
                                record.Counts.Last,
                                isBlocked);
                return false;
            }
        }
        return true;
    }
};

/// Cells that a frame's screens block. The sensor must stand still between compared frames.
bool HasSameVisibility(const ProbeRecords& first, const ProbeRecords& second) noexcept
{
    for (usize cell = 0; cell < CELL_COUNT; ++cell)
    {
        if (first[cell].Counts.Last != second[cell].Counts.Last)
        {
            return false;
        }
    }
    return true;
}

/// A World, its session and the views that present it.
class Bench final
{
public:
    Bench(rhi::DeviceHandle device, rhi::SurfaceHandle surface, const staging::WorldRecordLayout& layout) noexcept
        : mLayout(layout)
    {
        for (View& view : Views)
        {
            view.Device = device;
            view.Surface = surface;
        }
    }

    [[nodiscard]] bool Initialize(std::string_view package) noexcept
    {
        const data::WorldDataPublisherDescription description
        {
            .StreamCount = 1,
            .MaxBufferBytes = (data::WORLD_DATA_RECORDS_OFFSET + CAPACITY * EDGE_BYTES) * BACKINGS,
            .IsSceneInputRequired = {},
        };
        return Expect(mPublisher.Initialize(Views[0].Device, description) == Status::Ready, "publisher") == true &&
               Views[0].Load(package) == true && Views[1].Load(package) == true;
    }

    /// Start a session over World with extra element predicates.
    [[nodiscard]] bool Activate(BorrowedView<const data::WorldElementPredicate> predicates) noexcept
    {
        mDeclaration = MakeBoundaryDeclaration(World, mLayout);
        mDeclaration.Elements.Filter.Predicates = predicates;
        data::WorldDataError error;
        return Expect(mSession.Activate({&mDeclaration, 1}, World, nullptr, error) == data::WorldDataStatus::Ready,
                      "activating the boundary declaration");
    }

    [[nodiscard]] bool Commit(std::string_view entity, WorldChangeKind kind) noexcept
    {
        const data::WorldChange change
        {
            .Entity = entity,
            .Kind = kind,
            .Component = kind == WorldChangeKind::Component ? SCREEN_COMPONENT : std::string_view{},
        };
        return Expect(mSession.Commit({&change, 1}) == Progress::Ready, "committing a World change");
    }

    /// Extract, upload and draw the World in both views.
    [[nodiscard]] bool Present(usize expectedCount) noexcept
    {
        if (mSession.Present(++mFrame) != Progress::Ready)
        {
            const data::WorldDataError error = mSession.GetError(0);
            LUDUS_LOG_ERROR(LOG_BOUNDARIES, "Extraction failed: {}", error.Message.View());
            return false;
        }
        const data::WorldDataRecords records = mSession.GetRecords(0);
        WorldPair next;
        const data::WorldDataSubmission submission{ .Revision = mSession.GetRevision(), .Records = {&records, 1} };
        if (Expect(records.GetActiveCount() == expectedCount, "active boundary count") == false ||
            isFullReconstruction(records) == false || next.Records.TryCopy(records) == false ||
            Expect(World.TryMakeSurfaces(next.Surfaces), "making the visibility of the evaluated screens") == false)
        {
            return false;
        }
        Progress progress = mPublisher.Submit(submission);
        // The upload is still in flight. The sensors move at once and draw the previous pair.
        moveSensors();
        if (mHasShown == true && DrawShown() == false)
        {
            return Expect(false, "drawing the previous pair during the upload");
        }
        const uint64 start = time::NowTicks();
        while (progress == Progress::Pending && time::NowTicks() - start < TIMEOUT)
        {
            progress = mPublisher.Advance();
            threading::YieldThread();
        }
        if (Expect(progress == Progress::Ready, "publishing the records") == false ||
            Expect(next.Input.Import(mPublisher.GetSnapshot(), 0) == Status::Ready, "importing the snapshot") == false)
        {
            return false;
        }
        // The World, its records and the sensor change in the same update.
        moveSensors();
        mHasShown = CopyPair(next, Shown);
        return mHasShown == true && DrawShown() == true;
    }

    /// Present a World state that has no valid records. The views keep their pair.
    [[nodiscard]] bool PresentFailure() noexcept
    {
        const uint64 version = mSession.GetRecords(0).Version;
        moveSensors();
        return Expect(mSession.Present(++mFrame) == Progress::Blocked && mSession.GetRecords(0).Version == version &&
                          mSession.GetError(0).Message.Length != 0,
                      "the failed extraction names its cause and keeps the last version") == true &&
               DrawShown() == true;
    }

    [[nodiscard]] bool DrawShown() noexcept
    {
        return Views[0].Check(Shown, Probes[0]) == true && Views[1].Check(Shown, Probes[1]) == true;
    }

    [[nodiscard]] bool ResolveOwners(Array<renderer::WorldBoundaryOwner>& outOwners) noexcept
    {
        return Expect(World.Boundaries.ResolveRows(mSession.GetRecords(0), outOwners) == data::WorldDataStatus::Ready,
                      "resolving the owner of every row");
    }

    SlitWorld World;
    StaticArray<View, 2> Views;
    StaticArray<ProbeRecords, 2> Probes;
    WorldPair Shown;
    /// Keep both sensors in place, so that frames can be compared with each other.
    bool AreSensorsFixed = false;

private:
    static constexpr usize BACKINGS = 4;

    void moveSensors() noexcept
    {
        constexpr float32 STEP_WORLD = 0.013F;
        constexpr uint32 STEP_COUNT = 5;
        mSensorStep = AreSensorsFixed == true ? 0 : (mSensorStep + 1) % STEP_COUNT;
        Views[0].SensorX = STEP_WORLD * static_cast<float32>(mSensorStep);
        Views[1].SensorX = -2 * Views[0].SensorX;
    }

    /// A new session with a new provider extracts the same bytes.
    [[nodiscard]] bool isFullReconstruction(const data::WorldDataRecords& records) noexcept
    {
        renderer::WorldBoundaryProvider provider(World, SCREEN_COMPONENTS);
        data::WorldDataDeclaration declaration = mDeclaration;
        declaration.Elements.ProviderOrNull = &provider;
        data::WorldDataSession session;
        data::WorldDataError error;
        if (session.Activate({&declaration, 1}, World, nullptr, error) != data::WorldDataStatus::Ready ||
            session.Present(1) != Progress::Ready)
        {
            return Expect(false, "extracting the World in full");
        }
        const data::WorldDataRecords full = session.GetRecords(0);
        bool isEqual = full.Bytes.GetSize() == records.Bytes.GetSize();
        for (usize i = 0; isEqual == true && i < full.Bytes.GetSize(); ++i)
        {
            isEqual = full.Bytes[i] == records.Bytes[i];
        }
        return Expect(isEqual, "the incremental version equals a full reconstruction");
    }

    const staging::WorldRecordLayout& mLayout;
    data::WorldDataDeclaration mDeclaration;
    data::WorldDataSession mSession;
    data::WorldDataPublisher mPublisher;
    uint64 mFrame = 0;
    uint32 mSensorStep = 0;
    bool mHasShown = false;
};

/// One screen with four edges and three screens with 1 + 2 + 1 give the same lines and block the same rays.
bool CompareConstructions(Bench& inoutCut, Bench& inoutSeparate) noexcept
{
    SetDoubleSlit(inoutCut.World.Add("screen"));
    AddSeparateScreens(inoutSeparate.World);
    inoutCut.AreSensorsFixed = true;
    inoutSeparate.AreSensorsFixed = true;
    if (inoutCut.Activate(INFINITE_LINES) == false || inoutCut.Present(SLIT_EDGES) == false ||
        inoutSeparate.Activate(INFINITE_LINES) == false || inoutSeparate.Present(SLIT_EDGES) == false)
    {
        return false;
    }
    bool isEqual = HasSameVisibility(inoutCut.Probes[0], inoutSeparate.Probes[0]);
    for (usize row = 0; row < SLIT_EDGES; ++row)
    {
        const float32 cut = std::bit_cast<float32>(inoutCut.Probes[0][row].OriginAndCovered.Vector[0]);
        const float32 separate = std::bit_cast<float32>(inoutSeparate.Probes[0][row].OriginAndCovered.Vector[0]);
        isEqual = isEqual == true && math::Abs(cut - separate) <= TOLERANCE_WORLD;
    }
    inoutCut.AreSensorsFixed = false;
    return Expect(isEqual, "1 + 2 + 1 boundaries replace the four of one screen");
}

/// Move the screen, then change its spacing. Neither changes which boundaries exist.
bool RunMotion(Bench& inoutBench) noexcept
{
    constexpr uint32 FRAMES = 6;
    constexpr float32 STEP_WORLD = 0.02F;
    constexpr float32 STEP_ANGLE = 0.05F;
    const uint64 evaluations = inoutBench.World.Boundaries.GetEvaluationCount();
    for (uint32 frame = 1; frame <= FRAMES; ++frame)
    {
        ScreenEntity& screen = *inoutBench.World.FindOrNull("screen");
        screen.Position.X = STEP_WORLD * static_cast<float32>(frame);
        screen.Angle = STEP_ANGLE * static_cast<float32>(frame);
        if (inoutBench.Commit("screen", WorldChangeKind::Placement) == false || inoutBench.Present(SLIT_EDGES) == false)
        {
            return false;
        }
    }
    if (Expect(inoutBench.World.Boundaries.GetEvaluationCount() == evaluations, "motion reuses the local intervals") ==
        false)
    {
        return false;
    }
    constexpr usize ARRAY_NODE = 2;
    constexpr float64 WIDE_PITCH = 0.3;
    inoutBench.World.FindOrNull("screen")->Screen.Nodes[ARRAY_NODE].Pitch = WIDE_PITCH;
    return inoutBench.Commit("screen", WorldChangeKind::Component) == true && inoutBench.Present(SLIT_EDGES) == true;
}

/// Remove a slit whose edge is selected, then every opaque part, then restore both.
bool RunSelection(Bench& inoutBench) noexcept
{
    constexpr usize ARRAY_NODE = 2;
    Array<renderer::WorldBoundaryOwner> owners;
    if (inoutBench.ResolveOwners(owners) == false)
    {
        return false;
    }
    const renderer::WorldBoundaryOwner selected = owners[SLIT_EDGES - 1];
    const data::WorldElementId id{ .Entity = selected.Entity.View(), .Key = selected.Key };
    renderer::WorldBoundaryProvider& boundaries = inoutBench.World.Boundaries;
    ScreenEntity& screen = *inoutBench.World.FindOrNull("screen");
    screen.Screen.Nodes[ARRAY_NODE].Count = 1;
    renderer::WorldBoundaryOwner owner;
    if (inoutBench.Commit("screen", WorldChangeKind::Component) == false ||
        inoutBench.Present(SLIT_EDGES / 2) == false ||
        Expect(boundaries.CheckOwner(selected) == WorldBoundaryLookup::Stale &&
                   boundaries.FindBoundary(id, owner) == WorldBoundaryLookup::Lost,
               "the removed edge is reported instead of another row") == false)
    {
        return false;
    }
    screen.Screen.Kind = renderer::WorldScreenKind::Absent;
    if (inoutBench.Commit("screen", WorldChangeKind::Component) == false || inoutBench.Present(0) == false)
    {
        return false;
    }
    screen.Screen.Kind = renderer::WorldScreenKind::Plane;
    if (inoutBench.Commit("screen", WorldChangeKind::Component) == false || inoutBench.Present(0) == false)
    {
        return false;
    }
    screen.Screen.Kind = renderer::WorldScreenKind::Construction;
    screen.Screen.Nodes[ARRAY_NODE].Count = 2;
    return inoutBench.Commit("screen", WorldChangeKind::Component) == true && inoutBench.Present(SLIT_EDGES) == true &&
           Expect(boundaries.FindBoundary(id, owner) == WorldBoundaryLookup::Found, "the restored edge is found again");
}

/// Fill the capacity with a second screen. A third one and an unsupported shape leave the shown pair in place.
bool RunBounds(Bench& inoutBench) noexcept
{
    constexpr float32 SECOND_Z_WORLD = 0.5F;
    constexpr float32 THIRD_Z_WORLD = 0.8F;
    ScreenEntity& second = inoutBench.World.Add("screen-b");
    second.Position.Z = SECOND_Z_WORLD;
    SetDoubleSlit(second);
    if (inoutBench.Commit("screen-b", WorldChangeKind::Structure) == false || inoutBench.Present(CAPACITY) == false)
    {
        return false;
    }
    ScreenEntity& third = inoutBench.World.Add("screen-c");
    third.Position.Z = THIRD_Z_WORLD;
    SetDoubleSlit(third);
    if (inoutBench.Commit("screen-c", WorldChangeKind::Structure) == false || inoutBench.PresentFailure() == false)
    {
        return false;
    }
    // A finite or curved shape has no infinite line. It is refused instead of being approximated.
    inoutBench.World.FindOrNull("screen-c")->Screen.Kind = renderer::WorldScreenKind::Unsupported;
    if (inoutBench.Commit("screen-c", WorldChangeKind::Component) == false || inoutBench.PresentFailure() == false)
    {
        return false;
    }
    inoutBench.World.Entities.RemoveAt(inoutBench.World.Entities.GetSize() - 1);
    return inoutBench.Commit("screen-c", WorldChangeKind::Structure) == true && inoutBench.Present(CAPACITY) == true;
}

/// Keep one row per screen. The same rays stay blocked.
bool RunFilter(Bench& inoutBench) noexcept
{
    constexpr StaticArray<data::WorldElementPredicate, 1> FIRST_BOUNDARY{{
        { .Field = renderer::BOUNDARY_INDEX_FIELD, .Value = 0 },
    }};
    constexpr usize SCREEN_COUNT = CAPACITY / SLIT_EDGES;
    inoutBench.AreSensorsFixed = true;
    if (inoutBench.Activate(INFINITE_LINES) == false || inoutBench.Present(CAPACITY) == false)
    {
        return false;
    }
    const ProbeRecords all = inoutBench.Probes[0];
    if (inoutBench.Activate(FIRST_BOUNDARY) == false || inoutBench.Present(SCREEN_COUNT) == false)
    {
        return false;
    }
    const bool isEqual = HasSameVisibility(all, inoutBench.Probes[0]);
    inoutBench.AreSensorsFixed = false;
    return Expect(isEqual, "filtering the boundaries leaves visibility unchanged");
}

/// One view replays a frozen pair while the other one keeps the current World.
bool RunCapture(Bench& inoutBench, const WorldPair& capture) noexcept
{
    ProbeRecords probe{};
    return Expect(capture.Records.GetRecords().Version != inoutBench.Shown.Records.GetRecords().Version ||
                      capture.Records.GetRecords().Activation != inoutBench.Shown.Records.GetRecords().Activation,
                  "the capture is older than the shown World") == true &&
           inoutBench.Views[0].Check(capture, probe) == true &&
           inoutBench.Views[1].Check(inoutBench.Shown, probe) == true &&
           inoutBench.Views[0].Check(inoutBench.Shown, probe) == true;
}

bool RunWorlds(rhi::DeviceHandle device,
               rhi::SurfaceHandle surface,
               const staging::WorldRecordLayout& layout,
               std::string_view package) noexcept
{
    WorldPair capture;
    Bench cut(device, surface, layout);
    {
        Bench separate(device, surface, layout);
        if (cut.Initialize(package) == false || separate.Initialize(package) == false ||
            CompareConstructions(cut, separate) == false)
        {
            return false;
        }
    }
    LUDUS_LOG_INFO(LOG_BOUNDARIES, "Four boundaries of one screen equal 1 + 2 + 1 of three");
    return RunMotion(cut) == true && CopyPair(cut.Shown, capture) == true && RunSelection(cut) == true &&
           RunBounds(cut) == true && RunFilter(cut) == true && RunCapture(cut, capture) == true;
}

bool CheckContourLoads(const Snapshot& snapshot, const Streams& records, const ContourProbes& probes) noexcept
{
    const renderer::WorldContourScene& scene = GetScene(snapshot);
    if (scene.Revision != snapshot->GetRevision())
    {
        return Expect(false, "the visibility revision matches the frozen projections");
    }
    for (const ContourProbe& probe : probes)
    {
        const ProbeWord& counts = probe.Counts;
        if (counts.Vector[0] != records[0].GetActiveCount() || counts.Vector[1] != records[0].Capacity ||
            counts.Vector[2] != records[1].GetActiveCount() || counts.Last != records[1].Capacity)
        {
            return Expect(false, "independent contour counts and bounds in every diagnostic column");
        }
    }
    for (usize stream = 0; stream < PROJECTIONS; ++stream)
    {
        const data::WorldDataRecords& source = records[stream];
        const Array<renderer::WorldBoundaryOwner>& owners = stream == 0 ? scene.Segments : scene.Corners;
        if (source.Members.GetSize() != 1 || owners.GetSize() != source.GetActiveCount() ||
            source.GetActiveCount() >= probes.GetSize())
        {
            return false;
        }
        for (usize row = owners.GetSize(); row < probes.GetSize(); ++row)
        {
            const usize fields = stream == 0 ? BOUNDARY_COLUMN_COUNT : CORNER_VECTORS;
            for (usize field = 0; field < fields; ++field)
            {
                const ProbeWord& word = stream == 0 ? probes[row].Segments[field] : probes[row].Corners[field];
                if (word.Last != 0 || word.Vector[0] != 0 || word.Vector[1] != 0 || word.Vector[2] != 0)
                {
                    return Expect(false, "zero diagnostic columns outside each active range");
                }
            }
        }
        for (usize row = 0; row < owners.GetSize(); ++row)
        {
            const renderer::WorldBoundaryOwner& owner = owners[row];
            usize found = 0;
            if (snapshot->FindElement(stream, {owner.Entity.View(), owner.Key}, found) == false || found != row ||
                (owner.Key == source.Elements[row].Key) == false || owner.SourceId != scene.Surfaces[0].SourceId)
            {
                return Expect(false, "resolving a contour row in the frozen snapshot");
            }
            const ContourProbe& probe = probes[row];
            if (stream == 0 && (probe.Segments[0].Last != QUERY_SURFACE || probe.Segments[1].Last != QUERY_MISS))
            {
                return Expect(false, "visibility on both sides of a finite edge");
            }
            const usize fields = stream == 0 ? BOUNDARY_COLUMN_COUNT : CORNER_VECTORS;
            for (usize field = 0; field < fields; ++field)
            {
                const ProbeWord& word = stream == 0 ? probe.Segments[field] : probe.Corners[field];
                if ((stream != 0 || field >= 2) && word.Last != 0)
                {
                    return Expect(false, "zero reserved diagnostic lanes");
                }
                for (usize lane = 0; lane < VECTOR_WIDTH; ++lane)
                {
                    const usize offset = row * source.Stride + field * ROW_BYTES + lane * sizeof(uint32);
                    uint32 expected = 0;
                    if (offset + sizeof(uint32) > source.Bytes.GetSize() ||
                        core::TryReadLittleEndian({source.Bytes.GetDataOrNull() + offset, sizeof(uint32)}, expected) ==
                            false ||
                        word.Vector[lane] != expected)
                    {
                        return Expect(false, "raw finite edge and corner words");
                    }
                }
            }
        }
    }
    return true;
}

void LogApertureRows(const ContourProbes& probes) noexcept
{
    const ProbeWord& counts = probes[0].Counts;
    LUDUS_LOG_INFO(LOG_BOUNDARIES,
                   "Raw aperture edges {}/{}, corners {}/{}",
                   counts.Vector[0],
                   counts.Vector[1],
                   counts.Vector[2],
                   counts.Last);
    for (usize row = 0; row <= SIDES; ++row)
    {
        const auto logVector = [row](std::string_view field, const ProbeWord& word) noexcept {
            const math::Vector3 value = ReadVector(word);
            LUDUS_LOG_INFO(LOG_BOUNDARIES, "{} {} ({}, {}, {})", field, row, value.X, value.Y, value.Z);
        };
        const ContourProbe& probe = probes[row];
        logVector("Begin", probe.Segments[0]);
        logVector("End", probe.Segments[1]);
        logVector("Covered", probe.Segments[2]);
        logVector("Position", probe.Corners[0]);
        logVector("First", probe.Corners[1]);
        logVector("Second", probe.Corners[2]);
        logVector("Normal", probe.Corners[3]);
    }
    constexpr usize QUADRANT_SAMPLES = 8;
    for (usize index = 0; index < QUADRANT_SAMPLES; ++index)
    {
        const ProbeWord& detector = probes[index].Detector;
        const math::Vector3 pointWorld = ReadVector(detector);
        LUDUS_LOG_INFO(LOG_BOUNDARIES,
                       "Detector ({}, {}, {}) hit {}",
                       pointWorld.X,
                       pointWorld.Y,
                       pointWorld.Z,
                       detector.Last);
    }
}

bool RunContours(rhi::DeviceHandle device,
                 rhi::SurfaceHandle surface,
                 format::ShaderTarget target,
                 std::string_view package) noexcept
{
    Layouts layouts{};
    for (const staging::WorldRecordLayout& layout : packages::world_contours::WORLD_RECORDS)
    {
        if (layout.Key.Target == target)
        {
            const std::string_view name(layout.Resource.GetDataOrNull(), layout.Resource.GetSize() - 1);
            if (name == "Main/edges")
            {
                layouts[0] = layout;
            }
            else if (name == "Main/corners")
            {
                layouts[1] = layout;
            }
        }
    }
    ContourWorld fixture(layouts);
    StaticArray<View, 2> views{};
    for (View& view : views)
    {
        view.Device = device;
        view.Surface = surface;
        if (view.Load(package) == false)
        {
            return false;
        }
    }
    if (fixture.Publisher.Initialize(device, PAIR_DESCRIPTION) != Status::Ready ||
        fixture.Activate() != data::WorldDataStatus::Ready)
    {
        return Expect(false, "activating the finite declarations");
    }
    bool shouldLogRows = true;
    const auto replay = [&](const Snapshot& snapshot, const Streams& records, const Aperture* apertureOrNull) noexcept {
        for (View& view : views)
        {
            ContourProbes probes{};
            if (view.ProbeContours(snapshot, layouts, probes) == false ||
                CheckContourLoads(snapshot, records, probes) == false)
            {
                return false;
            }
            if (shouldLogRows == true)
            {
                LogApertureRows(probes);
                shouldLogRows = false;
            }
            if (apertureOrNull == nullptr)
            {
                continue;
            }
            if (CheckApertureRows(*apertureOrNull, probes) == false)
            {
                return Expect(false, "matching independently oriented sides and distinct incident corners");
            }
            for (usize index = 0; index < probes.GetSize(); ++index)
            {
                const ProbeWord& point = probes[index].Detector;
                if (CheckDetectorProbe(*apertureOrNull, point, index, view.SensorX, GetScene(snapshot).Surfaces) ==
                    false)
                {
                    LUDUS_LOG_ERROR(LOG_BOUNDARIES,
                                    "Detector control {} at {}, {} returned {}",
                                    index,
                                    ReadVector(point).X,
                                    ReadVector(point).Y,
                                    point.Last);
                    return false;
                }
            }
        }
        return true;
    };
    const auto present = [&](usize edgeCount, usize cornerCount, const Aperture* apertureOrNull) noexcept {
        if (fixture.Session.Present(++fixture.Frame) != Progress::Ready)
        {
            return Expect(false, "extracting finite rows");
        }
        const Streams records{{fixture.Session.GetRecords(0), fixture.Session.GetRecords(1)}};
        if (records[0].GetActiveCount() != edgeCount || records[1].GetActiveCount() != cornerCount)
        {
            return Expect(false, "CPU contour counts");
        }
        const bool isPartial = edgeCount != records[0].ExtractedCount || cornerCount != records[1].ExtractedCount;
        renderer::WorldContourScene refused;
        if (isPartial == true && fixture.Provider.PrepareContours(fixture.Session,
                                                                  FINITE_CONSUMER,
                                                                  data::WorldElementCoverage::Complete,
                                                                  refused) != data::WorldDataStatus::Incomplete)
        {
            return Expect(false, "partial projections cannot claim complete coverage");
        }
        Progress state = fixture.Submit(isPartial == true ? data::WorldElementCoverage::Partial
                                                          : data::WorldElementCoverage::Complete);
        const uint64 start = time::NowTicks();
        while (state == Progress::Pending && time::NowTicks() - start < TIMEOUT)
        {
            state = fixture.Publisher.Advance();
            threading::YieldThread();
        }
        if (state != Progress::Ready)
        {
            return Expect(false, "publishing the finite pair");
        }
        return replay(fixture.Publisher.GetSnapshot(), records, apertureOrNull);
    };
    const Aperture hole;
    if (present(SIDES, SIDES, &hole) == false)
    {
        return false;
    }
    renderer::WorldContourScene refused;
    if (fixture.Provider.PrepareContours(fixture.Session, {}, data::WorldElementCoverage::Complete, refused) !=
            data::WorldDataStatus::Unsupported ||
        fixture.Provider.PrepareContours(fixture.Session,
                                         { .HasFiniteSides = true },
                                         data::WorldElementCoverage::Complete,
                                         refused) != data::WorldDataStatus::Unsupported)
    {
        return Expect(false, "rejecting line-only and missing corner capabilities");
    }
    ScreenEntity& screen = fixture.World.Entities[0];
    {
        const Snapshot frozen = fixture.Publisher.GetSnapshot();
        StaticArray<data::WorldDataCapture, PROJECTIONS> capture{};
        for (usize stream = 0; stream < PROJECTIONS; ++stream)
        {
            if (capture[stream].TryCopy(fixture.Session.GetRecords(stream)) == false)
            {
                return false;
            }
        }
        const Streams saved{{capture[0].GetRecords(), capture[1].GetRecords()}};
        constexpr float32 SENSOR_MOVE_WORLD = 0.012F;
        views[1].SensorX = SENSOR_MOVE_WORLD;
        if (replay(frozen, saved, &hole) == false)
        {
            return false;
        }
        views[1].SensorX = 0;
        constexpr float64 QUARTER_TURN_DEGREES = 90;
        screen.Screen.Nodes[1].RotationRadians = math::DegreesToRadians(QUARTER_TURN_DEGREES);
        const Aperture rotated{ .HalfWidthWorld = HALF_HEIGHT_WORLD, .HalfHeightWorld = HALF_WIDTH_WORLD };
        if (fixture.Commit() == false || present(SIDES, SIDES, &rotated) == false ||
            replay(frozen, saved, &hole) == false)
        {
            return false;
        }
    }
    SetAperture(screen, false);
    constexpr float32 RESIZED_HALF_WIDTH_WORLD = 0.04F;
    screen.Screen.Nodes[1].Width = 2 * RESIZED_HALF_WIDTH_WORLD;
    const Aperture resized{ .HalfWidthWorld = RESIZED_HALF_WIDTH_WORLD };
    if (fixture.Commit() == false || present(SIDES, SIDES, &resized) == false)
    {
        return false;
    }
    SetAperture(screen, false);
    const data::WorldElementPredicate horizontal{ .Field = "CoveredDirection", .Value = 0 };
    fixture.Declarations[0].Elements.Filter = { .Predicates = {&horizontal, 1} };
    Aperture selected{ .HasHorizontalOnly = true };
    if (fixture.Activate() != data::WorldDataStatus::Ready || present(2, SIDES, &selected) == false)
    {
        return false;
    }
    fixture.Declarations[1].Elements.Filter.HasSubset = true;
    selected.HasNoCorners = true;
    if (fixture.Activate() != data::WorldDataStatus::Ready || present(2, 0, &selected) == false)
    {
        return false;
    }
    fixture.Declarations[0].Elements.Filter = fixture.Provider.MakeContourDeclarations()[0].Elements.Filter;
    fixture.Declarations[1].Elements.Filter = {};
    SetAperture(screen, true);
    const Aperture plate{ .IsPlate = true };
    if (fixture.Activate() != data::WorldDataStatus::Ready || present(MAX_SIDES, MAX_SIDES, &plate) == false)
    {
        return false;
    }
    LUDUS_LOG_INFO(LOG_BOUNDARIES,
                   "Aperture: raw vectors, spare columns, 64 detector probes, rotation, resize, partial coverage, "
                   "replay and plate passed");
    constexpr float64 CLIPPED_CENTRE = 0.08;
    screen.Screen.Nodes[1].CentreU = CLIPPED_CENTRE;
    if (fixture.Commit() == false || present(CAPACITY, CAPACITY, nullptr) == false)
    {
        return false;
    }
    fixture.Declarations[0].Elements.Filter.HasSubset = true;
    return fixture.Activate() == data::WorldDataStatus::Ready && present(0, CAPACITY, nullptr) == true;
}

int Run(std::string_view package, std::string_view contourPackage) noexcept
{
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
        LUDUS_LOG_INFO(LOG_BOUNDARIES, "[capability-unavailable:compute-storage] No graphics adapter");
        return SKIPPED;
    }
    rhi::DeviceInfo info;
    if (rhi::GetDeviceInfo(device, info) != rhi::DeviceStatus::Ready)
    {
        return 1;
    }
    LUDUS_LOG_INFO(LOG_BOUNDARIES, "Adapter {}", info.Adapter.Name.GetData());
    const format::ShaderTarget target =
        info.Adapter.Identity.Api == rhi::Backend::Metal ? format::ShaderTarget::Metal : format::ShaderTarget::Spirv;
    for (const staging::WorldRecordLayout& layout : packages::world_boundaries::WORLD_RECORDS)
    {
        if (layout.Key.Target == target)
        {
            return RunContours(device, surface, target, contourPackage) == true &&
                           RunWorlds(device, surface, layout, package) == true
                       ? 0
                       : 1;
        }
    }
    return Expect(false, "the package has a record layout for this backend") == true ? 0 : 1;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    if (argumentCount != 3)
    {
        return 1;
    }
    static_cast<void>(logging::LogSystem::Initialize({ .EnableFile = false, .Directory = {} }));
    const int result = Run(arguments[1], arguments[2]);
    rhi::Shutdown();
    static_cast<void>(logging::LogSystem::Shutdown());
    return result;
}
