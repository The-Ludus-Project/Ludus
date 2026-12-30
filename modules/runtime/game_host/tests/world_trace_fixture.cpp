// Reloadable World fixture of the supervised Play traces (docs/decisions/0028-hosted-world-presentation.md,
// "Reload acceptance trace" and "Capacity and pacing acceptance").
//
// One source compiled into each module generation of the trace. Every variant draws the floor and wall of the
// prepared fixture World from the spawn, facing the wall two metres ahead, and lights it with one directional
// light whose colour marks the generation: white for A, blue for B. A B variant can fault its instance's first
// extraction, once over the writer's draw limit and once naming a resource the prepared World lacks; its next
// extraction is the corrected retry. Reload carries an update counter through a tagged checkpoint.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/playable_world/playable_resource_keys.h>
#include <ludus/runtime/game_api/api.h>
#include <ludus/runtime/game_api/checkpoint.h>
#include <ludus/runtime/game_api/render_frame.h>

#include <cstring>
#include <new>

#ifndef LUDUS_WORLD_TRACE_IDENTITY
#    define LUDUS_WORLD_TRACE_IDENTITY "unset-identity"
#endif
#ifndef LUDUS_WORLD_TRACE_MARKER
#    define LUDUS_WORLD_TRACE_MARKER 0
#endif
#ifndef LUDUS_WORLD_TRACE_FAULT
#    define LUDUS_WORLD_TRACE_FAULT 0
#endif

namespace
{
using namespace ludus::foundation;
using namespace ludus::runtime::game_api;
namespace math = ludus::foundation::math;
namespace first_person = ludus::first_person;

/// Generation markers: the colour of the fixture's light.
enum class Marker : uint8
{
    White = 0,
    Blue = 1
};
/// Failure injected during candidate validation or the first extraction.
enum class Fault : uint8
{
    None = 0,
    OverBound = 1,        // Append one draw beyond the writer's limit.
    Unresolved = 2,       // Name a material the prepared World does not have.
    RejectCheckpoint = 3, // Reject after the staged instance has read the checkpoint.
};
constexpr Marker MARKER = static_cast<Marker>(LUDUS_WORLD_TRACE_MARKER);
constexpr Fault FAULT = static_cast<Fault>(LUDUS_WORLD_TRACE_FAULT);

/// The cooked fixture's spawn eye, in metres; its wall stands two metres ahead along -Z.
constexpr math::Vector3 EYE_WORLD{0, 1.601F, 0};
constexpr math::Vector3 TARGET_WORLD{0, 1.601F, -2};
constexpr math::Vector3 UP_WORLD{0, 1, 0};
/// Vertical field of view, in radians.
constexpr float32 VERTICAL_FOV_RADIANS = 1.0F;
/// Near and far planes of the reverse-Z camera, in metres.
constexpr float32 NEAR_METRES = 0.05F;
constexpr float32 FAR_METRES = 100.0F;
constexpr usize MATRIX_DIMENSION = 4;
/// Indices of the floor and wall meshes and of the single material in the cooked fixture.
constexpr usize FLOOR_MESH = 0;
constexpr usize WALL_MESH = 1;
constexpr usize WALL_MATERIAL = 0;
/// A material index the fixture World does not have.
constexpr usize MISSING_MATERIAL = 99;
/// Light of the generation marker, travelling down and into the wall.
constexpr float32 LIGHT_DIRECTION_WORLD[RENDER_FRAME_VECTOR_ELEMENTS] = {0, -0.6F, -0.8F};
/// The fixture World's solar illuminance, so the marker light outweighs the World's sky ambient.
constexpr float32 LIGHT_INTENSITY = 100;
constexpr float32 WHITE[RENDER_FRAME_VECTOR_ELEMENTS] = {1, 1, 1};
constexpr float32 BLUE[RENDER_FRAME_VECTOR_ELEMENTS] = {0, 0.05F, 1};
constexpr uint64 LIGHT_SOURCE_ID = 7;
/// Checkpoint record of the update counter.
constexpr uint32 CHECKPOINT_FORMAT_VERSION = 1;
constexpr uint32 CHECKPOINT_SCHEMA_VERSION = 1;
constexpr uint32 CHECKPOINT_UPDATES_FIELD = 1;
constexpr usize CHECKPOINT_FIELD_HEADER_BYTES = 4;
constexpr usize CHECKPOINT_BODY_BYTES = CHECKPOINT_FIELD_HEADER_BYTES + sizeof(uint64);

struct TraceState final
{
    uint64 ProjectId = 0;
    uint64 GameId = 0;
    uint64 Generation = 0;
    uint64 Updates = 0;
    uint64 Extractions = 0;
    uint32 Width = 0;
    uint32 Height = 0;
};

TraceState* AsState(GameInstance* instance) noexcept
{
    return reinterpret_cast<TraceState*>(instance);
}

TraceState* NewState(const CreateInfo& info) noexcept
{
    TraceState* stateOrNull = new (std::nothrow) TraceState();
    if (stateOrNull != nullptr)
    {
        stateOrNull->ProjectId = info.ProjectId;
        stateOrNull->GameId = info.GameId;
        stateOrNull->Generation = info.ModuleGeneration;
    }
    return stateOrNull;
}

Status Query(GameMetadata* outMetadata) noexcept
{
    constexpr usize IDENTITY_LENGTH = sizeof(LUDUS_WORLD_TRACE_IDENTITY) - 1;
    static_assert(IDENTITY_LENGTH <= kIdentityMax);
    if (outMetadata == nullptr || outMetadata->StructSize < sizeof(GameMetadata))
    {
        return Status::InvalidArgument;
    }
    outMetadata->StructSize = sizeof(GameMetadata);
    outMetadata->AbiMajor = kAbiMajor;
    outMetadata->AbiMinor = kAbiMinor;
    outMetadata->Capabilities = static_cast<uint32>(Capability::WorldFrame) | static_cast<uint32>(Capability::Reload);
    outMetadata->CheckpointSchemaVersion = CHECKPOINT_SCHEMA_VERSION;
    outMetadata->IdentityLength = IDENTITY_LENGTH;
    std::memset(outMetadata->Identity, 0, sizeof(outMetadata->Identity));
    std::memcpy(outMetadata->Identity, LUDUS_WORLD_TRACE_IDENTITY, IDENTITY_LENGTH);
    return Status::Ok;
}

Status Create(const CreateInfo* info, GameInstance** outInstance) noexcept
{
    if (info == nullptr || outInstance == nullptr)
    {
        return Status::InvalidArgument;
    }
    TraceState* stateOrNull = NewState(*info);
    if (stateOrNull == nullptr)
    {
        return Status::Internal;
    }
    *outInstance = reinterpret_cast<GameInstance*>(stateOrNull);
    return Status::Ok;
}

void Destroy(GameInstance* instance) noexcept
{
    delete AsState(instance);
}

Status Update(GameInstance* instance, const FrameInput* input, RenderParams* outRender) noexcept
{
    TraceState* stateOrNull = AsState(instance);
    if (stateOrNull == nullptr || input == nullptr || outRender == nullptr)
    {
        return Status::InvalidArgument;
    }
    stateOrNull->Width = input->Width;
    stateOrNull->Height = input->Height;
    *outRender = {};
    if (input->Paused == 0)
    {
        ++stateOrNull->Updates;
    }
    return Status::Ok;
}

bool MakeCamera(const TraceState& state, RenderFrameCamera& outCamera) noexcept
{
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    if (state.Width == 0 || state.Height == 0 ||
        math::TryLookAt(EYE_WORLD, TARGET_WORLD, UP_WORLD, worldToView) != math::MathStatus::Success ||
        math::TryPerspectiveReverseZ(VERTICAL_FOV_RADIANS,
                                     static_cast<float32>(state.Width) / static_cast<float32>(state.Height),
                                     NEAR_METRES,
                                     FAR_METRES,
                                     viewToClip) != math::MathStatus::Success)
    {
        return false;
    }
    const math::Matrix4 worldToClip = viewToClip * worldToView;
    for (usize column = 0; column < MATRIX_DIMENSION; ++column)
    {
        const math::Vector4 values = worldToClip.Columns[column];
        float32* destination = &outCamera.WorldToClip[column * MATRIX_DIMENSION];
        destination[0] = values.X;
        destination[1] = values.Y;
        destination[2] = values.Z;
        destination[MATRIX_DIMENSION - 1] = values.W;
    }
    outCamera.PositionWorld[0] = EYE_WORLD.X;
    outCamera.PositionWorld[1] = EYE_WORLD.Y;
    outCamera.PositionWorld[2] = EYE_WORLD.Z;
    outCamera.ForwardWorld[2] = -1;
    outCamera.Depth = static_cast<uint32>(RenderFrameDepth::ReverseZ);
    return true;
}

RenderFrameResource MakeResource(RenderFrameResourceKind kind, uint64 key) noexcept
{
    RenderFrameResource resource;
    resource.Key = key;
    resource.Kind = static_cast<uint32>(kind);
    return resource;
}

/// A draw of one prepared mesh and material, placed where the cooked World authored it.
struct TraceDraw final
{
    uint64 ObjectId = 0;
    uint32 Mesh = 0;
    uint32 Material = 0;
};

RenderFrameDraw MakeDraw(const TraceDraw& source) noexcept
{
    RenderFrameDraw draw;
    draw.ObjectId = source.ObjectId;
    for (usize i = 0; i < RENDER_FRAME_VECTOR_ELEMENTS; ++i)
    {
        draw.MeshToWorld[i * (RENDER_FRAME_VECTOR_ELEMENTS + 1)] = 1;
    }
    draw.Mesh = source.Mesh;
    draw.Material = source.Material;
    return draw;
}

Status ExtractRenderFrame(GameInstance* instance, const RenderFrameWriter* writer) noexcept
{
    TraceState* stateOrNull = AsState(instance);
    if (stateOrNull == nullptr || writer == nullptr || writer->StructSize < sizeof(RenderFrameWriter))
    {
        return Status::InvalidArgument;
    }
    const bool isFaulted = stateOrNull->Extractions == 0;
    ++stateOrNull->Extractions;
    RenderFrameCamera camera;
    if (MakeCamera(*stateOrNull, camera) == false)
    {
        return Status::InvalidArgument;
    }
    const usize material = FAULT == Fault::Unresolved && isFaulted == true ? MISSING_MATERIAL : WALL_MATERIAL;
    const RenderFrameResource resources[] = {
        MakeResource(RenderFrameResourceKind::Scene, first_person::PLAYABLE_SCENE_RESOURCE_KEY),
        MakeResource(RenderFrameResourceKind::Mesh, first_person::GetPlayableResourceKey(FLOOR_MESH)),
        MakeResource(RenderFrameResourceKind::Mesh, first_person::GetPlayableResourceKey(WALL_MESH)),
        MakeResource(RenderFrameResourceKind::Material, first_person::GetPlayableResourceKey(material)),
    };
    constexpr uint32 RESOURCE_COUNT = sizeof(resources) / sizeof(resources[0]);
    uint32 first = 0;
    Status status = writer->SetCamera(writer->SinkOrNull, writer->Token, &camera, sizeof(camera));
    if (status == Status::Ok)
    {
        status = writer->AppendResources(writer->SinkOrNull,
                                         writer->Token,
                                         resources,
                                         RESOURCE_COUNT,
                                         sizeof(RenderFrameResource),
                                         &first);
    }
    const uint32 materialIndex = first + RESOURCE_COUNT - 1;
    const RenderFrameDraw draws[] = {
        MakeDraw({ .ObjectId = 1, .Mesh = first + 1, .Material = materialIndex }),
        MakeDraw({ .ObjectId = 2, .Mesh = first + 2, .Material = materialIndex }),
    };
    constexpr uint32 DRAW_COUNT = sizeof(draws) / sizeof(draws[0]);
    if (status == Status::Ok)
    {
        status = writer->AppendDraws(writer->SinkOrNull, writer->Token, draws, DRAW_COUNT, sizeof(RenderFrameDraw));
    }
    // An over-bound candidate keeps appending the wall until the writer refuses the draw past its limit.
    for (uint32 count = DRAW_COUNT;
         FAULT == Fault::OverBound && isFaulted == true && status == Status::Ok && count <= writer->Limits.Draws;
         ++count)
    {
        status = writer->AppendDraws(writer->SinkOrNull, writer->Token, &draws[1], 1, sizeof(RenderFrameDraw));
    }
    RenderFrameLight light;
    light.SourceId = LIGHT_SOURCE_ID;
    light.Kind = static_cast<uint32>(RenderFrameLightKind::Directional);
    light.Intensity = LIGHT_INTENSITY;
    light.IntensityScale = 1;
    const float32* color = MARKER == Marker::Blue ? BLUE : WHITE;
    for (usize i = 0; i < RENDER_FRAME_VECTOR_ELEMENTS; ++i)
    {
        light.Color[i] = color[i];
        light.DirectionWorld[i] = LIGHT_DIRECTION_WORLD[i];
    }
    if (status == Status::Ok)
    {
        status = writer->AppendLights(writer->SinkOrNull, writer->Token, &light, 1, sizeof(light));
    }
    return status;
}

Status Quiesce(GameInstance* instance) noexcept
{
    return instance == nullptr ? Status::InvalidArgument : Status::Ok;
}

Status Resume(GameInstance* instance) noexcept
{
    return instance == nullptr ? Status::InvalidArgument : Status::Ok;
}

Status CheckpointSize(GameInstance* instance, usize* outBodySize) noexcept
{
    if (instance == nullptr || outBodySize == nullptr)
    {
        return Status::InvalidArgument;
    }
    *outBodySize = CHECKPOINT_BODY_BYTES;
    return Status::Ok;
}

Status
WriteCheckpoint(GameInstance* instance, CheckpointHeader* outHeader, ByteSpan body, usize* outBytesWritten) noexcept
{
    const TraceState* stateOrNull = AsState(instance);
    if (stateOrNull == nullptr || outHeader == nullptr || outBytesWritten == nullptr)
    {
        return Status::InvalidArgument;
    }
    uint8 updates[sizeof(uint64)] = {};
    CheckpointWriter writer{body};
    if (WriteCheckpointUint({updates, sizeof(updates)}, stateOrNull->Updates) == false ||
        writer.Field(CHECKPOINT_UPDATES_FIELD, {updates, sizeof(updates)}) == false)
    {
        return Status::BufferTooSmall;
    }
    outHeader->FormatVersion = CHECKPOINT_FORMAT_VERSION;
    outHeader->SchemaVersion = CHECKPOINT_SCHEMA_VERSION;
    outHeader->ProjectId = stateOrNull->ProjectId;
    outHeader->GameId = stateOrNull->GameId;
    outHeader->ModuleBuildId = stateOrNull->Generation;
    outHeader->BodyLength = writer.Offset;
    outHeader->BodyDigest = ComputeCheckpointDigest({body.Data, writer.Offset});
    *outBytesWritten = writer.Offset;
    return Status::Ok;
}

Status CreateCandidate(const CreateInfo* info,
                       const CheckpointHeader* header,
                       ByteView body,
                       GameCandidate** outCandidate) noexcept
{
    if (info == nullptr || header == nullptr || outCandidate == nullptr || body.Data == nullptr ||
        header->FormatVersion != CHECKPOINT_FORMAT_VERSION || header->BodyLength != body.Size ||
        ComputeCheckpointDigest(body) != header->BodyDigest)
    {
        return Status::InvalidArgument;
    }
    if (header->SchemaVersion != CHECKPOINT_SCHEMA_VERSION)
    {
        return Status::MigrationUnsupported;
    }
    CheckpointReader reader{body};
    uint32 field = 0;
    ByteView payload;
    if (reader.Next(field, payload) == false || field != CHECKPOINT_UPDATES_FIELD || payload.Size != sizeof(uint64) ||
        reader.Offset != body.Size)
    {
        return Status::InvalidArgument;
    }
    TraceState* stateOrNull = NewState(*info);
    if (stateOrNull == nullptr)
    {
        return Status::Internal;
    }
    stateOrNull->Updates = ReadCheckpointUint(payload.Data, payload.Size);
    *outCandidate = reinterpret_cast<GameCandidate*>(stateOrNull);
    return Status::Ok;
}

Status ValidateCandidate(GameCandidate* candidate) noexcept
{
    if (candidate == nullptr)
    {
        return Status::InvalidArgument;
    }
    if constexpr (FAULT == Fault::RejectCheckpoint)
    {
        return Status::OutOfRange;
    }
    return Status::Ok;
}

Status CommitCandidate(GameCandidate* candidate, GameInstance** outInstance) noexcept
{
    if (candidate == nullptr || outInstance == nullptr)
    {
        return Status::InvalidArgument;
    }
    *outInstance = reinterpret_cast<GameInstance*>(candidate);
    return Status::Ok;
}

void DiscardCandidate(GameCandidate* candidate) noexcept
{
    delete reinterpret_cast<TraceState*>(candidate);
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
        .Quiesce = Quiesce,
        .Resume = Resume,
        .CheckpointSize = CheckpointSize,
        .WriteCheckpoint = WriteCheckpoint,
        .CreateCandidate = CreateCandidate,
        .ValidateCandidate = ValidateCandidate,
        .CommitCandidate = CommitCandidate,
        .DiscardCandidate = DiscardCandidate,
        .ExtractRenderFrame = ExtractRenderFrame,
    };
    return Status::Ok;
}
// NOLINTEND(bugprone-easily-swappable-parameters)
