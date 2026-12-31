#include "internal/render_graph_screen_space_gi.h"

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/graphics/renderer/deferred_layout.h>

#if defined(LUDUS_RENDERER_SCREEN_SPACE_GI)
#    include <ludus/graphics/rhi/device.h>

#    include "renderer_dynamic_diffuse_composite.h"
#    include "renderer_dynamic_diffuse_composite_slots.h"
#    include "renderer_screen_space_gi_composite.h"
#    include "renderer_screen_space_gi_composite_slots.h"
#    include "renderer_screen_space_gi_resolve.h"
#    include "renderer_screen_space_gi_trace.h"
#    include "renderer_screen_space_gi_trace_slots.h"
#endif

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
using Status = rhi::RasterStatus;

namespace
{
#if defined(LUDUS_RENDERER_SCREEN_SPACE_GI)
constexpr uint32 HALF_RESOLUTION_DIVISOR = 2;
#endif
constexpr usize RGBA_CHANNELS = 4;
constexpr uint64 ATTACHMENT_BYTES_PER_PIXEL = RGBA_CHANNELS * sizeof(uint16) + sizeof(float32);
constexpr uint32 FULLSCREEN_INDEX_COUNT = 6;
constexpr uint32 FULLSCREEN_VERTEX_COUNT = 4;
constexpr usize RESOLVE_COLOR_COUNT = 2;

struct ScreenSpaceGiParameters final
{
    math::Matrix4 ClipToWorldRows;
    math::Matrix4 WorldToClipRows;
    math::Vector4 ExtentPixel;
    math::Vector4 Display;
};
static_assert(sizeof(ScreenSpaceGiParameters) == (2 * DEFERRED_VIEW_ROWS + 2) * sizeof(math::Vector4));

bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}
} // namespace

RenderGraphScreenSpaceGi::~RenderGraphScreenSpaceGi() noexcept
{
    for (Attachment& attachment : mAttachments)
    {
        static_cast<void>(rhi::Destroy(mDevice, attachment.Color));
        static_cast<void>(rhi::Destroy(mDevice, attachment.Sampled));
        static_cast<void>(rhi::Destroy(mDevice, attachment.Texture));
    }
    for (Program& program : mPrograms)
    {
        static_cast<void>(rhi::Destroy(mDevice, program.Pipeline));
        static_cast<void>(rhi::Destroy(mDevice, program.Layout));
        static_cast<void>(rhi::Destroy(mDevice, program.Shader));
    }
}

Status RenderGraphScreenSpaceGi::Prepare([[maybe_unused]] rhi::DeviceHandle device,
                                         [[maybe_unused]] rhi::RasterShaderHandle vertex,
                                         [[maybe_unused]] ScreenSpaceGiExtent extent,
                                         [[maybe_unused]] ScreenSpaceDiffuse mode) noexcept
{
#if defined(LUDUS_RENDERER_SCREEN_SPACE_GI)
    if (mSetup == Status::NotReady)
    {
        rhi::DeviceInfo information;
        rhi::RasterCapabilities capabilities;
        if (rhi::GetDeviceInfo(device, information) != rhi::DeviceStatus::Ready ||
            (information.Startup.SelectedBackend != rhi::Backend::Metal &&
             information.Startup.SelectedBackend != rhi::Backend::Vulkan) ||
            rhi::GetRasterCapabilities(device, capabilities) != Status::Ready || capabilities.HdrColor == false)
        {
            return mSetup = Status::Unsupported;
        }
        mDevice = device;
        mIsDynamic = mode == ScreenSpaceDiffuse::DynamicProbes;
        constexpr uint64 DEFERRED_GI_SCOPE_OFFSET = 16;
        constexpr uint64 FIRST_SCOPE = content::render_graph_format::MAX_PASSES + DEFERRED_GI_SCOPE_OFFSET;
        constexpr char RESOLVE_NAME[] = "Deferred/GI Resolve";
        constexpr char TRACE_NAME[] = "Deferred/GI Trace";
        constexpr char COMPOSITE_NAME[] = "Deferred/GI Composite";
        if (rhi::MakeGpuScope(FIRST_SCOPE, {RESOLVE_NAME, sizeof(RESOLVE_NAME) - 1}, mPrograms[Resolve].Scope) ==
                false ||
            rhi::MakeGpuScope(FIRST_SCOPE + 1, {TRACE_NAME, sizeof(TRACE_NAME) - 1}, mPrograms[Trace].Scope) == false ||
            rhi::MakeGpuScope(FIRST_SCOPE + 2,
                              {COMPOSITE_NAME, sizeof(COMPOSITE_NAME) - 1},
                              mPrograms[Composite].Scope) == false)
        {
            return mSetup = Status::InvalidDescription;
        }
        const StaticArray<rhi::RasterShaderDescription, StageCount> descriptions{
            {shaders::renderer_screen_space_gi_resolve::Fragment(),
             shaders::renderer_screen_space_gi_trace::Fragment(),
             mIsDynamic == true ? shaders::renderer_dynamic_diffuse_composite::Fragment()
                                : shaders::renderer_screen_space_gi_composite::Fragment()}};
        mSetup = Status::Ready;
        for (usize stage = 0; stage < StageCount && IsAccepted(mSetup) == true; ++stage)
        {
            Program& program = mPrograms[stage];
            program.Bindings = descriptions[stage].Bindings;
            mSetup = rhi::CreateRasterShader(device, descriptions[stage], program.Shader);
            if (IsAccepted(mSetup) == true)
            {
                mSetup = rhi::CreateBindingLayout(device, program.Bindings, program.Layout);
            }
        }
    }
    if (IsAccepted(mSetup) == false)
    {
        return mSetup;
    }
    if (mHasPipelines == false)
    {
        constexpr rhi::RasterVertexStream STREAM{sizeof(math::Vector4), false};
        constexpr rhi::RasterVertexAttribute ATTRIBUTE{0, 0, 0, rhi::RasterVertexFormat::Float4};
        constexpr StaticArray<rhi::RasterFormat, RESOLVE_COLOR_COUNT> HDR_FORMATS{
            {rhi::RasterFormat::Rgba16Float, rhi::RasterFormat::Rgba16Float}};
        for (usize stage = 0; stage < StageCount; ++stage)
        {
            const Program& program = mPrograms[stage];
            for (Status status : {rhi::GetStatus(device, program.Shader), rhi::GetStatus(device, program.Layout)})
            {
                if (status != Status::Ready)
                {
                    return status;
                }
            }
        }
        for (usize stage = 0; stage < StageCount; ++stage)
        {
            Program& program = mPrograms[stage];
            rhi::RasterPipelineDescription description{vertex,
                                                       program.Shader,
                                                       program.Layout,
                                                       {&STREAM, 1},
                                                       {&ATTRIBUTE, 1}};
            description.Target = stage == Composite ? rhi::RasterTarget::Rgba8Unorm : rhi::RasterTarget::Rgba16Float;
            if (stage != Composite)
            {
                description.ColorFormats = {HDR_FORMATS.GetData(), stage == Resolve ? RESOLVE_COLOR_COUNT : 1};
            }
            description.Depth = stage == Composite;
            description.DepthCompare = rhi::RasterDepthCompare::Always;
            const Status status = rhi::CreateRasterPipeline(device, description, program.Pipeline);
            if (IsAccepted(status) == false)
            {
                return mSetup = status;
            }
        }
        mHasPipelines = true;
    }
    for (const Program& program : mPrograms)
    {
        const Status status = rhi::GetStatus(device, program.Pipeline);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    const bool isHalf = mode == ScreenSpaceDiffuse::Half;
    const uint32 divisor = isHalf == true ? HALF_RESOLUTION_DIVISOR : 1;
    Status status = prepareAttachment(mAttachments[Radiance], extent);
    if (status == Status::Ready)
    {
        status = prepareAttachment(mAttachments[Sender], extent);
    }
    if (status == Status::Ready && mIsDynamic == false)
    {
        status = prepareAttachment(mAttachments[isHalf == true ? HalfTrace : FullTrace],
                                   {
                                       .Width = (extent.Width - 1) / divisor + 1,
                                       .Height = (extent.Height - 1) / divisor + 1,
                                   });
    }
    return status;
#else
    return Status::Unsupported;
#endif
}

Status RenderGraphScreenSpaceGi::prepareAttachment(Attachment& inoutAttachment, ScreenSpaceGiExtent extent) noexcept
{
    if (rhi::IsNull(inoutAttachment.Texture) == true)
    {
        const Status status = rhi::CreateTexture(mDevice,
                                                 {extent.Width, extent.Height, rhi::RasterFormat::Rgba16Float, true},
                                                 {},
                                                 inoutAttachment.Texture);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        inoutAttachment.Bytes = uint64{extent.Width} * extent.Height * ATTACHMENT_BYTES_PER_PIXEL;
    }
    const Status texture = rhi::GetStatus(mDevice, inoutAttachment.Texture);
    if (texture != Status::Ready)
    {
        return texture;
    }
    if (inoutAttachment.HasViews == false)
    {
        Status status = rhi::CreateTextureView(mDevice, inoutAttachment.Texture, inoutAttachment.Sampled);
        if (IsAccepted(status) == true)
        {
            status =
                rhi::CreateTextureView(mDevice, inoutAttachment.Texture, { .Attachment = true }, inoutAttachment.Color);
        }
        if (IsAccepted(status) == false)
        {
            static_cast<void>(rhi::Destroy(mDevice, inoutAttachment.Sampled));
            return status;
        }
        inoutAttachment.HasViews = true;
    }
    const Status sampled = rhi::GetStatus(mDevice, inoutAttachment.Sampled);
    return sampled == Status::Ready ? rhi::GetStatus(mDevice, inoutAttachment.Color) : sampled;
}

bool RenderGraphScreenSpaceGi::HasFailed() const noexcept
{
    return IsAccepted(mSetup) == false && mSetup != Status::NotReady && mSetup != Status::Unsupported;
}
uint64 RenderGraphScreenSpaceGi::GetAttachmentBytes() const noexcept
{
    uint64 bytes = 0;
    for (const Attachment& attachment : mAttachments)
    {
        bytes += attachment.Bytes;
    }
    return bytes;
}

RenderGraphScreenSpaceGiView::~RenderGraphScreenSpaceGiView() noexcept
{
    if (mTargetsOrNull != nullptr)
    {
        for (rhi::BindingSetHandle binding : mBindings)
        {
            static_cast<void>(rhi::Destroy(mTargetsOrNull->mDevice, binding));
        }
        static_cast<void>(rhi::Destroy(mTargetsOrNull->mDevice, mParameters));
    }
}

Status RenderGraphScreenSpaceGiView::Prepare([[maybe_unused]] const RenderGraphScreenSpaceGi& resources,
                                             [[maybe_unused]] const ViewDescription& camera,
                                             [[maybe_unused]] const Inputs& inputs) noexcept
{
#if defined(LUDUS_RENDERER_SCREEN_SPACE_GI)
    namespace trace = shaders::renderer_screen_space_gi_trace::slots;
    namespace composite = shaders::renderer_screen_space_gi_composite::slots;
    if (mStatus == Status::NotReady)
    {
        mTargetsOrNull = &resources;
        const bool isHalf = camera.DiffuseBounce == ScreenSpaceDiffuse::Half;
        mTraceImage = isHalf == true ? Targets::HalfTrace : Targets::FullTrace;
        const ScreenSpaceGiParameters parameters
        {
            .ClipToWorldRows = math::Transpose(inputs.ClipToWorld),
            .WorldToClipRows = math::Transpose(camera.WorldToClip),
            .ExtentPixel = {static_cast<float32>(inputs.Extent.Width),
                            static_cast<float32>(inputs.Extent.Height),
                            isHalf == true ? static_cast<float32>(HALF_RESOLUTION_DIVISOR) : 1.F,
                            camera.Depth == DepthConvention::ReverseZ ? 0.F : 1.F},
            .Display = {inputs.Exposure,
                        static_cast<float32>(inputs.ToneCurve),
                        camera.LightingView == DeferredLightingView::IndirectDiffuse ? 1.0F : 0.0F,
                        0},
        };
        mStatus = rhi::CreateBuffer(resources.mDevice,
                                    {rhi::BufferRole::Uniform, sizeof(parameters)},
                                    {reinterpret_cast<const uint8*>(&parameters), sizeof(parameters)},
                                    mParameters);
    }
    if (IsAccepted(mStatus) == false)
    {
        return mStatus;
    }
    const Status ready = rhi::GetStatus(resources.mDevice, mParameters);
    if (ready != Status::Ready)
    {
        return ready;
    }
    if (mHasBindings == false)
    {
        const Targets::Program& resolve = resources.mPrograms[Targets::Resolve];
        StaticArray<rhi::RasterBindingResource, DEFERRED_BINDING_COUNT> selected{};
        usize count = 0;
        for (const rhi::RasterBinding& binding : resolve.Bindings)
        {
            if (count == selected.GetSize() || binding.Binding >= inputs.ResolveResources.GetSize())
            {
                return mStatus = Status::InvalidDescription;
            }
            selected[count++] = inputs.ResolveResources[binding.Binding];
        }
        mStatus = rhi::CreateBindingSet(resources.mDevice,
                                        resolve.Layout,
                                        {selected.GetData(), count},
                                        mBindings[Targets::Resolve]);
        if (IsAccepted(mStatus) == false)
        {
            return mStatus;
        }
        if (resources.mIsDynamic == true)
        {
            namespace dynamic = shaders::renderer_dynamic_diffuse_composite::slots;
            const rhi::RasterBindingResource dynamicResources[]{
                { .Binding = dynamic::GI_NORMAL_TEXTURE, .Texture = inputs.Normal },
                { .Binding = dynamic::GI_DEPTH_TEXTURE, .Texture = inputs.Depth },
                {
                    .Binding = dynamic::GI_RADIANCE_TEXTURE,
                    .Texture = resources.mAttachments[Targets::Radiance].Sampled,
                },
                { .Binding = dynamic::GI_BASE_TEXTURE, .Texture = inputs.Base },
                { .Binding = dynamic::GI_VIEW, .Buffer = mParameters, .Size = sizeof(ScreenSpaceGiParameters) },
                {
                    .Binding = dynamic::GI_DYNAMIC_PROBES,
                    .Buffer = inputs.DynamicProbes.Buffer,
                    .Size = inputs.DynamicProbes.Size,
                },
            };
            mStatus = rhi::CreateBindingSet(resources.mDevice,
                                            resources.mPrograms[Targets::Composite].Layout,
                                            dynamicResources,
                                            mBindings[Targets::Composite]);
        }
        else
        {
            const rhi::RasterBindingResource traceResources[]{
                { .Binding = trace::GI_SENDER_TEXTURE, .Texture = resources.mAttachments[Targets::Sender].Sampled },
                { .Binding = trace::GI_NORMAL_TEXTURE, .Texture = inputs.Normal },
                { .Binding = trace::GI_DEPTH_TEXTURE, .Texture = inputs.Depth },
                { .Binding = trace::GI_VIEW, .Buffer = mParameters, .Size = sizeof(ScreenSpaceGiParameters) },
            };
            mStatus = rhi::CreateBindingSet(resources.mDevice,
                                            resources.mPrograms[Targets::Trace].Layout,
                                            traceResources,
                                            mBindings[Targets::Trace]);
            if (IsAccepted(mStatus) == false)
            {
                return mStatus;
            }
            const rhi::RasterBindingResource compositeResources[]{
                { .Binding = composite::GI_NORMAL_TEXTURE, .Texture = inputs.Normal },
                { .Binding = composite::GI_DEPTH_TEXTURE, .Texture = inputs.Depth },
                {
                    .Binding = composite::GI_RADIANCE_TEXTURE,
                    .Texture = resources.mAttachments[Targets::Radiance].Sampled,
                },
                { .Binding = composite::GI_BASE_TEXTURE, .Texture = inputs.Base },
                { .Binding = composite::GI_TRACE_TEXTURE, .Texture = resources.mAttachments[mTraceImage].Sampled },
                { .Binding = composite::GI_VIEW, .Buffer = mParameters, .Size = sizeof(ScreenSpaceGiParameters) },
            };
            mStatus = rhi::CreateBindingSet(resources.mDevice,
                                            resources.mPrograms[Targets::Composite].Layout,
                                            compositeResources,
                                            mBindings[Targets::Composite]);
        }
        if (IsAccepted(mStatus) == false)
        {
            return mStatus;
        }
        mHasBindings = true;
    }
    for (usize stage = 0; stage < Targets::StageCount; ++stage)
    {
        if (stage == Targets::Trace && resources.mIsDynamic == true)
        {
            continue;
        }
        const Status status = rhi::GetStatus(resources.mDevice, mBindings[stage]);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    return mStatus = Status::Ready;
#else
    return Status::Unsupported;
#endif
}

Status RenderGraphScreenSpaceGiView::Draw(const rhi::RasterVertexSlice& vertices,
                                          rhi::BufferHandle indices,
                                          const rhi::RasterPassDescription& output) const noexcept
{
    if (mTargetsOrNull == nullptr || mStatus != Status::Ready)
    {
        return Status::NotReady;
    }
    const Targets& targets = *mTargetsOrNull;
    StaticArray<rhi::RasterColorAttachment, RESOLVE_COLOR_COUNT> colors{};
    colors[0].View = targets.mAttachments[Targets::Radiance].Color;
    colors[1].View = targets.mAttachments[Targets::Sender].Color;
    for (rhi::RasterColorAttachment& color : colors)
    {
        for (float32& channel : color.Clear)
        {
            channel = 0;
        }
    }
    rhi::RasterColorAttachment traceColor = colors[0];
    traceColor.View = targets.mAttachments[mTraceImage].Color;
    for (usize stage = 0; stage < Targets::StageCount; ++stage)
    {
        if (stage == Targets::Trace && targets.mIsDynamic == true)
        {
            continue;
        }
        rhi::RasterPassDescription pass = output;
        if (stage != Targets::Composite)
        {
            pass = {};
            pass.Colors = stage == Targets::Resolve ? colors.GetData() : &traceColor;
            pass.ColorCount = stage == Targets::Resolve ? colors.GetSize() : 1;
        }
        const Targets::Program& program = targets.mPrograms[stage];
        const rhi::GpuScope scope(targets.mDevice, program.Scope);
        const Status begun = rhi::BeginRasterPass(targets.mDevice, pass);
        if (begun != Status::Ready)
        {
            return begun;
        }
        const Status drawn = rhi::DrawIndexed(targets.mDevice,
                                              {program.Pipeline,
                                               mBindings[stage],
                                               {&vertices, 1},
                                               indices,
                                               0,
                                               FULLSCREEN_INDEX_COUNT,
                                               FULLSCREEN_VERTEX_COUNT,
                                               1});
        if (drawn != Status::Ready)
        {
            return drawn;
        }
    }
    return Status::Ready;
}
} // namespace ludus::graphics::renderer::internal
