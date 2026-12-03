#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/prepared_categorical.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <limits>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
using namespace ludus::foundation::math;
} // namespace

TEST_CASE("Prepared categorical tickets match the evaluated mass and ordered support", "[math][categorical]")
{
    const float32 weights[] = {0, 1, 0, 3, 7, 0};
    PreparedCategoricalTable table;
    REQUIRE(TryPrepareCategorical(weights, table) == MathStatus::Success);
    const BorrowedView<const uint32> words = table.GetWords();
    REQUIRE(words.GetSize() == LUDUS_PREPARED_CATEGORICAL_WORD_COUNT);
    CHECK(words[LUDUS_PREPARED_CATEGORICAL_VERSION_WORD] == LUDUS_PREPARED_CATEGORICAL_VERSION);
    CHECK(words[LUDUS_PREPARED_CATEGORICAL_COUNT_WORD] == 6);

    uint32 lower = 0;
    float64 sum = 0;
    for (uint32 index = 0; index < 6; ++index)
    {
        const uint32 upper = words[LUDUS_PREPARED_CATEGORICAL_FIRST_BOUND_WORD + index];
        const float32 pmf = table.EvaluatePmf(index);
        CHECK(pmf == static_cast<float32>(upper - lower) / LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT);
        CHECK(Abs(pmf - weights[index] / 11.0F) < 3e-7F);
        if (weights[index] > 0)
        {
            REQUIRE(upper > lower);
            uint32 selected = 0;
            REQUIRE(table.TrySelect(lower, selected));
            CHECK(selected == index);
            REQUIRE(table.TrySelect(upper - 1, selected));
            CHECK(selected == index);
        }
        else
        {
            CHECK(upper == lower);
        }
        lower = upper;
        sum += static_cast<float64>(pmf);
    }
    CHECK(lower == LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT);
    CHECK(sum == 1);
}

TEST_CASE("Prepared categorical publication preserves a live table on failed replacement", "[math][categorical]")
{
    const float32 seed[] = {0, 1};
    const float32 zero[] = {-0.0F, 0};
    const float32 negative[] = {1, -1};
    const float32 infinity[] = {1, std::numeric_limits<float32>::infinity()};
    const float32 nan[] = {1, std::numeric_limits<float32>::quiet_NaN()};
    const float32 oversized[LUDUS_PREPARED_CATEGORICAL_CAPACITY + 1]{};
    constexpr uint32 SENTINEL = 123;
    uint32 selected = SENTINEL;
    PreparedCategoricalTable table;
    CHECK(table.EvaluatePmf(0) == 0);
    CHECK_FALSE(table.TrySelect(0, selected));
    CHECK(selected == SENTINEL);
    REQUIRE(TryPrepareCategorical(seed, table) == MathStatus::Success);
    CHECK(TryPrepareCategorical({}, table) == MathStatus::Degenerate);
    CHECK(TryPrepareCategorical(zero, table) == MathStatus::Degenerate);
    CHECK(TryPrepareCategorical(negative, table) == MathStatus::InvalidArgument);
    CHECK(TryPrepareCategorical(infinity, table) == MathStatus::NonFiniteInput);
    CHECK(TryPrepareCategorical(nan, table) == MathStatus::NonFiniteInput);
    CHECK(TryPrepareCategorical(oversized, table) == MathStatus::InvalidArgument);
    CHECK(TryPrepareCategorical({nullptr, 1}, table) == MathStatus::InvalidArgument);
    CHECK_FALSE(table.TrySelect(LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT, selected));
    CHECK(selected == SENTINEL);
    REQUIRE(table.TrySelect(0, selected));
    CHECK(selected == 1);
    CHECK(table.EvaluatePmf(0) == 0);
    CHECK(table.EvaluatePmf(1) == 1);
    CHECK(table.EvaluatePmf(2) == 0);
}

TEST_CASE("Prepared categorical supports subnormal weights and sums above binary32 range", "[math][categorical]")
{
    constexpr float32 LEAST = std::numeric_limits<float32>::denorm_min();
    constexpr float32 MOST = std::numeric_limits<float32>::max();
    constexpr float32 MIN_PMF = 1.0F / LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT;
    const float32 wide[] = {LEAST, MOST, 0, MOST, LEAST};
    PreparedCategoricalTable table;
    REQUIRE(TryPrepareCategorical(wide, table) == MathStatus::Success);
    CHECK(table.EvaluatePmf(0) == MIN_PMF);
    CHECK(Abs(table.EvaluatePmf(1) - 0.5F) <= MIN_PMF);
    CHECK(table.EvaluatePmf(2) == 0);
    CHECK(Abs(table.EvaluatePmf(3) - 0.5F) <= MIN_PMF);
    CHECK(table.EvaluatePmf(4) == MIN_PMF);
    const float32 tiny[] = {LEAST, LEAST * 2};
    REQUIRE(TryPrepareCategorical(tiny, table) == MathStatus::Success);
    CHECK(Abs(table.EvaluatePmf(0) - 1.0F / 3) <= MIN_PMF);
    CHECK(Abs(table.EvaluatePmf(1) - 2.0F / 3) <= MIN_PMF);
}
