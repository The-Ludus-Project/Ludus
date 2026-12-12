// Thanks to Mark W. Bailey and Jack W. Davidson, "Target-Sensitive Construction
// of Diagnostic Programs for Procedure Calling Sequence Generators", PLDI '96,
// pp. 249–257 (https://www.cs.hamilton.edu/~mbailey/pubs/conferences/pldi96.pdf).
// Distinct named inputs and results detect callback marshalling mistakes while
// layout observations describe each target's ordinary ABI independently.

#include <ludus/foundation/base/types.h>
#include <ludus/runtime/game_api/api.h>

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace
{
using namespace ludus::foundation;
using namespace ludus::runtime::game_api;

constexpr uint64 INTERRUPTED_FRAME = 3;
constexpr float64 EXPECTED_DELTA = 0x1.1111111111111p-6;
constexpr float64 EXPECTED_ELAPSED[] = {0.0, EXPECTED_DELTA, 0x1.1111111111111p-5, 0x1.999999999999ap-5};
constexpr uint32 EXPECTED_WIDTH = 800;
constexpr uint32 EXPECTED_HEIGHT = 600;
constexpr uint32 FATAL_ACTION = 4;
constexpr RenderParams EXPECTED_RENDER
{
    .ClearRed = 0.125F,
    .ClearGreen = 0.5F,
    .ClearBlue = 0.75F,
    .Uniform0 = 2.0F,
    .Uniform1 = 4.0F,
    .Uniform2 = 8.0F,
    .Uniform3 = 16.0F,
};

struct FixtureState
{
    uint64 Calls = 0;
    bool IsFatal = false;
    bool IsDestroyed = false;
};
FixtureState gState;

void WriteTrace(const char* message) noexcept
{
    (void)std::puts(message);
    (void)std::fflush(stdout);
    const char* pathOrNull = std::getenv("LUDUS_GAME_FRAME_TRACE");
    if (pathOrNull != nullptr)
    {
        std::FILE* fileOrNull = std::fopen(pathOrNull, "a");
        if (fileOrNull != nullptr)
        {
            (void)std::fputs(message, fileOrNull);
            (void)std::fputc('\n', fileOrNull);
            (void)std::fclose(fileOrNull);
        }
    }
}

void WriteLayout(const char* name, usize value) noexcept
{
    constexpr usize CAPACITY = 96;
    char line[CAPACITY] = {};
    const usize length = std::strlen(name);
    if (length >= CAPACITY - 1)
    {
        return;
    }
    std::memcpy(line, name, length + 1);
    const std::to_chars_result result = std::to_chars(line + length, line + CAPACITY - 1, value);
    if (result.ec == std::errc{})
    {
        *result.ptr = '\0';
        WriteTrace(line);
    }
}

Status Query(GameMetadata* outMetadata) noexcept
{
    constexpr usize IDENTITY_LENGTH = sizeof(LUDUS_EXAMPLE_IDENTITY) - 1;
    static_assert(IDENTITY_LENGTH <= kIdentityMax);
    outMetadata->StructSize = sizeof(GameMetadata);
    outMetadata->AbiMajor = kAbiMajor;
    outMetadata->AbiMinor = kAbiMinor;
    outMetadata->Capabilities = static_cast<uint32>(Capability::ScriptDebug);
    outMetadata->IdentityLength = IDENTITY_LENGTH;
    std::memcpy(outMetadata->Identity, LUDUS_EXAMPLE_IDENTITY, IDENTITY_LENGTH);
    return Status::Ok;
}

Status Create(const CreateInfo*, GameInstance** outInstance) noexcept
{
    gState = {};
    gState.IsFatal = std::getenv("LUDUS_GAME_FRAME_FATAL") != nullptr;
    *outInstance = reinterpret_cast<GameInstance*>(&gState);
    WriteLayout("layout pointer=", sizeof(void*));
    WriteLayout("layout table=", sizeof(GameApiTable));
    WriteLayout("layout table.Update=", offsetof(GameApiTable, Update));
    WriteLayout("layout input=", sizeof(FrameInput));
    WriteLayout("layout input.ElapsedSeconds=", offsetof(FrameInput, ElapsedSeconds));
    WriteLayout("layout input.HeldActions=", offsetof(FrameInput, HeldActions));
    WriteLayout("layout render=", sizeof(RenderParams));
    return Status::Ok;
}

void Destroy(GameInstance* instance) noexcept
{
    FixtureState& state = *reinterpret_cast<FixtureState*>(instance);
    WriteTrace(state.IsDestroyed == true ? "frame-contract double destroy" : "frame-contract destroy");
    state.IsDestroyed = true;
}

Status Update(GameInstance* instance, const FrameInput* input, RenderParams* outRender) noexcept
{
    FixtureState& state = *reinterpret_cast<FixtureState*>(instance);
    const uint64 ordinal = state.Calls++;
    const bool hasFatalAction = ordinal == INTERRUPTED_FRAME && input->HeldActions == FATAL_ACTION;
    if (ordinal > INTERRUPTED_FRAME || input->FrameIndex != ordinal || input->DeltaSeconds != EXPECTED_DELTA ||
        input->ElapsedSeconds != EXPECTED_ELAPSED[ordinal] || input->Width != EXPECTED_WIDTH ||
        input->Height != EXPECTED_HEIGHT || (input->HeldActions != 0 && hasFatalAction == false) ||
        input->Paused != 0 || input->Reserved0 != 0 || input->Reserved1 != 0 || input->Reserved2 != 0)
    {
        WriteTrace("frame-contract unexpected input");
        return Status::InvalidArgument;
    }
    if (ordinal < INTERRUPTED_FRAME)
    {
        *outRender = EXPECTED_RENDER;
        WriteTrace("frame-contract ok");
        return Status::Ok;
    }

    // A partial frame must leave the distinctive completed frame visible.
    outRender->ClearRed = std::numeric_limits<float32>::quiet_NaN();
    if (state.IsFatal == true || hasFatalAction == true)
    {
        WriteTrace("frame-contract fatal");
        return Status::Internal;
    }
    WriteTrace("frame-contract script paused");
    return Status::ScriptPaused;
}

Status ProcessScriptDebug(GameInstance*, ByteView, ByteSpan, usize*, uint32*) noexcept
{
    return Status::Unsupported;
}
} // namespace

// NOLINTBEGIN(bugprone-easily-swappable-parameters) — fixed ABI signature.
extern "C" LUDUS_GAME_API_EXPORT Status LudusGetGameApi(uint32 hostAbiMajor,
                                                        uint32 hostAbiMinor,
                                                        GameApiTable* outTable) noexcept
{
    if (hostAbiMajor != kAbiMajor || hostAbiMinor < kAbiMinor || outTable->StructSize < sizeof(GameApiTable))
    {
        return Status::IncompatibleAbi;
    }
    *outTable =
    {
        .StructSize = sizeof(GameApiTable),
        .AbiMajor = kAbiMajor,
        .AbiMinor = kAbiMinor,
        .Query = Query,
        .Create = Create,
        .Destroy = Destroy,
        .Update = Update,
        .ProcessScriptDebug = ProcessScriptDebug,
    };
    return Status::Ok;
}
// NOLINTEND(bugprone-easily-swappable-parameters)
