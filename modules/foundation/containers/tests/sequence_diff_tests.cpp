#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/sequence_diff.hpp>

#include <random>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;

namespace
{
Array<int32> ApplyHunks(BorrowedView<const int32> before,
                        BorrowedView<const int32> after,
                        BorrowedView<const SequenceDiffHunk> hunks)
{
    Array<int32> result;
    usize cursor = 0;
    for (usize index = 0; index < hunks.GetSize(); ++index)
    {
        const SequenceDiffHunk& hunk = hunks[index];
        REQUIRE(hunk.BeforeStart >= cursor);
        REQUIRE(hunk.BeforeStart + hunk.BeforeCount <= before.GetSize());
        REQUIRE(hunk.AfterStart + hunk.AfterCount <= after.GetSize());
        while (cursor < hunk.BeforeStart)
        {
            result.Add(before[cursor]);
            ++cursor;
        }
        for (usize offset = 0; offset < hunk.AfterCount; ++offset)
        {
            result.Add(after[hunk.AfterStart + offset]);
        }
        cursor = hunk.BeforeStart + hunk.BeforeCount;
    }
    while (cursor < before.GetSize())
    {
        result.Add(before[cursor]);
        ++cursor;
    }
    return result;
}
} // namespace

TEST_CASE("Sequence diff handles empty, identical, added, deleted and modified inputs", "[containers][diff]")
{
    Array<SequenceDiffHunk> hunks;
    REQUIRE(ComputeSequenceDiff<int32>({}, {}, hunks) == SequenceDiffStatus::Ok);
    CHECK(hunks.IsEmpty() == true);

    const int32 added[] = {10, 20, 30};
    REQUIRE(ComputeSequenceDiff<int32>({}, {added, 3}, hunks) == SequenceDiffStatus::Ok);
    REQUIRE(hunks.GetSize() == 1);
    CHECK(hunks[0] == SequenceDiffHunk{0, 0, 0, 3});

    REQUIRE(ComputeSequenceDiff<int32>({added, 3}, {}, hunks) == SequenceDiffStatus::Ok);
    REQUIRE(hunks.GetSize() == 1);
    CHECK(hunks[0] == SequenceDiffHunk{0, 3, 0, 0});

    REQUIRE(ComputeSequenceDiff<int32>({added, 3}, {added, 3}, hunks) == SequenceDiffStatus::Ok);
    CHECK(hunks.IsEmpty() == true);

    const int32 modified[] = {10, 25, 30};
    REQUIRE(ComputeSequenceDiff<int32>({added, 3}, {modified, 3}, hunks) == SequenceDiffStatus::Ok);
    REQUIRE(hunks.GetSize() == 1);
    CHECK(hunks[0] == SequenceDiffHunk{1, 1, 1, 1});
}

TEST_CASE("Sequence diff reconstructs random sequences and enforces edit limit", "[containers][diff]")
{
    // A fixed seed keeps the generated test inputs reproducible.
    // NOLINTNEXTLINE(bugprone-random-generator-seed)
    std::mt19937 random(42);
    for (usize trial = 0; trial < 100; ++trial)
    {
        const usize beforeSize = random() % 40;
        const usize afterSize = random() % 40;
        Array<int32> before(beforeSize);
        Array<int32> after(afterSize);
        for (usize index = 0; index < beforeSize; ++index)
        {
            before[index] = static_cast<int32>(random() % 6);
        }
        for (usize index = 0; index < afterSize; ++index)
        {
            after[index] = static_cast<int32>(random() % 6);
        }
        const BorrowedView<const int32> beforeView(before.GetData(), before.GetSize());
        const BorrowedView<const int32> afterView(after.GetData(), after.GetSize());
        Array<SequenceDiffHunk> hunks;
        REQUIRE(ComputeSequenceDiff(beforeView, afterView, hunks) == SequenceDiffStatus::Ok);
        const Array<int32> rebuilt = ApplyHunks(beforeView, afterView, {hunks.GetData(), hunks.GetSize()});
        CHECK(rebuilt == after);
    }

    const int32 left[] = {1, 2, 3, 4, 5};
    const int32 right[] = {9, 8, 7, 6, 5};
    Array<SequenceDiffHunk> sentinel;
    sentinel.Add(SequenceDiffHunk{7, 8, 9, 10});
    CHECK(ComputeSequenceDiff<int32>({left, 5}, {right, 5}, sentinel, {}, 2) == SequenceDiffStatus::LimitExceeded);
    REQUIRE(sentinel.GetSize() == 1);
    CHECK(sentinel[0] == SequenceDiffHunk{7, 8, 9, 10});

    const BorrowedView<const int32> invalid(nullptr, 3);
    CHECK(ComputeSequenceDiff<int32>(invalid, {right, 5}, sentinel) == SequenceDiffStatus::InvalidInput);
    REQUIRE(sentinel.GetSize() == 1);
    CHECK(sentinel[0] == SequenceDiffHunk{7, 8, 9, 10});
}

TEST_CASE("Sequence diff supports custom nonthrowing equality", "[containers][diff]")
{
    struct Entry
    {
        int32 Key = 0;
        int32 Payload = 0;
    };
    const Entry before[] = {{1, 100}, {2, 200}, {3, 300}};
    const Entry after[] = {{1, 999}, {2, 200}, {4, 400}, {3, 300}};
    const auto byKey = [](const Entry& left, const Entry& right) noexcept { return left.Key == right.Key; };
    Array<SequenceDiffHunk> hunks;
    REQUIRE(ComputeSequenceDiff<Entry>({before, 3}, {after, 4}, hunks, byKey) == SequenceDiffStatus::Ok);
    REQUIRE(hunks.GetSize() == 1);
    CHECK(hunks[0] == SequenceDiffHunk{2, 0, 2, 1});
}
