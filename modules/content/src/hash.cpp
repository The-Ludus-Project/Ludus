// Content digests are SHA-256, owned by FoundationHash (ludus/foundation/hash/sha256.hpp); Content
// keeps its Digest record type and forwards here.
#include <ludus/content/content.h>

#include <ludus/foundation/hash/sha256.hpp>

namespace ludus::content
{
namespace
{
static_assert(sizeof(Digest::Data) == foundation::SHA256_DIGEST_BYTES);

[[nodiscard]] Digest ToDigest(const foundation::Sha256Digest& digest) noexcept
{
    Digest result;
    for (usize i = 0; i < foundation::SHA256_DIGEST_BYTES; ++i)
    {
        result.Data[i] = digest.Bytes[i];
    }
    return result;
}
} // namespace

bool Hasher::Add(std::span<const uint8> data) noexcept
{
    return mHasher.Add(data);
}

Digest Hasher::Finish() const noexcept
{
    return ToDigest(mHasher.Finish());
}

Digest Hash(std::span<const uint8> data) noexcept
{
    return ToDigest(foundation::ComputeSha256(data));
}
} // namespace ludus::content
