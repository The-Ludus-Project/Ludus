#include "publication_fixture.hpp"

#include "reference_raster.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>

#include <ludus/graphics/renderer/external_input.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::runtime::world_data;
using namespace ludus::runtime::world_data::tests;

namespace
{
namespace renderer = ludus::graphics::renderer;
constexpr usize ROW_COUNT = 20;

/// Publish a first version, then hold a second one that is not uploaded yet.
void StartSecondVersion(PublicationLoop& inoutLoop)
{
    inoutLoop.Sequence.SetCount(ROW_COUNT);
    inoutLoop.Sequence.Publish();
    inoutLoop.Publish();
    inoutLoop.Sequence.Move({1});
    inoutLoop.Publish();
    // Two buffers exist, so the next version is a transfer and not a new buffer.
    inoutLoop.Sequence.Move({2});
    REQUIRE(inoutLoop.Submit() == Progress::Pending);
}

// Simulate a producer whose storage still awaits backend validation.
struct PendingSnapshot final : renderer::RenderGraphExternalInputSnapshot
{
    renderer::RenderGraphExternalInputView View;

    [[nodiscard]] renderer::RenderGraphExternalInputView GetExternalInput(usize) const noexcept override
    {
        return View;
    }
    ~PendingSnapshot() noexcept
    {
        static_cast<void>(rhi::Destroy(View.Device, View.Buffer));
    }
};

class CountedResource final : public WorldSceneInputResource
{
public:
    explicit CountedResource(usize& inoutLiveCount) noexcept : mLiveCount(&inoutLiveCount)
    {
        ++*mLiveCount;
    }
    ~CountedResource() noexcept
    {
        --*mLiveCount;
    }
    CountedResource(const CountedResource&) = delete;
    CountedResource& operator=(const CountedResource&) = delete;

private:
    usize* mLiveCount;
};
} // namespace

TEST_CASE("A failed transfer keeps the drawable view, and Retry or a newer edit replaces it")
{
    const ReferenceDevice device;
    PublicationLoop loop(device);
    StartSecondVersion(loop);
    REQUIRE(loop.Advance() == Progress::Pending);
    REQUIRE(ReferenceDevice::GetPendingTransferCount() == 1);
    for (usize slot = 0; slot < rhi::internal::LIFETIME_TRANSFERS; ++slot)
    {
        ReferenceDevice::CompleteTransfer(slot, RasterStatus::Failed);
    }
    REQUIRE(loop.Advance() == Progress::Blocked);
    const WorldDataPublicationStatus status = loop.Publisher.GetStatus();
    REQUIRE(status.Cause == WorldDataPublicationCause::Transfer);
    REQUIRE(status.Stream == 0);
    REQUIRE(status.Message.empty() == false);
    loop.RequireDrawable(2);
    // Unchanged inputs do not repeat the failure.
    REQUIRE(loop.Submit() == Progress::Blocked);
    REQUIRE(loop.Advance() == Progress::Blocked);
    REQUIRE(loop.Publisher.GetCounters().Failures == 1);

    SECTION("Retry")
    {
        REQUIRE(loop.Publisher.Retry() == Progress::Pending);
        loop.Publish();
        REQUIRE(loop.Publisher.Retry() == Progress::Ready);
    }
    SECTION("A newer edit")
    {
        loop.Sequence.Move({3});
        loop.Publish();
    }
    SECTION("An edit that returns to the drawable version is not possible, so Cancel returns to it")
    {
        loop.Publisher.Cancel();
        REQUIRE(loop.Publisher.GetStatus().State == Progress::Ready);
        loop.RequireDrawable(2);
        loop.Publish();
    }
    REQUIRE(loop.Publisher.GetCounters().Failures == 1);
}

TEST_CASE("Cancel ignores late completions and the cancelled buffer recovers every missed row")
{
    const ReferenceDevice device;
    WorldDataPublisherDescription description = MakeDescription();
    description.MergeBytes = 0;
    description.BackingsPerStream = MIN_BACKINGS_PER_STREAM;
    PublicationLoop loop(device, description);
    StartSecondVersion(loop);
    REQUIRE(loop.Advance() == Progress::Pending);
    const uint64 cancelled = loop.Publisher.GetPreparation().Id;
    REQUIRE(cancelled != 0);
    loop.Publisher.Cancel();
    REQUIRE(loop.Publisher.GetPreparation().Id == 0);
    loop.RequireDrawable(2);

    // The accepted write still runs. The device refuses the buffer until it completes.
    loop.Sequence.Move({5});
    REQUIRE(loop.Submit() == Progress::Pending);
    REQUIRE(loop.Advance() == Progress::Pending);
    REQUIRE(loop.Publisher.GetStatus().Wait == WorldDataPublicationWait::Backings);
    ReferenceDevice::CompleteTransfers();
    REQUIRE(loop.Publisher.CompleteSceneInput(cancelled, WorldSceneInput::Light, MakeSceneInput(1, 1, 100)) ==
            Progress::Stale);
    REQUIRE(loop.Publisher.FailSceneInput(cancelled, WorldSceneInput::Light) == Progress::Stale);
    loop.RequireDrawable(2);
    // Version 4 also writes the rows of versions 2 and 3, because the cancelled patch may be incomplete.
    const WorldDataPublicationCounters before = loop.Publisher.GetCounters();
    loop.Publish();
    REQUIRE(loop.Publisher.GetCounters().UploadBytes - before.UploadBytes == HEADER_BYTES + 3 * ROW_STRIDE);
    REQUIRE(loop.Publisher.GetCounters().Cancellations == 1);
}

TEST_CASE("Other users of the upload ring delay a publication without losing it")
{
    const ReferenceDevice device;
    PublicationLoop loop(device);
    StartSecondVersion(loop);
    // Four foreign transfers fill the ring.
    constexpr usize FOREIGN_BYTES = 16;
    StaticArray<rhi::BufferHandle, rhi::internal::LIFETIME_TRANSFERS> buffers{};
    StaticArray<rhi::TransferTicket, rhi::internal::LIFETIME_TRANSFERS> tickets{};
    const StaticArray<uint8, FOREIGN_BYTES> bytes{};
    for (usize i = 0; i < buffers.GetSize(); ++i)
    {
        REQUIRE(rhi::CreateBuffer(device.Device,
                                  {rhi::BufferRole::Storage, FOREIGN_BYTES},
                                  {bytes.GetData(), FOREIGN_BYTES},
                                  buffers[i]) == RasterStatus::Ready);
        REQUIRE(rhi::RequestBufferUpdate(device.Device, buffers[i], 0, bytes.GetData(), FOREIGN_BYTES, tickets[i]) ==
                RasterStatus::Pending);
    }
    constexpr usize POLL_COUNT = 3;
    for (usize i = 0; i < POLL_COUNT; ++i)
    {
        REQUIRE(loop.Advance() == Progress::Pending);
        REQUIRE(loop.Publisher.GetStatus().Wait == WorldDataPublicationWait::TransferSlots);
    }
    REQUIRE(loop.Publisher.GetCounters().TransferSlotWaits == POLL_COUNT);
    loop.RequireDrawable(2);
    ReferenceDevice::CompleteTransfers();
    for (rhi::TransferTicket& ticket : tickets)
    {
        REQUIRE(rhi::Release(device.Device, ticket) == RasterStatus::Ready);
    }
    REQUIRE(loop.Advance() == Progress::Pending);
    REQUIRE(loop.Publisher.GetStatus().Wait == WorldDataPublicationWait::Transfers);
    ReferenceDevice::CompleteTransfers();
    REQUIRE(loop.Advance() == Progress::Ready);
    loop.RequireDrawable(3);
}

TEST_CASE("Captures that pin every buffer pause publication until one is released")
{
    const ReferenceDevice device;
    PublicationLoop loop(device);
    loop.Sequence.SetCount(ROW_COUNT);
    loop.Sequence.Publish();
    loop.Publish();
    SnapshotOwner first = loop.Publisher.GetSnapshot();
    loop.Sequence.Move({1});
    loop.Publish();
    const SnapshotOwner second = loop.Publisher.GetSnapshot();
    loop.Sequence.Move({2});
    loop.Publish();
    loop.Sequence.Move({3});
    REQUIRE(loop.Submit() == Progress::Pending);
    constexpr usize POLL_COUNT = 4;
    for (usize i = 0; i < POLL_COUNT; ++i)
    {
        ReferenceDevice::CompleteAll();
        REQUIRE(loop.Advance() == Progress::Pending);
        REQUIRE(loop.Publisher.GetStatus().Wait == WorldDataPublicationWait::Backings);
    }
    REQUIRE(loop.Publisher.GetCounters().CreatedBuffers == DEFAULT_BACKINGS_PER_STREAM);
    loop.Sequence.RequireVersion(device.Device, first->GetStream(0));
    loop.Sequence.RequireVersion(device.Device, second->GetStream(0));
    first.Reset();
    loop.Publish();
    loop.Sequence.RequireVersion(device.Device, second->GetStream(0));
}

TEST_CASE("Records beyond the budget, the storage range or their capacity are refused whole")
{
    const ReferenceDevice device;
    WorldDataPublisherDescription description = MakeDescription();
    constexpr usize BUDGET_ROWS = 64;
    description.MaxBufferBytes = 2 * (HEADER_BYTES + BUDGET_ROWS * ROW_STRIDE);
    PublicationLoop loop(device, description);
    loop.Sequence.SetCount(BUDGET_ROWS);
    loop.Sequence.Publish();
    loop.Publish();
    loop.Sequence.Move({1});
    loop.Publish();
    REQUIRE(loop.Publisher.GetResidentBytes() == description.MaxBufferBytes);
    loop.Sequence.SetCount(BUDGET_ROWS + 1);
    loop.Sequence.Publish();
    REQUIRE(loop.Submit() == Progress::Pending);
    REQUIRE(loop.Advance() == Progress::Blocked);
    WorldDataPublicationStatus status = loop.Publisher.GetStatus();
    REQUIRE(status.Cause == WorldDataPublicationCause::Budget);
    REQUIRE(status.AllowedBytes == description.MaxBufferBytes);
    REQUIRE(status.RequiredBytes > description.MaxBufferBytes);
    loop.RequireDrawable(2);
    REQUIRE(loop.Publisher.GetResidentBytes() <= description.MaxBufferBytes);
    // A narrower selection fits again.
    loop.Sequence.SetCount(BUDGET_ROWS);
    loop.Sequence.Publish();
    loop.Publish();

    // Rows beyond the declared capacity.
    ++loop.Revision;
    WorldDataRecords records = loop.Sequence.GetRecords(loop.Revision, loop.Revision);
    records.Version += 1;
    records.Capacity = BUDGET_ROWS - 1;
    REQUIRE(loop.Publisher.Submit({ .Revision = loop.Revision, .Records = {&records, 1} }) == Progress::Blocked);
    REQUIRE(loop.Publisher.GetStatus().Cause == WorldDataPublicationCause::InvalidRecords);
    REQUIRE(loop.Publisher.Retry() == Progress::Blocked);
    REQUIRE(loop.Advance() == Progress::Blocked);
    loop.RequireDrawable(4);
    loop.Publish();
}

TEST_CASE("Exhausted device memory blocks with a repair and Retry publishes after it is freed")
{
    const ReferenceDevice device;
    PublicationLoop loop(device);
    loop.Sequence.SetCount(ROW_COUNT);
    loop.Sequence.Publish();
    loop.Publish();
    loop.Sequence.Move({1});
    REQUIRE(loop.Submit() == Progress::Pending);
    rhi::reference::Next = RasterStatus::OutOfMemory;
    REQUIRE(loop.Advance() == Progress::Blocked);
    REQUIRE(loop.Publisher.GetStatus().Cause == WorldDataPublicationCause::DeviceMemory);
    REQUIRE(loop.Publisher.GetStatus().RequiredBytes != 0);
    rhi::reference::Next = RasterStatus::Ready;
    loop.RequireDrawable(1);
    REQUIRE(loop.Publisher.Retry() == Progress::Pending);
    REQUIRE(loop.Advance() == Progress::Ready);
    loop.RequireDrawable(2);
}

TEST_CASE("A failed preparation reports its cause except while a replacement waits for records")
{
    const ReferenceDevice device;
    PublicationLoop loop(device);
    loop.Sequence.SetCount(ROW_COUNT);
    loop.Sequence.Publish();
    loop.Publish();
    loop.Sequence.Move({1});
    REQUIRE(loop.Submit() == Progress::Pending);
    rhi::reference::Next = RasterStatus::OutOfMemory;
    REQUIRE(loop.Advance() == Progress::Blocked);
    rhi::reference::Next = RasterStatus::Ready;
    const uint64 failedRevision = loop.Revision;

    // The extraction job for the next revision is still running, so the stream represents only the failed one.
    const uint64 nextRevision = failedRevision + 1;
    const WorldDataRecords late = loop.Sequence.GetRecords(failedRevision, failedRevision);
    const auto requireWaiting = [&](Progress progress) {
        REQUIRE(progress == Progress::Pending);
        const WorldDataPublicationStatus status = loop.Publisher.GetStatus();
        REQUIRE(status.State == Progress::Pending);
        REQUIRE(status.Wait == WorldDataPublicationWait::Records);
        REQUIRE(status.Cause == WorldDataPublicationCause::None);
    };
    requireWaiting(loop.Publisher.Submit({ .Revision = nextRevision, .Records = {&late, 1} }));
    requireWaiting(loop.Advance());
    requireWaiting(loop.Advance());
    loop.RequireDrawable(1);

    // The job found no change, so the replacement is the failed preparation again.
    const WorldDataRecords unchanged = loop.Sequence.GetRecords(failedRevision, nextRevision);
    const auto requireFailure = [&](Progress progress) {
        REQUIRE(progress == Progress::Blocked);
        const WorldDataPublicationStatus status = loop.Publisher.GetStatus();
        REQUIRE(status.State == Progress::Blocked);
        REQUIRE(status.Cause == WorldDataPublicationCause::DeviceMemory);
        REQUIRE(status.RequiredBytes != 0);
        REQUIRE(status.Message.empty() == false);
    };
    requireFailure(loop.Publisher.Submit({ .Revision = nextRevision, .Records = {&unchanged, 1} }));
    requireFailure(loop.Advance());
    REQUIRE(loop.Publisher.Retry() == Progress::Pending);
    REQUIRE(loop.Advance() == Progress::Ready);
    loop.RequireDrawable(2);
}

TEST_CASE("A lost device ends its snapshots, and a new device receives the newest records in full")
{
    SnapshotOwner lost;
    RecordSequence sequence;
    WorldDataPublisher publisher;
    uint64 revision = 0;
    {
        const ReferenceDevice device;
        REQUIRE(publisher.Initialize(device.Device, MakeDescription()) == RasterStatus::Ready);
        sequence.SetCount(ROW_COUNT);
        constexpr usize VERSION_COUNT = 3;
        for (usize i = 0; i < VERSION_COUNT; ++i)
        {
            sequence.Move({i});
            ++revision;
            const WorldDataRecords records = sequence.GetRecords(revision, revision);
            REQUIRE(publisher.Submit({ .Revision = revision, .Records = {&records, 1} }) == Progress::Pending);
            (void)publisher.Advance();
        }
        // A transfer is in flight.
        REQUIRE(publisher.GetStatus().Wait == WorldDataPublicationWait::Transfers);
        lost = publisher.GetSnapshot();
        REQUIRE(publisher.Restore(device.Device) == RasterStatus::InvalidState);
        ReferenceDevice::Lose();
        REQUIRE(publisher.Advance() == Progress::Blocked);
        REQUIRE(publisher.GetStatus().Cause == WorldDataPublicationCause::DeviceLost);
        REQUIRE(publisher.GetSnapshot().Get() == nullptr);
        REQUIRE(publisher.GetRepresentedRevision() == 0);
        REQUIRE(publisher.GetResidentBytes() == 0);
        const WorldDataRecords records = sequence.GetRecords(revision, revision);
        REQUIRE(publisher.Submit({ .Revision = revision, .Records = {&records, 1} }) == Progress::Blocked);
        REQUIRE(publisher.Restore(device.Device) != RasterStatus::Ready);
        REQUIRE(publisher.Advance() == Progress::Blocked);
    }
    const ReferenceDevice device;
    REQUIRE(publisher.Restore(device.Device) == RasterStatus::Ready);
    // The session did not change, so the host submits the same version again.
    const WorldDataRecords records = sequence.GetRecords(revision, revision);
    REQUIRE(publisher.Submit({ .Revision = revision, .Records = {&records, 1} }) == Progress::Pending);
    REQUIRE(publisher.Advance() == Progress::Ready);
    REQUIRE(publisher.GetSnapshot()->GetStream(0).Version == 3);
    sequence.RequireVersion(device.Device, publisher.GetSnapshot()->GetStream(0));
    // The old snapshot is only a stale identity now, and releasing it touches nothing.
    REQUIRE(rhi::GetStatus(device.Device, lost->GetStream(0).Buffer) == RasterStatus::InvalidHandle);
    lost.Reset();
    sequence.RequireVersion(device.Device, publisher.GetSnapshot()->GetStream(0));
}

TEST_CASE("One World revision combines different versions of its records and scene inputs")
{
    const ReferenceDevice device;
    WorldDataPublisherDescription description = MakeDescription();
    description.IsSceneInputRequired = {{true, true, true}};
    PublicationLoop loop(device, description);
    loop.Sequence.SetCount(ROW_COUNT);
    constexpr uint64 KNIFE_VERSION = 8;
    for (uint64 i = 0; i < KNIFE_VERSION; ++i)
    {
        loop.Sequence.Move({0});
    }
    constexpr uint64 REVISION = 42;
    constexpr uint64 VISIBILITY = 16;
    const WorldDataRecords records = loop.Sequence.GetRecords(REVISION, REVISION);
    StaticArray<WorldSceneInputVersion, WORLD_SCENE_INPUT_COUNT> scene{{
        {},
        MakeSceneInput(2, 1, REVISION),
        MakeSceneInput(4, REVISION, REVISION),
    }};
    // A light that no longer represents the revision is refused, not combined.
    scene[1].LastRevision = REVISION - 1;
    REQUIRE(loop.Publisher.Submit(
    {
        .Revision = REVISION,
        .Records = {&records, 1},
        .SceneInputs = {scene.GetData(), scene.GetSize()},
    }) == Progress::Denied);
    scene[1].LastRevision = REVISION;
    REQUIRE(loop.Publisher.Submit(
    {
        .Revision = REVISION,
        .Records = {&records, 1},
        .SceneInputs = {scene.GetData(), scene.GetSize()},
    }) == Progress::Pending);
    REQUIRE(loop.Publisher.GetPreparation().Id == 0);
    REQUIRE(loop.Advance() == Progress::Pending);
    // The records are complete, but visibility is not. Nothing is drawable.
    REQUIRE(loop.Publisher.GetStatus().Wait == WorldDataPublicationWait::SceneInputs);
    REQUIRE(loop.Publisher.GetSnapshot().Get() == nullptr);
    const WorldDataPreparation preparation = loop.Publisher.GetPreparation();
    REQUIRE(preparation.Revision == REVISION);
    REQUIRE(preparation.IsMissing[0] == true);
    REQUIRE(preparation.IsMissing[1] == false);
    usize liveCount = 0;
    SharedPtr<CountedResource> resource;
    REQUIRE(ludus::foundation::TryMakeShared(ludus::foundation::GetSystemAllocationDomain(), resource, liveCount) ==
            ludus::foundation::OwnershipStatus::Ok);
    WorldSceneInputVersion visibility = MakeSceneInput(VISIBILITY, REVISION + 1, REVISION + 1);
    visibility.Resource = resource;
    resource.Reset();
    REQUIRE(loop.Publisher.CompleteSceneInput(preparation.Id, WorldSceneInput::Visibility, visibility) ==
            Progress::Denied);
    visibility.FirstRevision = REVISION;
    REQUIRE(loop.Publisher.CompleteSceneInput(preparation.Id + 1, WorldSceneInput::Visibility, visibility) ==
            Progress::Stale);
    REQUIRE(loop.Publisher.CompleteSceneInput(preparation.Id, WorldSceneInput::Visibility, visibility) ==
            Progress::Ready);
    REQUIRE(loop.Publisher.CompleteSceneInput(preparation.Id, WorldSceneInput::Visibility, visibility) ==
            Progress::Denied);
    visibility = {};
    REQUIRE(loop.Advance() == Progress::Ready);
    SnapshotOwner snapshot = loop.Publisher.GetSnapshot();
    REQUIRE(snapshot->GetRevision() == REVISION);
    REQUIRE(snapshot->GetStream(0).Version == KNIFE_VERSION);
    REQUIRE(snapshot->GetSceneInput(WorldSceneInput::Visibility).Version == VISIBILITY);
    REQUIRE(snapshot->GetSceneInput(WorldSceneInput::Light).Version == 2);
    REQUIRE(snapshot->GetSceneInput(WorldSceneInput::Sensor).Version == 4);

    // The next revision moves the visibility scene only. A failure keeps revision 42 and its resource.
    const WorldDataRecords same = loop.Sequence.GetRecords(REVISION, REVISION + 1);
    scene[1].LastRevision = REVISION + 1;
    scene[2].LastRevision = REVISION + 1;
    const WorldDataSubmission next
    {
        .Revision = REVISION + 1,
        .Records = {&same, 1},
        .SceneInputs = {scene.GetData(), scene.GetSize()},
    };
    const uint64 uploadBytes = loop.Publisher.GetCounters().UploadBytes;
    REQUIRE(loop.Publisher.Submit(next) == Progress::Pending);
    REQUIRE(loop.Advance() == Progress::Pending);
    REQUIRE(loop.Publisher.FailSceneInput(loop.Publisher.GetPreparation().Id, WorldSceneInput::Visibility) ==
            Progress::Ready);
    REQUIRE(loop.Advance() == Progress::Blocked);
    REQUIRE(loop.Publisher.GetStatus().Cause == WorldDataPublicationCause::SceneInput);
    REQUIRE(loop.Publisher.GetSnapshot().Get() == snapshot.Get());
    REQUIRE(liveCount == 1);
    REQUIRE(loop.Publisher.Submit(next) == Progress::Blocked);
    scene[0] = MakeSceneInput(VISIBILITY + 1, REVISION + 1, REVISION + 1);
    REQUIRE(loop.Publisher.Submit(next) == Progress::Pending);
    REQUIRE(loop.Advance() == Progress::Ready);
    REQUIRE(loop.Publisher.GetSnapshot()->GetSceneInput(WorldSceneInput::Visibility).Version == VISIBILITY + 1);
    REQUIRE(loop.Publisher.GetCounters().UploadBytes == uploadBytes);
    REQUIRE(liveCount == 1);
    snapshot.Reset();
    REQUIRE(liveCount == 0);
}

TEST_CASE("Unusable descriptions, malformed submissions and inactive publishers change nothing")
{
    const ReferenceDevice device;
    WorldDataPublisher publisher;
    const RecordSequence empty;
    const WorldDataRecords none = empty.GetRecords(1, 1);
    REQUIRE(publisher.Submit({ .Revision = 1, .Records = {&none, 1} }) == Progress::Inactive);
    REQUIRE(publisher.Advance() == Progress::Inactive);
    REQUIRE(publisher.Retry() == Progress::Inactive);
    REQUIRE(publisher.CompleteSceneInput(1, WorldSceneInput::Light, MakeSceneInput(1, 1, 1)) == Progress::Inactive);
    REQUIRE(publisher.FailSceneInput(1, WorldSceneInput::Light) == Progress::Inactive);
    REQUIRE(publisher.GetSnapshot().Get() == nullptr);
    REQUIRE(publisher.GetPreparation().Id == 0);
    publisher.Cancel();
    REQUIRE(publisher.Initialize(device.Device, {}) == RasterStatus::InvalidDescription);
    WorldDataPublisherDescription description = MakeDescription();
    description.BackingsPerStream = 1;
    REQUIRE(publisher.Initialize(device.Device, description) == RasterStatus::InvalidDescription);
    REQUIRE(publisher.Initialize({}, MakeDescription()) == RasterStatus::InvalidHandle);
    REQUIRE(publisher.GetStatus().State == Progress::Inactive);

    PublicationLoop loop(device);
    loop.Sequence.SetCount(1);
    loop.Sequence.Publish();
    loop.Publish();
    loop.Publish();
    const WorldDataRecords records = loop.Sequence.GetRecords(1, 2);
    REQUIRE(loop.Publisher.Submit({ .Revision = 1, .Records = {&records, 1} }) == Progress::Denied);
    REQUIRE(loop.Publisher.Submit({ .Revision = 0, .Records = {&records, 1} }) == Progress::Denied);
    REQUIRE(loop.Publisher.Submit({ .Revision = 2 }) == Progress::Denied);
    const WorldSceneInputVersion single = MakeSceneInput(1, 2, 2);
    REQUIRE(loop.Publisher.Submit({ .Revision = 2, .Records = {&records, 1}, .SceneInputs = {&single, 1} }) ==
            Progress::Denied);
    loop.RequireDrawable(1);
}

TEST_CASE("An imported array pins its snapshot beyond publisher shutdown and releases it with the last copy")
{
    const ReferenceDevice device;
    renderer::RenderGraphExternalInput input;
    ludus::foundation::WeakPtr<const WorldDataSnapshot> held;
    rhi::BufferHandle buffer;
    {
        PublicationLoop loop(device);
        loop.Sequence.SetCount(ROW_COUNT);
        loop.Sequence.Publish();
        loop.Publish();
        const SnapshotOwner snapshot = loop.Publisher.GetSnapshot();
        held = snapshot;
        const WorldDataBufferView view = snapshot->GetStream(0);
        buffer = view.Buffer;
        REQUIRE(input.Import(snapshot, 0) == RasterStatus::Ready);
        REQUIRE(input.GetRevision() == view.Version);
        REQUIRE(input.GetActivation() == view.Activation);
        REQUIRE(input.GetActiveCount() == ROW_COUNT);
        REQUIRE(input.GetCapacity() == ROW_CAPACITY);
        REQUIRE(view.ByteSize < HEADER_BYTES + ROW_CAPACITY * ROW_STRIDE);
    }
    renderer::RenderGraphExternalInput capture = input;
    input.Reset();
    REQUIRE(held.IsExpired() == false);
    REQUIRE(capture.GetStatus() == RasterStatus::Ready);
    capture.Reset();
    REQUIRE(held.IsExpired() == true);
    REQUIRE(rhi::GetStatus(device.Device, buffer) == RasterStatus::InvalidHandle);
}

TEST_CASE("A missing, undersized or pending stream preserves the last ready input")
{
    const ReferenceDevice device;
    PublicationLoop loop(device);
    loop.Sequence.SetCount(ROW_COUNT);
    loop.Sequence.Publish();
    loop.Publish();
    renderer::RenderGraphExternalInput input;
    const SnapshotOwner snapshot = loop.Publisher.GetSnapshot();
    REQUIRE(input.Import(snapshot, 0) == RasterStatus::Ready);
    REQUIRE(input.Import({}, 0) == RasterStatus::InvalidDescription);
    REQUIRE(input.Import(snapshot, 1) == RasterStatus::InvalidDescription);

    SharedPtr<PendingSnapshot> next;
    REQUIRE(ludus::foundation::TryMakeShared(ludus::foundation::GetSystemAllocationDomain(), next) ==
            ludus::foundation::OwnershipStatus::Ok);
    loop.Sequence.Move({1});
    loop.Publish();
    const renderer::RenderGraphExternalInputView view = loop.Publisher.GetSnapshot()->GetExternalInput(0);
    const Array<uint8> bytes = ReadBuffer(device.Device, view.Buffer, view.ByteSize);
    next->View = view;
    next->View.Buffer = {};
    next->View.ByteSize = HEADER_BYTES;
    REQUIRE(input.Import(next, 0) == RasterStatus::InvalidDescription);
    next->View.ByteSize = bytes.GetSize();
    rhi::reference::Next = RasterStatus::Pending;
    const RasterStatus created = rhi::CreateBuffer(device.Device,
                                                   { .Role = rhi::BufferRole::Storage, .Size = next->View.ByteSize },
                                                   bytes,
                                                   next->View.Buffer);
    rhi::reference::Next = RasterStatus::Ready;
    REQUIRE(created == RasterStatus::Pending);
    REQUIRE(input.Import(next, 0) == RasterStatus::NotReady);
    REQUIRE(input.GetRevision() == snapshot->GetStream(0).Version);
    REQUIRE(input.GetStatus() == RasterStatus::Ready);
    rhi::internal::RasterComplete(rhi::reference::LastRequest, RasterStatus::Ready);
    REQUIRE(input.Import(next, 0) == RasterStatus::Ready);
    REQUIRE(input.GetRevision() == next->View.Revision);
}
