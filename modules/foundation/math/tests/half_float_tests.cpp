#include <ludus/foundation/math/half_float.hpp>

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

namespace
{
using ludus::foundation::float32;
using ludus::foundation::uint16;
using ludus::foundation::uint32;
namespace math = ludus::foundation::math;

constexpr uint32 PATTERN_COUNT = 65536;
constexpr uint32 INFINITY_BITS = 0x7C00;
constexpr uint32 MAGNITUDE_MASK = 0x7FFF;
} // namespace

TEST_CASE("Every binary16 pattern survives a decode and encode round trip", "[math][half-float]")
{
    uint32 mismatchCount = 0;
    for (uint32 bits = 0; bits < PATTERN_COUNT; ++bits)
    {
        const float32 value = math::DecodeHalfFloat(static_cast<uint16>(bits));
        const bool isNaNPattern = (bits & MAGNITUDE_MASK) > INFINITY_BITS;
        if (isNaNPattern == true)
        {
            mismatchCount +=
                math::IsNaN(value) == true && math::IsNaN(math::DecodeHalfFloat(math::EncodeHalfFloat(value))) ? 0 : 1;
        }
        else
        {
            mismatchCount += math::EncodeHalfFloat(value) == bits ? 0 : 1;
        }
    }
    CHECK(mismatchCount == 0);
}

TEST_CASE("Half encoding rounds to nearest with ties to even across the whole range", "[math][half-float]")
{
    CHECK(math::EncodeHalfFloat(0.0F) == 0);
    CHECK(math::EncodeHalfFloat(-0.0F) == 0x8000);
    CHECK(math::EncodeHalfFloat(1.0F) == 0x3C00);
    CHECK(math::EncodeHalfFloat(-2.0F) == 0xC000);
    CHECK(math::EncodeHalfFloat(0x1p-25F) == 0);
    CHECK(math::EncodeHalfFloat(0x1.000002p-25F) == 1);
    CHECK(math::EncodeHalfFloat(0x1.8p-24F) == 2);
    CHECK(math::EncodeHalfFloat(0x1.4p-23F) == 2);
    CHECK(math::EncodeHalfFloat(0x1.ffcp-15F) == 0x0400);
    CHECK(math::EncodeHalfFloat(1.0F + 0x1p-11F) == 0x3C00);
    CHECK(math::EncodeHalfFloat(1.0F + 0x1.8p-10F) == 0x3C02);
    CHECK(math::EncodeHalfFloat(math::MAXIMUM_HALF_FLOAT) == 0x7BFF);
    CHECK(math::EncodeHalfFloat(65519.996F) == 0x7BFF);
    CHECK(math::EncodeHalfFloat(65520.0F) == INFINITY_BITS);
    CHECK(math::EncodeHalfFloat(-1.0e30F) == 0xFC00);
    CHECK(math::EncodeHalfFloat(0x1p-149F) == 0);
}
