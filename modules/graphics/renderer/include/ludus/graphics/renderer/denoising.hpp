#pragma once

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/raster.h>

/// @file
/// Standalone single-buffer OIDN RT HDR reconstruction on a frozen scene-linear RGB image.
/// OIDN headers remain private to Renderer; see docs/development/render-graph-authoring.md.
namespace ludus::graphics::renderer
{
/// Admitted OIDN RT HDR scratch target passed to maxMemoryMB, in bytes (256 MiB).
/// Upstream OIDN treats this as a scratch target rather than a hard allocation ceiling, and its
/// internal allocations are outside RHI storage accounting.
inline constexpr foundation::uint64 LINEAR_DENOISE_SCRATCH_TARGET_BYTES =
    foundation::uint64{256} * foundation::uint64{1024} * foundation::uint64{1024};

/// Progress of an asynchronous single-buffer OIDN reconstruction job.
enum class LinearDenoisePhase : foundation::uint8
{
    Idle,      ///< Nothing started, or released.
    Preparing, ///< OIDN device, shared Metal buffer and RT filter are initializing asynchronously.
    Executing, ///< Filter dispatch was submitted and GPU readback is in flight.
    Complete,  ///< Filtered scene-linear RGB output is ready in GetOutput.
    Failed,    ///< Validation, preparation, submission or readback failed; see GetStatus.
};

/// Separate timing and memory measurements recorded for one single-buffer OIDN run.
struct LinearDenoiseMetrics final
{
    /// Wall time spent uploading the input buffer and preparing the OIDN RT filter, in nanoseconds.
    foundation::uint64 PrepareNanoseconds = 0;
    /// Wall time spent executing the filter dispatch and completing GPU readback, in nanoseconds.
    foundation::uint64 ExecuteNanoseconds = 0;
    /// RHI storage buffer bytes allocated on the device for the private filter buffer.
    foundation::uint64 DeviceBufferBytes = 0;
    /// Host-side working buffer bytes owned for the filtered linear RGB output.
    foundation::uint64 HostOutputBytes = 0;
    /// Upstream OIDN maxMemoryMB scratch target requested for the filter, in bytes.
    foundation::uint64 FilterScratchTargetBytes = 0;
};

/// Replay one frozen scene-linear float32 RGB buffer through the admitted OIDN RT HDR GPU filter
/// without mutating the caller's source pixels.
///
/// Uses the renderer's private GpuDenoiser (Intel Open Image Denoise 2.5.1 RT filter with hdr=true
/// on Apple silicon Metal when built with LUDUS_ENABLE_OIDN). Never falls back to CPU filtering and
/// never alters the caller's input bytes. Filtered output is a reconstruction result, never reference
/// transport evidence. Owner thread only, between frames; call Release before destroying device.
class LinearDenoiser final
{
public:
    LinearDenoiser() noexcept;                                 ///< Construct an idle denoiser job.
    ~LinearDenoiser() noexcept;                                ///< Release owned GPU and host resources.
    LinearDenoiser(const LinearDenoiser&) = delete;            ///< Ownership is noncopyable.
    LinearDenoiser& operator=(const LinearDenoiser&) = delete; ///< Ownership is nonassignable.

    /// Validate arguments, copy linearPixels into a private device storage buffer, and begin
    /// asynchronous OIDN RT HDR filter preparation. Any earlier run is released first.
    /// @param device Ready RHI device without an open frame.
    /// @param surface Surface on device used to submit the single-pass ordered graph.
    /// @param linearPixels Borrowed Width * Height scene-linear RGB pixels in top-left row order.
    /// Copied during Start and never modified; caller storage need only outlive Start.
    /// @param width Image width in pixels; must be positive.
    /// @param height Image height in pixels; must be positive.
    /// @param quality Admitted OIDN processing quality (Fast, Balanced or High).
    /// @return Ready or Pending when accepted; Unsupported when OIDN or Metal device support is
    /// unavailable; InvalidDescription for zero extent, pixel-count mismatch or invalid quality; or
    /// the RHI failure status. Any failure leaves GetPhase() == Failed and GetStatus() set.
    [[nodiscard]] rhi::RasterStatus Start(rhi::DeviceHandle device,
                                          rhi::SurfaceHandle surface,
                                          foundation::BorrowedView<const foundation::math::Vector3> linearPixels,
                                          foundation::uint32 width,
                                          foundation::uint32 height,
                                          content::render_graph_format::ProcessingQuality quality) noexcept;

    /// Advance asynchronous filter preparation, submit the filter pass once ready, or poll GPU
    /// readback completion without blocking.
    /// @return Resulting phase after advancing one step.
    LinearDenoisePhase Service() noexcept;

    /// Cancel outstanding work and release GPU and host buffers. Idempotent.
    void Release() noexcept;

    /// Current job phase.
    [[nodiscard]] LinearDenoisePhase GetPhase() const noexcept;
    /// Status of the latest Start or Service transition; Ready on success or while Idle.
    [[nodiscard]] rhi::RasterStatus GetStatus() const noexcept;
    /// Image width in pixels; zero while Idle.
    [[nodiscard]] foundation::uint32 GetWidth() const noexcept;
    /// Image height in pixels; zero while Idle.
    [[nodiscard]] foundation::uint32 GetHeight() const noexcept;
    /// Borrow the filtered scene-linear RGB pixels in top-left row order while Complete; empty otherwise.
    [[nodiscard]] foundation::BorrowedView<const foundation::math::Vector3> GetOutput() const noexcept;
    /// Separate preparation/execution timings and device/host/scratch memory measurements.
    [[nodiscard]] LinearDenoiseMetrics GetMetrics() const noexcept;

private:
    struct State;
    foundation::core::UniquePtr<State> mState;
};
} // namespace ludus::graphics::renderer
