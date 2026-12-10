#pragma once

#include "native_transport.hpp"

#include <string>

#include <openssl/evp.h>

class CMsgSteamDatagramCertificate; // ludus-style: abbreviation generated Valve protocol type

namespace ludus::network
{
// Fresh fixture-only CA. Valve's protobuf schema and OpenSSL own the encoding
// and signatures. Endpoint private keys remain inside GNS.
class TestCertificateIssuer final
{
public:
    bool Open();
    [[nodiscard]] const char* GetRoot() const noexcept;
    bool Certify(NativeTransport& inoutTransport) const;

private:
    struct KeyDeleter final
    {
        void operator()(EVP_PKEY* key) const noexcept;
    };

    bool sign(CMsgSteamDatagramCertificate& inoutCertificate, std::string& outBytes) const;

    foundation::UniquePtr<EVP_PKEY, KeyDeleter> mKey;
    uint64 mKeyId = 0;
    std::string mRoot;
};
} // namespace ludus::network
