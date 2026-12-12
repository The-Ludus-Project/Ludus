#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/runtime/game_api/api.h>

namespace ludus::runtime::game_api
{
struct StaticGameApi final
{
    GameApiTable Table;
    bool HasScriptDebug = false;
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

    bool hasScriptDebug = false;
    if (table.AbiMinor >= 1 &&
        table.StructSize >= offsetof(GameApiTable, ProcessScriptDebug) + sizeof(table.ProcessScriptDebug) &&
        table.ProcessScriptDebug != nullptr && table.Query != nullptr)
    {
        GameMetadata metadata = {};
        metadata.StructSize = static_cast<uint32>(sizeof(GameMetadata));
        hasScriptDebug =
            table.Query(&metadata) == Status::Ok && HasCapability(metadata.Capabilities, Capability::ScriptDebug);
    }
    outApi = { .Table = table, .HasScriptDebug = hasScriptDebug };
    return true;
}
} // namespace ludus::runtime::game_api
