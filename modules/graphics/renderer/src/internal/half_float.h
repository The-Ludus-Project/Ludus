#pragma once

#include <ludus/foundation/base/types.h>

#include <cstring>

namespace ludus::graphics::renderer::internal
{
/// Finite nonnegative binary32 to binary16, round to nearest, ties to even. The renderer's private RGBA16F upload
/// codec: callers never pass infinities, NaNs, negative values or values above 65504.
[[nodiscard]] inline foundation::uint16 EncodeHalf(foundation::float32 value) noexcept
{
    using foundation::uint16;
    using foundation::uint32;
    // Binary32 fields, and the binary16 exponents its biased exponent maps to: below the smallest subnormal half,
    // subnormal halves, then normal halves.
    constexpr uint32 SINGLE_MANTISSA_BITS = 23;
    constexpr uint32 SINGLE_EXPONENT_MASK = 0xffU;
    constexpr uint32 SINGLE_MANTISSA_MASK = 0x7fffffU;
    constexpr uint32 SINGLE_IMPLICIT_BIT = 0x800000U;
    // At 2^-25 the even tie rounds to zero. Larger values in the same exponent bin round up.
    constexpr uint32 ZERO_MIDPOINT_EXPONENT = 102;
    constexpr uint32 SMALLEST_NORMAL_EXPONENT = 113;
    constexpr uint32 SUBNORMAL_SHIFT_BASE = 126;
    constexpr uint32 MANTISSA_DROPPED_BITS = 13;
    constexpr uint32 HALF_ROUNDING_BIAS = 0xfffU;
    constexpr uint32 HALF_MANTISSA_BITS = 10;
    uint32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32 exponent = (bits >> SINGLE_MANTISSA_BITS) & SINGLE_EXPONENT_MASK;
    const uint32 mantissa = bits & SINGLE_MANTISSA_MASK;
    if (exponent < ZERO_MIDPOINT_EXPONENT)
    {
        return 0;
    }
    if (exponent < SMALLEST_NORMAL_EXPONENT)
    {
        const uint32 shift = SUBNORMAL_SHIFT_BASE - exponent;
        const uint32 significand = mantissa | SINGLE_IMPLICIT_BIT;
        const uint32 halfway = uint32{1} << (shift - 1U);
        const uint32 rounded = (significand + halfway - 1U + ((significand >> shift) & 1U)) >> shift;
        return static_cast<uint16>(rounded);
    }
    const uint32 rounded = mantissa + HALF_ROUNDING_BIAS + ((mantissa >> MANTISSA_DROPPED_BITS) & 1U);
    return static_cast<uint16>(((exponent - (SMALLEST_NORMAL_EXPONENT - 1U)) << HALF_MANTISSA_BITS) +
                               (rounded >> MANTISSA_DROPPED_BITS));
}
} // namespace ludus::graphics::renderer::internal
