// Built-in World provider: a Qt-free GameApi module that plays an Editor-prepared World through GameHost
// (docs/decisions/0028-hosted-world-presentation.md). It decodes the cooked .luplay named by its authored
// document, walks the camera from the authored spawn and extracts one RenderFrame per opportunity. Prepared
// meshes and materials are named by the shared logical keys GameHost resolves against the same file.
//
// Authored document (JSON): {"preparedWorld": "<absolute .luplay path>", "spawn": "<spawn entity>"}.
// Controls: Left and Right turn, Space walks forward at the spawn's walking speed.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/gameplay/playable_world/playable_resource_keys.h>
#include <ludus/gameplay/playable_world/playable_snapshot.h>
#include <ludus/runtime/game_api/api.h>
#include <ludus/runtime/game_api/render_frame.h>

#include <cstring>
#include <new>
#include <string_view>

#ifndef LUDUS_WORLD_PROVIDER_IDENTITY
#    define LUDUS_WORLD_PROVIDER_IDENTITY "unset-identity"
#endif

namespace
{
using namespace ludus::foundation;
using namespace ludus::runtime::game_api;
namespace math = ludus::foundation::math;
namespace first_person = ludus::first_person;
namespace resources = ludus::resources;

/// Near and far planes of the provider's reverse-Z camera, in metres; the same as the first-person player's.
constexpr float32 NEAR_METRES = 0.05F;
constexpr float32 FAR_METRES = 10000.0F;
/// Rows and columns of the column-major WorldToClip record.
constexpr usize MATRIX_DIMENSION = 4;
/// Turn rate while Left or Right is held, in radians per second.
constexpr float32 TURN_RADIANS_PER_SECOND = 1.5F;
/// Held-action bits of FrameInput: 0 Left, 1 Right, 2 Space.
constexpr uint32 ACTION_LEFT = 1U << 0;
constexpr uint32 ACTION_RIGHT = 1U << 1;
constexpr uint32 ACTION_FORWARD = 1U << 2;
/// Resource records appended per writer call.
constexpr uint32 RESOURCE_BATCH = 256;

struct ProviderState final
{
    first_person::PlayableSnapshot Snapshot;
    math::Vector3 EyeWorld{};
    math::Quaternion SpawnOrientation{};
    float32 Yaw = 0;
    float32 Speed = 0;
    uint32 Width = 0;
    uint32 Height = 0;
};

bool ReadPreparedWorld(std::string_view path, Array<uint8>& outBytes) noexcept
{
    namespace filesystem = ludus::foundation::filesystem;
    const usize separator = path.find_last_of("/\\");
    if (separator == std::string_view::npos)
    {
        return false;
    }
    filesystem::Directory directory;
    filesystem::File file;
    if (directory.Open(path.substr(0, separator + 1)).Succeeded() == false ||
        directory.OpenRead(path.substr(separator + 1), file).Succeeded() == false || file.Size() == 0 ||
        file.Size() > first_person::MAX_PLAYABLE_SNAPSHOT_BYTES ||
        outBytes.TryResize(static_cast<usize>(file.Size())) == false)
    {
        return false;
    }
    const filesystem::ReadResult read = file.ReadAt(0, {outBytes.GetData(), outBytes.GetSize()});
    return read.Outcome.Succeeded() == true && read.BytesRead == outBytes.GetSize();
}

bool StartProvider(ByteView authored, ProviderState& outState) noexcept
{
    ludus::foundation::parsing::JsonDocument document;
    ludus::foundation::parsing::ParseError error;
    std::string_view path;
    std::string_view spawnEntity;
    if (authored.Data == nullptr ||
        document.Read({reinterpret_cast<const char*>(authored.Data), authored.Size}, error) !=
            ludus::foundation::parsing::ParseStatus::Ok ||
        document.Root().Get("preparedWorld").String(path) == false ||
        document.Root().Get("spawn").String(spawnEntity) == false)
    {
        return false;
    }
    Array<uint8> bytes;
    if (ReadPreparedWorld(path, bytes) == false ||
        first_person::DecodePlayableSnapshot({bytes.GetData(), bytes.GetSize()}, outState.Snapshot) == false)
    {
        return false;
    }
    for (const first_person::PlayerSpawn& spawn : outState.Snapshot.Spawns)
    {
        if (spawn.Entity == spawnEntity)
        {
            outState.EyeWorld = {static_cast<float32>(spawn.Pose.Position.X),
                                 static_cast<float32>(spawn.Pose.Position.Y),
                                 static_cast<float32>(spawn.Pose.Position.Z)};
            outState.SpawnOrientation = spawn.Pose.Orientation;
            outState.Speed = spawn.Speed;
            return true;
        }
    }
    return false;
}

bool ComputeOrientation(const ProviderState& state, math::Quaternion& outOrientation) noexcept
{
    math::Quaternion yaw;
    if (math::TryFromAxisAngle({0, 1, 0}, state.Yaw, yaw) != math::MathStatus::Success)
    {
        return false;
    }
    outOrientation = yaw * state.SpawnOrientation;
    return true;
}

Status Query(GameMetadata* outMetadata) noexcept
{
    constexpr usize IDENTITY_LENGTH = sizeof(LUDUS_WORLD_PROVIDER_IDENTITY) - 1;
    static_assert(IDENTITY_LENGTH <= kIdentityMax);
    if (outMetadata == nullptr || outMetadata->StructSize < sizeof(GameMetadata))
    {
        return Status::InvalidArgument;
    }
    outMetadata->StructSize = sizeof(GameMetadata);
    outMetadata->AbiMajor = kAbiMajor;
    outMetadata->AbiMinor = kAbiMinor;
    outMetadata->Capabilities = static_cast<uint32>(Capability::WorldFrame);
    outMetadata->IdentityLength = IDENTITY_LENGTH;
    std::memset(outMetadata->Identity, 0, sizeof(outMetadata->Identity));
    std::memcpy(outMetadata->Identity, LUDUS_WORLD_PROVIDER_IDENTITY, IDENTITY_LENGTH);
    return Status::Ok;
}

Status Create(const CreateInfo* info, GameInstance** outInstance) noexcept
{
    if (info == nullptr || outInstance == nullptr)
    {
        return Status::InvalidArgument;
    }
    ProviderState* stateOrNull = new (std::nothrow) ProviderState();
    if (stateOrNull == nullptr)
    {
        return Status::Internal;
    }
    if (StartProvider(info->AuthoredDocument, *stateOrNull) == false)
    {
        delete stateOrNull;
        return Status::InvalidArgument;
    }
    *outInstance = reinterpret_cast<GameInstance*>(stateOrNull);
    return Status::Ok;
}

void Destroy(GameInstance* instance) noexcept
{
    delete reinterpret_cast<ProviderState*>(instance);
}

Status Update(GameInstance* instance, const FrameInput* input, RenderParams* outRender) noexcept
{
    ProviderState& state = *reinterpret_cast<ProviderState*>(instance);
    state.Width = input->Width;
    state.Height = input->Height;
    *outRender = {};
    if (input->Paused != 0)
    {
        return Status::Ok;
    }
    const float32 seconds = static_cast<float32>(input->DeltaSeconds);
    if ((input->HeldActions & ACTION_LEFT) != 0)
    {
        state.Yaw += TURN_RADIANS_PER_SECOND * seconds;
    }
    if ((input->HeldActions & ACTION_RIGHT) != 0)
    {
        state.Yaw -= TURN_RADIANS_PER_SECOND * seconds;
    }
    math::Quaternion orientation;
    if ((input->HeldActions & ACTION_FORWARD) != 0 && ComputeOrientation(state, orientation) == true)
    {
        math::Vector3 forward = math::Rotate(orientation, {0, 0, -1});
        forward.Y = 0;
        const float32 length = math::Length(forward);
        if (length > 0)
        {
            state.EyeWorld = state.EyeWorld + forward * (state.Speed * seconds / length);
        }
    }
    return Status::Ok;
}

bool MakeCamera(const ProviderState& state, RenderFrameCamera& outCamera) noexcept
{
    math::Quaternion orientation;
    if (state.Width == 0 || state.Height == 0 || ComputeOrientation(state, orientation) == false)
    {
        return false;
    }
    const math::TransformTRS viewToWorld{ .Translation = state.EyeWorld, .Rotation = orientation };
    math::Affine3 worldToView;
    math::Matrix4 viewToClip;
    if (math::TryInverse(math::ToAffine3(viewToWorld), worldToView) != math::MathStatus::Success ||
        math::TryPerspectiveReverseZ(state.Snapshot.Scene.VerticalFov,
                                     static_cast<float32>(state.Width) / static_cast<float32>(state.Height),
                                     NEAR_METRES,
                                     FAR_METRES,
                                     viewToClip) != math::MathStatus::Success)
    {
        return false;
    }
    const math::Matrix4 worldToClip = viewToClip * math::ToMatrix4(worldToView);
    for (usize column = 0; column < MATRIX_DIMENSION; ++column)
    {
        const math::Vector4 values = worldToClip.Columns[column];
        float32* destination = &outCamera.WorldToClip[column * MATRIX_DIMENSION];
        destination[0] = values.X;
        destination[1] = values.Y;
        destination[2] = values.Z;
        destination[MATRIX_DIMENSION - 1] = values.W;
    }
    const math::Vector3 forward = math::Rotate(orientation, {0, 0, -1});
    outCamera.PositionWorld[0] = state.EyeWorld.X;
    outCamera.PositionWorld[1] = state.EyeWorld.Y;
    outCamera.PositionWorld[2] = state.EyeWorld.Z;
    outCamera.ForwardWorld[0] = forward.X;
    outCamera.ForwardWorld[1] = forward.Y;
    outCamera.ForwardWorld[2] = forward.Z;
    outCamera.Depth = static_cast<uint32>(RenderFrameDepth::ReverseZ);
    return true;
}

Status AppendResourceRange(const RenderFrameWriter& writer, RenderFrameResourceKind kind, usize count) noexcept
{
    RenderFrameResource batch[RESOURCE_BATCH] = {};
    for (usize first = 0; first < count; first += RESOURCE_BATCH)
    {
        const usize size = count - first < RESOURCE_BATCH ? count - first : RESOURCE_BATCH;
        for (usize i = 0; i < size; ++i)
        {
            batch[i] = {};
            batch[i].Key = first_person::GetPlayableResourceKey(first + i);
            batch[i].Kind = static_cast<uint32>(kind);
        }
        uint32 firstIndex = 0;
        const Status appended = writer.AppendResources(writer.SinkOrNull,
                                                       writer.Token,
                                                       batch,
                                                       static_cast<uint32>(size),
                                                       sizeof(RenderFrameResource),
                                                       &firstIndex);
        if (appended != Status::Ok)
        {
            return appended;
        }
    }
    return Status::Ok;
}

RenderFrameLight MakeLight(const first_person::PlayableSnapshot& snapshot, const resources::SceneLight& source) noexcept
{
    RenderFrameLight light;
    light.SourceId = source.SourceId;
    light.Kind =
        static_cast<uint32>(source.Kind == resources::SceneLightKind::Point  ? RenderFrameLightKind::Point
                            : source.Kind == resources::SceneLightKind::Spot ? RenderFrameLightKind::Spot
                                                                             : RenderFrameLightKind::Directional);
    light.Flags = RENDER_FRAME_LIGHT_CASTS_SHADOWS;
    for (const uint64 unshadowedId : snapshot.RasterUnshadowedLightIds)
    {
        if (unshadowedId == source.SourceId)
        {
            light.Flags = 0;
        }
    }
    // Colour carries chromaticity and Intensity the largest channel, as the first-person player splits them.
    light.Intensity = math::Max(source.IntensityRgb.X, math::Max(source.IntensityRgb.Y, source.IntensityRgb.Z));
    const math::Vector3 color = light.Intensity > 0 ? source.IntensityRgb / light.Intensity : math::Vector3{1, 1, 1};
    light.Color[0] = color.X;
    light.Color[1] = color.Y;
    light.Color[2] = color.Z;
    light.PositionWorld[0] = source.PositionWorld.X;
    light.PositionWorld[1] = source.PositionWorld.Y;
    light.PositionWorld[2] = source.PositionWorld.Z;
    light.DirectionWorld[0] = source.DirectionWorld.X;
    light.DirectionWorld[1] = source.DirectionWorld.Y;
    light.DirectionWorld[2] = source.DirectionWorld.Z;
    light.Range = source.Range;
    light.InnerCos = source.InnerCos;
    light.OuterCos = source.OuterCos;
    light.IntensityScale = 1;
    light.AngularRadiusRadians = source.AngularRadiusRadians;
    return light;
}

Status ExtractRenderFrame(GameInstance* instance, const RenderFrameWriter* writer) noexcept
{
    if (instance == nullptr || writer == nullptr || writer->StructSize < sizeof(RenderFrameWriter))
    {
        return Status::InvalidArgument;
    }
    const ProviderState& state = *reinterpret_cast<const ProviderState*>(instance);
    const resources::SceneDefinition& scene = state.Snapshot.Scene;
    RenderFrameCamera camera;
    if (MakeCamera(state, camera) == false)
    {
        return Status::InvalidArgument;
    }
    Status status = writer->SetCamera(writer->SinkOrNull, writer->Token, &camera, sizeof(camera));
    // Resource table: the scene, every mesh, then every material. Draws address the table by index.
    RenderFrameResource sceneResource;
    sceneResource.Key = first_person::PLAYABLE_SCENE_RESOURCE_KEY;
    sceneResource.Kind = static_cast<uint32>(RenderFrameResourceKind::Scene);
    uint32 sceneIndex = 0;
    if (status == Status::Ok)
    {
        status = writer->AppendResources(writer->SinkOrNull,
                                         writer->Token,
                                         &sceneResource,
                                         1,
                                         sizeof(sceneResource),
                                         &sceneIndex);
    }
    const uint32 firstMesh = sceneIndex + 1;
    const uint32 firstMaterial = firstMesh + static_cast<uint32>(scene.Meshes.GetSize());
    if (status == Status::Ok)
    {
        status = AppendResourceRange(*writer, RenderFrameResourceKind::Mesh, scene.Meshes.GetSize());
    }
    if (status == Status::Ok)
    {
        status = AppendResourceRange(*writer, RenderFrameResourceKind::Material, scene.Materials.GetSize());
    }
    for (usize i = 0; i < scene.Objects.GetSize() && status == Status::Ok; ++i)
    {
        const resources::SceneObject& object = scene.Objects[i];
        RenderFrameDraw draw;
        draw.ObjectId = object.SourceId;
        for (usize column = 0; column < RENDER_FRAME_VECTOR_ELEMENTS; ++column)
        {
            draw.MeshToWorld[column * RENDER_FRAME_VECTOR_ELEMENTS] = object.Transform.Columns[column].X;
            draw.MeshToWorld[column * RENDER_FRAME_VECTOR_ELEMENTS + 1] = object.Transform.Columns[column].Y;
            draw.MeshToWorld[column * RENDER_FRAME_VECTOR_ELEMENTS + 2] = object.Transform.Columns[column].Z;
        }
        const usize translation = static_cast<usize>(RENDER_FRAME_VECTOR_ELEMENTS) * RENDER_FRAME_VECTOR_ELEMENTS;
        draw.MeshToWorld[translation] = object.Transform.Translation.X;
        draw.MeshToWorld[translation + 1] = object.Transform.Translation.Y;
        draw.MeshToWorld[translation + 2] = object.Transform.Translation.Z;
        draw.Mesh = firstMesh + object.Mesh;
        draw.Material = firstMaterial + object.Material;
        status = writer->AppendDraws(writer->SinkOrNull, writer->Token, &draw, 1, sizeof(draw));
    }
    for (usize i = 0; i < scene.Lights.GetSize() && status == Status::Ok; ++i)
    {
        if (scene.Lights[i].IsEnabled == true)
        {
            const RenderFrameLight light = MakeLight(state.Snapshot, scene.Lights[i]);
            status = writer->AppendLights(writer->SinkOrNull, writer->Token, &light, 1, sizeof(light));
        }
    }
    return status;
}
} // namespace

// NOLINTBEGIN(bugprone-easily-swappable-parameters) — fixed ABI signature.
extern "C" LUDUS_GAME_API_EXPORT Status LudusGetGameApi(uint32 hostAbiMajor,
                                                        uint32 hostAbiMinor,
                                                        GameApiTable* outTable) noexcept
{
    if (outTable == nullptr || hostAbiMajor != kAbiMajor || hostAbiMinor < kAbiMinor ||
        outTable->StructSize < sizeof(GameApiTable))
    {
        return Status::IncompatibleAbi;
    }
    *outTable =
    {
        .StructSize = sizeof(GameApiTable),
        .AbiMajor = kAbiMajor,
        .AbiMinor = kAbiMinor,
        .Query = Query,
        .Create = Create,
        .Destroy = Destroy,
        .Update = Update,
        .ExtractRenderFrame = ExtractRenderFrame,
    };
    return Status::Ok;
}
// NOLINTEND(bugprone-easily-swappable-parameters)
