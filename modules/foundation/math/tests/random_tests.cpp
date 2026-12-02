// PCG32 known-answer sequence, bounded sampling edges, float mapping, state
// save/restore and non-consumption on invalid input.

#include <ludus/foundation/math/random.hpp>

#include <ludus/foundation/containers/static_array.hpp>

#include <catch2/catch_test_macros.hpp>

#include <limits>

using namespace ludus::foundation::math;
using ludus::foundation::BorrowedView;
using ludus::foundation::StaticArray;
using ludus::foundation::usize;

TEST_CASE("PCG32 known-answer sequence for seed=42 selector=54", "[math][random]")
{
    RandomStream rng;
    REQUIRE(rng.TryReseed(42, 54));
    const uint32 expected[6] = {0xa15c02b7u, 0x7b47f409u, 0xba1d3330u, 0x83d2f293u, 0xbfa4784bu, 0xcbed606eu};
    for (uint32 e : expected)
    {
        REQUIRE(rng.NextUInt32() == e);
    }
}

TEST_CASE("Bounded sampling: bound=1 is always 0; bound=0 is invalid and non-consuming", "[math][random]")
{
    RandomStream rng;
    const RandomState before = rng.GetState();
    uint32 out = 99u;
    REQUIRE(rng.TryNextBounded(0u, out) == MathStatus::InvalidArgument);
    REQUIRE(out == 99u); // output unchanged
    const RandomState after = rng.GetState();
    REQUIRE(before.State == after.State);
    REQUIRE(before.Increment == after.Increment); // stream unchanged

    REQUIRE(rng.TryNextBounded(1u, out) == MathStatus::Success);
    REQUIRE(out == 0u);
}

TEST_CASE("Bounded sampling stays within range for large bounds", "[math][random]")
{
    RandomStream rng;
    REQUIRE(rng.TryReseed(7, 1));
    for (int i = 0; i < 10000; ++i)
    {
        uint32 out = 0u;
        REQUIRE(rng.TryNextBounded(1000u, out) == MathStatus::Success);
        REQUIRE(out < 1000u);
    }
    // Bound = UINT32_MAX still works.
    uint32 out = 0u;
    REQUIRE(rng.TryNextBounded(0xffffffffu, out) == MathStatus::Success);
    REQUIRE(out < 0xffffffffu);
}

TEST_CASE("NextFloat01 is in [0,1) deterministically", "[math][random]")
{
    RandomStream rng;
    for (int i = 0; i < 100000; ++i)
    {
        const float f = rng.NextFloat01();
        REQUIRE(f >= 0.0f);
        REQUIRE(f < 1.0f);
    }
}

TEST_CASE("State save/restore replay is bit-exact; bad state rejected non-destructively", "[math][random]")
{
    RandomStream rng;
    (void)rng.NextUInt32();
    const RandomState saved = rng.GetState();
    const uint32 a = rng.NextUInt32();
    const uint32 b = rng.NextUInt32();

    RandomStream replay;
    REQUIRE(replay.TryRestore(saved) == MathStatus::Success);
    REQUIRE(replay.NextUInt32() == a);
    REQUIRE(replay.NextUInt32() == b);

    // Even increment rejected without changing the stream.
    RandomState evenInc = saved;
    evenInc.Increment &= ~1ull;
    const RandomState pre = replay.GetState();
    REQUIRE(replay.TryRestore(evenInc) == MathStatus::InvalidArgument);
    REQUIRE(replay.GetState().State == pre.State);
    REQUIRE(replay.GetState().Increment == pre.Increment);

    // Wrong version rejected.
    RandomState wrongVersion = saved;
    wrongVersion.Version = 2;
    REQUIRE(replay.TryRestore(wrongVersion) == MathStatus::InvalidArgument);
}

TEST_CASE("Selector above 2^63-1 is rejected and leaves the stream unchanged", "[math][random]")
{
    RandomStream rng;
    const RandomState before = rng.GetState();
    REQUIRE_FALSE(rng.TryReseed(1, 0x8000000000000000ull));
    const RandomState after = rng.GetState();
    REQUIRE(before.State == after.State);
    REQUIRE(before.Increment == after.Increment);
}

TEST_CASE("Every small weighted ticket maps to its expanded stable ID", "[math][random][weighted]")
{
    // Thanks to K. Rustan M. Leino, Accessible Software Verification with Dafny, IEEE Software 34(6),
    // doi:10.1109/MS.2017.4121212, for motivating an explicit invariant and a bounded executable model.
    constexpr usize ENTRY_COUNT = 5;
    constexpr uint32 WEIGHT_RADIX = 3;
    constexpr uint32 TABLE_COUNT = 243; // All 3^5 ordered tables, including zero-width intervals.
    constexpr usize MAX_TICKETS = ENTRY_COUNT * (WEIGHT_RADIX - 1);
    constexpr StaticArray<uint32, ENTRY_COUNT> STABLE_IDS{{41, 12, 78, 3, 27}};
    for (uint32 table = 1; table < TABLE_COUNT; ++table)
    {
        CAPTURE(table);
        StaticArray<uint32, ENTRY_COUNT> weights{};
        StaticArray<uint32, MAX_TICKETS> expanded{};
        usize ticketCount = 0;
        uint32 digits = table;
        for (usize index = 0; index < ENTRY_COUNT; ++index)
        {
            const uint32 weight = digits % WEIGHT_RADIX;
            weights[index] = weight;
            digits /= WEIGHT_RADIX;
            for (uint32 copy = 0; copy < weight; ++copy)
            {
                expanded[ticketCount++] = STABLE_IDS[index];
            }
        }
        for (uint32 ticket = 0; ticket < ticketCount; ++ticket)
        {
            CAPTURE(ticket);
            usize selected = ENTRY_COUNT;
            REQUIRE(TrySelectWeightedIndex({weights.GetData(), weights.GetSize()}, ticket, selected) ==
                    MathStatus::Success);
            REQUIRE(selected < ENTRY_COUNT);
            CHECK(weights[selected] > 0);
            CHECK(STABLE_IDS[selected] == expanded[ticket]);
        }
    }
}

TEST_CASE("Weighted admission checks the full uint32 total and preserves failed draws", "[math][random][weighted]")
{
    constexpr usize ENTRY_COUNT = 2;
    constexpr uint32 MAX_WEIGHT = std::numeric_limits<uint32>::max();
    constexpr StaticArray<uint32, ENTRY_COUNT> AT_MAXIMUM{{1, MAX_WEIGHT - 1}};
    constexpr StaticArray<uint32, ENTRY_COUNT> OVER_MAXIMUM{{1, MAX_WEIGHT}};
    constexpr StaticArray<uint32, ENTRY_COUNT> ALL_ZERO{};
    constexpr StaticArray<uint32, ENTRY_COUNT> STABLE_IDS{{90, 23}};
    constexpr usize UNTOUCHED = STABLE_IDS.GetSize();
    const BorrowedView<const uint32> valid{AT_MAXIMUM.GetData(), AT_MAXIMUM.GetSize()};
    const BorrowedView<const uint32> overflow{OVER_MAXIMUM.GetData(), OVER_MAXIMUM.GetSize()};
    const BorrowedView<const uint32> zero{ALL_ZERO.GetData(), ALL_ZERO.GetSize()};

    uint32 total = 0;
    REQUIRE(TryGetWeightTotal(valid, total) == MathStatus::Success);
    CHECK(total == MAX_WEIGHT);
    CHECK(TryGetWeightTotal(overflow, total) == MathStatus::OutOfRange);
    CHECK(total == MAX_WEIGHT);

    usize selected = UNTOUCHED;
    CHECK(TrySelectWeightedIndex(valid, MAX_WEIGHT, selected) == MathStatus::InvalidArgument);
    CHECK(TrySelectWeightedIndex(overflow, 0, selected) == MathStatus::OutOfRange);
    CHECK(selected == UNTOUCHED);
    REQUIRE(TrySelectWeightedIndex(valid, MAX_WEIGHT - 1, selected) == MathStatus::Success);
    CHECK(selected == 1);

    RandomStream stream;
    const RandomState before = stream.GetState();
    selected = UNTOUCHED;
    CHECK(TryNextWeightedIndex(overflow, stream, selected) == MathStatus::OutOfRange);
    CHECK(TryNextWeightedIndex(zero, stream, selected) == MathStatus::InvalidArgument);
    CHECK(TryNextWeightedIndex({}, stream, selected) == MathStatus::InvalidArgument);
    CHECK(TryNextWeightedIndex({nullptr, 1}, stream, selected) == MathStatus::InvalidArgument);
    CHECK(selected == UNTOUCHED);
    CHECK(stream.GetState().State == before.State);
    CHECK(stream.GetState().Increment == before.Increment);
    CHECK(stream.GetState().Version == before.Version);

    RandomStream control;
    REQUIRE(control.TryRestore(before) == MathStatus::Success);
    usize expected = UNTOUCHED;
    REQUIRE(TryNextWeightedIndex(valid, control, expected) == MathStatus::Success);
    REQUIRE(TryNextWeightedIndex(valid, stream, selected) == MathStatus::Success);
    CHECK(STABLE_IDS[selected] == STABLE_IDS[expected]);
    CHECK(stream.GetState().State == control.GetState().State);
    CHECK(stream.GetState().Increment == control.GetState().Increment);
}

TEST_CASE("Weighted stream v1 consumes exactly the accepted ticket and rejection draws", "[math][random][weighted]")
{
    STATIC_REQUIRE(INTEGER_WEIGHTED_SELECTION_VERSION == 1);
    constexpr uint32 FIRST_INTERVAL = 0x20000000u;
    constexpr uint32 TOTAL = 0x80000001u;
    constexpr usize ENTRY_COUNT = 3;
    constexpr StaticArray<uint32, ENTRY_COUNT> WEIGHTS{{0, FIRST_INTERVAL, TOTAL - FIRST_INTERVAL}};
    constexpr StaticArray<uint32, ENTRY_COUNT> SINGLETON{{0, 1, 0}};

    RandomStream stream;
    REQUIRE(stream.TryReseed(42, 54) == true);
    REQUIRE(stream.NextUInt32() == 0xa15c02b7u);
    const RandomState before = stream.GetState();
    // PCG golden word 0x7b47f409 falls below the rejection threshold 0x7fffffff.
    // 0xba1d3330 is accepted and its ticket is in the second positive interval.
    usize selected = 0;
    REQUIRE(TryNextWeightedIndex({WEIGHTS.GetData(), WEIGHTS.GetSize()}, stream, selected) == MathStatus::Success);
    CHECK(selected == 2);
    CHECK(stream.NextUInt32() == 0x83d2f293u);

    REQUIRE(stream.TryRestore(before) == MathStatus::Success);
    REQUIRE(TryNextWeightedIndex({SINGLETON.GetData(), SINGLETON.GetSize()}, stream, selected) == MathStatus::Success);
    CHECK(selected == 1);
    CHECK(stream.NextUInt32() == 0xba1d3330u);
}
