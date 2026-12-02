#include "internal/sdr_compositor.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/math/vector.hpp>

#if defined(LUDUS_RENDERER_SDR_COMPOSITE)
#    include "renderer_sdr_composite.h"
#    include "renderer_sdr_composite_slots.h"
#endif

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
using Status = rhi::RasterStatus;

usize SdrCompositor::getTargetIndex(rhi::RasterTarget target) noexcept
{
    switch (target)
    {
        case rhi::RasterTarget::Surface:
            return 0;
        case rhi::RasterTarget::Rgba8Unorm:
            return 1;
        case rhi::RasterTarget::Rgba8Srgb:
            return 2;
        default:
            LUDUS_UNREACHABLE();
    }
}

#if defined(LUDUS_RENDERER_SDR_COMPOSITE)
namespace
{
namespace shader = ludus::shaders::renderer_sdr_composite;

bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}
} // namespace

Status SdrCompositor::prepareProgram(rhi::DeviceHandle device) noexcept
{
    if (mProgram == Status::NotReady)
    {
        Status status = rhi::CreateRasterShader(device, shader::Vertex(), mVertex);
        if (IsAccepted(status) == true)
        {
            status = rhi::CreateRasterShader(device, shader::Fragment(), mFragment);
        }
        if (IsAccepted(status) == true)
        {
            status = rhi::CreateBindingLayout(device, shader::Fragment().Bindings, mLayout);
        }
        mProgram = IsAccepted(status) == true ? Status::Pending : status;
    }
    if (mProgram == Status::Pending)
    {
        Status status = rhi::GetStatus(device, mVertex);
        if (status == Status::Ready)
        {
            status = rhi::GetStatus(device, mFragment);
        }
        if (status == Status::Ready)
        {
            status = rhi::GetStatus(device, mLayout);
        }
        mProgram = status;
    }
    const Status result = mProgram;
    if (IsAccepted(result) == false)
    {
        Reset(device);
    }
    return result;
}
#endif

Status SdrCompositor::Prepare([[maybe_unused]] rhi::DeviceHandle device,
                              [[maybe_unused]] rhi::RasterTarget target) noexcept
{
#if defined(LUDUS_RENDERER_SDR_COMPOSITE)
    const Status program = prepareProgram(device);
    if (program != Status::Ready)
    {
        return program;
    }
    Pipeline& pipeline = mPipelines[getTargetIndex(target)];
    if (pipeline.Status == Status::NotReady)
    {
        const rhi::RasterVertexStream streams[]{{sizeof(math::Vector4), false}};
        const rhi::RasterVertexAttribute attributes[]{
            {shader::locations::INPUT_POSITION_UV_CLIP, 0, 0, rhi::RasterVertexFormat::Float4}};
        rhi::RasterPipelineDescription description{mVertex, mFragment, mLayout, streams, attributes};
        description.Target = target;
        pipeline.Status = rhi::CreateRasterPipeline(device, description, pipeline.Handle);
    }
    else if (pipeline.Status == Status::Pending)
    {
        pipeline.Status = rhi::GetStatus(device, pipeline.Handle);
    }
    const Status result = pipeline.Status;
    if (IsAccepted(result) == false)
    {
        static_cast<void>(rhi::Destroy(device, pipeline.Handle));
        pipeline = {};
    }
    return result;
#else
    return Status::Unsupported;
#endif
}

rhi::RasterPipelineHandle SdrCompositor::GetPipeline(rhi::RasterTarget target) const noexcept
{
    return mPipelines[getTargetIndex(target)].Handle;
}

Status SdrCompositor::Bind([[maybe_unused]] rhi::DeviceHandle device,
                           [[maybe_unused]] rhi::TextureViewHandle texture,
                           [[maybe_unused]] rhi::SamplerHandle sampler,
                           [[maybe_unused]] rhi::BufferHandle parameters,
                           [[maybe_unused]] rhi::BindingSetHandle& outBindings) const noexcept
{
#if defined(LUDUS_RENDERER_SDR_COMPOSITE)
    const rhi::RasterBindingResource resources[]{
        { .Binding = shader::slots::PARAMETERS, .Buffer = parameters, .Size = sizeof(math::Vector4) },
        { .Binding = shader::slots::IMAGE, .Texture = texture },
        { .Binding = shader::slots::IMAGE_SAMPLER, .Sampler = sampler },
    };
    return rhi::CreateBindingSet(device, mLayout, resources, outBindings);
#else
    return Status::Unsupported;
#endif
}

void SdrCompositor::Reset(rhi::DeviceHandle device) noexcept
{
    for (Pipeline& pipeline : mPipelines)
    {
        static_cast<void>(rhi::Destroy(device, pipeline.Handle));
    }
    static_cast<void>(rhi::Destroy(device, mLayout));
    static_cast<void>(rhi::Destroy(device, mFragment));
    static_cast<void>(rhi::Destroy(device, mVertex));
    *this = {};
}
} // namespace ludus::graphics::renderer::internal
