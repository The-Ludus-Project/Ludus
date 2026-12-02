#pragma once

// Bounded structural admission of an ACL 2.1.0 compressed_tracks payload, run before any ACL
// decoder code reads it. Private to the module; never installed.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/borrowed_view.hpp>

namespace ludus::animation::detail
{
/// Values the enclosing LACL header declares; the payload must agree with each.
struct AclPayloadExpectation final
{
    foundation::uint32 TrackCount = 0;
    foundation::uint32 SampleCount = 0;
    foundation::float32 SampleRateHertz = 0;
};

/// @brief Whether payload is exactly a buffer ACL 2.1.0's writer produces for Ludus's settings.
///
/// Checks the declared size and FNV-1a hash, then every header field and region against the
/// canonical layout of a uniformly sampled transform track list with variable drop-W
/// rotations and variable translations and scales, no database, stripped keyframes, loop
/// optimization or metadata. Segment boundaries are checked against the decoder's own
/// segment search for every key frame. Reads only inside payload, at any alignment, and
/// allocates nothing. A payload accepted here keeps every decoder read inside the bytes
/// ACL's writer accounted for, including its trailing padding for unaligned loads.
[[nodiscard]] bool IsAclPayloadValid(foundation::BorrowedView<const foundation::uint8> payload,
                                     const AclPayloadExpectation& expected) noexcept;
} // namespace ludus::animation::detail
