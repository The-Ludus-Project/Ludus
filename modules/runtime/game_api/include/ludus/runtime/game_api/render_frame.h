#pragma once

// RenderFrame extraction across the gameplay ABI (ADR 0028, "Snapshot interface and ownership").
//
// A module that advertises Capability::WorldFrame describes one completed World per presentation
// opportunity as value records: one camera, mesh draws, authored lights and logical references to
// prepared resources. The host lends a writer for the duration of one ExtractRenderFrame call and
// copies every record before the append returns. No asset bytes, GPU handles, component pointers
// or module callbacks cross this boundary.
//
// Thanks to George Fairbanks, "Steering Software Qualities", IEEE Software 42(4), pp. 93-97, and
// "Architectural Hoisting", IEEE Software 31(4): ownership of a snapshot is enforced by the host's
// writer for every producer, rather than by each module.
// https://www.georgefairbanks.com/ieee-software-v42-n4-jul-aug-2025-steering-software-qualities

#include <ludus/foundation/base/types.h>

#include <ludus/runtime/game_api/abi.h>

namespace ludus::runtime::game_api
{
using ludus::foundation::float32;

/// Version of the RenderFrame records and of RenderFrameWriter. A host and module must agree exactly.
/// Version 2 adds RenderFrameLight::AngularRadiusRadians.
inline constexpr uint32 RENDER_FRAME_VERSION = 2;
/// Cameras one snapshot carries in the first hosted World profile.
inline constexpr uint32 MAX_RENDER_FRAME_CAMERAS = 1;
/// Largest number of mesh draws one snapshot carries.
inline constexpr uint32 MAX_RENDER_FRAME_DRAWS = 8192;
/// Largest number of authored lights one snapshot carries.
inline constexpr uint32 MAX_RENDER_FRAME_LIGHTS = 1024;
/// Largest number of distinct logical resource references one snapshot carries.
inline constexpr uint32 MAX_RENDER_FRAME_RESOURCES = 4096;
/// Largest snapshot payload in bytes, counting every camera, draw, light and resource record.
inline constexpr uint64 MAX_RENDER_FRAME_PAYLOAD_BYTES = uint64{4} * 1024 * 1024;
/// Elements of a column-major 4x4 matrix.
inline constexpr uint32 RENDER_FRAME_MATRIX_ELEMENTS = 16;
/// Elements of an affine transform: three linear columns followed by the translation.
inline constexpr uint32 RENDER_FRAME_AFFINE_ELEMENTS = 12;
/// Components of a position, direction or linear RGB colour.
inline constexpr uint32 RENDER_FRAME_VECTOR_ELEMENTS = 3;
/// Draw material value that keeps the material bound by the prepared mesh.
inline constexpr uint32 RENDER_FRAME_NO_RESOURCE = 0xFFFFFFFFU;

/// @brief Effective limits of one snapshot slot.
///
/// The host owns these. A selected renderer profile can lower each value below the maxima above;
/// it never raises one. The module reads them from the writer before appending.
struct RenderFrameLimits final
{
    uint32 Cameras = MAX_RENDER_FRAME_CAMERAS;            ///< Cameras admitted per snapshot.
    uint32 Draws = MAX_RENDER_FRAME_DRAWS;                ///< Draw records admitted per snapshot.
    uint32 Lights = MAX_RENDER_FRAME_LIGHTS;              ///< Light records admitted per snapshot.
    uint32 Resources = MAX_RENDER_FRAME_RESOURCES;        ///< Resource references admitted per snapshot.
    uint64 PayloadBytes = MAX_RENDER_FRAME_PAYLOAD_BYTES; ///< Record bytes admitted per snapshot.
};

/// @brief Depth convention of a camera's WorldToClip matrix.
///
/// The 32-bit base is a fixed part of the ABI record layout.
// NOLINTNEXTLINE(performance-enum-size)
enum class RenderFrameDepth : uint32
{
    Conventional = 0, ///< Clip z in [0, w], near plane at zero.
    ReverseZ = 1      ///< Clip z in [0, w], near plane at w.
};

/// @brief The camera of one snapshot.
///
/// Values are copied from the completed World. Distances are metres.
struct RenderFrameCamera final
{
    /// Finite world-to-clip matrix in column-major order, acting on column vectors. XY in [-1, 1], Y up.
    float32 WorldToClip[RENDER_FRAME_MATRIX_ELEMENTS] = {};
    /// Finite camera position in the World.
    float32 PositionWorld[RENDER_FRAME_VECTOR_ELEMENTS] = {};
    /// Finite nonzero direction from the camera into the scene.
    float32 ForwardWorld[RENDER_FRAME_VECTOR_ELEMENTS] = {};
    uint32 Depth = 0;    ///< A RenderFrameDepth value.
    uint32 Reserved = 0; ///< Zero.
};

/// @brief One mesh draw with a copied, already interpolated transform.
struct RenderFrameDraw final
{
    /// Stable nonzero identity of the drawn object, unique within the snapshot.
    uint64 ObjectId = 0;
    /// Finite mesh-to-world transform: three linear columns followed by the translation in metres.
    float32 MeshToWorld[RENDER_FRAME_AFFINE_ELEMENTS] = {};
    /// Index of a Mesh reference in this snapshot's resource table.
    uint32 Mesh = 0;
    /// Index of a Material reference in the resource table, or RENDER_FRAME_NO_RESOURCE.
    uint32 Material = RENDER_FRAME_NO_RESOURCE;
    uint32 Flags = 0;    ///< Zero; reserved for later draw options.
    uint32 Reserved = 0; ///< Zero.
};

/// @brief Evaluation model of an authored light.
///
/// The 32-bit base is a fixed part of the ABI record layout.
// NOLINTNEXTLINE(performance-enum-size)
enum class RenderFrameLightKind : uint32
{
    Directional = 0, ///< Parallel light along DirectionWorld; Intensity is illuminance in lux.
    Point = 1,       ///< Omnidirectional light at PositionWorld; Intensity is candela.
    Spot = 2         ///< Cone at PositionWorld along DirectionWorld between InnerCos and OuterCos.
};

/// RenderFrameLight::Flags bit: the light may receive a raster shadow map.
inline constexpr uint32 RENDER_FRAME_LIGHT_CASTS_SHADOWS = 1U << 0;

/// @brief One authored light value.
struct RenderFrameLight final
{
    /// Stable nonzero identity of the light source, unique within the snapshot.
    uint64 SourceId = 0;
    uint32 Kind = 0;  ///< A RenderFrameLightKind value.
    uint32 Flags = 0; ///< RENDER_FRAME_LIGHT_* bits; other bits are zero.
    /// Display-linear RGB hue, each channel in [0, 1].
    float32 Color[RENDER_FRAME_VECTOR_ELEMENTS] = {};
    /// Lux for a directional light, candela for a point or spot light.
    float32 Intensity = 0;
    /// Position in metres; ignored for a directional light.
    float32 PositionWorld[RENDER_FRAME_VECTOR_ELEMENTS] = {};
    /// Point and spot range in metres.
    float32 Range = 0;
    /// Nonzero direction for a directional or spot light.
    float32 DirectionWorld[RENDER_FRAME_VECTOR_ELEMENTS] = {};
    /// Cosine of the spot inner half-angle.
    float32 InnerCos = 0;
    /// Cosine of the spot outer half-angle.
    float32 OuterCos = 0;
    /// Presentation multiplier in [0, 1] applied to Intensity, for example a flicker sample.
    float32 IntensityScale = 1;
    /// Angular radius of a directional light's disk in radians, in [0, 0.5]; zero for a parallel light and for
    /// every other kind.
    float32 AngularRadiusRadians = 0;
    uint32 Reserved = 0; ///< Zero.
};

/// @brief What a logical resource reference names.
///
/// The 32-bit base is a fixed part of the ABI record layout.
// NOLINTNEXTLINE(performance-enum-size)
enum class RenderFrameResourceKind : uint32
{
    Scene = 1,   ///< The prepared scene: its environment, sky and cooked lighting.
    Mesh = 2,    ///< Prepared mesh geometry.
    Material = 3 ///< A prepared material and its textures.
};

/// @brief A logical reference to a prepared resource of the cooked World.
///
/// The key is stable across module reloads. The host resolves it to an exact resource version when it
/// admits the snapshot; the module never sees that version or a GPU handle.
struct RenderFrameResource final
{
    uint64 Key = 0;      ///< Nonzero logical key assigned by World preparation.
    uint32 Kind = 0;     ///< A RenderFrameResourceKind value.
    uint32 Reserved = 0; ///< Zero.
};

/// Opaque host-owned destination of one extraction. The module passes it back unchanged.
struct RenderFrameSink;

/// @brief The writer the host lends for one ExtractRenderFrame call.
///
/// Token is valid only until that call returns. Every function checks it by value before touching the
/// snapshot, so a call made later, from another thread's stale copy or by a retired module fails with
/// Status::StaleRevision and changes nothing. Each append copies its records before returning; the
/// module's storage need only survive the call. The first failed call latches its status: later calls
/// with the same token return it, and the host discards the partial snapshot.
///
/// Statuses: Ok; StaleRevision for a token that is not open; IncompatibleAbi when recordBytes differs
/// from the host's record size; InvalidArgument for a null pointer with a nonzero count or a second
/// camera table; OutOfRange when a count or the payload would exceed Limits.
struct RenderFrameWriter final
{
    uint32 StructSize = 0; ///< sizeof(RenderFrameWriter) on the host.
    uint32 Version = 0;    ///< RENDER_FRAME_VERSION on the host.
    /// Host destination passed back unchanged to every function; null only in a writer that was never opened.
    RenderFrameSink* SinkOrNull = nullptr;
    /// Identity of this extraction call, checked by value before the host touches the snapshot.
    uint64 Token = 0;
    /// Identity of the prepared content the host draws from; zero when none is mounted.
    uint64 ContentGeneration = 0;
    /// Effective limits of this extraction; appends beyond them fail with OutOfRange.
    RenderFrameLimits Limits;

    /// Set the snapshot's camera once.
    Status (*SetCamera)(RenderFrameSink* sink,
                        uint64 token,
                        const RenderFrameCamera* camera,
                        uint32 recordBytes) noexcept = nullptr;
    /// Append resource references. outFirstIndex receives the table index of the first appended record.
    Status (*AppendResources)(RenderFrameSink* sink,
                              uint64 token,
                              const RenderFrameResource* resources,
                              uint32 count,
                              uint32 recordBytes,
                              uint32* outFirstIndex) noexcept = nullptr;
    /// Append mesh draws in their draw order.
    Status (*AppendDraws)(RenderFrameSink* sink,
                          uint64 token,
                          const RenderFrameDraw* draws,
                          uint32 count,
                          uint32 recordBytes) noexcept = nullptr;
    /// Append authored lights.
    Status (*AppendLights)(RenderFrameSink* sink,
                           uint64 token,
                           const RenderFrameLight* lights,
                           uint32 count,
                           uint32 recordBytes) noexcept = nullptr;
};
} // namespace ludus::runtime::game_api
