#include "player_render_logic.h"

#include <ludus/foundation/hash/sha256.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>

#include <new>

namespace ludus::first_person
{
using namespace foundation;
namespace callbacks = runtime::render_callbacks;
namespace variables = runtime::variables;
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_RENDER_LOGIC, "FirstPersonRenderLogic");
constexpr usize HEX_DIGITS_PER_BYTE = 2;
constexpr uint8 NIBBLE_BITS = 4;
constexpr uint8 NIBBLE_MASK = 0xf;
constexpr std::string_view HEX_DIGITS = "0123456789abcdef";
/// Values up to this size are traced as bytes, larger ones as their digest.
constexpr usize MAX_TRACED_BYTES = RENDER_LOGIC_DIGEST_BYTES;
using HexText = StaticArray<char, HEX_DIGITS_PER_BYTE * MAX_TRACED_BYTES>;

[[nodiscard]] std::string_view WriteHex(BorrowedView<const uint8> bytes, HexText& outText) noexcept
{
    for (usize i = 0; i < bytes.GetSize(); ++i)
    {
        outText[HEX_DIGITS_PER_BYTE * i] = HEX_DIGITS[bytes[i] >> NIBBLE_BITS];
        outText[HEX_DIGITS_PER_BYTE * i + 1] = HEX_DIGITS[bytes[i] & NIBBLE_MASK];
    }
    return {outText.GetData(), HEX_DIGITS_PER_BYTE * bytes.GetSize()};
}

[[nodiscard]] bool IsDigestEqual(const RenderLogicDigest& digest, std::string_view hex) noexcept
{
    HexText text;
    return WriteHex({digest.GetData(), digest.GetSize()}, text) == hex;
}
} // namespace

PlayerRenderLogic::~PlayerRenderLogic() noexcept
{
    if (mUnits.IsEmpty() == false && mRenders != 0)
    {
        writeTrace("retire");
    }
}

RenderLogicStatus PlayerRenderLogic::Prepare(Array<uint8>&& bytes, const RenderLogicProviders& providers) noexcept
{
    const RenderLogicStatus decoded = mPayload.Decode(Move(bytes));
    if (decoded != RenderLogicStatus::Ready)
    {
        LUDUS_LOG_ERROR(LOG_RENDER_LOGIC,
                        "[render-logic:{}] The cooked render scripts cannot be read. Cook the bound graphs again with "
                        "the SDK that built this player.",
                        DescribeRenderLogicStatus(decoded));
        return decoded;
    }
    mProviders = providers;
    const BorrowedView<const RenderLogicOperation> operations = mPayload.GetOperations();
    if (mUnits.TryResize(operations.GetSize()) == false)
    {
        return RenderLogicStatus::Capacity;
    }
    for (uint32 position = 0; position < operations.GetSize(); ++position)
    {
        const RenderLogicOperation& operation = operations[position];
        mUnits[position].Reset(new (std::nothrow) Unit);
        if (mUnits[position].Get() == nullptr)
        {
            return RenderLogicStatus::Capacity;
        }
        const bool isNative = operation.Provider == RenderLogicProvider::Native;
        const bool hasProvider =
            isNative == true ? providers.RegistryOrNull != nullptr : providers.ScriptProfile.empty() == false;
        const bool isMatching =
            hasProvider == true &&
            (isNative == true ? IsDigestEqual(mPayload.GetRegistry(),
                                              {providers.RegistryOrNull->Digest, callbacks::DIGEST_BYTES}) == true &&
                                    position < providers.RegistryOrNull->Entries.GetSize() &&
                                    providers.RegistryOrNull->Entries[position].FunctionOrNull != nullptr
                              : IsDigestEqual(mPayload.GetScriptProfile(), providers.ScriptProfile) == true);
        if (isMatching == true)
        {
            continue;
        }
        const std::string_view kind = isNative == true ? "C++ callback" : "Luau script";
        const std::string_view repair =
            isNative == true ? "Rebuild the player with this project's callbacks (LUDUS_PLAYER_CALLBACKS_PROJECT), or "
                               "write the operation in Luau."
            : hasProvider == true ? "Cook the bound graphs again with the SDK that built this player."
                                  : "Use a player built with the Behavior component, or write the operation in C++.";
        if (operation.IsDevelopment == true)
        {
            LUDUS_LOG_WARN(LOG_RENDER_LOGIC,
                           "Development {} {} is skipped: this player cannot run it. {}",
                           kind,
                           operation.Id,
                           repair);
            mUnits[position]->IsSkipped = true;
            continue;
        }
        const RenderLogicStatus status =
            hasProvider == true ? RenderLogicStatus::StaleProvider : RenderLogicStatus::MissingProvider;
        LUDUS_LOG_ERROR(LOG_RENDER_LOGIC,
                        "[render-logic:{}] This player cannot run the required {} {}. {}",
                        DescribeRenderLogicStatus(status),
                        kind,
                        operation.Id,
                        repair);
        return status;
    }
    return RenderLogicStatus::Ready;
}

RenderLogicStatus PlayerRenderLogic::Activate(const RenderLogicIdentity& identity,
                                              const PlayerRenderLogic* previousOrNull,
                                              RenderLogicTrace trace) noexcept
{
    mIdentity = identity;
    mTrace = trace;
    const BorrowedView<const RenderLogicOperation> operations = mPayload.GetOperations();
    if (mSession.Activate(mPayload.GetPlan(), *this) == callbacks::SessionStatus::InvalidPlan)
    {
        LUDUS_LOG_ERROR(LOG_RENDER_LOGIC,
                        "[render-logic:Damaged] The cooked render schedule is inconsistent. Cook the bound graphs "
                        "again.");
        return RenderLogicStatus::Damaged;
    }
    for (uint32 position = 0; position < operations.GetSize(); ++position)
    {
        Unit& unit = *mUnits[position];
        if (operations[position].Provider == RenderLogicProvider::Native || unit.IsSkipped == true)
        {
            continue;
        }
        const RenderLogicStatus loaded = unit.Script.Load(mPayload, position, identity);
        if (loaded != RenderLogicStatus::Ready)
        {
            LUDUS_LOG_ERROR(LOG_RENDER_LOGIC,
                            "[render-logic:{}] {} cannot be loaded. Cook the bound graphs again with the SDK that "
                            "built this player.",
                            DescribeRenderLogicStatus(loaded),
                            operations[position].Id);
            return loaded;
        }
    }
    if (previousOrNull != nullptr)
    {
        static_cast<void>(mSession.Retain(previousOrNull->mSession, mPayload.GetProjectSlots()));
    }
    advance();
    for (uint32 position = 0; position < operations.GetSize(); ++position)
    {
        if (operations[position].IsDevelopment == false &&
            mSession.GetOperationState(position) == callbacks::OperationState::Failed)
        {
            LUDUS_LOG_ERROR(LOG_RENDER_LOGIC,
                            "[render-logic:Failed] {} failed while the World was prepared, so the World was not "
                            "entered. Correct the script and cook again.",
                            operations[position].Id);
            return RenderLogicStatus::Failed;
        }
    }
    writeTrace("activate");
    return RenderLogicStatus::Ready;
}

const RenderLogicPayload& PlayerRenderLogic::GetPayload() const noexcept
{
    return mPayload;
}

bool PlayerRenderLogic::IsSkipped(uint32 operation) const noexcept
{
    return operation < mUnits.GetSize() && mUnits[operation]->IsSkipped == true;
}

void PlayerRenderLogic::SetText(RenderLogicText* textOrNull) noexcept
{
    mTextOrNull = mPayload.IsShipping() == true ? nullptr : textOrNull;
}

void PlayerRenderLogic::BeginRender(uint32 changes, const RenderLogicTiming& timing) noexcept
{
    mChanges |= changes;
    if (mIsPrepared == true)
    {
        mSkippedTiming.PresentationSeconds += timing.PresentationSeconds;
        mSkippedTiming.SimulationSeconds += timing.SimulationSeconds;
        return;
    }
    mTiming = timing;
    mTiming.PresentationSeconds += mSkippedTiming.PresentationSeconds;
    mTiming.SimulationSeconds += mSkippedTiming.SimulationSeconds;
    mSkippedTiming = {};
    FixedArray<uint32, variables::MAX_CHANNELS> channels;
    const BorrowedView<const uint32> masks = mPayload.GetChangeMasks();
    for (uint32 channel = 0; channel < masks.GetSize(); ++channel)
    {
        if ((masks[channel] & mChanges) != 0)
        {
            static_cast<void>(channels.TryAdd(channel));
        }
    }
    mChanges = 0;
    if (channels.IsEmpty() == false)
    {
        static_cast<void>(mSession.Change({channels.GetData(), channels.GetSize()}));
    }
    static_cast<void>(mSession.RequestFrame());
    advance();
    static_cast<void>(mSession.RequestRender());
    advance();
    ++mRenders;
    mIsPrepared = true;
    writeTrace("render");
}

void PlayerRenderLogic::OnPresented() noexcept
{
    if (mIsPrepared == true)
    {
        mIsPrepared = false;
        mHasPresented = true;
    }
}

bool PlayerRenderLogic::HasPresentedRender() const noexcept
{
    return mHasPresented;
}

void PlayerRenderLogic::SetResult(uint32 operation, const RenderLogicResult& result) noexcept
{
    if (operation < mUnits.GetSize())
    {
        mUnits[operation]->Result = result;
        mUnits[operation]->HasResult = true;
    }
}

void PlayerRenderLogic::FinishRender(uint64 operations) noexcept
{
    if (mHasPresented == false)
    {
        return;
    }
    mHasPresented = false;
    static_cast<void>(mSession.RequestFinish(operations));
    advance();
    for (UniquePtr<Unit>& unit : mUnits)
    {
        unit->HasResult = false;
    }
    writeTrace("finish");
}

float64 PlayerRenderLogic::GetInput(const RenderLogicWrite& write) const noexcept
{
    callbacks::ValueReader reader(mSession.GetValue(write.Slot));
    if (write.Input == RenderLogicInput::Exposure)
    {
        float32 exposure = 0;
        return reader.Transfer(exposure) == true ? static_cast<float64>(exposure) : 0;
    }
    uint32 samples = 0;
    return reader.Transfer(samples) == true ? samples : 0;
}

const callbacks::Session& PlayerRenderLogic::GetSession() const noexcept
{
    return mSession;
}

void PlayerRenderLogic::advance() noexcept
{
    // Every provider answers during the call, so the session never waits.
    static_cast<void>(mSession.Advance());
    reportFailures();
}

/// Name each failing operation once until it succeeds again. Its last accepted values stay in use.
void PlayerRenderLogic::reportFailures() noexcept
{
    const BorrowedView<const RenderLogicOperation> operations = mPayload.GetOperations();
    for (uint32 position = 0; position < operations.GetSize(); ++position)
    {
        Unit& unit = *mUnits[position];
        const callbacks::OperationState state = mSession.GetOperationState(position);
        if (state == callbacks::OperationState::Ready)
        {
            unit.HasReportedFailure = false;
        }
        if (state != callbacks::OperationState::Failed || unit.IsSkipped == true || unit.HasReportedFailure == true)
        {
            continue;
        }
        unit.HasReportedFailure = true;
        const callbacks::Status& status = mSession.GetOperationStatus(position);
        LUDUS_LOG_ERROR(LOG_RENDER_LOGIC,
                        "Render operation {} keeps its last accepted values. It failed: {}",
                        operations[position].Id,
                        status.Message.GetView());
    }
}

bool PlayerRenderLogic::Start(const callbacks::Request& request,
                              BorrowedView<uint8> outOutputs,
                              callbacks::Status& outStatus) noexcept
{
    mActiveOperation = request.Operation;
    mActiveReports = 0;
    outStatus = evaluate(request, outOutputs);
    return true;
}

void PlayerRenderLogic::Stop(uint64) noexcept {}

callbacks::Status PlayerRenderLogic::evaluate(const callbacks::Request& request,
                                              BorrowedView<uint8> outOutputs) noexcept
{
    Unit& unit = *mUnits[request.Operation];
    const RenderLogicOperation& operation = mPayload.GetOperations()[request.Operation];
    if (unit.IsSkipped == true)
    {
        return callbacks::Fail(callbacks::Outcome::Failed, "This player cannot run the operation.");
    }
    if (operation.Reads.GetSize() != 0 && (unit.HasResult == false || unit.Result.IsReady == false))
    {
        return callbacks::Fail(callbacks::Outcome::Failed, "The rendered values were not ready in time.");
    }
    if (operation.Provider == RenderLogicProvider::Native)
    {
        callbacks::Status status;
        const bool isTextWanted = mTextOrNull != nullptr;
        callbacks::StaticExecutor reporting(*mProviders.RegistryOrNull, *this);
        callbacks::StaticExecutor silent(*mProviders.RegistryOrNull);
        static_cast<void>((isTextWanted == true ? reporting : silent).Start(request, outOutputs, status));
        return status;
    }
    if (copyOutputs(request.Operation, outOutputs) == false)
    {
        return callbacks::Fail(callbacks::Outcome::Failed, "The operation outputs do not fit their layout.");
    }
    uint64 written = 0;
    const RenderLogicResult* const resultOrNull = operation.Reads.GetSize() != 0 ? &unit.Result : nullptr;
    const callbacks::Status status =
        unit.Script.Evaluate(request, mTiming, resultOrNull, outOutputs, written, mTextOrNull);
    if (status.Code != callbacks::Outcome::Ready)
    {
        return status;
    }
    // An output the script leaves out keeps its value, which needs one to keep.
    const callbacks::SessionPlan plan = mPayload.GetPlan();
    const callbacks::OperationPlan& row = plan.Operations[request.Operation];
    for (uint32 output = 0; output < row.OutputCount; ++output)
    {
        const uint32 slot = plan.SlotReferences[row.FirstSlot + row.InputCount + row.PreviousCount + output];
        if (((written >> output) & 1) == 0 && mSession.GetValue(slot).IsEmpty() == true)
        {
            return callbacks::Fail(callbacks::Outcome::Unresolved,
                                   "The script did not write an output that has no value yet. Write it or declare a "
                                   "default.");
        }
    }
    return status;
}

/// Fill the outputs with the published values, so a script that leaves one out keeps it.
bool PlayerRenderLogic::copyOutputs(uint32 operation, BorrowedView<uint8> outOutputs) const noexcept
{
    const callbacks::SessionPlan plan = mPayload.GetPlan();
    const callbacks::OperationPlan& row = plan.Operations[operation];
    usize offset = 0;
    for (uint32 output = 0; output < row.OutputCount; ++output)
    {
        const uint32 slot = plan.SlotReferences[row.FirstSlot + row.InputCount + row.PreviousCount + output];
        const usize bytes = plan.Slots[slot].Bytes;
        if (outOutputs.GetSize() - offset < bytes)
        {
            return false;
        }
        const BorrowedView<const uint8> value = mSession.GetValue(slot);
        for (usize i = 0; i < bytes; ++i)
        {
            outOutputs[offset + i] = value.IsEmpty() == true ? uint8{0} : value[i];
        }
        offset += bytes;
    }
    return offset == outOutputs.GetSize();
}

void PlayerRenderLogic::Write(const callbacks::TraceRecord& record) noexcept
{
    if (mTextOrNull != nullptr)
    {
        mTextOrNull->Write(mPayload.GetOperations()[mActiveOperation].Id,
                           record.Label.GetView(),
                           mActiveReports,
                           record.HasValue == true ? &record.Value : nullptr);
        ++mActiveReports;
    }
}

/// One line for each Required operation, equal in a development and a shipping player.
void PlayerRenderLogic::writeTrace([[maybe_unused]] std::string_view event) const noexcept
{
    if (mTrace == RenderLogicTrace::Off)
    {
        return;
    }
    const callbacks::SessionPlan plan = mPayload.GetPlan();
    const BorrowedView<const RenderLogicOperation> operations = mPayload.GetOperations();
    for (uint32 position = 0; position < operations.GetSize(); ++position)
    {
        if (operations[position].IsDevelopment == true)
        {
            continue;
        }
        const callbacks::OperationPlan& row = plan.Operations[position];
        Sha256Hasher hasher;
        StaticArray<uint8, MAX_TRACED_BYTES> bytes{};
        usize size = 0;
        for (uint32 output = 0; output < row.OutputCount; ++output)
        {
            const uint32 slot = plan.SlotReferences[row.FirstSlot + row.InputCount + row.PreviousCount + output];
            const BorrowedView<const uint8> value = mSession.GetValue(slot);
            static_cast<void>(hasher.Add({value.GetDataOrNull(), value.GetSize()}));
            for (usize i = 0; i < value.GetSize() && size + i < bytes.GetSize(); ++i)
            {
                bytes[size + i] = value[i];
            }
            size += value.GetSize();
        }
        HexText text;
        const Sha256Digest digest = hasher.Finish();
        [[maybe_unused]] const std::string_view values = size <= bytes.GetSize()
                                                             ? WriteHex({bytes.GetData(), size}, text)
                                                             : WriteHex(BorrowedView<const uint8>(digest.Bytes), text);
        LUDUS_LOG_INFO(LOG_RENDER_LOGIC,
                       "[render-trace] {} generation={} capture={} render={} operation={} state={} values={}",
                       event,
                       mIdentity.Generation,
                       mIdentity.Capture,
                       mRenders,
                       operations[position].Id,
                       static_cast<uint32>(mSession.GetOperationState(position)),
                       values);
    }
}
} // namespace ludus::first_person
