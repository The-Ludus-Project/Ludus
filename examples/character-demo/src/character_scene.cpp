#include "character_scene.h"

#include "motion_view.h"
#include "renderer_composite.h"
#include "renderer_compute_skinning.h"
#include "renderer_flat.h"
#include "renderer_lit.h"
#include "renderer_lit_shadow.h"
#include "renderer_lit_skinned.h"
#include "renderer_lit_skinned_shadow.h"
#include "renderer_motion.h"
#include "renderer_motion_computed.h"
#include "renderer_motion_skinned.h"
#include "renderer_output.h"
#include "renderer_shadow.h"

#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>

#include <ludus/graphics/rhi/lifetime.h>

#include <cmath>

namespace ludus::character_demo
{
namespace
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::StaticArray;
using foundation::uint16;
using foundation::uint8;
using rhi::RasterStatus;
namespace math = foundation::math;
namespace shaders = ludus::shaders;
constexpr foundation::logging::LogCategory SCENE_LOG{"CharacterScene"};

/// Startup deadline for one shader, texture or mesh; software adapters compile slowly.
constexpr uint64 SETUP_TIMEOUT_NANOSECONDS = 60 * foundation::time::NANOSECONDS_PER_SECOND;
/// Views, snapshots and atlases of the presented pose, its replacement and two frames still in flight.
constexpr uint32 RETAINED_FRAMES = 4;
constexpr uint32 VIEWS_PER_FRAME = 2; ///< One camera view and one directional shadow region.
constexpr uint32 SKIN_LEVELS = 2;
constexpr uint32 SCENE_OBJECTS = 8;
constexpr uint32 SCENE_MESHES = 4;
/// Identity of the one cooked character for the motion history.
constexpr uint64 ASSET_GENERATION = 1;

constexpr float32 FLOOR_HALF_EXTENT_METRES = 40;
constexpr uint32 FLOOR_TEXTURE_SIZE = 256;
constexpr uint32 FLOOR_TEXTURE_LEVELS = 9;
/// One texture repeat covers two by two checks of one metre.
constexpr float32 FLOOR_REPEATS_PER_METRE = 0.5F;
constexpr uint32 FLOOR_LINE_TEXELS = 2;
constexpr uint32 FLOOR_CHECK_TEXELS = FLOOR_TEXTURE_SIZE / 2;
constexpr uint8 FLOOR_DARK_CODE = 118;
constexpr uint8 FLOOR_LIGHT_CODE = 138;
constexpr uint8 FLOOR_LINE_CODE = 84;
constexpr uint8 OPAQUE_CODE = 255;
constexpr usize RGBA_CHANNELS = 4;

constexpr math::Vector4 SKIN_TINT{0.62F, 0.45F, 0.36F, 1};
constexpr float32 SKIN_ROUGHNESS = 0.6F;
constexpr math::Vector4 TOOL_TINT{0.09F, 0.16F, 0.24F, 1};
constexpr float32 TOOL_ROUGHNESS = 0.35F;
constexpr float32 FLOOR_ROUGHNESS = 0.9F;

constexpr uint32 SHADOW_TEXELS = 1024;
constexpr float32 SHADOW_HALF_EXTENT_METRES = 1.5F;
constexpr float32 SHADOW_TOP_METRES = 2.1F;
constexpr float32 SHADOW_BOTTOM_METRES = -0.05F;
constexpr float32 SHADOW_BIAS = 0.0025F;
constexpr math::Vector3 SUN_DIRECTION{-0.45F, -0.8F, 0.4F};
constexpr float32 SUN_LUX = 3.2F;
constexpr math::Vector3 SKY_IRRADIANCE{0.42F, 0.5F, 0.62F};
constexpr float32 GROUND_IRRADIANCE_SCALE = 0.45F;
constexpr usize COLOR_CHANNELS = 3;
constexpr StaticArray<float32, COLOR_CHANNELS> SKY_COLOR{{0.30F, 0.37F, 0.46F}};

constexpr float32 FIELD_OF_VIEW_RADIANS = 0.75F;
constexpr float32 NEAR_METRES = 0.05F;
constexpr float32 FAR_METRES = 80;
constexpr float32 CAMERA_TARGET_METRES = 0.95F;
/// The distant level's largest surface error on screen, in pixels, where it takes over.
constexpr float32 DISTANT_LEVEL_ERROR_PIXELS = 1;
/// Switch size beyond any projection, for inspecting the distant level.
constexpr float32 FORCED_LEVEL_PIXELS = 1e6F;
/// Colour per unit of UV motion.
constexpr float32 MOTION_VIEW_GAIN = 25;
constexpr uint32 FULLSCREEN_VERTICES = 3;

rr::DirectLight MakeSun() noexcept
{
    rr::DirectLight sun;
    sun.SourceId = 1;
    sun.Intensity = SUN_LUX;
    sun.Direction = SUN_DIRECTION;
    return sun;
}
bool IsAccepted(RasterStatus status) noexcept
{
    return status == RasterStatus::Ready || status == RasterStatus::Pending;
}
bool HasFailed(RasterStatus status, std::string_view step) noexcept
{
    if (IsAccepted(status) == true)
    {
        return false;
    }
    LUDUS_LOG_ERROR(SCENE_LOG, "{} failed with raster status {}.", step, static_cast<uint32>(status));
    return true;
}
/// Release a handle whose owner may already have been reset; a null handle needs nothing.
template <typename Handle>
void ReleaseQuietly(rr::Renderer& inoutRenderer, Handle& inoutHandle) noexcept
{
    (void)inoutRenderer.Release(inoutHandle);
    inoutHandle = {};
}
uint8 GetFloorCode(uint32 x, uint32 y) noexcept
{
    const bool isLine = x % FLOOR_CHECK_TEXELS < FLOOR_LINE_TEXELS || y % FLOOR_CHECK_TEXELS < FLOOR_LINE_TEXELS;
    const bool isLight = ((x / FLOOR_CHECK_TEXELS) + (y / FLOOR_CHECK_TEXELS)) % 2 == 0;
    return isLine == true ? FLOOR_LINE_CODE : (isLight == true ? FLOOR_LIGHT_CODE : FLOOR_DARK_CODE);
}
} // namespace

template <typename Poll>
bool CharacterScene::waitFor(RasterStatus status, std::string_view step, const Poll& poll) noexcept
{
    const uint64 start = foundation::time::NowTicks();
    while (status == RasterStatus::Pending && foundation::time::NowTicks() - start < SETUP_TIMEOUT_NANOSECONDS)
    {
        foundation::threading::YieldThread();
        if (rhi::PollLifetime(mDevice) != RasterStatus::Ready)
        {
            LUDUS_LOG_ERROR(SCENE_LOG, "The graphics device was lost during {}.", step);
            return false;
        }
        status = poll();
    }
    if (status != RasterStatus::Ready)
    {
        LUDUS_LOG_ERROR(SCENE_LOG, "{} ended with raster status {}.", step, static_cast<uint32>(status));
    }
    return status == RasterStatus::Ready;
}

bool CharacterScene::TryInitialize(rhi::DeviceHandle device,
                                   const content::procedural::HumanRig& rig,
                                   uint32 width,
                                   uint32 height,
                                   bool shouldCompute,
                                   bool hasFormation,
                                   const CharacterMotion* frozenPoseOrNull) noexcept
{
    mDevice = device;
    mHasCompute = shouldCompute;
    mHasFormation = hasFormation;
    if (frozenPoseOrNull != nullptr && (&frozenPoseOrNull->GetRig() != &rig || frozenPoseOrNull->GetReport().Tick == 0))
    {
        return false;
    }
    mFrozenTick = frozenPoseOrNull == nullptr ? 0 : frozenPoseOrNull->GetReport().Tick;
    if (createPrograms() == false || createMeshes(rig, frozenPoseOrNull) == false || createFloorTexture() == false ||
        createMotionPipelines() == false || TryResize(width, height) == false)
    {
        return false;
    }
    for (usize i = 0; i < ITEM_COUNT; ++i)
    {
        rr::MaterialVersion& material = mCasterMaterials[i];
        if (waitFor(createMaterial(static_cast<Item>(i), {}, material), "Caster material", [&] {
                return mRenderer.GetStatus(material);
            }) == false)
        {
            return false;
        }
    }
    return true;
}

bool CharacterScene::createPrograms() noexcept
{
    rr::Limits limits;
    limits.Meshes = SCENE_MESHES;
    limits.Snapshots = RETAINED_FRAMES * 2;
    limits.Views = RETAINED_FRAMES * VIEWS_PER_FRAME;
    limits.Objects = mHasFormation == true ? FORMATION_DRAWS : SCENE_OBJECTS;
    limits.Materials =
        (mHasFormation == true ? FORMATION_DRAWS : static_cast<uint32>(ITEM_COUNT)) * (RETAINED_FRAMES + 1);
    limits.ShadowAtlases = RETAINED_FRAMES;
    limits.SkinPoses = RETAINED_FRAMES * SKIN_LEVELS;
    const rhi::RasterShaderDescription skinnedMotion =
        mHasCompute == true ? shaders::renderer_motion_computed::Vertex() : shaders::renderer_motion_skinned::Vertex();
    return waitFor(mRenderer.Initialize(mDevice,
                                        shaders::renderer_flat::Vertex(),
                                        shaders::renderer_flat::Fragment(),
                                        limits),
                   "Renderer setup",
                   [&] { return mRenderer.Poll(); }) == true &&
           waitFor(mRenderer.InitializeViews(shaders::renderer_composite::Vertex(),
                                             shaders::renderer_composite::Fragment()),
                   "View setup",
                   [&] { return mRenderer.PollViews(); }) == true &&
           waitFor(mRenderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                                shaders::renderer_output::Fragment(),
                                                shaders::renderer_shadow::Fragment()),
                   "Lighting setup",
                   [&] { return mRenderer.PollLighting(); }) == true &&
           (mHasCompute == false ||
            waitFor(mRenderer.InitializeComputeSkinning(shaders::renderer_compute_skinning::Compute()),
                    "Compute skinning (use --raster-skinning on unsupported devices)",
                    [&] { return mRenderer.PollComputeSkinning(); }) == true) &&
           waitFor(mRenderer.InitializeMotion(shaders::renderer_motion::Vertex(),
                                              shaders::renderer_motion::Fragment(),
                                              &skinnedMotion),
                   "Motion setup",
                   [&] { return mRenderer.PollMotion(); }) == true &&
           waitFor(mRenderer.PrewarmLitProgram(shaders::renderer_lit::Vertex(),
                                               shaders::renderer_lit::Fragment(),
                                               shaders::renderer_lit_shadow::Fragment(),
                                               mRigidProgram),
                   "Rigid material program",
                   [&] { return mRenderer.GetStatus(mRigidProgram); }) == true &&
           (mHasCompute == true || waitFor(mRenderer.PrewarmLitProgram(shaders::renderer_lit_skinned::Vertex(),
                                                                       shaders::renderer_lit_skinned::Fragment(),
                                                                       shaders::renderer_lit_skinned_shadow::Fragment(),
                                                                       mSkinnedProgram),
                                           "Skinned material program",
                                           [&] { return mRenderer.GetStatus(mSkinnedProgram); }) == true);
}

bool CharacterScene::createMeshes(const content::procedural::HumanRig& rig,
                                  const CharacterMotion* frozenPoseOrNull) noexcept
{
    if (rig.Levels.GetSize() < LEVEL_COUNT)
    {
        LUDUS_LOG_ERROR(SCENE_LOG, "The rig needs a full and a distant mesh level; it has {}.", rig.Levels.GetSize());
        return false;
    }
    // The rig bounds the distant level's error in metres; the switch size keeps it below one pixel.
    math::Vector3 low = rig.Levels[0].Positions[0];
    math::Vector3 high = low;
    for (const math::Vector3& position : rig.Levels[0].Positions)
    {
        low = {math::Min(low.X, position.X), math::Min(low.Y, position.Y), math::Min(low.Z, position.Z)};
        high = {math::Max(high.X, position.X), math::Max(high.Y, position.Y), math::Max(high.Z, position.Z)};
    }
    mDistantLevelPixels =
        math::Length(high - low) / static_cast<float32>(rig.Tolerances.LevelDistance) * DISTANT_LEVEL_ERROR_PIXELS;
    Array<math::Vector3> normals;
    Array<rr::SkinInfluence> influences;
    for (usize level = 0; level < LEVEL_COUNT; ++level)
    {
        const content::procedural::HumanSkinLevel& source = rig.Levels[level];
        if (TryComputeNormals({source.Positions.GetData(), source.Positions.GetSize()},
                              {source.Indices.GetData(), source.Indices.GetSize()},
                              normals) == false ||
            influences.TryResize(source.Vertices.GetSize()) == false)
        {
            return false;
        }
        static_assert(content::procedural::MAX_HUMAN_INFLUENCES <= rr::MAX_SKIN_INFLUENCES);
        for (usize i = 0; i < source.Vertices.GetSize(); ++i)
        {
            influences[i] = {};
            for (usize k = 0; k < content::procedural::MAX_HUMAN_INFLUENCES; ++k)
            {
                influences[i].Palette[k] = source.Vertices[i].Palette[k];
                influences[i].Weights[k] = source.Vertices[i].Weights[k];
            }
        }
        rr::MeshDescription description
        {
            .Positions = source.Positions.GetData(),
            .VertexCount = source.Positions.GetSize(),
            .Indices = source.Indices.GetData(),
            .IndexCount = source.Indices.GetSize(),
            .Normals = normals.GetData(),
        };
        Array<math::Vector3> posedPositions;
        if (frozenPoseOrNull == nullptr)
        {
            description.SkinInfluences = influences.AsView();
            description.SkinPaletteSize = static_cast<uint32>(source.Binding.GetPaletteSize());
        }
        else
        {
            if (posedPositions.TryResize(description.VertexCount) == false ||
                influences.GetSize() != description.VertexCount)
            {
                return false;
            }
            for (usize i = 0; i < description.VertexCount; ++i)
            {
                // Match the renderer upload normalization before invoking the raw-weight CPU oracle.
                rr::SkinInfluence normalized = influences[i];
                float32 sum = 0;
                for (const float32 weight : normalized.Weights)
                {
                    sum += weight;
                }
                if (math::Abs(sum - 1) > rr::SKIN_WEIGHT_SUM_TOLERANCE)
                {
                    return false;
                }
                for (float32& weight : normalized.Weights)
                {
                    weight /= sum;
                }
                rr::SkinnedVertex posed;
                if (rr::TrySkinVertex(normalized,
                                      frozenPoseOrNull->GetPalette(level),
                                      {source.Positions[i], normals[i]},
                                      posed) == false)
                {
                    return false;
                }
                posedPositions[i] = posed.Position;
                normals[i] = posed.Normal;
            }
            description.Positions = posedPositions.GetData();
        }
        rr::Mesh& mesh = mLevels[level];
        if (waitFor(mRenderer.CreateMesh(description, mesh), "Character mesh", [&] {
                return mRenderer.GetStatus(mesh);
            }) == false)
        {
            return false;
        }
    }
    PropMesh prop;
    return TryMakeTool(prop) == true && createProp(prop, mTool) == true &&
           TryMakeFloor(FLOOR_HALF_EXTENT_METRES, prop) == true && createProp(prop, mFloor) == true;
}

bool CharacterScene::createProp(const PropMesh& prop, rr::Mesh& outMesh) noexcept
{
    const rr::MeshDescription description
    {
        .Positions = prop.Positions.GetData(),
        .VertexCount = prop.Positions.GetSize(),
        .Indices = prop.Indices.GetData(),
        .IndexCount = prop.Indices.GetSize(),
        .Texcoords = prop.Uvs.GetData(),
        .Normals = prop.Normals.GetData(),
    };
    return waitFor(mRenderer.CreateMesh(description, outMesh), "Prop mesh", [&] {
        return mRenderer.GetStatus(outMesh);
    });
}

bool CharacterScene::createFloorTexture() noexcept
{
    // Mips keep the one-metre grid stable where the floor recedes; each texel averages the four above it.
    StaticArray<rhi::TextureMipUpload, FLOOR_TEXTURE_LEVELS> mips{};
    usize bytes = 0;
    for (usize level = 0; level < FLOOR_TEXTURE_LEVELS; ++level)
    {
        const usize size = usize{FLOOR_TEXTURE_SIZE} >> level;
        mips[level] = { .Offset = bytes, .RowPitch = size * RGBA_CHANNELS };
        bytes += size * size * RGBA_CHANNELS;
    }
    Array<uint8> texels;
    if (texels.TryResize(bytes) == false)
    {
        return false;
    }
    for (usize level = 0; level < FLOOR_TEXTURE_LEVELS; ++level)
    {
        const usize size = usize{FLOOR_TEXTURE_SIZE} >> level;
        for (usize i = 0; i < size * size; ++i)
        {
            const usize x = i % size;
            const usize y = i / size;
            uint32 code = GetFloorCode(static_cast<uint32>(x), static_cast<uint32>(y));
            if (level > 0)
            {
                const rhi::TextureMipUpload& finer = mips[level - 1];
                const uint8* first = texels.GetData() + finer.Offset + y * 2 * finer.RowPitch + x * 2 * RGBA_CHANNELS;
                const uint8* second = first + finer.RowPitch;
                const uint32 sum = uint32{first[0]} + first[RGBA_CHANNELS] + second[0] + second[RGBA_CHANNELS];
                code = (sum + 2) / RGBA_CHANNELS;
            }
            uint8* texel = texels.GetData() + mips[level].Offset + i * RGBA_CHANNELS;
            texel[0] = static_cast<uint8>(code);
            texel[1] = static_cast<uint8>(code);
            texel[2] = static_cast<uint8>(code);
            texel[RGBA_CHANNELS - 1] = OPAQUE_CODE;
        }
    }
    const rhi::TextureDescription description
    {
        .Width = FLOOR_TEXTURE_SIZE,
        .Height = FLOOR_TEXTURE_SIZE,
        .Format = rhi::RasterFormat::Rgba8Srgb,
        .MipLevels = FLOOR_TEXTURE_LEVELS,
    };
    return waitFor(rhi::CreateTexture(mDevice,
                                      description,
                                      {
                                          .Bytes = {texels.GetData(), texels.GetSize()},
                                          .Mips = {mips.GetData(), mips.GetSize()},
                                      },
                                      mFloorTexture),
                   "Floor texture",
                   [&] { return rhi::GetStatus(mDevice, mFloorTexture); });
}

RasterStatus CharacterScene::createMaterial(Item item, rr::ShadowAtlas atlas, rr::MaterialVersion& outMaterial) noexcept
{
    const rr::DirectLight sun = MakeSun();
    rr::LitMaterialDescription description;
    description.Lights = &sun;
    description.LightCount = 1;
    description.EnvironmentIrradiance = SKY_IRRADIANCE;
    description.EnvironmentGroundScale = GROUND_IRRADIANCE_SCALE;
    description.Shadows = atlas;
    switch (item)
    {
        case Item::Character:
            description.Surface.Tint = SKIN_TINT;
            description.Roughness = SKIN_ROUGHNESS;
            break;
        case Item::Tool:
            description.Surface.Tint = TOOL_TINT;
            description.Roughness = TOOL_ROUGHNESS;
            break;
        default:
            description.Surface.Texture = mFloorTexture;
            description.Surface.UvTransform = {FLOOR_REPEATS_PER_METRE, FLOOR_REPEATS_PER_METRE, 0, 0};
            description.Surface.Sampler =
            {
                .Filter = rhi::RasterFilter::Linear,
                .U = rhi::RasterAddress::Repeat,
                .V = rhi::RasterAddress::Repeat,
                .MipFilter = rhi::RasterMipFilter::Linear,
            };
            description.Roughness = FLOOR_ROUGHNESS;
            break;
    }
    rr::LightSelection selection;
    return mRenderer.CreateLitMaterial(
        item == Item::Character && mFrozenTick == 0 && mHasCompute == false ? mSkinnedProgram : mRigidProgram,
        description,
        outMaterial,
        selection);
}

bool CharacterScene::createMotionPipelines() noexcept
{
    const rhi::RasterShaderDescription fragmentDescription = shaders::motion_view::Fragment();
    rhi::RasterShaderHandle vertex;
    rhi::RasterShaderHandle fragment;
    if (waitFor(rhi::CreateRasterShader(mDevice, shaders::motion_view::Vertex(), vertex),
                "Motion view vertex shader",
                [&] { return rhi::GetStatus(mDevice, vertex); }) == false ||
        waitFor(rhi::CreateRasterShader(mDevice, fragmentDescription, fragment),
                "Motion view shader",
                [&] { return rhi::GetStatus(mDevice, fragment); }) == false ||
        HasFailed(rhi::CreateBindingLayout(mDevice, fragmentDescription.Bindings, mMotionLayout), "Motion layout") ==
            true)
    {
        return false;
    }
    constexpr StaticArray<float32, RGBA_CHANNELS> UNIFORMS{{MOTION_VIEW_GAIN, 0, 0, 0}};
    // Index buffers are sized in whole words, so one unused index pads the triangle.
    constexpr StaticArray<uint16, FULLSCREEN_VERTICES + 1> INDICES{{0, 1, 2, 0}};
    const bool hasBuffers =
        HasFailed(rhi::CreateBuffer(mDevice,
                                    { .Role = rhi::BufferRole::Uniform, .Size = sizeof(UNIFORMS) },
                                    {reinterpret_cast<const uint8*>(UNIFORMS.GetData()), sizeof(UNIFORMS)},
                                    mMotionUniforms),
                  "Motion uniforms") == false &&
        HasFailed(rhi::CreateBuffer(mDevice,
                                    { .Role = rhi::BufferRole::Index16, .Size = sizeof(INDICES) },
                                    {reinterpret_cast<const uint8*>(INDICES.GetData()), sizeof(INDICES)},
                                    mMotionIndices),
                  "Motion indices") == false;
    if (hasBuffers == false)
    {
        return false;
    }
    rhi::RasterPipelineDescription description;
    description.Vertex = vertex;
    description.Fragment = fragment;
    description.Layout = mMotionLayout;
    description.Target = rhi::RasterTarget::Rgba8Unorm;
    if (waitFor(rhi::CreateRasterPipeline(mDevice, description, mMotionOffscreen), "Motion capture pipeline", [&] {
            return rhi::GetStatus(mDevice, mMotionOffscreen);
        }) == false)
    {
        return false;
    }
    description.Target = rhi::RasterTarget::Surface;
    const bool isReady = waitFor(rhi::CreateRasterPipeline(mDevice, description, mMotionSurface),
                                 "Motion window pipeline",
                                 [&] { return rhi::GetStatus(mDevice, mMotionSurface); });
    (void)rhi::Destroy(mDevice, vertex);
    (void)rhi::Destroy(mDevice, fragment);
    return isReady;
}

void CharacterScene::releaseTargets() noexcept
{
    ReleaseQuietly(mRenderer, mPresentation);
    (void)rhi::Destroy(mDevice, mMotionBindings);
    (void)rhi::Destroy(mDevice, mColor);
    (void)rhi::Destroy(mDevice, mMotion);
    mMotionBindings = {};
    mColor = {};
    mMotion = {};
}

bool CharacterScene::TryResize(uint32 width, uint32 height) noexcept
{
    if (width == 0 || height == 0 || (width == mWidth && height == mHeight))
    {
        return true;
    }
    releaseTargets();
    rhi::DeviceInfo info;
    if (rhi::GetDeviceInfo(mDevice, info) != rhi::DeviceStatus::Ready)
    {
        return false;
    }
    const rhi::RasterFormat colorFormat =
        info.Profile.Raster.HdrColor == true ? rhi::RasterFormat::Rgba16Float : rhi::RasterFormat::Rgba8Unorm;
    const auto createTarget = [&](rhi::RasterFormat format, rhi::TextureHandle& outTexture) noexcept -> bool {
        const rhi::TextureDescription description
        {
            .Width = width,
            .Height = height,
            .Format = format,
            .Attachment = true,
        };
        return waitFor(rhi::CreateTexture(mDevice, description, {}, outTexture), "Scene target", [&] {
            return rhi::GetStatus(mDevice, outTexture);
        });
    };
    // Motion offsets need a float target; DrawMotionView accepts no other format.
    if (createTarget(colorFormat, mColor) == false || createTarget(rhi::RasterFormat::Rgba16Float, mMotion) == false)
    {
        return false;
    }
    rr::ViewMapping mapping;
    const rr::VirtualScreen screen{static_cast<float32>(width), static_cast<float32>(height)};
    if (HasFailed(rr::ResolveViewMapping(screen, {0, 0, width, height}, width, height, mapping), "View mapping") ==
        true)
    {
        return false;
    }
    const rr::LightingOutput output
    {
        .Curve = rr::ToneCurve::PbrNeutral,
        .Antialiasing = rr::SpatialAntialiasing::Balanced,
    };
    if (waitFor(mRenderer.PrepareLightingPresentation(mColor, mapping, output, mPresentation), "Presentation", [&] {
            return mRenderer.GetStatus(mPresentation);
        }) == false)
    {
        return false;
    }
    StaticArray<rhi::RasterBindingResource, 2> resources{};
    const BorrowedView<const rhi::RasterBinding> bindings = shaders::motion_view::Fragment().Bindings;
    for (usize i = 0; i < resources.GetSize(); ++i)
    {
        resources[i].Binding = bindings[i].Binding;
        if (bindings[i].Kind == rhi::RasterBindingKind::UniformBuffer)
        {
            resources[i].Buffer = mMotionUniforms;
            resources[i].Size = sizeof(float32) * RGBA_CHANNELS;
        }
        else if (HasFailed(rhi::CreateTextureView(mDevice, mMotion, resources[i].Texture), "Motion image") == true)
        {
            return false;
        }
    }
    if (HasFailed(
            rhi::CreateBindingSet(mDevice, mMotionLayout, {resources.GetData(), resources.GetSize()}, mMotionBindings),
            "Motion bindings") == true)
    {
        return false;
    }
    // The binding set retains the views it was created from.
    for (rhi::RasterBindingResource& resource : resources)
    {
        (void)rhi::Destroy(mDevice, resource.Texture);
    }
    mWidth = width;
    mHeight = height;
    return true;
}

bool CharacterScene::describeCamera(const SceneCamera& camera, rr::ViewDescription& outView) const noexcept
{
    const math::Vector3 target = mCandidate.MeshToWorld.Translation + math::Vector3{0, CAMERA_TARGET_METRES, 0};
    const float32 horizontal = camera.Distance * std::cos(camera.PitchRadians);
    const math::Vector3 eye = target + math::Vector3{horizontal * std::sin(camera.YawRadians),
                                                     camera.Distance * std::sin(camera.PitchRadians),
                                                     horizontal * std::cos(camera.YawRadians)};
    math::Matrix4 projection;
    math::Matrix4 worldToView;
    if (math::TryPerspectiveReverseZ(FIELD_OF_VIEW_RADIANS,
                                     static_cast<float32>(mWidth) / static_cast<float32>(mHeight),
                                     NEAR_METRES,
                                     FAR_METRES,
                                     projection) != math::MathStatus::Success ||
        math::TryLookAt(eye, target, {0, 1, 0}, worldToView) != math::MathStatus::Success)
    {
        LUDUS_LOG_ERROR(SCENE_LOG, "The follow camera has no finite projection.");
        return false;
    }
    outView = {};
    outView.WorldToClip = projection * worldToView;
    outView.CameraPosition = eye;
    outView.CameraForward = target - eye;
    outView.Depth = rr::DepthConvention::ReverseZ;
    outView.EnableLod = mHasFormation == false;
    outView.LodWidth = mWidth;
    outView.LodHeight = mHeight;
    outView.ShouldPrepareMotion = true;
    outView.HasPreviousCamera = mPresented.Tick != 0;
    outView.PreviousWorldToClip = mPreviousCamera;
    return true;
}

bool CharacterScene::beginCandidate(const CharacterMotion& motion, const SceneCamera& camera) noexcept
{
    if (motion.GetPalette(0).IsEmpty() == true)
    {
        return false;
    }
    Candidate& next = mCandidate;
    next.Tick = motion.GetReport().Tick;
    next.MeshToWorld = motion.GetMeshToWorld();
    next.ToolToWorld = motion.GetToolToWorld();
    if ((mFrozenTick != 0 && next.Tick != mFrozenTick) || describeCamera(camera, next.Camera) == false)
    {
        return false;
    }
    if (mPresented.Tick < motion.GetReport().LastSkippedTick)
    {
        ResetHistory();
        next.Camera.HasPreviousCamera = false;
    }
    const math::Affine3* previousOrNull = mHistory.GetTransformOrNull(ASSET_GENERATION);
    for (usize i = 0; i < ITEM_COUNT; ++i)
    {
        rr::SceneItem& item = next.Drawn[i];
        item = {};
        item.SourceId = i + 1;
        item.Surface = mCasterMaterials[i];
        item.HasPreviousTransform = previousOrNull != nullptr;
    }
    rr::SceneItem& character = next.Drawn[static_cast<usize>(Item::Character)];
    character.Geometry = mLevels[0];
    if (mHasFormation == false)
    {
        character.LodGeometry = mLevels[1];
        character.LodPixels = camera.ShouldForceDistantLevel == true ? FORCED_LEVEL_PIXELS : mDistantLevelPixels;
        character.PreviousLod = GetPresentedLevel() != 0;
    }
    character.Transform = next.MeshToWorld;
    rr::SceneItem& tool = next.Drawn[static_cast<usize>(Item::Tool)];
    tool.Geometry = mTool;
    tool.Transform = next.ToolToWorld;
    next.Drawn[static_cast<usize>(Item::Floor)].Geometry = mFloor;
    if (previousOrNull != nullptr)
    {
        character.PreviousTransform = *previousOrNull;
        tool.PreviousTransform = mPreviousTool;
    }
    for (usize level = 0; level < LEVEL_COUNT; ++level)
    {
        const BorrowedView<const math::Affine3> palette = motion.GetPalette(level);
        Array<math::Affine3>& copy = next.Palettes[level];
        if (copy.TryResize(palette.GetSize()) == false)
        {
            return false;
        }
        for (usize i = 0; i < palette.GetSize(); ++i)
        {
            copy[i] = palette[i];
        }
        if (mFrozenTick != 0 || (mHasFormation == true && level != 0))
        {
            continue;
        }
        rr::SkinPoseDescription description{palette};
        if (mHasCompute == true && previousOrNull != nullptr)
        {
            const rr::SceneItem& previous = mPresented.Drawn[static_cast<usize>(Item::Character)];
            description.PreviousPose = level == 0 ? previous.Skin : previous.LodSkin;
        }
        else if (mHasCompute == false)
        {
            description.PreviousPalette = mHistory.GetPalette(ASSET_GENERATION, level, palette.GetSize());
        }
        rr::SkinPose& pose = level == 0 ? character.Skin : character.LodSkin;
        if (HasFailed(mRenderer.CreateSkinPose(mLevels[level], description, pose), "Skin pose") == true)
        {
            return false;
        }
    }
    mStage = Stage::Casters;
    return true;
}

bool CharacterScene::createSnapshot(rr::ShadowAtlas atlas, rr::Snapshot& outSnapshot) noexcept
{
    const Items& items = mCandidate.Drawn;
    if (mHasFormation == false)
    {
        return HasFailed(mRenderer.CreateSnapshot(items.GetData(), ITEM_COUNT, outSnapshot), "Character snapshot") ==
               false;
    }
    // Synchronized drill, separate world transforms and a shared pose.
    constexpr float32 SPACING_METRES = 1.5F;
    StaticArray<rr::SceneItem, FORMATION_DRAWS> formation{};
    constexpr usize SURFACE_COUNT = FORMATION_COLUMNS * 2;
    StaticArray<rr::MaterialVersion, SURFACE_COUNT> surfaces{};
    bool isReady = true;
    for (usize i = 0; i < FORMATION_COUNT && isReady == true; ++i)
    {
        const float32 x = static_cast<float32>(i % FORMATION_COLUMNS) - 0.5F * (FORMATION_COLUMNS - 1);
        const float32 z = static_cast<float32>(i / FORMATION_COLUMNS) - 0.5F * (FORMATION_ROWS - 1);
        const math::Vector3 offsetWorld = math::Vector3{x, 0, z} * SPACING_METRES;
        for (usize j = 0; j < 2; ++j)
        {
            const usize index = i * 2 + j;
            rr::SceneItem& item = formation[index];
            item = items[j];
            item.SourceId = index + 1;
            if (index < SURFACE_COUNT &&
                HasFailed(createMaterial(static_cast<Item>(j), atlas, surfaces[index]), "Formation surface") == true)
            {
                isReady = false;
                break;
            }
            item.Surface = surfaces[index % SURFACE_COUNT];
            item.Transform.Translation = item.Transform.Translation + offsetWorld;
            item.PreviousTransform.Translation = item.PreviousTransform.Translation + offsetWorld;
        }
    }
    formation[FORMATION_DRAWS - 1] = items[static_cast<usize>(Item::Floor)];
    formation[FORMATION_DRAWS - 1].SourceId = FORMATION_DRAWS;
    const bool hasSnapshot =
        isReady == true && HasFailed(mRenderer.CreateSnapshot(formation.GetData(), FORMATION_DRAWS, outSnapshot),
                                     "Formation snapshot") == false;
    for (rr::MaterialVersion& surface : surfaces)
    {
        ReleaseQuietly(mRenderer, surface);
    }
    return hasSnapshot;
}

bool CharacterScene::prepareAtlas() noexcept
{
    if (createSnapshot({}, mCandidate.Casters) == false)
    {
        return false;
    }
    constexpr float32 FORMATION_HALF_EXTENT_METRES = 16;
    const float32 halfExtent = mHasFormation == true ? FORMATION_HALF_EXTENT_METRES : SHADOW_HALF_EXTENT_METRES;
    const math::Vector3 center = mCandidate.MeshToWorld.Translation;
    const math::Aabb3 bounds{
        center + math::Vector3{-halfExtent, SHADOW_BOTTOM_METRES, -halfExtent},
        center + math::Vector3{halfExtent, SHADOW_TOP_METRES, halfExtent},
    };
    rr::ShadowRegion region;
    region.Light = MakeSun();
    region.Bias = SHADOW_BIAS;
    // One clear texel around the region is the atlas's gutter.
    region.Interior = {1, 1, SHADOW_TEXELS - 2, SHADOW_TEXELS - 2};
    return HasFailed(rr::BuildDirectionalShadowMatrix(bounds, SUN_DIRECTION, SHADOW_TEXELS - 2, region.WorldToClip),
                     "Shadow projection") == false &&
           HasFailed(mRenderer.PrepareShadowAtlas(mCandidate.Casters,
                                                  {SHADOW_TEXELS, SHADOW_TEXELS, &region, 1},
                                                  mCandidate.Atlas),
                     "Shadow atlas") == false;
}

bool CharacterScene::beginView() noexcept
{
    const rr::ShadowAtlas atlas = mCandidate.Atlas;
    for (usize i = 0; i < ITEM_COUNT; ++i)
    {
        rr::MaterialVersion shadowed;
        const RasterStatus status = createMaterial(static_cast<Item>(i), atlas, shadowed);
        if (HasFailed(status, "Shadowed material") == true)
        {
            return false;
        }
        mCandidate.Drawn[i].Surface = shadowed;
        mCandidate.HasShadowedMaterials[i] = true;
    }
    if (createSnapshot(atlas, mCandidate.Lit) == false ||
        HasFailed(mRenderer.PrepareView(mCandidate.Lit, mCandidate.Camera, mCandidate.View, mCandidate.Report),
                  "Lit view") == true)
    {
        return false;
    }
    mStage = Stage::View;
    return true;
}

bool CharacterScene::advance() noexcept
{
    if (mStage == Stage::Casters)
    {
        const rr::SceneItem& character = mCandidate.Drawn[static_cast<usize>(Item::Character)];
        const RasterStatus full = mFrozenTick == 0 ? mRenderer.GetStatus(character.Skin) : RasterStatus::Ready;
        const RasterStatus distant =
            mFrozenTick == 0 && mHasFormation == false ? mRenderer.GetStatus(character.LodSkin) : RasterStatus::Ready;
        if (HasFailed(full, "Skin pose") == true || HasFailed(distant, "Distant skin pose") == true)
        {
            return false;
        }
        if (full == RasterStatus::Pending || distant == RasterStatus::Pending)
        {
            return true;
        }
        if (mIsSinglePass == true)
        {
            return beginView();
        }
        if (mCandidate.HasAtlas == false && prepareAtlas() == false)
        {
            return false;
        }
        mCandidate.HasAtlas = true;
        const RasterStatus atlas = mRenderer.GetStatus(mCandidate.Atlas);
        if (HasFailed(atlas, "Shadow atlas") == true)
        {
            return false;
        }
        mStage = atlas == RasterStatus::Ready ? Stage::Drawable : Stage::Casters;
    }
    if (mStage == Stage::View)
    {
        const RasterStatus view = mRenderer.GetStatus(mCandidate.View);
        return HasFailed(view, "Lit view") == false &&
               (view == RasterStatus::Pending || mIsSinglePass == true || publish() == true);
    }
    return true;
}

bool CharacterScene::publish() noexcept
{
    releaseCandidate(mPresented);
    mPresented = foundation::Move(mCandidate);
    mCandidate = {};
    mStage = Stage::Idle;
    mPreviousTool = mPresented.ToolToWorld;
    mPreviousCamera = mPresented.Camera.WorldToClip;
    StaticArray<BorrowedView<const math::Affine3>, LEVEL_COUNT> palettes{};
    for (usize level = 0; level < LEVEL_COUNT; ++level)
    {
        palettes[level] = {mPresented.Palettes[level].GetData(), mPresented.Palettes[level].GetSize()};
    }
    return mHistory.TryCapture(ASSET_GENERATION, {palettes.GetData(), palettes.GetSize()}, mPresented.MeshToWorld);
}

void CharacterScene::releaseCandidate(Candidate& inoutCandidate) noexcept
{
    ReleaseQuietly(mRenderer, inoutCandidate.View);
    ReleaseQuietly(mRenderer, inoutCandidate.Lit);
    for (usize i = 0; i < ITEM_COUNT; ++i)
    {
        rr::MaterialVersion& surface = inoutCandidate.Drawn[i].Surface;
        if (inoutCandidate.HasShadowedMaterials[i] == true)
        {
            ReleaseQuietly(mRenderer, surface);
        }
        inoutCandidate.HasShadowedMaterials[i] = false;
    }
    ReleaseQuietly(mRenderer, inoutCandidate.Atlas);
    ReleaseQuietly(mRenderer, inoutCandidate.Casters);
    rr::SceneItem& character = inoutCandidate.Drawn[static_cast<usize>(Item::Character)];
    ReleaseQuietly(mRenderer, character.Skin);
    ReleaseQuietly(mRenderer, character.LodSkin);
}

bool CharacterScene::TryPrepare(const CharacterMotion& motion, const SceneCamera& camera) noexcept
{
    const bool isPrepared = (mStage != Stage::Idle || beginCandidate(motion, camera) == true) && advance() == true;
    if (isPrepared == false)
    {
        // Drop the rejected candidate and keep presenting the last Ready view.
        releaseCandidate(mCandidate);
        mCandidate = {};
        mStage = Stage::Idle;
    }
    return isPrepared;
}

bool CharacterScene::TryPrepareReplay(const CharacterMotion& motion,
                                      bool shouldDrawShadow,
                                      bool shouldCompareCompute) noexcept
{
    // For compute comparisons the single pass consumes a fresh pose with no atlas.
    // Keep the last shadowed view intact for the normal pipelined multipass draw.
    const uint32 draws = mHasFormation == true ? FORMATION_DRAWS : static_cast<uint32>(ITEM_COUNT);
    const auto poll = [&] {
        if (advance() == false)
        {
            return RasterStatus::Failed;
        }
        if (mIsSinglePass == true && mStage == Stage::View)
        {
            return mRenderer.GetStatus(mCandidate.View);
        }
        return mStage == Stage::View || mStage == Stage::Casters ? RasterStatus::Pending : RasterStatus::Ready;
    };
    if (waitFor(poll(), "Replay view", poll) == false || mStage != Stage::Idle)
    {
        return false;
    }
    if (mPresented.Tick != 0 &&
        (mPresented.Tick != motion.GetReport().Tick || mPresented.Report.Visible != draws ||
         mPresented.Report.Draws != draws || mPresented.Report.LodObjects != 0 || GetShadowFallbacks() != 0))
    {
        LUDUS_LOG_ERROR(SCENE_LOG, "Replay requires the full character, tool and floor. Use the neutral A5 fixture.");
        return false;
    }
    if (shouldDrawShadow == false && shouldCompareCompute == false)
    {
        return mPresented.Tick != 0;
    }
    mIsSinglePass = shouldDrawShadow == false;
    constexpr SceneCamera FORMATION_CAMERA{ .Distance = 31, .YawRadians = 0, .PitchRadians = 0.65F };
    return beginCandidate(motion, mHasFormation == true ? FORMATION_CAMERA : SceneCamera{}) == true &&
           waitFor(poll(), "Replay casters", poll) == true &&
           mStage == (mIsSinglePass == true ? Stage::View : Stage::Drawable) &&
           (mIsSinglePass == false || (mCandidate.Report.Visible == draws && mCandidate.Report.Draws == draws &&
                                       mCandidate.Report.LodObjects == 0));
}

bool CharacterScene::drawMotion(rhi::TextureHandle target, bool isDrawable) noexcept
{
    rhi::RasterPassDescription pass;
    pass.Color = mMotion;
    pass.Clear[2] = 1; // Marks pixels that belong to no object.
    if (isDrawable == true && HasFailed(mRenderer.DrawMotionView(mPresented.View, pass), "Motion pass") == true)
    {
        return false;
    }
    rhi::RasterPassDescription shown;
    shown.Color = target;
    if (HasFailed(rhi::BeginRasterPass(mDevice, shown), "Motion view pass") == true)
    {
        return false;
    }
    rhi::RasterDraw draw;
    draw.Pipeline = rhi::IsNull(target) == true ? mMotionSurface : mMotionOffscreen;
    draw.Bindings = mMotionBindings;
    draw.Indices = mMotionIndices;
    draw.IndexCount = FULLSCREEN_VERTICES;
    draw.VertexCount = FULLSCREEN_VERTICES;
    return isDrawable == false || HasFailed(rhi::DrawIndexed(mDevice, draw), "Motion view") == false;
}

bool CharacterScene::encodePose(rhi::SurfaceHandle surface, const Candidate& candidate) noexcept
{
    const rr::SceneItem& character = candidate.Drawn[static_cast<usize>(Item::Character)];
    return HasFailed(mRenderer.EncodeSkinning(character.Skin, surface), "Full skinning dispatch") == false &&
           (mHasFormation == true ||
            HasFailed(mRenderer.EncodeSkinning(character.LodSkin, surface), "Distant skinning dispatch") == false);
}

bool CharacterScene::TryDraw(rhi::SurfaceHandle surface, rhi::TextureHandle target, SceneOutput output) noexcept
{
    if (mStage == Stage::Drawable || mIsSinglePass == true)
    {
        const Candidate& next = mCandidate;
        if (mHasCompute == true && encodePose(surface, next) == false)
        {
            return false;
        }
        const uint32 capacity = mHasFormation == true ? FORMATION_DRAWS : SCENE_OBJECTS;
        if (mIsSinglePass == false &&
            HasFailed(mRenderer.DrawShadowAtlas(next.Atlas, capacity * 2), "Shadow pass") == true)
        {
            return false;
        }
        if (mIsSinglePass == false)
        {
            mStage = Stage::Drawn;
        }
    }
    const bool isDrawable = mPresented.Tick != 0;
    if (output == SceneOutput::Motion)
    {
        return drawMotion(target, isDrawable);
    }
    rhi::RasterPassDescription pass;
    pass.Color = mColor;
    for (usize i = 0; i < SKY_COLOR.GetSize(); ++i)
    {
        pass.Clear[i] = SKY_COLOR[i];
    }
    if (isDrawable == true &&
        HasFailed(mRenderer.DrawView(mIsSinglePass == true ? mCandidate.View : mPresented.View, pass), "Lit pass") ==
            true)
    {
        return false;
    }
    rhi::RasterPassDescription shown;
    shown.Color = target;
    if (isDrawable == false)
    {
        return HasFailed(rhi::BeginRasterPass(mDevice, shown), "Clear pass") == false;
    }
    return HasFailed(mRenderer.DrawLightingPresentation(mPresentation, shown), "Presentation pass") == false;
}

bool CharacterScene::TryFinishFrame() noexcept
{
    if (mIsSinglePass == true)
    {
        releaseCandidate(mCandidate);
        mCandidate = {};
        mIsSinglePass = false;
        mStage = Stage::Idle;
        return true;
    }
    if (mStage != Stage::Drawn)
    {
        return true;
    }
    if (beginView() == false || advance() == false)
    {
        releaseCandidate(mCandidate);
        mCandidate = {};
        mStage = Stage::Idle;
        return false;
    }
    return true;
}

void CharacterScene::ResetHistory() noexcept
{
    mHistory.Reset();
}
uint64 CharacterScene::GetPresentedTick() const noexcept
{
    return mPresented.Tick;
}
usize CharacterScene::GetPresentedLevel() const noexcept
{
    const rr::ViewReport& report = mPresented.Report;
    for (usize i = 0; i < report.Reported; ++i)
    {
        if (report.SourceIds[i] == static_cast<uint64>(Item::Character) + 1)
        {
            return report.SelectedLods[i] == true ? 1 : 0;
        }
    }
    return 0;
}
uint32 CharacterScene::GetShadowFallbacks() const noexcept
{
    return mPresented.Report.ShadowFallbacks;
}
void CharacterScene::Reset() noexcept
{
    releaseTargets();
    mCandidate = {};
    mPresented = {};
    mStage = Stage::Idle;
    mHistory.Reset();
    mRenderer.Reset();
    mIsSinglePass = false;
    (void)rhi::Destroy(mDevice, mMotionOffscreen);
    (void)rhi::Destroy(mDevice, mMotionSurface);
    (void)rhi::Destroy(mDevice, mMotionLayout);
    (void)rhi::Destroy(mDevice, mMotionUniforms);
    (void)rhi::Destroy(mDevice, mMotionIndices);
    (void)rhi::Destroy(mDevice, mFloorTexture);
    mWidth = 0;
    mHeight = 0;
}
} // namespace ludus::character_demo
