// Packaged, exception-free acceptance executable using the SAME production
// game.cpp/static-dispatch path as the shipping player, not a model handler.
// It replays the reviewed door fixture (door_fixture.h) through the game API:
// the uninterrupted journey, the journey restored from a checkpoint into a new
// generation, the bounded input matrix, every why-case and the two-door variant.
// The expected threshold is test input, so the same check covers the saved and
// the edited project.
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
#include "door_input.h"
#include "door_replay.h"
#include "door_trace.h"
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
    uint64 Execution = 0;
    /// Door request of the last completed invocation, 0 when it made none.
    uint64 RequestOperation = 0;
    uint64 RequestStatus = 0;
    /// Per door, indexed by slot.
    StaticArray<uint64, project::DOOR_COUNT> Applied = {};
    StaticArray<project::State, project::DOOR_COUNT> States = {};
};

bool ReadField(std::span<const uint8> bytes, usize offset, uint64& outValue) noexcept
{
    return TryReadLittleEndian({bytes.data() + offset, sizeof(uint64)}, outValue);
}

bool DecodeDoor(std::span<const uint8> bytes, project::State& outState) noexcept
{
    ludus::runtime::behavior::Record record;
    return ludus::runtime::behavior::DecodeState(project::SCHEMA, bytes, record) == true &&
           project::TryReadState(record, outState) == true;
}

/// Reads the published values through the checkpoint the host would save.
bool ReadPublished(const GameReplay& replay, Published& outPublished) noexcept
{
    StaticArray<uint8, project::MAX_CHECKPOINT_BYTES> storage = {};
    game::CheckpointHeader header;
    usize written = 0;
    uint64 firstBytes = 0;
    if (replay.InstanceOrNull == nullptr ||
        WriteCheckpoint(*replay.Table,
                        replay.InstanceOrNull,
                        {storage.GetData(), storage.GetSize()},
                        header,
                        written) == false ||
        header.SchemaVersion != project::CHECKPOINT_SCHEMA_VERSION)
    {
        return false;
    }
    const std::span<const uint8> bytes(storage.GetData(), written);
    if (ReadField(bytes, project::CHECKPOINT_TICK_OFFSET, outPublished.Tick) == false ||
        ReadField(bytes, project::CHECKPOINT_APPLIED_OFFSET, outPublished.Applied[0]) == false ||
        ReadField(bytes, project::CHECKPOINT_EXECUTION_OFFSET, outPublished.Execution) == false ||
        ReadField(bytes, project::CHECKPOINT_SECOND_APPLIED_OFFSET, outPublished.Applied[1]) == false ||
        ReadField(bytes, project::CHECKPOINT_REQUEST_OPERATION_OFFSET, outPublished.RequestOperation) == false ||
        ReadField(bytes, project::CHECKPOINT_REQUEST_STATUS_OFFSET, outPublished.RequestStatus) == false ||
        ReadField(bytes, project::CHECKPOINT_FIRST_STATE_BYTES_OFFSET, firstBytes) == false ||
        firstBytes > written - project::CHECKPOINT_STATE_OFFSET)
    {
        return false;
    }
    const std::span<const uint8> states = bytes.subspan(project::CHECKPOINT_STATE_OFFSET);
    return DecodeDoor(states.first(static_cast<usize>(firstBytes)), outPublished.States[0]) == true &&
           DecodeDoor(states.subspan(static_cast<usize>(firstBytes)), outPublished.States[1]) == true;
}

/// Delivers one Update with the given held actions.
bool UpdateGame(GameReplay& inoutReplay, uint32 heldActions, game::RenderParams& outRender) noexcept
{
    game::FrameInput input;
    input.FrameIndex = inoutReplay.FrameIndex++;
    input.DeltaSeconds = FRAME_SECONDS;
    input.HeldActions = heldActions;
    return inoutReplay.Table->Update(inoutReplay.InstanceOrNull, &input, &outRender) == game::Status::Ok;
}

/// @brief Delivers one Update to the first door. A quiesced tick runs between the game's own Quiesce and Resume;
/// a locked tick holds the game's lock action.
///
/// A tick counts as evaluated when the published invocation tick advanced. The request evidence is the door
/// request the game published for that invocation.
bool StepGameReplay(void* user,
                    uint32 heldActions,
                    const door::Conditions& conditions,
                    door::TickRecord& outRecord) noexcept
{
    GameReplay& replay = *static_cast<GameReplay*>(user);
    const ludus::runtime::behavior::Operation* doorOrNull = door::FindDoorOperationOrNull(project::SCHEMA);
    Published before;
    if (doorOrNull == nullptr || ReadPublished(replay, before) == false ||
        (conditions.IsQuiesced == true && replay.Table->Quiesce(replay.InstanceOrNull) != game::Status::Ok))
    {
        return false;
    }
    game::RenderParams output;
    Published after;
    if (UpdateGame(replay, heldActions | (conditions.IsDoorLocked == true ? project::LOCK_ACTION : 0), output) ==
            false ||
        (conditions.IsQuiesced == true && replay.Table->Resume(replay.InstanceOrNull) != game::Status::Ok) ||
        ReadPublished(replay, after) == false)
    {
        return false;
    }
    const bool isEvaluated = after.Tick != before.Tick;
    const bool isRequested = isEvaluated == true && after.RequestOperation == doorOrNull->Id;
    // The sample renders an opened first door as a green clear colour.
    outRecord = {};
    outRecord.Observed =
    {
        .Interactions = after.States[0].Interactions,
        .Commands = static_cast<uint32>(after.Applied[0]),
        .IsDoorOpen = output.ClearGreen > 0.0F && output.ClearRed == 0.0F,
    };
    outRecord.IsEvaluated = isEvaluated;
    outRecord.Request = isRequested == true ? door::RequestEvidence::Requested : door::RequestEvidence::None;
    outRecord.RequestStatus = static_cast<ludus::runtime::behavior::CommandStatus>(after.RequestStatus);
    outRecord.Execution = after.Execution;
    return true;
}

/// @brief Presses and releases the interact action at one door, then reads both doors.
///
/// The second door is selected by holding its action at the press. A command counts as targeting its own door when
/// no other door's applied count changed.
bool InteractGameReplay(void* user,
                        usize instance,
                        door::InstanceObservations& outObservations,
                        bool& outIsTargetOwn) noexcept
{
    GameReplay& replay = *static_cast<GameReplay*>(user);
    if (instance >= project::DOOR_COUNT)
    {
        return false;
    }
    const uint32 selection = instance == 1 ? project::SECOND_DOOR_ACTION : 0;
    Published before;
    Published after;
    game::RenderParams output;
    if (ReadPublished(replay, before) == false ||
        UpdateGame(replay, project::INTERACT_ACTION | selection, output) == false ||
        UpdateGame(replay, 0, output) == false || ReadPublished(replay, after) == false ||
        after.Tick != before.Tick + 1)
    {
        return false;
    }
    outIsTargetOwn = true;
    for (usize index = 0; index < project::DOOR_COUNT; ++index)
    {
        outIsTargetOwn = outIsTargetOwn == true && (index == instance || after.Applied[index] == before.Applied[index]);
        outObservations[index] =
        {
            .Interactions = after.States[index].Interactions,
            .Commands = static_cast<uint32>(after.Applied[index]),
            .IsDoorOpen = after.Applied[index] != 0,
        };
    }
    return true;
}

// Thanks to Glenn Fowler, Landon Curt Noll and Phong Vo, "FNV Hash", "FNV-1a alternate algorithm":
// https://www.isthe.com/chongo/tech/comp/fnv/ . The same 64-bit FNV-1a digest the game writes into checkpoint
// headers, so the verifier can build a schema 1 body.
constexpr uint64 FNV_OFFSET_BASIS = 14695981039346656037ULL;
constexpr uint64 FNV_PRIME = 1099511628211ULL;
uint64 ComputeDigest(std::span<const uint8> bytes) noexcept
{
    uint64 value = FNV_OFFSET_BASIS;
    for (const uint8 byte : bytes)
    {
        value = (value ^ byte) * FNV_PRIME;
    }
    return value;
}

/// @brief Restores a checkpoint written by the single-door game (schema 1) into the current game.
///
/// The schema 1 body is the schema 2 body's shared fields followed by the first door's state. The restored game
/// must keep the first door's interactions and opening and start the second door closed.
bool IsSingleDoorCheckpointRestored(const game::GameApiTable& table, const game::CreateInfo& info) noexcept
{
    GameReplay replay(table, info);
    game::RenderParams output;
    if (BeginGameReplay(&replay) == false)
    {
        return false;
    }
    for (uint32 press = 0; press < door::REQUESTED_THRESHOLD; ++press)
    {
        if (UpdateGame(replay, project::INTERACT_ACTION, output) == false || UpdateGame(replay, 0, output) == false)
        {
            return false;
        }
    }
    StaticArray<uint8, project::MAX_CHECKPOINT_BYTES> current = {};
    game::CheckpointHeader header;
    usize written = 0;
    uint64 firstBytes = 0;
    Published expected;
    if (WriteCheckpoint(table, replay.InstanceOrNull, {current.GetData(), current.GetSize()}, header, written) ==
            false ||
        ReadField({current.GetData(), written}, project::CHECKPOINT_FIRST_STATE_BYTES_OFFSET, firstBytes) == false ||
        ReadPublished(replay, expected) == false)
    {
        return false;
    }
    const usize singleBytes = project::SINGLE_DOOR_CHECKPOINT_STATE_OFFSET + static_cast<usize>(firstBytes);
    replay.SavedBytes = singleBytes;
    std::memcpy(replay.Saved.GetData(), current.GetData(), project::SINGLE_DOOR_CHECKPOINT_STATE_OFFSET);
    std::memcpy(replay.Saved.GetData() + project::SINGLE_DOOR_CHECKPOINT_STATE_OFFSET,
                current.GetData() + project::CHECKPOINT_STATE_OFFSET,
                static_cast<usize>(firstBytes));
    replay.SavedHeader = header;
    replay.SavedHeader.SchemaVersion = project::SINGLE_DOOR_CHECKPOINT_SCHEMA_VERSION;
    replay.SavedHeader.BodyLength = singleBytes;
    replay.SavedHeader.BodyDigest = ComputeDigest({replay.Saved.GetData(), singleBytes});
    Published restored;
    return RestoreGameReplay(&replay) == true && ReadPublished(replay, restored) == true &&
           restored.Tick == expected.Tick && restored.Applied[0] == expected.Applied[0] &&
           restored.States[0].Interactions == expected.States[0].Interactions &&
           expected.States[0].Interactions == door::REQUESTED_THRESHOLD && restored.Applied[1] == 0 &&
           restored.States[1].Interactions == 0;
}

/// @brief Delivers a captured trace's frames to a fresh game and records every completed door invocation.
///
/// The decided door is the one the frame's HeldActions select; its counts and the request come from the checkpoint.
bool ReplayCapturedTrace(const game::GameApiTable& table,
                         const game::CreateInfo& info,
                         const door::TraceFrames& frames,
                         door::TraceReplay& outReplay) noexcept
{
    GameReplay replay(table, info);
    Published before;
    if (BeginGameReplay(&replay) == false || ReadPublished(replay, before) == false)
    {
        return false;
    }
    for (usize frame = 0; frame < frames.Count; ++frame)
    {
        game::RenderParams output;
        Published after;
        if (UpdateGame(replay, frames.HeldActions[frame], output) == false || ReadPublished(replay, after) == false)
        {
            return false;
        }
        if (after.Tick != before.Tick)
        {
            const usize door = project::GetInteractionDoor(frames.HeldActions[frame]);
            const door::TraceDecision decision
            {
                .Tick = after.Tick,
                .Door = door,
                .Interactions = after.States[door].Interactions,
                .Applied = after.Applied[door],
                .RequestOperation = after.RequestOperation,
                .RequestStatus = after.RequestStatus,
            };
            if (outReplay.Append(decision) == false)
            {
                return false;
            }
        }
        before = after;
    }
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
    // `--trace <frames>` replays a captured Play trace instead of the fixture; qualify.py compares its decisions.
    door::TraceFrames frames;
    const bool isTrace = argc == 3 && std::strcmp(argv[1], "--trace") == 0;
    if ((isTrace == true && door::TryParseTraceFrames(argv[2], frames) == false) ||
        (isTrace == false && TryParseArguments(argc, argv, threshold) == false))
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
        metadata.CheckpointSchemaVersion != project::CHECKPOINT_SCHEMA_VERSION ||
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
    if (isTrace == true)
    {
        door::TraceReplay traceReplay;
        if (ReplayCapturedTrace(table, info, frames, traceReplay) == false)
        {
            return 3;
        }
        door::WriteText("{\"version\":1,\"identity\":\"");
        door::WriteText(LUDUS_EXAMPLE_IDENTITY);
        door::WriteText("\",\"package\":\"");
        door::WriteText(project::PACKAGE_KEY);
        door::WriteText("\",\"trace\":");
        door::WriteTraceReplay(frames, traceReplay);
        door::WriteText("}\n");
        return std::ferror(stdout) == 0 ? 0 : 4;
    }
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
            .HasRequestEvidence = true,
            .CanLockDoor = true,
        };
        if (door::RunReplays(driver, threshold, report) == false)
        {
            return 3;
        }
        generations = replay.Generations;
    }
    door::InstanceReport instanceReport;
    {
        GameReplay replay(table, info);
        const door::InstanceDriver instanceDriver
        {
            .User = &replay,
            .Begin = BeginGameReplay,
            .Save = SaveGameReplay,
            .Restore = RestoreGameReplay,
            .Interact = InteractGameReplay,
        };
        if (door::RunInstanceReplays(instanceDriver, threshold, instanceReport) == false)
        {
            return 3;
        }
        generations += replay.Generations;
    }
    const bool isSingleDoorRestored = IsSingleDoorCheckpointRestored(table, info);
    // Build and package identities for the evidence report.
    door::WriteText("{\"version\":1,\"identity\":\"");
    door::WriteText(LUDUS_EXAMPLE_IDENTITY);
    door::WriteText("\",\"package\":\"");
    door::WriteText(project::PACKAGE_KEY);
    door::WriteText("\",\"generations\":");
    door::WriteNumber(generations);
    door::WriteText(",\"report\":");
    door::WriteReport(report);
    door::WriteText(",\"instances\":");
    door::WriteInstanceReport(instanceReport);
    door::WriteText(",\"single_door_checkpoint_restored\":");
    door::WriteText(isSingleDoorRestored == true ? "true" : "false");
    door::WriteText("}\n");
    if (std::ferror(stdout) != 0)
    {
        return 4;
    }
    return report.HasPassed() == true && instanceReport.HasPassed() == true && isSingleDoorRestored == true
               ? 0
               : REPLAY_DIVERGED;
}
