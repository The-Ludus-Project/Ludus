#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/foliage.hpp>

/// @file
/// Shared World wind deformation for foliage (Ludus::GraphicsRenderer, #1697).
///
/// Mirrors the immutable binary32 presentation snapshot produced by GameplayWeather without adding a gameplay
/// dependency to GraphicsRenderer. Calm is the default: zero deformation and exact rest geometry/normals.
///
/// Thanks to Tiago Sousa, "Vegetation Procedural Animation and Shading in Crysis", GPU Gems 3, ch. 16,
/// https://developer.nvidia.com/gpugems/gpugems3/part-iii-rendering/chapter-16-vegetation-procedural-animation-and-shading-crysis,
/// for decomposing foliage motion into root-preserving main bend and bounded near-field detail flutter.
///
/// Thanks to Perbet and Cani, "Animating Prairies in Real-Time", I3D '01, https://doi.org/10.1145/364338.364375,
/// for keeping procedural wind phase and main bend continuous across foliage representation switches.
namespace ludus::graphics::renderer
{
/// Maximum climate layers mirrored from a World wind snapshot (regions plus default schedule).
inline constexpr foundation::uint32 MAX_FOLIAGE_WIND_LAYERS = 9;
/// Maximum active override layers mirrored from a World wind snapshot.
inline constexpr foundation::uint32 MAX_FOLIAGE_WIND_OVERRIDES = 8;
/// Maximum local directional/radial wind sources mirrored from a World wind snapshot.
inline constexpr foundation::uint32 MAX_FOLIAGE_WIND_SOURCES = 16;

/// Requested evaluation policy for foliage wind deformation.
enum class FoliageWindMode : foundation::uint8
{
    /// Exact rest pose and rest normals (default).
    Calm,
    /// Evaluate the wind snapshot when the profile supports vertex-stage wind buffers.
    Active,
    /// Explicit lower-capability fallback: keep exact rest pose and report the fallback in ViewReport.
    CalmFallback,
};

/// Shape of one local wind source inside FoliageWindDescription.
enum class FoliageWindSourceKind : foundation::uint8
{
    /// Constant velocity field within the source radius.
    Directional,
    /// Outward radial velocity field centered at FoliageWindSource::Center.
    Radial,
};

/// One climate or override layer relative to FoliageWindDescription::OriginWorld.
struct FoliageWindLayer final
{
    /// Mean wind velocity at GroundHeightMetres, in metres per second.
    foundation::math::Vector3 GroundWindWorld{};
    /// Mean wind velocity at CloudHeightMetres, in metres per second.
    foundation::math::Vector3 CloudWindWorld{};
    /// Minimum local X bound of the layer footprint, in metres relative to OriginWorld.
    foundation::float32 MinimumX = 0;
    /// Minimum local Z bound of the layer footprint, in metres relative to OriginWorld.
    foundation::float32 MinimumZ = 0;
    /// Maximum local X bound of the layer footprint, in metres relative to OriginWorld.
    foundation::float32 MaximumX = 0;
    /// Maximum local Z bound of the layer footprint, in metres relative to OriginWorld.
    foundation::float32 MaximumZ = 0;
    /// Smoothstep edge feather width around the layer rectangle, in metres.
    foundation::float32 FeatherMetres = 0;
    /// Layer blend weight in [0, 1].
    foundation::float32 Weight = 1;
    /// When true, applies across the full world regardless of the XZ bounds.
    bool IsUnbounded = false;
    /// When true, GroundWindWorld contributes to sampling.
    bool HasGroundWind = true;
    /// When true, CloudWindWorld contributes to sampling.
    bool HasCloudWind = true;

    /// Compare all fields of two foliage wind layers.
    [[nodiscard]] friend constexpr bool operator==(const FoliageWindLayer&, const FoliageWindLayer&) noexcept = default;
};

/// One bounded directional or radial wind source relative to FoliageWindDescription::OriginWorld.
struct FoliageWindSource final
{
    /// Distribution shape of this local wind source.
    FoliageWindSourceKind Kind = FoliageWindSourceKind::Directional;
    /// Source center offset in metres relative to OriginWorld.
    foundation::math::Vector3 Center{};
    /// Outer influence radius of the source, in metres.
    foundation::float32 RadiusMetres = 0;
    /// Smoothstep falloff width inside RadiusMetres, in metres.
    foundation::float32 FalloffMetres = 0;
    /// Directional velocity contribution in metres per second (used when Kind is Directional).
    foundation::math::Vector3 VelocityWorld{};
    /// Outward radial speed at peak influence in metres per second (used when Kind is Radial).
    foundation::float32 RadialSpeedMetresPerSecond = 0;

    /// Compare all fields of two local foliage wind sources.
    [[nodiscard]] friend constexpr bool operator==(const FoliageWindSource&,
                                                   const FoliageWindSource&) noexcept = default;
};

/// Immutable presentation wind snapshot consumed by foliage passes.
/// Default state is calm (exact rest pose, zero displacement, zero extra GPU storage).
struct FoliageWindDescription final
{
    /// Evaluation policy (defaults to Calm).
    FoliageWindMode Mode = FoliageWindMode::Calm;
    /// Authoritative simulation tick corresponding to this snapshot.
    foundation::uint64 Tick = 0;
    /// Bounded elapsed time in seconds for near-field detail oscillation; wrap before large values lose precision.
    foundation::float32 TimeSeconds = 0;
    /// World anchor position in metres matching the snapshot offsets.
    foundation::math::Vector3d OriginWorld{};
    /// Climate wind layers (regions plus default schedule).
    foundation::FixedArray<FoliageWindLayer, MAX_FOLIAGE_WIND_LAYERS> ClimateLayers;
    /// Active override wind layers applied above climate layers.
    foundation::FixedArray<FoliageWindLayer, MAX_FOLIAGE_WIND_OVERRIDES> OverrideLayers;
    /// Bounded local directional and radial wind sources.
    foundation::FixedArray<FoliageWindSource, MAX_FOLIAGE_WIND_SOURCES> Sources;
    /// Height in metres where GroundWindWorld applies.
    foundation::float32 GroundHeightMetres = 0;
    /// Height in metres where CloudWindWorld applies.
    foundation::float32 CloudHeightMetres = 0;
    /// Upper clamp on sampled wind speed in metres per second.
    foundation::float32 MaximumSpeedMetresPerSecond = 0;
    /// Normalized traveling gust modulation strength.
    foundation::float32 GustStrength = 0;
    /// Gust phase at OriginWorld, in turns in [0, 1). Zero is the lull and 0.5 is the peak.
    foundation::float32 GustPhaseTurns = 0;
    /// Traveling gust spatial frequency along +X, in turns per metre.
    foundation::float32 GustWaveXTurnsPerMetre = 0;
    /// Traveling gust spatial frequency along +Z, in turns per metre.
    foundation::float32 GustWaveZTurnsPerMetre = 0;
    /// Permit optional near-field detail flutter when the species profile enables it.
    bool IsDetailBendEnabled = true;
};

/// Compare all fields of two foliage wind snapshots.
[[nodiscard]] bool operator==(const FoliageWindDescription& left, const FoliageWindDescription& right) noexcept;

/// Per-species or per-part response parameters. Trunks set IsAnchored = true so collidable geometry stays rigid.
struct FoliageWindProfile final
{
    /// When true, vertices stay strictly at rest (used for anchored collidable trunks).
    bool IsAnchored = false;
    /// Positive mesh-local height (metres) normalizing main bend weight y / ReferenceHeightMetres.
    foundation::float32 ReferenceHeightMetres = 1;
    /// Lateral main bend deflection at ReferenceHeightMetres per m/s of root wind speed.
    foundation::float32 MainBendMetresPerMetrePerSecond = 0;
    /// Hard upper bound on main bend displacement magnitude at ReferenceHeightMetres.
    foundation::float32 MaximumMainBendMetres = 0;
    /// Optional near-field flutter amplitude at ReferenceHeightMetres (zero disables detail flutter).
    foundation::float32 DetailBendAmplitudeMetres = 0;
    /// Default near-field leaf/blade flutter frequency in cycles per second.
    static constexpr foundation::float32 DEFAULT_DETAIL_FREQUENCY_HZ = 1.6F;
    /// Near-field flutter frequency in cycles per second.
    foundation::float32 DetailBendFrequencyHz = DEFAULT_DETAIL_FREQUENCY_HZ;
    /// Hard upper bound on near-field detail displacement magnitude.
    foundation::float32 MaximumDetailBendMetres = 0;
    /// Distance from camera where near-field detail flutter starts fading out. Zero disables distance fade.
    foundation::float32 DetailFadeStartMetres = 0;
    /// Distance from camera where near-field detail flutter reaches zero. Zero disables distance fade.
    foundation::float32 DetailFadeEndMetres = 0;

    /// Compare all fields of two foliage wind profiles.
    [[nodiscard]] friend constexpr bool operator==(const FoliageWindProfile&,
                                                   const FoliageWindProfile&) noexcept = default;
};

/// Number of float4 words in one FoliageWindInstance GPU record.
inline constexpr foundation::usize FOLIAGE_WIND_INSTANCE_WORDS = 3;

/// GPU/CPU per-instance wind payload matching foliage_wind_layout.h (3 x float4 = 48 bytes).
struct FoliageWindInstance final
{
    /// xy: quadratic main-bend coefficients (m^-1) in mesh-local XZ; z: reference height (m); w: detail amplitude (m).
    foundation::math::Vector4 BendAndHeight{};
    /// xyz: unit mesh-local detail flutter direction; w: detail phase (radians).
    foundation::math::Vector4 DetailDirectionAndPhase{};
    /// xyz: mesh-local detail spatial wave frequencies (rad/m); w: maximum allowed displacement magnitude (m).
    foundation::math::Vector4 DetailWaveAndLimit{};
};
static_assert(sizeof(FoliageWindInstance) == FOLIAGE_WIND_INSTANCE_WORDS * sizeof(foundation::math::Vector4));

/// Deformed mesh-local vertex returned by EvaluateFoliageWindVertex.
struct FoliageWindVertex final
{
    /// Deformed mesh-local position, in metres.
    foundation::math::Vector3 PositionMesh{};
    /// Deformed unit mesh-local shading normal.
    foundation::math::Vector3 NormalMesh{};
    /// Deformed unit mesh-local tangent with handedness in W.
    foundation::math::Vector4 TangentMesh{};
};

/// True when the profile's parameters are finite, nonnegative and self-consistent.
[[nodiscard]] bool IsValidFoliageWindProfile(const FoliageWindProfile& profile) noexcept;

/// True when the wind snapshot is finite and valid (or calm).
[[nodiscard]] bool IsValidFoliageWind(const FoliageWindDescription& wind) noexcept;

/// True when the wind description is configured to actively deform foliage.
[[nodiscard]] bool IsFoliageWindActive(const FoliageWindDescription& wind) noexcept;

/// Sample the mirrored analytic World wind in metres per second at an offset from wind.OriginWorld.
/// Matches GameplayWeather::SampleWind using the same smoothstep layers, traveling gust, sources and speed cap.
[[nodiscard]] foundation::math::Vector3 SampleFoliageWind(const FoliageWindDescription& wind,
                                                          foundation::math::Vector3 offsetFromOrigin) noexcept;

/// Deterministic addressed phase in [0, 2*pi) keyed by (Domain, CellX, CellZ, Layer, Slot).
/// Survives seek, replay, page reordering and floating-origin rebases.
[[nodiscard]] foundation::float32 ComputeFoliagePlacementPhaseRadians(const FoliageKey& key) noexcept;

/// Smooth distance fade in [0, 1] for optional near-field detail flutter. Returns 1 when fade is disabled.
[[nodiscard]] foundation::float32 ComputeFoliageDetailFade(foundation::float32 distanceMetres,
                                                           const FoliageWindProfile& profile) noexcept;

/// Conservative mesh-local displacement bound to add to culling and shadow bounds (zero when calm/fallback/anchored).
[[nodiscard]] foundation::float32 ComputeFoliageWindBoundsMargin(const FoliageWindProfile& profile,
                                                                 const FoliageWindDescription& wind) noexcept;

/// Compute the per-instance wind payload for one placement root. Returns all zeros when calm, fallback or anchored.
[[nodiscard]] FoliageWindInstance ComputeFoliageInstanceWind(const FoliageWindDescription& wind,
                                                             const FoliageWindProfile& profile,
                                                             const foundation::math::Affine3& rootTransform,
                                                             const FoliageKey& key,
                                                             foundation::float32 detailFade) noexcept;

/// CPU twin of the GPU vertex-stage deformation in foliage_wind.luslh.
/// Strictly preserves vertices at or below y = 0 and transforms normals by the exact analytic inverse-transpose
/// Jacobian (and tangents by the Jacobian, preserving handedness).
void EvaluateFoliageWindVertex(const FoliageWindInstance& instance,
                               const foundation::math::Vector3& positionMesh,
                               const foundation::math::Vector3& normalMesh,
                               const foundation::math::Vector4& tangentMesh,
                               FoliageWindVertex& outVertex) noexcept;
} // namespace ludus::graphics::renderer
