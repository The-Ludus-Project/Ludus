#include <ludus/graphics/rhi/hosted_capture.h>

#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/foundation/strings/utf8.hpp>

#include <cstring>
#include <string_view>

#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
#    include <windows.h>
#else
#    include <unistd.h>
#endif

namespace ludus::graphics::rhi
{
namespace
{
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

// The hosted capture codes are the RHI's own values, so converting is a cast.
static_assert(static_cast<uint8>(platform::HostedCaptureState::Idle) == static_cast<uint8>(GraphicsCaptureState::Idle));
static_assert(static_cast<uint8>(platform::HostedCaptureState::Armed) ==
              static_cast<uint8>(GraphicsCaptureState::Armed));
static_assert(static_cast<uint8>(platform::HostedCaptureState::Capturing) ==
              static_cast<uint8>(GraphicsCaptureState::Capturing));
static_assert(static_cast<uint8>(platform::HostedCaptureState::Finalizing) ==
              static_cast<uint8>(GraphicsCaptureState::Finalizing));
static_assert(static_cast<uint8>(platform::HostedCaptureState::Complete) ==
              static_cast<uint8>(GraphicsCaptureState::Complete));
static_assert(static_cast<uint8>(platform::HostedCaptureState::Failed) ==
              static_cast<uint8>(GraphicsCaptureState::Failed));
static_assert(static_cast<uint8>(platform::HostedCaptureState::Cancelled) ==
              static_cast<uint8>(GraphicsCaptureState::Cancelled));
static_assert(static_cast<uint8>(platform::HostedCaptureTool::None) == static_cast<uint8>(GraphicsCaptureTool::None));
static_assert(static_cast<uint8>(platform::HostedCaptureTool::Metal) == static_cast<uint8>(GraphicsCaptureTool::Metal));
static_assert(static_cast<uint8>(platform::HostedCaptureTool::RenderDoc) ==
              static_cast<uint8>(GraphicsCaptureTool::RenderDoc));
static_assert(static_cast<uint8>(platform::HostedCaptureError::None) == static_cast<uint8>(GraphicsCaptureError::None));
static_assert(static_cast<uint8>(platform::HostedCaptureError::InvalidTarget) ==
              static_cast<uint8>(GraphicsCaptureError::InvalidTarget));
static_assert(static_cast<uint8>(platform::HostedCaptureError::InvalidRequest) ==
              static_cast<uint8>(GraphicsCaptureError::InvalidRequest));
static_assert(static_cast<uint8>(platform::HostedCaptureError::InvalidState) ==
              static_cast<uint8>(GraphicsCaptureError::InvalidState));
static_assert(static_cast<uint8>(platform::HostedCaptureError::UnsupportedBackend) ==
              static_cast<uint8>(GraphicsCaptureError::UnsupportedBackend));
static_assert(static_cast<uint8>(platform::HostedCaptureError::ToolUnavailable) ==
              static_cast<uint8>(GraphicsCaptureError::ToolUnavailable));
static_assert(static_cast<uint8>(platform::HostedCaptureError::RestartRequired) ==
              static_cast<uint8>(GraphicsCaptureError::RestartRequired));
static_assert(static_cast<uint8>(platform::HostedCaptureError::Busy) == static_cast<uint8>(GraphicsCaptureError::Busy));
static_assert(static_cast<uint8>(platform::HostedCaptureError::InvalidDestination) ==
              static_cast<uint8>(GraphicsCaptureError::InvalidDestination));
static_assert(static_cast<uint8>(platform::HostedCaptureError::DeadlineExceeded) ==
              static_cast<uint8>(GraphicsCaptureError::DeadlineExceeded));
static_assert(static_cast<uint8>(platform::HostedCaptureError::DeviceLost) ==
              static_cast<uint8>(GraphicsCaptureError::DeviceLost));
static_assert(static_cast<uint8>(platform::HostedCaptureError::SessionEnded) ==
              static_cast<uint8>(GraphicsCaptureError::SessionEnded));
static_assert(static_cast<uint8>(platform::HostedCaptureError::FrameFailed) ==
              static_cast<uint8>(GraphicsCaptureError::FrameFailed));
static_assert(static_cast<uint8>(platform::HostedCaptureError::NativeCaptureFailed) ==
              static_cast<uint8>(GraphicsCaptureError::NativeCaptureFailed));
static_assert(static_cast<uint8>(platform::HostedCaptureError::ManifestFailed) ==
              static_cast<uint8>(GraphicsCaptureError::ManifestFailed));
static_assert(static_cast<uint8>(platform::HostedCaptureError::StaleIdentity) ==
              static_cast<uint8>(GraphicsCaptureError::StaleIdentity));

/// Lowercase hexadecimal digits of one directory-name byte.
constexpr std::string_view HEX_DIGITS = "0123456789abcdef";
/// Bits of one hexadecimal digit.
constexpr uint8 HEX_DIGIT_BITS = 4;
/// Mask of the low hexadecimal digit of a byte.
constexpr uint8 LOW_DIGIT_MASK = 0x0F;
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
constexpr char PATH_SEPARATOR = '\\';
#else
constexpr char PATH_SEPARATOR = '/';
#endif

[[nodiscard]] bool IsTerminal(GraphicsCaptureState state) noexcept
{
    return state == GraphicsCaptureState::Complete || state == GraphicsCaptureState::Failed ||
           state == GraphicsCaptureState::Cancelled;
}

[[nodiscard]] uint64 GetProcessIdentity() noexcept
{
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
    return static_cast<uint64>(::GetCurrentProcessId());
#else
    return static_cast<uint64>(::getpid());
#endif
}

/// True for text without zero bytes that is valid UTF-8.
/// First byte that is not an ASCII control character.
constexpr uint8 FIRST_PRINTABLE_CHARACTER = 0x20;

[[nodiscard]] bool IsValidText(std::string_view text) noexcept
{
    foundation::Utf8View validated;
    usize errorOffset = 0;
    return text.find('\0') == std::string_view::npos &&
           foundation::ValidateUtf8(text, validated, errorOffset) == foundation::StringStatus::Ok;
}

/// Text the capture manifest can record as a target field: valid UTF-8 without zero bytes or
/// control characters, which RequestGraphicsCapture rejects.
[[nodiscard]] bool IsValidTargetText(std::string_view text) noexcept
{
    for (const char character : text)
    {
        if (static_cast<uint8>(character) < FIRST_PRINTABLE_CHARACTER)
        {
            return false;
        }
    }
    return IsValidText(text);
}

} // namespace

GraphicsCaptureState GetGraphicsCaptureState(platform::HostedCaptureState state) noexcept
{
    return static_cast<GraphicsCaptureState>(state);
}

GraphicsCaptureError GetGraphicsCaptureError(platform::HostedCaptureError error) noexcept
{
    return static_cast<GraphicsCaptureError>(error);
}

GraphicsCaptureTool GetGraphicsCaptureTool(platform::HostedCaptureTool tool) noexcept
{
    return static_cast<GraphicsCaptureTool>(tool);
}

HostedGraphicsCapture::~HostedGraphicsCapture() noexcept
{
    Detach();
}

bool HostedGraphicsCapture::Attach(const platform::NativeWindowInfo& window,
                                   foundation::BorrowedView<const char> producerName) noexcept
{
    if (mChannelOrNull != nullptr || window.HostedCaptureOrNull == nullptr ||
        producerName.GetSize() > platform::HOSTED_CAPTURE_PRODUCER_NAME_BYTES ||
        (producerName.IsEmpty() == false && producerName.IsValid() == false))
    {
        return false;
    }
    const std::string_view name = producerName.IsEmpty() == true
                                      ? std::string_view{}
                                      : std::string_view(producerName.GetDataOrNull(), producerName.GetSize());
    if (IsValidText(name) == false)
    {
        return false;
    }
    mProducerName = {};
    if (name.empty() == false)
    {
        std::memcpy(mProducerName.GetData(), name.data(), name.size());
    }
    mChannelOrNull = window.HostedCaptureOrNull;
    mChannelOrNull->AttachCapturer();
    mCapture = 0;
    mIdentity = {};
    mReportedState = GraphicsCaptureState::Idle;
    mPending = {};
    mPendingCount = 0;
    return true;
}

void HostedGraphicsCapture::Detach() noexcept
{
    if (mChannelOrNull == nullptr)
    {
        return;
    }
    if (IsCapturing() == true)
    {
        // The editor learns of the ending from the disconnection or the next Query.
        static_cast<void>(CancelGraphicsCapture(mIdentity));
    }
    mChannelOrNull->DetachCapturer();
    mChannelOrNull = nullptr;
    mCapture = 0;
    mPendingCount = 0;
}

bool HostedGraphicsCapture::IsCapturing() const noexcept
{
    return mCapture != 0 && IsTerminal(mReportedState) == false;
}

bool HostedGraphicsCapture::SetWorld(foundation::BorrowedView<const char> world) noexcept
{
    if (world.IsEmpty() == true)
    {
        mWorld = {};
        return true;
    }
    if (world.IsValid() == false || world.GetSize() >= mWorld.GetSize())
    {
        return false;
    }
    const std::string_view text(world.GetDataOrNull(), world.GetSize());
    if (IsValidTargetText(text) == false)
    {
        return false;
    }
    mWorld = {};
    std::memcpy(mWorld.GetData(), text.data(), text.size());
    return true;
}

void HostedGraphicsCapture::BeginFrame(DeviceHandle device) noexcept
{
    if (mChannelOrNull == nullptr)
    {
        return;
    }
    flush();
    poll();
    platform::HostedCaptureRequest request;
    // Every taken request is answered; a full pending queue leaves the rest with the window.
    while (mPendingCount < MAX_PENDING_HOSTED_CAPTURE_REPORTS && mChannelOrNull->TryTakeCaptureRequest(request) == true)
    {
        switch (request.Kind)
        {
            case platform::HostedCaptureRequestKind::Query:
                query(device, request);
                break;
            case platform::HostedCaptureRequestKind::Capture:
                capture(device, request);
                break;
            case platform::HostedCaptureRequestKind::Cancel:
                cancel(request);
                break;
        }
    }
    flush();
}

void HostedGraphicsCapture::EndFrame() noexcept
{
    if (mChannelOrNull == nullptr)
    {
        return;
    }
    poll();
    flush();
}

void HostedGraphicsCapture::query(DeviceHandle device, const platform::HostedCaptureRequest& request) noexcept
{
    GraphicsCaptureCapabilities capabilities;
    const GraphicsCaptureError error = GetGraphicsCaptureCapabilities(device, capabilities);
    platform::HostedCaptureReport report;
    report.Tool = static_cast<platform::HostedCaptureTool>(capabilities.Tool);
    if (error != GraphicsCaptureError::None)
    {
        report.Error = static_cast<platform::HostedCaptureError>(error);
    }
    else if (capabilities.CanCaptureFrame == false)
    {
        report.Error = static_cast<platform::HostedCaptureError>(capabilities.Unavailable);
    }
    else if (mChannelOrNull->GetCaptureRoot().empty() == true)
    {
        report.Error = platform::HostedCaptureError::InvalidDestination;
    }
    answer(request, report);
}

void HostedGraphicsCapture::capture(DeviceHandle device, const platform::HostedCaptureRequest& request) noexcept
{
    platform::HostedCaptureReport report;
    report.State = platform::HostedCaptureState::Failed;
    if (IsCapturing() == true)
    {
        // One capture at a time: the active one keeps its request directory.
        report.Error = platform::HostedCaptureError::Busy;
        answer(request, report);
        return;
    }
    const std::string_view root = mChannelOrNull->GetCaptureRoot();
    foundation::StaticString<platform::HOSTED_CAPTURE_ROOT_BYTES + 1 +
                             (2 * platform::HOSTED_CAPTURE_DIRECTORY_NAME_BYTES)>
        destination;
    bool isNamed = root.empty() == false && destination.TryAssign(root) == foundation::StringStatus::Ok &&
                   destination.TryAppend({&PATH_SEPARATOR, 1}) == foundation::StringStatus::Ok;
    for (const uint8 byte : request.Directory)
    {
        const char digits[] = {HEX_DIGITS[byte >> HEX_DIGIT_BITS], HEX_DIGITS[byte & LOW_DIGIT_MASK]};
        isNamed = isNamed == true && destination.TryAppend({digits, 2}) == foundation::StringStatus::Ok;
    }
    if (isNamed == false)
    {
        report.Error = platform::HostedCaptureError::InvalidDestination;
        answer(request, report);
        return;
    }
    GraphicsCaptureRequest admitted;
    admitted.Destination = {destination.GetData(), destination.GetSize()};
    admitted.DeadlineMilliseconds = request.DeadlineMilliseconds;
    admitted.Target.Role = GraphicsCaptureTargetRole::HostedProducer;
    admitted.Target.ProducerIdentity = GetProcessIdentity();
    std::memcpy(admitted.Target.Name.GetData(), mProducerName.GetData(), mProducerName.GetSize());
    admitted.Target.World = mWorld;
    GraphicsCaptureIdentity identity;
    const GraphicsCaptureError error = RequestGraphicsCapture(device, admitted, identity);
    if (error != GraphicsCaptureError::None)
    {
        GraphicsCaptureCapabilities capabilities;
        static_cast<void>(GetGraphicsCaptureCapabilities(device, capabilities));
        report.Tool = static_cast<platform::HostedCaptureTool>(capabilities.Tool);
        report.Error = static_cast<platform::HostedCaptureError>(error);
        answer(request, report);
        return;
    }
    GraphicsCaptureReport armed;
    static_cast<void>(GetGraphicsCaptureReport(identity, armed));
    mCapture = request.Capture;
    mIdentity = identity;
    mReportedState = armed.State;
    answer(request, makeReport(armed));
}

void HostedGraphicsCapture::cancel(const platform::HostedCaptureRequest& request) noexcept
{
    if (request.Capture != mCapture || IsCapturing() == false)
    {
        platform::HostedCaptureReport report;
        report.Result = platform::HostedCaptureResult::UnknownCapture;
        answer(request, report);
        return;
    }
    static_cast<void>(CancelGraphicsCapture(mIdentity));
    GraphicsCaptureReport current;
    static_cast<void>(GetGraphicsCaptureReport(mIdentity, current));
    mReportedState = current.State;
    answer(request, makeReport(current));
}

void HostedGraphicsCapture::poll() noexcept
{
    if (IsCapturing() == false)
    {
        return;
    }
    GraphicsCaptureReport current;
    if (GetGraphicsCaptureReport(mIdentity, current) != GraphicsCaptureError::None)
    {
        // The session that admitted the capture ended; the RHI keeps no newer report.
        current.State = GraphicsCaptureState::Failed;
        current.Error = GraphicsCaptureError::SessionEnded;
    }
    if (current.State == mReportedState)
    {
        return;
    }
    mReportedState = current.State;
    platform::HostedCaptureReport report = makeReport(current);
    report.Kind = platform::HostedCaptureRequestKind::Capture;
    report.Capture = mCapture;
    report.Request = 0;
    queue(report);
}

platform::HostedCaptureReport HostedGraphicsCapture::makeReport(const GraphicsCaptureReport& report) const noexcept
{
    platform::HostedCaptureReport made;
    made.State = static_cast<platform::HostedCaptureState>(report.State);
    made.Error = static_cast<platform::HostedCaptureError>(report.Error);
    made.Tool = static_cast<platform::HostedCaptureTool>(report.Tool);
    made.IsArtifactPreserved = report.IsArtifactPreserved;
    made.IsManifestPublished = report.IsManifestPublished;
    made.RequestedFrame = report.RequestedFrame;
    made.CapturedFrame = report.CapturedFrame;
    made.SkippedFrames = report.SkippedFrames;
    if (report.CapturedFrame != 0)
    {
        made.HostedGeneration = report.HostedGeneration;
        made.HostedSequence = report.HostedSequence;
    }
    return made;
}

void HostedGraphicsCapture::answer(const platform::HostedCaptureRequest& request,
                                   const platform::HostedCaptureReport& report) noexcept
{
    platform::HostedCaptureReport answered = report;
    answered.Kind = request.Kind;
    answered.Capture = request.Capture;
    answered.Request = request.Request;
    queue(answered);
}

void HostedGraphicsCapture::queue(const platform::HostedCaptureReport& report) noexcept
{
    platform::HostedCaptureReport named = report;
    named.ProducerName = mProducerName;
    // BeginFrame() takes requests only while an answer fits, so only a progress report can
    // find the queue full; the editor's deadline then covers the lost update.
    if (mPendingCount < MAX_PENDING_HOSTED_CAPTURE_REPORTS)
    {
        mPending[mPendingCount] = named;
        ++mPendingCount;
    }
}

void HostedGraphicsCapture::flush() noexcept
{
    usize sent = 0;
    while (sent < mPendingCount)
    {
        const platform::HostedSurfaceStatus status = mChannelOrNull->SendCaptureReport(mPending[sent]);
        if (status == platform::HostedSurfaceStatus::Busy || status == platform::HostedSurfaceStatus::Disconnected)
        {
            break;
        }
        // Ok, or a report the channel rejects: either way it leaves the queue.
        ++sent;
    }
    for (usize i = sent; i < mPendingCount; ++i)
    {
        mPending[i - sent] = mPending[i];
    }
    mPendingCount -= sent;
}
} // namespace ludus::graphics::rhi
