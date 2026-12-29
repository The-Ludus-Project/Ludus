// Publish World Data arrays to two graphs through their named external inputs, then compare what each shader read with
// the packed records. One graph paints edge directions, the other copies every load into a Buffer for an exact check.
#include "edge_directions.h"
#include "edge_pair.h"
#include "edge_probe.h"
#include "preparation.hpp"
#include "renderer_composite.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/external_input.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/runtime/render_script_staging/world_record.hpp>
#include <ludus/runtime/world_data/authored_world_source.hpp>
#include <ludus/runtime/world_data_publication/publisher.hpp>
#include <ludus_world/EdgeProjection.hpp>

#include <bit>
#include <initializer_list>
#include <new>
#include <string_view>

namespace
{
using namespace ludus::foundation;
using namespace ludus::runtime::render_script_staging;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace format = ludus::content::render_graph_format;
namespace composite = ludus::shaders::renderer_composite;
namespace packages = ludus::render_graph_packages;
using RasterStatus = rhi::RasterStatus;
using Error = renderer::RenderGraphExternalInputError;

constexpr logging::LogCategory LOG_INPUTS{"ExternalInputs"};
using preparation::TIMEOUT;
constexpr int SKIPPED = 77;
// Values prepare.py authors.
constexpr uint32 WIDTH = 8;
constexpr uint32 HEIGHT = 2;
constexpr usize PIXEL_COUNT = static_cast<usize>(WIDTH) * HEIGHT;
constexpr usize CAPACITY = 4;
constexpr usize PARTIAL_COUNT = 2;
constexpr usize VECTOR_WIDTH = 3;
constexpr usize ROW_WORDS = 4;
constexpr usize EDGE_FIELDS = 3;
constexpr usize EDGE_VALUES = VECTOR_WIDTH * EDGE_FIELDS;
constexpr usize EDGE_WORDS = ROW_WORDS * EDGE_FIELDS;
constexpr usize EDGE_BYTES = EDGE_WORDS * sizeof(uint32);
constexpr usize SAMPLE_VALUES = 4;
constexpr usize SAMPLE_BYTES = SAMPLE_VALUES * sizeof(uint32);
constexpr usize PROBE_WORDS = ROW_WORDS + CAPACITY * EDGE_WORDS;
using EdgeBytes = StaticArray<uint8, CAPACITY * EDGE_BYTES>;
using PixelSums = StaticArray<math::Vector4, PIXEL_COUNT * renderer::RENDER_GRAPH_ACCUMULATION_WORDS>;
using ProbeWords = StaticArray<uint32, PROBE_WORDS>;

bool Expect(bool isMet, std::string_view what) noexcept
{
    if (isMet == false)
    {
        LUDUS_LOG_ERROR(LOG_INPUTS, "Failed: {}", what);
    }
    return isMet;
}
template <typename Poll>
bool WaitUntilReady(std::string_view operation, RasterStatus status, Poll poll) noexcept
{
    const uint64 start = time::NowTicks();
    while ((status == RasterStatus::Pending || status == RasterStatus::NotReady) && time::NowTicks() - start < TIMEOUT)
    {
        threading::YieldThread();
        status = poll();
    }
    if (status != RasterStatus::Ready)
    {
        LUDUS_LOG_ERROR(LOG_INPUTS, "{} returned status {}", operation, static_cast<uint32>(status));
    }
    return status == RasterStatus::Ready;
}

/// Direction of one sentinel edge, in eighths so that the shader's remapping to a color is exact.
math::Vector3 GetDirection(usize record, uint32 seed) noexcept
{
    constexpr float32 STEP = 0.125F;
    const float32 offset = static_cast<float32>(record + seed) * STEP;
    return {offset, -offset, 1.0F - offset};
}
namespace data = ludus::runtime::world_data;
namespace identity = ludus::content::identity_records;
namespace projection = ludus_world::EdgeProjection;

// Supply the very same sentinel values through the World adapter and the generated project callback.
class EdgeSource final : public data::AuthoredWorldSource
{
public:
    explicit EdgeSource(BorrowedView<const HostValue> values) noexcept : mValues(values) {}

    usize Count = CAPACITY;

    identity::IdentityRecordStatus Select(const identity::WorldQuery&,
                                          identity::WorldQueryResult& outResult,
                                          identity::IdentityRecordError&) noexcept override
    {
        if (outResult.Members.TryResize(Count) == false)
        {
            return identity::IdentityRecordStatus::OutOfMemory;
        }
        for (usize row = 0; row < Count; ++row)
        {
            const char key = static_cast<char>('a' + row);
            if (outResult.Members[row].Key.Set({&key, 1}) == false)
            {
                return identity::IdentityRecordStatus::Malformed;
            }
        }
        return identity::IdentityRecordStatus::Success;
    }

    data::WorldDataStatus ReadPose(std::string_view, math::Affine3&) noexcept override
    {
        return data::WorldDataStatus::Unresolved;
    }

    data::WorldDataStatus
    ReadProperty(const data::WorldPropertyPath& path, HostType type, BorrowedView<HostValue> outLanes) noexcept override
    {
        if (path.Entity.size() != 1 || path.Component != "edge" || type != HostType::Float32 ||
            outLanes.GetSize() != VECTOR_WIDTH)
        {
            return data::WorldDataStatus::InvalidValue;
        }
        const usize row = static_cast<usize>(path.Entity[0] - 'a');
        for (usize field = 0; row < CAPACITY && field < EDGE_FIELDS; ++field)
        {
            if (projection::COLUMNS[field].Property == path.Property)
            {
                for (usize lane = 0; lane < VECTOR_WIDTH; ++lane)
                {
                    outLanes[lane] = mValues[row * EDGE_VALUES + field * VECTOR_WIDTH + lane];
                }
                return data::WorldDataStatus::Ready;
            }
        }
        return data::WorldDataStatus::Unresolved;
    }

private:
    BorrowedView<const HostValue> mValues;
};

using EdgeValues = StaticArray<HostValue, CAPACITY * EDGE_VALUES>;

struct EdgePattern final
{
    usize Count;
    uint32 Seed;
};

void SetEdges(EdgeValues& inoutValues, EdgePattern pattern) noexcept
{
    constexpr float64 ORIGIN = 1000.25;
    constexpr float64 COVERED = -70000.5;
    for (usize record = 0; record < pattern.Count; ++record)
    {
        const math::Vector3 direction = GetDirection(record, pattern.Seed);
        const StaticArray<float32, VECTOR_WIDTH> lanes{{direction.X, direction.Y, direction.Z}};
        for (usize lane = 0; lane < VECTOR_WIDTH; ++lane)
        {
            const float64 identity =
                static_cast<float64>(pattern.Seed * CAPACITY * VECTOR_WIDTH + record * VECTOR_WIDTH + lane);
            const usize first = record * EDGE_VALUES + lane;
            inoutValues[first] = {HostType::Float32, ORIGIN + identity};
            inoutValues[first + VECTOR_WIDTH] = {HostType::Float32, static_cast<float64>(lanes[lane])};
            inoutValues[first + 2 * VECTOR_WIDTH] = {HostType::Float32, COVERED - identity};
        }
    }
}

/// Pack CAPACITY records whose values differ in every lane, record and seed. Active or not, none is zero.
bool PackEdges(const WorldRecordLayout& layout, uint32 seed, EdgeBytes& outBytes) noexcept
{
    constexpr StaticArray<WorldRecordInput, EDGE_FIELDS> FIELDS{{
        {"OriginWorld", HostType::Float32, VECTOR_WIDTH},
        {"DirectionWorld", HostType::Float32, VECTOR_WIDTH},
        {"CoveredDirectionWorld", HostType::Float32, VECTOR_WIDTH},
    }};
    EdgeValues values{};
    SetEdges(values, { .Count = CAPACITY, .Seed = seed });
    WorldRecordPlan plan;
    EdgeBytes direct{};
    EdgeSource source(values);
    ludus::runtime::render_callbacks::StaticExecutor executor(projection::GetRegistry());
    data::WorldDataDeclaration declaration;
    declaration.Query.Capacity = CAPACITY;
    declaration.Layout = layout;
    declaration.ProducerOrNull = &projection::PRODUCER;
    declaration.ExecutorOrNull = &executor;
    data::WorldDataSession session;
    data::WorldDataError error;
    if (layout.Stride != EDGE_BYTES || layout.Capacity != CAPACITY ||
        plan.Compile(layout, FIELDS).Code != Status::Ready ||
        plan.Pack(layout.Key, CAPACITY, values, direct).Code != Status::Ready ||
        session.Activate({&declaration, 1}, source, nullptr, error) != data::WorldDataStatus::Ready ||
        session.Present(1) != ludus::runtime::variables::Progress::Ready)
    {
        return false;
    }
    const data::WorldDataRecords custom = session.GetRecords(0);
    if (custom.Bytes.GetSize() != direct.GetSize() || custom.LayoutKey != layout.Key)
    {
        return false;
    }
    for (usize i = 0; i < direct.GetSize(); ++i)
    {
        outBytes[i] = custom.Bytes[i];
    }
    return outBytes == direct;
}
/// Find the generated layout of one record type for the running backend. Strides differ between this example's types.
const WorldRecordLayout*
FindLayoutOrNull(BorrowedView<const WorldRecordLayout> layouts, usize stride, format::ShaderTarget target) noexcept
{
    for (const WorldRecordLayout& layout : layouts)
    {
        if (layout.Stride == stride && layout.Key.Target == target)
        {
            return &layout;
        }
    }
    return nullptr;
}
renderer::RenderGraphExternalInputDescription Describe(const WorldRecordLayout& layout,
                                                       uint64 revision,
                                                       usize activeCount,
                                                       BorrowedView<const uint8> records) noexcept
{
    return
    {
        .Target = layout.Key.Target,
        .LayoutDigest = layout.Key.Digest,
        .Stride = layout.Stride,
        .Capacity = layout.Capacity,
        .Revision = revision,
        .ActiveCount = activeCount,
        .Records = records,
    };
}
bool Publish(rhi::DeviceHandle device,
             const renderer::RenderGraphExternalInputDescription& description,
             renderer::RenderGraphExternalInput& outInput) noexcept
{
    return WaitUntilReady("publishing records", outInput.Publish(device, description), [&] {
        return outInput.GetStatus();
    });
}

/// One graph with its own activation, drawing an empty scene.
struct Consumer final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    renderer::RenderGraphActivation Activation{};
    uint32 ImagePass = 0; ///< Pass that shades the image.

    [[nodiscard]] bool Load(std::string_view path) noexcept
    {
        return stage(path, true);
    }
    /// Offer another graph while the current one keeps drawing.
    [[nodiscard]] bool Reload(std::string_view path) noexcept
    {
        return stage(path, false);
    }
    [[nodiscard]] RasterStatus Update(uint64 revision) noexcept
    {
        renderer::ViewDescription camera;
        camera.OrthographicCamera = true;
        renderer::SceneShaderInputs scene;
        renderer::RenderGraphReport report;
        // One content revision lets the graph keep its prepared scene when only the records change.
        constexpr uint64 SCENE_CONTENT = 1;
        const BorrowedView<const renderer::RenderGraphItem> noItems{};
        return Activation.Update({},
                                 noItems,
                                 {&camera, 1},
                                 revision,
                                 renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                 report,
                                 &scene,
                                 SCENE_CONTENT);
    }
    /// Offer the scene, draw one sample and wait for the submission.
    [[nodiscard]] bool Draw(uint64 revision) noexcept
    {
        rhi::SubmissionToken completion;
        return WaitUntilReady("preparing a frame", Update(revision), [&] { return Activation.Poll(); }) == true &&
               waitForCandidate(true) == true &&
               Expect(Activation.GetActiveOrNull() != nullptr, "an active graph") == true &&
               Expect(Activation.GetActiveOrNull()->Render(Surface, WIDTH, HEIGHT, completion) == RasterStatus::Ready,
                      "rendering") == true &&
               WaitUntilReady("waiting for a submission", RasterStatus::Pending, [&] {
                   return rhi::GetStatus(Device, completion);
               });
    }
    template <typename T, usize N>
    [[nodiscard]] bool Read(rhi::BufferHandle buffer, StaticArray<T, N>& outValues) noexcept
    {
        rhi::ReadbackTicket ticket;
        const RasterStatus requested = rhi::RequestBufferReadback(Device, buffer, 0, sizeof(outValues), ticket);
        if (WaitUntilReady("readback", requested, [&] { return rhi::GetStatus(Device, ticket); }) == false)
        {
            return false;
        }
        const RasterStatus copied =
            rhi::CopyReadback(Device, ticket, reinterpret_cast<uint8*>(outValues.GetData()), sizeof(outValues));
        return Expect(rhi::Release(Device, ticket) == RasterStatus::Ready && copied == RasterStatus::Ready, "readback");
    }
    /// Compare the first sample of every pixel column with a linear color. Rebinding restarts accumulation, so more
    /// than one sample would mix two publications.
    template <typename GetColor>
    [[nodiscard]] bool CheckPixels(GetColor getColor) noexcept
    {
        rhi::BufferHandle buffer;
        PixelSums sums{};
        if (Expect(Activation.GetActiveOrNull()->GetAccumulation(ImagePass, buffer) == RasterStatus::Ready,
                   "accumulation") == false ||
            Read(buffer, sums) == false)
        {
            return false;
        }
        for (usize pixel = 0; pixel < PIXEL_COUNT; ++pixel)
        {
            const math::Vector4 sum = sums[pixel * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
            const math::Vector3 expected = getColor(pixel % WIDTH);
            if (math::Vector3{sum.X, sum.Y, sum.Z} != expected || std::bit_cast<uint32>(sum.W) != 1)
            {
                LUDUS_LOG_ERROR(LOG_INPUTS,
                                "Pixel {} is ({}, {}, {}) after {} samples, expected ({}, {}, {}) after one",
                                pixel,
                                sum.X,
                                sum.Y,
                                sum.Z,
                                std::bit_cast<uint32>(sum.W),
                                expected.X,
                                expected.Y,
                                expected.Z);
                return false;
            }
        }
        return true;
    }

private:
    /// Poll until the staged graph asks for a frame, or until it draws or fails once it has one. While another graph
    /// draws, Poll reports that graph's status, so only the report describes the candidate.
    [[nodiscard]] bool waitForCandidate(bool hasFrame) noexcept
    {
        const uint64 start = time::NowTicks();
        while (time::NowTicks() - start < TIMEOUT)
        {
            static_cast<void>(Activation.Poll());
            const renderer::RenderGraphActivationReport report = Activation.GetReport();
            if (report.Candidate == renderer::RenderGraphCandidateState::Failed ||
                report.Candidate == renderer::RenderGraphCandidateState::None ||
                (hasFrame == false && report.IsCandidateSetupReady == true))
            {
                return true;
            }
            threading::YieldThread();
        }
        return Expect(false, "waiting for the staged graph");
    }
    [[nodiscard]] bool stage(std::string_view path, bool isFirst) noexcept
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
        if (Expect(read.Outcome.Succeeded() == true && read.BytesRead == bytes.GetSize(), "reading a package") == false)
        {
            return false;
        }
        const renderer::RenderGraphPackageStatus decoded = package->Decode(bytes);
        if (decoded != renderer::RenderGraphPackageStatus::Ready)
        {
            LUDUS_LOG_ERROR(LOG_INPUTS, "Decoding {} returned status {}", path, static_cast<uint32>(decoded));
            return false;
        }
        if (isFirst == true && Expect(Activation.Initialize(Device,
                                                            package->GetInterfaceIdentity(),
                                                            composite::Vertex(),
                                                            composite::Fragment()) == RasterStatus::Ready &&
                                          Activation.Resize(WIDTH, HEIGHT) == RasterStatus::Ready,
                                      "initializing an activation") == false)
        {
            return false;
        }
        const RasterStatus staged = Activation.Stage(Move(package));
        return Expect(staged == RasterStatus::Pending || staged == RasterStatus::Ready, "staging the graph") == true &&
               waitForCandidate(false) == true &&
               Expect(Activation.GetReport().Candidate != renderer::RenderGraphCandidateState::Failed,
                      "preparing the graph") == true;
    }
};

math::Vector3 GetDirectionColor(usize column, EdgePattern expected) noexcept
{
    constexpr float32 HALF = 0.5F;
    const usize record = column * CAPACITY / WIDTH;
    const math::Vector3 direction = GetDirection(record, expected.Seed);
    return record < expected.Count
               ? math::Vector3{direction.X * HALF + HALF, direction.Y * HALF + HALF, direction.Z * HALF + HALF}
               : math::Vector3{};
}
/// Every word the probe stored: declared capacity and stride, then the active records and zeros after them.
bool CheckProbe(Consumer& inoutProbe, BorrowedView<const uint8> records, usize activeCount) noexcept
{
    if (records.IsValid() == false || activeCount > CAPACITY || records.GetSize() < activeCount * EDGE_BYTES)
    {
        return false;
    }
    rhi::BufferHandle buffer;
    usize bytes = 0;
    ProbeWords words{};
    uint32 resource = 0;
    while (resource < packages::edge_probe::RESOURCES.GetSize() &&
           packages::edge_probe::RESOURCES[resource].Kind != format::Aspect::Buffer)
    {
        ++resource;
    }
    if (Expect(inoutProbe.Activation.GetActiveOrNull()->GetPersistentBuffer(resource, buffer, bytes) ==
                       RasterStatus::Ready &&
                   bytes >= sizeof(words),
               "probe buffer") == false ||
        inoutProbe.Read(buffer, words) == false)
    {
        return false;
    }
    ProbeWords expected{};
    expected[0] = CAPACITY;
    expected[1] = static_cast<uint32>(activeCount);
    expected[2] = EDGE_BYTES;
    for (usize index = 0; index < activeCount * EDGE_WORDS; ++index)
    {
        if (core::TryReadLittleEndian({records.GetDataOrNull() + index * sizeof(uint32), sizeof(uint32)},
                                      expected[ROW_WORDS + index]) == false)
        {
            return false;
        }
    }
    for (usize record = 0; record < activeCount; ++record)
    {
        // The last lane of each record's third row repeats the record's first word through LoadWord.
        expected[ROW_WORDS + (record + 1) * EDGE_WORDS - 1] = expected[ROW_WORDS + record * EDGE_WORDS];
    }
    for (usize index = 0; index < PROBE_WORDS; ++index)
    {
        if (words[index] != expected[index])
        {
            LUDUS_LOG_ERROR(LOG_INPUTS,
                            "Probe word {} is {} with {} active records, expected {}",
                            index,
                            words[index],
                            activeCount,
                            expected[index]);
            return false;
        }
    }
    return true;
}
/// Each refused binding names its cause and leaves the accepted publication in place.
bool CheckRejections(rhi::DeviceHandle device,
                     Consumer& inoutConsumer,
                     const WorldRecordLayout& layout,
                     const EdgeBytes& records) noexcept
{
    constexpr uint64 REVISION = 40;
    renderer::RenderGraph& graph = *inoutConsumer.Activation.GetActiveOrNull();
    uint32 input = 0;
    renderer::RenderGraphExternalInputState before;
    if (Expect(graph.FindExternalInput(layout.Resource, input) == true &&
                   graph.GetExternalInputState(input, before) == true && before.IsBound == true,
               "a bound input") == false)
    {
        return false;
    }
    const auto isRefused =
        [&](const renderer::RenderGraphExternalInput& publication, uint64 revision, RasterStatus status, Error error) {
            const RasterStatus refused = graph.SetExternalInput(input, publication, revision);
            renderer::RenderGraphExternalInputState after;
            const renderer::RenderGraphExternalInputRejection rejection = graph.GetLastExternalInputRejection();
            return refused == status && rejection.Error == error && rejection.Input == input &&
                   graph.GetExternalInputState(input, after) == true && after.Revision == before.Revision;
        };
    const renderer::RenderGraphExternalInputDescription valid = Describe(layout, REVISION, CAPACITY, records);
    renderer::RenderGraphExternalInput publication;
    if (Expect(isRefused(publication, REVISION, RasterStatus::InvalidDescription, Error::Uninitialized),
               "an unpublished input is refused") == false)
    {
        return false;
    }
    renderer::RenderGraphExternalInputDescription changed = valid;
    changed.ActiveCount = CAPACITY + 1;
    if (Expect(publication.Publish(device, changed) == RasterStatus::CapacityExceeded, "overflow is refused") == false)
    {
        return false;
    }
    changed = valid;
    changed.Records = {records.GetData(), records.GetSize() - EDGE_BYTES};
    if (Expect(publication.Publish(device, changed) == RasterStatus::InvalidDescription,
               "active records without data are refused") == false)
    {
        return false;
    }
    if (Publish(device, valid, publication) == false ||
        Expect(isRefused(publication, REVISION + 1, RasterStatus::InvalidDescription, Error::StaleRevision),
               "a stale revision is refused") == false)
    {
        return false;
    }
    StaticArray<uint8, format::IDENTITY_BYTES> digest = layout.Key.Digest;
    digest[0] ^= 1U;
    changed = valid;
    changed.LayoutDigest = digest;
    if (Publish(device, changed, publication) == false ||
        Expect(isRefused(publication, REVISION, RasterStatus::InvalidDescription, Error::LayoutMismatch),
               "another layout is refused") == false)
    {
        return false;
    }
    changed = valid;
    changed.Capacity = CAPACITY + 1;
    if (Publish(device, changed, publication) == false ||
        Expect(isRefused(publication, REVISION, RasterStatus::InvalidDescription, Error::CapacityMismatch),
               "another capacity is refused") == false)
    {
        return false;
    }
    changed = valid;
    changed.Target = format::ShaderTarget::GlslEs;
    return Publish(device, changed, publication) == true &&
           Expect(isRefused(publication, REVISION, RasterStatus::Unsupported, Error::TargetMismatch),
                  "another backend is refused") == true;
}
/// A replacement that needs another input fails by name while the drawing graph continues. Once the host publishes that
/// input, the replacement draws with the records the activation kept for the input both graphs declare.
bool CheckReplacement(rhi::DeviceHandle device,
                      Consumer& inoutConsumer,
                      format::ShaderTarget target,
                      std::string_view pairPath) noexcept
{
    constexpr uint64 REVISION = 50;
    const WorldRecordLayout* edgesOrNull = FindLayoutOrNull(packages::edge_pair::WORLD_RECORDS, EDGE_BYTES, target);
    const WorldRecordLayout* samplesOrNull = FindLayoutOrNull(packages::edge_pair::WORLD_RECORDS, SAMPLE_BYTES, target);
    EdgeBytes edges{};
    renderer::RenderGraphExternalInput publication;
    if (Expect(edgesOrNull != nullptr && samplesOrNull != nullptr, "two layouts") == false ||
        Expect(PackEdges(*edgesOrNull, 1, edges), "packing records") == false ||
        Publish(device, Describe(*edgesOrNull, REVISION, PARTIAL_COUNT, edges), publication) == false ||
        Expect(inoutConsumer.Activation.SetExternalInput(edgesOrNull->Resource, publication, REVISION) ==
                   RasterStatus::Ready,
               "publishing the shared input") == false ||
        inoutConsumer.Draw(1) == false || inoutConsumer.Reload(pairPath) == false || inoutConsumer.Draw(1) == false)
    {
        return false;
    }
    const renderer::RenderGraphActivationReport failed = inoutConsumer.Activation.GetReport();
    if (Expect(failed.Candidate == renderer::RenderGraphCandidateState::Failed &&
                   failed.CandidateFailureStage == renderer::RenderGraphFailureStage::ExternalInputs &&
                   failed.CandidateExternalInput.Error == Error::Missing && failed.CandidateExternalInput.Input == 1 &&
                   failed.ActiveGeneration == 1,
               "the replacement names its missing input") == false ||
        inoutConsumer.CheckPixels([](usize column) {
            return GetDirectionColor(column,
                                     {
                                         .Count = PARTIAL_COUNT,
                                         .Seed = 1,
                                     });
        }) == false)
    {
        return false;
    }
    // A host without a producer draws an empty set instead.
    inoutConsumer.Activation.SetMissingExternalInput(renderer::RenderGraphMissingExternalInput::UseEmpty);
    if (inoutConsumer.Reload(pairPath) == false || inoutConsumer.Draw(1) == false)
    {
        return false;
    }
    renderer::RenderGraphExternalInputState shared;
    renderer::RenderGraphExternalInputState empty;
    const renderer::RenderGraph& graph = *inoutConsumer.Activation.GetActiveOrNull();
    return Expect(inoutConsumer.Activation.GetReport().ActiveGeneration == failed.CandidateGeneration + 1 &&
                      graph.GetExternalInputState(0, shared) == true && shared.Revision == REVISION &&
                      shared.IsPlaceholder == false && graph.GetExternalInputState(1, empty) == true &&
                      empty.IsPlaceholder == true && empty.ActiveCount == 0 && empty.Revision == 0,
                  "the replacement keeps the shared input and reads an empty one") == true &&
           inoutConsumer.CheckPixels([](usize) { return math::Vector3{static_cast<float32>(PARTIAL_COUNT), 0, 0}; }) ==
               true;
}
struct GraphPaths final
{
    std::string_view Directions;
    std::string_view Probe;
    std::string_view Pair;
};

/// Compare both views after retiring the producer, including a frozen capture replayed after the edit.
bool CheckPreparation(rhi::DeviceHandle device,
                      rhi::SurfaceHandle surface,
                      const WorldRecordLayout& layout,
                      Consumer& inoutDirections,
                      Consumer& inoutProbe) noexcept
{
    preparation::Sample capture;
    preparation::Sample replacement;
    if (preparation::Run(device, surface, layout, capture, replacement) == false ||
        rhi::SetFrameTarget(device, surface, { .Width = WIDTH, .Height = HEIGHT }) != rhi::DeviceStatus::Ready)
    {
        return false;
    }
    for (const preparation::Sample* sample : {&capture, &replacement, &capture})
    {
        const renderer::RenderGraphExternalInput& input = sample->Publication;
        const uint64 revision = input.GetRevision();
        if (inoutDirections.Activation.SetExternalInput(layout.Resource, input, revision) != RasterStatus::Ready ||
            inoutProbe.Activation.SetExternalInput(layout.Resource, input, revision) != RasterStatus::Ready ||
            inoutDirections.Draw(1) == false || inoutProbe.Draw(1) == false ||
            CheckProbe(inoutProbe, {sample->Expected.GetData(), sample->Expected.GetSize()}, CAPACITY) == false ||
            inoutDirections.CheckPixels([&](usize column) {
                const bool isTurned = sample == &replacement && column * CAPACITY / WIDTH == 1;
                return isTurned == true ? math::Vector3{0.5F, 1, 0.5F} : math::Vector3{1, 0.5F, 0.5F};
            }) == false)
        {
            return false;
        }
    }
    return true;
}

using Progress = ludus::runtime::variables::Progress;

bool AdvancePublisher(data::WorldDataPublisher& inoutPublisher, const data::WorldDataSubmission& submission) noexcept
{
    Progress progress = inoutPublisher.Submit(submission);
    const uint64 start = time::NowTicks();
    while (progress == Progress::Pending && time::NowTicks() - start < TIMEOUT)
    {
        progress = inoutPublisher.Advance();
        threading::YieldThread();
    }
    return Expect(progress == Progress::Ready, "publishing without exhausting the buffer pool");
}

// Both graphs keep their bindings after the host drops the input. The probe has a camera-free work-item pass.
bool DrawSnapshot(Consumer& inoutDirections,
                  Consumer& inoutProbe,
                  const WorldRecordLayout& layout,
                  const renderer::RenderGraphExternalInput& input,
                  const data::WorldDataRecords& records,
                  uint32 seed) noexcept
{
    const usize count = records.GetActiveCount();
    if (Expect(input.GetRevision() == records.Version && input.GetActivation() == records.Activation &&
                   input.GetCapacity() == CAPACITY && input.GetActiveCount() == count,
               "snapshot identity") == false)
    {
        return false;
    }
    for (Consumer* consumer : {&inoutDirections, &inoutProbe})
    {
        renderer::RenderGraphExternalInputState bound;
        if (Expect(consumer->Activation.SetExternalInput(layout.Resource, input, records.Version) ==
                           RasterStatus::Ready &&
                       consumer->Activation.SetExternalInput(layout.Resource, input, records.Version + 1) ==
                           RasterStatus::InvalidDescription,
                   "binding the snapshot and refusing a stale revision") == false ||
            consumer->Draw(1) == false ||
            Expect(consumer->Activation.GetActiveOrNull()->GetExternalInputState(0, bound) == true &&
                       bound.Activation == records.Activation && bound.Revision == records.Version,
                   "the graph accepted this activation and record version") == false)
        {
            return false;
        }
    }
    return CheckProbe(inoutProbe, records.Bytes, count) == true && inoutDirections.CheckPixels([&](usize column) {
        // Only the first edge moves.
        return GetDirectionColor(column, { .Count = count, .Seed = column * CAPACITY / WIDTH == 0 ? seed : 0 });
    });
}

bool RunSnapshots(Consumer& inoutDirections, Consumer& inoutProbe, const WorldRecordLayout& layout) noexcept
{
    EdgeValues values{};
    SetEdges(values, { .Count = CAPACITY, .Seed = 0 });
    EdgeSource source(values);
    ludus::runtime::render_callbacks::StaticExecutor executor(projection::GetRegistry());
    data::WorldDataDeclaration declaration;
    declaration.Query.Capacity = CAPACITY;
    declaration.Layout = layout;
    declaration.ProducerOrNull = &projection::PRODUCER;
    declaration.ExecutorOrNull = &executor;
    data::WorldDataSession session;
    data::WorldDataError error;
    data::WorldDataPublisher publisher;
    data::WorldDataPublisher full;
    data::WorldDataPublisherDescription bounds{ .StreamCount = 1, .MergeBytes = 0, .IsSceneInputRequired = {} };
    renderer::RenderGraphExternalInput input;
    renderer::RenderGraphExternalInput capture;
    data::WorldDataCapture capturedRecords;
    constexpr uint32 FULL_FRAME = 2;
    constexpr uint32 CAPTURE_FRAME = FULL_FRAME + 1;
    constexpr uint32 FRAMES = 24;
    for (uint32 frame = 0; frame < FRAMES; ++frame)
    {
        // Restart at version one with a different activation and data. Limit the first two allocations to exactly
        // the active bytes, then run with one held capture, one drawable backing and one writable backing.
        const uint32 seed = frame % CAPACITY;
        SetEdges(values, { .Count = 1, .Seed = seed });
        if (frame <= CAPTURE_FRAME)
        {
            source.Count = frame == 0 ? 0 : frame == 1 ? PARTIAL_COUNT : CAPACITY;
            if (session.Activate({&declaration, 1}, source, nullptr, error) != data::WorldDataStatus::Ready)
            {
                return Expect(false, "activating the edge projection");
            }
            if (frame <= FULL_FRAME)
            {
                bounds.MaxBufferBytes = (data::WORLD_DATA_RECORDS_OFFSET + source.Count * EDGE_BYTES) *
                                        (frame == FULL_FRAME ? bounds.BackingsPerStream : 1);
                bounds.ShouldUploadInFull = false;
                if (publisher.Initialize(inoutProbe.Device, bounds) != RasterStatus::Ready)
                {
                    return Expect(false, "initializing the publisher");
                }
                bounds.ShouldUploadInFull = true;
                if (full.Initialize(inoutProbe.Device, bounds) != RasterStatus::Ready)
                {
                    return Expect(false, "initializing full publication");
                }
            }
        }
        else
        {
            const data::WorldChange move
            {
                .Entity = "a",
                .Kind = data::WorldChangeKind::Component,
                .Component = "edge",
            };
            if (session.Commit({&move, 1}) != Progress::Ready)
            {
                return false;
            }
        }
        if (session.Present(frame + 1) != Progress::Ready)
        {
            return Expect(false, "extracting the moving edge");
        }
        const data::WorldDataRecords records = session.GetRecords(0);
        const data::WorldDataSubmission submission{ .Revision = session.GetRevision(), .Records = {&records, 1} };
        if (AdvancePublisher(publisher, submission) == false || AdvancePublisher(full, submission) == false)
        {
            return false;
        }
        const SharedPtr<const data::WorldDataSnapshot> snapshot = publisher.GetSnapshot();
        if (snapshot.Get() == nullptr ||
            (frame < FULL_FRAME && snapshot->GetStream(0).ByteSize != bounds.MaxBufferBytes) ||
            input.Import(snapshot, 0) != RasterStatus::Ready ||
            DrawSnapshot(inoutDirections, inoutProbe, layout, input, records, seed) == false)
        {
            return Expect(false, "drawing the published edge array");
        }
        if (frame == CAPTURE_FRAME)
        {
            capture = input;
            // Re-import the same stream through a different owner. Its work-item binding is still current.
            input.Reset();
            if (capturedRecords.TryCopy(records) == false || input.Import(snapshot, 0) != RasterStatus::Ready ||
                DrawSnapshot(inoutDirections, inoutProbe, layout, input, records, seed) == false)
            {
                return false;
            }
        }
    }
    const data::WorldDataPublicationCounters patches = publisher.GetCounters();
    const data::WorldDataPublicationCounters uploads = full.GetCounters();
    LUDUS_LOG_INFO(LOG_INPUTS,
                   "Moving edge: {} bytes vs {} in full, {} buffers, {} patches",
                   patches.UploadBytes,
                   uploads.UploadBytes,
                   patches.CreatedBuffers,
                   patches.PatchUploads);
    // Release all producer and request owners. The committed frames alone must still pin the last snapshot.
    const WeakPtr<const data::WorldDataSnapshot> last = publisher.GetSnapshot();
    input.Reset();
    inoutDirections.Activation.ClearExternalInputs();
    inoutProbe.Activation.ClearExternalInputs();
    return Expect(publisher.Initialize(inoutProbe.Device, bounds) == RasterStatus::Ready && last.IsExpired() == false,
                  "committed graphs keep their snapshot") == true &&
           Expect(patches.CreatedBuffers == bounds.BackingsPerStream && patches.PatchUploads > 0 &&
                      patches.UploadBytes < uploads.UploadBytes && patches.FullBytes == uploads.FullBytes,
                  "bounded incremental uploads") == true &&
           DrawSnapshot(inoutDirections,
                        inoutProbe,
                        layout,
                        capture,
                        capturedRecords.GetRecords(),
                        CAPTURE_FRAME % CAPACITY) == true &&
           Expect(last.IsExpired() == true, "replaying a capture released both previous bindings") == true;
}

/// Two graphs read the same publications, from an empty set to a full one.
bool RunSharedPublications(rhi::DeviceHandle device,
                           rhi::SurfaceHandle surface,
                           format::ShaderTarget target,
                           const GraphPaths& paths) noexcept
{
    const WorldRecordLayout* layoutOrNull =
        FindLayoutOrNull(packages::edge_directions::WORLD_RECORDS, EDGE_BYTES, target);
    const WorldRecordLayout* probeLayoutOrNull =
        FindLayoutOrNull(packages::edge_probe::WORLD_RECORDS, EDGE_BYTES, target);
    if (Expect(layoutOrNull != nullptr && probeLayoutOrNull != nullptr && layoutOrNull->Key == probeLayoutOrNull->Key,
               "both graphs share one layout") == false)
    {
        return false;
    }
    Consumer directions{device, surface, {}};
    Consumer probe{device, surface, {}};
    probe.ImagePass = 1; // The copy runs first.
    if (directions.Load(paths.Directions) == false || probe.Load(paths.Probe) == false)
    {
        return false;
    }
    // Nothing is published yet, so the first extraction names the missing input instead of drawing.
    if (Expect(directions.Update(1) == RasterStatus::InvalidDescription, "a missing input rejects the update") ==
            false ||
        Expect(directions.Activation.GetActiveOrNull() != nullptr &&
                   directions.Activation.GetActiveOrNull()->GetLastExternalInputRejection().Error == Error::Missing &&
                   directions.Activation.GetActiveOrNull()->GetLastFailureStage() ==
                       renderer::RenderGraphFailureStage::ExternalInputs,
               "the graph names the missing input") == false)
    {
        return false;
    }
    // An unused record is packed and uploaded with nonzero values; the shaders must still read zero there.
    constexpr StaticArray<usize, 5> ACTIVE_COUNTS{{0, PARTIAL_COUNT, CAPACITY, 1, 0}};
    EdgeBytes records{};
    for (uint32 step = 0; step < ACTIVE_COUNTS.GetSize(); ++step)
    {
        const uint64 revision = step + 1;
        const usize activeCount = ACTIVE_COUNTS[step];
        if (PackEdges(*layoutOrNull, step, records) == false)
        {
            return Expect(false, "packing records");
        }
        {
            renderer::RenderGraphExternalInput publication;
            if (Publish(device, Describe(*layoutOrNull, revision, activeCount, records), publication) == false ||
                Expect(directions.Activation.SetExternalInput(layoutOrNull->Resource, publication, revision) ==
                               RasterStatus::Ready &&
                           probe.Activation.SetExternalInput(layoutOrNull->Resource, publication, revision) ==
                               RasterStatus::Ready,
                       "binding one publication to two graphs") == false)
            {
                return false;
            }
            // The producer drops its share here; the graphs keep the records alive.
        }
        // The scene never changes, so later steps replace only the view values and the records. The probe's copy has
        // work items and no camera, so only the new publication reaches that pass.
        if (directions.Draw(1) == false || probe.Draw(1) == false || directions.CheckPixels([&](usize column) {
                return GetDirectionColor(column, { .Count = activeCount, .Seed = step });
            }) == false ||
            CheckProbe(probe, records, activeCount) == false || probe.CheckPixels([&](usize) {
                return math::Vector3{static_cast<float32>(activeCount), static_cast<float32>(activeCount), 0};
            }) == false)
        {
            return false;
        }
        LUDUS_LOG_INFO(LOG_INPUTS, "Two graphs read {} of {} records", activeCount, CAPACITY);
    }
    if (CheckRejections(device, directions, *layoutOrNull, records) == false ||
        RunSnapshots(directions, probe, *layoutOrNull) == false)
    {
        return false;
    }
    return Expect(CheckPreparation(device, surface, *layoutOrNull, directions, probe), "GPU preparation") == true &&
           CheckReplacement(device, directions, target, paths.Pair) == true;
}
/// One pass reads two arrays with separate counts.
bool RunPair(rhi::DeviceHandle device,
             rhi::SurfaceHandle surface,
             format::ShaderTarget target,
             std::string_view path) noexcept
{
    const WorldRecordLayout* edgesOrNull = FindLayoutOrNull(packages::edge_pair::WORLD_RECORDS, EDGE_BYTES, target);
    const WorldRecordLayout* samplesOrNull = FindLayoutOrNull(packages::edge_pair::WORLD_RECORDS, SAMPLE_BYTES, target);
    Consumer pair{device, surface, {}};
    if (Expect(edgesOrNull != nullptr && samplesOrNull != nullptr, "two layouts") == false || pair.Load(path) == false)
    {
        return false;
    }
    constexpr StaticArray<WorldRecordInput, 3> FIELDS{{
        {"SampleUv", HostType::Float32, 2},
        {"Index", HostType::UInt32},
        {"Sign", HostType::Int32},
    }};
    constexpr usize SAMPLE_COUNT = 3;
    StaticArray<HostValue, SAMPLE_COUNT * SAMPLE_VALUES> values{};
    float32 sum = 0;
    for (usize record = 0; record < SAMPLE_COUNT; ++record)
    {
        const float32 coordinate = static_cast<float32>(record + 1) * 0.5F;
        sum += coordinate;
        values[record * SAMPLE_VALUES] = {HostType::Float32, static_cast<float64>(coordinate)};
        values[record * SAMPLE_VALUES + 1] = {HostType::Float32, 1.0};
        values[record * SAMPLE_VALUES + 2] = {HostType::UInt32, static_cast<float64>(record)};
        values[record * SAMPLE_VALUES + 3] = {HostType::Int32, -1}; // ludus-style: magic-number fourth lane
    }
    WorldRecordPlan plan;
    StaticArray<uint8, SAMPLE_COUNT * SAMPLE_BYTES> samples{};
    EdgeBytes edges{};
    renderer::RenderGraphExternalInput edgeInput;
    renderer::RenderGraphExternalInput sampleInput;
    return Expect(PackEdges(*edgesOrNull, 0, edges) == true &&
                      plan.Compile(*samplesOrNull, FIELDS).Code == Status::Ready &&
                      plan.Pack(samplesOrNull->Key, SAMPLE_COUNT, values, samples).Code == Status::Ready,
                  "packing two arrays") == true &&
           Publish(device, Describe(*edgesOrNull, 1, PARTIAL_COUNT, edges), edgeInput) == true &&
           Publish(device, Describe(*samplesOrNull, 1, SAMPLE_COUNT, samples), sampleInput) == true &&
           Expect(pair.Activation.SetExternalInput(edgesOrNull->Resource, edgeInput, 1) == RasterStatus::Ready &&
                      pair.Activation.SetExternalInput(samplesOrNull->Resource, sampleInput, 1) == RasterStatus::Ready,
                  "binding two arrays") == true &&
           pair.Draw(1) == true && pair.CheckPixels([&](usize) {
               return math::Vector3{static_cast<float32>(PARTIAL_COUNT), static_cast<float32>(SAMPLE_COUNT), sum};
           }) == true;
}
int Run(const GraphPaths& paths) noexcept
{
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.EnableGpuTiming = true;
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
    return RunSharedPublications(device, surface, target, paths) == true &&
                   RunPair(device, surface, target, paths.Pair) == true
               ? 0
               : 1;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    constexpr int ARGUMENTS = 4;
    if (argumentCount != ARGUMENTS)
    {
        return 1;
    }
    static_cast<void>(logging::LogSystem::Initialize({ .EnableFile = false, .Directory = {} }));
    const int result = Run({ .Directions = arguments[1], .Probe = arguments[2], .Pair = arguments[ARGUMENTS - 1] });
    rhi::Shutdown();
    static_cast<void>(logging::LogSystem::Shutdown());
    return result;
}
