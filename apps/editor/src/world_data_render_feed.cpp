#include "internal/world_data_render_feed.h"

#include "internal/render_graph_preview.h"

#include <ludus/foundation/base/core.h>

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::editor
{
using namespace foundation;
namespace format = content::render_graph_format;
namespace renderer = graphics::renderer;
namespace rhi = graphics::rhi;
namespace
{
/// Target names of the graph compiler's layout keys.
[[nodiscard]] bool TryGetTarget(const QString& name, format::ShaderTarget& outTarget)
{
    struct Target final
    {
        QLatin1StringView Name;
        format::ShaderTarget Value;
    };
    constexpr usize TARGET_COUNT = 4;
    const StaticArray<Target, TARGET_COUNT> targets{{
        {QLatin1StringView("metal"), format::ShaderTarget::Metal},
        {QLatin1StringView("spirv"), format::ShaderTarget::Spirv},
        {QLatin1StringView("wgsl"), format::ShaderTarget::Wgsl},
        {QLatin1StringView("dxil"), format::ShaderTarget::Dxil},
    }};
    for (const Target& target : targets)
    {
        if (target.Name == name)
        {
            outTarget = target.Value;
            return true;
        }
    }
    return false;
}

[[nodiscard]] BorrowedView<const uint8> GetBytes(const QByteArray& bytes)
{
    return {reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())};
}

[[nodiscard]] QString DescribePublishFailure(rhi::RasterStatus status, const WorldDataRecordSet& records)
{
    if (status == rhi::RasterStatus::CapacityExceeded)
    {
        return QStringLiteral("%L1 bytes for %2 exceed this device's buffer limit. Lower the capacity in Output "
                              "Layout, or narrow the selection.")
            .arg(records.Stride * records.Capacity)
            .arg(records.Input);
    }
    return QStringLiteral("The records of %1 could not be uploaded (%2). Close other GPU work, then edit the World or "
                          "the mapping to try again.")
        .arg(records.Input, DescribeRasterStatus(status));
}
} // namespace

void WorldDataRenderFeed::SetRecords(const QVector<WorldDataRecordSet>& records)
{
    QVector<Input> next;
    for (const WorldDataRecordSet& set : records)
    {
        Input input{ .Records = set, .Publication = {}, .Problem = {} };
        for (const Input& previous : mInputs)
        {
            if (previous.Records == set)
            {
                input = previous;
            }
        }
        next.append(input);
    }
    for (const Input& previous : mInputs)
    {
        bool isKept = false;
        for (const Input& input : next)
        {
            isKept = isKept == true || input.Records.Input == previous.Records.Input;
        }
        mHasRemovedInput = mHasRemovedInput == true || isKept == false;
    }
    mInputs = foundation::Move(next);
}

void WorldDataRenderFeed::Release()
{
    for (Input& input : mInputs)
    {
        input.Publication.Reset();
        input.IsPublished = false;
        input.IsOffered = false;
        input.Problem.clear();
        input.ShouldBuild = false;
    }
    mUploads.clear();
    mAccepted.clear();
    mPresented.clear();
    mAcceptedRevision = 0;
    mGeneration = 0;
    mHasRemovedInput = false;
}

void WorldDataRenderFeed::publish(Input& inoutInput, rhi::DeviceHandle device)
{
    const WorldDataRecordSet& records = inoutInput.Records;
    inoutInput.IsPublished = true;
    format::ShaderTarget target = format::ShaderTarget::Spirv;
    if (TryGetTarget(records.Target, target) == false)
    {
        inoutInput.Problem = QStringLiteral("The preview does not support shader target %1.").arg(records.Target);
        return;
    }
    inoutInput.Revision = mNextRevision;
    const rhi::RasterStatus status =
        inoutInput.Publication.Publish(device,
                                       {
                                           .Target = target,
                                           .LayoutDigest = GetBytes(records.Key),
                                           .Stride = static_cast<usize>(records.Stride),
                                           .Capacity = static_cast<usize>(records.Capacity),
                                           .Revision = inoutInput.Revision,
                                           .ActiveCount = static_cast<usize>(records.ActiveCount),
                                           .Records = GetBytes(records.Records),
                                       });
    if (status != rhi::RasterStatus::Ready && status != rhi::RasterStatus::Pending)
    {
        inoutInput.Problem = DescribePublishFailure(status, records);
        return;
    }
    ++mNextRevision;
    mUploads.insert(inoutInput.Revision,
                    {
                        .Version = records.Version,
                        .ActiveCount = records.ActiveCount,
                        .Bytes = records.Records.size(),
                    });
}

bool WorldDataRenderFeed::offer(Input& inoutInput, renderer::RenderGraphActivation& inoutActivation)
{
    const QByteArray name = inoutInput.Records.Input.toUtf8();
    const BorrowedView<const char> view{name.constData(), static_cast<usize>(name.size())};
    renderer::RenderGraph* activeOrNull = inoutActivation.GetActiveOrNull();
    const renderer::RenderGraphCandidateState candidate = inoutActivation.GetReport().Candidate;
    const bool hasCandidate = candidate == renderer::RenderGraphCandidateState::Preparing ||
                              candidate == renderer::RenderGraphCandidateState::NeedsUpdate;
    inoutInput.Problem.clear();
    inoutInput.ShouldBuild = false;
    inoutInput.IsRefused = false;
    if (activeOrNull != nullptr)
    {
        uint32 index = 0;
        if (activeOrNull->FindExternalInput(view, index) == false)
        {
            inoutInput.ShouldBuild = true;
            inoutInput.Problem =
                QStringLiteral("The drawn graph was built before it had %1. Build & Preview to read these records.")
                    .arg(inoutInput.Records.Input);
        }
        else
        {
            const rhi::RasterStatus bound =
                activeOrNull->SetExternalInput(index, inoutInput.Publication, inoutInput.Revision);
            if (bound == rhi::RasterStatus::InvalidState)
            {
                // Its scene is still being prepared. Ask again.
                return false;
            }
            if (bound != rhi::RasterStatus::Ready)
            {
                // Offering it to the activation would refuse every later scene of the drawn graph.
                inoutInput.IsRefused = true;
                const renderer::RenderGraphExternalInputError error =
                    activeOrNull->GetLastExternalInputRejection().Error;
                inoutInput.ShouldBuild = true;
                inoutInput.Problem =
                    error == renderer::RenderGraphExternalInputError::CapacityMismatch
                        ? QStringLiteral("The drawn graph was built with another capacity for %1. Build & Preview to "
                                         "read these records.")
                              .arg(inoutInput.Records.Input)
                        : QStringLiteral("The drawn graph was built with another record layout for %1. Build & Preview "
                                         "to read these records.")
                              .arg(inoutInput.Records.Input);
                if (hasCandidate == false)
                {
                    return false;
                }
            }
        }
    }
    const rhi::RasterStatus offered =
        inoutActivation.SetExternalInput(view, inoutInput.Publication, inoutInput.Revision);
    if (offered != rhi::RasterStatus::Ready)
    {
        inoutInput.Problem = QStringLiteral("The preview could not keep the records of %1 (%2). Remove a World Data "
                                            "input that the graph no longer reads.")
                                 .arg(inoutInput.Records.Input, DescribeRasterStatus(offered));
        return false;
    }
    inoutInput.IsOffered = true;
    return true;
}

bool WorldDataRenderFeed::Advance(rhi::DeviceHandle device, renderer::RenderGraphActivation& inoutActivation)
{
    // Stage all inputs before changing any bindings. A slow upload holds the whole extraction.
    bool isPending = false;
    for (Input& input : mInputs)
    {
        if (input.IsPublished == false)
        {
            publish(input, device);
        }
        const rhi::RasterStatus status = input.Publication.GetStatus();
        isPending = isPending == true || status == rhi::RasterStatus::Pending;
        if (status != rhi::RasterStatus::Ready && status != rhi::RasterStatus::Pending &&
            input.Problem.isEmpty() == true)
        {
            input.Problem = DescribePublishFailure(status, input.Records);
        }
    }
    if (isPending == true)
    {
        return false;
    }
    bool hasOffered = false;
    if (mHasRemovedInput == true)
    {
        mHasRemovedInput = false;
        hasOffered = true;
        inoutActivation.ClearExternalInputs();
        for (Input& input : mInputs)
        {
            input.IsOffered = false;
        }
    }
    const uint64 generation = inoutActivation.GetReport().ActiveGeneration;
    const bool hasNewGeneration = generation != mGeneration;
    mGeneration = generation;
    for (Input& input : mInputs)
    {
        if (input.Publication.GetStatus() != rhi::RasterStatus::Ready)
        {
            continue;
        }
        // A new drawing generation can read, or refuse, what the previous one did not.
        if (input.IsOffered == false || hasNewGeneration == true)
        {
            input.IsOffered = false;
            hasOffered = offer(input, inoutActivation) == true || hasOffered == true;
        }
    }
    return hasOffered;
}

bool WorldDataRenderFeed::HasPendingWork() const noexcept
{
    for (const Input& input : mInputs)
    {
        if (input.IsPublished == false || input.Publication.GetStatus() == rhi::RasterStatus::Pending)
        {
            return true;
        }
    }
    return false;
}

bool WorldDataRenderFeed::IsAwaitingOffer() const noexcept
{
    for (const Input& input : mInputs)
    {
        const bool isReady = input.Publication.GetStatus() == rhi::RasterStatus::Ready;
        if (input.IsPublished == false || input.Publication.GetStatus() == rhi::RasterStatus::Pending ||
            (isReady == true && input.IsOffered == false && input.Problem.isEmpty() == true))
        {
            return true;
        }
    }
    return false;
}

bool WorldDataRenderFeed::CanUpdate() const noexcept
{
    for (const Input& input : mInputs)
    {
        if (input.IsOffered == false)
        {
            return false;
        }
    }
    return mHasRemovedInput == false;
}

bool WorldDataRenderFeed::IsRefusedByDrawnGraph() const noexcept
{
    for (const Input& input : mInputs)
    {
        if (input.IsRefused == true)
        {
            return true;
        }
    }
    return false;
}

void WorldDataRenderFeed::AcceptUpdate(const renderer::RenderGraph& graph, uint64 sceneRevision)
{
    mAccepted.clear();
    mAcceptedRevision = sceneRevision;
    for (uint32 index = 0; index < graph.GetExternalInputCount(); ++index)
    {
        renderer::RenderGraphExternalInputState bound;
        if (graph.GetExternalInputState(index, bound) == true && bound.IsBound == true &&
            bound.IsPlaceholder == false && mUploads.contains(bound.Revision) == true)
        {
            mAccepted.insert(
                QString::fromUtf8(bound.Name.GetDataOrNull(), static_cast<qsizetype>(bound.Name.GetSize())),
                mUploads.value(bound.Revision));
        }
    }
}

void WorldDataRenderFeed::Present(uint64 sceneRevision)
{
    if (mAcceptedRevision == 0 || sceneRevision != mAcceptedRevision)
    {
        // An older frame still shows the records it was prepared with.
        return;
    }
    mPresented = mAccepted;
    // Every live generation binds one of the current uploads or the ones on screen.
    mUploads.removeIf([this](const QHash<uint64, Upload>::iterator& upload) {
        for (const Input& input : mInputs)
        {
            if (input.Revision == upload.key())
            {
                return false;
            }
        }
        for (const Upload& shown : mPresented)
        {
            if (shown.Version == upload.value().Version)
            {
                return false;
            }
        }
        return true;
    });
}

WorldDataRenderState WorldDataRenderFeed::GetState(const QString& input) const
{
    WorldDataRenderState state;
    const Uploads::const_iterator shown = mPresented.constFind(input);
    if (shown != mPresented.cend())
    {
        state.IsAdmitted = true;
        state.Version = shown->Version;
        state.ActiveCount = shown->ActiveCount;
        state.UploadBytes = shown->Bytes;
    }
    for (const Input& published : mInputs)
    {
        if (published.Records.Input == input)
        {
            state.Problem = published.Problem;
            state.ShouldBuild = published.ShouldBuild;
        }
    }
    return state;
}
} // namespace ludus::editor
