#include "internal/reconstruction_comparison_run.h"

#include "internal/rendering_experiment.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace renderer = graphics::renderer;
namespace rhi = graphics::rhi;

constexpr float64 NANOSECONDS_PER_MILLISECOND = 1'000'000.0;
constexpr char SCRATCH_ACCOUNTING_EXTERNAL[] = "external_target_not_in_rhi_usage";
constexpr char EVIDENCE_ROLE_FILTERED[] = "reconstruction_filtered_not_reference_transport";

[[nodiscard]] QString DescribeDenoiserFailure(rhi::RasterStatus status)
{
    switch (status)
    {
        case rhi::RasterStatus::Unsupported:
            return QStringLiteral("OIDN RT HDR is unsupported on this GPU device (requires an OIDN-supported Apple "
                                  "silicon Metal GPU).");
        case rhi::RasterStatus::OutOfMemory:
            return QStringLiteral("OIDN RT HDR ran out of device or host memory.");
        case rhi::RasterStatus::InvalidDescription:
            return QStringLiteral("OIDN RT HDR rejected the buffer extent or quality description.");
        case rhi::RasterStatus::DeviceLost:
            return QStringLiteral("The graphics device was lost during OIDN RT HDR reconstruction.");
        default:
            return QStringLiteral("OIDN RT HDR filter execution failed (RHI status %1).")
                .arg(static_cast<int32>(status));
    }
}
} // namespace

ReconstructionComparisonRun::~ReconstructionComparisonRun()
{
    Stop();
}

bool ReconstructionComparisonRun::Start(rhi::DeviceHandle device,
                                        rhi::SurfaceHandle surface,
                                        const FrozenRawBuffer& input,
                                        const ReconstructionRouteRequest& routeA,
                                        const ReconstructionRouteRequest& routeB,
                                        QString& outError)
{
    Stop();
    if (input.IsValid() == false)
    {
        outError = QStringLiteral("Freeze a raw capture buffer before running reconstruction routes.");
        return false;
    }

    mDevice = device;
    mSurface = surface;
    mInput = input;
    mSpecA = routeA.Spec;
    mSpecB = routeB.Spec;
    mHasHistoryInputsA = routeA.HistoryInputsOrNull != nullptr;
    mHasHistoryInputsB = routeB.HistoryInputsOrNull != nullptr;
    if (routeA.HistoryInputsOrNull != nullptr)
    {
        mHistoryInputsA = *routeA.HistoryInputsOrNull;
    }
    else
    {
        mHistoryInputsA = {};
    }
    if (routeB.HistoryInputsOrNull != nullptr)
    {
        mHistoryInputsB = *routeB.HistoryInputsOrNull;
    }
    else
    {
        mHistoryInputsB = {};
    }
    mHistoryStateAOrNull = routeA.HistoryStateOrNull;
    mHistoryStateBOrNull = routeB.HistoryStateOrNull;
    mResultA = {};
    mResultA.Spec = mSpecA;
    mResultA.Status = ReconstructionRouteStatus::Pending;
    mResultB = {};
    mResultB.Spec = mSpecB;
    mResultB.Status = ReconstructionRouteStatus::Pending;
    mHasCrossRouteComparison = false;
    mCrossRouteComparison = {};
    mCrossRouteDifference = {};

    mEnvironmentProvenance = CaptureExperimentEnvironmentProvenance(device);
    mEnvironmentProvenance.insert(QStringLiteral("oidnBuildAvailable"), renderer::IsDenoisingAvailable());

    mPhase = Phase::RouteA;
    mStatus = QStringLiteral("Running Route A (%1)…").arg(mSpecA.Label);
    beginCurrentRoute();
    return true;
}

void ReconstructionComparisonRun::Service()
{
    if (mPhase != Phase::RouteA && mPhase != Phase::RouteB)
    {
        return;
    }
    if (mIsWaitingForDenoiser == false)
    {
        return;
    }

    const renderer::LinearDenoisePhase phase = mDenoiser.Service();
    if (phase == renderer::LinearDenoisePhase::Preparing)
    {
        mStatus = QStringLiteral("Preparing OIDN RT HDR filter for %1…").arg(currentSpec().Label);
        return;
    }
    if (phase == renderer::LinearDenoisePhase::Executing)
    {
        mStatus = QStringLiteral("Executing OIDN RT HDR filter for %1…").arg(currentSpec().Label);
        return;
    }

    mIsWaitingForDenoiser = false;
    ReconstructionRouteResult& routeResult = currentResult();
    if (phase == renderer::LinearDenoisePhase::Complete)
    {
        const renderer::LinearDenoiseMetrics metrics = mDenoiser.GetMetrics();
        ReconstructionRouteCost cost;
        cost.PrepareMilliseconds = static_cast<float64>(metrics.PrepareNanoseconds) / NANOSECONDS_PER_MILLISECOND;
        cost.ExecuteMilliseconds = static_cast<float64>(metrics.ExecuteNanoseconds) / NANOSECONDS_PER_MILLISECOND;
        cost.TotalProcessingMilliseconds = cost.PrepareMilliseconds + cost.ExecuteMilliseconds;
        cost.DeviceBufferBytes = metrics.DeviceBufferBytes;
        cost.HostWorkingBytes = metrics.HostOutputBytes;
        cost.FilterScratchTargetBytes = metrics.FilterScratchTargetBytes;
        cost.FilterScratchAccounting = QString::fromLatin1(SCRATCH_ACCOUNTING_EXTERNAL);
        static_cast<void>(FinalizeFilteredLinearRoute(mInput,
                                                      currentSpec(),
                                                      mActiveSourceSha256Before,
                                                      mDenoiser.GetOutput(),
                                                      cost,
                                                      routeResult));
    }
    else
    {
        const rhi::RasterStatus failureStatus = mDenoiser.GetStatus();
        routeResult = {};
        routeResult.Spec = currentSpec();
        routeResult.ConversionOrder =
            DescribeRouteConversionOrder(currentSpec(), mInput.Space, mInput.DisplayTransform);
        routeResult.IsFiltered = true;
        routeResult.IsReferenceTransportEvidence = false;
        routeResult.EvidenceRole = QString::fromLatin1(EVIDENCE_ROLE_FILTERED);
        routeResult.SourceSha256Before = mActiveSourceSha256Before;
        routeResult.SourceSha256After = ComputeFrozenRawBufferSha256(mInput);
        routeResult.IsSourceIntegrityVerified = routeResult.SourceSha256Before.isEmpty() == false &&
                                                routeResult.SourceSha256Before == routeResult.SourceSha256After;
        routeResult.Status = failureStatus == rhi::RasterStatus::Unsupported ? ReconstructionRouteStatus::Unavailable
                                                                             : ReconstructionRouteStatus::Failed;
        routeResult.Error = DescribeDenoiserFailure(failureStatus);
        routeResult.RepairGuidance =
            QStringLiteral("The frozen raw input and any raw comparison route stay available. Run on an "
                           "OIDN-supported Apple silicon Metal GPU to execute OIDN RT HDR.");
    }
    mDenoiser.Release();
    if (mPhase == Phase::RouteA)
    {
        mPhase = Phase::RouteB;
        beginCurrentRoute();
    }
    else
    {
        finishRun();
    }
}

void ReconstructionComparisonRun::Stop()
{
    mDenoiser.Release();
    mIsWaitingForDenoiser = false;
    if (mPhase == Phase::RouteA || mPhase == Phase::RouteB)
    {
        ReconstructionRouteResult& active = currentResult();
        if (active.Status == ReconstructionRouteStatus::Running || active.Status == ReconstructionRouteStatus::Pending)
        {
            active.Status = ReconstructionRouteStatus::Failed;
            active.Error = QStringLiteral("Cancelled before completion.");
            active.SourceSha256After = ComputeFrozenRawBufferSha256(mInput);
            active.IsSourceIntegrityVerified =
                active.SourceSha256Before.isEmpty() == false && active.SourceSha256Before == active.SourceSha256After;
        }
        mPhase = Phase::Finished;
        mStatus = QStringLiteral("Reconstruction replay stopped; completed results remain available.");
    }
}

bool ReconstructionComparisonRun::IsRunning() const noexcept
{
    return mPhase == Phase::RouteA || mPhase == Phase::RouteB;
}

const QString& ReconstructionComparisonRun::GetStatus() const noexcept
{
    return mStatus;
}

const FrozenRawBuffer& ReconstructionComparisonRun::GetFrozenInput() const noexcept
{
    return mInput;
}

const ReconstructionRouteResult& ReconstructionComparisonRun::GetRouteA() const noexcept
{
    return mResultA;
}

const ReconstructionRouteResult& ReconstructionComparisonRun::GetRouteB() const noexcept
{
    return mResultB;
}

bool ReconstructionComparisonRun::HasCrossRouteComparison() const noexcept
{
    return mHasCrossRouteComparison;
}

const ReferenceComparison& ReconstructionComparisonRun::GetCrossRouteComparison() const noexcept
{
    return mCrossRouteComparison;
}

const QImage& ReconstructionComparisonRun::GetCrossRouteDifference() const noexcept
{
    return mCrossRouteDifference;
}

const QJsonObject& ReconstructionComparisonRun::GetEnvironmentProvenance() const noexcept
{
    return mEnvironmentProvenance;
}

ReconstructionRouteSpec& ReconstructionComparisonRun::currentSpec() noexcept
{
    return mPhase == Phase::RouteA ? mSpecA : mSpecB;
}

ReconstructionRouteResult& ReconstructionComparisonRun::currentResult() noexcept
{
    return mPhase == Phase::RouteA ? mResultA : mResultB;
}

const TemporalHistoryInputs* ReconstructionComparisonRun::currentHistoryInputsOrNull() const noexcept
{
    if (mPhase == Phase::RouteA)
    {
        return mHasHistoryInputsA == true ? &mHistoryInputsA : nullptr;
    }
    return mHasHistoryInputsB == true ? &mHistoryInputsB : nullptr;
}

TemporalHistoryState* ReconstructionComparisonRun::currentHistoryStateOrNull() noexcept
{
    return mPhase == Phase::RouteA ? mHistoryStateAOrNull : mHistoryStateBOrNull;
}

void ReconstructionComparisonRun::beginCurrentRoute()
{
    while (mPhase == Phase::RouteA || mPhase == Phase::RouteB)
    {
        const ReconstructionRouteSpec& spec = currentSpec();
        ReconstructionRouteResult& routeResult = currentResult();
        mStatus = QStringLiteral("Running %1 (%2)…")
                      .arg(mPhase == Phase::RouteA ? QStringLiteral("Route A") : QStringLiteral("Route B"), spec.Label);

        if (spec.Kind == ReconstructionRouteKind::RawPassthrough)
        {
            ExecuteRawPassthroughRoute(mInput, spec, routeResult);
            finishCurrentRoute();
            continue;
        }

        if (spec.Kind == ReconstructionRouteKind::TemporalHistory)
        {
            TemporalHistoryState fallbackState;
            TemporalHistoryState* stateOrNull = currentHistoryStateOrNull();
            ExecuteTemporalHistoryRoute(mInput,
                                        spec,
                                        currentHistoryInputsOrNull(),
                                        stateOrNull != nullptr ? *stateOrNull : fallbackState,
                                        routeResult);
            finishCurrentRoute();
            continue;
        }

        // OIDN RT HDR GPU route.
        const ReconstructionRouteValidation validation =
            ValidateReconstructionRoute(mInput, spec, renderer::IsDenoisingAvailable(), nullptr);
        const QString sourceSha256Before = ComputeFrozenRawBufferSha256(mInput);
        if (validation.IsAdmitted == false)
        {
            routeResult = {};
            routeResult.Spec = spec;
            routeResult.ConversionOrder = DescribeRouteConversionOrder(spec, mInput.Space, mInput.DisplayTransform);
            routeResult.IsFiltered = true;
            routeResult.IsReferenceTransportEvidence = false;
            routeResult.EvidenceRole = QString::fromLatin1(EVIDENCE_ROLE_FILTERED);
            routeResult.SourceSha256Before = sourceSha256Before;
            routeResult.SourceSha256After = ComputeFrozenRawBufferSha256(mInput);
            routeResult.IsSourceIntegrityVerified = sourceSha256Before == routeResult.SourceSha256After;
            routeResult.Status = validation.RejectionStatus;
            routeResult.Error = validation.Error;
            routeResult.RepairGuidance = validation.RepairGuidance;
            finishCurrentRoute();
            continue;
        }

        if (mDevice == rhi::DeviceHandle{} || mSurface == rhi::SurfaceHandle{})
        {
            routeResult = {};
            routeResult.Spec = spec;
            routeResult.ConversionOrder = DescribeRouteConversionOrder(spec, mInput.Space, mInput.DisplayTransform);
            routeResult.IsFiltered = true;
            routeResult.IsReferenceTransportEvidence = false;
            routeResult.EvidenceRole = QString::fromLatin1(EVIDENCE_ROLE_FILTERED);
            routeResult.SourceSha256Before = sourceSha256Before;
            routeResult.SourceSha256After = ComputeFrozenRawBufferSha256(mInput);
            routeResult.IsSourceIntegrityVerified = sourceSha256Before == routeResult.SourceSha256After;
            routeResult.Status = ReconstructionRouteStatus::Unavailable;
            routeResult.Error =
                QStringLiteral("Filter unavailable: no live Metal GPU device is active in the viewport.");
            routeResult.RepairGuidance =
                QStringLiteral("Open a native GPU viewport on Apple silicon Metal to execute OIDN RT HDR. The raw "
                               "comparison remains available.");
            finishCurrentRoute();
            continue;
        }

        const usize pixelCount = static_cast<usize>(mInput.Width) * static_cast<usize>(mInput.Height);
        Array<math::Vector3> inputLinear;
        if (inputLinear.TryResize(pixelCount) == false)
        {
            routeResult = {};
            routeResult.Spec = spec;
            routeResult.Status = ReconstructionRouteStatus::Failed;
            routeResult.Error = QStringLiteral("Could not allocate linear copy for OIDN upload.");
            routeResult.IsFiltered = true;
            routeResult.IsReferenceTransportEvidence = false;
            routeResult.EvidenceRole = QString::fromLatin1(EVIDENCE_ROLE_FILTERED);
            routeResult.SourceSha256Before = sourceSha256Before;
            routeResult.SourceSha256After = ComputeFrozenRawBufferSha256(mInput);
            routeResult.IsSourceIntegrityVerified = sourceSha256Before == routeResult.SourceSha256After;
            finishCurrentRoute();
            continue;
        }
        for (usize index = 0; index < pixelCount; ++index)
        {
            inputLinear[index] = mInput.LinearPixels[index].Mean;
        }

        mActiveSourceSha256Before = sourceSha256Before;
        routeResult = {};
        routeResult.Spec = spec;
        routeResult.Status = ReconstructionRouteStatus::Running;
        routeResult.ConversionOrder = DescribeRouteConversionOrder(spec, mInput.Space, mInput.DisplayTransform);
        routeResult.IsFiltered = true;
        routeResult.IsReferenceTransportEvidence = false;
        routeResult.EvidenceRole = QString::fromLatin1(EVIDENCE_ROLE_FILTERED);
        routeResult.SourceSha256Before = sourceSha256Before;

        const rhi::RasterStatus startStatus = mDenoiser.Start(mDevice,
                                                              mSurface,
                                                              {inputLinear.GetData(), inputLinear.GetSize()},
                                                              mInput.Width,
                                                              mInput.Height,
                                                              spec.OidnQuality);
        if (startStatus != rhi::RasterStatus::Pending && startStatus != rhi::RasterStatus::Ready)
        {
            routeResult.Status = startStatus == rhi::RasterStatus::Unsupported ? ReconstructionRouteStatus::Unavailable
                                                                               : ReconstructionRouteStatus::Failed;
            routeResult.Error = DescribeDenoiserFailure(startStatus);
            routeResult.RepairGuidance =
                QStringLiteral("The frozen raw input and any raw comparison route stay available. Run on an "
                               "OIDN-supported Apple silicon Metal GPU to execute OIDN RT HDR.");
            routeResult.SourceSha256After = ComputeFrozenRawBufferSha256(mInput);
            routeResult.IsSourceIntegrityVerified = sourceSha256Before == routeResult.SourceSha256After;
            mDenoiser.Release();
            finishCurrentRoute();
            continue;
        }

        mIsWaitingForDenoiser = true;
        return;
    }
}

void ReconstructionComparisonRun::finishCurrentRoute()
{
    if (mPhase == Phase::RouteA)
    {
        mPhase = Phase::RouteB;
        return;
    }
    if (mPhase == Phase::RouteB)
    {
        finishRun();
    }
}

void ReconstructionComparisonRun::finishRun()
{
    mPhase = Phase::Finished;
    mIsWaitingForDenoiser = false;
    QString crossError;
    mHasCrossRouteComparison = ComputeCrossRouteComparison(mInput,
                                                           mResultA,
                                                           mResultB,
                                                           mCrossRouteComparison,
                                                           mCrossRouteDifference,
                                                           crossError);
    const QString statusA = GetReconstructionRouteStatusName(mResultA.Status);
    const QString statusB = GetReconstructionRouteStatusName(mResultB.Status);
    mStatus = QStringLiteral("Replay finished · Route A (%1): %2 · Route B (%3): %4 · Source SHA-256 %5.")
                  .arg(mResultA.Spec.Label,
                       statusA,
                       mResultB.Spec.Label,
                       statusB,
                       (mResultA.IsSourceIntegrityVerified == true && mResultB.IsSourceIntegrityVerified == true)
                           ? QStringLiteral("verified unchanged")
                           : QStringLiteral("checked"));
}
} // namespace ludus::editor
