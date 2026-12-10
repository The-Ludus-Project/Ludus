#include "internal/protocol_codec.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/runtime/game_host/protocol.h>

#include <string_view>

namespace ludus::runtime::game_host::protocol
{
namespace
{
struct CommandName
{
    CommandKind Kind;
    std::string_view WireName;
};

constexpr usize COMMAND_NAME_COUNT = 15;
constexpr ludus::foundation::StaticArray<CommandName, COMMAND_NAME_COUNT> COMMAND_NAMES{
    CommandName{CommandKind::Hello, "Hello"},
    CommandName{CommandKind::Status, "Status"},
    CommandName{CommandKind::Load, "Load"},
    CommandName{CommandKind::Pause, "Pause"},
    CommandName{CommandKind::Resume, "Resume"},
    CommandName{CommandKind::Step, "Step"},
    CommandName{CommandKind::Reload, "Reload"},
    CommandName{CommandKind::ReadProperties, "ReadProperties"},
    CommandName{CommandKind::ApplyEdits, "ApplyEdits"},
    CommandName{CommandKind::ReloadAsset, "ReloadAsset"},
    CommandName{CommandKind::Stop, "Stop"},
    CommandName{CommandKind::ScriptDebug, "ScriptDebug"},
    CommandName{CommandKind::AuthorizeDebugger, "AuthorizeDebugger"},
    CommandName{CommandKind::SetFastForward, "SetFastForward"},
    CommandName{CommandKind::Ack, "Ack"},
};
} // namespace

std::string_view CommandKindName(CommandKind kind) noexcept
{
    for (const CommandName& command : COMMAND_NAMES)
    {
        if (command.Kind == kind)
        {
            return command.WireName;
        }
    }
    return "Unknown";
}

bool TryDecodeCommandKind(std::string_view name, CommandKind& outKind) noexcept
{
    for (const CommandName& command : COMMAND_NAMES)
    {
        if (command.WireName == name)
        {
            outKind = command.Kind;
            return true;
        }
    }
    return false;
}

std::string_view EventKindName(EventKind kind) noexcept
{
    switch (kind)
    {
        case EventKind::SessionReady:
            return "SessionReady";
        case EventKind::ModuleReady:
            return "ModuleReady";
        case EventKind::CommandResult:
            return "CommandResult";
        case EventKind::PropertiesChanged:
            return "PropertiesChanged";
        case EventKind::ReloadPhase:
            return "ReloadPhase";
        case EventKind::FramePresented:
            return "FramePresented";
        case EventKind::SessionEnded:
            return "SessionEnded";
    }
    return "Unknown";
}

std::string_view CommandStatusName(CommandStatus status) noexcept
{
    switch (status)
    {
        case CommandStatus::Ok:
            return "Ok";
        case CommandStatus::InvalidRequest:
            return "InvalidRequest";
        case CommandStatus::Busy:
            return "Busy";
        case CommandStatus::IncompatibleModule:
            return "IncompatibleModule";
        case CommandStatus::Superseded:
            return "Superseded";
        case CommandStatus::ReloadRejected:
            return "ReloadRejected";
        case CommandStatus::RestartRequired:
            return "RestartRequired";
        case CommandStatus::StaleRevision:
            return "StaleRevision";
        case CommandStatus::SchemaChanged:
            return "SchemaChanged";
        case CommandStatus::ProtocolError:
            return "ProtocolError";
        case CommandStatus::HostFailed:
            return "HostFailed";
        case CommandStatus::CleanupUnknown:
            return "CleanupUnknown";
    }
    return "Unknown";
}

std::string_view ReloadPhaseName(ReloadPhase phase) noexcept
{
    switch (phase)
    {
        case ReloadPhase::Validate:
            return "Validate";
        case ReloadPhase::Quiesce:
            return "Quiesce";
        case ReloadPhase::Snapshot:
            return "Snapshot";
        case ReloadPhase::Stage:
            return "Stage";
        case ReloadPhase::Commit:
            return "Commit";
        case ReloadPhase::Retire:
            return "Retire";
        case ReloadPhase::Rejected:
            return "Rejected";
        case ReloadPhase::Done:
            return "Done";
    }
    return "Unknown";
}
} // namespace ludus::runtime::game_host::protocol
