#include "internal/render_graph_clear_glass.h"

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>

#if defined(LUDUS_RENDERER_CLEAR_GLASS_SHADERS)
#    include "renderer_clear_glass.h"
#    include "renderer_clear_glass_background.h"
#    include "renderer_clear_glass_slots.h"
#endif

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
using Status = rhi::RasterStatus;
namespace
{
struct ClearGlassParameters final
{
    math::Matrix4 ClipToWorldRows;
    math::Matrix4 WorldToClipRows;
    math::Vector4 EyeWorld;
    math::Vector4 TargetSizePixel;
    math::Vector4 Output;
    math::Vector4 ReflectionRadiance;
};
#if defined(LUDUS_RENDERER_CLEAR_GLASS_SHADERS)
namespace glass = ludus::shaders::renderer_clear_glass;
namespace background = ludus::shaders::renderer_clear_glass_background;

bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}
#endif
} // namespace

bool CanRenderClearGlass([[maybe_unused]] rhi::DeviceHandle device) noexcept
{
#if defined(LUDUS_RENDERER_CLEAR_GLASS_SHADERS)
    rhi::DeviceInfo information;
    rhi::RasterCapabilities capabilities;
    return rhi::GetDeviceInfo(device, information) == rhi::DeviceStatus::Ready &&
           (information.Startup.SelectedBackend == rhi::Backend::Metal ||
            information.Startup.SelectedBackend == rhi::Backend::Vulkan) &&
           rhi::GetRasterCapabilities(device, capabilities) == Status::Ready && capabilities.HdrColor == true;
#else
    return false;
#endif
}

ClearGlassTarget::~ClearGlassTarget() noexcept
{
    static_cast<void>(rhi::Destroy(mDevice, mReverseGlass));
    static_cast<void>(rhi::Destroy(mDevice, mGlass));
    static_cast<void>(rhi::Destroy(mDevice, mBackground));
    static_cast<void>(rhi::Destroy(mDevice, mLighting));
    static_cast<void>(rhi::Destroy(mDevice, mLayout));
    static_cast<void>(rhi::Destroy(mDevice, mGlassFragment));
    static_cast<void>(rhi::Destroy(mDevice, mGlassVertex));
    static_cast<void>(rhi::Destroy(mDevice, mBackgroundFragment));
    static_cast<void>(rhi::Destroy(mDevice, mBackgroundVertex));
    static_cast<void>(rhi::Destroy(mDevice, mSampledColor));
    static_cast<void>(rhi::Destroy(mDevice, mColor));
}

Status
ClearGlassTarget::Prepare([[maybe_unused]] rhi::DeviceHandle device,
                          [[maybe_unused]] ClearGlassExtent extent,
                          [[maybe_unused]] rhi::RasterPipelineDescription lighting,
                          [[maybe_unused]] BorrowedView<const rhi::RasterVertexStream> geometryStreams,
                          [[maybe_unused]] BorrowedView<const rhi::RasterVertexAttribute> geometryAttributes) noexcept
{
#if defined(LUDUS_RENDERER_CLEAR_GLASS_SHADERS)
    if (mStatus == Status::NotReady)
    {
        mDevice = device;
        Status status = rhi::CreateRasterShader(device, background::Vertex(), mBackgroundVertex);
        if (IsAccepted(status) == true)
        {
            status = rhi::CreateRasterShader(device, background::Fragment(), mBackgroundFragment);
        }
        if (IsAccepted(status) == true)
        {
            status = rhi::CreateRasterShader(device, glass::Vertex(), mGlassVertex);
        }
        if (IsAccepted(status) == true)
        {
            status = rhi::CreateRasterShader(device, glass::Fragment(), mGlassFragment);
        }
        if (IsAccepted(status) == true)
        {
            status = rhi::CreateBindingLayout(device, glass::Fragment().Bindings, mLayout);
        }
        if (IsAccepted(status) == true)
        {
            status = rhi::CreateTexture(device,
                                        {extent.Width, extent.Height, rhi::RasterFormat::Rgba16Float, true},
                                        {},
                                        mColor);
        }
        if (IsAccepted(status) == true)
        {
            constexpr usize COLOR_CHANNEL_COUNT = 4;
            constexpr usize ATTACHMENT_BYTES_PER_PIXEL = COLOR_CHANNEL_COUNT * sizeof(uint16) + sizeof(float32);
            mAttachmentBytes = uint64{extent.Width} * extent.Height * ATTACHMENT_BYTES_PER_PIXEL;
        }
        mStatus = status;
    }
    if (IsAccepted(mStatus) == false)
    {
        return mStatus;
    }
    if (mHasViewAndPipelines == false)
    {
        const Status resources[]{rhi::GetStatus(device, mBackgroundVertex),
                                 rhi::GetStatus(device, mBackgroundFragment),
                                 rhi::GetStatus(device, mGlassVertex),
                                 rhi::GetStatus(device, mGlassFragment),
                                 rhi::GetStatus(device, mLayout),
                                 rhi::GetStatus(device, mColor)};
        for (const Status status : resources)
        {
            if (status != Status::Ready)
            {
                return mStatus = status;
            }
        }
        Status status = rhi::CreateTextureView(device, mColor, mSampledColor);
        if (IsAccepted(status) == true)
        {
            lighting.Target = rhi::RasterTarget::Rgba16Float;
            status = rhi::CreateRasterPipeline(device, lighting, mLighting);
        }
        if (IsAccepted(status) == true)
        {
            rhi::RasterPipelineDescription description = lighting;
            description.Vertex = mBackgroundVertex;
            description.Fragment = mBackgroundFragment;
            description.Layout = mLayout;
            description.Target = rhi::RasterTarget::Rgba8Unorm;
            status = rhi::CreateRasterPipeline(device, description, mBackground);
            if (IsAccepted(status) == true)
            {
                description.Vertex = mGlassVertex;
                description.Fragment = mGlassFragment;
                description.Streams = geometryStreams;
                description.Attributes = geometryAttributes;
                description.DepthCompare = rhi::RasterDepthCompare::Less;
                status = rhi::CreateRasterPipeline(device, description, mGlass);
            }
            if (IsAccepted(status) == true)
            {
                description.DepthCompare = rhi::RasterDepthCompare::Greater;
                status = rhi::CreateRasterPipeline(device, description, mReverseGlass);
            }
        }
        if (IsAccepted(status) == false)
        {
            return mStatus = status;
        }
        mHasViewAndPipelines = true;
    }
    const Status resources[]{rhi::GetStatus(device, mSampledColor),
                             rhi::GetStatus(device, mLighting),
                             rhi::GetStatus(device, mBackground),
                             rhi::GetStatus(device, mGlass),
                             rhi::GetStatus(device, mReverseGlass)};
    for (const Status status : resources)
    {
        if (status != Status::Ready)
        {
            return mStatus = status;
        }
    }
    return mStatus = Status::Ready;
#else
    return Status::Unsupported;
#endif
}

rhi::TextureHandle ClearGlassTarget::GetColor() const noexcept
{
    return mColor;
}
rhi::RasterPipelineHandle ClearGlassTarget::GetLighting() const noexcept
{
    return mLighting;
}
rhi::RasterPipelineHandle ClearGlassTarget::GetBackground() const noexcept
{
    return mBackground;
}
rhi::RasterPipelineHandle ClearGlassTarget::GetGlass(bool isReverseDepth) const noexcept
{
    return isReverseDepth == true ? mReverseGlass : mGlass;
}
bool ClearGlassTarget::HasFailed() const noexcept
{
    return IsAccepted(mStatus) == false && mStatus != Status::NotReady && mStatus != Status::Unsupported;
}
uint64 ClearGlassTarget::GetAttachmentBytes() const noexcept
{
    return mAttachmentBytes;
}
Status ClearGlassTarget::Bind([[maybe_unused]] rhi::BufferHandle parameters,
                              [[maybe_unused]] rhi::TextureViewHandle opaqueDepth,
                              [[maybe_unused]] rhi::BindingSetHandle& outBindings) const noexcept
{
#if defined(LUDUS_RENDERER_CLEAR_GLASS_SHADERS)
    const rhi::RasterBindingResource resources[]{
        { .Binding = glass::slots::GLASS_VIEW, .Buffer = parameters, .Size = sizeof(ClearGlassParameters) },
        { .Binding = glass::slots::SCENE_COLOR, .Texture = mSampledColor },
        { .Binding = glass::slots::SCENE_DEPTH, .Texture = opaqueDepth },
    };
    return rhi::CreateBindingSet(mDevice, mLayout, resources, outBindings);
#else
    return Status::Unsupported;
#endif
}

Status CreateClearGlassParameters(rhi::DeviceHandle device,
                                  const ViewDescription& camera,
                                  const math::Matrix4& clipToWorld,
                                  ClearGlassExtent extent,
                                  float32 exposure,
                                  uint32 curve,
                                  math::Vector3 reflectionRadiance,
                                  rhi::BufferHandle& outParameters) noexcept
{
    math::Vector3 eyeWorld = camera.CameraPosition;
    if (camera.OrthographicCamera == true &&
        math::TryNormalize(-camera.CameraForward, eyeWorld) != math::MathStatus::Success)
    {
        return Status::InvalidDescription;
    }
    const ClearGlassParameters parameters
    {
        .ClipToWorldRows = math::Transpose(clipToWorld),
        .WorldToClipRows = math::Transpose(camera.WorldToClip),
        .EyeWorld = {eyeWorld.X, eyeWorld.Y, eyeWorld.Z, camera.OrthographicCamera == true ? 1.0F : 0.0F},
        .TargetSizePixel = {static_cast<float32>(extent.Width),
                            static_cast<float32>(extent.Height),
                            camera.Depth == DepthConvention::ReverseZ ? 0.0F : 1.0F,
                            0},
        .Output = {exposure, static_cast<float32>(curve), camera.RasterWaterRipplePhase, 0},
        .ReflectionRadiance = {reflectionRadiance.X, reflectionRadiance.Y, reflectionRadiance.Z, 0},
    };
    return rhi::CreateBuffer(device,
                             {rhi::BufferRole::Uniform, sizeof(parameters)},
                             {reinterpret_cast<const uint8*>(&parameters), sizeof(parameters)},
                             outParameters);
}
} // namespace ludus::graphics::renderer::internal
