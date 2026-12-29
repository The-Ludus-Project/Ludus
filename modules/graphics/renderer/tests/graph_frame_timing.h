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

/// Milliseconds of the measured frames. Other processes only delay a CPU frame, so the minimum varies least.
struct FrameTime final
{
    foundation::float64 Median = 0;
    foundation::float64 Minimum = 0;
};

template <typename MeasureFrame>
[[nodiscard]] FrameTime MeasureFrames(const MeasureFrame& measureFrame)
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
    return { .Median = milliseconds[TIMING_FRAMES / 2], .Minimum = milliseconds[0] };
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

/// Device time of whole frames, from the device's timestamps. renderFrame renders and waits for one frame.
template <typename RenderFrame>
[[nodiscard]] FrameTime MeasureGpuFrames(rhi::DeviceHandle device, const RenderFrame& renderFrame)
{
    return MeasureFrames([device, &renderFrame] {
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
inline void
ReportFrameTimes(const char* name, rhi::DeviceHandle device, const FrameTime& gpuTime, CpuGraphCapture& inoutCapture)
{
    rhi::DeviceInfo information;
    REQUIRE(rhi::GetDeviceInfo(device, information) == rhi::DeviceStatus::Ready);
    WARN(name << ": adapter=" << information.Adapter.Name.GetData() << " gpu_median_ms=" << gpuTime.Median
              << " gpu_minimum_ms=" << gpuTime.Minimum);
    for (const foundation::uint32 workers : {0U, 3U, 7U})
    {
        foundation::threading::JobSystem jobs;
        if (workers != 0)
        {
            REQUIRE(jobs.Initialize({ .WorkerCount = workers }) == foundation::threading::JobStatus::Ok);
        }
        const FrameTime cpuTime = MeasureFrames([&inoutCapture, &jobs, workers] {
            const foundation::uint64 beginning = foundation::time::NowTicks();
            inoutCapture.Execute(workers == 0 ? nullptr : &jobs);
            return static_cast<foundation::float64>(foundation::time::NowTicks() - beginning) /
                   static_cast<foundation::float64>(foundation::time::NANOSECONDS_PER_MILLISECOND);
        });
        // The calling thread works as well.
        WARN(name << ": cpu_threads=" << workers + 1 << " cpu_median_ms=" << cpuTime.Median
                  << " cpu_minimum_ms=" << cpuTime.Minimum);
    }
}
} // namespace ludus::graphics::renderer::testing
