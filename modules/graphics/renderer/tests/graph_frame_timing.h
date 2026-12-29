#pragma once

// Times one graph on the CPU executor and on the device with the same scene, view and settings. The timing cases are
// hidden: run them by name in an optimized build on an idle machine (docs/modules/graphics/render-graph-cpu.md).
// Test-only.

#include "cpu_graph_capture.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/jobs.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/measurement.h>

#include <catch2/catch_test_macros.hpp>

namespace ludus::graphics::renderer::testing
{
/// Frames that fill caches and pools before the measured ones.
inline constexpr foundation::usize TIMING_WARM_UP_FRAMES = 3;
inline constexpr foundation::usize TIMING_FRAMES = 15;

/// Median of the measured frames.
template <typename MeasureFrame>
[[nodiscard]] foundation::float64 MeasureMedian(const MeasureFrame& measureFrame)
{
    foundation::StaticArray<foundation::float64, TIMING_FRAMES> milliseconds{};
    for (foundation::usize frame = 0; frame < TIMING_WARM_UP_FRAMES; ++frame)
    {
        static_cast<void>(measureFrame());
    }
    for (foundation::usize frame = 0; frame < TIMING_FRAMES; ++frame)
    {
        const foundation::float64 duration = measureFrame();
        // Insert in ascending order.
        foundation::usize position = frame;
        for (; position > 0 && milliseconds[position - 1] > duration; --position)
        {
            milliseconds[position] = milliseconds[position - 1];
        }
        milliseconds[position] = duration;
    }
    return milliseconds[TIMING_FRAMES / 2];
}

/// Poll a submission without yielding the measured clock to a long sleep.
inline void WaitForSubmission(rhi::DeviceHandle device, rhi::SubmissionToken completion)
{
    constexpr foundation::uint32 POLL_ATTEMPTS = 60000;
    rhi::RasterStatus status = rhi::GetStatus(device, completion);
    for (foundation::uint32 attempt = 0; attempt < POLL_ATTEMPTS && status == rhi::RasterStatus::Pending; ++attempt)
    {
        foundation::threading::SleepFor(foundation::time::Milliseconds(1));
        status = rhi::GetStatus(device, completion);
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
}

/// Median device time of whole frames, from the device's timestamps. renderFrame renders and waits for one frame.
template <typename RenderFrame>
[[nodiscard]] foundation::float64 MeasureGpuFrames(rhi::DeviceHandle device, const RenderFrame& renderFrame)
{
    return MeasureMedian([device, &renderFrame] {
        const rhi::RasterStatus armed = rhi::ArmGpuTiming(device);
        if (armed == rhi::RasterStatus::Unsupported)
        {
            SKIP("[capability-unavailable:timestamp-queries] This device has no frame timestamps");
        }
        REQUIRE(armed == rhi::RasterStatus::Ready);
        renderFrame();
        rhi::GpuTiming timing;
        REQUIRE(rhi::GetGpuTiming(device, timing) == rhi::RasterStatus::Ready);
        REQUIRE(timing.State == rhi::GpuTimingState::Available);
        return timing.DurationNanoseconds /
               static_cast<foundation::float64>(foundation::time::NANOSECONDS_PER_MILLISECOND);
    });
}

/// Measure a prepared capture with several worker counts and print one table row per count.
inline void ReportFrameTimes(const char* name,
                             rhi::DeviceHandle device,
                             foundation::float64 gpuMilliseconds,
                             CpuGraphCapture& inoutCapture)
{
    rhi::DeviceInfo information;
    REQUIRE(rhi::GetDeviceInfo(device, information) == rhi::DeviceStatus::Ready);
    WARN(name << ": adapter=" << information.Adapter.Name.GetData() << " gpu_milliseconds=" << gpuMilliseconds);
    for (const foundation::uint32 workers : {0U, 3U, 7U})
    {
        foundation::threading::JobSystem jobs;
        if (workers != 0)
        {
            REQUIRE(jobs.Initialize({ .WorkerCount = workers }) == foundation::threading::JobStatus::Ok);
        }
        const foundation::float64 cpuMilliseconds = MeasureMedian([&inoutCapture, &jobs, workers] {
            const foundation::uint64 beginning = foundation::time::NowTicks();
            inoutCapture.Execute(workers == 0 ? nullptr : &jobs);
            return static_cast<foundation::float64>(foundation::time::NowTicks() - beginning) /
                   static_cast<foundation::float64>(foundation::time::NANOSECONDS_PER_MILLISECOND);
        });
        // The calling thread works as well.
        WARN(name << ": cpu_threads=" << workers + 1 << " cpu_milliseconds=" << cpuMilliseconds);
    }
}
} // namespace ludus::graphics::renderer::testing
