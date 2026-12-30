// The headless Editor Play game advances once per unpaused update. The project host owns
// traversal and its resource scope so a game module never links an engine singleton.
#include <ludus/runtime/game_api/api.h>
#include <ludus/runtime/game_api/services.h>

#include <string_view>

namespace ludus::runtime::game_api
{
struct GameInstance final
{
    uint64 Frame = 0;
};
namespace
{
GameInstance gGame;

Status Query(GameMetadata* outMetadata) noexcept
{
    constexpr std::string_view IDENTITY = TRAVERSAL_IDENTITY;
    static_assert(IDENTITY.size() <= kIdentityMax);
    if (outMetadata->StructSize < sizeof(GameMetadata))
    {
        return Status::InvalidArgument;
    }
    *outMetadata = {};
    outMetadata->StructSize = sizeof(GameMetadata);
    outMetadata->AbiMajor = kAbiMajor;
    outMetadata->AbiMinor = kAbiMinor;
    outMetadata->IdentityLength = static_cast<uint32>(IDENTITY.size());
    for (usize i = 0; i < IDENTITY.size(); ++i)
    {
        outMetadata->Identity[i] = IDENTITY[i];
    }
    return Status::Ok;
}
} // namespace
} // namespace ludus::runtime::game_api

extern "C" LUDUS_GAME_API_EXPORT ludus::runtime::game_api::Status
LudusGetGameApi(ludus::foundation::uint32 major,
                ludus::foundation::uint32,
                ludus::runtime::game_api::GameApiTable* outTable) noexcept
{
    using namespace ludus::runtime::game_api;
    if (outTable == nullptr || outTable->StructSize < sizeof(GameApiTable) || major != kAbiMajor)
    {
        return Status::IncompatibleAbi;
    }
    *outTable = {};
    outTable->StructSize = sizeof(GameApiTable);
    outTable->AbiMajor = kAbiMajor;
    outTable->AbiMinor = kAbiMinor;
    outTable->Query = Query;
    outTable->Create = [](const CreateInfo*, GameInstance** outInstance) noexcept {
        gGame = {};
        *outInstance = &gGame;
        return Status::Ok;
    };
    outTable->Destroy = [](GameInstance*) noexcept {};
    outTable->Update = [](GameInstance* instance, const FrameInput* input, RenderParams* outRender) noexcept {
        if (input->FrameIndex != instance->Frame)
        {
            return Status::InvalidArgument;
        }
        ++instance->Frame;
        *outRender = {};
        return Status::Ok;
    };
    return Status::Ok;
}
