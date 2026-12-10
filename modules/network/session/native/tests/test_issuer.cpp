#include "test_issuer.hpp"

#include <ludus/foundation/base/byte_order.hpp>

#include <ctime>

#include "steamnetworkingsockets_messages_certs.pb.h"

namespace ludus::network
{
namespace
{
constexpr uint32 CERTIFICATE_APP = 0;
constexpr usize ED25519_PUBLIC_KEY_BYTES = 32;
constexpr usize ED25519_SIGNATURE_BYTES = 64;
constexpr usize SHA256_DIGEST_BYTES = 32;
constexpr usize BASE64_INPUT_GROUP = 3;
constexpr usize BASE64_OUTPUT_GROUP = 4;
constexpr uint32 CERTIFICATE_LIFETIME_SECONDS = 600;

struct DigestDeleter final
{
    void operator()(EVP_MD_CTX* digest) const noexcept
    {
        EVP_MD_CTX_free(digest);
    }
};
} // namespace

void TestCertificateIssuer::KeyDeleter::operator()(EVP_PKEY* key) const noexcept
{
    EVP_PKEY_free(key);
}

bool TestCertificateIssuer::Open()
{
    mKey.Reset(EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519"));
    StaticArray<uint8, ED25519_PUBLIC_KEY_BYTES> publicKey{};
    usize written = publicKey.GetSize();
    StaticArray<uint8, SHA256_DIGEST_BYTES> digest{};
    unsigned digestBytes = 0;
    if (mKey.Get() == nullptr || EVP_PKEY_get_raw_public_key(mKey.Get(), publicKey.GetData(), &written) != 1 ||
        written != publicKey.GetSize() ||
        EVP_Digest(publicKey.GetData(), written, digest.GetData(), &digestBytes, EVP_sha256(), nullptr) != 1 ||
        digestBytes != digest.GetSize() ||
        foundation::TryReadLittleEndian({digest.GetData(), digest.GetSize()}, mKeyId) == false)
    {
        return false;
    }
    CMsgSteamDatagramCertificate root;
    root.set_key_type(CMsgSteamDatagramCertificate::ED25519);
    root.set_key_data(publicKey.GetData(), publicKey.GetSize());
    std::string encoded;
    if (sign(root, encoded) == false)
    {
        return false;
    }
    mRoot.resize(BASE64_OUTPUT_GROUP * ((encoded.size() + BASE64_INPUT_GROUP - 1) / BASE64_INPUT_GROUP) + 1);
    const int base64Bytes = EVP_EncodeBlock(reinterpret_cast<uint8*>(mRoot.data()),
                                            reinterpret_cast<const uint8*>(encoded.data()),
                                            static_cast<int>(encoded.size()));
    if (base64Bytes <= 0)
    {
        return false;
    }
    mRoot.resize(static_cast<usize>(base64Bytes));
    return true;
}

const char* TestCertificateIssuer::GetRoot() const noexcept
{
    return mRoot.c_str();
}

bool TestCertificateIssuer::Certify(NativeTransport& inoutTransport) const
{
    StaticArray<uint8, MAX_MESSAGE_BYTES> requestBytes{};
    usize size = 0;
    CMsgSteamDatagramCertificateRequest request;
    if (inoutTransport.RequestCertificate({requestBytes.GetData(), requestBytes.GetSize()}, size) == false ||
        request.ParseFromArray(requestBytes.GetData(), static_cast<int>(size)) == false || request.has_cert() == false)
    {
        return false;
    }
    std::string certificate;
    return sign(*request.mutable_cert(), certificate) &&
           inoutTransport.SetCertificate({reinterpret_cast<const uint8*>(certificate.data()), certificate.size()});
}

bool TestCertificateIssuer::sign(CMsgSteamDatagramCertificate& inoutCertificate, std::string& outBytes) const
{
    const std::time_t now = std::time(nullptr);
    if (now <= 0 || mKey.Get() == nullptr)
    {
        return false;
    }
    inoutCertificate.set_time_created(static_cast<uint32>(now - 1));
    inoutCertificate.set_time_expiry(static_cast<uint32>(now) + CERTIFICATE_LIFETIME_SECONDS);
    inoutCertificate.add_app_ids(CERTIFICATE_APP);
    CMsgSteamDatagramCertificateSigned issued;
    issued.set_ca_key_id(mKeyId);
    foundation::UniquePtr<EVP_MD_CTX, DigestDeleter> digest;
    digest.Reset(EVP_MD_CTX_new());
    StaticArray<uint8, ED25519_SIGNATURE_BYTES> signature{};
    usize size = signature.GetSize();
    if (inoutCertificate.SerializeToString(issued.mutable_cert()) == false || digest.Get() == nullptr ||
        EVP_DigestSignInit(digest.Get(), nullptr, nullptr, nullptr, mKey.Get()) != 1 ||
        EVP_DigestSign(digest.Get(),
                       signature.GetData(),
                       &size,
                       reinterpret_cast<const uint8*>(issued.cert().data()),
                       issued.cert().size()) != 1 ||
        size != signature.GetSize())
    {
        return false;
    }
    issued.set_ca_signature(signature.GetData(), size);
    return issued.SerializeToString(&outBytes);
}
} // namespace ludus::network
