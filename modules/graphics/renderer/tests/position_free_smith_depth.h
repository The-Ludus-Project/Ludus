#pragma once

#include <ludus/foundation/base/assert.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::renderer_tests
{
// Thanks to Benedikt Bitterli and Eugene d'Eon, "A Position-Free Path Integral for Homogeneous Slabs and
// Multiple Scattering on Smith Microfacets", EGSR 2022, sections 4 and 6, https://doi.org/10.1111/cgf.14589.
// Integrate the collision-depth PDF in an infinite half-space. Represent its Laplace transform as a weighted
// sum of suffix products of r / (r + s), where r are the successive downward collision rates. This is a
// rearrangement of their distance integral that avoids subtracting nearly equal exponentials or rates.
template <foundation::usize MaximumDownwardSegments>
class PositionFreeSmithDepth final
{
public:
    explicit PositionFreeSmithDepth(foundation::float64 firstRate) noexcept : mCount(1)
    {
        mRates[0] = firstRate;
        mWeights[0] = 1;
    }

    // A downward step convolves the current depth with this exponential distribution.
    void AdvanceDown(foundation::float64 rate) noexcept
    {
        LUDUS_ASSERT(mCount < MaximumDownwardSegments);
        mRates[mCount] = rate;
        mWeights[mCount] = 0;
        ++mCount;
    }

    // For an upward step the next collision must still lie below the boundary. For a Laplace transform L,
    // integrating from the current depth to the boundary gives rate * (L(rate) - L(s)) / (s - rate).
    // Expanding the difference of products telescopes, keeping the weights nonnegative even at s == rate.
    void AdvanceUp(foundation::float64 rate) noexcept
    {
        foundation::float64 prefix = 0;
        for (foundation::usize index = 0; index < mCount; ++index)
        {
            prefix += mWeights[index];
            const foundation::float64 denominator = mRates[index] + rate;
            mWeights[index] = prefix * rate / denominator;
            prefix *= mRates[index] / denominator;
        }
    }

    [[nodiscard]] foundation::float64 ComputeEscape(foundation::float64 rate) const noexcept
    {
        foundation::float64 result = 0;
        foundation::float64 suffix = 1;
        for (foundation::usize index = mCount; index > 0; --index)
        {
            const foundation::float64 downRate = mRates[index - 1];
            suffix *= downRate / (downRate + rate);
            result += suffix * mWeights[index - 1];
        }
        return result;
    }

private:
    foundation::StaticArray<foundation::float64, MaximumDownwardSegments> mRates{};
    foundation::StaticArray<foundation::float64, MaximumDownwardSegments> mWeights{};
    foundation::usize mCount;
};
} // namespace ludus::renderer_tests
