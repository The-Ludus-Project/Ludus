#include "player_render_results.h"

#include "player_renderer.h"

#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/lifetime.h>

namespace ludus::first_person
{
using namespace foundation;
namespace rr = graphics::renderer;
namespace rhi = graphics::rhi;
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_RENDER_RESULTS, "FirstPersonRenderResults");
/// The player's only view.
constexpr uint32 PLAYER_VIEW = 1;
/// Longest wait for one render's results. Present has already waited for the render itself, so only the copies
/// remain. A later result is dropped and its operation keeps its last values.
constexpr uint64 MAX_RESULT_WAIT = 50 * time::NANOSECONDS_PER_MILLISECOND;
/// A traced run waits long enough for every result, so two runs of one World log the same values.
constexpr uint64 MAX_TRACED_RESULT_WAIT = 10 * time::NANOSECONDS_PER_SECOND;
constexpr time::Duration POLL_INTERVAL = time::Microseconds(100);

[[nodiscard]] constexpr uint64 GetBit(uint32 position) noexcept
{
    return uint64{1} << position;
}

[[nodiscard]] rr::ReadbackElement GetElement(RenderLogicElement element) noexcept
{
    switch (element)
    {
        case RenderLogicElement::UInt32:
            return rr::ReadbackElement::UInt32;
        case RenderLogicElement::Int32:
            return rr::ReadbackElement::Int32;
        case RenderLogicElement::Unorm8:
            return rr::ReadbackElement::Unorm8;
        case RenderLogicElement::Float32:
            break;
    }
    return rr::ReadbackElement::Float32;
}

/// The cadence of a Completion operation; false for every other operation.
[[nodiscard]] bool ConfigureSchedule(const RenderLogicOperation& operation, rr::ReadbackSchedule& outSchedule) noexcept
{
    switch (operation.Cadence)
    {
        case RenderLogicCadence::EveryRender:
            return outSchedule.Configure(operation.Interval >= rr::MIN_READBACK_INTERVAL
                                             ? rr::ReadbackCadence::EveryNRenders
                                             : rr::ReadbackCadence::EveryRender,
                                         operation.Interval) == rr::ReadbackStatus::Ready;
        case RenderLogicCadence::AfterAccumulation:
            return outSchedule.Configure(rr::ReadbackCadence::AfterAccumulation) == rr::ReadbackStatus::Ready;
        case RenderLogicCadence::OnDemand:
            return outSchedule.Configure(rr::ReadbackCadence::OnDemand) == rr::ReadbackStatus::Ready;
        case RenderLogicCadence::Phase:
            break;
    }
    return false;
}
} // namespace

void PlayerRenderResults::Attach(UniquePtr<PlayerRenderLogic> logic) noexcept
{
    mLogicOrNull = Move(logic);
}

bool PlayerRenderResults::Activate(const RenderLogicIdentity& identity,
                                   const PlayerRenderResults* previousOrNull,
                                   RenderLogicTrace trace) noexcept
{
    if (mLogicOrNull.Get() == nullptr)
    {
        return true;
    }
    mGeneration = identity.Generation;
    mResultWait = trace == RenderLogicTrace::On ? MAX_TRACED_RESULT_WAIT : MAX_RESULT_WAIT;
    const BorrowedView<const RenderLogicOperation> operations = mLogicOrNull->GetPayload().GetOperations();
    if (mSchedules.TryResize(operations.GetSize()) == false)
    {
        LUDUS_LOG_ERROR(LOG_RENDER_RESULTS,
                        "[render-logic:Capacity] The render scripts need more memory. Close other apps and restart "
                        "Play.");
        return false;
    }
    for (usize i = 0; i < operations.GetSize(); ++i)
    {
        static_cast<void>(ConfigureSchedule(operations[i], mSchedules[i]));
    }
    const PlayerRenderLogic* const outgoingOrNull =
        previousOrNull != nullptr ? previousOrNull->mLogicOrNull.Get() : nullptr;
    return mLogicOrNull->Activate(identity, outgoingOrNull, trace) == RenderLogicStatus::Ready;
}

void PlayerRenderResults::SetText(RenderLogicText* textOrNull) noexcept
{
    if (mLogicOrNull.Get() != nullptr)
    {
        mLogicOrNull->SetText(textOrNull);
    }
}

bool PlayerRenderResults::BeginRender(PlayerRenderer& inoutRenderer,
                                      uint32 changes,
                                      const RenderLogicTiming& timing) noexcept
{
    if (mLogicOrNull.Get() == nullptr)
    {
        return false;
    }
    collect(inoutRenderer);
    RenderLogicTiming current = timing;
    current.Epoch = inoutRenderer.GetUpdateCount();
    mLogicOrNull->BeginRender(changes, current);
    return applyInputs(inoutRenderer);
}

void PlayerRenderResults::OnPresented(const PlayerRenderer& renderer) noexcept
{
    if (mLogicOrNull.Get() == nullptr)
    {
        return;
    }
    mLogicOrNull->OnPresented();
    const BorrowedView<const RenderLogicOperation> operations = mLogicOrNull->GetPayload().GetOperations();
    const rr::ReadbackOpportunity opportunity
    {
        .HasRendered = true,
        .Epoch = renderer.GetUpdateCount(),
        .IsEpochComplete = renderer.GetGraph().HasPendingSamples() == false,
    };
    for (uint32 position = 0; position < operations.GetSize(); ++position)
    {
        const RenderLogicOperation& operation = operations[position];
        if (operation.Cadence == RenderLogicCadence::Phase || mLogicOrNull->IsSkipped(position) == true ||
            mSchedules[position].ShouldRead(opportunity) == false)
        {
            continue;
        }
        mDue |= GetBit(position);
        mWaiting |= operation.Reads.GetSize() != 0 ? GetBit(position) : 0;
    }
    order(renderer);
}

/// Order copies until the transfer budget is used. Finished copies make room for the rest.
void PlayerRenderResults::order(const PlayerRenderer& renderer) noexcept
{
    if (mWaiting != 0 && mIsReadbackReady == false)
    {
        mIsReadbackReady = mReadback.Initialize(renderer.GetDevice()) == rr::ReadbackStatus::Ready;
    }
    for (uint32 position = 0; mWaiting >> position != 0; ++position)
    {
        if ((mWaiting & GetBit(position)) == 0)
        {
            continue;
        }
        const rr::ReadbackStatus status =
            mIsReadbackReady == true ? request(renderer, position) : rr::ReadbackStatus::DeviceLost;
        if (status == rr::ReadbackStatus::Capacity && mOrdered != 0)
        {
            return;
        }
        mWaiting &= ~GetBit(position);
        if (status == rr::ReadbackStatus::Pending)
        {
            mOrdered |= GetBit(position);
            continue;
        }
        reportReadFailure(position,
                          status == rr::ReadbackStatus::Capacity
                              ? "Read fewer records or export a smaller texture."
                              : "Export RGBA8Unorm or read a persistent Buffer, then cook again.");
    }
}

rr::ReadbackStatus PlayerRenderResults::request(const PlayerRenderer& renderer, uint32 position) noexcept
{
    const RenderLogicOperation& operation = mLogicOrNull->GetPayload().GetOperations()[position];
    FixedArray<rr::ReadbackSource, rr::MAX_READBACK_SOURCES> sources;
    for (const RenderLogicRead& read : operation.Reads)
    {
        rr::GraphReadbackSelection selection{ .Index = read.Resource };
        if (read.Source == RenderLogicSource::Export)
        {
            selection.Kind = rr::GraphReadbackKind::Export;
            selection.Region = { .Width = read.Width, .Height = read.Height };
        }
        else
        {
            selection.Kind = rr::GraphReadbackKind::PersistentBuffer;
            selection.Offset = read.Offset;
            selection.Size = read.Size;
        }
        rr::ReadbackSource source;
        const rr::ReadbackStatus resolved = rr::ResolveGraphReadback(renderer.GetGraph(), selection, source);
        if (resolved != rr::ReadbackStatus::Ready)
        {
            // Pending here means that no completed producer exists, which a later poll cannot change.
            return resolved == rr::ReadbackStatus::Pending ? rr::ReadbackStatus::Failed : resolved;
        }
        if (sources.TryAdd(source) == false)
        {
            return rr::ReadbackStatus::InvalidRequest;
        }
    }
    FixedArray<rr::ReadbackField, rr::MAX_READBACK_FIELDS> fields;
    for (const RenderLogicField& field : operation.Fields)
    {
        const rr::ReadbackField converted
        {
            .Source = field.Source,
            .Element = GetElement(field.Element),
            .Reduction = field.IsSum == true ? rr::ReadbackReduction::Sum : rr::ReadbackReduction::Value,
            .Offset = field.Offset,
            .Stride = field.Stride,
            .Count = field.Count,
        };
        if (fields.TryAdd(converted) == false)
        {
            return rr::ReadbackStatus::InvalidRequest;
        }
    }
    ++mRequestSerial;
    mRequestSerial += mRequestSerial == 0 ? 1U : 0U;
    return mReadback.Request(
    {
        .Identity =
        {
            .Owner = mGeneration,
            .Stream = position,
            .View = PLAYER_VIEW,
            .Epoch = renderer.GetUpdateCount(),
            .Request = mRequestSerial,
        },
        .Sources = {sources.GetData(), sources.GetSize()},
        .Fields = {fields.GetData(), fields.GetSize()},
    });
}

/// Deliver every ordered result, then run the completion operations of the presented render.
void PlayerRenderResults::collect(const PlayerRenderer& renderer) noexcept
{
    if (mLogicOrNull->HasPresentedRender() == false)
    {
        return;
    }
    const uint64 start = time::NowTicks();
    while (mOrdered != 0)
    {
        rr::ReadbackResult copied;
        const rr::ReadbackStatus status = mReadback.Poll(copied);
        if (status == rr::ReadbackStatus::Pending)
        {
            if (time::NowTicks() - start >= mResultWait)
            {
                break;
            }
            threading::SleepFor(POLL_INTERVAL);
            static_cast<void>(rhi::PollLifetime(renderer.GetDevice()));
            continue;
        }
        if (status == rr::ReadbackStatus::Idle)
        {
            break;
        }
        const uint32 position = copied.Identity.Stream;
        mOrdered &= ~GetBit(position);
        const BorrowedView<const RenderLogicField> fields = mLogicOrNull->GetPayload().GetOperations()[position].Fields;
        if (status != rr::ReadbackStatus::Ready || copied.Values.GetSize() != fields.GetSize())
        {
            reportReadFailure(position, "Restart Play. If it continues, read less in one render.");
        }
        else
        {
            RenderLogicResult result;
            for (const float64 value : copied.Values)
            {
                result.Values[result.Count] = value / static_cast<float64>(fields[result.Count].Divisor);
                ++result.Count;
            }
            result.IsReady = true;
            mLogicOrNull->SetResult(position, result);
            mReportedReads &= ~GetBit(position);
        }
        order(renderer);
    }
    if (mOrdered != 0)
    {
        static_cast<void>(mReadback.Cancel(mGeneration));
        for (uint32 position = 0; mOrdered >> position != 0; ++position)
        {
            if ((mOrdered & GetBit(position)) != 0)
            {
                reportReadFailure(position, "The copy took too long. Read less in one render.");
            }
        }
    }
    mLogicOrNull->FinishRender(mDue);
    mDue = 0;
    mWaiting = 0;
    mOrdered = 0;
}

/// Give changed exposures and sample limits to the graph. The next Update draws them.
bool PlayerRenderResults::applyInputs(PlayerRenderer& inoutRenderer) noexcept
{
    FixedArray<rr::RenderGraphPassInputs, content::render_graph_format::MAX_PASSES> inputs;
    for (const RenderLogicWrite& write : mLogicOrNull->GetPayload().GetWrites())
    {
        while (inputs.GetSize() <= write.Pass)
        {
            if (inputs.TryAdd({}) == false)
            {
                return false;
            }
        }
        const float64 value = mLogicOrNull->GetInput(write);
        if (write.Input == RenderLogicInput::Exposure)
        {
            inputs[write.Pass].ToneMappingExposure = static_cast<float32>(value);
        }
        else
        {
            inputs[write.Pass].AccumulationSamples = static_cast<uint32>(value);
        }
    }
    bool hasChanged = false;
    for (uint32 pass = 0; pass < inputs.GetSize(); ++pass)
    {
        const rr::RenderGraphPassInputs applied =
            pass < mInputs.GetSize() ? mInputs[pass] : rr::RenderGraphPassInputs{};
        if (inputs[pass] == applied)
        {
            continue;
        }
        if (inoutRenderer.SetPassInputs(pass, inputs[pass]) == rhi::RasterStatus::Ready)
        {
            hasChanged = true;
            continue;
        }
        inputs[pass] = applied;
        if (mHasReportedInputs == false)
        {
            mHasReportedInputs = true;
            LUDUS_LOG_ERROR(LOG_RENDER_RESULTS,
                            "The graph did not accept an exposure or sample count from its render scripts, so the "
                            "previous value draws. Connect the script to an enabled ToneMap or Accumulate node and "
                            "cook again.");
        }
    }
    mInputs = inputs;
    return hasChanged;
}

void PlayerRenderResults::reportReadFailure(uint32 position, std::string_view repair) noexcept
{
    if ((mReportedReads & GetBit(position)) != 0)
    {
        return;
    }
    mReportedReads |= GetBit(position);
    LUDUS_LOG_ERROR(LOG_RENDER_RESULTS,
                    "Render operation {} received no result. {}",
                    mLogicOrNull->GetPayload().GetOperations()[position].Id,
                    repair);
}
} // namespace ludus::first_person
