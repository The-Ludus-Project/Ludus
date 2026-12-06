#include "player_capture.h"

#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>

#include <unistd.h>

namespace ludus::first_person
{
namespace
{
using foundation::uint32;
using foundation::usize;
namespace rhi = graphics::rhi;
LUDUS_DEFINE_LOG_CATEGORY(LOG_PLAYER_CAPTURE, "FirstPersonPlayer");
} // namespace

bool PlayerCapture::Configure(std::string_view directory) noexcept
{
    if (directory.empty() == true || mDirectory.TryAssign(directory) != foundation::StringStatus::Ok)
    {
        mDirectory = {};
        return false;
    }
    mIsRequested = true;
    return true;
}

bool PlayerCapture::IsRequested() const noexcept
{
    return mIsRequested;
}

PlayerCaptureProgress PlayerCapture::Advance(rhi::DeviceHandle device, std::string_view world) noexcept
{
    if (mIsRequested == false)
    {
        return PlayerCaptureProgress::None;
    }
    if (mIsArmed == false)
    {
        rhi::GraphicsCaptureRequest request;
        request.Destination = {mDirectory.GetData(), mDirectory.GetSize()};
        request.DeadlineMilliseconds = CAPTURE_DEADLINE_MILLISECONDS;
        request.Target.Role = rhi::GraphicsCaptureTargetRole::Standalone;
        request.Target.ProducerIdentity = static_cast<foundation::uint64>(::getpid());
        for (usize i = 0; i < PLAYER_PRODUCER_NAME.size(); ++i)
        {
            request.Target.Name[i] = PLAYER_PRODUCER_NAME[i];
        }
        // A World path longer than the manifest's field is left out rather than refusing the capture.
        if (world.size() < request.Target.World.GetSize())
        {
            for (usize i = 0; i < world.size(); ++i)
            {
                request.Target.World[i] = world[i];
            }
        }
        const rhi::GraphicsCaptureError error = rhi::RequestGraphicsCapture(device, request, mIdentity);
        if (error != rhi::GraphicsCaptureError::None)
        {
            LUDUS_LOG_ERROR(LOG_PLAYER_CAPTURE,
                            "Cannot capture the World (capture error {}). On macOS, start the player with "
                            "MTL_CAPTURE_ENABLED=1; check that {} exists and is empty.",
                            static_cast<uint32>(error),
                            mDirectory.GetView());
            return PlayerCaptureProgress::Failed;
        }
        mIsArmed = true;
        return PlayerCaptureProgress::Pending;
    }
    rhi::GraphicsCaptureReport report;
    if (rhi::GetGraphicsCaptureReport(mIdentity, report) != rhi::GraphicsCaptureError::None)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER_CAPTURE, "The World capture is no longer known. Capture again.");
        return PlayerCaptureProgress::Failed;
    }
    switch (report.State)
    {
        case rhi::GraphicsCaptureState::Complete:
            LUDUS_LOG_INFO(LOG_PLAYER_CAPTURE,
                           "Captured frame {} of the World into {}/{}",
                           report.CapturedFrame,
                           mDirectory.GetView(),
                           std::string_view(report.Artifact.GetData()));
            return PlayerCaptureProgress::Complete;
        case rhi::GraphicsCaptureState::Failed:
        case rhi::GraphicsCaptureState::Cancelled:
            LUDUS_LOG_ERROR(LOG_PLAYER_CAPTURE,
                            "The World capture failed (capture error {}): {}",
                            static_cast<uint32>(report.Error),
                            std::string_view(report.Diagnostic.GetData()));
            return PlayerCaptureProgress::Failed;
        case rhi::GraphicsCaptureState::Idle:
        case rhi::GraphicsCaptureState::Armed:
        case rhi::GraphicsCaptureState::Capturing:
        case rhi::GraphicsCaptureState::Finalizing:
            break;
    }
    return PlayerCaptureProgress::Pending;
}
} // namespace ludus::first_person
