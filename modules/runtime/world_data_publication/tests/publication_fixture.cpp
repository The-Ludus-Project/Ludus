#include "publication_fixture.hpp"

#include "internal/lifecycle.h"
#include "reference_raster.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/graphics/rhi/graph.h>

#include <catch2/catch_test_macros.hpp>

#include <cstring>

namespace ludus::graphics::rhi::backend
{
extern foundation::uint32 PendingToken;
extern StartupError ImmediateError;
extern FrameStatus NextFrame;
extern Backend ActiveKind;
extern bool IsSelectionSupported;
} // namespace ludus::graphics::rhi::backend

namespace ludus::runtime::world_data::tests
{
namespace
{
constexpr usize UPLOADS = 0;
constexpr usize READBACKS = 1;
constexpr usize OUTPUT_BYTES = 16;
constexpr render_script_staging::WorldRecordKey ROW_KEY{content::render_graph_format::ShaderTarget::Spirv, {{1}}};

[[nodiscard]] uint32 MakeWord(const SequenceRow& row, usize word)
{
    constexpr uint32 ENTITY_FACTOR = 0x9E3779B1;
    constexpr uint32 VALUE_FACTOR = 0x85EBCA77;
    constexpr uint32 WORD_FACTOR = 0xC2B2AE3D;
    return row.Entity * ENTITY_FACTOR ^ row.Value * VALUE_FACTOR ^ (static_cast<uint32>(word) + 1) * WORD_FACTOR;
}

[[nodiscard]] uint32 ReadWord(const Array<uint8>& bytes, usize word)
{
    uint32 value = 0;
    REQUIRE(foundation::TryReadLittleEndian({bytes.GetData() + word * sizeof(uint32), sizeof(uint32)}, value) == true);
    return value;
}
} // namespace

ReferenceDevice::ReferenceDevice(const rhi::StorageLimits& storage)
{
    rhi::Shutdown();
    rhi::reference::Reset();
    rhi::backend::ImmediateError = rhi::StartupError::None;
    rhi::backend::NextFrame = rhi::FrameStatus::Ready;
    rhi::backend::ActiveKind = rhi::Backend::WebGPU;
    rhi::backend::IsSelectionSupported = true;
    rhi::DeviceDescription description;
    description.Storage = storage;
    description.Required.Compute = true;
    REQUIRE(rhi::CreateDevice({}, {}, description, Device, Surface) == rhi::DeviceStatus::Pending);
    rhi::internal::Complete(rhi::backend::PendingToken, rhi::StartupError::None, {4096, 16384});
    rhi::DeviceInfo info;
    REQUIRE(rhi::GetDeviceInfo(Device, info) == rhi::DeviceStatus::Ready);
}

ReferenceDevice::~ReferenceDevice() noexcept
{
    rhi::Shutdown();
}

void ReferenceDevice::CompleteTransfers() noexcept
{
    for (usize slot = 0; slot < rhi::internal::LIFETIME_TRANSFERS; ++slot)
    {
        CompleteTransfer(slot, RasterStatus::Ready);
    }
}

void ReferenceDevice::CompleteTransfer(usize slot, RasterStatus status) noexcept
{
    if (rhi::reference::TransferOccupied[UPLOADS][slot] == true)
    {
        rhi::reference::Transfers[UPLOADS][slot] = status;
    }
}

usize ReferenceDevice::GetPendingTransferCount() noexcept
{
    usize count = 0;
    for (usize slot = 0; slot < rhi::internal::LIFETIME_TRANSFERS; ++slot)
    {
        count += rhi::reference::TransferOccupied[UPLOADS][slot] == true &&
                         rhi::reference::Transfers[UPLOADS][slot] == RasterStatus::Pending
                     ? 1
                     : 0;
    }
    return count;
}

void ReferenceDevice::CompleteFrames() noexcept
{
    rhi::reference::Completed = rhi::reference::Submitted;
}

void ReferenceDevice::CompleteAll() noexcept
{
    CompleteTransfers();
    CompleteFrames();
}

void ReferenceDevice::Lose() noexcept
{
    rhi::internal::Fail(rhi::backend::PendingToken, rhi::StartupError::DeviceLost);
}

Array<uint8> ReadBuffer(rhi::DeviceHandle device, rhi::BufferHandle buffer, usize size)
{
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(size) == true);
    rhi::LifetimeCapabilities limits;
    REQUIRE(rhi::GetLifetimeCapabilities(device, limits) == RasterStatus::Ready);
    for (usize offset = 0; offset < size; offset += limits.TransferBytes)
    {
        const usize count = size - offset < limits.TransferBytes ? size - offset : limits.TransferBytes;
        rhi::ReadbackTicket ticket;
        REQUIRE(rhi::RequestBufferReadback(device, buffer, offset, count, ticket) == RasterStatus::Pending);
        for (usize slot = 0; slot < rhi::internal::LIFETIME_TRANSFERS; ++slot)
        {
            if (rhi::reference::TransferOccupied[READBACKS][slot] == true)
            {
                rhi::reference::Transfers[READBACKS][slot] = RasterStatus::Ready;
            }
        }
        REQUIRE(rhi::GetStatus(device, ticket) == RasterStatus::Ready);
        REQUIRE(rhi::CopyReadback(device, ticket, bytes.GetData() + offset, count) == RasterStatus::Ready);
        REQUIRE(rhi::Release(device, ticket) == RasterStatus::Ready);
    }
    return bytes;
}

BufferReader::BufferReader(const ReferenceDevice& device) : mDevice(&device)
{
    const StaticArray<uint8, OUTPUT_BYTES> zero{};
    REQUIRE(rhi::CreateBuffer(device.Device,
                              {rhi::BufferRole::Storage, OUTPUT_BYTES},
                              {zero.GetData(), zero.GetSize()},
                              mOutput) == RasterStatus::Ready);
    const StaticArray<rhi::RasterBinding, 2> bindings{{
        {0, rhi::RasterBindingKind::StorageRead, rhi::RasterVisibility::Compute, sizeof(uint32)},
        {1, rhi::RasterBindingKind::StorageReadWrite, rhi::RasterVisibility::Compute, sizeof(uint32)},
    }};
    rhi::RasterShaderDescription description;
    description.Artifact.Stage = rhi::ShaderStage::Compute;
    description.Artifact.Wgsl = "reference compute metadata";
    description.Artifact.WgslEntry = "ComputeMain";
    description.Bindings = {bindings.GetData(), bindings.GetSize()};
    REQUIRE(rhi::CreateRasterShader(device.Device, description, mShader) == RasterStatus::Ready);
    REQUIRE(rhi::CreateBindingLayout(device.Device, description.Bindings, mLayout) == RasterStatus::Ready);
    REQUIRE(rhi::CreateComputePipeline(device.Device, {mShader, mLayout}, mPipeline) == RasterStatus::Ready);
}

rhi::BindingSetHandle BufferReader::Bind(const WorldDataBufferView& view)
{
    const StaticArray<rhi::RasterBindingResource, 2> resources{{
        { .Binding = 0, .Buffer = view.Buffer, .Size = view.ByteSize },
        { .Binding = 1, .Buffer = mOutput, .Size = OUTPUT_BYTES },
    }};
    rhi::BindingSetHandle set;
    REQUIRE(rhi::CreateBindingSet(mDevice->Device, mLayout, {resources.GetData(), resources.GetSize()}, set) ==
            RasterStatus::Ready);
    return set;
}

void BufferReader::Submit(const WorldDataBufferView& view)
{
    const rhi::DeviceHandle device = mDevice->Device;
    rhi::BindingSetHandle set = Bind(view);
    rhi::OrderedGraph graph;
    rhi::GraphVersion records;
    rhi::GraphVersion input;
    rhi::GraphVersion output;
    REQUIRE(rhi::CreateOrderedGraph(device, graph) == RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, view.Buffer, records) == RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, mOutput, input) == RasterStatus::Ready);
    REQUIRE(rhi::NextGraphVersion(device, graph, input, output) == RasterStatus::Ready);
    const StaticArray<rhi::GraphUse, 2> uses{{
        {records, rhi::GraphAccessMode::StorageRead, 0, view.ByteSize, rhi::RasterVisibility::Compute},
        {output, rhi::GraphAccessMode::StorageReadWrite, 0, OUTPUT_BYTES, rhi::RasterVisibility::Compute},
    }};
    const rhi::ComputeDispatch dispatch{mPipeline, set};
    rhi::GraphPassDescription pass;
    pass.Name = "read World Data";
    pass.Dispatch = &dispatch;
    pass.Uses = uses.GetData();
    pass.UseCount = uses.GetSize();
    pass.SideEffect = true;
    REQUIRE(rhi::AddGraphPass(device, graph, pass) == RasterStatus::Ready);
    rhi::GraphReport report;
    REQUIRE(rhi::CompileOrderedGraph(device, graph, report) == RasterStatus::Ready);
    rhi::SubmissionToken token;
    REQUIRE(rhi::ExecuteOrderedGraph(device, mDevice->Surface, graph, token) == RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, set) == RasterStatus::Ready);
}

RecordSequence::RecordSequence(usize capacity, uint64 activation) : Activation(activation), mCapacity(capacity) {}

void RecordSequence::SetCount(usize count)
{
    const usize previous = Rows.GetSize();
    REQUIRE(Rows.TryResize(count) == true);
    for (usize i = previous; i < count; ++i)
    {
        const uint32 entity = i == 0 ? 0 : Rows[i - 1].Entity + 2;
        Rows[i] = { .Entity = entity, .Value = mNextValue++ };
    }
}

void RecordSequence::Move(std::initializer_list<usize> rows)
{
    for (const usize row : rows)
    {
        REQUIRE(row < Rows.GetSize());
        Rows[row].Value = mNextValue++;
    }
    Publish();
}

void RecordSequence::Publish()
{
    constexpr usize DIGIT_COUNT = 10;
    constexpr uint32 DECIMAL = 10;
    constexpr usize ROW_WORDS = ROW_STRIDE / sizeof(uint32);
    Version version;
    REQUIRE(version.Bytes.TryResize(Rows.GetSize() * ROW_STRIDE) == true);
    REQUIRE(version.Members.TryResize(Rows.GetSize()) == true);
    const Version* previousOrNull = mVersions.IsEmpty() == true ? nullptr : &mVersions[mVersions.GetSize() - 1];
    version.IsRemapped = previousOrNull == nullptr || previousOrNull->Members.GetSize() != Rows.GetSize();
    for (usize row = 0; row < Rows.GetSize(); ++row)
    {
        uint8* bytes = version.Bytes.GetData() + row * ROW_STRIDE;
        for (usize word = 0; word < ROW_WORDS; ++word)
        {
            REQUIRE(foundation::TryWriteLittleEndian(MakeWord(Rows[row], word),
                                                     {bytes + word * sizeof(uint32), sizeof(uint32)}) == true);
        }
        StaticArray<char, DIGIT_COUNT + 1> key{{'e'}};
        uint32 digits = Rows[row].Entity;
        for (usize digit = DIGIT_COUNT; digit > 0; --digit)
        {
            key[digit] = static_cast<char>('0' + digits % DECIMAL);
            digits /= DECIMAL;
        }
        REQUIRE(version.Members[row].Key.Set({key.GetData(), key.GetSize()}) == true);
        const bool isOld = previousOrNull != nullptr && row < previousOrNull->Members.GetSize();
        version.IsRemapped =
            version.IsRemapped == true || previousOrNull->Members[row].Key.View() != version.Members[row].Key.View();
        if (isOld == true && std::memcmp(previousOrNull->Bytes.GetData() + row * ROW_STRIDE, bytes, ROW_STRIDE) == 0)
        {
            continue;
        }
        const usize rangeCount = version.ChangedRows.GetSize();
        if (rangeCount != 0 &&
            version.ChangedRows[rangeCount - 1].First + version.ChangedRows[rangeCount - 1].Count == row)
        {
            ++version.ChangedRows[rangeCount - 1].Count;
            continue;
        }
        REQUIRE(version.ChangedRows.TryAdd({ .First = row, .Count = 1 }) == true);
    }
    if (previousOrNull != nullptr && version.IsRemapped == false && version.ChangedRows.IsEmpty() == true)
    {
        return;
    }
    REQUIRE(mVersions.TryAdd(foundation::Move(version)) == true);
}

// The interval is ordered.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
WorldDataRecords RecordSequence::GetRecords(uint64 firstRevision, uint64 lastRevision) const
{
    WorldDataRecords records;
    if (mVersions.IsEmpty() == true)
    {
        return records;
    }
    const Version& version = mVersions[mVersions.GetSize() - 1];
    records.Version = mVersions.GetSize();
    records.Activation = Activation;
    records.FirstRevision = firstRevision;
    records.LastRevision = lastRevision;
    records.LayoutKey = ROW_KEY;
    records.Stride = ROW_STRIDE;
    records.Capacity = mCapacity;
    records.Bytes = version.Bytes;
    records.Members = version.Members;
    records.ChangedRows = version.ChangedRows;
    records.IsRemapped = version.IsRemapped;
    return records;
}

uint64 RecordSequence::GetVersion() const noexcept
{
    return mVersions.GetSize();
}

void RecordSequence::RequireVersion(rhi::DeviceHandle device, const WorldDataBufferView& view) const
{
    REQUIRE(view.Version != 0);
    REQUIRE(view.Version <= mVersions.GetSize());
    REQUIRE(view.Activation == Activation);
    const Version& version = mVersions[view.Version - 1];
    const usize active = version.Members.GetSize();
    REQUIRE(view.ActiveCount == active);
    REQUIRE(view.Members.GetSize() == active);
    REQUIRE(view.Capacity == mCapacity);
    REQUIRE(view.Stride == ROW_STRIDE);
    REQUIRE(view.ByteSize >= HEADER_BYTES + active * ROW_STRIDE);
    const Array<uint8> bytes = ReadBuffer(device, view.Buffer, HEADER_BYTES + active * ROW_STRIDE);
    constexpr usize REVISION_LOW_WORD = 2;
    constexpr usize REVISION_HIGH_WORD = 3;
    REQUIRE(ReadWord(bytes, 0) == active);
    REQUIRE(ReadWord(bytes, 1) == mCapacity);
    REQUIRE(ReadWord(bytes, REVISION_LOW_WORD) == view.Version);
    REQUIRE(ReadWord(bytes, REVISION_HIGH_WORD) == 0);
    usize staleRow = active;
    for (usize row = 0; row < active && staleRow == active; ++row)
    {
        const usize offset = row * ROW_STRIDE;
        const bool isSame =
            std::memcmp(bytes.GetData() + HEADER_BYTES + offset, version.Bytes.GetData() + offset, ROW_STRIDE) == 0 &&
            view.Members[row].Key.View() == version.Members[row].Key.View();
        staleRow = isSame == true ? active : row;
    }
    INFO("version " << view.Version << ", first torn or stale row " << staleRow);
    REQUIRE(staleRow == active);
}

PublicationLoop::PublicationLoop(const ReferenceDevice& device, const WorldDataPublisherDescription& description)
    : Device(&device)
{
    WorldDataPublisherDescription accepted = description;
    if (accepted.StreamCount == 0)
    {
        accepted = MakeDescription();
    }
    REQUIRE(Publisher.Initialize(device.Device, accepted) == RasterStatus::Ready);
}

Progress PublicationLoop::Submit()
{
    ++Revision;
    const WorldDataRecords records = Sequence.GetRecords(Revision, Revision);
    return Publisher.Submit({ .Revision = Revision, .Records = {&records, 1} });
}

Progress PublicationLoop::Advance()
{
    return Publisher.Advance();
}

void PublicationLoop::Publish()
{
    constexpr usize POLL_LIMIT = 64;
    REQUIRE(Submit() != Progress::Denied);
    Progress progress = Advance();
    for (usize i = 0; i < POLL_LIMIT && progress == Progress::Pending; ++i)
    {
        ReferenceDevice::CompleteAll();
        progress = Advance();
    }
    REQUIRE(progress == Progress::Ready);
    RequireDrawable(Sequence.GetVersion());
    REQUIRE(Publisher.GetRepresentedRevision() == Revision);
}

void PublicationLoop::RequireDrawable(uint64 version) const
{
    const SnapshotOwner snapshot = Publisher.GetSnapshot();
    REQUIRE(snapshot.Get() != nullptr);
    REQUIRE(snapshot->GetStream(0).Version == version);
    Sequence.RequireVersion(Device->Device, snapshot->GetStream(0));
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
WorldSceneInputVersion MakeSceneInput(uint64 version, uint64 firstRevision, uint64 lastRevision)
{
    WorldSceneInputVersion input;
    input.Version = version;
    input.FirstRevision = firstRevision;
    input.LastRevision = lastRevision;
    return input;
}

WorldDataPublisherDescription MakeDescription()
{
    return { .StreamCount = 1, .IsSceneInputRequired = {} };
}
} // namespace ludus::runtime::world_data::tests
