#include "internal/frame_admission.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/graphics/renderer/lighting.hpp>

namespace ludus::runtime::game_host
{
using namespace ludus::foundation;
namespace rr = graphics::renderer;
namespace rhi = graphics::rhi;
using game_api::RENDER_FRAME_AFFINE_ELEMENTS;
using game_api::RENDER_FRAME_LIGHT_CASTS_SHADOWS;
using game_api::RENDER_FRAME_MATRIX_ELEMENTS;
using game_api::RENDER_FRAME_NO_RESOURCE;
using game_api::RENDER_FRAME_VECTOR_ELEMENTS;
using game_api::RenderFrameCamera;
using game_api::RenderFrameDepth;
using game_api::RenderFrameDraw;
using game_api::RenderFrameLight;
using game_api::RenderFrameLightKind;
using game_api::RenderFrameResource;
using game_api::RenderFrameResourceKind;

namespace
{
/// Largest camera coordinate the renderer accepts for lit shading, in metres (ViewDescription::CameraPosition).
constexpr float32 MAX_CAMERA_COORDINATE_METRES = 1000000.0F;
/// Matrix columns and rows of a 4x4 transform.
constexpr usize MATRIX_DIMENSION = 4;
/// Linear columns of an affine record; the translation follows them.
constexpr usize AFFINE_LINEAR_COLUMNS = 3;
/// FNV-1a 64-bit offset basis and prime, used only to compare successive snapshots.
constexpr uint64 DIGEST_OFFSET_BASIS = 14695981039346656037ULL;
constexpr uint64 DIGEST_PRIME = 1099511628211ULL;

struct Digest final
{
    uint64 Value = DIGEST_OFFSET_BASIS;

    void Add(const void* bytes, usize count) noexcept
    {
        const uint8* data = static_cast<const uint8*>(bytes);
        for (usize i = 0; i < count; ++i)
        {
            Value = (Value ^ data[i]) * DIGEST_PRIME;
        }
    }
    template <typename Record>
    void AddValue(const Record& value) noexcept
    {
        Add(&value, sizeof(value));
    }
};

bool AreFinite(const float32* values, usize count) noexcept
{
    for (usize i = 0; i < count; ++i)
    {
        if (math::IsFinite(values[i]) == false)
        {
            return false;
        }
    }
    return true;
}

math::Vector3 ToVector(const float32 (&values)[RENDER_FRAME_VECTOR_ELEMENTS]) noexcept
{
    return {values[0], values[1], values[2]};
}

bool IsValidCamera(const RenderFrameCamera& camera) noexcept
{
    const math::Vector3 forward = ToVector(camera.ForwardWorld);
    return AreFinite(camera.WorldToClip, RENDER_FRAME_MATRIX_ELEMENTS) == true &&
           AreFinite(camera.PositionWorld, RENDER_FRAME_VECTOR_ELEMENTS) == true &&
           AreFinite(camera.ForwardWorld, RENDER_FRAME_VECTOR_ELEMENTS) == true &&
           math::Abs(camera.PositionWorld[0]) <= MAX_CAMERA_COORDINATE_METRES &&
           math::Abs(camera.PositionWorld[1]) <= MAX_CAMERA_COORDINATE_METRES &&
           math::Abs(camera.PositionWorld[2]) <= MAX_CAMERA_COORDINATE_METRES && math::Dot(forward, forward) > 0 &&
           (camera.Depth == static_cast<uint32>(RenderFrameDepth::Conventional) ||
            camera.Depth == static_cast<uint32>(RenderFrameDepth::ReverseZ)) &&
           camera.Reserved == 0;
}

rr::ViewDescription MakeView(const RenderFrameCamera& camera) noexcept
{
    rr::ViewDescription view;
    for (usize column = 0; column < MATRIX_DIMENSION; ++column)
    {
        const float32* source = &camera.WorldToClip[column * MATRIX_DIMENSION];
        view.WorldToClip.Columns[column] = math::Vector4{source[0], source[1], source[2], source[MATRIX_DIMENSION - 1]};
    }
    view.CameraPosition = ToVector(camera.PositionWorld);
    view.CameraForward = ToVector(camera.ForwardWorld);
    view.Depth = camera.Depth == static_cast<uint32>(RenderFrameDepth::ReverseZ) ? rr::DepthConvention::ReverseZ
                                                                                 : rr::DepthConvention::Conventional;
    return view;
}

math::Affine3 ToAffine(const float32 (&values)[RENDER_FRAME_AFFINE_ELEMENTS]) noexcept
{
    math::Affine3 transform;
    for (usize column = 0; column < AFFINE_LINEAR_COLUMNS; ++column)
    {
        const float32* source = &values[column * RENDER_FRAME_VECTOR_ELEMENTS];
        transform.Columns[column] = {source[0], source[1], source[2]};
    }
    const float32* translation = &values[AFFINE_LINEAR_COLUMNS * RENDER_FRAME_VECTOR_ELEMENTS];
    transform.Translation = {translation[0], translation[1], translation[2]};
    return transform;
}

bool IsValidLight(const RenderFrameLight& light) noexcept
{
    const bool isKnownKind = light.Kind <= static_cast<uint32>(RenderFrameLightKind::Spot);
    const bool areFinite = AreFinite(light.Color, RENDER_FRAME_VECTOR_ELEMENTS) == true &&
                           AreFinite(light.PositionWorld, RENDER_FRAME_VECTOR_ELEMENTS) == true &&
                           AreFinite(light.DirectionWorld, RENDER_FRAME_VECTOR_ELEMENTS) == true &&
                           math::IsFinite(light.Intensity) == true && math::IsFinite(light.Range) == true &&
                           math::IsFinite(light.InnerCos) == true && math::IsFinite(light.OuterCos) == true &&
                           math::IsFinite(light.IntensityScale) == true &&
                           math::IsFinite(light.AngularRadiusRadians) == true;
    if (isKnownKind == false || areFinite == false || (light.Flags & ~RENDER_FRAME_LIGHT_CASTS_SHADOWS) != 0 ||
        light.Intensity < 0 || light.IntensityScale < 0 || light.IntensityScale > 1 || light.Color[0] < 0 ||
        light.Color[1] < 0 || light.Color[2] < 0 || light.Reserved != 0)
    {
        return false;
    }
    const RenderFrameLightKind kind = static_cast<RenderFrameLightKind>(light.Kind);
    const float32 maximumRadius =
        kind == RenderFrameLightKind::Directional ? rr::MAX_DIRECTIONAL_ANGULAR_RADIUS_RADIANS : 0.0F;
    if (light.AngularRadiusRadians < 0 || light.AngularRadiusRadians > maximumRadius)
    {
        return false;
    }
    const math::Vector3 direction = ToVector(light.DirectionWorld);
    if (kind != RenderFrameLightKind::Point && math::Dot(direction, direction) <= 0)
    {
        return false;
    }
    if (kind != RenderFrameLightKind::Directional && light.Range <= 0)
    {
        return false;
    }
    return kind != RenderFrameLightKind::Spot ||
           (light.OuterCos >= -1 && light.InnerCos <= 1 && light.InnerCos >= light.OuterCos);
}

rr::DirectLight MakeLight(const RenderFrameLight& source) noexcept
{
    rr::DirectLight light;
    const RenderFrameLightKind kind = static_cast<RenderFrameLightKind>(source.Kind);
    light.Kind = kind == RenderFrameLightKind::Point  ? rr::LightKind::Point
                 : kind == RenderFrameLightKind::Spot ? rr::LightKind::Spot
                                                      : rr::LightKind::Directional;
    light.SourceId = source.SourceId;
    light.Color = ToVector(source.Color);
    light.Intensity = source.Intensity;
    light.Position = ToVector(source.PositionWorld);
    light.Direction = ToVector(source.DirectionWorld);
    if (kind != RenderFrameLightKind::Directional)
    {
        light.Range = source.Range;
    }
    if (kind == RenderFrameLightKind::Spot)
    {
        light.InnerCos = source.InnerCos;
        light.OuterCos = source.OuterCos;
    }
    light.ShouldCastRasterShadows = (source.Flags & RENDER_FRAME_LIGHT_CASTS_SHADOWS) != 0;
    light.RasterIntensityMultiplier = source.IntensityScale;
    light.AngularRadiusRadians = source.AngularRadiusRadians;
    return light;
}

/// World-space area of a mesh under a transform, in square metres.
float64 ComputeAreaWorld(const resources::SceneMesh& mesh, const math::Affine3& meshToWorld) noexcept
{
    float64 areaWorld = 0;
    for (usize index = 0; index + 2 < mesh.Indices.GetSize(); index += rr::AREA_TRIANGLE_CORNERS)
    {
        const math::Vector3 a = math::TransformPoint(meshToWorld, mesh.Positions[mesh.Indices[index]]);
        const math::Vector3 b = math::TransformPoint(meshToWorld, mesh.Positions[mesh.Indices[index + 1]]);
        const math::Vector3 c = math::TransformPoint(meshToWorld, mesh.Positions[mesh.Indices[index + 2]]);
        areaWorld += static_cast<float64>(math::Length(math::Cross(b - a, c - a))) * 0.5;
    }
    return areaWorld;
}

FrameAdmissionResult Reject(FrameRejectionReason reason, uint32 recordIndex = 0) noexcept
{
    FrameAdmissionResult result;
    result.Reason = reason;
    result.RecordIndex = recordIndex;
    return result;
}

FrameRejectionReason GetResourceRejection(PreparedResourceStatus status) noexcept
{
    switch (status)
    {
        case PreparedResourceStatus::Ready:
            return FrameRejectionReason::None;
        case PreparedResourceStatus::Missing:
            return FrameRejectionReason::MissingResource;
        case PreparedResourceStatus::Stale:
            return FrameRejectionReason::StaleResource;
        case PreparedResourceStatus::Unsupported:
            return FrameRejectionReason::UnsupportedResource;
    }
    return FrameRejectionReason::UnsupportedResource;
}
} // namespace

const char* GetFrameRejectionName(FrameRejectionReason reason) noexcept
{
    switch (reason)
    {
        case FrameRejectionReason::None:
            return "none";
        case FrameRejectionReason::InvalidCamera:
            return "invalid camera";
        case FrameRejectionReason::InvalidDraw:
            return "invalid draw";
        case FrameRejectionReason::InvalidLight:
            return "invalid light";
        case FrameRejectionReason::InvalidResource:
            return "invalid resource reference";
        case FrameRejectionReason::MissingResource:
            return "missing resource";
        case FrameRejectionReason::StaleResource:
            return "stale resource";
        case FrameRejectionReason::UnsupportedResource:
            return "unsupported resource";
        case FrameRejectionReason::OutOfMemory:
            return "out of memory";
    }
    return "unknown";
}

const WorldDrawable& FrameAdmission::GetDrawable(uint32 slot) const noexcept
{
    LUDUS_ASSERT(slot < RENDER_FRAME_SLOT_COUNT);
    return mDrawables[slot < RENDER_FRAME_SLOT_COUNT ? slot : 0];
}

FrameAdmissionResult FrameAdmission::Admit(const RenderFrameView& frame, PreparedWorldCatalog& inoutCatalog) noexcept
{
    if (frame.Ticket.Slot >= RENDER_FRAME_SLOT_COUNT || frame.CameraOrNull == nullptr)
    {
        return Reject(FrameRejectionReason::InvalidCamera);
    }
    if (IsValidCamera(*frame.CameraOrNull) == false)
    {
        return Reject(FrameRejectionReason::InvalidCamera);
    }
    const uint64 generation = frame.Identity.ContentGeneration;
    const PreparedWorldContent* contentOrNull = inoutCatalog.FindOrNull(generation);
    WorldDrawable& drawable = mDrawables[frame.Ticket.Slot];
    drawable.Items.Clear();
    drawable.MaterialIndices.Clear();
    drawable.Materials.Clear();
    drawable.Lights.Clear();
    if (drawable.Items.TryEnsureCapacity(frame.DrawCount) == false ||
        drawable.MaterialIndices.TryEnsureCapacity(frame.DrawCount) == false ||
        drawable.Lights.TryEnsureCapacity(frame.LightCount) == false)
    {
        return Reject(FrameRejectionReason::OutOfMemory);
    }

    // Resolve every reference before touching draws, so an unavailable resource names its key.
    bool hasScene = false;
    for (uint32 i = 0; i < frame.ResourceCount; ++i)
    {
        const RenderFrameResource& resource = frame.ResourcesOrNull[i];
        if (resource.Key == 0 || resource.Reserved != 0 ||
            resource.Kind < static_cast<uint32>(RenderFrameResourceKind::Scene) ||
            resource.Kind > static_cast<uint32>(RenderFrameResourceKind::Material))
        {
            FrameAdmissionResult result = Reject(FrameRejectionReason::InvalidResource, i);
            result.ResourceKey = resource.Key;
            result.ResourceKind = resource.Kind;
            return result;
        }
        usize index = 0;
        const PreparedResourceStatus status = inoutCatalog.Resolve(generation, resource, index);
        if (status != PreparedResourceStatus::Ready)
        {
            FrameAdmissionResult result = Reject(GetResourceRejection(status), i);
            result.ResourceKey = resource.Key;
            result.ResourceKind = resource.Kind;
            return result;
        }
        hasScene = hasScene == true || resource.Kind == static_cast<uint32>(RenderFrameResourceKind::Scene);
    }
    if (frame.DrawCount != 0 && contentOrNull == nullptr)
    {
        return Reject(FrameRejectionReason::StaleResource);
    }

    Digest instances;
    if (contentOrNull != nullptr && drawable.Materials.TryAddRange(contentOrNull->Materials.AsView()) == false)
    {
        return Reject(FrameRejectionReason::OutOfMemory);
    }
    for (uint32 i = 0; i < frame.DrawCount; ++i)
    {
        const RenderFrameDraw& draw = frame.DrawsOrNull[i];
        const bool hasMaterial = draw.Material != RENDER_FRAME_NO_RESOURCE;
        if (draw.ObjectId == 0 || draw.Flags != 0 || draw.Reserved != 0 ||
            AreFinite(draw.MeshToWorld, RENDER_FRAME_AFFINE_ELEMENTS) == false || draw.Mesh >= frame.ResourceCount ||
            frame.ResourcesOrNull[draw.Mesh].Kind != static_cast<uint32>(RenderFrameResourceKind::Mesh) ||
            (hasMaterial == true &&
             (draw.Material >= frame.ResourceCount ||
              frame.ResourcesOrNull[draw.Material].Kind != static_cast<uint32>(RenderFrameResourceKind::Material))))
        {
            return Reject(FrameRejectionReason::InvalidDraw, i);
        }
        usize meshIndex = 0;
        usize materialIndex = 0;
        static_cast<void>(inoutCatalog.Resolve(generation, frame.ResourcesOrNull[draw.Mesh], meshIndex));
        rr::RenderGraphItem item;
        item.SourceId = draw.ObjectId;
        item.MeshIndex = static_cast<uint32>(meshIndex);
        item.MeshToWorld = ToAffine(draw.MeshToWorld);
        uint32 binding = rr::INHERIT_SCENE_MATERIAL;
        if (hasMaterial == true)
        {
            static_cast<void>(inoutCatalog.Resolve(generation, frame.ResourcesOrNull[draw.Material], materialIndex));
            binding = static_cast<uint32>(materialIndex);
            const resources::SceneMaterial& source = contentOrNull->Snapshot.Scene.Materials[materialIndex];
            if (source.HasEmissionPower == true)
            {
                // Emission power spreads over the placed surface, so each placement gets its own instance.
                rr::SceneShaderMaterial instance = contentOrNull->Materials[materialIndex];
                const float64 areaWorld =
                    ComputeAreaWorld(contentOrNull->Snapshot.Scene.Meshes[meshIndex], item.MeshToWorld);
                instance.Emission = {};
                if (areaWorld > 0 && rr::ResolveMeshEmissionPower(source.Emission,
                                                                  source.EmissionPower,
                                                                  areaWorld,
                                                                  source.IsEmissionTwoSided,
                                                                  instance.Emission) != rhi::RasterStatus::Ready)
                {
                    return Reject(FrameRejectionReason::InvalidDraw, i);
                }
                binding = static_cast<uint32>(drawable.Materials.GetSize());
                if (drawable.Materials.TryAdd(instance) == false)
                {
                    return Reject(FrameRejectionReason::OutOfMemory);
                }
                instances.AddValue(instance.Emission);
            }
        }
        if (drawable.MaterialIndices.TryAdd(binding) == false)
        {
            return Reject(FrameRejectionReason::OutOfMemory);
        }
        // Capacity was ensured above, so the override storage never moves while items borrow it.
        item.MaterialOverrides = {&drawable.MaterialIndices[drawable.MaterialIndices.GetSize() - 1], 1};
        if (drawable.Items.TryAdd(item) == false)
        {
            return Reject(FrameRejectionReason::OutOfMemory);
        }
        instances.AddValue(draw.ObjectId);
        instances.AddValue(item.MeshIndex);
        instances.AddValue(binding);
        instances.Add(draw.MeshToWorld, sizeof(draw.MeshToWorld));
    }

    Digest lights;
    for (uint32 i = 0; i < frame.LightCount; ++i)
    {
        const RenderFrameLight& light = frame.LightsOrNull[i];
        if (IsValidLight(light) == false)
        {
            return Reject(FrameRejectionReason::InvalidLight, i);
        }
        if (drawable.Lights.TryAdd(MakeLight(light)) == false)
        {
            return Reject(FrameRejectionReason::OutOfMemory);
        }
        lights.Add(&light, sizeof(light));
    }

    if (contentOrNull != nullptr && inoutCatalog.AcquireLease(generation) == false)
    {
        return Reject(FrameRejectionReason::StaleResource);
    }
    drawable.ContentGeneration = contentOrNull != nullptr ? generation : 0;
    drawable.Identity = frame.Identity;
    drawable.View = MakeView(*frame.CameraOrNull);
    drawable.Inputs = contentOrNull != nullptr && hasScene == true ? contentOrNull->Inputs : rr::SceneShaderInputs{};
    if (contentOrNull != nullptr && hasScene == true)
    {
        drawable.View.Atmosphere = contentOrNull->Snapshot.Atmosphere;
    }
    drawable.Inputs.Materials = drawable.Materials.AsView();
    drawable.Inputs.Lights = drawable.Lights.AsView();
    instances.AddValue(hasScene);
    instances.AddValue(generation);
    drawable.InstanceDigest = instances.Value;
    drawable.LightDigest = lights.Value;
    FrameAdmissionResult result;
    result.Status = FrameAdmissionStatus::Ready;
    return result;
}
} // namespace ludus::runtime::game_host
