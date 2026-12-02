// PCG32 XSH-RR output / bounded / float mapping (design §11). The algorithm is
// adapted from the PCG reference (Apache-2.0; see random.hpp provenance note).
// No <cmath> needed; all integer arithmetic is modulo-2^64 unsigned.

#include <ludus/foundation/math/random.hpp>

#include "internal/random_mix.hpp"

#include <ludus/foundation/base/checked_integer.hpp>

namespace ludus::foundation::math
{
uint32 RandomStream::NextUInt32() noexcept
{
    // Compute the output from the OLD state, then advance (PCG order).
    const uint64 oldState = mState;
    stepState();
    // XSH-RR: xorshift ((old>>18)^old)>>27 narrowed to uint32, rotate right by
    // old>>59. Shift counts are chosen so there is never a shift by 32.
    const uint32 xorShifted = static_cast<uint32>(((oldState >> 18u) ^ oldState) >> 27u);
    const uint32 rot = static_cast<uint32>(oldState >> 59u);
    // Rotate right by `rot` in [0,31]. The (-rot & 31) form avoids a shift by 32
    // when rot==0.
    return (xorShifted >> rot) | (xorShifted << ((0u - rot) & 31u));
}

MathStatus RandomStream::TryNextBounded(uint32 bound, uint32& out) noexcept
{
    if (bound == 0u)
    {
        return MathStatus::InvalidArgument; // stream unchanged, out unchanged
    }
    // threshold = (2^32 - bound) % bound = (-bound) % bound in uint32.
    const uint32 threshold = (0u - bound) % bound;
    for (;;)
    {
        const uint32 r = NextUInt32();
        if (r >= threshold)
        {
            out = r % bound;
            return MathStatus::Success;
        }
    }
}

namespace
{
/// Precondition: the positive total fits uint32 and the ticket is below it.
usize SelectWeightedIndex(BorrowedView<const uint32> weights, uint32 ticket) noexcept
{
    uint32 prefix = 0;
    for (usize index = 0; index < weights.GetSize(); ++index)
    {
        // The admitted total bounds each prefix, and prefix equals the sum of all preceding weights.
        prefix += weights[index];
        if (ticket < prefix)
        {
            return index;
        }
    }
    LUDUS_UNREACHABLE();
}
} // namespace

MathStatus TryGetWeightTotal(BorrowedView<const uint32> weights, uint32& outTotal) noexcept
{
    if (weights.IsValid() == false)
    {
        return MathStatus::InvalidArgument;
    }
    uint32 total = 0;
    for (const uint32 weight : weights)
    {
        if (core::TryAdd(total, weight, total) == false)
        {
            return MathStatus::OutOfRange;
        }
    }
    if (total == 0)
    {
        return MathStatus::InvalidArgument;
    }
    outTotal = total;
    return MathStatus::Success;
}

MathStatus TrySelectWeightedIndex(BorrowedView<const uint32> weights, uint32 ticket, usize& outIndex) noexcept
{
    uint32 total = 0;
    const MathStatus status = TryGetWeightTotal(weights, total);
    if (status != MathStatus::Success)
    {
        return status;
    }
    if (ticket >= total)
    {
        return MathStatus::InvalidArgument;
    }
    outIndex = SelectWeightedIndex(weights, ticket);
    return MathStatus::Success;
}

MathStatus TryNextWeightedIndex(BorrowedView<const uint32> weights, RandomStream& inoutStream, usize& outIndex) noexcept
{
    uint32 total = 0;
    const MathStatus status = TryGetWeightTotal(weights, total);
    if (status != MathStatus::Success)
    {
        return status;
    }
    uint32 ticket = 0;
    const MathStatus drawn = inoutStream.TryNextBounded(total, ticket);
    if (drawn != MathStatus::Success)
    {
        return drawn;
    }
    outIndex = SelectWeightedIndex(weights, ticket);
    return MathStatus::Success;
}

MathStatus TryMakeRandomStream(uint64 rootSeed, RandomOwner owner, RandomStream& outStream) noexcept
{
    if (owner.Domain == 0u)
    {
        return MathStatus::InvalidArgument;
    }
    const uint64 domainKey = internal::DeriveDomainKey(rootSeed, owner.Domain);
    RandomStream stream;
    // A uint32 selector never exceeds the PCG selector limit; the check keeps the failure contract explicit.
    if (stream.TryReseed(internal::Mix64(domainKey + owner.Scope), owner.Domain) == false)
    {
        return MathStatus::InvalidArgument;
    }
    outStream = stream;
    return MathStatus::Success;
}

float32 RandomStream::NextFloat01() noexcept
{
    // High 24 bits * 2^-24 -> [0,1). Exactly representable scale.
    const uint32 bits = NextUInt32() >> 8u; // top 24 bits
    return static_cast<float32>(bits) * (1.0f / 16777216.0f);
}
} // namespace ludus::foundation::math
