#include <ludus/graphics/renderer/denoising.hpp>

#include "internal/gpu_denoiser.h"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <new>

// Thanks to Intel and the RenderKit contributors for the Open Image Denoise API
// (https://www.openimagedenoise.org/documentation.html). This standalone replay
// path reuses GpuDenoiser's RT HDR Metal filter on a private copy of frozen linear
// radiance so the caller's source bytes stay immutable and timings/memory stay isolated.
namespace ludus::graphics::renderer
{
namespace
{
namespace format = content::render_graph_format;
namespace math = foundation::math;
namespace time = foundation::time;
using foundation::Array;
using foundation::BorrowedView;
using foundation::float32;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;
using Status = rhi::RasterStatus;
} // namespace

struct LinearDenoiser::State final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    rhi::BufferHandle Buffer{};
    rhi::ReadbackTicket Readback{};
    internal::GpuDenoiser Denoiser;
    Array<math::Vector3> Output;
    LinearDenoiseMetrics Metrics{};
    LinearDenoisePhase Phase = LinearDenoisePhase::Idle;
    Status LastStatus = Status::Ready;
    uint32 Width = 0;
    uint32 Height = 0;
    uint32 Quality = 0;
    usize BufferBytes = 0;
    uint64 PrepareStartTicks = 0;
    uint64 ExecuteStartTicks = 0;
    bool HasBuffer = false;
    bool HasReadback = false;

    void ReleaseGpuResources() noexcept
    {
        Denoiser.Reset();
        if (HasReadback == true)
        {
            static_cast<void>(rhi::Release(Device, Readback));
            Readback = {};
            HasReadback = false;
        }
        if (HasBuffer == true)
        {
            static_cast<void>(rhi::Destroy(Device, Buffer));
            Buffer = {};
            HasBuffer = false;
        }
    }

    void Fail(Status status) noexcept
    {
        ReleaseGpuResources();
        Output.Clear();
        Phase = LinearDenoisePhase::Failed;
        LastStatus = status;
    }

    void ResetAll() noexcept
    {
        ReleaseGpuResources();
        Output.Clear();
        Device = {};
        Surface = {};
        Metrics = {};
        Phase = LinearDenoisePhase::Idle;
        LastStatus = Status::Ready;
        Width = 0;
        Height = 0;
        Quality = 0;
        BufferBytes = 0;
        PrepareStartTicks = 0;
        ExecuteStartTicks = 0;
    }

    [[nodiscard]] Status SubmitFilter() noexcept
    {
        ExecuteStartTicks = time::NowTicks();
        rhi::OrderedGraph graph;
        Status status = rhi::CreateOrderedGraph(Device, graph);
        if (status != Status::Ready)
        {
            return status;
        }
        rhi::GraphVersion inputVersion;
        rhi::GraphVersion outputVersion;
        status = rhi::ImportGraphBuffer(Device, graph, Buffer, inputVersion);
        if (status == Status::Ready)
        {
            status = rhi::NextGraphVersion(Device, graph, inputVersion, outputVersion);
        }
        const rhi::GraphUse use{outputVersion,
                                rhi::GraphAccessMode::StorageReadWrite,
                                0,
                                BufferBytes,
                                rhi::RasterVisibility::Compute};
        const rhi::ComputeDispatch dispatch = Denoiser.GetDispatch();
        rhi::GraphPassDescription pass;
        pass.Name = "OIDN linear reconstruction";
        pass.Dispatch = &dispatch;
        pass.Uses = &use;
        pass.UseCount = 1;
        if (status == Status::Ready)
        {
            status = rhi::AddGraphPass(Device, graph, pass);
        }
        if (status == Status::Ready)
        {
            status = rhi::AddGraphRoot(Device, graph, outputVersion, rhi::GraphRoot::Readback);
        }
        rhi::GraphReport report;
        if (status == Status::Ready)
        {
            status = rhi::CompileOrderedGraph(Device, graph, report);
        }
        if (status != Status::Ready)
        {
            static_cast<void>(rhi::DiscardOrderedGraph(Device, graph));
            return status;
        }
        // The compiled graph and its submission retain the native filter and shared buffer.
        Denoiser.Reset();
        rhi::SubmissionToken completion;
        status = rhi::ExecuteOrderedGraph(Device, Surface, graph, completion);
        if (status != Status::Ready)
        {
            return status;
        }
        status = rhi::RequestBufferReadback(Device, Buffer, 0, BufferBytes, Readback);
        if (status != Status::Pending && status != Status::Ready)
        {
            return status;
        }
        HasReadback = true;
        Phase = LinearDenoisePhase::Executing;
        LastStatus = status;
        return Status::Ready;
    }

    void CompleteReadback() noexcept
    {
        const usize pixelCount = usize{Width} * usize{Height};
        Array<math::Vector4> readbackPixels;
        if (readbackPixels.TryResize(pixelCount) == false)
        {
            Fail(Status::OutOfMemory);
            return;
        }
        const Status copyStatus =
            rhi::CopyReadback(Device, Readback, reinterpret_cast<uint8*>(readbackPixels.GetData()), BufferBytes);
        if (copyStatus != Status::Ready)
        {
            Fail(copyStatus);
            return;
        }
        if (Output.TryResize(pixelCount) == false)
        {
            Fail(Status::OutOfMemory);
            return;
        }
        for (usize index = 0; index < pixelCount; ++index)
        {
            Output[index] = {readbackPixels[index].X, readbackPixels[index].Y, readbackPixels[index].Z};
        }
        const uint64 nowTicks = time::NowTicks();
        Metrics.ExecuteNanoseconds = nowTicks >= ExecuteStartTicks ? nowTicks - ExecuteStartTicks : 0;
        Metrics.HostOutputBytes = static_cast<uint64>(pixelCount) * sizeof(math::Vector3);
        Metrics.FilterScratchTargetBytes = LINEAR_DENOISE_SCRATCH_TARGET_BYTES;
        ReleaseGpuResources();
        Phase = LinearDenoisePhase::Complete;
        LastStatus = Status::Ready;
    }
};

LinearDenoiser::LinearDenoiser() noexcept = default;

LinearDenoiser::~LinearDenoiser() noexcept
{
    Release();
}

Status LinearDenoiser::Start(rhi::DeviceHandle device,
                             rhi::SurfaceHandle surface,
                             BorrowedView<const math::Vector3> linearPixels,
                             uint32 width,
                             uint32 height,
                             format::ProcessingQuality quality) noexcept
{
    if (mState.Get() == nullptr)
    {
        mState.Reset(new (std::nothrow) State);
        if (mState.Get() == nullptr)
        {
            return Status::OutOfMemory;
        }
    }
    mState->ResetAll();

    const uint32 qualityValue = static_cast<uint32>(quality);
    usize pixelCount = 0;
    usize bufferBytes = 0;
    if (width == 0 || height == 0 || qualityValue == 0 ||
        qualityValue > static_cast<uint32>(format::ProcessingQuality::High) ||
        foundation::TryMultiply(usize{width}, usize{height}, pixelCount) == false ||
        linearPixels.GetSize() != pixelCount ||
        foundation::TryMultiply(pixelCount, sizeof(math::Vector4), bufferBytes) == false)
    {
        mState->Fail(Status::InvalidDescription);
        return Status::InvalidDescription;
    }
    if (internal::IsGpuDenoisingAvailable() == false)
    {
        mState->Fail(Status::Unsupported);
        return Status::Unsupported;
    }

    mState->Device = device;
    mState->Surface = surface;
    mState->Width = width;
    mState->Height = height;
    mState->Quality = qualityValue;
    mState->BufferBytes = bufferBytes;
    mState->PrepareStartTicks = time::NowTicks();

    Array<math::Vector4> uploadPixels;
    if (uploadPixels.TryResize(pixelCount) == false)
    {
        mState->Fail(Status::OutOfMemory);
        return Status::OutOfMemory;
    }
    for (usize index = 0; index < pixelCount; ++index)
    {
        const math::Vector3& pixel = linearPixels[index];
        uploadPixels[index] = {pixel.X, pixel.Y, pixel.Z, 1.0F};
    }

    const Status createStatus = rhi::CreateBuffer(device,
                                                  {rhi::BufferRole::Storage, bufferBytes},
                                                  {reinterpret_cast<const uint8*>(uploadPixels.GetData()), bufferBytes},
                                                  mState->Buffer);
    if (createStatus != Status::Ready)
    {
        mState->Fail(createStatus);
        return createStatus;
    }
    mState->HasBuffer = true;
    mState->Metrics.DeviceBufferBytes = static_cast<uint64>(bufferBytes);
    mState->Metrics.FilterScratchTargetBytes = LINEAR_DENOISE_SCRATCH_TARGET_BYTES;

    const Status prepareStatus = mState->Denoiser.Prepare(device, mState->Buffer, width, height, qualityValue);
    if (prepareStatus == Status::Pending)
    {
        mState->Phase = LinearDenoisePhase::Preparing;
        mState->LastStatus = Status::Pending;
        return Status::Pending;
    }
    if (prepareStatus != Status::Ready)
    {
        mState->Fail(prepareStatus);
        return prepareStatus;
    }
    const uint64 nowTicks = time::NowTicks();
    mState->Metrics.PrepareNanoseconds =
        nowTicks >= mState->PrepareStartTicks ? nowTicks - mState->PrepareStartTicks : 0;
    const Status submitStatus = mState->SubmitFilter();
    if (submitStatus != Status::Ready)
    {
        mState->Fail(submitStatus);
        return submitStatus;
    }
    return Status::Pending;
}

LinearDenoisePhase LinearDenoiser::Service() noexcept
{
    if (mState.Get() == nullptr)
    {
        return LinearDenoisePhase::Idle;
    }
    if (mState->Phase == LinearDenoisePhase::Preparing)
    {
        const Status prepareStatus =
            mState->Denoiser.Prepare(mState->Device, mState->Buffer, mState->Width, mState->Height, mState->Quality);
        if (prepareStatus == Status::Pending)
        {
            return LinearDenoisePhase::Preparing;
        }
        if (prepareStatus != Status::Ready)
        {
            mState->Fail(prepareStatus);
            return LinearDenoisePhase::Failed;
        }
        const uint64 nowTicks = time::NowTicks();
        mState->Metrics.PrepareNanoseconds =
            nowTicks >= mState->PrepareStartTicks ? nowTicks - mState->PrepareStartTicks : 0;
        const Status submitStatus = mState->SubmitFilter();
        if (submitStatus != Status::Ready)
        {
            mState->Fail(submitStatus);
            return LinearDenoisePhase::Failed;
        }
        return mState->Phase;
    }
    if (mState->Phase == LinearDenoisePhase::Executing)
    {
        static_cast<void>(rhi::PollLifetime(mState->Device));
        const Status readbackStatus = rhi::GetStatus(mState->Device, mState->Readback);
        if (readbackStatus == Status::Pending)
        {
            return LinearDenoisePhase::Executing;
        }
        if (readbackStatus != Status::Ready)
        {
            mState->Fail(readbackStatus);
            return LinearDenoisePhase::Failed;
        }
        mState->CompleteReadback();
        return mState->Phase;
    }
    return mState->Phase;
}

void LinearDenoiser::Release() noexcept
{
    if (mState.Get() != nullptr)
    {
        mState->ResetAll();
    }
}

LinearDenoisePhase LinearDenoiser::GetPhase() const noexcept
{
    return mState.Get() != nullptr ? mState->Phase : LinearDenoisePhase::Idle;
}

Status LinearDenoiser::GetStatus() const noexcept
{
    return mState.Get() != nullptr ? mState->LastStatus : Status::Ready;
}

uint32 LinearDenoiser::GetWidth() const noexcept
{
    return mState.Get() != nullptr ? mState->Width : 0;
}

uint32 LinearDenoiser::GetHeight() const noexcept
{
    return mState.Get() != nullptr ? mState->Height : 0;
}

BorrowedView<const math::Vector3> LinearDenoiser::GetOutput() const noexcept
{
    if (mState.Get() == nullptr || mState->Phase != LinearDenoisePhase::Complete)
    {
        return {};
    }
    return {mState->Output.GetData(), mState->Output.GetSize()};
}

LinearDenoiseMetrics LinearDenoiser::GetMetrics() const noexcept
{
    return mState.Get() != nullptr ? mState->Metrics : LinearDenoiseMetrics{};
}
} // namespace ludus::graphics::renderer
