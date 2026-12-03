#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/host_services.h"
#include "internal/module_loader.h"

#include <ludus/runtime/game_api/api.h>
#include <ludus/runtime/game_host/protocol.h>

#include <string_view>

namespace ludus::runtime::game_host
{
struct ReloadRequest
{
    std::string_view ModulePath;
    uint64 ProjectId = 0;
    uint64 GameId = 0;
    uint64 ActiveGeneration = 0;
    uint64 NewGeneration = 0;
    bool IsPaused = false;
};

// A synchronous borrow of the active generation's publication slots. A
// pre-commit rejection keeps the module, service provider and instance intact.
struct ReloadActiveGeneration
{
    LoadedModule& Module;
    HostServiceProvider& Services;
    game_api::GameInstance*& InstanceOrNull;
    bool& IsQuiesced;
};

struct ReloadOutcome
{
    protocol::CommandStatus Status = protocol::CommandStatus::Ok;
    bool IsCleanupUnknown = false;
};

// The session publishes its generation and timing metadata with the swap,
// before Retire is reported. Both callbacks run inline on the session owner.
struct ReloadObserver
{
    void* Context;
    void (*ReportPhase)(void* context, protocol::ReloadPhase phase) noexcept;
    void (*PublishGeneration)(void* context, uint64 generation) noexcept;
};

class ReloadTransaction final
{
public:
    // The caller admits the command, serializes it against gameplay and
    // supplies an active reload-capable instance. The transaction owns staging
    // and retirement. Uncertain cleanup pins the affected code and services.
    [[nodiscard]] ReloadOutcome
    Execute(const ReloadRequest& request, ReloadActiveGeneration inoutActive, const ReloadObserver& observer) noexcept;

private:
    LoadedModule mRetiredModule;
    HostServiceProvider mRetiredServices;
};
} // namespace ludus::runtime::game_host
