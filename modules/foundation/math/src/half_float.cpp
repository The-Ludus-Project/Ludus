#include <ludus/foundation/math/half_float.hpp>

#include <cstring>

namespace ludus::foundation::math
{
namespace
{
// Binary32 fields.
constexpr uint32 SINGLE_MANTISSA_BITS = 23;
constexpr uint32 SINGLE_MANTISSA_MASK = 0x7FFFFFU;
constexpr uint32 SINGLE_IMPLICIT_BIT = 0x800000U;
constexpr uint32 SINGLE_MAGNITUDE_MASK = 0x7FFFFFFFU;
constexpr uint32 SINGLE_INFINITY_BITS = 0x7F800000U;
// Binary16 fields.
constexpr uint32 HALF_MANTISSA_BITS = 10;
constexpr uint32 HALF_MANTISSA_MASK = 0x3FFU;
constexpr uint32 HALF_IMPLICIT_BIT = 0x400U;
constexpr uint32 HALF_EXPONENT_MASK = 0x1FU;
constexpr uint32 HALF_SIGN_MASK = 0x8000U;
constexpr uint32 HALF_INFINITY_BITS = 0x7C00U;
constexpr uint32 HALF_QUIET_NAN_BITS = 0x7E00U;
// Differences between the two encodings.
constexpr uint32 SIGN_SHIFT = 16;
constexpr uint32 MANTISSA_SHIFT = SINGLE_MANTISSA_BITS - HALF_MANTISSA_BITS;
constexpr uint32 EXPONENT_REBIAS = 112;
// Binary32 exponent of the smallest normal half, and the shift that aligns a binary32 significand with exponent E to
// the subnormal half unit 2^-24: SUBNORMAL_SHIFT_BASE - E.
constexpr uint32 SMALLEST_NORMAL_EXPONENT = EXPONENT_REBIAS + 1;
constexpr uint32 SUBNORMAL_SHIFT_BASE = 126;
// Below 2^-25 every value rounds to zero, so a larger shift never changes the result.
constexpr uint32 MAXIMUM_SUBNORMAL_SHIFT = SINGLE_MANTISSA_BITS + 2;

[[nodiscard]] uint32 ShiftRoundingToEven(uint32 value, uint32 shift) noexcept
{
    const uint32 halfway = uint32{1} << (shift - 1U);
    const uint32 truncated = value >> shift;
    const uint32 remainder = value & ((uint32{1} << shift) - 1U);
    const bool shouldRoundUp = remainder > halfway || (remainder == halfway && (truncated & 1U) != 0);
    return truncated + (shouldRoundUp == true ? 1U : 0U);
}
} // namespace

uint16 EncodeHalfFloat(float32 value) noexcept
{
    uint32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32 sign = (bits >> SIGN_SHIFT) & HALF_SIGN_MASK;
    const uint32 magnitude = bits & SINGLE_MAGNITUDE_MASK;
    if (magnitude > SINGLE_INFINITY_BITS)
    {
        return static_cast<uint16>(sign | HALF_QUIET_NAN_BITS);
    }
    const uint32 exponent = magnitude >> SINGLE_MANTISSA_BITS;
    if (exponent < SMALLEST_NORMAL_EXPONENT)
    {
        const uint32 shift = SUBNORMAL_SHIFT_BASE - exponent;
        if (shift > MAXIMUM_SUBNORMAL_SHIFT)
        {
            return static_cast<uint16>(sign);
        }
        // Rounding up the largest subnormal produces the smallest normal half.
        const uint32 significand = (magnitude & SINGLE_MANTISSA_MASK) | SINGLE_IMPLICIT_BIT;
        return static_cast<uint16>(sign | ShiftRoundingToEven(significand, shift));
    }
    // A mantissa that rounds up carries into the exponent, which also turns 65520 and above into infinity.
    const uint32 rounded = ShiftRoundingToEven(magnitude - (EXPONENT_REBIAS << SINGLE_MANTISSA_BITS), MANTISSA_SHIFT);
    return static_cast<uint16>(sign | (rounded < HALF_INFINITY_BITS ? rounded : HALF_INFINITY_BITS));
}

float32 DecodeHalfFloat(uint16 bits) noexcept
{
    const uint32 sign = (uint32{bits} & HALF_SIGN_MASK) << SIGN_SHIFT;
    uint32 exponent = (uint32{bits} >> HALF_MANTISSA_BITS) & HALF_EXPONENT_MASK;
    uint32 mantissa = uint32{bits} & HALF_MANTISSA_MASK;
    uint32 result = sign;
    if (exponent == HALF_EXPONENT_MASK)
    {
        result |= SINGLE_INFINITY_BITS | (mantissa << MANTISSA_SHIFT);
    }
    else if (exponent != 0 || mantissa != 0)
    {
        if (exponent == 0)
        {
            // Normalize a subnormal half; each shift halves the exponent's weight.
            uint32 rebias = SMALLEST_NORMAL_EXPONENT;
            while ((mantissa & HALF_IMPLICIT_BIT) == 0)
            {
                mantissa <<= 1U;
                --rebias;
            }
            exponent = rebias;
            mantissa &= HALF_MANTISSA_MASK;
        }
        else
        {
            exponent += EXPONENT_REBIAS;
        }
        result |= (exponent << SINGLE_MANTISSA_BITS) | (mantissa << MANTISSA_SHIFT);
    }
    float32 value = 0;
    std::memcpy(&value, &result, sizeof(value));
    return value;
}
} // namespace ludus::foundation::math
