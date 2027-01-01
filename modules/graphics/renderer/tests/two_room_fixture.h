#pragma once

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>

/// Two closed rooms that share a thin wall with a doorway, lit by one point light in the left room. A sliding door is
/// the moving blocker. Issue 2386 compares live probes, baked probes and RT1 on it.
namespace ludus::renderer_tests
{
using namespace foundation;

/// Held positions of the sliding door.
enum class DoorPose : uint8
{
    Open,       ///< Parked beside the doorway in the right room.
    HalfClosed, ///< Covers half of the doorway.
    Closed,     ///< Seals the doorway: no light path reaches the right room.
};

/// Lower corner of the rooms in world metres.
inline constexpr math::Vector3 ROOM_LOWER_WORLD{-4.8F, 0, -3.2F};
/// Distance between adjacent probes. The room extents hold exactly 24 x 6 x 16 such cells, the live field's grid.
inline constexpr float32 PROBE_SPACING_METRES = .4F;
/// Probe counts of the live field on X, Y and Z.
inline constexpr StaticArray<uint32, 3> PROBE_COUNTS{{24, 6, 16}};
/// Half of the dividing wall's thickness: an eighth of the probe spacing for the whole wall.
inline constexpr float32 WALL_HALF_THICKNESS_METRES = .025F;
/// Linear reflectance authored for every surface.
inline constexpr float32 SURFACE_ALBEDO = .75F;
/// Diffuse share of a dielectric that the live probes apply at their hits (DIFFUSE_FRACTION, renderer_dynamic_diffuse).
inline constexpr float32 DIELECTRIC_DIFFUSE_FRACTION = .96F;
/// Lambertian reflectance that gives RT1 and the bake the live probes' bounce.
inline constexpr float32 LAMBERT_ALBEDO = SURFACE_ALBEDO * DIELECTRIC_DIFFUSE_FRACTION;

/// Triangles of both rooms, the divider and the door, in world space with face normals.
struct TwoRoomGeometry final
{
    Array<math::Vector3> PositionsWorld;
    Array<math::Vector3> NormalsWorld;
    Array<uint32> Indices;
};

/// Build the rooms with the door held at `pose`.
void BuildTwoRooms(DoorPose pose, TwoRoomGeometry& outGeometry);
/// The fixture's only light. Without it every receiver is dark.
[[nodiscard]] graphics::renderer::DirectLight MakeTwoRoomLight() noexcept;

/// One point where the lookups and the references are compared.
struct RoomReceiver final
{
    math::Vector3 PositionWorld;
    math::Vector3 NormalWorld;
    /// Whether the divider separates the receiver from the light.
    bool IsInDarkRoom = false;
};
inline constexpr usize RECEIVER_COUNT = 36;
/// Floor points of both rooms, from just beside the divider outwards, and points on both faces of the divider.
[[nodiscard]] StaticArray<RoomReceiver, RECEIVER_COUNT> MakeRoomReceivers() noexcept;

/// Mean incoming radiance at each receiver: irradiance divided by pi.
using ReceiverRadiances = StaticArray<float64, RECEIVER_COUNT>;

/// One-bounce radiance of both RT1 implementations for the same paths.
struct RoomReference final
{
    ReceiverRadiances Cpu{};
    ReceiverRadiances Gpu{};
    /// Largest per-pixel difference of the two implementations' raw radiance.
    float32 MaximumParityError = 0;
};

/// RT1 sessions of both implementations on one device.
class RoomReferenceTracer final
{
public:
    void Initialize(graphics::rhi::DeviceHandle device, graphics::rhi::SurfaceHandle surface);
    /// Trace `geometry` at every receiver with matched samples and seeds.
    void Capture(const TwoRoomGeometry& geometry,
                 const StaticArray<RoomReceiver, RECEIVER_COUNT>& receivers,
                 RoomReference& outReference);

private:
    struct Session final
    {
        graphics::renderer::Renderer Renderer;
        graphics::renderer::MaterialProgram Program;
    };
    graphics::rhi::SurfaceHandle mSurface;
    Session mCpu;
    Session mGpu;
};

/// One-bounce static probe bake at the positions of the 12 x 6 x 12 live probes that surround the receivers. A bake
/// admits at most MAX_GI_PROBE_AXIS_COUNT probes on an axis.
struct RoomBake final
{
    Array<uint8> Pixels;
    graphics::renderer::GiProbeGrid Grid{};
    float32 IrradianceScale = 0;
};
void BakeTwoRooms(const TwoRoomGeometry& geometry, RoomBake& outBake);
/// CPU twin of EvaluateGiProbeIrradiance in renderer_lit.luslh, divided by pi.
[[nodiscard]] float64 ReadRoomBake(const RoomBake& bake, const RoomReceiver& receiver) noexcept;
} // namespace ludus::renderer_tests
