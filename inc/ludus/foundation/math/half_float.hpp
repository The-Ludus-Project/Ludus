#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::foundation::math
{
/// @brief Largest finite binary16 value.
inline constexpr float32 MAXIMUM_HALF_FLOAT = 65504.0F;

/// @brief Encode a binary32 value as IEEE 754 binary16, rounding to nearest with ties to even.
/// @param value Any binary32 value. Magnitudes that round above MAXIMUM_HALF_FLOAT become infinity; subnormal halves
/// are kept; the sign of zero is kept.
/// @return The binary16 bit pattern. A NaN returns a quiet NaN with the sign of the input and no other payload.
[[nodiscard]] uint16 EncodeHalfFloat(float32 value) noexcept;

/// @brief Decode an IEEE 754 binary16 bit pattern exactly.
/// @param bits Any binary16 bit pattern, including subnormals, infinities and NaNs.
/// @return The binary32 value; every finite binary16 value is representable.
[[nodiscard]] float32 DecodeHalfFloat(uint16 bits) noexcept;
} // namespace ludus::foundation::math
