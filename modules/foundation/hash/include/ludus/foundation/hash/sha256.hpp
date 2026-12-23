#pragma once

#include <ludus/foundation/base/types.h>

#include <span>

/// @file
/// SHA-256 content digests (FIPS 180-4), the owner of the algorithm that Content's integrity
/// records and other exact content identities use. See docs/wiki/guides/hashing.md for choosing
/// between this digest and the noncryptographic fingerprints of hash.hpp.
namespace ludus::foundation
{
/// Bytes in a SHA-256 digest.
inline constexpr usize SHA256_DIGEST_BYTES = 32;
/// Bytes in one SHA-256 message block.
inline constexpr usize SHA256_BLOCK_BYTES = 64;
/// 32-bit words of SHA-256 chaining state.
inline constexpr usize SHA256_STATE_WORDS = 8;

/// @brief A SHA-256 digest in the byte order FIPS 180-4 prints it (big-endian words).
///
/// Equal digests identify equal content for integrity and identity purposes; compare whole digests.
struct Sha256Digest final
{
    /// Digest bytes, most significant byte of the first state word first.
    uint8 Bytes[SHA256_DIGEST_BYTES]{};
    /// True when every digest byte is equal: equal digests identify equal input bytes, barring a
    /// SHA-256 collision.
    [[nodiscard]] bool operator==(const Sha256Digest&) const noexcept = default;
};

/// @brief Incremental SHA-256 over bytes added in any number of pieces.
///
/// Adding pieces and then calling Finish gives the digest of their concatenation. Finish does not
/// change the hasher, so more bytes may be added afterwards. Allocation-free; not thread-safe.
class Sha256Hasher final
{
public:
    /// @brief Start an empty message.
    Sha256Hasher() noexcept;
    /// @brief Append `bytes` to the message.
    /// @return False, leaving the hasher unchanged, when the message would exceed the 2^64 - 1 bit
    /// length SHA-256 encodes.
    [[nodiscard]] bool Add(std::span<const uint8> bytes) noexcept;
    /// @brief Return the digest of every byte added so far.
    [[nodiscard]] Sha256Digest Finish() const noexcept;

private:
    uint32 mState[SHA256_STATE_WORDS]{};
    uint8 mTail[SHA256_BLOCK_BYTES]{};
    usize mTailCount = 0;
    uint64 mByteCount = 0;
};

/// @brief Return the SHA-256 digest of `bytes`. Allocation-free and reentrant.
[[nodiscard]] Sha256Digest ComputeSha256(std::span<const uint8> bytes) noexcept;
} // namespace ludus::foundation
