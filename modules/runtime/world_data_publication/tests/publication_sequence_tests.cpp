#include "publication_fixture.hpp"

#include <ludus/foundation/base/core.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

using namespace ludus::runtime::world_data;
using namespace ludus::runtime::world_data::tests;

namespace
{
/// Repeatable choices, so a failure names its seed.
class Choices final
{
public:
    explicit Choices(uint32 seed) noexcept : mState(seed) {}
    /// Uniform choice below a bound.
    [[nodiscard]] uint32 Pick(uint32 bound) noexcept
    {
        // Numerical Recipes, 3rd edition, section 7.1.4: 32-bit linear congruential generator.
        constexpr uint32 MULTIPLIER = 1664525;
        constexpr uint32 INCREMENT = 1013904223;
        constexpr uint32 HIGH_SHIFT = 16;
        mState = mState * MULTIPLIER + INCREMENT;
        return (mState >> HIGH_SHIFT) % bound;
    }

private:
    uint32 mState;
};

void EditRows(RecordSequence& inoutSequence, Choices& inoutChoices)
{
    enum class Edit : uint8
    {
        MoveOne,
        MoveSome,
        MoveAll,
        Remove,
        Resize,
        Count,
    };
    constexpr uint32 MAX_MOVES = 9;
    const usize count = inoutSequence.Rows.GetSize();
    const Edit edit = static_cast<Edit>(inoutChoices.Pick(static_cast<uint32>(Edit::Count)));
    const auto pickRow = [&] { return static_cast<usize>(inoutChoices.Pick(static_cast<uint32>(count))); };
    if (count == 0 || edit == Edit::Resize)
    {
        inoutSequence.SetCount(inoutChoices.Pick(ROW_CAPACITY + 1));
        inoutSequence.Publish();
        return;
    }
    if (edit == Edit::Remove)
    {
        for (usize row = pickRow() + 1; row < count; ++row)
        {
            inoutSequence.Rows[row - 1] = inoutSequence.Rows[row];
        }
        inoutSequence.SetCount(count - 1);
        inoutSequence.Publish();
        return;
    }
    const usize moves = edit == Edit::MoveOne ? 1 : edit == Edit::MoveAll ? count : inoutChoices.Pick(MAX_MOVES);
    for (usize i = 0; i < moves; ++i)
    {
        inoutSequence.Rows[edit == Edit::MoveAll ? i : pickRow()].Value += count + 1;
    }
    inoutSequence.Publish();
}
} // namespace

TEST_CASE("Random edits, completions, readers and cancellations never show a torn or stale version")
{
    const uint32 seed = GENERATE(Catch::Generators::range(uint32{1}, uint32{13}));
    const bool isFull = seed % 4 == 0;
    INFO("seed " << seed);
    Choices choices(seed);
    rhi::StorageLimits storage;
    // Small slices split most uploads across several polls.
    storage.TransferBytes = seed % 2 == 0 ? 1024 : 4096;
    const ReferenceDevice device(storage);
    WorldDataPublisherDescription description = MakeDescription();
    description.ShouldUploadInFull = isFull;
    description.MergeBytes = seed % 3 == 0 ? 0 : 256;
    description.MaxTransfers = 1 + seed % 2;
    description.BackingsPerStream = 2 + seed % 3;
    PublicationLoop loop(device, description);
    BufferReader reader(device);
    SnapshotOwner capture;
    constexpr usize FRAME_COUNT = 250;
    constexpr uint32 PERCENT = 100;
    constexpr uint32 EDIT_PERCENT = 80;
    constexpr uint32 TRANSFER_PERCENT = 60;
    constexpr uint32 FRAME_PERCENT = 70;
    constexpr uint32 CAPTURE_PERCENT = 8;
    constexpr uint32 CANCEL_PERCENT = 4;
    uint64 lastVersion = 0;
    for (usize frame = 0; frame < FRAME_COUNT; ++frame)
    {
        if (choices.Pick(PERCENT) < EDIT_PERCENT)
        {
            EditRows(loop.Sequence, choices);
        }
        REQUIRE(loop.Submit() != Progress::Denied);
        if (choices.Pick(PERCENT) < TRANSFER_PERCENT)
        {
            ReferenceDevice::CompleteTransfers();
        }
        if (choices.Pick(PERCENT) < FRAME_PERCENT)
        {
            ReferenceDevice::CompleteFrames();
        }
        REQUIRE(loop.Advance() != Progress::Blocked);
        const SnapshotOwner snapshot = loop.Publisher.GetSnapshot();
        if (snapshot.Get() == nullptr)
        {
            continue;
        }
        const WorldDataBufferView view = snapshot->GetStream(0);
        REQUIRE(view.Version >= lastVersion);
        lastVersion = view.Version;
        loop.Sequence.RequireVersion(device.Device, view);
        reader.Submit(view);
        if (capture.Get() != nullptr)
        {
            loop.Sequence.RequireVersion(device.Device, capture->GetStream(0));
        }
        if (choices.Pick(PERCENT) < CAPTURE_PERCENT)
        {
            capture = capture.Get() == nullptr ? snapshot : SnapshotOwner{};
        }
        if (choices.Pick(PERCENT) < CANCEL_PERCENT)
        {
            loop.Publisher.Cancel();
        }
    }
    capture.Reset();
    loop.Publish();
    const WorldDataPublicationCounters counters = loop.Publisher.GetCounters();
    REQUIRE(counters.Failures == 0);
    REQUIRE(counters.Publications > FRAME_COUNT / 10);
    REQUIRE((counters.PatchUploads == 0) == isFull);
}
