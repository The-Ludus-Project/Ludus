#include "publication_fixture.hpp"

#include "knife_world.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/world/tick_driver.h>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::runtime::world_data;
using namespace ludus::runtime::world_data::tests;
using ludus::foundation::time::NANOSECONDS_PER_MILLISECOND;
using ludus::foundation::time::Timestamp;
using ludus::gameplay::world::Status;
using ludus::gameplay::world::TickDriver;
using ludus::gameplay::world::TickInput;

namespace
{
constexpr uint64 MAIN_VIEW = 1;
constexpr uint64 SECOND_VIEW = 2;

/// Holds one packing job until the test completes it.
class HeldRunner final : public WorldDataJobRunner
{
public:
    [[nodiscard]] bool Start(WorldDataJob& inoutJob) noexcept override
    {
        if (JobOrNull != nullptr)
        {
            return false;
        }
        JobOrNull = &inoutJob;
        return true;
    }
    WorldDataJob* JobOrNull = nullptr;
};

/// Fixed tick of the World: turn one knife.
Status TurnKnife(void* contextOrNull, TickInput /*input*/) noexcept
{
    constexpr float32 RADIANS_PER_TICK = 0.1F;
    *static_cast<float32*>(contextOrNull) += RADIANS_PER_TICK;
    return Status::Success;
}

void RequireRecords(rhi::DeviceHandle device, const WorldDataBufferView& view, const WorldDataRecords& records)
{
    REQUIRE(view.Version == records.Version);
    REQUIRE(view.ActiveCount == records.Members.GetSize());
    const Array<uint8> bytes = ReadBuffer(device, view.Buffer, HEADER_BYTES + records.Bytes.GetSize());
    bool isSame = true;
    for (usize i = 0; i < records.Bytes.GetSize(); ++i)
    {
        isSame = isSame == true && bytes[HEADER_BYTES + i] == records.Bytes[i];
    }
    REQUIRE(isSame == true);
}
} // namespace

TEST_CASE("Ticks, interpolation, extraction and publication feed two views in one loop")
{
    const ReferenceDevice device;
    KnifeWorld world;
    (void)world.Add("knife-a", "arm");
    world.Add("knife-b").Position = {2, 0, 0};
    world.Save();
    const WorldDataDeclaration declaration = MakeKnifeDeclaration();
    WorldDataSession session;
    WorldDataError error;
    REQUIRE(session.Activate({&declaration, 1}, world, nullptr, error) == WorldDataStatus::Ready);
    WorldDataPublisher publisher;
    REQUIRE(publisher.Initialize(device.Device, MakeDescription()) == RasterStatus::Ready);
    BufferReader reader(device);

    TickDriver driver;
    float32 angle = 0;
    StaticArray<WorldDataCapture, 3> history{};
    constexpr uint64 FRAME_COUNT = 60;
    constexpr uint64 FRAME_MILLISECONDS = 17;
    constexpr uint64 REMOVE_FRAME = 20;
    constexpr uint64 RESTORE_FRAME = 40;
    for (uint64 frame = 1; frame <= FRAME_COUNT; ++frame)
    {
        REQUIRE(driver.Advance({ .Run = TurnKnife, .ContextOrNull = &angle },
                               Timestamp{frame * FRAME_MILLISECONDS * NANOSECONDS_PER_MILLISECOND},
                               {}) == Status::Success);
        world.Get("knife-b").Angle = angle;
        const WorldChange moved{ .Entity = "knife-b" };
        REQUIRE(session.Commit({&moved, 1}) == Progress::Ready);
        if (frame == REMOVE_FRAME || frame == RESTORE_FRAME)
        {
            if (frame == REMOVE_FRAME)
            {
                world.Remove("knife-a");
            }
            else
            {
                (void)world.Add("knife-a", "arm");
            }
            world.Save();
            const WorldChange changed{ .Entity = "knife-a", .Kind = WorldChangeKind::Structure };
            REQUIRE(session.Commit({&changed, 1}) == Progress::Ready);
        }
        // Between frames: extract, submit and advance. Then both views draw one snapshot.
        REQUIRE(session.Present(frame) == Progress::Ready);
        const WorldDataRecords records = session.GetRecords(0);
        REQUIRE(history[frame % history.GetSize()].TryCopy(records) == true);
        REQUIRE(publisher.Submit({ .Revision = session.GetRevision(), .Records = {&records, 1} }) != Progress::Denied);
        ReferenceDevice::CompleteTransfers();
        (void)publisher.Advance();
        const SnapshotOwner snapshot = publisher.GetSnapshot();
        REQUIRE(snapshot.Get() != nullptr);
        for (const uint64 view : {MAIN_VIEW, SECOND_VIEW})
        {
            REQUIRE(session.Prepare({ .View = view, .Render = frame, .Revision = session.GetRevision() }) ==
                    Progress::Ready);
            reader.Submit(snapshot->GetStream(0));
        }
        // The drawn version is one the session published at most two frames ago.
        bool isKnown = false;
        for (const WorldDataCapture& entry : history)
        {
            if (entry.GetRecords().Version == snapshot->GetStream(0).Version)
            {
                RequireRecords(device.Device, snapshot->GetStream(0), entry.GetRecords());
                isKnown = true;
            }
        }
        REQUIRE(isKnown == true);
        ReferenceDevice::CompleteFrames();
    }
    REQUIRE(publisher.GetCounters().Failures == 0);
    REQUIRE(publisher.GetCounters().CreatedBuffers <= DEFAULT_BACKINGS_PER_STREAM);
}

TEST_CASE("A stream that packs on a worker publishes with the revision of the others under continuous edits")
{
    const ReferenceDevice device;
    KnifeWorld world;
    (void)world.Add("knife-a", "arm");
    (void)world.Add("knife-b");
    world.Save();
    StaticArray<WorldDataDeclaration, 2> declarations{{MakeKnifeDeclaration(), MakeKnifeDeclaration()}};
    declarations[1].DeferredRows = 1;
    HeldRunner runner;
    WorldDataSession session;
    WorldDataError error;
    REQUIRE(session.Activate({declarations.GetData(), 2}, world, &runner, error) == WorldDataStatus::Ready);
    WorldDataPublisherDescription description = MakeDescription();
    description.StreamCount = 2;
    WorldDataPublisher publisher;
    REQUIRE(publisher.Initialize(device.Device, description) == RasterStatus::Ready);

    constexpr uint64 FRAME_COUNT = 60;
    constexpr uint64 JOB_FRAMES = 4;
    uint64 lastRevision = 0;
    usize publicationCount = 0;
    const auto submit = [&] {
        const StaticArray<WorldDataRecords, 2> records{{session.GetRecords(0), session.GetRecords(1)}};
        REQUIRE(publisher.Submit({ .Revision = session.GetRevision(), .Records = {records.GetData(), 2} }) !=
                Progress::Denied);
        ReferenceDevice::CompleteAll();
        (void)publisher.Advance();
    };
    for (uint64 frame = 1; frame <= FRAME_COUNT; ++frame)
    {
        if (frame % JOB_FRAMES == 0 && runner.JobOrNull != nullptr)
        {
            WorldDataJob& job = *runner.JobOrNull;
            runner.JobOrNull = nullptr;
            job.Execute();
            REQUIRE(session.Complete(job) == Progress::Ready);
        }
        // Every knife moves, so both streams change in every revision.
        world.Get("knife-a").Position.X = static_cast<float32>(frame);
        world.Get("knife-b").Position.X = static_cast<float32>(frame);
        const StaticArray<WorldChange, 2> changes{{{ .Entity = "knife-a" }, { .Entity = "knife-b" }}};
        REQUIRE(session.Commit({changes.GetData(), 2}) == Progress::Ready);
        (void)session.Present(frame);
        submit();
        const SnapshotOwner snapshot = publisher.GetSnapshot();
        if (snapshot.Get() == nullptr || snapshot->GetRevision() == lastRevision)
        {
            continue;
        }
        lastRevision = snapshot->GetRevision();
        ++publicationCount;
        // Both declarations select the same rows, so one revision has the same bytes in both buffers.
        const usize size = HEADER_BYTES + 2 * KNIFE_STRIDE;
        const Array<uint8> inlined = ReadBuffer(device.Device, snapshot->GetStream(0).Buffer, size);
        const Array<uint8> deferred = ReadBuffer(device.Device, snapshot->GetStream(1).Buffer, size);
        bool isSame = true;
        for (usize i = HEADER_BYTES; i < size; ++i)
        {
            isSame = isSame == true && inlined[i] == deferred[i];
        }
        REQUIRE(isSame == true);
    }
    REQUIRE(publicationCount >= FRAME_COUNT / JOB_FRAMES - 2);
    if (runner.JobOrNull != nullptr)
    {
        runner.JobOrNull->Execute();
        (void)session.Complete(*runner.JobOrNull);
    }
}

TEST_CASE("A selection that overflows its capacity keeps the last complete view until it is repaired")
{
    const ReferenceDevice device;
    KnifeWorld world;
    (void)world.Add("knife-a");
    (void)world.Add("knife-b");
    world.Save();
    const WorldDataDeclaration declaration = MakeKnifeDeclaration(2);
    WorldDataSession session;
    WorldDataError error;
    REQUIRE(session.Activate({&declaration, 1}, world, nullptr, error) == WorldDataStatus::Ready);
    WorldDataPublisher publisher;
    REQUIRE(publisher.Initialize(device.Device, MakeDescription()) == RasterStatus::Ready);
    uint64 frame = 0;
    const auto run = [&] {
        const Progress presented = session.Present(++frame);
        const WorldDataRecords records = session.GetRecords(0);
        REQUIRE(publisher.Submit({ .Revision = session.GetRevision(), .Records = {&records, 1} }) != Progress::Denied);
        ReferenceDevice::CompleteAll();
        (void)publisher.Advance();
        ReferenceDevice::CompleteAll();
        (void)publisher.Advance();
        return presented;
    };
    REQUIRE(run() == Progress::Ready);
    const SnapshotOwner complete = publisher.GetSnapshot();
    (void)world.Add("knife-c");
    world.Save();
    const WorldChange added{ .Entity = "knife-c", .Kind = WorldChangeKind::Structure };
    REQUIRE(session.Commit({&added, 1}) == Progress::Ready);
    REQUIRE(run() == Progress::Blocked);
    REQUIRE(session.GetError(0).Status == WorldDataStatus::Limit);
    REQUIRE(publisher.GetSnapshot().Get() == complete.Get());
    REQUIRE(publisher.GetRepresentedRevision() < session.GetRevision());
    REQUIRE(publisher.GetStatus().Wait == WorldDataPublicationWait::Records);

    const WorldDataDeclaration wider = MakeKnifeDeclaration(3);
    REQUIRE(session.Replace(0, wider, error) == WorldDataStatus::Ready);
    REQUIRE(run() == Progress::Ready);
    REQUIRE(publisher.GetSnapshot()->GetStream(0).ActiveCount == 3);
    REQUIRE(publisher.GetSnapshot()->GetStream(0).Capacity == 3);
    RequireRecords(device.Device, publisher.GetSnapshot()->GetStream(0), session.GetRecords(0));
    REQUIRE(publisher.GetRepresentedRevision() == session.GetRevision());
}
