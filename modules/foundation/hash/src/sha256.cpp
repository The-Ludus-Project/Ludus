// Thanks to NIST, "Secure Hash Standard (SHS)", FIPS PUB 180-4 (2015), sections
// 4.1.2/4.2.2, 5.1.1/5.2.1/5.3.3 and 6.2, for the SHA-256 functions, constants,
// preprocessing and compression algorithm: https://doi.org/10.6028/NIST.FIPS.180-4
// This specification citation identifies the algorithm; it does not establish
// the implementation's original code provenance or imply FIPS validation.
// The implementation moved here from Ludus::Content, which now forwards to it.
#include <ludus/foundation/hash/sha256.hpp>

#include <ludus/foundation/base/config.h>

#if defined(LUDUS_ARCH_ARM64) && defined(__ARM_FEATURE_SHA2)
#    include <arm_neon.h>
#endif

namespace ludus::foundation
{
namespace
{
/// Rounds of the compression function, one per round constant.
constexpr usize ROUND_COUNT = 64;
/// The SHA-256 round constants K (FIPS 180-4 section 4.2.2).
constexpr uint32 ROUND_CONSTANTS[ROUND_COUNT] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
/// The initial hash value H(0) (FIPS 180-4 section 5.3.3).
constexpr uint32 INITIAL_STATE[SHA256_STATE_WORDS] =
    {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
/// Bits in a byte and in a 32-bit word.
constexpr uint32 BITS_PER_BYTE = 8;
constexpr uint32 BITS_PER_WORD = 32;
/// Bytes in a 32-bit word and in the message length field that ends the padding.
constexpr usize WORD_BYTES = sizeof(uint32);
constexpr usize LENGTH_BYTES = sizeof(uint64);
/// Words of one message block, read big-endian.
constexpr usize BLOCK_WORDS = SHA256_BLOCK_BYTES / WORD_BYTES;
/// The byte that starts the padding: a single 1 bit (FIPS 180-4 section 5.1.1).
constexpr uint8 PADDING_MARKER = 0x80;
// Rotation and shift amounts of the four functions (FIPS 180-4 equations 4.4-4.7).
/// Rotations an upper-case sigma function combines.
constexpr usize UPPER_SIGMA_ROTATION_COUNT = 3;
constexpr uint32 UPPER_SIGMA0_ROTATIONS[UPPER_SIGMA_ROTATION_COUNT] = {2, 13, 22};
constexpr uint32 UPPER_SIGMA1_ROTATIONS[UPPER_SIGMA_ROTATION_COUNT] = {6, 11, 25};
constexpr uint32 LOWER_SIGMA0_ROTATIONS[2] = {7, 18};
constexpr uint32 LOWER_SIGMA0_SHIFT = 3;
constexpr uint32 LOWER_SIGMA1_ROTATIONS[2] = {17, 19};
constexpr uint32 LOWER_SIGMA1_SHIFT = 10;
// Message schedule distances W(t-2), W(t-7), W(t-15) and W(t-16) (FIPS 180-4 section 6.2.2).
constexpr usize SCHEDULE_LAG_SIGMA1 = 2;
constexpr usize SCHEDULE_LAG_ADDED = 7;
constexpr usize SCHEDULE_LAG_SIGMA0 = 15;
constexpr usize SCHEDULE_LAG_OLDEST = 16;

[[nodiscard]] uint32 Rotate(uint32 value, uint32 amount) noexcept
{
    return (value >> amount) | (value << (BITS_PER_WORD - amount));
}

[[nodiscard]] uint32 ReadBigEndianWord(const uint8* bytes) noexcept
{
    uint32 value = 0;
    for (usize i = 0; i < WORD_BYTES; ++i)
    {
        value = (value << BITS_PER_BYTE) | bytes[i];
    }
    return value;
}

/// Compress one 64-byte block into `inoutState` (FIPS 180-4 section 6.2.2).
void CompressBlock(const uint8* input, uint32* inoutState) noexcept
{
    uint32 schedule[ROUND_COUNT]{};
    for (usize i = 0; i < BLOCK_WORDS; ++i)
    {
        schedule[i] = ReadBigEndianWord(input + i * WORD_BYTES);
    }
    for (usize i = BLOCK_WORDS; i < ROUND_COUNT; ++i)
    {
        const uint32 early = schedule[i - SCHEDULE_LAG_SIGMA0];
        const uint32 late = schedule[i - SCHEDULE_LAG_SIGMA1];
        const uint32 lowerSigma0 = Rotate(early, LOWER_SIGMA0_ROTATIONS[0]) ^ Rotate(early, LOWER_SIGMA0_ROTATIONS[1]) ^
                                   (early >> LOWER_SIGMA0_SHIFT);
        const uint32 lowerSigma1 = Rotate(late, LOWER_SIGMA1_ROTATIONS[0]) ^ Rotate(late, LOWER_SIGMA1_ROTATIONS[1]) ^
                                   (late >> LOWER_SIGMA1_SHIFT);
        schedule[i] = schedule[i - SCHEDULE_LAG_OLDEST] + lowerSigma0 + schedule[i - SCHEDULE_LAG_ADDED] + lowerSigma1;
    }
    uint32 working[SHA256_STATE_WORDS]{};
    for (usize i = 0; i < SHA256_STATE_WORDS; ++i)
    {
        working[i] = inoutState[i];
    }
    // The working variables a-h of FIPS 180-4, by index.
    enum Variable : uint8
    {
        A,
        B,
        C,
        D,
        E,
        F,
        G,
        H,
    };
    for (usize i = 0; i < ROUND_COUNT; ++i)
    {
        const uint32 e = working[E];
        const uint32 a = working[A];
        const uint32 upperSigma1 = Rotate(e, UPPER_SIGMA1_ROTATIONS[0]) ^ Rotate(e, UPPER_SIGMA1_ROTATIONS[1]) ^
                                   Rotate(e, UPPER_SIGMA1_ROTATIONS[2]);
        const uint32 choose = (e & working[F]) ^ ((~e) & working[G]);
        const uint32 first = working[H] + upperSigma1 + choose + ROUND_CONSTANTS[i] + schedule[i];
        const uint32 upperSigma0 = Rotate(a, UPPER_SIGMA0_ROTATIONS[0]) ^ Rotate(a, UPPER_SIGMA0_ROTATIONS[1]) ^
                                   Rotate(a, UPPER_SIGMA0_ROTATIONS[2]);
        const uint32 majority = (a & working[B]) ^ (a & working[C]) ^ (working[B] & working[C]);
        const uint32 second = upperSigma0 + majority;
        working[H] = working[G];
        working[G] = working[F];
        working[F] = e;
        working[E] = working[D] + first;
        working[D] = working[C];
        working[C] = working[B];
        working[B] = a;
        working[A] = first + second;
    }
    for (usize i = 0; i < SHA256_STATE_WORDS; ++i)
    {
        inoutState[i] += working[i];
    }
}

#if defined(LUDUS_ARCH_ARM64) && defined(__ARM_FEATURE_SHA2)
// Thanks to Arm, "Arm C Language Extensions" (ACLE), Cryptographic extensions
// (SHA2 intrinsics): https://arm-software.github.io/acle/. Each SHA256H/SHA256H2
// pair performs four rounds; SHA256SU0/SU1 extend the message schedule. The
// four-round grouping follows Jeffrey Walton's public-domain SHA-Intrinsics
// (https://github.com/noloader/SHA-Intrinsics); this is a separate implementation.
// Selected at compile time only; other targets use the portable CompressBlock above.
/// 32-bit words per vector register and per four-round group.
constexpr usize LANE_WORDS = 4;
/// Bytes per vector register.
constexpr usize LANE_BYTES = LANE_WORDS * sizeof(uint32);
/// Message vectors per block: SHA256_BLOCK_BYTES / LANE_BYTES.
constexpr usize MESSAGE_VECTORS = SHA256_BLOCK_BYTES / LANE_BYTES;
/// Four-round groups per block (64 rounds).
constexpr usize ROUND_GROUPS = ROUND_COUNT / LANE_WORDS;
/// Groups whose message vector must still be extended for a later group.
constexpr usize EXTENDED_GROUPS = ROUND_GROUPS - MESSAGE_VECTORS;
void CompressBlocks(const uint8* input, usize blockCount, uint32* inoutState) noexcept
{
    uint32x4_t abcd = vld1q_u32(inoutState);
    uint32x4_t efgh = vld1q_u32(inoutState + LANE_WORDS);
    for (usize block = 0; block < blockCount; ++block)
    {
        const uint8* bytes = input + block * SHA256_BLOCK_BYTES;
        const uint32x4_t savedAbcd = abcd;
        const uint32x4_t savedEfgh = efgh;
        uint32x4_t message[MESSAGE_VECTORS];
        for (usize vector = 0; vector < MESSAGE_VECTORS; ++vector)
        {
            message[vector] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(bytes + vector * LANE_BYTES)));
        }
        for (usize group = 0; group < ROUND_GROUPS; ++group)
        {
            const usize current = group % MESSAGE_VECTORS;
            const uint32x4_t scheduled = vaddq_u32(message[current], vld1q_u32(ROUND_CONSTANTS + group * LANE_WORDS));
            if (group < EXTENDED_GROUPS)
            {
                message[current] =
                    vsha256su1q_u32(vsha256su0q_u32(message[current], message[(current + 1) % MESSAGE_VECTORS]),
                                    message[(current + 2) % MESSAGE_VECTORS],
                                    message[(current + MESSAGE_VECTORS - 1) % MESSAGE_VECTORS]);
            }
            const uint32x4_t previousAbcd = abcd;
            abcd = vsha256hq_u32(abcd, efgh, scheduled);
            efgh = vsha256h2q_u32(efgh, previousAbcd, scheduled);
        }
        abcd = vaddq_u32(abcd, savedAbcd);
        efgh = vaddq_u32(efgh, savedEfgh);
    }
    vst1q_u32(inoutState, abcd);
    vst1q_u32(inoutState + LANE_WORDS, efgh);
}
#else
void CompressBlocks(const uint8* input, usize blockCount, uint32* inoutState) noexcept
{
    for (usize block = 0; block < blockCount; ++block)
    {
        CompressBlock(input + block * SHA256_BLOCK_BYTES, inoutState);
    }
}
#endif
} // namespace

Sha256Hasher::Sha256Hasher() noexcept
{
    for (usize i = 0; i < SHA256_STATE_WORDS; ++i)
    {
        mState[i] = INITIAL_STATE[i];
    }
}

bool Sha256Hasher::Add(std::span<const uint8> bytes) noexcept
{
    if (bytes.size() > static_cast<uint64>(-1) / BITS_PER_BYTE - mByteCount)
    {
        return false;
    }
    mByteCount += bytes.size();
    const uint8* input = bytes.data();
    usize remaining = bytes.size();
    // Complete a buffered partial block first, then compress whole blocks in place.
    if (mTailCount != 0)
    {
        const usize space = SHA256_BLOCK_BYTES - mTailCount;
        const usize take = remaining < space ? remaining : space;
        for (usize i = 0; i < take; ++i)
        {
            mTail[mTailCount + i] = input[i];
        }
        mTailCount += take;
        input += take;
        remaining -= take;
        if (mTailCount < SHA256_BLOCK_BYTES)
        {
            return true;
        }
        CompressBlocks(mTail, 1, mState);
        mTailCount = 0;
    }
    const usize blockCount = remaining / SHA256_BLOCK_BYTES;
    CompressBlocks(input, blockCount, mState);
    input += blockCount * SHA256_BLOCK_BYTES;
    remaining -= blockCount * SHA256_BLOCK_BYTES;
    for (usize i = 0; i < remaining; ++i)
    {
        mTail[i] = input[i];
    }
    mTailCount = remaining;
    return true;
}

Sha256Digest Sha256Hasher::Finish() const noexcept
{
    uint32 state[SHA256_STATE_WORDS]{};
    for (usize i = 0; i < SHA256_STATE_WORDS; ++i)
    {
        state[i] = mState[i];
    }
    // The tail, the marker and the length fill one block, or two when the length does not fit.
    uint8 tail[2 * SHA256_BLOCK_BYTES]{};
    for (usize i = 0; i < mTailCount; ++i)
    {
        tail[i] = mTail[i];
    }
    tail[mTailCount] = PADDING_MARKER;
    const usize paddedBytes =
        mTailCount < SHA256_BLOCK_BYTES - LENGTH_BYTES ? SHA256_BLOCK_BYTES : 2 * SHA256_BLOCK_BYTES;
    const uint64 bitCount = mByteCount * BITS_PER_BYTE;
    for (usize i = 0; i < LENGTH_BYTES; ++i)
    {
        tail[paddedBytes - 1 - i] = static_cast<uint8>(bitCount >> (i * BITS_PER_BYTE));
    }
    CompressBlock(tail, state);
    if (paddedBytes == 2 * SHA256_BLOCK_BYTES)
    {
        CompressBlock(tail + SHA256_BLOCK_BYTES, state);
    }
    Sha256Digest digest;
    for (usize i = 0; i < SHA256_DIGEST_BYTES; ++i)
    {
        const uint32 shift = BITS_PER_WORD - BITS_PER_BYTE * static_cast<uint32>(i % WORD_BYTES + 1);
        digest.Bytes[i] = static_cast<uint8>(state[i / WORD_BYTES] >> shift);
    }
    return digest;
}

Sha256Digest ComputeSha256(std::span<const uint8> bytes) noexcept
{
    Sha256Hasher hasher;
    static_cast<void>(hasher.Add(bytes));
    return hasher.Finish();
}
} // namespace ludus::foundation
