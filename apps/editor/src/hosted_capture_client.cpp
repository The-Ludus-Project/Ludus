#include "internal/hosted_capture_client.h"

namespace ludus::editor
{
using foundation::uint64;
namespace
{
/// Capture identities this editor process issued; never reused, so a restarted game's late
/// report of an earlier capture is recognizable. GUI thread only.
uint64 gLastCapture = 0;

[[nodiscard]] bool IsTerminal(platform::HostedCaptureState state) noexcept
{
    return state == platform::HostedCaptureState::Complete || state == platform::HostedCaptureState::Failed ||
           state == platform::HostedCaptureState::Cancelled;
}
} // namespace

HostedCaptureClient::HostedCaptureClient(QObject* parentOrNull) : QObject(parentOrNull) {}

HostedCaptureClient::~HostedCaptureClient()
{
    if (mTargetOrNull != nullptr)
    {
        mTargetOrNull->SetCaptureSink(nullptr);
    }
}

void HostedCaptureClient::SetTarget(HostedCaptureTarget* targetOrNull)
{
    const bool isConnected = targetOrNull != nullptr && targetOrNull->IsCaptureConnected() == true;
    const uint64 producer = isConnected == true ? targetOrNull->GetCaptureProducerIdentity() : 0;
    const uint64 session = isConnected == true ? targetOrNull->GetCaptureSession() : 0;
    const bool isSameGame =
        targetOrNull == mTargetOrNull && producer == mProducerIdentity && session == mSession && producer != 0;
    if (isSameGame == false)
    {
        if (mIsActive == true)
        {
            // Never redirect: the capture belonged to the game it was sent to.
            endCapture(producer == 0 ? HostedCaptureEnd::ChannelEnded : HostedCaptureEnd::Replaced);
        }
        if (mTargetOrNull != nullptr && mTargetOrNull != targetOrNull)
        {
            mTargetOrNull->SetCaptureSink(nullptr);
        }
        mTargetOrNull = targetOrNull;
        mProducerIdentity = producer;
        mSession = session;
        mIsQueried = false;
        mHasCapability = false;
        mCapability = {};
        mQueryRequest = 0;
        if (mTargetOrNull != nullptr)
        {
            mTargetOrNull->SetCaptureSink(this);
        }
    }
    if (mProducerIdentity != 0 && mIsQueried == false)
    {
        query();
    }
    Q_EMIT Changed();
}

void HostedCaptureClient::query()
{
    platform::HostedCaptureRequest request;
    request.Kind = platform::HostedCaptureRequestKind::Query;
    request.Request = mNextRequest;
    if (mTargetOrNull->SendCaptureRequest(request) == platform::HostedEndpointStatus::Ok)
    {
        ++mNextRequest;
        mIsQueried = true;
        mQueryRequest = request.Request;
    }
}

uint64 HostedCaptureClient::GetProducerIdentity() const noexcept
{
    return mProducerIdentity;
}

uint64 HostedCaptureClient::GetSession() const noexcept
{
    return mSession;
}

bool HostedCaptureClient::HasCapability() const noexcept
{
    return mHasCapability;
}

const platform::HostedCaptureReport& HostedCaptureClient::GetCapability() const noexcept
{
    return mCapability;
}

platform::HostedEndpointStatus HostedCaptureClient::Capture(const platform::HostedCaptureDirectoryName& directory,
                                                            uint64 deadlineMilliseconds)
{
    if (mIsActive == true || mTargetOrNull == nullptr || mProducerIdentity == 0)
    {
        return platform::HostedEndpointStatus::InvalidState;
    }
    platform::HostedCaptureRequest request;
    request.Kind = platform::HostedCaptureRequestKind::Capture;
    request.Capture = gLastCapture + 1;
    request.Request = mNextRequest;
    request.DeadlineMilliseconds = deadlineMilliseconds;
    request.Directory = directory;
    const platform::HostedEndpointStatus status = mTargetOrNull->SendCaptureRequest(request);
    mReport = {};
    mIsAnswered = false;
    mCaptureProducerIdentity = mProducerIdentity;
    mCaptureSession = mSession;
    if (status != platform::HostedEndpointStatus::Ok)
    {
        mCapture = 0;
        mEnd = HostedCaptureEnd::NotSent;
        Q_EMIT Changed();
        return status;
    }
    gLastCapture = request.Capture;
    ++mNextRequest;
    mCapture = request.Capture;
    mIsActive = true;
    mEnd = HostedCaptureEnd::None;
    Q_EMIT Changed();
    return status;
}

bool HostedCaptureClient::Cancel()
{
    if (mIsActive == false || mTargetOrNull == nullptr || mSession != mCaptureSession)
    {
        return false;
    }
    platform::HostedCaptureRequest request;
    request.Kind = platform::HostedCaptureRequestKind::Cancel;
    request.Capture = mCapture;
    request.Request = mNextRequest;
    if (mTargetOrNull->SendCaptureRequest(request) != platform::HostedEndpointStatus::Ok)
    {
        return false;
    }
    ++mNextRequest;
    return true;
}

void HostedCaptureClient::Abandon() noexcept
{
    if (mIsActive == true)
    {
        endCapture(HostedCaptureEnd::Abandoned);
    }
}

bool HostedCaptureClient::IsActive() const noexcept
{
    return mIsActive;
}

HostedCaptureEnd HostedCaptureClient::GetEnd() const noexcept
{
    return mEnd;
}

const platform::HostedCaptureReport& HostedCaptureClient::GetReport() const noexcept
{
    return mReport;
}

bool HostedCaptureClient::IsAnswered() const noexcept
{
    return mIsAnswered;
}

uint64 HostedCaptureClient::GetCaptureProducerIdentity() const noexcept
{
    return mCaptureProducerIdentity;
}

uint64 HostedCaptureClient::GetLateReports() const noexcept
{
    return mLateReports;
}

void HostedCaptureClient::AcceptCaptureReport(const platform::HostedCaptureReport& report) noexcept
{
    if (report.Kind == platform::HostedCaptureRequestKind::Query)
    {
        if (report.Request == mQueryRequest)
        {
            mCapability = report;
            mHasCapability = true;
            Q_EMIT Changed();
        }
        return;
    }
    if (mIsActive == false || report.Capture != mCapture)
    {
        ++mLateReports;
        return;
    }
    if (report.Kind == platform::HostedCaptureRequestKind::Cancel)
    {
        // A Cancel that found no running capture leaves the capture's own reports to finish it.
        if (report.Result == platform::HostedCaptureResult::Ok)
        {
            mReport = report;
        }
    }
    else
    {
        mReport = report;
        mIsAnswered = true;
    }
    if (mReport.Result != platform::HostedCaptureResult::Ok || IsTerminal(mReport.State) == true)
    {
        endCapture(HostedCaptureEnd::Reported);
        return;
    }
    Q_EMIT Changed();
}

void HostedCaptureClient::EndCaptureChannel() noexcept
{
    mTargetOrNull = nullptr;
    mProducerIdentity = 0;
    mSession = 0;
    mHasCapability = false;
    mIsQueried = false;
    if (mIsActive == true)
    {
        endCapture(HostedCaptureEnd::ChannelEnded);
        return;
    }
    Q_EMIT Changed();
}

void HostedCaptureClient::endCapture(HostedCaptureEnd end) noexcept
{
    mIsActive = false;
    mEnd = end;
    Q_EMIT Changed();
}
} // namespace ludus::editor
