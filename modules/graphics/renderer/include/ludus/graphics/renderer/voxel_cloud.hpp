#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::graphics::renderer
{
/// Deterministic voxel density fields the renderer builds for a VoxelCloudDescription. A fixture is named rather than
/// supplied as data, so the World viewport, Play and the tests replay the same cloud from its name.
enum class VoxelCloudFixture : foundation::uint8
{
    /// A cumulus tower of overlapping puffs with a flat base, eroded edges and a one-voxel-thick shelf near its top
    /// (BuildVoxelCloudField). The shelf is the thin feature that grazing rays must not skip.
    Cumulus,
};

/// View-march traversal of a voxel cloud.
enum class VoxelCloudMarch : foundation::uint8
{
    /// Evaluate the density at every step of the march: the comparison path.
    FullStep,
    /// Skip steps that the precomputed distance field proves empty. The remaining steps keep the full march's sample
    /// positions, so the result equals FullStep up to the order of float32 operations, which is the same.
    DistanceField,
};

/// Voxels of every VoxelCloudFixture field along the cloud frame's X axis.
inline constexpr foundation::uint32 VOXEL_CLOUD_COUNT_X = 64;
/// Voxels along the cloud frame's Y axis, the Atmosphere anchor's up.
inline constexpr foundation::uint32 VOXEL_CLOUD_COUNT_Y = 32;
/// Voxels along the cloud frame's Z axis.
inline constexpr foundation::uint32 VOXEL_CLOUD_COUNT_Z = 64;
/// Voxels in one field.
inline constexpr foundation::usize VOXEL_CLOUD_VOXEL_COUNT =
    foundation::usize{VOXEL_CLOUD_COUNT_X} * VOXEL_CLOUD_COUNT_Y * VOXEL_CLOUD_COUNT_Z;
/// Largest stored distance in voxels. Farther voxels store this value, which stays conservative.
inline constexpr foundation::float32 VOXEL_CLOUD_MAXIMUM_DISTANCE_VOXELS = 64;

/// Index of voxel (x, y, z) in the arrays BuildVoxelCloudField writes: X varies fastest, then Z, then Y.
[[nodiscard]] constexpr foundation::usize
GetVoxelCloudIndex(foundation::uint32 x, foundation::uint32 y, foundation::uint32 z) noexcept
{
    return (foundation::usize{y} * VOXEL_CLOUD_COUNT_Z + z) * VOXEL_CLOUD_COUNT_X + x;
}

/// @brief Build a fixture's density and distance fields on the calling thread.
///
/// Voxel (x, y, z) has its centre at ((x, y, z) + 0.5) * VoxelMetres from the cloud box's minimum corner. The density
/// is a dimensionless multiplier of VoxelCloudDescription::ExtinctionPerMetre in [0, 1], quantized to multiples of
/// 1/1024. The distance is the Euclidean distance in voxels from the voxel's centre to the centre of the nearest voxel
/// with nonzero density, rounded down to a multiple of 1/16 and capped at VOXEL_CLOUD_MAXIMUM_DISTANCE_VOXELS; occupied
/// voxels store zero. Both quantizations are exact in the renderer's half-float storage, so a CPU reference built from
/// these arrays sees the GPU's values.
/// @param fixture The field to build.
/// @param outDensity VOXEL_CLOUD_VOXEL_COUNT densities, indexed by GetVoxelCloudIndex.
/// @param outDistanceVoxels VOXEL_CLOUD_VOXEL_COUNT distances in voxels, indexed by GetVoxelCloudIndex.
/// @return False for an unknown fixture or views of another size; the outputs are then unchanged.
/// @note Deterministic on every platform: integer hashing and exactly rounded binary64 arithmetic. No allocation.
[[nodiscard]] bool BuildVoxelCloudField(VoxelCloudFixture fixture,
                                        foundation::BorrowedView<foundation::float32> outDensity,
                                        foundation::BorrowedView<foundation::float32> outDistanceVoxels) noexcept;

/// @brief One bounded voxel cloud in the Atmosphere's surface frame, ray-marched in front of the regional cloud layer.
///
/// The cloud box has VOXEL_CLOUD_COUNT_X by VOXEL_CLOUD_COUNT_Y by VOXEL_CLOUD_COUNT_Z voxels of VoxelMetres each,
/// centred on CenterLocal. Its frame is the cloud layer's: the AtmosphereDescription::SurfaceAnchorWorld origin,
/// SurfaceUpWorld as +Y, AxisXWorld made perpendicular to up as +X and X cross Y as +Z. The box is flat in that tangent
/// frame. Extinction is ExtinctionPerMetre times the fixture's trilinearly interpolated density, in inverse metres;
/// outside the voxel grid the density is zero. The renderer lights the medium with the Atmosphere's linked Sun through
/// the air and a short march toward the Sun, and with the clear sky's zenith radiance as isotropic, unattenuated
/// skylight. The clustered deferred graph draws it for perspective cameras inside the shell, in the sky and in front
/// of opaque surfaces, but not in the skin resolve. The transport contract, its approximations and measurements are
/// in the "Voxel cloud prototype" section of docs/architecture/world-environment.md.
struct VoxelCloudDescription final
{
    /// Default voxel edge in metres: a 2.56 km by 1.28 km by 2.56 km box.
    static constexpr foundation::float32 DEFAULT_VOXEL_METRES = 40;
    /// Default view-march step in metres, half a voxel.
    static constexpr foundation::float32 DEFAULT_STEP_METRES = 20;
    /// Default extinction at unit density in inverse metres, a 50 m mean free path in the cloud's core.
    static constexpr foundation::float32 DEFAULT_EXTINCTION_PER_METRE = 0.02F;
    /// Default single-scattering albedo of water droplets with a small absorbing fraction.
    static constexpr foundation::float32 DEFAULT_SINGLE_SCATTERING_ALBEDO = 0.99F;
    /// Default Henyey-Greenstein asymmetry, a moderate forward peak.
    static constexpr foundation::float32 DEFAULT_PHASE_ASYMMETRY = 0.6F;
    /// Default height of the box's centre above the anchor's tangent plane in metres.
    static constexpr foundation::float32 DEFAULT_CENTER_HEIGHT_METRES = 2500;
    /// Smallest admitted VoxelMetres.
    static constexpr foundation::float32 MINIMUM_VOXEL_METRES = 1;
    /// Largest admitted VoxelMetres: a 32 km box, which stays within about 20 m of the ground sphere's curvature.
    static constexpr foundation::float32 MAXIMUM_VOXEL_METRES = 500;
    /// Smallest admitted StepMetres as a fraction of VoxelMetres. The march also lengthens its steps to fit
    /// LUDUS_VOXEL_CLOUD_MAXIMUM_STEPS on long paths.
    static constexpr foundation::float32 MINIMUM_STEP_VOXELS = 0.125F;
    /// Largest admitted magnitude of PhaseAsymmetry.
    static constexpr foundation::float32 MAXIMUM_PHASE_ASYMMETRY = 0.99F;

    /// False omits the cloud. Other fields are ignored when false.
    bool IsEnabled = false;
    /// The density field.
    VoxelCloudFixture Fixture = VoxelCloudFixture::Cumulus;
    /// Traversal of the view march.
    VoxelCloudMarch March = VoxelCloudMarch::DistanceField;
    /// Finite centre of the box in metres in the frame above: x along AxisXWorld, y above the tangent plane, z.
    /// The box's base must be at or above the plane and its top below the Atmosphere's top.
    foundation::math::Vector3 CenterLocal{0, DEFAULT_CENTER_HEIGHT_METRES, 0};
    /// Edge of one voxel in metres, finite, in [MINIMUM_VOXEL_METRES, MAXIMUM_VOXEL_METRES].
    foundation::float32 VoxelMetres = DEFAULT_VOXEL_METRES;
    /// View-march step in metres, finite and at least MINIMUM_STEP_VOXELS * VoxelMetres.
    foundation::float32 StepMetres = DEFAULT_STEP_METRES;
    /// Extinction at unit density in inverse metres, finite and nonnegative. Zero reproduces the image without it.
    foundation::float32 ExtinctionPerMetre = DEFAULT_EXTINCTION_PER_METRE;
    /// Fraction of extinction that scatters, in [0, 1]. Zero is a pure absorber.
    foundation::float32 SingleScatteringAlbedo = DEFAULT_SINGLE_SCATTERING_ALBEDO;
    /// Henyey-Greenstein mean scattering cosine, at most MAXIMUM_PHASE_ASYMMETRY in magnitude.
    foundation::float32 PhaseAsymmetry = DEFAULT_PHASE_ASYMMETRY;
    /// Nonzero finite world direction of the frame's +X axis; its part perpendicular to SurfaceUpWorld must be nonzero.
    foundation::math::Vector3 AxisXWorld{1, 0, 0};
};
} // namespace ludus::graphics::renderer
