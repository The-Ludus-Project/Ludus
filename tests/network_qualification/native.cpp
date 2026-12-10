#include "fixture.hpp"
#include "native_transport.hpp"
#include "test_issuer.hpp"

#include <cstdio>
#include <cstring>

#include <openssl/rand.h>

namespace
{
using namespace ludus::network;
using namespace ludus::network::qualification;
using ludus::foundation::time::Now;

constexpr char CLIENT_IDENTITY[] = "n5-native";
constexpr char SERVER_IDENTITY[] = "n5-server";
constexpr char HEX[] = "0123456789abcdef";
constexpr usize HEX_DIGITS_PER_BYTE = 2;
constexpr usize MAX_COMMAND_BYTES = BROWSER_FRAME_BYTES * HEX_DIGITS_PER_BYTE + 16;
constexpr usize FRAME_HEX_OFFSET = 4;
constexpr uint16 FIRST_PORT = 49'152;
constexpr uint16 PORT_RANGE = 16'000;
constexpr uint16 BIND_ATTEMPTS = 32;
constexpr uint32 IPV4_LOOPBACK = 0x7f000001;

bool DecodeHex(const char* source, BorrowedView<uint8> outBytes) noexcept
{
    for (usize index = 0; index < outBytes.GetSize(); ++index)
    {
        const char* highOrNull = std::strchr(HEX, source[index * HEX_DIGITS_PER_BYTE]);
        const char* lowOrNull = std::strchr(HEX, source[index * HEX_DIGITS_PER_BYTE + 1]);
        if (highOrNull == nullptr || lowOrNull == nullptr || *highOrNull == 0 || *lowOrNull == 0)
        {
            return false;
        }
        outBytes[index] = static_cast<uint8>((highOrNull - HEX) * (sizeof(HEX) - 1) + (lowOrNull - HEX));
    }
    return true;
}

void WriteFrame(const ReceivedFrame& frame)
{
    std::printf("frame %u ", static_cast<unsigned>(frame.Lane));
    for (const uint8 byte : frame.Message.GetBytes())
    {
        std::putchar(HEX[byte / (sizeof(HEX) - 1)]);
        std::putchar(HEX[byte % (sizeof(HEX) - 1)]);
    }
    std::putchar('\n');
}

void WriteInspector(usize peer, const SessionInspector& inspector)
{
    std::printf("overwritten %zu %llu\n", peer, static_cast<unsigned long long>(inspector.GetOverwrittenCount()));
    for (usize index = 0; index < inspector.GetCount(); ++index)
    {
        InspectionRecord record;
        if (inspector.Read(index, record) == true)
        {
            std::printf("record %zu %u %u %u %u %u %u %zu %llu %llu %llu\n",
                        peer,
                        static_cast<unsigned>(record.Event),
                        static_cast<unsigned>(record.End),
                        static_cast<unsigned>(record.Field),
                        static_cast<unsigned>(record.Header.Lane),
                        record.Header.Kind,
                        record.Header.Sequence,
                        record.Bytes,
                        static_cast<unsigned long long>(record.Time.Nanoseconds),
                        static_cast<unsigned long long>(record.Header.Session),
                        static_cast<unsigned long long>(record.Generation));
        }
    }
}

bool ConnectNative(NativeTransport& inoutServer, NativeTransport& inoutClient)
{
    const ludus::foundation::uint64 seed = Now().Nanoseconds;
    SteamNetworkingIPAddr address;
    for (uint16 offset = 0; offset < BIND_ATTEMPTS; ++offset)
    {
        const uint16 port = static_cast<uint16>(FIRST_PORT + (seed + offset) % PORT_RANGE);
        address.SetIPv4(IPV4_LOOPBACK, port);
        if (inoutServer.Listen(address) == true)
        {
            return inoutClient.Connect(address);
        }
    }
    return false;
}

int Run(const CookedBytes& cooked, const Ticket& browserTicket, bool hasMismatch)
{
    ReplicationRegistry registry;
    SessionSettings settings;
    if (OpenFixture(cooked, registry, settings) == false)
    {
        return 1;
    }
    TestCertificateIssuer issuer;
    NativeRuntime runtime;
    NativeTransport serverTransport(runtime);
    NativeTransport clientTransport(runtime);
    Mailbox browserTransport;
    Session nativeConnection(serverTransport);
    Session browserConnection(browserTransport);
    Player player(clientTransport, registry);
    Authority authority(registry);
    authority.Settings = settings;
    // Close Sessions while Authority's callback contexts and inspectors still exist.
    const auto run = [&]() -> int {
        Ticket nativeTicket{};
        if (RAND_bytes(nativeTicket.GetData(), static_cast<int>(nativeTicket.GetSize())) != 1 ||
            issuer.Open() == false || runtime.Open(issuer.GetRoot()) == false ||
            serverTransport.Open(SERVER_IDENTITY, CLIENT_IDENTITY) == false ||
            clientTransport.Open(CLIENT_IDENTITY, SERVER_IDENTITY) == false ||
            issuer.Certify(serverTransport) == false || issuer.Certify(clientTransport) == false ||
            ConnectNative(serverTransport, clientTransport) == false || authority.Start() == false ||
            authority.Connect(NATIVE_PEER,
                              nativeConnection,
                              {CLIENT_IDENTITY, sizeof(CLIENT_IDENTITY) - 1},
                              nativeTicket) == false ||
            authority.Connect(BROWSER_PEER, browserConnection, browserTransport.GetPeerIdentity(), browserTicket) ==
                false ||
            player.Start(settings, nativeTicket, hasMismatch) == false)
        {
            return 2;
        }
        std::printf("fixture %u %llu %llu %u\n.\n",
                    settings.ProtocolVersion,
                    static_cast<unsigned long long>(settings.SchemaFingerprint),
                    static_cast<unsigned long long>(settings.ContentFingerprint),
                    settings.MessageBytes);
        std::fflush(stdout);
        StaticArray<char, MAX_COMMAND_BYTES> input{};
        while (std::fgets(input.GetData(), static_cast<int>(input.GetSize()), stdin) != nullptr)
        {
            const char command = input[0];
            if (command == 'q')
            {
                return 0;
            }
            if (command == 'o')
            {
                browserTransport.Open();
            }
            else if (command == 'b')
            {
                const usize length = std::strcspn(input.GetData(), "\n");
                if (length < FRAME_HEX_OFFSET || (length - FRAME_HEX_OFFSET) % HEX_DIGITS_PER_BYTE != 0 ||
                    input[2] < '0' || input[2] >= '0' + static_cast<int>(CHANNEL_COUNT))
                {
                    return 3;
                }
                const usize bytes = (length - FRAME_HEX_OFFSET) / HEX_DIGITS_PER_BYTE;
                StaticArray<uint8, BROWSER_FRAME_BYTES> frame{};
                if (bytes > frame.GetSize() ||
                    DecodeHex(input.GetData() + FRAME_HEX_OFFSET, {frame.GetData(), bytes}) == false)
                {
                    return 4;
                }
                const TransportResult result =
                    browserTransport.Push(static_cast<Channel>(input[2] - '0'), {frame.GetData(), bytes});
                std::printf("push %u\n", static_cast<unsigned>(result));
            }
            else if (command == 'n')
            {
                std::printf("submitted %u\n", static_cast<unsigned>(player.Submit(static_cast<uint8>(input[2] - '0'))));
            }
            else if (command == 'i')
            {
                WriteInspector(NATIVE_PEER, authority.GetInspector(NATIVE_PEER));
                WriteInspector(BROWSER_PEER, authority.GetInspector(BROWSER_PEER));
            }
            else if (command == 't')
            {
                const Timestamp now = Now();
                authority.Pump(now);
                player.Pump(now);
                ReceivedFrame frame;
                while (browserTransport.Pop(frame) == TransportResult::Ok)
                {
                    WriteFrame(frame);
                }
                ReplicationSample replica;
                const bool hasReplica = player.Read(replica);
                const ReplicationState& state = authority.GetState();
                std::printf("state %u %u %u %u %u %u %u %u %u %u %u %u\n",
                            static_cast<unsigned>(authority.IsReady(NATIVE_PEER)),
                            static_cast<unsigned>(authority.IsReady(BROWSER_PEER)),
                            static_cast<unsigned>(nativeConnection.GetEnd()),
                            static_cast<unsigned>(browserConnection.GetEnd()),
                            state[0],
                            state[1],
                            state[2],
                            static_cast<unsigned>(hasReplica),
                            replica.State[0],
                            replica.State[1],
                            replica.State[2],
                            replica.Tick);
            }
            else
            {
                return 5;
            }
            std::puts(".");
            std::fflush(stdout);
        }
        return 6;
    };
    const int result = run();
    nativeConnection.Close();
    browserConnection.Close();
    return result;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    if (argumentCount != 2 && argumentCount != 3)
    {
        return 1;
    }
    CookedBytes cooked;
    Ticket browserTicket;
    std::FILE* fixtureOrNull = std::fopen(arguments[1], "rb");
    if (fixtureOrNull == nullptr)
    {
        return 1;
    }
    const usize read = std::fread(cooked.GetData(), 1, cooked.GetSize(), fixtureOrNull);
    const int end = std::fgetc(fixtureOrNull);
    std::fclose(fixtureOrNull);
    StaticArray<char, TICKET_BYTES * HEX_DIGITS_PER_BYTE + 2> ticketHex{};
    if (read != cooked.GetSize() || end != EOF ||
        std::fgets(ticketHex.GetData(), static_cast<int>(ticketHex.GetSize()), stdin) == nullptr ||
        std::strcspn(ticketHex.GetData(), "\n") != ticketHex.GetSize() - 2 ||
        DecodeHex(ticketHex.GetData(), {browserTicket.GetData(), browserTicket.GetSize()}) == false)
    {
        return 1;
    }
    return Run(cooked, browserTicket, argumentCount == 3);
}
