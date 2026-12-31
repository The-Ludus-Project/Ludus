#include "internal/render_graph_antialiasing.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/graphics/rhi/graph.h>

#if defined(LUDUS_RENDERER_ANTIALIASING_SHADERS)
#    include "renderer_antialiasing.h"
#    include "renderer_antialiasing_slots.h"
#endif

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
using Status = rhi::RasterStatus;
namespace
{
bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}
} // namespace
#if defined(LUDUS_RENDERER_ANTIALIASING_SHADERS)
namespace shader = ludus::shaders::renderer_antialiasing;
namespace format = content::render_graph_format;
namespace
{
/// Matches AntialiasingSettings in renderer_antialiasing.lusl.
struct AntialiasingSettings final
{
    float32 Mode = 0;
    float32 IsDisplayEncoded = 0;
    float32 Reserved0 = 0;
    float32 Reserved1 = 0;
};
static_assert(sizeof(AntialiasingSettings) == sizeof(math::Vector4));
constexpr uint32 FULLSCREEN_INDEX_COUNT = 6;
constexpr uint32 FULLSCREEN_VERTEX_COUNT = 4;
constexpr usize RGBA_CHANNELS = 4;
constexpr uint64 IMAGE_BYTES_PER_PIXEL = RGBA_CHANNELS * sizeof(uint8) + sizeof(float32);
/// After the scopes of render_graph_deferred.cpp and render_graph_screen_space_gi.cpp.
constexpr uint64 ANTIALIASING_SCOPE_OFFSET = 24;
constexpr uint64 ANTIALIASING_SCOPE = format::MAX_PASSES + ANTIALIASING_SCOPE_OFFSET;
constexpr usize RESOURCE_COUNT = 5;
constexpr usize DEPENDENT_COUNT = 3;
constexpr usize BINDING_COUNT = 3;
} // namespace

Status RenderGraphAntialiasing::create(const AntialiasingDescription& description) noexcept
{
    constexpr char NAME[] = "Deferred/Antialiasing";
    if (rhi::MakeGpuScope(ANTIALIASING_SCOPE, {NAME, sizeof(NAME) - 1}, mScope) == false)
    {
        return Status::InvalidDescription;
    }
    const format::SpatialAntialiasing mode =
        description.IsBalanced == true ? format::SpatialAntialiasing::Balanced : format::SpatialAntialiasing::Fast;
    const AntialiasingSettings settings
    {
        .Mode = static_cast<float32>(mode),
        .IsDisplayEncoded = description.IsDisplayEncoded == true ? 1.F : 0.F,
    };
    Status status = rhi::CreateRasterShader(mDevice, shader::Vertex(), mVertex);
    if (IsAccepted(status) == true)
    {
        status = rhi::CreateRasterShader(mDevice, shader::Fragment(), mFragment);
    }
    if (IsAccepted(status) == true)
    {
        status = rhi::CreateBindingLayout(mDevice, shader::Fragment().Bindings, mLayout);
    }
    if (IsAccepted(status) == true)
    {
        status = rhi::CreateBuffer(mDevice,
                                   {rhi::BufferRole::Uniform, sizeof(settings)},
                                   {reinterpret_cast<const uint8*>(&settings), sizeof(settings)},
                                   mSettings);
    }
    if (IsAccepted(status) == true)
    {
        status = rhi::CreateTexture(mDevice,
                                    {description.Width, description.Height, rhi::RasterFormat::Rgba8Unorm, true},
                                    {},
                                    mImage);
    }
    if (IsAccepted(status) == true)
    {
        mAttachmentBytes = uint64{description.Width} * description.Height * IMAGE_BYTES_PER_PIXEL;
    }
    return status;
}
Status RenderGraphAntialiasing::createViewsAndPipeline() noexcept
{
    Status status = rhi::CreateTextureView(mDevice, mImage, mSampledColor);
    if (IsAccepted(status) == true)
    {
        rhi::TextureViewDescription depth;
        depth.Aspect = rhi::TextureAspect::Depth;
        status = rhi::CreateTextureView(mDevice, mImage, depth, mSampledDepth);
    }
    if (IsAccepted(status) == true)
    {
        const StaticArray<rhi::RasterVertexStream, 1> streams{{{sizeof(math::Vector4), false}}};
        const StaticArray<rhi::RasterVertexAttribute, 1> attributes{{{0, 0, 0, rhi::RasterVertexFormat::Float4}}};
        rhi::RasterPipelineDescription pipeline{mVertex,
                                                mFragment,
                                                mLayout,
                                                {streams.GetData(), streams.GetSize()},
                                                {attributes.GetData(), attributes.GetSize()}};
        pipeline.Target = rhi::RasterTarget::Rgba8Unorm;
        pipeline.Depth = true;
        pipeline.DepthCompare = rhi::RasterDepthCompare::Always;
        status = rhi::CreateRasterPipeline(mDevice, pipeline, mPipeline);
    }
    return status;
}
#endif

RenderGraphAntialiasing::~RenderGraphAntialiasing() noexcept
{
    static_cast<void>(rhi::Destroy(mDevice, mBindings));
    static_cast<void>(rhi::Destroy(mDevice, mPipeline));
    static_cast<void>(rhi::Destroy(mDevice, mSampledDepth));
    static_cast<void>(rhi::Destroy(mDevice, mSampledColor));
    static_cast<void>(rhi::Destroy(mDevice, mImage));
    static_cast<void>(rhi::Destroy(mDevice, mSettings));
    static_cast<void>(rhi::Destroy(mDevice, mLayout));
    static_cast<void>(rhi::Destroy(mDevice, mFragment));
    static_cast<void>(rhi::Destroy(mDevice, mVertex));
}
Status RenderGraphAntialiasing::Prepare([[maybe_unused]] rhi::DeviceHandle device,
                                        [[maybe_unused]] const AntialiasingDescription& description) noexcept
{
#if defined(LUDUS_RENDERER_ANTIALIASING_SHADERS)
    if (mStatus == Status::Ready)
    {
        return mStatus;
    }
    if (mStatus == Status::NotReady)
    {
        mDevice = device;
        mStatus = create(description);
    }
    if (IsAccepted(mStatus) == false)
    {
        return mStatus;
    }
    const StaticArray<Status, RESOURCE_COUNT> resources{{rhi::GetStatus(mDevice, mVertex),
                                                         rhi::GetStatus(mDevice, mFragment),
                                                         rhi::GetStatus(mDevice, mLayout),
                                                         rhi::GetStatus(mDevice, mSettings),
                                                         rhi::GetStatus(mDevice, mImage)}};
    for (const Status status : resources)
    {
        if (status != Status::Ready)
        {
            return mStatus = status;
        }
    }
    if (mHasViewsAndPipeline == false)
    {
        const Status status = createViewsAndPipeline();
        if (IsAccepted(status) == false)
        {
            return mStatus = status;
        }
        mHasViewsAndPipeline = true;
    }
    const StaticArray<Status, DEPENDENT_COUNT> dependents{{rhi::GetStatus(mDevice, mSampledColor),
                                                           rhi::GetStatus(mDevice, mSampledDepth),
                                                           rhi::GetStatus(mDevice, mPipeline)}};
    for (const Status status : dependents)
    {
        if (status != Status::Ready)
        {
            return mStatus = status;
        }
    }
    if (mHasBindings == false)
    {
        const StaticArray<rhi::RasterBindingResource, BINDING_COUNT> bindings{{
            { .Binding = shader::slots::SETTINGS, .Buffer = mSettings, .Size = sizeof(AntialiasingSettings) },
            { .Binding = shader::slots::SCENE_COLOR, .Texture = mSampledColor },
            { .Binding = shader::slots::SCENE_DEPTH, .Texture = mSampledDepth },
        }};
        const Status status =
            rhi::CreateBindingSet(mDevice, mLayout, {bindings.GetData(), bindings.GetSize()}, mBindings);
        if (IsAccepted(status) == false)
        {
            return mStatus = status;
        }
        mHasBindings = true;
    }
    return mStatus = rhi::GetStatus(mDevice, mBindings);
#else
    return Status::Unsupported;
#endif
}
rhi::TextureHandle RenderGraphAntialiasing::GetImage() const noexcept
{
    return mImage;
}
Status RenderGraphAntialiasing::Draw([[maybe_unused]] const rhi::RasterVertexSlice& fullscreenVertices,
                                     [[maybe_unused]] rhi::BufferHandle fullscreenIndices,
                                     [[maybe_unused]] const rhi::RasterPassDescription& output) noexcept
{
#if defined(LUDUS_RENDERER_ANTIALIASING_SHADERS)
    const rhi::GpuScope scope(mDevice, mScope);
    rhi::RasterPassDescription pass = output;
    // The filter writes every pixel; a clear, unlike a discard, defines the contents for later loads.
    pass.ColorLoad = rhi::RasterLoad::Clear;
    pass.ColorStore = rhi::RasterStore::Store;
    pass.DepthLoad = rhi::RasterLoad::Clear;
    pass.DepthStore = rhi::RasterStore::Store;
    const Status status = rhi::BeginRasterPass(mDevice, pass);
    if (status != Status::Ready)
    {
        return status;
    }
    return rhi::DrawIndexed(mDevice,
                            {mPipeline,
                             mBindings,
                             {&fullscreenVertices, 1},
                             fullscreenIndices,
                             0,
                             FULLSCREEN_INDEX_COUNT,
                             FULLSCREEN_VERTEX_COUNT,
                             1});
#else
    return Status::Unsupported;
#endif
}
bool RenderGraphAntialiasing::HasFailed() const noexcept
{
    return IsAccepted(mStatus) == false && mStatus != Status::NotReady && mStatus != Status::Unsupported;
}
uint64 RenderGraphAntialiasing::GetAttachmentBytes() const noexcept
{
    return mAttachmentBytes;
}
} // namespace ludus::graphics::renderer::internal
