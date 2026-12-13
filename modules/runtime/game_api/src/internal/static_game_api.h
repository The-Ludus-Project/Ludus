#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/runtime/game_api/api.h>

namespace ludus::runtime::game_api
{
struct StaticGameApi final
{
    GameApiTable Table;
    bool HasScriptDebug = false;
    /// The module advertises Capability::WorldFrame with ExtractRenderFrame in its ABI 1.2 table.
    bool HasWorldFrame = false;
};

// The image is already linked against this SDK. Validate the offered ABI
// prefix before using it. Query is optional for standalone games.
[[nodiscard]] inline bool BindStaticGameApi(GetGameApiFn entry, StaticGameApi& outApi) noexcept
{
    GameApiTable table = {};
    table.StructSize = static_cast<uint32>(sizeof(GameApiTable));
    table.AbiMajor = kAbiMajor;
    table.AbiMinor = kAbiMinor;
    if (entry(kAbiMajor, kAbiMinor, &table) != Status::Ok || table.AbiMajor != kAbiMajor ||
        table.AbiMinor > kAbiMinor || table.StructSize < offsetof(GameApiTable, Quiesce) ||
        table.StructSize > sizeof(GameApiTable) || table.Reserved != 0 || table.Create == nullptr ||
        table.Update == nullptr || table.Destroy == nullptr)
    {
        return false;
    }
    if (table.StructSize < offsetof(GameApiTable, Quiesce) + sizeof(table.Quiesce))
    {
        table.Quiesce = nullptr;
    }

    // A tail beyond the negotiated size is absent even when the host struct places a pointer there.
    if (table.StructSize < offsetof(GameApiTable, ProcessScriptDebug) + sizeof(table.ProcessScriptDebug))
    {
        table.ProcessScriptDebug = nullptr;
    }
    if (table.StructSize < offsetof(GameApiTable, ExtractRenderFrame) + sizeof(table.ExtractRenderFrame))
    {
        table.ExtractRenderFrame = nullptr;
    }
    GameMetadata metadata = {};
    metadata.StructSize = static_cast<uint32>(sizeof(GameMetadata));
    const bool hasMetadata = table.Query != nullptr && table.Query(&metadata) == Status::Ok;
    const bool hasScriptDebug = hasMetadata == true && table.AbiMinor >= 1 && table.ProcessScriptDebug != nullptr &&
                                HasCapability(metadata.Capabilities, Capability::ScriptDebug);
    const bool hasWorldFrame = hasMetadata == true && table.AbiMinor >= 2 && table.ExtractRenderFrame != nullptr &&
                               HasCapability(metadata.Capabilities, Capability::WorldFrame);
    outApi = { .Table = table, .HasScriptDebug = hasScriptDebug, .HasWorldFrame = hasWorldFrame };
    return true;
}
} // namespace ludus::runtime::game_api
