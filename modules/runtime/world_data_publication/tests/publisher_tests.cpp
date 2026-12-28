#include "publication_fixture.hpp"

#include <ludus/foundation/base/core.h>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::runtime::world_data;
using namespace ludus::runtime::world_data::tests;

TEST_CASE("Growth, compacted removal, an empty set and refill publish the same rows in full and in part")
{
    const ReferenceDevice device;
    WorldDataPublisherDescription full = MakeDescription();
    full.ShouldUploadInFull = true;
    WorldDataPublisherDescription patched = MakeDescription();
    // Separate transfers for separate rows show what a patch writes.
    patched.MergeBytes = 0;
    PublicationLoop reference(device, full);
    PublicationLoop loop(device, patched);
    constexpr usize SMALL_COUNT = 40;
    constexpr usize LARGE_COUNT = 200;
    const auto publish = [&](auto edit) {
        for (PublicationLoop* target : {&reference, &loop})
        {
            edit(target->Sequence);
            target->Sequence.Publish();
            target->Publish();
        }
        REQUIRE(loop.Sequence.GetVersion() == reference.Sequence.GetVersion());
    };
    publish([](RecordSequence& inoutSequence) { inoutSequence.SetCount(SMALL_COUNT); });
    for (usize i = 0; i < SMALL_COUNT; ++i)
    {
        publish([i](RecordSequence& inoutSequence) { ++inoutSequence.Rows[i].Value; });
    }
    // Compacted removal: later entities move down one row.
    publish([](RecordSequence& inoutSequence) {
        for (usize row = 4; row < inoutSequence.Rows.GetSize(); ++row)
        {
            inoutSequence.Rows[row - 1] = inoutSequence.Rows[row];
        }
        inoutSequence.SetCount(inoutSequence.Rows.GetSize() - 1);
    });
    publish([](RecordSequence& inoutSequence) { inoutSequence.SetCount(0); });
    REQUIRE(loop.Publisher.GetSnapshot()->GetStream(0).ActiveCount == 0);
    REQUIRE(loop.Publisher.GetSnapshot()->GetStream(0).ByteSize >= HEADER_BYTES);
    publish([](RecordSequence& inoutSequence) { inoutSequence.SetCount(SMALL_COUNT / 2); });
    publish([](RecordSequence& inoutSequence) { inoutSequence.SetCount(LARGE_COUNT); });
    publish([](RecordSequence& inoutSequence) { inoutSequence.SetCount(ROW_CAPACITY); });
    for (usize i = 0; i < SMALL_COUNT; ++i)
    {
        publish([i](RecordSequence& inoutSequence) { ++inoutSequence.Rows[i * 2].Value; });
    }

    const WorldDataPublicationCounters fullCounters = reference.Publisher.GetCounters();
    const WorldDataPublicationCounters counters = loop.Publisher.GetCounters();
    REQUIRE(fullCounters.PatchUploads == 0);
    REQUIRE(fullCounters.Publications == counters.Publications);
    REQUIRE(fullCounters.FullBytes == counters.FullBytes);
    REQUIRE(counters.PatchUploads > counters.FullUploads);
    REQUIRE(counters.UploadBytes * 2 < fullCounters.UploadBytes);
    REQUIRE(counters.Failures == 0);
    // Buffers grow by half, not once per version.
    REQUIRE(counters.CreatedBuffers <= 9);
    REQUIRE(loop.Publisher.GetResidentBytes() <=
            DEFAULT_BACKINGS_PER_STREAM * (HEADER_BYTES + ROW_CAPACITY * ROW_STRIDE));
}

TEST_CASE("A buffer two versions behind receives every missed change and nothing else")
{
    const ReferenceDevice device;
    WorldDataPublisherDescription description = MakeDescription();
    description.MergeBytes = 0;
    PublicationLoop loop(device, description);
    constexpr usize ROW_COUNT = 100;
    loop.Sequence.SetCount(ROW_COUNT);
    loop.Sequence.Publish();
    loop.Publish();
    const SnapshotOwner first = loop.Publisher.GetSnapshot();
    loop.Sequence.Move({10});
    loop.Publish();
    // The first snapshot pins its buffer, so version 3 needs a third one.
    loop.Sequence.Move({20});
    loop.Publish();
    REQUIRE(loop.Publisher.GetCounters().CreatedBuffers == 3);
    const WorldDataBufferView oldest = first->GetStream(0);
    loop.Sequence.RequireVersion(device.Device, oldest);
    const SnapshotOwner third = loop.Publisher.GetSnapshot();
    // Version 2 is free now. Version 4 patches it with the rows of versions 3 and 4.
    WorldDataPublicationCounters before = loop.Publisher.GetCounters();
    loop.Sequence.Move({30, 31});
    loop.Publish();
    WorldDataPublicationCounters after = loop.Publisher.GetCounters();
    REQUIRE(after.CreatedBuffers == before.CreatedBuffers);
    REQUIRE(after.PatchUploads - before.PatchUploads == 1);
    REQUIRE(after.UploadBytes - before.UploadBytes == HEADER_BYTES + 3 * ROW_STRIDE);
    REQUIRE(after.Transfers - before.Transfers == 3);
    // The pinned versions never changed.
    loop.Sequence.RequireVersion(device.Device, first->GetStream(0));
    loop.Sequence.RequireVersion(device.Device, third->GetStream(0));
}

TEST_CASE("A larger merge distance trades upload bytes for transfers that run one after another")
{
    rhi::StorageLimits storage;
    storage.TransferBytes = 1024;
    const ReferenceDevice device(storage);
    WorldDataPublisherDescription separate = MakeDescription();
    separate.MergeBytes = 0;
    separate.BackingsPerStream = MIN_BACKINGS_PER_STREAM;
    WorldDataPublisherDescription merged = separate;
    merged.MergeBytes = storage.TransferBytes;
    WorldDataPublisherDescription full = separate;
    full.ShouldUploadInFull = true;
    const auto measure = [&](const WorldDataPublisherDescription& description) {
        PublicationLoop loop(device, description);
        loop.Sequence.SetCount(ROW_CAPACITY);
        loop.Sequence.Publish();
        loop.Publish();
        loop.Sequence.Move({0});
        loop.Publish();
        const WorldDataPublicationCounters before = loop.Publisher.GetCounters();
        constexpr usize ROW_STEP = 16;
        for (usize row = 0; row < ROW_CAPACITY; row += ROW_STEP)
        {
            ++loop.Sequence.Rows[row].Value;
        }
        loop.Sequence.Publish();
        loop.Publish();
        WorldDataPublicationCounters counters = loop.Publisher.GetCounters();
        // One poll starts the first transfer. Each later poll completes one.
        REQUIRE(counters.LastLatencyPolls == counters.Transfers - before.Transfers + 1);
        counters.Transfers -= before.Transfers;
        counters.UploadBytes -= before.UploadBytes;
        return counters;
    };
    const WorldDataPublicationCounters separateCounters = measure(separate);
    const WorldDataPublicationCounters mergedCounters = measure(merged);
    const WorldDataPublicationCounters fullCounters = measure(full);
    // The header shares the transfer of row 0. Two of the 16 rows fit in a merged transfer.
    REQUIRE(separateCounters.Transfers == 16);
    REQUIRE(separateCounters.UploadBytes == HEADER_BYTES + 16 * ROW_STRIDE);
    REQUIRE(mergedCounters.Transfers == 8);
    REQUIRE(mergedCounters.UploadBytes < fullCounters.UploadBytes);
    REQUIRE(fullCounters.Transfers == 9);
    REQUIRE(fullCounters.UploadBytes == HEADER_BYTES + ROW_CAPACITY * ROW_STRIDE);
}

TEST_CASE("Two views and a held binding keep their buffers while later versions publish")
{
    const ReferenceDevice device;
    PublicationLoop loop(device);
    BufferReader reader(device);
    constexpr usize ROW_COUNT = 12;
    loop.Sequence.SetCount(ROW_COUNT);
    loop.Sequence.Publish();
    loop.Publish();
    SnapshotOwner mainView = loop.Publisher.GetSnapshot();
    SnapshotOwner secondView = loop.Publisher.GetSnapshot();
    REQUIRE(mainView.Get() == secondView.Get());
    loop.Sequence.Move({1});
    loop.Publish();
    mainView = loop.Publisher.GetSnapshot();
    // The views draw different revisions, each complete.
    REQUIRE(mainView->GetRevision() == secondView->GetRevision() + 1);
    loop.Sequence.RequireVersion(device.Device, mainView->GetStream(0));
    loop.Sequence.RequireVersion(device.Device, secondView->GetStream(0));

    // A binding outlives its snapshot. The device refuses the buffer, so the publisher writes another one.
    rhi::BindingSetHandle held = reader.Bind(secondView->GetStream(0));
    const WorldDataBufferView bound = secondView->GetStream(0);
    secondView.Reset();
    loop.Sequence.Move({2});
    loop.Publish();
    REQUIRE(loop.Publisher.GetCounters().CreatedBuffers == 3);
    REQUIRE(ReadBuffer(device.Device, bound.Buffer, HEADER_BYTES)[2 * sizeof(uint32)] == 1);
    mainView.Reset();
    REQUIRE(rhi::Destroy(device.Device, held) == RasterStatus::Ready);
    loop.Sequence.Move({3});
    loop.Publish();
    loop.Sequence.Move({4});
    loop.Publish();
    REQUIRE(loop.Publisher.GetCounters().CreatedBuffers == 3);
}

TEST_CASE("A delayed GPU reader never sees its buffer change and only its own completion frees it")
{
    const ReferenceDevice device;
    WorldDataPublisherDescription description = MakeDescription();
    description.BackingsPerStream = MIN_BACKINGS_PER_STREAM;
    PublicationLoop loop(device, description);
    BufferReader reader(device);
    constexpr usize ROW_COUNT = 12;
    loop.Sequence.SetCount(ROW_COUNT);
    loop.Sequence.Publish();
    loop.Publish();
    const WorldDataBufferView drawn = loop.Publisher.GetSnapshot()->GetStream(0);
    reader.Submit(drawn);
    loop.Sequence.Move({1});
    REQUIRE(loop.Submit() == Progress::Pending);
    REQUIRE(loop.Advance() == Progress::Ready);
    REQUIRE(loop.Publisher.GetSnapshot()->GetStream(0).Version == 2);

    // No view owns version 1 any more, but the GPU still reads it. Both buffers are in use.
    constexpr usize FRAME_COUNT = 5;
    for (usize i = 0; i < FRAME_COUNT; ++i)
    {
        loop.Sequence.Move({2});
        REQUIRE(loop.Submit() == Progress::Pending);
        ReferenceDevice::CompleteTransfers();
        REQUIRE(loop.Advance() == Progress::Pending);
        REQUIRE(loop.Publisher.GetStatus().Wait == WorldDataPublicationWait::Backings);
        REQUIRE(loop.Publisher.GetStatus().Stream == 0);
        loop.RequireDrawable(2);
    }
    REQUIRE(loop.Publisher.GetCounters().BackingWaits == FRAME_COUNT);
    REQUIRE(loop.Publisher.GetCounters().CreatedBuffers == 2);
    // The reader's buffer still holds version 1.
    loop.Sequence.RequireVersion(device.Device, drawn);

    // The reader finishes. The frozen version publishes first, then the newest one. Everything between coalesced.
    ReferenceDevice::CompleteFrames();
    REQUIRE(loop.Advance() == Progress::Pending);
    ReferenceDevice::CompleteTransfers();
    REQUIRE(loop.Advance() == Progress::Pending);
    loop.RequireDrawable(3);
    ReferenceDevice::CompleteTransfers();
    REQUIRE(loop.Advance() == Progress::Ready);
    loop.RequireDrawable(2 + FRAME_COUNT);
    REQUIRE(loop.Publisher.GetCounters().Coalesced == FRAME_COUNT - 2);
}

TEST_CASE("Continuous edits publish regularly with one preparing and one waiting submission")
{
    const ReferenceDevice device;
    PublicationLoop loop(device);
    BufferReader reader(device);
    constexpr usize ROW_COUNT = 64;
    constexpr usize FRAME_COUNT = 120;
    constexpr usize TRANSFER_FRAMES = 3;
    loop.Sequence.SetCount(ROW_COUNT);
    loop.Sequence.Publish();
    loop.Publish();
    const WorldDataPublicationCounters before = loop.Publisher.GetCounters();
    uint64 lastRevision = 0;
    for (usize frame = 1; frame <= FRAME_COUNT; ++frame)
    {
        loop.Sequence.Move({frame % ROW_COUNT});
        REQUIRE(loop.Submit() == Progress::Pending);
        // Transfers take three frames and the GPU reads one frame behind.
        if (frame % TRANSFER_FRAMES == 0)
        {
            ReferenceDevice::CompleteTransfers();
        }
        ReferenceDevice::CompleteFrames();
        (void)loop.Advance();
        const SnapshotOwner snapshot = loop.Publisher.GetSnapshot();
        REQUIRE(snapshot->GetRevision() >= lastRevision);
        lastRevision = snapshot->GetRevision();
        // A record version and a World revision advance together here.
        REQUIRE(snapshot->GetStream(0).Version == lastRevision);
        loop.Sequence.RequireVersion(device.Device, snapshot->GetStream(0));
        reader.Submit(snapshot->GetStream(0));
        REQUIRE(loop.Publisher.GetResidentBytes() <=
                DEFAULT_BACKINGS_PER_STREAM * (HEADER_BYTES + ROW_COUNT * ROW_STRIDE));
    }
    const WorldDataPublicationCounters after = loop.Publisher.GetCounters();
    const uint64 publications = after.Publications - before.Publications;
    REQUIRE(publications >= FRAME_COUNT / TRANSFER_FRAMES - 1);
    // Every submission was published, coalesced or is one of the two still held.
    REQUIRE(publications + (after.Coalesced - before.Coalesced) + 2 >= FRAME_COUNT);
    REQUIRE(publications + (after.Coalesced - before.Coalesced) <= FRAME_COUNT);
    REQUIRE(after.MaxLatencyPolls <= 2 * TRANSFER_FRAMES + 1);
    // Only the buffers of the first versions are written whole.
    REQUIRE(after.FullUploads <= before.FullUploads + 2);
    // The view trails the edits by at most the two held submissions.
    REQUIRE(loop.Revision - lastRevision <= 2 * TRANSFER_FRAMES);

    // Without further edits it catches up.
    ReferenceDevice::CompleteAll();
    (void)loop.Advance();
    ReferenceDevice::CompleteAll();
    REQUIRE(loop.Advance() == Progress::Ready);
    loop.RequireDrawable(loop.Sequence.GetVersion());
}

TEST_CASE("Unchanged records reuse the drawable snapshot and extend the revision it represents")
{
    const ReferenceDevice device;
    PublicationLoop loop(device);
    loop.Sequence.SetCount(3);
    loop.Sequence.Publish();
    loop.Publish();
    const SnapshotOwner snapshot = loop.Publisher.GetSnapshot();
    const WorldDataPublicationCounters before = loop.Publisher.GetCounters();
    constexpr usize FRAME_COUNT = 4;
    for (usize i = 0; i < FRAME_COUNT; ++i)
    {
        ++loop.Revision;
        const WorldDataRecords records = loop.Sequence.GetRecords(1, loop.Revision);
        REQUIRE(loop.Publisher.Submit({ .Revision = loop.Revision, .Records = {&records, 1} }) == Progress::Ready);
        REQUIRE(loop.Advance() == Progress::Ready);
    }
    REQUIRE(loop.Publisher.GetSnapshot().Get() == snapshot.Get());
    REQUIRE(snapshot->GetRevision() == 1);
    REQUIRE(loop.Publisher.GetRepresentedRevision() == 1 + FRAME_COUNT);
    REQUIRE(loop.Publisher.GetCounters().UploadBytes == before.UploadBytes);
    REQUIRE(loop.Publisher.GetCounters().Reused == FRAME_COUNT);
    usize row = 0;
    REQUIRE(snapshot->FindRow(0, "e0000000002", row) == true);
    REQUIRE(row == 1);
    REQUIRE(snapshot->FindRow(0, "e0000000003", row) == false);
    REQUIRE(snapshot->FindRow(1, "e0000000002", row) == false);
    REQUIRE(snapshot->GetStream(1).Version == 0);
}

TEST_CASE("A frozen capture keeps its exact inputs through edits, another World and the publisher's end")
{
    const ReferenceDevice device;
    SnapshotOwner capture;
    RecordSequence captured;
    {
        PublicationLoop loop(device);
        constexpr usize ROW_COUNT = 30;
        constexpr usize EDIT_COUNT = 10;
        loop.Sequence.SetCount(ROW_COUNT);
        loop.Sequence.Publish();
        loop.Publish();
        capture = loop.Publisher.GetSnapshot();
        for (usize i = 0; i < EDIT_COUNT; ++i)
        {
            loop.Sequence.Move({i});
            loop.Publish();
            loop.Sequence.RequireVersion(device.Device, capture->GetStream(0));
        }
        captured = loop.Sequence;

        // Another World uploads in full and never compares versions with the first one.
        loop.Sequence = RecordSequence();
        loop.Sequence.Activation = 2;
        loop.Sequence.SetCount(ROW_COUNT);
        loop.Sequence.Publish();
        loop.Sequence.Move({1});
        loop.Revision = 0;
        const SnapshotOwner previous = loop.Publisher.GetSnapshot();
        REQUIRE(loop.Submit() == Progress::Pending);
        REQUIRE(loop.Publisher.GetSnapshot().Get() == previous.Get());
        loop.Publish();
        REQUIRE(loop.Publisher.GetSnapshot()->GetStream(0).Activation == 2);
        captured.RequireVersion(device.Device, capture->GetStream(0));
    }
    captured.RequireVersion(device.Device, capture->GetStream(0));
    REQUIRE(capture->GetRevision() == 1);
    rhi::BufferHandle buffer = capture->GetStream(0).Buffer;
    capture.Reset();
    REQUIRE(rhi::GetStatus(device.Device, buffer) == RasterStatus::InvalidHandle);
}
