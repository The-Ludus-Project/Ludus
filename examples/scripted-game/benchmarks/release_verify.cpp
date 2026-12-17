// Packaged, exception-free acceptance executable using the SAME production
// game.cpp/static-dispatch path as the shipping player, not a model handler.
// It replays the reviewed door fixture (door_fixture.h) through the game API:
// the uninterrupted journey, the journey restored from a checkpoint into a new
// generation, the bounded input matrix and the why-cases it can apply. The
// expected threshold is test input, so the same check covers the saved and the
// edited project.
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/runtime/behavior/behavior.h>
#include <ludus/runtime/game_api/api.h>

#include <cstdio>
#include <cstring>
#include <span>

#include "checkpoint_layout.h"
#include "contract.h"
#include "door_replay.h"
#include "package.h"

namespace
{
using namespace ludus::foundation;
namespace game = ludus::runtime::game_api;
namespace door = ludus::s7::door;
namespace project = ludus::sample;

/// Exit status when the player ran but differed from the reviewed fixture.
constexpr int REPLAY_DIVERGED = 7;
/// Fixed simulation step the native player passes to Update.
constexpr float64 FRAME_SECONDS = 1.0 / 60.0;

/// One packaged-player replay target. Every generation is a real game instance;
/// restores go through the candidate, validate and commit path of a reload.
struct GameReplay
{
    const game::GameApiTable* Table;
    game::GameInstance* InstanceOrNull = nullptr;
    game::CreateInfo Info;
    game::CheckpointHeader SavedHeader;
    StaticArray<uint8, project::MAX_CHECKPOINT_BYTES> Saved = {};
    usize SavedBytes = 0;
    uint64 FrameIndex = 0;
    uint64 Generations = 0;

    GameReplay(const game::GameApiTable& table, const game::CreateInfo& info) noexcept : Table(&table), Info(info) {}
    GameReplay(const GameReplay&) = delete;
    GameReplay& operator=(const GameReplay&) = delete;
    ~GameReplay() noexcept
    {
        DestroyInstance();
    }

    void DestroyInstance() noexcept
    {
        if (InstanceOrNull != nullptr)
        {
            Table->Destroy(InstanceOrNull);
            InstanceOrNull = nullptr;
        }
    }
};

bool WriteCheckpoint(const game::GameApiTable& table,
                     game::GameInstance* instance,
                     std::span<uint8> outBytes,
                     game::CheckpointHeader& outHeader,
                     usize& outWritten) noexcept
{
    usize capacity = 0;
    return table.CheckpointSize(instance, &capacity) == game::Status::Ok && capacity <= outBytes.size() &&
           table.WriteCheckpoint(instance, &outHeader, {outBytes.data(), outBytes.size()}, &outWritten) ==
               game::Status::Ok &&
           outWritten == capacity && outWritten > project::CHECKPOINT_STATE_OFFSET;
}

bool BeginGameReplay(void* user) noexcept
{
    GameReplay& replay = *static_cast<GameReplay*>(user);
    replay.DestroyInstance();
    ++replay.Info.ModuleGeneration;
    ++replay.Generations;
    return replay.Table->Create(&replay.Info, &replay.InstanceOrNull) == game::Status::Ok;
}

bool SaveGameReplay(void* user) noexcept
{
    GameReplay& replay = *static_cast<GameReplay*>(user);
    return replay.InstanceOrNull != nullptr && WriteCheckpoint(*replay.Table,
                                                               replay.InstanceOrNull,
                                                               {replay.Saved.GetData(), replay.Saved.GetSize()},
                                                               replay.SavedHeader,
                                                               replay.SavedBytes);
}

bool RestoreGameReplay(void* user) noexcept
{
    GameReplay& replay = *static_cast<GameReplay*>(user);
    if (replay.InstanceOrNull != nullptr && replay.Table->Quiesce(replay.InstanceOrNull) != game::Status::Ok)
    {
        return false;
    }
    ++replay.Info.ModuleGeneration;
    game::GameCandidate* candidateOrNull = nullptr;
    if (replay.Table->CreateCandidate(&replay.Info,
                                      &replay.SavedHeader,
                                      {replay.Saved.GetData(), replay.SavedBytes},
                                      &candidateOrNull) != game::Status::Ok)
    {
        return false;
    }
    game::GameInstance* restoredOrNull = nullptr;
    if (replay.Table->ValidateCandidate(candidateOrNull) != game::Status::Ok ||
        replay.Table->CommitCandidate(candidateOrNull, &restoredOrNull) != game::Status::Ok)
    {
        replay.Table->DiscardCandidate(candidateOrNull);
        return false;
    }
    replay.DestroyInstance();
    replay.InstanceOrNull = restoredOrNull;
    ++replay.Generations;
    return replay.Table->Resume(replay.InstanceOrNull) == game::Status::Ok;
}

/// Published game values the host would save in a checkpoint.
struct Published
{
    uint64 Tick = 0;
    uint64 Applied = 0;
    uint64 Execution = 0;
    project::State State;
};

/// Reads the published values through the checkpoint the host would save.
bool ReadPublished(const GameReplay& replay, Published& outPublished) noexcept
{
    StaticArray<uint8, project::MAX_CHECKPOINT_BYTES> bytes = {};
    game::CheckpointHeader header;
    usize written = 0;
    ludus::runtime::behavior::Record record;
    return replay.InstanceOrNull != nullptr &&
           WriteCheckpoint(*replay.Table, replay.InstanceOrNull, {bytes.GetData(), bytes.GetSize()}, header, written) ==
               true &&
           TryReadLittleEndian({bytes.GetData() + project::CHECKPOINT_TICK_OFFSET, sizeof(uint64)},
                               outPublished.Tick) == true &&
           TryReadLittleEndian({bytes.GetData() + project::CHECKPOINT_APPLIED_OFFSET, sizeof(uint64)},
                               outPublished.Applied) == true &&
           TryReadLittleEndian({bytes.GetData() + project::CHECKPOINT_EXECUTION_OFFSET, sizeof(uint64)},
                               outPublished.Execution) == true &&
           ludus::runtime::behavior::DecodeState(
               project::SCHEMA,
               std::span<const uint8>(bytes.GetData(), written).subspan(project::CHECKPOINT_STATE_OFFSET),
               record) == true &&
           project::TryReadState(record, outPublished.State) == true;
}

/// @brief Delivers one Update. A quiesced tick runs between the game's own Quiesce and Resume.
///
/// The player records no request evidence: a tick counts as evaluated when the published invocation tick advanced.
bool StepGameReplay(void* user,
                    uint32 heldActions,
                    const door::Conditions& conditions,
                    door::TickRecord& outRecord) noexcept
{
    GameReplay& replay = *static_cast<GameReplay*>(user);
    Published before;
    if (conditions.IsDoorLocked == true || ReadPublished(replay, before) == false ||
        (conditions.IsQuiesced == true && replay.Table->Quiesce(replay.InstanceOrNull) != game::Status::Ok))
    {
        return false;
    }
    game::FrameInput input;
    input.FrameIndex = replay.FrameIndex++;
    input.DeltaSeconds = FRAME_SECONDS;
    input.HeldActions = heldActions;
    game::RenderParams output;
    Published after;
    if (replay.Table->Update(replay.InstanceOrNull, &input, &output) != game::Status::Ok ||
        (conditions.IsQuiesced == true && replay.Table->Resume(replay.InstanceOrNull) != game::Status::Ok) ||
        ReadPublished(replay, after) == false)
    {
        return false;
    }
    // The sample renders an opened door as a green clear colour.
    outRecord =
    {
        .Observed =
        {
            .Interactions = after.State.Interactions,
            .Commands = static_cast<uint32>(after.Applied),
            .IsDoorOpen = output.ClearGreen > 0.0F && output.ClearRed == 0.0F,
        },
        .IsEvaluated = after.Tick != before.Tick,
        .Request = door::RequestEvidence::Unrecorded,
        .Execution = after.Execution,
    };
    return true;
}

/// Parses `--threshold <digit>`, the expected number of fresh interactions before the door opens.
bool TryParseArguments(int argc, char** argv, uint32& outThreshold) noexcept
{
    if (argc != 3 || std::strcmp(argv[1], "--threshold") != 0 || std::strlen(argv[2]) != 1 || argv[2][0] < '0' ||
        argv[2][0] > '9')
    {
        return false;
    }
    outThreshold = static_cast<uint32>(argv[2][0] - '0');
    return door::IsSupportedThreshold(outThreshold);
}
} // namespace
int main(int argc, char** argv)
{
    uint32 threshold = 0;
    if (TryParseArguments(argc, argv, threshold) == false)
    {
        return 1;
    }
    game::GameApiTable table{ .StructSize = sizeof(game::GameApiTable) };
    if (LudusGetGameApi(game::kAbiMajor, game::kAbiMinor, &table) != game::Status::Ok ||
        table.ProcessScriptDebug != nullptr)
    {
        return 1;
    }
    game::GameMetadata metadata{ .StructSize = sizeof(game::GameMetadata) };
    if (table.Query(&metadata) != game::Status::Ok ||
        (metadata.Capabilities & static_cast<uint32>(game::Capability::ScriptDebug)) != 0 ||
        metadata.IdentityLength != std::strlen(LUDUS_EXAMPLE_IDENTITY) ||
        std::memcmp(metadata.Identity, LUDUS_EXAMPLE_IDENTITY, metadata.IdentityLength) != 0)
    {
        return 2;
    }
    const game::CreateInfo info
    {
        .StructSize = sizeof(game::CreateInfo),
        .ProjectId = 2,
        .GameId = 3,
        .ModuleGeneration = 3,
        .AuthoredDocument = {},
    };
    door::Report report;
    uint64 generations = 0;
    {
        GameReplay replay(table, info);
        const door::Driver driver
        {
            .User = &replay,
            .Begin = BeginGameReplay,
            .Save = SaveGameReplay,
            .Restore = RestoreGameReplay,
            .Step = StepGameReplay,
            .HasRequestEvidence = false,
            .CanLockDoor = false,
        };
        if (door::RunReplays(driver, threshold, report) == false)
        {
            return 3;
        }
        generations = replay.Generations;
    }
    // Build and package identities for the evidence report.
    door::WriteText("{\"version\":1,\"identity\":\"");
    door::WriteText(LUDUS_EXAMPLE_IDENTITY);
    door::WriteText("\",\"package\":\"");
    door::WriteText(project::PACKAGE_KEY);
    door::WriteText("\",\"generations\":");
    door::WriteNumber(generations);
    door::WriteText(",\"report\":");
    door::WriteReport(report);
    door::WriteText("}\n");
    if (std::ferror(stdout) != 0)
    {
        return 4;
    }
    return report.HasPassed() == true ? 0 : REPLAY_DIVERGED;
}
