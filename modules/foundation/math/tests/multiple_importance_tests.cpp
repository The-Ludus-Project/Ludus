#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/multiple_importance.hpp>
#include <ludus/foundation/math/scalar.hpp>

using namespace ludus::foundation;
namespace math = ludus::foundation::math;

namespace
{
constexpr usize HEURISTIC_COUNT = 4;
constexpr float32 PARTITION_TOLERANCE = 1e-6F;
constexpr float32 CUTOFF_THRESHOLD = 0.1F;
constexpr float32 FRACTIONAL_EXPONENT = 1.5F;

StaticArray<math::MultipleImportanceRule, HEURISTIC_COUNT> MakeRules() noexcept
{
    return {{
        math::MakeMultipleImportanceRule(math::MultipleImportanceHeuristic::Balance),
        math::MakeMultipleImportanceRule(math::MultipleImportanceHeuristic::Power),
        { .Heuristic = math::MultipleImportanceHeuristic::Cutoff, .Exponent = 0, .CutoffThreshold = CUTOFF_THRESHOLD },
        math::MakeMultipleImportanceRule(math::MultipleImportanceHeuristic::Maximum),
    }};
}
} // namespace

TEST_CASE("MIS weights of two and three strategies partition unity", "[math][multiple-importance]")
{
    constexpr usize DENSITY_COUNT = 6;
    const StaticArray<float32, DENSITY_COUNT> densities{{0.001F, 0.05F, 1, 3, 8, 0x1p100F}};
    for (const math::MultipleImportanceRule& rule : MakeRules())
    {
        for (const float32 p : densities)
        {
            for (const float32 q : densities)
            {
                const float32 pair = math::ComputeMultipleImportanceWeight(rule, p, q) +
                                     math::ComputeMultipleImportanceWeight(rule, q, p);
                CHECK(math::Abs(pair - 1) < PARTITION_TOLERANCE);
                for (const float32 r : densities)
                {
                    const float32 triple = math::ComputeMultipleImportanceWeight(rule, p, q, r) +
                                           math::ComputeMultipleImportanceWeight(rule, q, p, r) +
                                           math::ComputeMultipleImportanceWeight(rule, r, p, q);
                    CHECK(math::Abs(triple - 1) < PARTITION_TOLERANCE);
                }
            }
        }
    }
}

TEST_CASE("MIS heuristics match Veach and Guibas", "[math][multiple-importance]")
{
    const StaticArray<math::MultipleImportanceRule, HEURISTIC_COUNT> rules = MakeRules();
    CHECK(math::Abs(math::ComputeMultipleImportanceWeight(rules[0], 1, 3) - 0.25F) < PARTITION_TOLERANCE);
    CHECK(math::ComputeMultipleImportanceWeight(rules[0], 2, 1, 1) == 0.5F);
    CHECK(math::Abs(math::ComputeMultipleImportanceWeight(rules[1], 1, 3) - 0.1F) < PARTITION_TOLERANCE);
    CHECK(math::ComputeMultipleImportanceWeight(rules[1], 2, 1) == 0.8F);
    CHECK(math::ComputeMultipleImportancePowerWeight(2, 1) == 0.8F);
    CHECK(math::ComputeMultipleImportancePowerWeight(2, 0) == 1);
    // Cutoff: below 10% of the largest density a strategy gets nothing; above, the balance heuristic.
    CHECK(math::ComputeMultipleImportanceWeight(rules[2], 1, 20) == 0);
    CHECK(math::ComputeMultipleImportanceWeight(rules[2], 20, 1) == 1);
    CHECK(math::Abs(math::ComputeMultipleImportanceWeight(rules[2], 1, 3) - 0.25F) < PARTITION_TOLERANCE);
    // Maximum: the largest density takes the sample, and equal largest densities share it.
    CHECK(math::ComputeMultipleImportanceWeight(rules[3], 1, 3) == 0);
    CHECK(math::ComputeMultipleImportanceWeight(rules[3], 3, 1) == 1);
    CHECK(math::ComputeMultipleImportanceWeight(rules[3], 3, 3) == 0.5F);
    CHECK(math::ComputeMultipleImportanceWeight(rules[3], 3, 3, 1) == 0.5F);
    const math::MultipleImportanceRule fractional
    {
        .Heuristic = math::MultipleImportanceHeuristic::Power,
        .Exponent = FRACTIONAL_EXPONENT,
        .CutoffThreshold = 0,
    };
    const float64 sampled = math::Pow(1.0 / 4.0, 1.5);
    CHECK(math::Abs(static_cast<float64>(math::ComputeMultipleImportanceWeight(fractional, 1, 4)) -
                    sampled / (sampled + 1)) < 1e-6);
}

TEST_CASE("MIS weights drop absent strategies and reject invalid densities", "[math][multiple-importance]")
{
    const float32 infinity = std::numeric_limits<float32>::infinity();
    const float32 notANumber = std::numeric_limits<float32>::quiet_NaN();
    for (const math::MultipleImportanceRule& rule : MakeRules())
    {
        // A zero or negative other density is a strategy that cannot draw the sample.
        CHECK(math::ComputeMultipleImportanceWeight(rule, 2, 0) == 1);
        CHECK(math::ComputeMultipleImportanceWeight(rule, 2, -1) == 1);
        CHECK(math::ComputeMultipleImportanceWeight(rule, 2, 0, 0) == 1);
        CHECK(math::ComputeMultipleImportanceWeight(rule, 0, 2) == 0);
        CHECK(math::ComputeMultipleImportanceWeight(rule, -1, 2) == 0);
        CHECK(math::ComputeMultipleImportanceWeight(rule, infinity, 2) == 0);
        CHECK(math::ComputeMultipleImportanceWeight(rule, notANumber, 2) == 0);
        CHECK(math::ComputeMultipleImportanceWeight(rule, 2, infinity) == 0);
        CHECK(math::ComputeMultipleImportanceWeight(rule, 2, 1, notANumber) == 0);
        // Large finite densities neither overflow nor flush to zero.
        const float32 largest = std::numeric_limits<float32>::max();
        CHECK(math::Abs(math::ComputeMultipleImportanceWeight(rule, largest, largest) - 0.5F) < PARTITION_TOLERANCE);
    }
}

TEST_CASE("Invalid MIS rules return zero", "[math][multiple-importance]")
{
    const math::MultipleImportanceRule zeroExponent
    {
        .Heuristic = math::MultipleImportanceHeuristic::Power,
        .Exponent = 0,
        .CutoffThreshold = 0,
    };
    const math::MultipleImportanceRule largeThreshold
    {
        .Heuristic = math::MultipleImportanceHeuristic::Cutoff,
        .Exponent = 0,
        .CutoffThreshold = 2,
    };
    constexpr uint32 UNKNOWN_HEURISTIC = 4;
    const math::MultipleImportanceRule unknown
    {
        .Heuristic = static_cast<math::MultipleImportanceHeuristic>(UNKNOWN_HEURISTIC),
        .Exponent = 2,
        .CutoffThreshold = 0,
    };
    constexpr usize INVALID_RULE_COUNT = 3;
    const StaticArray<math::MultipleImportanceRule, INVALID_RULE_COUNT> invalidRules{
        {zeroExponent, largeThreshold, unknown}};
    for (const math::MultipleImportanceRule& rule : invalidRules)
    {
        CHECK(math::IsMultipleImportanceRuleValid(rule) == false);
        CHECK(math::ComputeMultipleImportanceWeight(rule, 1, 1) == 0);
    }
    for (const math::MultipleImportanceRule& rule : MakeRules())
    {
        CHECK(math::IsMultipleImportanceRuleValid(rule) == true);
    }
}
