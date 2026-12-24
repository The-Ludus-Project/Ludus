#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/complex.hpp>
#include <ludus/foundation/math/double_float.hpp>
#include <ludus/foundation/math/multiple_importance.hpp>
#include <ludus/foundation/math/ray_triangle.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/stochastic_pairwise_mis.hpp>
#include <ludus/foundation/math/weighted_reservoir.hpp>

#include "random_parity_layout.h"

#include <cstring>

// Case corpus and comparison for FoundationMath's shader ports of addressed
// random v1 (modules/foundation/math/shaders/math.slang) and the weighted
// reservoir (shaders/weighted_reservoir.slang); see
// docs/architecture/randomness.md#gpu-addressed-sampling. Shared by the native
// renderer test (gpu_random_tests.cpp) and the WebGPU browser fixture
// (random_parity.cpp) so every backend checks the same cases. Every expected
// value comes from the CPU reference or a pinned known answer, never from a GPU.
namespace ludus::tests::random_parity
{
namespace math = ludus::foundation::math;
using foundation::Array;
using foundation::BorrowedView;
using foundation::float32;
using foundation::float64;
using foundation::StaticArray;
using foundation::uint16;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;

/// Mismatches recorded in detail by CompareResults; the total count is unbounded.
inline constexpr usize MAX_REPORTED_MISMATCHES = 16;
/// Floating-point lanes pass within this multiple of max(1, |CPU result|), and multiple importance
/// weights within this multiple of the weight. Complex lanes also report against it alone, without the
/// sine/cosine allowance, in ComplexPrecision.
inline constexpr float32 PARITY_RELATIVE_TOLERANCE = 1e-5F;

/// One kernel input: (kind, key low, key high, bound) then a kind-specific operand.
struct ParityCase final
{
    math::RandomBlock Header;
    math::RandomBlock Operand;
};
static_assert(sizeof(ParityCase) == LUDUS_RANDOM_PARITY_WORDS_PER_CASE * sizeof(math::RandomBlock));

/// One kernel case with the result the GPU must reproduce; named fields keep the
/// operand and expected words from being exchanged.
struct ParityEntry final
{
    uint32 Kind = LUDUS_RANDOM_PARITY_CASE_PADDING;
    math::RandomKey Key;
    uint32 Bound = 0;
    math::RandomBlock Operand;
    math::RandomBlock Expected;
};

/// Kernel inputs and the expected result of each, in dispatch order.
class ParityCorpus final
{
public:
    void Add(const ParityEntry& entry) noexcept
    {
        const ParityCase item
        {
            .Header = {{entry.Kind,
                        static_cast<uint32>(entry.Key.Value),
                        static_cast<uint32>(entry.Key.Value >> 32u),
                        entry.Bound}},
            .Operand = entry.Operand,
        };
        if (mCases.TryAdd(item) == false || mExpected.TryAdd(entry.Expected) == false)
        {
            mHasFailedAllocation = true;
        }
    }
    void AddSample(math::RandomKey key, uint64 scope, uint32 event, uint32 dimension, uint32 bound) noexcept
    {
        // An out-of-range dimension must alias dimension % 65536, as CPU uint16
        // narrowing does, and never a retry attempt; bounded sampling rejects it.
        const bool isInRange = dimension <= math::RandomMaxDimension;
        const math::RandomAddress address{scope, event, static_cast<uint16>(dimension)};
        const uint32 raw = math::SampleUInt32(key, address);
        const float32 sample = math::SampleFloat01(key, address);
        uint32 sampleBits = 0;
        std::memcpy(&sampleBits, &sample, sizeof(sampleBits));
        uint32 bounded = 0;
        uint32 flags = isInRange == true ? LUDUS_RANDOM_PARITY_IS_IN_RANGE : 0u;
        if (isInRange == true && math::TrySampleBounded(key, address, bound, bounded) == math::MathStatus::Success)
        {
            flags |= LUDUS_RANDOM_PARITY_IS_SAMPLED;
        }
        else
        {
            bounded = 0;
        }
        Add(
        {
            .Kind = LUDUS_RANDOM_PARITY_CASE_SAMPLE,
            .Key = key,
            .Bound = bound,
            .Operand = {{static_cast<uint32>(scope), static_cast<uint32>(scope >> 32u), event, dimension}},
            .Expected = {{raw, sampleBits, bounded, flags}},
        });
    }
    void AddMultiply(uint32 a, uint32 b) noexcept
    {
        const uint64 product = static_cast<uint64>(a) * b;
        Add(
        {
            .Kind = LUDUS_RANDOM_PARITY_CASE_MULTIPLY,
            .Key = {},
            .Bound = 0,
            .Operand = {{a, b, 0, 0}},
            .Expected = {{static_cast<uint32>(product), static_cast<uint32>(product >> 32u), 0, 0}},
        });
    }
    /// Streams candidates through the CPU reservoir until one is rejected, then adds
    /// the reservoir case and one candidate case per entry for the kernel to replay.
    /// @param selectedTarget Target passed to the contribution weight. Callers keep
    ///        M * target a power of two, or make the quotient fail or underflow, so
    ///        every backend's FP32 division agrees with the CPU.
    /// @return False when more than LUDUS_RANDOM_PARITY_MAX_RESERVOIR_CANDIDATES
    ///         candidates are supplied; the corpus is then unchanged.
    [[nodiscard]] bool TryAddReservoir(BorrowedView<const math::ReservoirCandidate> candidates,
                                       float32 selectedTarget) noexcept
    {
        if (candidates.IsValid() == false || candidates.GetSize() > LUDUS_RANDOM_PARITY_MAX_RESERVOIR_CANDIDATES)
        {
            return false;
        }
        math::WeightedReservoir reservoir;
        uint32 flags = 0;
        for (usize i = 0; i < candidates.GetSize(); ++i)
        {
            bool isSelected = false;
            if (math::TryAddReservoirCandidate(candidates[i], reservoir, isSelected) != math::MathStatus::Success)
            {
                flags |= LUDUS_RANDOM_PARITY_RESERVOIR_IS_REJECTED;
                break;
            }
            if (isSelected == true)
            {
                flags |= 1u << (LUDUS_RANDOM_PARITY_RESERVOIR_SELECTED_SHIFT + i);
            }
        }
        flags |= reservoir.GetCandidateCount();
        if (reservoir.HasSelection() == true)
        {
            flags |= LUDUS_RANDOM_PARITY_RESERVOIR_HAS_SELECTION;
        }
        float32 contribution = 0.0f;
        if ((flags & LUDUS_RANDOM_PARITY_RESERVOIR_IS_REJECTED) == 0u &&
            math::TryComputeReservoirContributionWeight(reservoir, selectedTarget, contribution) ==
                math::MathStatus::Success)
        {
            flags |= LUDUS_RANDOM_PARITY_RESERVOIR_HAS_CONTRIBUTION;
        }
        Add(
        {
            .Kind = LUDUS_RANDOM_PARITY_CASE_RESERVOIR,
            .Key = {},
            .Bound = static_cast<uint32>(candidates.GetSize()),
            .Operand = {{GetFloatBits(selectedTarget), 0, 0, 0}},
            .Expected = {{reservoir.GetSelectedIndex(),
                          GetFloatBits(reservoir.GetWeightSum()),
                          GetFloatBits(contribution),
                          flags}},
        });
        for (usize i = 0; i < candidates.GetSize(); ++i)
        {
            Add(
            {
                .Kind = LUDUS_RANDOM_PARITY_CASE_RESERVOIR_CANDIDATE,
                .Key = {},
                .Bound = 0,
                .Operand = {{GetFloatBits(candidates[i].Weight), GetFloatBits(candidates[i].Ticket), 0, 0}},
                .Expected = {},
            });
        }
        return true;
    }
    void PadToGroup() noexcept
    {
        while (mCases.GetSize() % LUDUS_RANDOM_PARITY_GROUP_SIZE != 0 && mHasFailedAllocation == false)
        {
            Add({ .Kind = LUDUS_RANDOM_PARITY_CASE_PADDING, .Key = {}, .Bound = 0, .Operand = {}, .Expected = {} });
        }
    }
    [[nodiscard]] bool HasFailedAllocation() const noexcept
    {
        return mHasFailedAllocation;
    }
    [[nodiscard]] const Array<ParityCase>& GetCases() const noexcept
    {
        return mCases;
    }
    [[nodiscard]] const Array<math::RandomBlock>& GetExpected() const noexcept
    {
        return mExpected;
    }
    /// Kernel input size; the result buffer holds one RandomBlock per case.
    [[nodiscard]] usize GetCaseBytes() const noexcept
    {
        return mCases.GetSize() * sizeof(ParityCase);
    }
    [[nodiscard]] usize GetResultBytes() const noexcept
    {
        return mCases.GetSize() * sizeof(math::RandomBlock);
    }
    /// Compute workgroups that cover every case; PadToGroup makes the division exact.
    [[nodiscard]] uint32 GetGroupCount() const noexcept
    {
        return static_cast<uint32>(mCases.GetSize() / LUDUS_RANDOM_PARITY_GROUP_SIZE);
    }

private:
    [[nodiscard]] static uint32 GetFloatBits(float32 value) noexcept
    {
        uint32 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        return bits;
    }

    Array<ParityCase> mCases;
    Array<math::RandomBlock> mExpected;
    bool mHasFailedAllocation = false;
};

[[nodiscard]] inline float32 MakeFloat(uint32 bits) noexcept
{
    float32 value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

/// Adds the weighted-reservoir cases: shader constants, every ticket tuple of an
/// exact-frequency grid, addressed RIS streams, and zero, boundary, flush,
/// rejection and contribution-weight edge cases. Every successful contribution
/// weight divides by a power of two M * target, which all backends divide
/// exactly, or underflows to zero.
/// @return False when the CPU reference cannot produce a key or a stream is too long.
[[nodiscard]] inline bool TryAddReservoirCases(ParityCorpus& outCorpus) noexcept
{
    using math::ReservoirCandidate;
    uint32 minimumWeightBits = 0;
    std::memcpy(&minimumWeightBits, &math::WEIGHTED_RESERVOIR_MINIMUM_WEIGHT, sizeof(minimumWeightBits));
    outCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_RESERVOIR_CONSTANTS,
        .Key = {},
        .Bound = 0,
        .Operand = {},
        .Expected = {{math::WEIGHTED_RESERVOIR_SELECTION_VERSION, minimumWeightBits, 0, 0}},
    });

    // Weights 1:2:0:3 with midpoint tickets (k + 1/2) / 6: six is a multiple of
    // every prefix sum, so the 1296 streams select 216:432:0:648 exactly, as the
    // FoundationMath unit test proves on the CPU.
    constexpr usize GRID_CANDIDATE_COUNT = 4;
    constexpr uint32 GRID_TICKET_COUNT = 6;
    const StaticArray<float32, GRID_CANDIDATE_COUNT> gridWeights = {1.0f, 2.0f, 0.0f, 3.0f};
    for (uint32 tuple = 0; tuple < GRID_TICKET_COUNT * GRID_TICKET_COUNT * GRID_TICKET_COUNT * GRID_TICKET_COUNT;
         ++tuple)
    {
        StaticArray<ReservoirCandidate, GRID_CANDIDATE_COUNT> candidates{};
        uint32 digits = tuple;
        for (usize i = 0; i < GRID_CANDIDATE_COUNT; ++i)
        {
            const float32 ticket = (static_cast<float32>(digits % GRID_TICKET_COUNT) + 0.5f) / GRID_TICKET_COUNT;
            candidates[i] = { .Weight = gridWeights[i], .Ticket = ticket };
            digits /= GRID_TICKET_COUNT;
        }
        if (outCorpus.TryAddReservoir({candidates.GetData(), GRID_CANDIDATE_COUNT}, 0.5f) == false)
        {
            return false;
        }
    }

    // Addressed RIS streams as the many-area-light layout uses them: candidate i
    // draws its weight and ticket from dimensions 12 + 2i and 13 + 2i. Weights are
    // general FP32 values, with about one in eight zero; M * target = 1.
    math::RandomKey key;
    if (math::TryMakeRandomKey(42, 7, key) != math::MathStatus::Success)
    {
        return false;
    }
    constexpr usize STREAM_CANDIDATE_COUNT = LUDUS_RANDOM_PARITY_MAX_RESERVOIR_CANDIDATES;
    constexpr uint64 STREAM_COUNT = 256;
    for (uint64 scope = 0; scope < STREAM_COUNT; ++scope)
    {
        StaticArray<ReservoirCandidate, STREAM_CANDIDATE_COUNT> candidates{};
        for (usize i = 0; i < STREAM_CANDIDATE_COUNT; ++i)
        {
            const uint16 dimension = static_cast<uint16>(12u + 2u * i);
            const float32 weightSample = math::SampleFloat01(key, {scope, 0, dimension});
            candidates[i] =
            {
                .Weight = weightSample < 0.125f ? 0.0f : weightSample * 8.0f,
                .Ticket = math::SampleFloat01(key, {scope, 0, static_cast<uint16>(dimension + 1u)}),
            };
        }
        if (outCorpus.TryAddReservoir({candidates.GetData(), STREAM_CANDIDATE_COUNT}, 0.125f) == false)
        {
            return false;
        }
    }

    // Edge streams. Target bits that an empty reservoir never examines are NaN.
    const float32 maxTicket = 1.0f - 0x1p-24f;
    const float32 largest = MakeFloat(0x7f7fffffu);
    const float32 notANumber = MakeFloat(0x7fc00000u);
    const ReservoirCandidate zeroTotal[] = {
        { .Weight = 0.0f, .Ticket = 0.0f },
        { .Weight = MakeFloat(0x80000000u), .Ticket = 0.5f },
        { .Weight = MakeFloat(0x00000001u), .Ticket = 0.0f },
        { .Weight = MakeFloat(0x00800000u), .Ticket = 0.0f },
        { .Weight = MakeFloat(0x0c7fffffu), .Ticket = 0.0f },
    };
    const ReservoirCandidate single[] = {{ .Weight = 3.0f, .Ticket = maxTicket }};
    const ReservoirCandidate strictBoundary[] = {
        { .Weight = 1.0f, .Ticket = 0.75f },
        { .Weight = 1.0f, .Ticket = 0.5f },
    };
    const ReservoirCandidate belowBoundary[] = {
        { .Weight = 1.0f, .Ticket = 0.75f },
        { .Weight = 1.0f, .Ticket = 0.49999997f },
    };
    // Unflushed, the subnormal ticket would give 2^-140 * 2^120 = 2^-20 and reject 2^-30.
    const ReservoirCandidate subnormalTicket[] = {
        { .Weight = 0x1p120f, .Ticket = MakeFloat(0x80000000u) },
        { .Weight = 0x1p-30f, .Ticket = 0x1p-140f },
    };
    if (outCorpus.TryAddReservoir({}, notANumber) == false ||
        outCorpus.TryAddReservoir(zeroTotal, notANumber) == false || outCorpus.TryAddReservoir(single, 4.0f) == false ||
        outCorpus.TryAddReservoir(strictBoundary, 1.0f) == false ||
        outCorpus.TryAddReservoir(belowBoundary, 1.0f) == false ||
        outCorpus.TryAddReservoir(subnormalTicket, 0x1p100f) == false)
    {
        return false;
    }
    // The first positive weight is selected even at the largest ticket.
    const float32 firstWeights[] =
        {MakeFloat(0x0c800000u), MakeFloat(0x0c800001u), MakeFloat(0x0cffffffu), 0.1f, MakeFloat(0x3fffffffu), largest};
    for (const float32 weight : firstWeights)
    {
        const ReservoirCandidate first[] = {
            { .Weight = 0.0f, .Ticket = 0.0f },
            { .Weight = weight, .Ticket = maxTicket },
        };
        if (outCorpus.TryAddReservoir(first, 0.5f) == false)
        {
            return false;
        }
    }
    // Rejected candidates stop the stream; the trailing candidate is never streamed.
    const ReservoirCandidate rejected[] = {
        { .Weight = notANumber, .Ticket = 0.5f },
        { .Weight = MakeFloat(0x7f800000u), .Ticket = 0.5f },
        { .Weight = MakeFloat(0xff800000u), .Ticket = 0.5f },
        { .Weight = -1.0f, .Ticket = 0.5f },
        { .Weight = MakeFloat(0x80000001u), .Ticket = 0.5f },
        { .Weight = 1.0f, .Ticket = 1.0f },
        { .Weight = 1.0f, .Ticket = 2.0f },
        { .Weight = 1.0f, .Ticket = -0.25f },
        { .Weight = 1.0f, .Ticket = notANumber },
        { .Weight = 1.0f, .Ticket = MakeFloat(0x7f800000u) },
        { .Weight = 1.0f, .Ticket = MakeFloat(0x80000001u) },
        { .Weight = largest, .Ticket = 0.0f },
    };
    for (const ReservoirCandidate& candidate : rejected)
    {
        const ReservoirCandidate stream[] = {
            { .Weight = largest, .Ticket = 0.25f },
            { .Weight = 0.0f, .Ticket = 0.5f },
            candidate,
            { .Weight = 1.0f, .Ticket = 0.0f },
        };
        if (outCorpus.TryAddReservoir(stream, 1.0f) == false)
        {
            return false;
        }
    }
    // Contribution weights: invalid targets, overflow of M * target and of the
    // quotient, and subnormal quotients flushed to zero.
    const ReservoirCandidate two[] = {{ .Weight = 2.0f, .Ticket = 0.5f }};
    const float32 targets[] = {0.0f,
                               MakeFloat(0x80000000u),
                               -1.0f,
                               notANumber,
                               MakeFloat(0x7f800000u),
                               MakeFloat(0x00000001u),
                               MakeFloat(0x00800000u),
                               largest};
    for (const float32 target : targets)
    {
        if (outCorpus.TryAddReservoir(two, target) == false)
        {
            return false;
        }
    }
    const ReservoirCandidate twoCandidates[] = {
        { .Weight = 2.0f, .Ticket = 0.5f },
        { .Weight = 0.0f, .Ticket = 0.5f },
    };
    const ReservoirCandidate huge[] = {{ .Weight = 0x1p100f, .Ticket = 0.0f }};
    const ReservoirCandidate minimum[] = {{ .Weight = 0x1p-102f, .Ticket = 0.0f }};
    return outCorpus.TryAddReservoir(twoCandidates, largest) == true &&
           outCorpus.TryAddReservoir(huge, 0x1p-100f) == true && outCorpus.TryAddReservoir(minimum, 0x1p30f) == true;
}

/// Builds the full corpus: Random123 and Ludus v1 known answers, layout
/// constants, forced retry-loop boundaries, endpoint floats, live CPU parity for
/// raw/float/bounded samples, MultiplyWide limb sweeps and the weighted-reservoir
/// cases, padded to whole workgroups.
/// @return False when allocation fails or the CPU reference disagrees with a
///         pinned key derivation; the corpus is then unusable.
// Installed CPU API drives the same standalone include corpus on native and WebGPU backends.
inline uint32 GetPairwiseBits(float32 value) noexcept
{
    uint32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}
inline void AddPairwiseCase(ParityCorpus& inoutCorpus,
                            uint32 kind,
                            float32 first,
                            float32 second,
                            float32 third,
                            math::RandomBlock operand) noexcept
{
    float32 a = -1;
    float32 b = -1;
    float32 c = -1;
    uint32 flags = 0;
    float32 x = 0;
    float32 y = 0;
    float32 w = 0;
    std::memcpy(&x, &operand.Values[0], sizeof(x));
    std::memcpy(&y, &operand.Values[1], sizeof(y));
    std::memcpy(&w, &operand.Values[3], sizeof(w));
    if (kind == LUDUS_RANDOM_PARITY_CASE_PAIRWISE_MIS)
    {
        if (math::TryComputePairwiseNeighborMis(first, second, third, x, y, a) == math::MathStatus::Success)
            flags |= LUDUS_PAIRWISE_PARITY_FIRST_SUCCESS;
        if (math::TryComputePairwiseCanonicalTerm(first, second, third, x, y, b) == math::MathStatus::Success)
            flags |= LUDUS_PAIRWISE_PARITY_SECOND_SUCCESS;
        if (math::TryComputePairwiseCanonicalBase(second, third, c) == math::MathStatus::Success)
            flags |= LUDUS_PAIRWISE_PARITY_THIRD_SUCCESS;
    }
    else if (kind == LUDUS_RANDOM_PARITY_CASE_PAIRWISE_WEIGHT)
    {
        if (math::TryComputeStochasticMisWeight(first, second, operand.Values[2], a) == math::MathStatus::Success)
            flags |= LUDUS_PAIRWISE_PARITY_FIRST_SUCCESS;
        if (math::TryComputePairwiseResamplingWeight(first, x, y, third, b) == math::MathStatus::Success)
            flags |= LUDUS_PAIRWISE_PARITY_SECOND_SUCCESS;
        if (math::TryComputePairwiseContributionWeight(x, w, c) == math::MathStatus::Success)
            flags |= LUDUS_PAIRWISE_PARITY_THIRD_SUCCESS;
    }
    else
    {
        if (math::TryComputePairwiseShiftedTarget(x, y, a) == math::MathStatus::Success)
            flags |= LUDUS_PAIRWISE_PARITY_FIRST_SUCCESS;
        if (math::TryComputePairwiseConfidenceScale(GetPairwiseBits(second), GetPairwiseBits(third), b) ==
            math::MathStatus::Success)
            flags |= LUDUS_PAIRWISE_PARITY_SECOND_SUCCESS;
    }
    inoutCorpus.Add(
    {
        .Kind = kind,
        .Key = math::RandomKey{uint64{GetPairwiseBits(first)} | (uint64{GetPairwiseBits(second)} << 32)},
        .Bound = GetPairwiseBits(third),
        .Operand = operand,
        .Expected = {{GetPairwiseBits(a),
                      GetPairwiseBits(b),
                      kind == LUDUS_RANDOM_PARITY_CASE_PAIRWISE_SHIFT ? math::STOCHASTIC_PAIRWISE_MIS_VERSION
                                                                      : GetPairwiseBits(c),
                      flags}},
    });
}
inline void AddPairwiseCases(ParityCorpus& inoutCorpus) noexcept
{
    constexpr usize VALUE_COUNT = 6;
    const StaticArray<float32, VALUE_COUNT> targets{{0, .001F, 1, 8, 0x1p100F, -1}};
    for (const float32 first : targets)
    {
        for (const float32 second : targets)
        {
            AddPairwiseCase(inoutCorpus,
                            LUDUS_RANDOM_PARITY_CASE_PAIRWISE_MIS,
                            3,
                            8,
                            2,
                            {{GetPairwiseBits(first), GetPairwiseBits(second), 0, 0}});
            AddPairwiseCase(inoutCorpus,
                            LUDUS_RANDOM_PARITY_CASE_PAIRWISE_WEIGHT,
                            first,
                            .25F,
                            2,
                            {{GetPairwiseBits(second), GetPairwiseBits(3), 3, GetPairwiseBits(4)}});
        }
    }
    AddPairwiseCase(inoutCorpus, LUDUS_RANDOM_PARITY_CASE_PAIRWISE_MIS, 9, 8, 2, {{0, 0, 0, 0}});
    float32 notANumber = 0;
    constexpr uint32 NAN_BITS = 0x7fc00000;
    std::memcpy(&notANumber, &NAN_BITS, sizeof(notANumber));
    AddPairwiseCase(inoutCorpus, LUDUS_RANDOM_PARITY_CASE_PAIRWISE_MIS, notANumber, 8, 2, {{0, 0, 0, 0}});
    for (const float32 jacobian : targets)
    {
        float32 draws = 0;
        float32 count = 0;
        constexpr uint32 DRAW_COUNT = 3;
        constexpr uint32 NEIGHBOR_COUNT = 63;
        std::memcpy(&draws, &DRAW_COUNT, sizeof(draws));
        std::memcpy(&count, &NEIGHBOR_COUNT, sizeof(count));
        AddPairwiseCase(inoutCorpus,
                        LUDUS_RANDOM_PARITY_CASE_PAIRWISE_SHIFT,
                        0,
                        draws,
                        count,
                        {{GetPairwiseBits(4), GetPairwiseBits(jacobian), 0, 0}});
    }
}

inline void AddMultipleImportanceCase(ParityCorpus& inoutCorpus,
                                      const math::MultipleImportanceRule& rule,
                                      float32 sampledDensity,
                                      float32 otherDensity0,
                                      float32 otherDensity1) noexcept
{
    const float32 pair = math::ComputeMultipleImportanceWeight(rule, sampledDensity, otherDensity0);
    const float32 triple = math::ComputeMultipleImportanceWeight(rule, sampledDensity, otherDensity0, otherDensity1);
    inoutCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_MULTIPLE_IMPORTANCE,
        .Key =
            math::RandomKey{uint64{GetPairwiseBits(sampledDensity)} | (uint64{GetPairwiseBits(otherDensity0)} << 32)},
        .Bound = GetPairwiseBits(otherDensity1),
        .Operand = {{static_cast<uint32>(rule.Heuristic),
                     GetPairwiseBits(rule.Exponent),
                     GetPairwiseBits(rule.CutoffThreshold),
                     0}},
        .Expected = {{GetPairwiseBits(pair),
                      GetPairwiseBits(triple),
                      math::MULTIPLE_IMPORTANCE_VERSION,
                      math::IsMultipleImportanceRuleValid(rule) == true ? 1U : 0U}},
    });
}
// Every heuristic over densities from zero through 2^100, plus a negative and a NaN density and invalid
// rules. The power heuristic uses beta = 2, which both implementations square exactly; pow itself may
// round differently on a GPU.
inline void AddMultipleImportanceCases(ParityCorpus& inoutCorpus) noexcept
{
    constexpr usize DENSITY_COUNT = 6;
    const StaticArray<float32, DENSITY_COUNT> densities{{0, .001F, 1, 8, 0x1p100F, -1}};
    constexpr float32 CUTOFF_THRESHOLD = .1F;
    constexpr usize RULE_COUNT = 4;
    const StaticArray<math::MultipleImportanceRule, RULE_COUNT> rules{{
        math::MakeMultipleImportanceRule(math::MultipleImportanceHeuristic::Balance),
        math::MakeMultipleImportanceRule(math::MultipleImportanceHeuristic::Power),
        { .Heuristic = math::MultipleImportanceHeuristic::Cutoff, .Exponent = 0, .CutoffThreshold = CUTOFF_THRESHOLD },
        math::MakeMultipleImportanceRule(math::MultipleImportanceHeuristic::Maximum),
    }};
    for (const math::MultipleImportanceRule& rule : rules)
    {
        for (const float32 sampled : densities)
        {
            for (const float32 other : densities)
            {
                AddMultipleImportanceCase(inoutCorpus, rule, sampled, other, 1);
            }
        }
    }
    float32 notANumber = 0;
    constexpr uint32 NAN_BITS = 0x7fc00000;
    std::memcpy(&notANumber, &NAN_BITS, sizeof(notANumber));
    AddMultipleImportanceCase(inoutCorpus, rules[0], notANumber, 1, 1);
    AddMultipleImportanceCase(inoutCorpus, rules[0], 1, 1, notANumber);
    constexpr float32 INVALID_THRESHOLD = 2;
    AddMultipleImportanceCase(
        inoutCorpus,
        { .Heuristic = math::MultipleImportanceHeuristic::Power, .Exponent = 0, .CutoffThreshold = 0 },
        1,
        1,
        1);
    AddMultipleImportanceCase(
        inoutCorpus,
        { .Heuristic = math::MultipleImportanceHeuristic::Cutoff, .Exponent = 0, .CutoffThreshold = INVALID_THRESHOLD },
        1,
        1,
        1);
}

/// The two vertex cases that follow a ray-triangle or triangle-offset case.
inline void AddTriangleVertexCases(ParityCorpus& inoutCorpus,
                                   math::Vector3 position0,
                                   math::Vector3 position1,
                                   math::Vector3 position2) noexcept
{
    inoutCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_RAY_TRIANGLE_VERTICES,
        .Key = math::RandomKey{uint64{GetPairwiseBits(position0.X)} | (uint64{GetPairwiseBits(position0.Y)} << 32)},
        .Bound = GetPairwiseBits(position0.Z),
        .Operand = {{GetPairwiseBits(position1.X), GetPairwiseBits(position1.Y), GetPairwiseBits(position1.Z), 0}},
        .Expected = {},
    });
    inoutCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_RAY_TRIANGLE_VERTICES,
        .Key = math::RandomKey{uint64{GetPairwiseBits(position2.X)} | (uint64{GetPairwiseBits(position2.Y)} << 32)},
        .Bound = GetPairwiseBits(position2.Z),
        .Operand = {},
        .Expected = {},
    });
}

inline void AddRayTriangleCase(ParityCorpus& inoutCorpus,
                               math::Vector3 origin,
                               math::Vector3 direction,
                               math::Vector3 position0,
                               math::Vector3 position1,
                               math::Vector3 position2) noexcept
{
    float32 distance = 0;
    math::Vector2 barycentric;
    const bool isHit =
        math::TryIntersectRayTriangle(origin, direction, position0, position1, position2, distance, barycentric);
    inoutCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_RAY_TRIANGLE,
        .Key = math::RandomKey{uint64{GetPairwiseBits(origin.X)} | (uint64{GetPairwiseBits(origin.Y)} << 32)},
        .Bound = GetPairwiseBits(origin.Z),
        .Operand = {{GetPairwiseBits(direction.X), GetPairwiseBits(direction.Y), GetPairwiseBits(direction.Z), 0}},
        .Expected = {{GetPairwiseBits(distance),
                      GetPairwiseBits(barycentric.X),
                      GetPairwiseBits(barycentric.Y),
                      isHit == true ? 1U : 0U}},
    });
    AddTriangleVertexCases(inoutCorpus, position0, position1, position2);
}
inline void AddComplexCases(ParityCorpus& inoutCorpus, math::Complex32 first, math::Complex32 second) noexcept
{
    const auto add = [&](uint32 kind, math::Complex32 left, math::Complex32 right) noexcept {
        inoutCorpus.Add(
        {
            .Kind = kind,
            .Key = {},
            .Bound = 0,
            .Operand = {{GetPairwiseBits(first.Real),
                         GetPairwiseBits(first.Imaginary),
                         GetPairwiseBits(second.Real),
                         GetPairwiseBits(second.Imaginary)}},
            .Expected = {{GetPairwiseBits(left.Real),
                          GetPairwiseBits(left.Imaginary),
                          GetPairwiseBits(right.Real),
                          GetPairwiseBits(right.Imaginary)}},
        });
    };
    add(LUDUS_RANDOM_PARITY_CASE_COMPLEX_SUM, math::AddComplex(first, second), math::SubtractComplex(first, second));
    add(LUDUS_RANDOM_PARITY_CASE_COMPLEX_PRODUCT,
        math::MultiplyComplex(first, second),
        math::DivideComplex(first, second));
    add(LUDUS_RANDOM_PARITY_CASE_COMPLEX_POLAR,
        math::MakeComplexPolar(second.Real, first.Imaginary),
        math::Complex32(math::ComputeComplexMagnitude(first), math::ComputeComplexPhase(first)));
    add(LUDUS_RANDOM_PARITY_CASE_COMPLEX_FUNCTIONS,
        math::ComputeComplexExponential(first),
        math::ComputeComplexSquareRoot(first));
    add(LUDUS_RANDOM_PARITY_CASE_COMPLEX_SCALE,
        math::ScaleComplex(first, second.Real),
        math::Complex32(math::ComputeComplexSquaredMagnitude(first), math::ConjugateComplex(first).Imaginary));
}

inline void
AddDoubleFloatPairCases(ParityCorpus& inoutCorpus, math::DoubleFloat first, math::DoubleFloat second) noexcept
{
    const math::RandomBlock operand{{GetPairwiseBits(first.High),
                                     GetPairwiseBits(first.Low),
                                     GetPairwiseBits(second.High),
                                     GetPairwiseBits(second.Low)}};
    const math::DoubleFloat sum = math::AddDoubleFloat(first, second);
    const math::DoubleFloat difference = math::SubtractDoubleFloat(first, second);
    inoutCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_DOUBLE_FLOAT_ADD_SUB,
        .Key = {},
        .Bound = 0,
        .Operand = operand,
        .Expected = {{GetPairwiseBits(sum.High),
                      GetPairwiseBits(sum.Low),
                      GetPairwiseBits(difference.High),
                      GetPairwiseBits(difference.Low)}},
    });
    const math::DoubleFloat product = math::MultiplyDoubleFloat(first, second);
    const math::DoubleFloat quotient = math::DivideDoubleFloat(first, second);
    inoutCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_DOUBLE_FLOAT_MUL_DIV,
        .Key = {},
        .Bound = 0,
        .Operand = operand,
        .Expected = {{GetPairwiseBits(product.High),
                      GetPairwiseBits(product.Low),
                      GetPairwiseBits(quotient.High),
                      GetPairwiseBits(quotient.Low)}},
    });
    const math::DoubleFloat root = math::ComputeDoubleFloatSquareRoot(math::ComputeDoubleFloatAbs(first));
    const uint32 compared = static_cast<uint32>(math::CompareDoubleFloat(first, second));
    const math::DoubleFloat magnitude = math::ComputeDoubleFloatAbs(second);
    inoutCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_DOUBLE_FLOAT_SQRT_COMPARE,
        .Key = {},
        .Bound = 0,
        .Operand = operand,
        .Expected =
            {{GetPairwiseBits(root.High), GetPairwiseBits(root.Low), compared, GetPairwiseBits(magnitude.High)}},
    });
}

inline void AddDoubleFloatPhaseCase(ParityCorpus& inoutCorpus,
                                    float32 sourceX,
                                    float32 sourceY,
                                    float32 sourceZ,
                                    float32 receiverX,
                                    float32 receiverY,
                                    float32 receiverZ,
                                    float32 wavelength) noexcept
{
    const math::DoubleFloat distance =
        math::ComputeDoubleFloatDistance(sourceX, sourceY, sourceZ, receiverX, receiverY, receiverZ);
    const math::DoubleFloat fractional =
        math::ComputeDoubleFloatFractionalCycles(distance, math::MakeDoubleFloat(wavelength));
    const math::Complex32 phase = math::EvaluateDoubleFloatPhase(math::NegateDoubleFloat(fractional));
    const uint64 encodedKey =
        static_cast<uint64>(GetPairwiseBits(receiverX)) | (static_cast<uint64>(GetPairwiseBits(receiverY)) << 32U);
    inoutCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_DOUBLE_FLOAT_PHASE,
        .Key = {encodedKey},
        .Bound = GetPairwiseBits(receiverZ),
        .Operand = {{GetPairwiseBits(sourceX),
                     GetPairwiseBits(sourceY),
                     GetPairwiseBits(sourceZ),
                     GetPairwiseBits(wavelength)}},
        .Expected = {{GetPairwiseBits(fractional.High),
                      GetPairwiseBits(fractional.Low),
                      GetPairwiseBits(phase.Real),
                      GetPairwiseBits(phase.Imaginary)}},
    });
}

/// Twins of the installed wave_polarization.slang functions the wave cases call, written from their documented
/// formulas with FoundationMath's complex operations so the corpus evaluates them in float64. They are independent of
/// the renderer's float32 CPU twin (src/internal/wave_polarization.h), which the SDK does not install.
namespace wave_reference
{
template <class Scalar>
using Complex = math::ComplexValue<Scalar>;

/// numerator / denominator, or zero for a zero denominator (DivideWavePolarizationField).
template <class Scalar>
[[nodiscard]] Complex<Scalar> DivideField(Complex<Scalar> numerator, Complex<Scalar> denominator) noexcept
{
    if (denominator.Real == 0 && denominator.Imaginary == 0)
    {
        return {};
    }
    return math::DivideComplex(numerator, denominator);
}

/// Principal sqrt(1 - (1 - cosine^2) / eta^2) (ComputeWaveTransmittedCosine).
template <class Scalar>
[[nodiscard]] Complex<Scalar> ComputeTransmittedCosine(Scalar cosine, Complex<Scalar> eta) noexcept
{
    const Complex<Scalar> ratio = DivideField(Complex<Scalar>{1 - cosine * cosine, 0}, math::MultiplyComplex(eta, eta));
    return math::ComputeComplexSquareRoot(math::SubtractComplex(Complex<Scalar>{1, 0}, ratio));
}

/// (T_s, T_p) divided by four times the cosine (ComputeWaveReducedTransmittances).
template <class Scalar>
[[nodiscard]] Complex<Scalar> ComputeReducedTransmittances(Scalar cosine, Complex<Scalar> eta) noexcept
{
    const Complex<Scalar> transmitted = ComputeTransmittedCosine(cosine, eta);
    const Complex<Scalar> etaTransmitted = math::MultiplyComplex(eta, transmitted);
    const Complex<Scalar> perpendicularSum{cosine + etaTransmitted.Real, etaTransmitted.Imaginary};
    const Complex<Scalar> parallelSum = math::AddComplex(math::ScaleComplex(eta, cosine), transmitted);
    const Scalar perpendicularDenominator = math::ComputeComplexSquaredMagnitude(perpendicularSum);
    const Scalar parallelDenominator = math::ComputeComplexSquaredMagnitude(parallelSum);
    const Scalar perpendicular = perpendicularDenominator > 0 ? etaTransmitted.Real / perpendicularDenominator : 0;
    const Scalar parallel =
        parallelDenominator > 0
            ? (eta.Real * transmitted.Real + eta.Imaginary * transmitted.Imaginary) / parallelDenominator
            : 0;
    return {math::Max(perpendicular, Scalar{0}), math::Max(parallel, Scalar{0})};
}

/// Amplitude reflection coefficients of an interface.
template <class Scalar>
struct FresnelCoefficients final
{
    Complex<Scalar> Perpendicular; ///< f_ss.
    Complex<Scalar> Parallel;      ///< f_pp.
};

/// f_ss and f_pp of an interface at a cosine clamped to [0, 1] (ComputeWaveFresnelCoefficients).
template <class Scalar>
[[nodiscard]] FresnelCoefficients<Scalar> ComputeFresnelCoefficients(Scalar cosine, Complex<Scalar> eta) noexcept
{
    const Scalar clamped = math::Min(math::Max(cosine, Scalar{0}), Scalar{1});
    const Complex<Scalar> incident{clamped, 0};
    const Complex<Scalar> transmitted = ComputeTransmittedCosine(clamped, eta);
    const Complex<Scalar> etaTransmitted = math::MultiplyComplex(eta, transmitted);
    const Complex<Scalar> etaIncident = math::MultiplyComplex(eta, incident);
    return
    {
        .Perpendicular =
            DivideField(math::SubtractComplex(incident, etaTransmitted), math::AddComplex(incident, etaTransmitted)),
        .Parallel =
            DivideField(math::SubtractComplex(etaIncident, transmitted), math::AddComplex(etaIncident, transmitted)),
    };
}

/// Normalized conductor Mueller matrix (1, m01 / m00, m22 / m00, m23 / m00), or the identity (1, 0, 1, 0) when m00
/// is not positive (MakeWaveConductorMueller).
template <class Scalar>
void ComputeConductorMueller(Scalar cosine, Complex<Scalar> eta, StaticArray<Scalar, 4>& outMueller) noexcept
{
    const FresnelCoefficients<Scalar> fresnel = ComputeFresnelCoefficients(cosine, eta);
    const Complex<Scalar> perpendicular = fresnel.Perpendicular;
    const Complex<Scalar> parallel = fresnel.Parallel;
    const Scalar perpendicularSquared = math::ComputeComplexSquaredMagnitude(perpendicular);
    const Scalar parallelSquared = math::ComputeComplexSquaredMagnitude(parallel);
    const Scalar diagonal = (parallelSquared + perpendicularSquared) / 2;
    const Complex<Scalar> cross = math::MultiplyComplex(perpendicular, math::ConjugateComplex(parallel));
    if ((diagonal > 0) == false || math::IsFinite(diagonal) == false)
    {
        outMueller = {{1, 0, 1, 0}};
        return;
    }
    outMueller = {{1,
                   (parallelSquared - perpendicularSquared) / 2 / diagonal,
                   cross.Real / diagonal,
                   cross.Imaginary / diagonal}};
}
} // namespace wave_reference

inline void AddWaveCases(ParityCorpus& inoutCorpus, float32 cosine, math::Complex32 eta) noexcept
{
    using wave_reference::Complex;
    const float64 cosine64 = static_cast<float64>(cosine);
    const Complex<float64> eta64{static_cast<float64>(eta.Real), static_cast<float64>(eta.Imaginary)};
    const auto add = [&](uint32 kind, StaticArray<float64, 4> expected) noexcept {
        inoutCorpus.Add(
        {
            .Kind = kind,
            .Key = math::RandomKey{uint64{GetPairwiseBits(cosine)}},
            .Bound = 0,
            .Operand = {{GetPairwiseBits(eta.Real), GetPairwiseBits(eta.Imaginary), 0, 0}},
            .Expected = {{GetPairwiseBits(static_cast<float32>(expected[0])),
                          GetPairwiseBits(static_cast<float32>(expected[1])),
                          GetPairwiseBits(static_cast<float32>(expected[2])),
                          GetPairwiseBits(static_cast<float32>(expected[3]))}},
        });
    };
    const Complex<float64> transmitted = wave_reference::ComputeTransmittedCosine(cosine64, eta64);
    const Complex<float64> transmittances = wave_reference::ComputeReducedTransmittances(cosine64, eta64);
    add(LUDUS_RANDOM_PARITY_CASE_WAVE_TRANSMISSION,
        {{transmitted.Real, transmitted.Imaginary, transmittances.Real, transmittances.Imaginary}});
    const wave_reference::FresnelCoefficients<float64> fresnel =
        wave_reference::ComputeFresnelCoefficients(cosine64, eta64);
    add(LUDUS_RANDOM_PARITY_CASE_WAVE_FRESNEL,
        {{fresnel.Perpendicular.Real,
          fresnel.Perpendicular.Imaginary,
          fresnel.Parallel.Real,
          fresnel.Parallel.Imaginary}});
    StaticArray<float64, 4> mueller{};
    wave_reference::ComputeConductorMueller(cosine64, eta64, mueller);
    add(LUDUS_RANDOM_PARITY_CASE_WAVE_CONDUCTOR, mueller);
}

inline void AddTriangleOffsetCase(ParityCorpus& inoutCorpus,
                                  math::Vector3 point,
                                  math::Vector3 position0,
                                  math::Vector3 position1,
                                  math::Vector3 position2) noexcept
{
    const math::Vector3 offset = math::ComputeTriangleOffset(point, position0, position1, position2);
    inoutCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_TRIANGLE_OFFSET,
        .Key = math::RandomKey{uint64{GetPairwiseBits(point.X)} | (uint64{GetPairwiseBits(point.Y)} << 32)},
        .Bound = GetPairwiseBits(point.Z),
        .Operand = {},
        .Expected = {{GetPairwiseBits(offset.X), GetPairwiseBits(offset.Y), GetPairwiseBits(offset.Z), 0}},
    });
    AddTriangleVertexCases(inoutCorpus, position0, position1, position2);
}

// Points around, on and above a slanted triangle, so every segment, vertex and the interior is nearest at least once.
// The nearest point is continuous in the inputs, so fused multiply-adds move it only within the tolerance.
inline void AddTriangleOffsetCases(ParityCorpus& inoutCorpus) noexcept
{
    const math::Vector3 position0{-1, -0.5F, 3};
    const math::Vector3 position1{2, -1, 4};
    const math::Vector3 position2{0.5F, 2, 3.5F};
    constexpr usize GRID_COUNT = 5;
    const StaticArray<float32, GRID_COUNT> offsets{{-3, -0.5F, 0.375F, 1.5F, 4}};
    for (const float32 x : offsets)
    {
        for (const float32 y : offsets)
        {
            AddTriangleOffsetCase(inoutCorpus, math::Vector3{x, y, 0}, position0, position1, position2);
            AddTriangleOffsetCase(inoutCorpus, math::Vector3{x, y, 3.5F}, position0, position2, position1);
        }
    }
    AddTriangleOffsetCase(inoutCorpus, position1, position0, position1, position2);              // On a vertex.
    AddTriangleOffsetCase(inoutCorpus, math::Vector3{1, 1, 1}, position0, position1, position1); // A segment.
    AddTriangleOffsetCase(inoutCorpus, math::Vector3{1, 1, 1}, position0, position0, position0); // A point.
}

// A slanted triangle seen from a grid of origins, every miss class, and hits on an edge and a vertex with exactly
// representable intermediates. Inside or outside is decided away from the boundary, or exactly on it, so a GPU's
// fused multiply-adds cannot move a sample across it; distances and barycentrics compare within a tolerance.
inline void AddRayTriangleCases(ParityCorpus& inoutCorpus) noexcept
{
    const math::Vector3 position0{-1, -0.5F, 3};
    const math::Vector3 position1{2, -1, 4};
    const math::Vector3 position2{0.5F, 2, 3.5F};
    const math::Vector3 centroid = (position0 + position1 + position2) * (1.0F / 3);
    constexpr usize GRID_COUNT = 5;
    const StaticArray<float32, GRID_COUNT> offsets{{-0.75F, -0.25F, 0, 0.375F, 1.5F}};
    for (const float32 x : offsets)
    {
        for (const float32 y : offsets)
        {
            const math::Vector3 origin{x, y, -1};
            AddRayTriangleCase(inoutCorpus, origin, centroid - origin, position0, position1, position2);
            // Doubled toward the centroid's neighbors: some land outside the triangle.
            AddRayTriangleCase(inoutCorpus,
                               origin,
                               centroid + math::Vector3{x, y, 0} * 2 - origin,
                               position0,
                               position1,
                               position2);
        }
    }
    const math::Vector3 origin{0.25F, 0.5F, 2};
    const math::Vector3 down{0, 0, -1};
    const math::Vector3 corner0{0, 0, 0};
    const math::Vector3 corner1{1, 0, 0};
    const math::Vector3 corner2{0, 1, 0};
    AddRayTriangleCase(inoutCorpus, origin, down, corner0, corner1, corner2);
    AddRayTriangleCase(inoutCorpus, origin, down * 4, corner0, corner2, corner1);
    AddRayTriangleCase(inoutCorpus, math::Vector3{0, 0.5F, 2}, down, corner0, corner1, corner2);      // On an edge.
    AddRayTriangleCase(inoutCorpus, math::Vector3{1, 0, 2}, down, corner0, corner1, corner2);         // On a vertex.
    AddRayTriangleCase(inoutCorpus, origin, -down, corner0, corner1, corner2);                        // Behind.
    AddRayTriangleCase(inoutCorpus, origin, corner1, corner0, corner1, corner2);                      // Parallel.
    AddRayTriangleCase(inoutCorpus, math::Vector3{0.25F, 0.5F, 0}, down, corner0, corner1, corner2);  // In plane.
    AddRayTriangleCase(inoutCorpus, math::Vector3{0.75F, 0.75F, 2}, down, corner0, corner1, corner2); // Outside.
    AddRayTriangleCase(inoutCorpus, origin, down, corner0, corner1, corner1 * 2);                     // Degenerate.
    constexpr uint32 NAN_BITS = 0x7fc00000;
    constexpr uint32 INFINITY_BITS = 0x7f800000;
    AddRayTriangleCase(inoutCorpus, origin, math::Vector3{0, 0, MakeFloat(NAN_BITS)}, corner0, corner1, corner2);
    AddRayTriangleCase(inoutCorpus, math::Vector3{0, 0, MakeFloat(INFINITY_BITS)}, down, corner0, corner1, corner2);
}

[[nodiscard]] inline bool TryBuildCorpus(ParityCorpus& outCorpus) noexcept
{
    // Random123 tests/kat_vectors, revision 9545ff6413f258be2f04c1d319d99aaef7521150, the same
    // pinned zero, all-ones and mixed vectors as FoundationMath's addressed_random_tests.cpp.
    // https://github.com/DEShawResearch/random123/blob/9545ff6413f258be2f04c1d319d99aaef7521150/tests/kat_vectors
    outCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_PHILOX,
        .Key = {0},
        .Bound = 0,
        .Operand = {{0, 0, 0, 0}},
        .Expected = {{0x6627e8d5u, 0xe169c58du, 0xbc57ac4cu, 0x9b00dbd8u}},
    });
    outCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_PHILOX,
        .Key = {0xffffffffffffffffULL},
        .Bound = 0,
        .Operand = {{0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu}},
        .Expected = {{0x408f276du, 0x41c83b0eu, 0xa20bc7c6u, 0x6d5451fdu}},
    });
    outCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_PHILOX,
        .Key = {0x299f31d0a4093822ULL},
        .Bound = 0,
        .Operand = {{0x243f6a88u, 0x85a308d3u, 0x13198a2eu, 0x03707344u}},
        .Expected = {{0xd16cfe09u, 0x94fdccebu, 0x5001e420u, 0x24126ea1u}},
    });

    outCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_CONSTANTS,
        .Key = {},
        .Bound = 0,
        .Operand = {},
        .Expected = {{math::RandomAddressLayoutVersion,
                      math::RandomBoundedMappingVersion,
                      math::RandomMaxDimension,
                      math::RandomBoundedAttemptCount}},
    });

    // Retry loop boundaries through the production loop with injected draws.
    // Bound 0x80000001 has threshold 0x7fffffff, so a zero draw always rejects.
    constexpr uint32 HALF_REJECTING_BOUND = 0x80000001u;
    outCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_FORCED_EXHAUSTION,
        .Key = {},
        .Bound = HALF_REJECTING_BOUND,
        .Operand = {},
        .Expected = {{0, 0, 0, 0}},
    });
    outCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_FORCED_EXHAUSTION,
        .Key = {},
        .Bound = 0,
        .Operand = {},
        .Expected = {{0, 0, 0, 0}},
    });
    outCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_FORCED_LAST_ATTEMPT,
        .Key = {},
        .Bound = HALF_REJECTING_BOUND,
        .Operand = {},
        .Expected = {{0, LUDUS_RANDOM_PARITY_IS_SAMPLED, 0, 0}},
    });
    outCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_FORCED_CONSTANT,
        .Key = {},
        .Bound = 1,
        .Operand = {{0xffffffffu, 0, 0, 0}},
        .Expected = {{0, LUDUS_RANDOM_PARITY_IS_SAMPLED, 0, 0}},
    });

    // Endpoint floats pinned independently of the CPU mapping code.
    constexpr usize ENDPOINT_FLOAT_COUNT = 5;
    const StaticArray<uint32, ENDPOINT_FLOAT_COUNT> floatBits = {0u, 255u, 256u, 0x80000000u, 0xffffffffu};
    const StaticArray<float32, ENDPOINT_FLOAT_COUNT> floatValues = {0.0f, 0.0f, 0x1p-24f, 0.5f, 1.0f - 0x1p-24f};
    for (usize i = 0; i < ENDPOINT_FLOAT_COUNT; ++i)
    {
        uint32 expectedBits = 0;
        std::memcpy(&expectedBits, &floatValues[i], sizeof(expectedBits));
        outCorpus.Add(
        {
            .Kind = LUDUS_RANDOM_PARITY_CASE_FLOAT,
            .Key = {},
            .Bound = 0,
            .Operand = {{floatBits[i], 0, 0, 0}},
            .Expected = {{expectedBits, 0, 0, 0}},
        });
    }

    // Ludus v1 golden answers from addressed_random_tests.cpp, pinned so the GPU
    // is checked against frozen values as well as the live CPU reference.
    math::RandomKey key;
    if (math::TryMakeRandomKey(42, 7, key) != math::MathStatus::Success || key.Value != 0xccf635ee9e9e2fa4ULL)
    {
        return false;
    }
    const uint32 sampled = LUDUS_RANDOM_PARITY_IS_SAMPLED | LUDUS_RANDOM_PARITY_IS_IN_RANGE;
    const float32 golden = 0.5788143277168274f;
    uint32 goldenBits = 0;
    std::memcpy(&goldenBits, &golden, sizeof(goldenBits));
    outCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_SAMPLE,
        .Key = key,
        .Bound = 1000,
        .Operand = {{0x89abcdefu, 0x01234567u, 99, 1234}},
        .Expected = {{0x942d2d40u, goldenBits, 578, sampled}},
    });
    // Attempts 0 and 1 reject at this address; attempt 2 is accepted.
    math::RandomBlock forcedRejection = {{0xa3a6ca03u, 0, 0x3c0cb600u, sampled}};
    const float32 forcedSample = math::SampleFloat01(key, {});
    std::memcpy(&forcedRejection.Values[1], &forcedSample, sizeof(uint32));
    outCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_SAMPLE,
        .Key = key,
        .Bound = HALF_REJECTING_BOUND,
        .Operand = {},
        .Expected = forcedRejection,
    });
    // The aligned block holding dimensions 1232-1235 (TrySampleBlock's golden answer).
    outCorpus.Add(
    {
        .Kind = LUDUS_RANDOM_PARITY_CASE_PHILOX,
        .Key = key,
        .Bound = 0,
        .Operand = {{0x89abcdefu, 0x01234567u, 99, 1232u >> 2u}},
        .Expected = {{0x991146b3u, 0x1aa17390u, 0x942d2d40u, 0x487e565du}},
    });

    // Live CPU parity across key words, both scope words, event extremes,
    // lane boundaries 0-3/4-7, the top of the dimension range, out-of-range
    // dimensions and bounds that force rejection (0x80000001), exceed 16 bits
    // or are invalid (0).
    math::RandomKey derived;
    if (math::TryMakeRandomKey(0xffffffffffffffffULL, 0xffffffffu, derived) != math::MathStatus::Success)
    {
        return false;
    }
    const math::RandomKey keys[] = {{0}, {0xffffffffffffffffULL}, key, derived, {0x0123456789abcdefULL}};
    const uint64 scopes[] = {0, 1, 0xffffffffULL, 0x100000000ULL, 0x0123456789abcdefULL, 0xffffffffffffffffULL};
    const uint32 events[] = {0, 1, 99, 0x80000000u, 0xffffffffu};
    const uint32 dimensions[] =
        {0, 1, 2, 3, 4, 5, 6, 7, 8, 1232, 1235, 65531, 65532, 65535, 0x10000, 0x10000 + 1234, 0x20003, 0xffffffffu};
    const uint32 bounds[] =
        {1, 2, 3, 1000, 65535, 65536, 65537, 0x7fffffffu, 0x80000000u, HALF_REJECTING_BOUND, 0xffffffffu, 0};
    for (const math::RandomKey& sampleKey : keys)
    {
        for (const uint64 scope : scopes)
        {
            for (const uint32 event : events)
            {
                for (const uint32 dimension : dimensions)
                {
                    for (const uint32 bound : bounds)
                    {
                        outCorpus.AddSample(sampleKey, scope, event, dimension, bound);
                    }
                }
            }
        }
    }

    // MultiplyWide: every pair of 16-bit limb edge values, then exhaustive sweeps
    // of one limb against an all-ones operand where every carry is maximal.
    const uint32 edges[] = {0u,          1u,          2u,          0x7fffu,     0x8000u,     0xfffeu,
                            0xffffu,     0x10000u,    0x10001u,    0x1ffffu,    0x7fffffffu, 0x80000000u,
                            0x80000001u, 0xfffeffffu, 0xffff0000u, 0xffff0001u, 0xfffffffeu, 0xffffffffu,
                            0xd2511f53u, 0xcd9e8d57u, 0x9e3779b9u, 0xbb67ae85u};
    for (const uint32 a : edges)
    {
        for (const uint32 b : edges)
        {
            outCorpus.AddMultiply(a, b);
        }
    }
    constexpr uint32 LIMB_VALUES = 0x10000u;
    for (uint32 limb = 0; limb < LIMB_VALUES; ++limb)
    {
        outCorpus.AddMultiply(0xffffffffu, 0xffff0000u | limb);
        outCorpus.AddMultiply((limb << 16u) | 0xffffu, 0xffffffffu);
    }
    if (TryAddReservoirCases(outCorpus) == false)
    {
        return false;
    }
    AddPairwiseCases(outCorpus);
    AddMultipleImportanceCases(outCorpus);
    AddRayTriangleCases(outCorpus);
    AddTriangleOffsetCases(outCorpus);
    AddComplexCases(outCorpus, {0, 0}, {1, 0});
    AddComplexCases(outCorpus, {-2, -0.0F}, {2, -1});
    AddComplexCases(outCorpus, {-1, -2}, {1, 1});
    AddComplexCases(outCorpus, {0, 1}, {0, -1});
    AddComplexCases(outCorpus, {1, -1}, {1e-25F, 1e-25F});
    AddComplexCases(outCorpus, {1, 2}, {1e25F, -1e25F});
    // Incident cosines from normal to grazing, away from the critical cosine sqrt(1 - 1 / 1.5^2) ~ 0.745 of the
    // inverse glass index, where float32 rounding of 1 - sin^2 / eta^2 decides between transmission and reflection.
    constexpr usize WAVE_COSINE_COUNT = 6;
    const StaticArray<float32, WAVE_COSINE_COUNT> waveCosines{{1, .9F, .5F, .2F, .05F, 0}};
    // Glass seen from outside and from inside (total internal reflection below the critical cosine), a weakly
    // absorbing dielectric, two conductors with moderate and large extinction, and the zero index that has no
    // transmitted wave.
    constexpr usize WAVE_INDEX_COUNT = 6;
    const StaticArray<math::Complex32, WAVE_INDEX_COUNT> waveIndices{
        {{1.5F, 0}, {1 / 1.5F, 0}, {1.5F, .01F}, {.27F, 3.41F}, {.96F, 6.69F}, {0, 0}}};
    for (const math::Complex32 eta : waveIndices)
    {
        for (const float32 cosine : waveCosines)
        {
            AddWaveCases(outCorpus, cosine, eta);
        }
    }
    AddDoubleFloatPairCases(outCorpus, math::DOUBLE_FLOAT_PI, math::MakeDoubleFloat(1.0F, 0x1.0p-30F));
    AddDoubleFloatPairCases(outCorpus,
                            math::MakeDoubleFloat(12345.6787F, 0x1.23456p-10F),
                            math::MakeDoubleFloat(-0.375F, 0x1.0p-28F));
    AddDoubleFloatPairCases(outCorpus,
                            math::MakeDoubleFloat(1.0F, 0x1.0p-25F),
                            math::MakeDoubleFloat(1.0F, -0x1.0p-26F));
    // Long-distance phase cases (10k, 100k, and 1M wavelengths at 5 mm wavelength).
    AddDoubleFloatPhaseCase(outCorpus, 1.25F, -2.5F, 0.75F, 51.25F, 0.625F, -0.625F, 0.005F);
    AddDoubleFloatPhaseCase(outCorpus, 1.25F, -2.5F, 0.75F, 501.25F, 0.625F, -0.625F, 0.005F);
    AddDoubleFloatPhaseCase(outCorpus, 1.25F, -2.5F, 0.75F, 5001.25F, 0.625F, -0.625F, 0.005F);
    outCorpus.PadToGroup();
    return outCorpus.HasFailedAllocation() == false;
}

/// One result word that differs from the CPU reference or a pinned answer.
struct ParityMismatch final
{
    usize Index = 0;
    uint32 Kind = 0;
    usize Lane = 0;
    uint32 Actual = 0;
    uint32 Expected = 0;
};

/// Complex32 result components measured against PARITY_RELATIVE_TOLERANCE times max(1, |CPU result|) alone.
/// Acceptance also allows the API sine/cosine error on the polar and exponential lanes; this records
/// whether an adapter needed it, for qualifying physical adapters.
struct ComplexPrecision final
{
    /// Complex result components compared.
    usize ComponentCount = 0;
    /// Components outside the strict bound: both results finite and further apart than the bound, or
    /// either result not finite and the bits differ.
    usize StrictExcessCount = 0;
    /// Largest |GPU - CPU| / max(1, |CPU|) over components whose CPU and GPU results are both finite.
    float32 MaximumNormalizedError = 0;
};

/// Outcome of CompareResults: every mismatching word is counted, the first
/// MAX_REPORTED_MISMATCHES are recorded.
struct ParityComparison final
{
    usize MismatchCount = 0;
    StaticArray<ParityMismatch, MAX_REPORTED_MISMATCHES> Reported{};
    ComplexPrecision Complex{};
};

/// Compares GPU results with the corpus expectations word by word.
/// @param actual One RandomBlock per corpus case, in dispatch order; storage
///        stays owned by the caller.
/// @return False when actual is invalid or its extent differs from the corpus;
///         outComparison is then left unchanged.
[[nodiscard]] inline bool TryCompareResults(const ParityCorpus& corpus,
                                            BorrowedView<const math::RandomBlock> actual,
                                            ParityComparison& outComparison) noexcept
{
    const Array<ParityCase>& cases = corpus.GetCases();
    const Array<math::RandomBlock>& expected = corpus.GetExpected();
    if (actual.IsValid() == false || actual.GetSize() != cases.GetSize() || expected.GetSize() != cases.GetSize())
    {
        return false;
    }
    ParityComparison comparison;
    constexpr usize LANES_PER_RESULT = 4;
    for (usize index = 0; index < cases.GetSize(); ++index)
    {
        for (usize lane = 0; lane < LANES_PER_RESULT; ++lane)
        {
            const uint32 kind = cases[index].Header.Values[0];
            const bool isPairwiseFloat = kind >= LUDUS_RANDOM_PARITY_CASE_PAIRWISE_MIS &&
                                         kind <= LUDUS_RANDOM_PARITY_CASE_PAIRWISE_SHIFT &&
                                         lane < (kind == LUDUS_RANDOM_PARITY_CASE_PAIRWISE_SHIFT ? 2 : 3);
            // A GPU may fuse the cross and dot products; the hit flag in lane 3 still compares exactly.
            const bool isRayTriangleFloat =
                (kind == LUDUS_RANDOM_PARITY_CASE_RAY_TRIANGLE || kind == LUDUS_RANDOM_PARITY_CASE_TRIANGLE_OFFSET) &&
                lane < 3;
            const bool isComplex =
                kind >= LUDUS_RANDOM_PARITY_CASE_COMPLEX_SUM && kind <= LUDUS_RANDOM_PARITY_CASE_COMPLEX_SCALE;
            // Wave results are float32 evaluations of float64 references: no exact word is expected.
            const bool isWave =
                kind >= LUDUS_RANDOM_PARITY_CASE_WAVE_TRANSMISSION && kind <= LUDUS_RANDOM_PARITY_CASE_WAVE_CONDUCTOR;
            // The two weights divide twice. WGSL ("Floating Point Accuracy", W3C WebGPU Shading Language) bounds
            // f32 division by 2.5 ULP, and Dawn's Metal backend on an Apple M5 rounds three-strategy weights one
            // ULP from C++. Weights lie in [0, 1], so the bound scales with the weight itself: zero weights still
            // compare exactly. The version and rule-valid lanes always do.
            const bool isMultipleImportanceWeight = kind == LUDUS_RANDOM_PARITY_CASE_MULTIPLE_IMPORTANCE && lane < 2;
            if (isPairwiseFloat == true || isRayTriangleFloat == true || isComplex == true ||
                isMultipleImportanceWeight == true || isWave == true)
            {
                float32 value = 0;
                float32 reference = 0;
                std::memcpy(&value, &actual[index].Values[lane], sizeof(value));
                std::memcpy(&reference, &expected[index].Values[lane], sizeof(reference));
                const float32 scale =
                    isMultipleImportanceWeight == true ? math::Abs(reference) : math::Max(1.0F, math::Abs(reference));
                float32 tolerance = PARITY_RELATIVE_TOLERANCE * scale;
                if (isComplex == true)
                {
                    ComplexPrecision& precision = comparison.Complex;
                    ++precision.ComponentCount;
                    const bool isFinite = math::IsFinite(value) == true && math::IsFinite(reference) == true;
                    const bool isWithinStrictBound = isFinite == true
                                                         ? math::Abs(value - reference) <= tolerance
                                                         : actual[index].Values[lane] == expected[index].Values[lane];
                    if (isWithinStrictBound == false)
                    {
                        ++precision.StrictExcessCount;
                    }
                    if (isFinite == true)
                    {
                        precision.MaximumNormalizedError =
                            math::Max(precision.MaximumNormalizedError, math::Abs(value - reference) / scale);
                    }
                }
                // Lanes 0 and 1 of the polar and exponential cases are radius * cos and radius * sin of an
                // angle in [-pi, pi]. WGSL ("Floating Point Accuracy", W3C WebGPU Shading Language) and
                // Vulkan ("Precision and Operation of SPIR-V Instructions") bound f32 sin and cos there
                // only by an absolute error of 2^-11, which SwiftShader's WebGPU reaches; scale it by the
                // radius, which is at most |real| + |imaginary| of the expected pair.
                const bool isSineCosine = (kind == LUDUS_RANDOM_PARITY_CASE_COMPLEX_POLAR ||
                                           kind == LUDUS_RANDOM_PARITY_CASE_COMPLEX_FUNCTIONS) &&
                                          lane < 2;
                if (isSineCosine == true)
                {
                    constexpr float32 SINE_COSINE_ABSOLUTE_ERROR = 1.0F / 2048.0F;
                    float32 real = 0;
                    float32 imaginary = 0;
                    std::memcpy(&real, &expected[index].Values[0], sizeof(real));
                    std::memcpy(&imaginary, &expected[index].Values[1], sizeof(imaginary));
                    tolerance += SINE_COSINE_ABSOLUTE_ERROR * (math::Abs(real) + math::Abs(imaginary));
                }
                if (math::IsFinite(value) == true && math::Abs(value - reference) <= tolerance)
                    continue;
            }
            // DoubleFloat +, -, *, Abs, Compare and Phase compare bit for bit. Operations whose Low word
            // depends on hardware float32 / or sqrt (allowed up to 2.5 binary32 ulps even in Metal safe math)
            // compare the combined DoubleFloat value against the C++ mirror within a tight double-float bound.
            const bool isDoubleFloatQuotientOrRoot =
                (kind == LUDUS_RANDOM_PARITY_CASE_DOUBLE_FLOAT_MUL_DIV && (lane == 2 || lane == 3)) ||
                (kind == LUDUS_RANDOM_PARITY_CASE_DOUBLE_FLOAT_SQRT_COMPARE && (lane == 0 || lane == 1)) ||
                (kind == LUDUS_RANDOM_PARITY_CASE_DOUBLE_FLOAT_PHASE && (lane == 0 || lane == 1));
            if (isDoubleFloatQuotientOrRoot == true)
            {
                const usize highLane = lane & ~usize{1};
                float32 actualHigh = 0;
                float32 actualLow = 0;
                float32 expectedHigh = 0;
                float32 expectedLow = 0;
                std::memcpy(&actualHigh, &actual[index].Values[highLane], sizeof(actualHigh));
                std::memcpy(&actualLow, &actual[index].Values[highLane + 1], sizeof(actualLow));
                std::memcpy(&expectedHigh, &expected[index].Values[highLane], sizeof(expectedHigh));
                std::memcpy(&expectedLow, &expected[index].Values[highLane + 1], sizeof(expectedLow));
                const foundation::float64 actualValue =
                    static_cast<foundation::float64>(actualHigh) + static_cast<foundation::float64>(actualLow);
                const foundation::float64 expectedValue =
                    static_cast<foundation::float64>(expectedHigh) + static_cast<foundation::float64>(expectedLow);
                const foundation::float64 tolerance = kind == LUDUS_RANDOM_PARITY_CASE_DOUBLE_FLOAT_PHASE
                                                          ? 1e-8
                                                          : 1e-13 * math::Max(1.0, math::Abs(expectedValue));
                if (actualHigh == expectedHigh && math::IsFinite(actualLow) == true &&
                    math::Abs(actualValue - expectedValue) <= tolerance)
                {
                    continue;
                }
            }
            if (actual[index].Values[lane] == expected[index].Values[lane])
            {
                continue;
            }
            if (comparison.MismatchCount < MAX_REPORTED_MISMATCHES)
            {
                comparison.Reported[comparison.MismatchCount] =
                {
                    .Index = index,
                    .Kind = cases[index].Header.Values[0],
                    .Lane = lane,
                    .Actual = actual[index].Values[lane],
                    .Expected = expected[index].Values[lane],
                };
            }
            ++comparison.MismatchCount;
        }
    }
    outComparison = comparison;
    return true;
}
} // namespace ludus::tests::random_parity
