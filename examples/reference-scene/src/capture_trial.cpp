#include "capture_trial.h"

#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>

#include <string_view>

namespace ludus::trial
{
using namespace foundation;
namespace rr = graphics::renderer;
namespace rhi = graphics::rhi;
namespace
{
using Status = rhi::RasterStatus;
LUDUS_DEFINE_LOG_CATEGORY(LOG_TRIAL, "CaptureTrial");
constexpr uint64 TIMEOUT_SECONDS = 180;
constexpr uint32 OVER_BUDGET_SIDE = 2048;

struct Trial final
{
    rr::Renderer& Renderer;
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    rr::ReferenceTraversal Traversal;
    uint64 LongestAdvance = 0;
    float64 LongestTransport = 0;
    uint32 Dispatches = 0;

    void PollTimings() noexcept
    {
        rhi::GpuPassTimings timings;
        if (rhi::GetGpuPassTimings(Device, timings) != Status::Ready ||
            timings.State != rhi::GpuTimingState::Available || rhi::ArmGpuPassTimings(Device) != Status::Ready)
        {
            return;
        }
        for (usize i = 0; i < timings.Count; ++i)
        {
            const rhi::GpuPassTiming& pass = timings.Passes[i];
            if (pass.Timing.State == rhi::GpuTimingState::Available &&
                std::string_view(pass.Scope.Name.GetData()) == "Reference compute transport")
            {
                LongestTransport = math::Max(LongestTransport, pass.Timing.DurationNanoseconds);
                ++Dispatches;
            }
        }
    }

    bool Finish(rr::ReferenceCapture capture, uint32 target, rr::ReferenceCaptureInfo& outInfo) noexcept
    {
        const uint64 started = time::NowTicks();
        Status status = Status::Pending;
        while (status == Status::Pending && time::NowTicks() - started < TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND)
        {
            const uint64 before = time::NowTicks();
            status = Renderer.AdvanceReferenceCapture(capture, Surface);
            LongestAdvance = math::Max(LongestAdvance, time::NowTicks() - before);
            if (Traversal == rr::ReferenceTraversal::GpuCompute)
            {
                PollTimings();
                threading::YieldThread();
            }
        }
        return status == Status::Ready && Renderer.GetReferenceCaptureInfo(capture, outInfo) == Status::Ready &&
               outInfo.Traversal == Traversal && outInfo.Complete == true && outInfo.InvalidContributions == 0 &&
               outInfo.MinimumSamples == target && outInfo.MaximumSamples == target &&
               outInfo.CommittedSamples == uint64{outInfo.Width} * outInfo.Height * target;
    }
};

bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}
} // namespace

bool RunCaptureTrial(rr::Renderer& inoutRenderer,
                     rhi::DeviceHandle device,
                     rhi::SurfaceHandle surface,
                     rr::Snapshot snapshot,
                     const rr::ReferenceCaptureDescription& description,
                     rr::ReferenceTraversal traversal,
                     rr::ReferenceCapture& outCapture) noexcept
{
    rhi::DeviceInfo adapter;
    if (rhi::GetDeviceInfo(device, adapter) != rhi::DeviceStatus::Ready)
    {
        return false;
    }
    LUDUS_LOG_INFO(LOG_TRIAL,
                   "REF3 backend={} adapter={}",
                   static_cast<uint32>(adapter.Startup.SelectedBackend),
                   adapter.Adapter.Name.GetView());
    Trial trial{inoutRenderer, device, surface, traversal};
    const bool isCompute = traversal == rr::ReferenceTraversal::GpuCompute;

    rr::ReferenceCaptureDescription first = description;
    first.TargetSamples = 1;
    rr::ReferenceCapture capture;
    rr::ReferenceCaptureInfo initial;
    rr::ReferenceCaptureInfo info;
    if (description.TargetSamples <= 1 ||
        IsAccepted(inoutRenderer.BeginReferenceCapture(snapshot, description, capture)) == false)
    {
        return false;
    }
    // Stop after CPU progress or a submitted frame, before another advance can consume it.
    const uint64 started = time::NowTicks();
    do
    {
        if (inoutRenderer.AdvanceReferenceCapture(capture, surface) != Status::Pending ||
            inoutRenderer.GetReferenceCaptureInfo(capture, info) != Status::Ready ||
            time::NowTicks() - started >= TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND)
        {
            return false;
        }
        if (isCompute == true && info.GpuTransportDispatches == 0)
        {
            threading::YieldThread();
        }
    } while (isCompute == true ? info.GpuTransportDispatches == 0 : info.CommittedSamples == 0);
    rhi::SurfaceInfo current;
    if (rhi::GetSurfaceInfo(device, surface, current) != rhi::DeviceStatus::Ready)
    {
        return false;
    }
    const rr::ReferenceCapture stale = capture;
    [[maybe_unused]] const uint64 stop = time::NowTicks();
    if (inoutRenderer.Release(capture) != Status::Ready)
    {
        return false;
    }
    LUDUS_LOG_INFO(LOG_TRIAL,
                   "REF3 cancel_ns={} outstanding_frames={}",
                   time::NowTicks() - stop,
                   current.SubmittedFrames - current.RenderedFrames);

    // Reuse the slot for a small, differently lit scene, then reset to the frozen input.
    rr::ReferenceCaptureDescription changed = first;
    changed.Environment = {1, 1, 1};
    changed.Width = 1;
    changed.Height = 1;
    rr::ReferenceCaptureInfo previous;
    if (IsAccepted(inoutRenderer.BeginReferenceCapture(snapshot, changed, capture)) == false ||
        trial.Finish(capture, changed.TargetSamples, previous) == false ||
        inoutRenderer.AdvanceReferenceCapture(stale, surface) != Status::InvalidHandle ||
        IsAccepted(inoutRenderer.UpdateReferenceCapture(capture, snapshot, first)) == false ||
        inoutRenderer.GetReferenceCaptureInfo(capture, info) != Status::Ready ||
        info.Revision != previous.Revision + 1 || info.CommittedSamples != 0 || info.Complete == true ||
        (info.SceneFingerprintLow == previous.SceneFingerprintLow &&
         info.SceneFingerprintHigh == previous.SceneFingerprintHigh))
    {
        return false;
    }
    trial.LongestAdvance = 0;
    trial.Dispatches = 0;
    trial.LongestTransport = 0;
    if (isCompute == true)
    {
        static_cast<void>(rhi::ArmGpuPassTimings(device));
    }
    if (trial.Finish(capture, first.TargetSamples, initial) == false ||
        inoutRenderer.UpdateReferenceCapture(capture, snapshot, description) != Status::Pending ||
        inoutRenderer.GetReferenceCaptureInfo(capture, info) != Status::Ready || info.Complete == true ||
        info.Revision != initial.Revision || info.CommittedSamples != initial.CommittedSamples ||
        trial.Finish(capture, description.TargetSamples, info) == false || info.Revision != initial.Revision)
    {
        return false;
    }
    // A rejected replacement must leave the completed revision readable. The caller exports it
    // after the trial, for comparison against an uninterrupted World capture.
    rr::ReferenceCaptureDescription excessive = description;
    excessive.Width = OVER_BUDGET_SIDE;
    excessive.Height = OVER_BUDGET_SIDE;
    if (inoutRenderer.UpdateReferenceCapture(capture, snapshot, excessive) != Status::CapacityExceeded ||
        inoutRenderer.GetReferenceCaptureInfo(capture, info) != Status::Ready || info.Complete == false ||
        info.Revision != initial.Revision)
    {
        return false;
    }
    if (info.GpuTransportDispatches != uint64{info.GpuBandCount} * description.TargetSamples)
    {
        return false;
    }
    LUDUS_LOG_INFO(LOG_TRIAL, "REF3 bands={}", info.GpuBandCount);
    LUDUS_LOG_INFO(LOG_TRIAL,
                   "REF3 advance_ns={} dispatches={} transport_ns={}",
                   trial.LongestAdvance,
                   trial.Dispatches,
                   static_cast<uint64>(trial.LongestTransport));
    outCapture = capture;
    return true;
}
} // namespace ludus::trial
