// World Data published to the GPU while two views read older versions. Each frame edits a World, extracts it,
// publishes it and submits one compute pass per view. The pass digests the buffer that it reads, and the host compares
// the digest with the bytes that it extracted for that version. The run repeats with full and with partial uploads.
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>

#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <ludus/runtime/world_data/authored_world_source.hpp>
#include <ludus/runtime/world_data/session.hpp>
#include <ludus/runtime/world_data_publication/publisher.hpp>

#include "world_data_publication.h"
#include "world_data_publication_slots.h"

#include <string_view>

#if defined(LUDUS_PLATFORM_WEB)
#    include <emscripten.h>
#    include <ludus/foundation/base/pointer.hpp>
#    include <ludus/platform/base/window.h>
#endif

namespace
{
using namespace ludus::foundation;
using namespace ludus::runtime::world_data;
namespace records = ludus::content::identity_records;
namespace rhi = ludus::graphics::rhi;
namespace slots = ludus::shaders::world_data_publication::slots;
namespace staging = ludus::runtime::render_script_staging;
using ludus::runtime::variables::Progress;
using rhi::RasterStatus;
using SnapshotOwner = SharedPtr<const WorldDataSnapshot>;

constexpr logging::LogCategory LOG_PUBLICATION{"World-Data-Publication"};

constexpr usize ENTITY_COUNT = 2048;
constexpr usize KEY_DIGITS = 4;
constexpr usize KEY_BYTES = KEY_DIGITS + 1;
constexpr uint32 DECIMAL = 10;
constexpr usize LANES = 3;
constexpr usize STRIDE = 32;
constexpr usize AXIS_OFFSET = 16;
constexpr usize FIELD_COUNT = 2;

constexpr usize VIEW_COUNT = 2;
/// The device's readback ring has four slots.
constexpr usize FRAMES_IN_FLIGHT = 2;
constexpr usize DIGEST_WORDS = 4;
constexpr usize DIGEST_BYTES = DIGEST_WORDS * sizeof(uint32);
constexpr usize HASH_WORD = 2;

/// Drawn frames. The World can advance more often, because it never waits for the GPU.
constexpr uint64 DRAW_COUNT = 90;
constexpr uint64 CAPTURE_DRAW = 10;
constexpr uint64 DELETE_FRAME = 30;
constexpr uint64 UNDO_FRAME = 60;
/// The second view takes a new snapshot less often than the first.
constexpr uint64 SECOND_VIEW_DRAWS = 4;
constexpr usize MOVES_PER_FRAME = 8;
constexpr usize DELETED_ENTITY = 100;

constexpr std::string_view SCHEMA =
    R"({"id":"stage","components":[{"id":"knife","properties":[]},{"id":"edge","properties":[]}]})";

/// Stands in for the digest that the graph compiler generates.
constexpr staging::WorldRecordKey KEY{ludus::content::render_graph_format::ShaderTarget::Spirv, {{1}}};
constexpr StaticArray<staging::WorldRecordField, FIELD_COUNT> FIELDS{{
    {"OriginWorld", staging::ValueType::Float32, LANES, 0},
    {"DirectionWorld", staging::ValueType::Float32, LANES, AXIS_OFFSET},
}};
constexpr StaticArray<WorldDataColumn, FIELD_COUNT> COLUMNS{{
    {
        .Input = {"Knife.OriginWorld", staging::HostType::Float32, LANES, "m", "World"},
        .Kind = WorldDataColumnKind::PositionWorld,
    },
    {
        .Input = {"Knife.DirectionWorld", staging::HostType::Float32, LANES, {}, "World"},
        .Kind = WorldDataColumnKind::AxisXWorld,
    },
}};
constexpr StaticArray<staging::WorldRecordMapping, FIELD_COUNT> MAPPINGS{{
    { .Destination = "OriginWorld", .Unit = "m", .Space = "World" },
    { .Destination = "DirectionWorld", .Space = "World" },
}};

using EntityKey = StaticArray<char, KEY_BYTES>;

[[nodiscard]] EntityKey MakeKey(usize entity) noexcept
{
    EntityKey key{{'k'}};
    usize digits = entity;
    for (usize i = KEY_DIGITS; i > 0; --i)
    {
        key[i] = static_cast<char>('0' + digits % DECIMAL);
        digits /= DECIMAL;
    }
    return key;
}

/// A row of knives that move along X.
class Stage final : public AuthoredWorldSource
{
public:
    [[nodiscard]] WorldDataStatus ReadPose(std::string_view entity, math::Affine3& outEntityToWorld) noexcept override
    {
        usize index = 0;
        for (const char digit : entity.substr(1))
        {
            index = index * DECIMAL + static_cast<usize>(digit - '0');
        }
        outEntityToWorld = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}},
                            {static_cast<float32>(Steps[index]), static_cast<float32>(index), 0}};
        return WorldDataStatus::Ready;
    }

    StaticArray<uint32, ENTITY_COUNT> Steps{};
};

/// Bytes that the host extracted for one version, reduced as the shader reduces them.
struct Digest final
{
    uint64 Version = 0;
    uint32 ActiveCount = 0;
    uint32 Hash = 0;
};

[[nodiscard]] Digest MakeDigest(const WorldDataRecords& source) noexcept
{
    constexpr uint32 INDEX_FACTOR = 0x9E3779B1;
    constexpr uint32 WORD_FACTOR = 0x85EBCA77;
    Digest digest{ .Version = source.Version, .ActiveCount = static_cast<uint32>(source.Members.GetSize()) };
    for (usize offset = 0; offset < source.Bytes.GetSize(); offset += sizeof(uint32))
    {
        uint32 word = 0;
        LUDUS_REQUIRE(TryReadLittleEndian({source.Bytes.GetDataOrNull() + offset, sizeof(uint32)}, word));
        const uint32 index = static_cast<uint32>(offset / sizeof(uint32));
        digest.Hash += (word ^ (index * INDEX_FACTOR)) * WORD_FACTOR;
    }
    return digest;
}

/// One dispatch whose digest the host still has to read.
struct Draw final
{
    rhi::BufferHandle Result;
    rhi::BindingSetHandle Bindings;
    rhi::ReadbackTicket Readback;
    Digest Expected;
    bool IsPending = false;
};

enum class Stages : uint8
{
    Device,
    Resources,
    Pipeline,
    Frames,
    Drain,
    Done,
};

class Fixture final
{
public:
    [[nodiscard]] bool Prepare() noexcept;
    void Tick() noexcept;
    void Stop(bool hasFailed, std::string_view reason) noexcept;
    [[nodiscard]] bool IsDone() const noexcept
    {
        return mStage == Stages::Done;
    }
    [[nodiscard]] bool HasFailed() const noexcept
    {
        return mHasFailed;
    }

    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;

private:
    [[nodiscard]] static bool isAccepted(RasterStatus status) noexcept
    {
        return status == RasterStatus::Ready || status == RasterStatus::Pending;
    }
    template <typename T>
    [[nodiscard]] bool isReady(T handle) noexcept;
    [[nodiscard]] static bool tryWriteWorld(usize deletedEntity, parsing::JsonDocument& outDocument) noexcept;
    [[nodiscard]] bool startRun(bool shouldUploadInFull) noexcept;
    [[nodiscard]] bool createResources() noexcept;
    [[nodiscard]] bool advanceWorld() noexcept;
    [[nodiscard]] bool selectViews() noexcept;
    [[nodiscard]] bool tryDraw() noexcept;
    [[nodiscard]] bool bindView(usize view) noexcept;
    [[nodiscard]] bool addPass(usize view) noexcept;
    /// Submit the prepared graph. Returns false on failure and keeps the graph while the device has no free frame.
    [[nodiscard]] bool trySubmit() noexcept;
    /// Compare finished digests. Returns false for a wrong digest.
    [[nodiscard]] bool checkDraws() noexcept;
    [[nodiscard]] bool finishRun() noexcept;

    Stages mStage = Stages::Device;
    bool mHasFailed = false;
    parsing::JsonDocument mSchema;
    parsing::JsonDocument mOriginal;
    parsing::JsonDocument mDeleted;
    Stage mWorld;
    WorldDataDeclaration mDeclaration;
    WorldDataSession mSession;
    WorldDataPublisher mPublisher;
    rhi::RasterShaderHandle mShader;
    rhi::BindingLayoutHandle mLayout;
    rhi::ComputePipelineHandle mPipeline;

    StaticArray<StaticArray<Draw, VIEW_COUNT>, FRAMES_IN_FLIGHT> mDraws{};
    usize mSlot = 0;
    rhi::OrderedGraph mGraph;
    bool mIsSelected = false; // The bindings of the next draw exist. They can still be pending.
    bool mHasGraph = false;
    StaticArray<rhi::GraphVersion, VIEW_COUNT> mRecords{};

    StaticArray<SnapshotOwner, VIEW_COUNT> mViews{};
    SnapshotOwner mCapture;
    /// Entry i belongs to version i + 1.
    Array<Digest> mHistory;
    uint64 mFrame = 0;
    uint64 mDrawCount = 0;
    bool mIsFull = false;
    uint64 mFullRunBytes = 0;
    uint32 mComparisons = 0;
    uint32 mDelayedDraws = 0;
};

Fixture gFixture;

#if defined(LUDUS_PLATFORM_WEB)
core::UniquePtr<ludus::platform::Window> gWindow;
// clang-format off
EM_JS(void, Report, (int32 hasFailed, uint32 comparisons, uint32 delayedDraws, float64 patchBytes, float64 fullBytes), {
    const node = document.querySelector('#status');
    node.dataset.comparisons = comparisons;
    node.dataset.delayedDraws = delayedDraws;
    node.dataset.patchBytes = patchBytes;
    node.dataset.fullBytes = fullBytes;
    node.dataset.state = hasFailed ? 'failed' : 'passed';
});
// clang-format on
#else
void Report(int32, uint32, uint32, float64, float64) noexcept {}
#endif

template <typename T>
bool Fixture::isReady(T handle) noexcept
{
    const RasterStatus status = rhi::GetStatus(Device, handle);
    if (isAccepted(status) == false)
    {
        Stop(true, "A resource failed");
    }
    return status == RasterStatus::Ready;
}

void Fixture::Stop(bool hasFailed, std::string_view reason) noexcept
{
    if (mStage == Stages::Done)
    {
        return;
    }
    mHasFailed = hasFailed;
    mStage = Stages::Done;
    const WorldDataPublicationCounters counters = mPublisher.GetCounters();
    LUDUS_LOG_INFO(LOG_PUBLICATION,
                   "World Data publication passed {}: {}; frame {}; {} digests compared",
                   hasFailed == false,
                   reason,
                   mFrame,
                   mComparisons);
    Report(hasFailed ? 1 : 0,
           mComparisons,
           mDelayedDraws,
           static_cast<float64>(counters.UploadBytes),
           static_cast<float64>(mFullRunBytes));
    mViews = {};
    mCapture.Reset();
    rhi::Shutdown();
#if defined(LUDUS_PLATFORM_WEB)
    emscripten_cancel_main_loop();
#endif
}

bool Fixture::tryWriteWorld(usize deletedEntity, parsing::JsonDocument& outDocument) noexcept
{
    constexpr std::string_view BEGIN = R"({"version":1,"schema":"stage","entities":[)";
    constexpr std::string_view ENTITY_BEGIN = R"({"id":")";
    constexpr std::string_view ENTITY_END = R"(","components":{"knife":{},"edge":{}}})";
    constexpr std::string_view END = "]}";
    Array<char> text;
    bool isComplete = true;
    const auto append = [&](std::string_view part) noexcept {
        for (const char character : part)
        {
            isComplete = isComplete == true && text.TryAdd(character) == true;
        }
    };
    append(BEGIN);
    for (usize entity = 0; entity < ENTITY_COUNT; ++entity)
    {
        if (entity == deletedEntity)
        {
            continue;
        }
        const EntityKey key = MakeKey(entity);
        append(entity == 0 ? "" : ",");
        append(ENTITY_BEGIN);
        append({key.GetData(), key.GetSize()});
        append(ENTITY_END);
    }
    append(END);
    parsing::ParseError error;
    return isComplete == true && outDocument.Read({text.GetData(), text.GetSize()}, error) == parsing::ParseStatus::Ok;
}

bool Fixture::Prepare() noexcept
{
    parsing::ParseError error;
    mDeclaration.Layout = {"Main/edges", KEY, STRIDE, ENTITY_COUNT, FIELDS};
    mDeclaration.Columns = COLUMNS;
    mDeclaration.Mappings = MAPPINGS;
    mDeclaration.Query.Capacity = ENTITY_COUNT;
    return mSchema.Read(SCHEMA, error) == parsing::ParseStatus::Ok && tryWriteWorld(ENTITY_COUNT, mOriginal) == true &&
           tryWriteWorld(DELETED_ENTITY, mDeleted) == true && mDeclaration.Query.Component.Set("knife") == true &&
           mDeclaration.Query.Tag.Set("edge") == true;
}

bool Fixture::startRun(bool shouldUploadInFull) noexcept
{
    // The records are 64 KiB. This distance joins neighbouring knives and leaves the rest alone.
    constexpr usize MERGE_BYTES = 1024;
    records::IdentityRecordError identityError;
    WorldDataError error;
    mIsFull = shouldUploadInFull;
    mFrame = 0;
    mHistory.Clear();
    mDrawCount = 0;
    mWorld.Steps = {};
    WorldDataPublisherDescription description{ .StreamCount = 1, .IsSceneInputRequired = {} };
    description.MergeBytes = MERGE_BYTES;
    description.ShouldUploadInFull = shouldUploadInFull;
    return mWorld.Bind(mOriginal.Root(), mSchema.Root(), identityError) == records::IdentityRecordStatus::Success &&
           mSession.Activate({&mDeclaration, 1}, mWorld, nullptr, error) == WorldDataStatus::Ready &&
           mPublisher.Initialize(Device, description) == RasterStatus::Ready;
}

bool Fixture::createResources() noexcept
{
    const StaticArray<uint8, DIGEST_BYTES> zero{};
    for (StaticArray<Draw, VIEW_COUNT>& frame : mDraws)
    {
        for (Draw& draw : frame)
        {
            if (isAccepted(rhi::CreateBuffer(Device,
                                             { .Role = rhi::BufferRole::Storage, .Size = DIGEST_BYTES },
                                             {zero.GetData(), zero.GetSize()},
                                             draw.Result)) == false)
            {
                return false;
            }
        }
    }
    const rhi::RasterShaderDescription shader = ludus::shaders::world_data_publication::Compute();
    return isAccepted(rhi::CreateRasterShader(Device, shader, mShader)) == true &&
           isAccepted(rhi::CreateBindingLayout(Device, shader.Bindings, mLayout)) == true;
}

bool Fixture::advanceWorld() noexcept
{
    ++mFrame;
    StaticArray<EntityKey, MOVES_PER_FRAME> keys{};
    StaticArray<WorldChange, MOVES_PER_FRAME + 1> changes{};
    usize changeCount = 0;
    for (EntityKey& key : keys)
    {
        // Knives in two neighbourhoods move, so an incremental upload has two parts.
        const usize base = changeCount % 2 == 0 ? mFrame : ENTITY_COUNT / 2 + mFrame;
        const usize entity = (base + changeCount) % ENTITY_COUNT;
        ++mWorld.Steps[entity];
        key = MakeKey(entity);
        changes[changeCount].Entity = {key.GetData(), key.GetSize()};
        ++changeCount;
    }
    const EntityKey deletedKey = MakeKey(DELETED_ENTITY);
    if (mFrame == DELETE_FRAME || mFrame == UNDO_FRAME)
    {
        records::IdentityRecordError error;
        const parsing::JsonDocument& document = mFrame == DELETE_FRAME ? mDeleted : mOriginal;
        if (mWorld.Bind(document.Root(), mSchema.Root(), error) != records::IdentityRecordStatus::Success)
        {
            return false;
        }
        changes[changeCount] =
        {
            .Entity = {deletedKey.GetData(), deletedKey.GetSize()},
            .Kind = WorldChangeKind::Structure,
        };
        ++changeCount;
    }
    if (mSession.Commit({changes.GetData(), changeCount}) != Progress::Ready ||
        mSession.Present(mFrame) != Progress::Ready)
    {
        return false;
    }
    const WorldDataRecords extracted = mSession.GetRecords(0);
    if (extracted.Version != mHistory.GetSize() + 1 || mHistory.TryAdd(MakeDigest(extracted)) == false)
    {
        return false;
    }
    const Progress submitted = mPublisher.Submit({ .Revision = mSession.GetRevision(), .Records = {&extracted, 1} });
    return submitted == Progress::Ready || submitted == Progress::Pending;
}

bool Fixture::bindView(usize view) noexcept
{
    Draw& draw = mDraws[mSlot][view];
    const WorldDataBufferView stream = mViews[view]->GetStream(0);
    draw.Expected = mHistory[stream.Version - 1];
    const StaticArray<rhi::RasterBindingResource, 2> resources{{
        { .Binding = slots::RECORDS, .Buffer = stream.Buffer, .Size = stream.ByteSize },
        { .Binding = slots::DIGEST, .Buffer = draw.Result, .Size = DIGEST_BYTES },
    }};
    return isAccepted(
        rhi::CreateBindingSet(Device, mLayout, {resources.GetData(), resources.GetSize()}, draw.Bindings));
}

bool Fixture::selectViews() noexcept
{
    const SnapshotOwner drawable = mPublisher.GetSnapshot();
    if (drawable.Get() == nullptr)
    {
        return true;
    }
    mViews[0] = drawable;
    ++mDrawCount;
    if (mDrawCount == CAPTURE_DRAW)
    {
        mCapture = drawable;
    }
    if (mDrawCount == DRAW_COUNT)
    {
        // Every buffer has been rewritten many times since the capture, except the one that it owns.
        mViews[1] = mCapture;
    }
    else if (mDrawCount % SECOND_VIEW_DRAWS == 0 || mViews[1].Get() == nullptr)
    {
        mViews[1] = drawable;
    }
    mIsSelected = true;
    return bindView(0) == true && bindView(1) == true;
}

bool Fixture::addPass(usize view) noexcept
{
    const Draw& draw = mDraws[mSlot][view];
    const WorldDataBufferView stream = mViews[view]->GetStream(0);
    rhi::GraphVersion previous;
    StaticArray<rhi::GraphUse, 2> uses{{
        { .Access = rhi::GraphAccessMode::StorageRead, .Visibility = rhi::RasterVisibility::Compute },
        { .Access = rhi::GraphAccessMode::StorageReadWrite, .Visibility = rhi::RasterVisibility::Compute },
    }};
    uses[0].Size = stream.ByteSize;
    uses[1].Size = DIGEST_BYTES;
    if (rhi::ImportGraphBuffer(Device, mGraph, draw.Result, previous) != RasterStatus::Ready ||
        rhi::NextGraphVersion(Device, mGraph, previous, uses[1].Resource) != RasterStatus::Ready)
    {
        return false;
    }
    // Both views can draw the same snapshot. A graph imports each buffer once.
    if (view != 0 && mViews[0].Get() == mViews[view].Get())
    {
        mRecords[view] = mRecords[0];
    }
    else if (rhi::ImportGraphBuffer(Device, mGraph, stream.Buffer, mRecords[view]) != RasterStatus::Ready)
    {
        return false;
    }
    uses[0].Resource = mRecords[view];
    const rhi::ComputeDispatch dispatch{ .Pipeline = mPipeline, .Bindings = draw.Bindings };
    rhi::GraphPassDescription pass;
    pass.Name = "digest World Data";
    pass.Dispatch = &dispatch;
    pass.Uses = uses.GetData();
    pass.UseCount = uses.GetSize();
    pass.SideEffect = true;
    return rhi::AddGraphPass(Device, mGraph, pass) == RasterStatus::Ready;
}

bool Fixture::tryDraw() noexcept
{
    // A browser validates bindings asynchronously. The views keep the snapshots that the bindings name meanwhile.
    for (const Draw& draw : mDraws[mSlot])
    {
        if (isReady(draw.Bindings) == false)
        {
            return true;
        }
    }
    if (rhi::CreateOrderedGraph(Device, mGraph) != RasterStatus::Ready)
    {
        return false;
    }
    mIsSelected = false;
    mHasGraph = true;
    mRecords = {};
    rhi::GraphReport report;
    return addPass(0) == true && addPass(1) == true &&
           rhi::CompileOrderedGraph(Device, mGraph, report) == RasterStatus::Ready && trySubmit() == true;
}

bool Fixture::trySubmit() noexcept
{
    rhi::SubmissionToken completion;
    const RasterStatus status = rhi::ExecuteOrderedGraph(Device, Surface, mGraph, completion);
    if (status == RasterStatus::NotReady)
    {
        return true;
    }
    mHasGraph = false;
    if (status != RasterStatus::Ready)
    {
        return false;
    }
    for (Draw& draw : mDraws[mSlot])
    {
        if (rhi::Destroy(Device, draw.Bindings) != RasterStatus::Ready ||
            rhi::RequestBufferReadback(Device, draw.Result, 0, DIGEST_BYTES, draw.Readback) != RasterStatus::Pending)
        {
            return false;
        }
        draw.IsPending = true;
    }
    mSlot = (mSlot + 1) % FRAMES_IN_FLIGHT;
    return true;
}

bool Fixture::checkDraws() noexcept
{
    for (StaticArray<Draw, VIEW_COUNT>& frame : mDraws)
    {
        for (Draw& draw : frame)
        {
            if (draw.IsPending == false)
            {
                continue;
            }
            StaticArray<uint8, DIGEST_BYTES> bytes{};
            const RasterStatus status = rhi::CopyReadback(Device, draw.Readback, bytes.GetData(), DIGEST_BYTES);
            if (status == RasterStatus::Pending)
            {
                continue;
            }
            StaticArray<uint32, DIGEST_WORDS> digest{};
            bool isRead = status == RasterStatus::Ready && rhi::Release(Device, draw.Readback) == RasterStatus::Ready;
            for (usize i = 0; i < DIGEST_WORDS; ++i)
            {
                isRead = isRead == true &&
                         TryReadLittleEndian({bytes.GetData() + i * sizeof(uint32), sizeof(uint32)}, digest[i]);
            }
            if (isRead == false || digest[0] != draw.Expected.ActiveCount || digest[1] != draw.Expected.Version ||
                digest[HASH_WORD] != draw.Expected.Hash)
            {
                LUDUS_LOG_ERROR(LOG_PUBLICATION,
                                "The GPU read version {} with {} rows. Expected version {} with {} rows",
                                digest[1],
                                digest[0],
                                draw.Expected.Version,
                                draw.Expected.ActiveCount);
                return false;
            }
            draw.IsPending = false;
            ++mComparisons;
        }
    }
    return true;
}

bool Fixture::finishRun() noexcept
{
    const WorldDataPublicationCounters counters = mPublisher.GetCounters();
    LUDUS_LOG_INFO(LOG_PUBLICATION,
                   "{} uploads: {} submissions, {} publications, {} coalesced, {} buffers",
                   mIsFull == true ? "Full" : "Partial",
                   counters.Submissions,
                   counters.Publications,
                   counters.Coalesced,
                   counters.CreatedBuffers);
    LUDUS_LOG_INFO(LOG_PUBLICATION,
                   "{} of {} full bytes in {} transfers; latency at most {} polls and {} ns, last {} ns",
                   counters.UploadBytes,
                   counters.FullBytes,
                   counters.Transfers,
                   counters.MaxLatencyPolls,
                   counters.MaxLatencyNanoseconds,
                   counters.LastLatencyNanoseconds);
    mCapture.Reset();
    // Every submission was published or replaced by a newer one, and the views saw regular progress.
    constexpr uint64 MIN_PUBLICATIONS = DRAW_COUNT / 8;
    if (counters.Failures != 0 || counters.Publications < MIN_PUBLICATIONS ||
        counters.Publications + counters.Coalesced != counters.Submissions)
    {
        return false;
    }
    if (mIsFull == true)
    {
        mFullRunBytes = counters.UploadBytes;
        return counters.PatchUploads == 0;
    }
    return counters.PatchUploads > counters.FullUploads && counters.UploadBytes * 2 < counters.FullBytes;
}

void Fixture::Tick() noexcept
{
    rhi::DeviceInfo info;
    const rhi::DeviceStatus device = rhi::GetDeviceInfo(Device, info);
    if (device == rhi::DeviceStatus::Pending || mStage == Stages::Done)
    {
        return;
    }
    if (device != rhi::DeviceStatus::Ready || rhi::PollLifetime(Device) != RasterStatus::Ready)
    {
        Stop(true, "The device failed");
        return;
    }
    if (mStage == Stages::Device)
    {
        constexpr uint32 TARGET_EXTENT = 16;
        if (createResources() == false || startRun(true) == false ||
            rhi::SetFrameTarget(Device, Surface, { .Width = TARGET_EXTENT, .Height = TARGET_EXTENT }) !=
                rhi::DeviceStatus::Ready)
        {
            Stop(true, "Preparation failed");
            return;
        }
        mStage = Stages::Resources;
    }
    if (mStage == Stages::Resources)
    {
        bool hasResults = true;
        for (const StaticArray<Draw, VIEW_COUNT>& frame : mDraws)
        {
            for (const Draw& draw : frame)
            {
                hasResults = hasResults == true && isReady(draw.Result) == true;
            }
        }
        if (hasResults == false || isReady(mShader) == false || isReady(mLayout) == false)
        {
            return;
        }
        if (isAccepted(rhi::CreateComputePipeline(Device, {mShader, mLayout}, mPipeline)) == false)
        {
            Stop(true, "The compute pipeline was rejected");
            return;
        }
        mStage = Stages::Pipeline;
    }
    if (mStage == Stages::Pipeline)
    {
        if (isReady(mPipeline) == false)
        {
            return;
        }
        mStage = Stages::Frames;
    }
    if (checkDraws() == false)
    {
        Stop(true, "A view drew a torn or stale version");
        return;
    }
    if (mHasGraph == true)
    {
        if (trySubmit() == false)
        {
            Stop(true, "The frame was rejected");
        }
        return;
    }
    if (mStage == Stages::Frames)
    {
        // The World keeps moving while the GPU is behind. Only the draw waits for a free frame.
        if (advanceWorld() == false || mPublisher.Advance() == Progress::Blocked)
        {
            Stop(true, "Publication failed");
            return;
        }
        const Draw& next = mDraws[mSlot][VIEW_COUNT - 1];
        const bool isFree = mDraws[mSlot][0].IsPending == false && next.IsPending == false;
        mDelayedDraws += isFree == true ? 0 : 1;
        const bool shouldSelect = isFree == true && mIsSelected == false && mDrawCount < DRAW_COUNT;
        if ((shouldSelect == true && selectViews() == false) || (mIsSelected == true && tryDraw() == false))
        {
            Stop(true, "The frame was rejected");
            return;
        }
        // The last draw reads the capture.
        if (mDrawCount == DRAW_COUNT && mIsSelected == false)
        {
            // The views are done. Their buffers can take the newest version.
            mViews = {};
            mStage = Stages::Drain;
        }
        return;
    }
    if (mStage != Stages::Drain)
    {
        return;
    }
    const Progress progress = mPublisher.Advance();
    for (const StaticArray<Draw, VIEW_COUNT>& frame : mDraws)
    {
        for (const Draw& draw : frame)
        {
            if (draw.IsPending == true)
            {
                return;
            }
        }
    }
    if (progress == Progress::Pending)
    {
        return;
    }
    if (progress != Progress::Ready || finishRun() == false)
    {
        Stop(true, "The counters do not match the run");
        return;
    }
    if (mIsFull == false)
    {
        Stop(false, "full and partial uploads match the extracted bytes");
        return;
    }
    if (startRun(false) == false)
    {
        Stop(true, "Preparation failed");
        return;
    }
    mStage = Stages::Frames;
}

void Tick() noexcept
{
    gFixture.Tick();
}
} // namespace

int main()
{
    (void)logging::LogSystem::Initialize({ .EnableFile = false, .Directory = {} });
    constexpr uint32 EXTENT = 16;
    rhi::WindowInfo window{ .Width = EXTENT, .Height = EXTENT };
#if defined(LUDUS_PLATFORM_WEB)
    ludus::platform::WindowManager manager;
    ludus::platform::WindowBase::CreateInfo create;
    create.Width = EXTENT;
    create.Height = EXTENT;
    create.CanvasSelector = "#canvas";
    create.CaptureBrowserInput = false;
    if (manager.Initialize({}) == false || manager.CreateWindow(create, gWindow) == false)
    {
        return 1;
    }
    window = gWindow->GetNativeWindowInfo();
#endif
    rhi::DeviceDescription description;
    description.Required.Compute = true;
    const rhi::DeviceStatus created = rhi::CreateDevice({}, window, description, gFixture.Device, gFixture.Surface);
    if (created == rhi::DeviceStatus::Unsupported)
    {
        constexpr int SKIPPED = 77;
        LUDUS_LOG_WARN(LOG_PUBLICATION, "[capability-unavailable:compute-storage] No device admits compute storage");
        (void)logging::LogSystem::Shutdown();
        return SKIPPED;
    }
    if ((created != rhi::DeviceStatus::Ready && created != rhi::DeviceStatus::Pending) || gFixture.Prepare() == false)
    {
        return 1;
    }
#if defined(LUDUS_PLATFORM_WEB)
    emscripten_set_main_loop(Tick, 0, 1);
#else
    constexpr uint64 TIMEOUT_SECONDS = 45;
    const uint64 started = time::NowTicks();
    while (gFixture.IsDone() == false)
    {
        Tick();
        threading::SleepFor(time::Milliseconds(1));
        if (time::NowTicks() - started > TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND)
        {
            gFixture.Stop(true, "The run did not finish in time");
        }
    }
#endif
    (void)logging::LogSystem::Shutdown();
    return gFixture.HasFailed() == true ? 1 : 0;
}
