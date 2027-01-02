#include "internal/dynamic_diffuse.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>

#include "../shaders/probe_volume_layout.h"
#if defined(LUDUS_RENDERER_SCREEN_SPACE_GI)
#    include "renderer_dynamic_diffuse.h"
#    include "renderer_dynamic_diffuse_budget.h"
#endif

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
using Status = rhi::RasterStatus;
namespace
{
constexpr uint32 COUNT_X = 24;
constexpr uint32 COUNT_Y = 6;
constexpr uint32 COUNT_Z = 16;
constexpr uint32 PROBE_COUNT = COUNT_X * COUNT_Y * COUNT_Z;
constexpr usize FIELD_BYTES =
    (LUDUS_DDGI_GRID_WORDS + PROBE_COUNT * LUDUS_DDGI_BINS * LUDUS_DDGI_BIN_WORDS) * sizeof(math::Vector4);
constexpr uint32 BLOCK_COUNT = PROBE_COUNT / LUDUS_DDGI_CYCLE_FRAMES;
static_assert(DynamicDiffuse::CYCLE_FRAMES == LUDUS_DDGI_CYCLE_FRAMES);
static_assert(LUDUS_DDGI_BLOCK_EDGE * LUDUS_DDGI_BLOCK_EDGE * LUDUS_DDGI_BLOCK_EDGE == LUDUS_DDGI_CYCLE_FRAMES);
static_assert(COUNT_X % LUDUS_DDGI_BLOCK_EDGE == 0 && COUNT_Y % LUDUS_DDGI_BLOCK_EDGE == 0 &&
              COUNT_Z % LUDUS_DDGI_BLOCK_EDGE == 0);
/// Byte distance between two frames' schedule entries: Vulkan's largest permitted storage offset alignment.
constexpr usize SCHEDULE_STRIDE_BYTES = 256;
/// Frame index and mode.
constexpr usize SCHEDULE_ENTRY_BYTES = 2 * sizeof(uint32);
constexpr usize RAY_BUDGET_BYTES = usize{128} * 1024 * 1024;
bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}
#if defined(LUDUS_RENDERER_SCREEN_SPACE_GI)
/// ProbeRefreshMode in renderer_dynamic_diffuse.lusl.
enum class ProbeRefreshMode : uint32
{
    FewRays = 0,
    RotatingSubset = 1,
};

Status CreateSchedule(rhi::DeviceHandle device, ProbeRefreshMode mode, rhi::BufferHandle& outSchedule) noexcept
{
    constexpr usize STRIDE_WORDS = SCHEDULE_STRIDE_BYTES / sizeof(uint32);
    StaticArray<uint32, STRIDE_WORDS * DynamicDiffuse::CYCLE_FRAMES> words{};
    for (uint32 frame = 0; frame < DynamicDiffuse::CYCLE_FRAMES; ++frame)
    {
        words[frame * STRIDE_WORDS] = frame;
        words[frame * STRIDE_WORDS + 1] = static_cast<uint32>(mode);
    }
    return rhi::CreateBuffer(device,
                             {rhi::BufferRole::Storage, sizeof(words)},
                             {reinterpret_cast<const uint8*>(words.GetData()), sizeof(words)},
                             outSchedule);
}

constexpr usize CORNERS = 3;
constexpr usize MAX_TRIANGLES = 262144;
constexpr usize MAX_WORDS = 4194304;
constexpr uint32 TEXTURE_WIDTH = 64;
constexpr usize CHANNELS = 4;
constexpr float32 MAX_CODE = 255;
constexpr float32 MIN_EXTENT_METRES = 0.1F;

math::Vector4 MakeWord(math::Vector3 value, float32 payload) noexcept
{
    return {value.X, value.Y, value.Z, payload};
}

struct TextureLocation final
{
    usize Offset = 0;
    uint32 Width = 1;
};

Status AppendColor(const rhi::TextureCpuContent& texture,
                   Array<math::Vector4>& inoutWords,
                   TextureLocation& outLocation) noexcept
{
    outLocation = {inoutWords.GetSize(), 1};
    if (texture.Bytes == nullptr)
    {
        return inoutWords.TryAdd({1, 1, 1, 1}) == true ? Status::Ready : Status::OutOfMemory;
    }
    if ((texture.Format != rhi::RasterFormat::Rgba8Srgb && texture.Format != rhi::RasterFormat::Rgba8Unorm) ||
        texture.Width == 0 || texture.Height == 0 || texture.RowPitch < CHANNELS * texture.Width ||
        texture.Size / texture.RowPitch < texture.Height)
    {
        return Status::Unsupported;
    }
    outLocation.Width = TEXTURE_WIDTH;
    if (inoutWords.GetSize() > MAX_WORDS - TEXTURE_WIDTH * TEXTURE_WIDTH)
    {
        return Status::CapacityExceeded;
    }
    for (uint32 y = 0; y < TEXTURE_WIDTH; ++y)
    {
        for (uint32 x = 0; x < TEXTURE_WIDTH; ++x)
        {
            const usize row = (2 * usize{y} + 1) * texture.Height / (2 * TEXTURE_WIDTH);
            const usize column = (2 * usize{x} + 1) * texture.Width / (2 * TEXTURE_WIDTH);
            const uint8* pixel = texture.Bytes + row * texture.RowPitch + column * CHANNELS;
            const auto decode = [&](uint8 code) {
                const float32 value = static_cast<float32>(code) / MAX_CODE;
                return texture.Format == rhi::RasterFormat::Rgba8Srgb ? math::DecodeSrgb(value) : value;
            };
            if (inoutWords.TryAdd({decode(pixel[0]), decode(pixel[1]), decode(pixel[2]), 1}) == false)
            {
                return Status::OutOfMemory;
            }
        }
    }
    return Status::Ready;
}

struct ProbeInputs final
{
    Array<math::Vector3> Positions;
    Array<uint32> Indices;
    Array<math::Vector4> Words;
};

Status PackScene(const RenderGraphSceneDescription& scene, ProbeInputs& outData) noexcept
{
    usize triangles = 0;
    for (const RenderGraphItem& item : scene.Items)
    {
        if (item.IsIntentionallyExcluded == true)
        {
            continue;
        }
        const MeshDescription& geometry = scene.Meshes[item.MeshIndex].Geometry;
        if (geometry.IndexCount / CORNERS > MAX_TRIANGLES - triangles)
        {
            return Status::CapacityExceeded;
        }
        triangles += geometry.IndexCount / CORNERS;
    }
    if (triangles == 0)
    {
        return Status::Unsupported;
    }
    const usize lights = scene.Inputs.Lights.GetSize();
    const usize firstTriangle = LUDUS_DDGI_GRID_WORDS + lights * LUDUS_DDGI_LIGHT_WORDS;
    Array<TextureLocation> textures;
    if (outData.Words.TryResize(firstTriangle + triangles * LUDUS_DDGI_TRIANGLE_WORDS) == false ||
        outData.Positions.TryResize(triangles * CORNERS) == false ||
        outData.Indices.TryResize(triangles * CORNERS) == false ||
        textures.TryResize(scene.Inputs.Materials.GetSize() + 1) == false)
    {
        return Status::OutOfMemory;
    }
    usize cursor = LUDUS_DDGI_GRID_WORDS;
    for (const DirectLight& light : scene.Inputs.Lights)
    {
        math::Vector3 directionWorld{};
        if (light.Kind != LightKind::Point &&
            math::TryNormalize(light.Direction, directionWorld) != math::MathStatus::Success)
        {
            return Status::InvalidDescription;
        }
        outData.Words[cursor++] = MakeWord(light.Position, light.Kind == LightKind::Directional ? 0 : light.Range);
        outData.Words[cursor++] = MakeWord(directionWorld, light.Kind == LightKind::Spot ? light.OuterCos : -1);
        outData.Words[cursor++] =
            MakeWord(light.Color * (light.Intensity * light.RasterIntensityMultiplier), light.InnerCos);
    }
    math::Vector3 lowerWorld{};
    math::Vector3 upperWorld{};
    usize vertex = 0;
    const SceneShaderMaterial fallback{};
    for (const RenderGraphItem& item : scene.Items)
    {
        if (item.IsIntentionallyExcluded == true)
        {
            continue;
        }
        const RenderGraphMesh& mesh = scene.Meshes[item.MeshIndex];
        const MeshDescription& geometry = mesh.Geometry;
        for (usize first = 0; first < geometry.IndexCount; first += CORNERS)
        {
            const usize slot = mesh.MaterialSlots.IsEmpty() == true ? 0 : mesh.MaterialSlots[first / CORNERS];
            uint32 index =
                slot < item.MaterialOverrides.GetSize() ? item.MaterialOverrides[slot] : INHERIT_SCENE_MATERIAL;
            if (index == INHERIT_SCENE_MATERIAL)
            {
                index = slot < mesh.MaterialBindings.GetSize() ? mesh.MaterialBindings[slot] : DEFAULT_SCENE_MATERIAL;
            }
            const bool hasMaterial = index < scene.Inputs.Materials.GetSize();
            const SceneShaderMaterial& material = hasMaterial == true ? scene.Inputs.Materials[index] : fallback;
            TextureLocation& texture = textures[hasMaterial == true ? index : scene.Inputs.Materials.GetSize()];
            if (texture.Offset == 0)
            {
                const Status added = AppendColor(material.ColorTexture, outData.Words, texture);
                if (added != Status::Ready)
                {
                    return added;
                }
            }
            math::Vector2 coordinates[CORNERS]{};
            for (usize corner = 0; corner < CORNERS; ++corner)
            {
                const uint32 source = geometry.Indices[first + corner];
                if (source >= geometry.VertexCount)
                {
                    return Status::InvalidDescription;
                }
                const math::Vector3 positionWorld = math::TransformPoint(item.MeshToWorld, geometry.Positions[source]);
                if (vertex == 0)
                {
                    lowerWorld = upperWorld = positionWorld;
                }
                lowerWorld = {math::Min(lowerWorld.X, positionWorld.X),
                              math::Min(lowerWorld.Y, positionWorld.Y),
                              math::Min(lowerWorld.Z, positionWorld.Z)};
                upperWorld = {math::Max(upperWorld.X, positionWorld.X),
                              math::Max(upperWorld.Y, positionWorld.Y),
                              math::Max(upperWorld.Z, positionWorld.Z)};
                outData.Positions[vertex] = positionWorld;
                outData.Indices[vertex] = static_cast<uint32>(vertex);
                ++vertex;
                const math::Vector2 uv = geometry.Texcoords == nullptr ? math::Vector2{} : geometry.Texcoords[source];
                coordinates[corner] = {uv.X * material.UvTransform.X + material.UvTransform.Z,
                                       uv.Y * material.UvTransform.Y + material.UvTransform.W};
            }
            const math::Vector3* positionsWorld = outData.Positions.GetData() + vertex - CORNERS;
            math::Vector3 normalWorld{};
            static_cast<void>(math::TryNormalize(
                math::Cross(positionsWorld[1] - positionsWorld[0], positionsWorld[2] - positionsWorld[0]),
                normalWorld));
            const math::Vector3 color = material.BaseColor * (1 - material.Metallic);
            outData.Words[cursor++] = MakeWord(normalWorld, static_cast<float32>(texture.Offset));
            outData.Words[cursor++] = {color.X * item.SurfaceTint.X,
                                       color.Y * item.SurfaceTint.Y,
                                       color.Z * item.SurfaceTint.Z,
                                       static_cast<float32>(texture.Width)};
            outData.Words[cursor++] = {coordinates[0].X, coordinates[0].Y, coordinates[1].X, coordinates[1].Y};
            outData.Words[cursor++] = {coordinates[2].X, coordinates[2].Y, 0, 0};
        }
    }
    const math::Vector3 extentWorld = upperWorld - lowerWorld;
    outData.Words[0] = MakeWord(lowerWorld, static_cast<float32>(lights));
    outData.Words[1] = {math::Max(MIN_EXTENT_METRES, extentWorld.X) / COUNT_X,
                        math::Max(MIN_EXTENT_METRES, extentWorld.Y) / COUNT_Y,
                        math::Max(MIN_EXTENT_METRES, extentWorld.Z) / COUNT_Z,
                        math::Length(extentWorld) + MIN_EXTENT_METRES};
    outData.Words[2] = {COUNT_X, COUNT_Y, COUNT_Z, 0};
    return Status::Ready;
}
#endif
} // namespace

DynamicDiffuse::~DynamicDiffuse() noexcept
{
    if (mIsActive == true)
    {
        static_cast<void>(rhi::DiscardOrderedGraph(mDevice, mGraph));
        for (rhi::BindingSetHandle& bindings : mBindings)
        {
            static_cast<void>(rhi::Destroy(mDevice, bindings));
        }
        static_cast<void>(rhi::Destroy(mDevice, mPipeline));
        static_cast<void>(rhi::Destroy(mDevice, mLayout));
        static_cast<void>(rhi::Destroy(mDevice, mShader));
        static_cast<void>(rhi::Destroy(mDevice, mScene));
        static_cast<void>(rhi::Destroy(mDevice, mGeometry));
        static_cast<void>(rhi::Destroy(mDevice, mInputs));
        static_cast<void>(rhi::Destroy(mDevice, mSchedule));
        if (mIsFieldOwner == true)
        {
            static_cast<void>(rhi::Destroy(mDevice, mField));
        }
    }
}
Status DynamicDiffuse::Prepare([[maybe_unused]] rhi::DeviceHandle device,
                               [[maybe_unused]] const RenderGraphSceneDescription& scene,
                               [[maybe_unused]] ProbeRefresh refresh,
                               [[maybe_unused]] const DynamicDiffuse* previousOrNull) noexcept
{
#if defined(LUDUS_RENDERER_SCREEN_SPACE_GI)
    rhi::RayCapabilities capabilities{};
    if (rhi::GetRayCapabilities(device, capabilities) != Status::Ready || capabilities.StaticTriangles == false ||
        capabilities.InlineQueries == false)
    {
        // Leave the field empty so the ordinary resolve and its diagnostics remain drawable.
        return Status::Ready;
    }
    ProbeInputs data;
    Status status = PackScene(scene, data);
    if (status != Status::Ready)
    {
        return status;
    }
    mDevice = device;
    mIsActive = true;
    static_assert(GRID_WORDS == LUDUS_DDGI_GRID_WORDS);
    for (usize i = 0; i < mGrid.GetSize(); ++i)
    {
        const math::Vector4& word = data.Words[i];
        mGrid[i] = {word.X, word.Y, word.Z};
    }
    const bool canContinue = refresh != ProbeRefresh::WholeField && previousOrNull != nullptr &&
                             previousOrNull->mIsFieldOwner == true && previousOrNull->mGrid == mGrid;
    mRefresh = refresh == ProbeRefresh::RotatingSubset && canContinue == false ? ProbeRefresh::FewRays : refresh;
    mFrameCount = refresh == ProbeRefresh::WholeField ? 1 : CYCLE_FRAMES;
    const rhi::RayGeometryDescription geometry
    {
        .Positions = data.Positions.GetData(),
        .VertexCount = data.Positions.GetSize(),
        .Indices = data.Indices.GetData(),
        .IndexCount = data.Indices.GetSize(),
        .ByteBudget = RAY_BUDGET_BYTES,
    };
    status = rhi::CreateRayGeometry(device, geometry, mGeometry);
    mInputBytes = data.Words.GetSize() * sizeof(math::Vector4);
    if (IsAccepted(status) == true)
    {
        constexpr char GEOMETRY_NAME[] = "DynamicDiffuse/Geometry";
        static_cast<void>(rhi::SetDebugName(device, mGeometry, {GEOMETRY_NAME, sizeof(GEOMETRY_NAME) - 1}));
        status = rhi::CreateBuffer(device,
                                   {rhi::BufferRole::Storage, mInputBytes},
                                   {reinterpret_cast<const uint8*>(data.Words.GetData()), mInputBytes},
                                   mInputs);
    }
    if (canContinue == true)
    {
        mField = previousOrNull->mField;
    }
    else if (IsAccepted(status) == true)
    {
        Array<uint8> initial;
        if (initial.TryResize(FIELD_BYTES, 0) == false)
        {
            return Status::OutOfMemory;
        }
        status = rhi::CreateBuffer(device,
                                   {rhi::BufferRole::Storage, FIELD_BYTES},
                                   {initial.GetData(), FIELD_BYTES},
                                   mField);
        mIsFieldOwner = IsAccepted(status);
    }
    if (IsAccepted(status) == true && mRefresh != ProbeRefresh::WholeField)
    {
        status = CreateSchedule(device,
                                mRefresh == ProbeRefresh::RotatingSubset ? ProbeRefreshMode::RotatingSubset
                                                                         : ProbeRefreshMode::FewRays,
                                mSchedule);
    }
    const rhi::RasterShaderDescription shader = mRefresh == ProbeRefresh::WholeField
                                                    ? shaders::renderer_dynamic_diffuse::Compute()
                                                    : shaders::renderer_dynamic_diffuse_budget::Compute();
    if (IsAccepted(status) == true)
    {
        status = rhi::CreateRasterShader(device, shader, mShader);
    }
    if (IsAccepted(status) == true)
    {
        status = rhi::CreateBindingLayout(device, shader.Bindings, mLayout);
    }
    return status;
#else
    // Keep ordinary lighting drawable when the build has no probe shaders.
    return Status::Ready;
#endif
}

Status DynamicDiffuse::Poll() noexcept
{
    if (mIsActive == false || mIsPrepared == true)
    {
        return Status::Ready;
    }
    if (mHasScene == false)
    {
        const Status ready = rhi::GetStatus(mDevice, mGeometry);
        if (ready != Status::Ready)
        {
            return ready;
        }
        const rhi::RayInstanceDescription instance{ .Geometry = mGeometry };
        const Status created = rhi::CreateRayScene(mDevice, {&instance, 1, RAY_BUDGET_BYTES}, mScene);
        if (IsAccepted(created) == false)
        {
            return created;
        }
        constexpr char SCENE_NAME[] = "DynamicDiffuse/Scene";
        static_cast<void>(rhi::SetDebugName(mDevice, mScene, {SCENE_NAME, sizeof(SCENE_NAME) - 1}));
        mHasScene = true;
    }
    if (mHasPipeline == false)
    {
        for (Status status : {rhi::GetStatus(mDevice, mScene),
                              rhi::GetStatus(mDevice, mShader),
                              rhi::GetStatus(mDevice, mLayout),
                              rhi::GetStatus(mDevice, mInputs),
                              rhi::GetStatus(mDevice, mField)})
        {
            if (status != Status::Ready)
            {
                return status;
            }
        }
        if (mRefresh != ProbeRefresh::WholeField)
        {
            const Status schedule = rhi::GetStatus(mDevice, mSchedule);
            if (schedule != Status::Ready)
            {
                return schedule;
            }
        }
        Status status = createBindings();
        if (IsAccepted(status) == false)
        {
            return status;
        }
        status = rhi::CreateComputePipeline(mDevice, {mShader, mLayout}, mPipeline);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        mHasPipeline = true;
    }
    for (uint32 frame = 0; frame < mFrameCount; ++frame)
    {
        const Status status = rhi::GetStatus(mDevice, mBindings[frame]);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    Status status = rhi::GetStatus(mDevice, mPipeline);
    if (status == Status::Ready && mRefresh == ProbeRefresh::WholeField)
    {
        status = compile();
    }
    mIsPrepared = status == Status::Ready;
    return status;
}

Status DynamicDiffuse::createBindings() noexcept
{
    constexpr usize WHOLE_FIELD_BINDINGS = 3;
    for (uint32 frame = 0; frame < mFrameCount; ++frame)
    {
        const StaticArray<rhi::RasterBindingResource, WHOLE_FIELD_BINDINGS + 1> resources{{
            rhi::RasterBindingResource{ .Binding = LUDUS_DDGI_QUERY_SLOT, .Scene = mScene },
            rhi::RasterBindingResource{ .Binding = LUDUS_DDGI_INPUT_SLOT, .Buffer = mInputs, .Size = mInputBytes },
            rhi::RasterBindingResource{ .Binding = LUDUS_DDGI_OUTPUT_SLOT, .Buffer = mField, .Size = FIELD_BYTES },
            rhi::RasterBindingResource
            {
                .Binding = LUDUS_DDGI_SCHEDULE_SLOT,
                .Buffer = mSchedule,
                .Offset = frame * SCHEDULE_STRIDE_BYTES,
                .Size = SCHEDULE_ENTRY_BYTES,
            },
        }};
        const usize count = mRefresh == ProbeRefresh::WholeField ? WHOLE_FIELD_BINDINGS : resources.GetSize();
        const Status status = rhi::CreateBindingSet(mDevice, mLayout, {resources.GetData(), count}, mBindings[frame]);
        if (IsAccepted(status) == false)
        {
            return status;
        }
    }
    return Status::Ready;
}

Status DynamicDiffuse::TakeField(DynamicDiffuse& inoutPrevious) noexcept
{
    if (mIsActive == false || mIsFieldOwner == true)
    {
        return Status::Ready;
    }
    if (inoutPrevious.mIsFieldOwner == false || inoutPrevious.mField != mField)
    {
        return Status::InvalidState;
    }
    inoutPrevious.mIsFieldOwner = false;
    mIsFieldOwner = true;
    return Status::Ready;
}

Status DynamicDiffuse::PrepareFrame() noexcept
{
    if (mIsActive == false || mHasFrame == true || IsRefreshing() == false)
    {
        return Status::Ready;
    }
    if (mIsPrepared == false)
    {
        return Status::NotReady;
    }
    // A frame encoded through a borrowed field would change what the committed revision draws.
    return mIsFieldOwner == true ? compile() : Status::InvalidState;
}

Status DynamicDiffuse::compile() noexcept
{
    rhi::GraphVersion scene;
    rhi::GraphVersion inputs;
    rhi::GraphVersion field;
    rhi::GraphVersion written;
    rhi::GraphVersion schedule;
    const bool isWholeField = mRefresh == ProbeRefresh::WholeField;
    static_cast<void>(rhi::DiscardOrderedGraph(mDevice, mGraph));
    Status status = rhi::CreateOrderedGraph(mDevice, mGraph);
    if (status == Status::Ready)
    {
        status = rhi::ImportGraphRayScene(mDevice, mGraph, mScene, scene);
    }
    if (status == Status::Ready)
    {
        status = rhi::ImportGraphBuffer(mDevice, mGraph, mInputs, inputs);
    }
    if (status == Status::Ready)
    {
        status = rhi::ImportGraphBuffer(mDevice, mGraph, mField, field);
    }
    if (status == Status::Ready && isWholeField == false)
    {
        status = rhi::ImportGraphBuffer(mDevice, mGraph, mSchedule, schedule);
    }
    if (status == Status::Ready)
    {
        status = rhi::NextGraphVersion(mDevice, mGraph, field, written);
    }
    if (status == Status::Ready)
    {
        const rhi::GraphUse uses[]{
            {scene, rhi::GraphAccessMode::AccelerationStructureRead, 0, 0, rhi::RasterVisibility::Compute},
            {inputs, rhi::GraphAccessMode::StorageRead, 0, mInputBytes, rhi::RasterVisibility::Compute},
            {written, rhi::GraphAccessMode::StorageReadWrite, 0, FIELD_BYTES, rhi::RasterVisibility::Compute},
            {schedule,
             rhi::GraphAccessMode::StorageRead,
             mFrame * SCHEDULE_STRIDE_BYTES,
             SCHEDULE_ENTRY_BYTES,
             rhi::RasterVisibility::Compute},
        };
        const rhi::ComputeDispatch dispatch
        {
            .Pipeline = mPipeline,
            .Bindings = mBindings[mFrame],
            .Groups = {isWholeField == true ? PROBE_COUNT : BLOCK_COUNT, 1, 1},
        };
        rhi::GraphPassDescription pass;
        pass.Name = "Deferred/DDGI Refresh";
        pass.Uses = uses;
        constexpr usize USE_COUNT = sizeof(uses) / sizeof(uses[0]);
        // The schedule comes last because a whole-field refresh has none.
        pass.UseCount = isWholeField == true ? USE_COUNT - 1 : USE_COUNT;
        pass.Dispatch = &dispatch;
        status = rhi::AddGraphPass(mDevice, mGraph, pass);
    }
    if (status == Status::Ready)
    {
        status = rhi::AddGraphRoot(mDevice, mGraph, written, rhi::GraphRoot::History);
    }
    if (status == Status::Ready)
    {
        rhi::GraphReport report;
        status = rhi::CompileOrderedGraph(mDevice, mGraph, report);
    }
    mHasFrame = status == Status::Ready;
    return status;
}

Status DynamicDiffuse::Encode(rhi::SurfaceHandle surface) noexcept
{
    if (mIsActive == false || IsRefreshing() == false)
    {
        return Status::Ready;
    }
    if (mHasFrame == false)
    {
        return Status::NotReady;
    }
    const Status status = rhi::EncodeOrderedGraph(mDevice, surface, mGraph);
    if (status == Status::Ready)
    {
        mHasFrame = false;
        ++mFrame;
    }
    return status;
}

bool DynamicDiffuse::IsRefreshing() const noexcept
{
    return mIsActive == true && mFrame < mFrameCount;
}

rhi::RasterBindingResource DynamicDiffuse::GetField() const noexcept
{
    return { .Buffer = mField, .Size = mIsActive == true ? FIELD_BYTES : 0 };
}
} // namespace ludus::graphics::renderer::internal
