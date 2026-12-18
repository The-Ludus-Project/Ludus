#pragma once
#include <ludus/foundation/base/core.h>

#include "../../shaders/wave_connection_layout.h"
#include "wave_scene_queries.h"
#include <ludus/graphics/renderer/wave_tracing.hpp>

namespace ludus::graphics::renderer::internal
{
/// CPU twin of the shader's ScaleWaveWavelengthWorld: the optical wavelength in metres of light of vacuum wavelength
/// wavelengthNanometers, when designWavelengthWorld is the optical wavelength of 550 nm light.
[[nodiscard]] LUDUS_INLINE float64 ScaleWaveWavelengthWorld(float64 designWavelengthWorld,
                                                            float64 wavelengthNanometers) noexcept
{
    return designWavelengthWorld * (wavelengthNanometers / LUDUS_WAVE_SPECTRAL_REFERENCE_WAVELENGTH_NANOMETERS);
}
/// Most triangles a ballistic segment may ignore: the two faces of a diffracting wedge.
inline constexpr usize WAVE_MAX_EXCLUDED_TRIANGLES = 2;
/// Triangles a ballistic segment ignores, such as the faces whose shared edge the segment starts or ends on.
struct WaveExcludedTriangles final
{
    StaticArray<uint32, WAVE_MAX_EXCLUDED_TRIANGLES> Triangles{};
    uint32 Count = 0;
    /// Whether `triangleIndex` is one of the first Count entries.
    [[nodiscard]] LUDUS_INLINE bool Contains(uint32 triangleIndex) const noexcept
    {
        for (uint32 slot = 0; slot < Count; ++slot)
        {
            if (Triangles[slot] == triangleIndex)
            {
                return true;
            }
        }
        return false;
    }
};
/// Coordinates in the interaction frustum's transverse basis, in world-distance units.
struct ProjectedPointFrustum final
{
    float64 X = 0;
    float64 Y = 0;
};
/// Whether any triangle of `region`, projected along its frustum direction onto the transverse plane through the
/// frustum origin, covers `positionFrustum` with nonzero opacity. Degenerate projections cover nothing.
[[nodiscard]] bool IsProjectedPointBlocked(const ReferenceSceneData& scene,
                                           const WaveInteractionRegion& region,
                                           const ProjectedPointFrustum& positionFrustum) noexcept;
/// Outcome of escaping a connection endpoint past nearby geometry.
struct WaveOriginEscape final
{
    /// Distance from the cone origin at which the envelope is first clear; valid when neither flag is set.
    float64 DistanceWorld = 0;
    /// The centre ray was blocked inside the escaped span.
    bool IsBlocked = false;
    /// The escape cap was reached; the rest of the connection is treated as ballistic.
    bool IsEntirelyBallistic = false;
};
/// Declared envelope of a connection's Gaussian mode: a circular cone of Steinberg and Pharr's free-space form
/// (Section 5.1, Eq. 12), whose major radius grows linearly from the source waist. The mode of reduced length L and
/// wavenumber k has waist w0 = sqrt(Sigma^2) = sqrt(L / k) and amplitude radius w(z) = w0 * sqrt(1 + (z / L)^2) at
/// reduced depth z. The cone's footprint is LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS * w0 at the source, and its
/// opening slope is the same number of the mode's far-field divergence w0 / L = 1 / (k * w0). Because
/// sqrt(1 + t^2) <= 1 + t, the cone encloses that number of amplitude radii at every depth.
/// A distant source's mode has its waist at the receiver instead (WaveMode::IsDistantSource), so w(z) <= sqrt(2) * w0
/// over the whole connection and its envelope is the cylinder of LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS * sqrt(2) * w0,
/// the lattice window, with zero slope.
struct WaveEnvelope final
{
    /// Major radius at the source waist, in metres.
    float64 SourceRadiusWorld = 0;
    /// Growth of the radius per metre of reduced depth: the tangent of the opening half-angle.
    float64 Slope = 0;
};
/// A connection's Gaussian mode: Sigma^2 = DistanceWorld / wavenumber over its reduced length DistanceWorld.
struct WaveMode final
{
    /// Square of the waist w0, in square metres.
    float64 SigmaWorldSquared = 0;
    /// Reduced length of the connection, in metres: the mode's Rayleigh range.
    float64 DistanceWorld = 0;
    /// The waist lies at the receiver rather than at the source: the beam of a distant source (WaveConnectionChain).
    bool IsDistantSource = false;
};
/// Reduced depth of a mode's waist from the start of its connection: zero for a finite source, the whole reduced
/// length for a distant one. The paraxial beam at reduced depth z has the complex parameter
/// Sigma^2 + i (z - waist) / k.
[[nodiscard]] LUDUS_INLINE float64 GetWaveWaistDepth(const WaveMode& mode) noexcept
{
    return mode.IsDistantSource == true ? mode.DistanceWorld : 0.0;
}
/// The envelope of `mode`. Its fields must be positive and finite; the chain evaluators validate them first.
[[nodiscard]] WaveEnvelope MakeWaveEnvelope(const WaveMode& mode) noexcept;
/// Envelope radius at reduced depth `depthWorld` from the source, in metres.
[[nodiscard]] LUDUS_INLINE float64 ComputeWaveEnvelopeRadius(const WaveEnvelope& envelope, float64 depthWorld) noexcept
{
    return envelope.SourceRadiusWorld + envelope.Slope * depthWorld;
}
/// Trace the zero-radius centre ray of rayCone over [NearWorld, FarWorld], ignoring `excluded`. A covered
/// triangle blocks the ray. Ready publishes outIsBlocked; a malformed hierarchy returns InvalidDescription.
[[nodiscard]] rhi::RasterStatus TraceWaveBallistic(const ReferenceSceneData& scene,
                                                   math::EllipticalCone rayCone,
                                                   const WaveExcludedTriangles& excluded,
                                                   bool& outIsBlocked) noexcept;
// Adapts the ballistic propagation of Shlomi Steinberg and Matt Pharr, "Wave Tracing: Generalizing The Path Integral
// To Wave Optics", Computer Graphics Forum 45(2), e70322 (2026), Section 5.1, https://doi.org/10.1111/cgf.70322.
// Their renderer starts at 10 wavelengths and doubles up to 2^10; this profile starts at
// LUDUS_WAVE_CONNECTION_BALLISTIC_WAVELENGTHS, grows by LUDUS_WAVE_CONNECTION_BALLISTIC_SCALE and keeps a
// binary32 rounding guard (render-graph-authoring.md, "Declared scalar connection integral").
/// Grow the distance from cone.NearWorld by LUDUS_WAVE_CONNECTION_BALLISTIC_SCALE until the envelope over the
/// next cone.NearWorld is clear of geometry, up to LUDUS_WAVE_CONNECTION_MAX_BALLISTIC_WAVELENGTHS wavelengths.
/// shouldTraceBallistic also tests the centre ray across the skipped span and stops when it is blocked.
/// Returns Unsupported after LUDUS_WAVE_CONNECTION_ESCAPE_ATTEMPTS attempts.
[[nodiscard]] rhi::RasterStatus EscapeWaveOrigin(const ReferenceSceneData& scene,
                                                 const math::EllipticalCone& cone,
                                                 float64 wavelengthWorld,
                                                 bool shouldTraceBallistic,
                                                 WaveOriginEscape& outEscape) noexcept;
/// Coherent scalar Gaussian-mode connection through the current scene. Source emits a Gaussian waist
/// with Sigma = distance / wavenumber; detector samples the field on the mean axis. Geometry in each
/// interaction frustum is projected along propagation onto its midpoint screen. Sequential angular-spectrum
/// propagation accounts for interference across all open cells and successive regions; surfaces are opaque
/// according to their fixed-mip coverage. Returns field divided by the unobstructed analytic Gaussian field.
/// No reflection or polarization is performed here. Caller supplies a finite unit direction, positive metres,
/// receiverWorld retains the independently offset receiver for ballistic visibility; direction/distance define
/// the propagation axis. wavelength/distance <= 1/32 and valid scene data. Failure preserves outField. No
/// allocation/shared state.
[[nodiscard]] rhi::RasterStatus EvaluateWaveConnectionToReceiver(const ReferenceSceneData& scene,
                                                                 math::Vector3d sourceWorld,
                                                                 math::Vector3d receiverWorld,
                                                                 math::Vector3d directionWorld,
                                                                 float64 distanceWorld,
                                                                 float64 wavelengthWorld,
                                                                 WaveField& outField) noexcept;

/// Most straight legs of one relayed connection: the light leg and one after each specular interface event.
inline constexpr usize WAVE_MAX_CONNECTION_LEGS = LUDUS_WAVE_CONNECTION_LEGS;
/// One straight leg of a relayed connection, ordered from the light towards the receiver.
struct WaveConnectionLeg final
{
    /// Offset start: the light endpoint or the interface event that begins this leg.
    math::Vector3d BeginWorld{};
    /// Offset end: the next interface event or the receiver. The far endpoint escape starts here.
    math::Vector3d EndWorld{};
    /// Unit propagation direction of the leg.
    math::Vector3d DirectionWorld{};
    /// Positive geometric length along DirectionWorld, in metres.
    float64 LengthWorld = 0;
    /// Positive real refractive index of the leg's medium. Paraxial propagation uses LengthWorld / RefractiveIndex.
    float64 RefractiveIndex = 1;
    /// The interface event that begins this leg reflects; otherwise it transmits. Ignored for the first leg.
    bool IsReflectedEntry = false;
};
/// A light-to-receiver connection through zero or more specular interface events, as a chain of straight legs.
struct WaveConnectionChain final
{
    StaticArray<WaveConnectionLeg, WAVE_MAX_CONNECTION_LEGS> Legs{};
    uint32 LegCount = 0;
    /// The chain carries a distant (directional or environment) source's beam. Its first leg begins on the virtual
    /// source plane across the first leg's axis, beyond the scene (TryMakeDistantWaveSourceDistance), and its Gaussian
    /// mode of the same reduced length has its waist at the receiver: the narrowest beam that reaches the receiver
    /// from that plane. The UTD operator takes a plane wave along the first leg instead of a point source. See
    /// render-graph-authoring.md, "Distant and environment emission".
    bool IsDistantSource = false;
};
/// The one-leg chain of a straight connection in air from sourceWorld to receiverWorld, of length distanceWorld
/// along the unit directionWorld. Inputs are not validated here; the chain evaluators reject invalid legs.
[[nodiscard]] WaveConnectionChain MakeStraightWaveConnectionChain(math::Vector3d sourceWorld,
                                                                  math::Vector3d receiverWorld,
                                                                  math::Vector3d directionWorld,
                                                                  float64 distanceWorld) noexcept;
/// Append the leg from beginWorld to endWorld. Returns false, leaving the chain unchanged, when it is full, the
/// endpoints coincide or are not finite, or refractiveIndex is not finite and positive.
[[nodiscard]] bool TryAppendWaveConnectionLeg(WaveConnectionChain& inoutChain,
                                              math::Vector3d beginWorld,
                                              math::Vector3d endWorld,
                                              float64 refractiveIndex,
                                              bool isReflectedEntry) noexcept;
/// Unit transverse frame of every leg of a chain, carried across its interface events.
struct WaveConnectionFrames final
{
    /// First transverse axis of each leg; the second is Handedness * Cross(DirectionWorld, AxisXWorld).
    StaticArray<math::Vector3d, WAVE_MAX_CONNECTION_LEGS> AxisXWorld{};
    /// +1 or -1: each reflection mirrors the transverse plane, so the carried frame changes handedness.
    StaticArray<float64, WAVE_MAX_CONNECTION_LEGS> Handedness{};
};
/// Geometric distance from originWorld, against unit towardLightWorld, to the virtual source plane of a distant source:
/// the plane tangent to the sphere bounding the scene hierarchy's root, moved out by four endpoint escapes so that the
/// source escape never reaches scene geometry, and at least LUDUS_WAVE_DISTANT_SOURCE_MIN_WAVELENGTHS wavelengths.
/// An empty hierarchy places the plane at that minimum. Returns false, leaving outDistanceWorld unchanged, for root
/// bounds or a distance that is not finite.
[[nodiscard]] bool TryMakeDistantWaveSourceDistance(const ReferenceSceneData& scene,
                                                    math::Vector3d originWorld,
                                                    math::Vector3d towardLightWorld,
                                                    float64 wavelengthWorld,
                                                    float64& outDistanceWorld) noexcept;
/// The one-leg distant chain to receiverWorld from a source in the unit direction towardLightWorld: from the virtual
/// source plane at TryMakeDistantWaveSourceDistance, along -towardLightWorld. Returns false, leaving outChain
/// unspecified, when the distance or a leg is not finite.
[[nodiscard]] bool TryMakeDistantWaveConnectionChain(const ReferenceSceneData& scene,
                                                     math::Vector3d receiverWorld,
                                                     math::Vector3d towardLightWorld,
                                                     float64 wavelengthWorld,
                                                     WaveConnectionChain& outChain) noexcept;
/// Carry the first leg's transverse frame through the chain: a reflection applies the Householder mirror of its
/// interface (normal along the difference of the two directions), a transmission the rotation taking one direction
/// to the next. Returns false for a chain with no legs, a reflection that does not turn the direction or a
/// transmission that reverses it.
[[nodiscard]] bool TryMakeWaveConnectionFrames(const WaveConnectionChain& chain,
                                               WaveConnectionFrames& outFrames) noexcept;
/// The envelope cone of one leg, from leg.BeginWorld along its direction, with zero near and far clips for the caller
/// to set. The leg starts at reduced depth legStartReducedWorld; its geometric depth advances the reduced depth by
/// 1 / RefractiveIndex per metre, so the cone's slope is the envelope's divided by the index. The major axis is the
/// leg's carried frame axis, and the cone is circular: a stigmatic chain's mode is circular in every leg. An astigmatic
/// chain uses MakeWaveAstigmaticLegEnvelopeCone instead.
[[nodiscard]] math::EllipticalCone MakeWaveLegEnvelopeCone(const WaveEnvelope& envelope,
                                                           const WaveConnectionLeg& leg,
                                                           math::Vector3d axisXWorld,
                                                           float64 legStartReducedWorld) noexcept;

/// A real 2x2 matrix on the transverse coordinates (X, Y) of a connection frame, by rows.
struct WaveTransverseMap final
{
    float64 XX = 1;
    float64 XY = 0;
    float64 YX = 0;
    float64 YY = 1;
};
/// A symmetric real 2x2 matrix on transverse coordinates.
struct WaveTransverseSymmetric final
{
    float64 XX = 0;
    float64 XY = 0;
    float64 YY = 0;
};

inline constexpr usize WAVE_GRID_CELLS = static_cast<usize>(LUDUS_WAVE_CONNECTION_CELLS);
using WaveGrid = StaticArray<WaveField, WAVE_GRID_CELLS>;

struct WavePropagation final
{
    float64 DistanceWorld;
    float64 WavelengthWorld;
    float64 HalfWidthWorld;
    /// Astigmatic propagation uses this reduced-distance matrix and a separate half width for its second axis.
    bool IsAstigmatic = false;
    WaveTransverseSymmetric DistanceMatrixWorld{};
    float64 HalfWidthYWorld = 0;
};

/// Transform rows then columns, in place. The inverse divides by the cell count.
void TransformWaveGrid(WaveGrid& inoutGrid, bool isInverse) noexcept;
/// Apply the unit-modulus paraxial transfer to a periodic lattice, in place.
void PropagateGrid(WaveGrid& inoutGrid, const WavePropagation& propagation) noexcept;

/// A complex symmetric 2x2 matrix on transverse coordinates, such as a Gaussian beam's matrix.
struct WaveComplexSymmetric final
{
    WaveField XX{};
    WaveField XY{};
    WaveField YY{};
};
/// numerator / denominator.
[[nodiscard]] WaveField DivideWaveFields(WaveField numerator, WaveField denominator) noexcept;
/// The principal square root, with a nonnegative real part.
[[nodiscard]] WaveField ComputeWaveFieldSquareRoot(WaveField value) noexcept;
[[nodiscard]] WaveField ComputeWaveComplexDeterminant(const WaveComplexSymmetric& value) noexcept;
[[nodiscard]] WaveComplexSymmetric InvertWaveComplexSymmetric(const WaveComplexSymmetric& value) noexcept;
/// (x, y) value (x, y)^T.
[[nodiscard]] WaveField EvaluateWaveComplexQuadratic(const WaveComplexSymmetric& value, float64 x, float64 y) noexcept;
/// M S M^T.
[[nodiscard]] WaveTransverseSymmetric TransformWaveSymmetric(const WaveTransverseMap& map,
                                                             const WaveTransverseSymmetric& value) noexcept;
/// Eigen-decomposition of a symmetric 2x2 matrix: Larger >= Smaller, and the unit eigenvector (Cosine, Sine) of Larger.
struct WaveSymmetricAxes final
{
    float64 Larger = 0;
    float64 Smaller = 0;
    float64 Cosine = 1;
    float64 Sine = 0;
};
/// Decompose `value` into WaveSymmetricAxes. An isotropic matrix keeps the first axis (Cosine 1, Sine 0); equal
/// diagonals with XY != 0 give the diagonal eigenvector, with no atan2 of a zero denominator.
[[nodiscard]] WaveSymmetricAxes DecomposeWaveSymmetric(const WaveTransverseSymmetric& value) noexcept;
/// Paraxial astigmatism of a chain's Gaussian mode, carried leg by leg (render-graph-authoring.md, "Astigmatic
/// relays"). Oblique refraction between different indices magnifies the beam in the plane of incidence by
/// cos(theta_t) / cos(theta_i); reflections and normal incidence do not. In the first leg's transverse coordinates the
/// chain is then free propagation over the matrix reduced distance D(s), which grows by (l / n) M^-1 M^-T over a leg
/// of geometric length l and index n, with M the product of the interface magnifications so far.
struct WaveAstigmatism final
{
    /// M: the first leg's transverse coordinates to the current leg's carried coordinates (WaveConnectionFrames).
    WaveTransverseMap SourceToLeg{};
    /// D at the start of the current leg (or, after the last leg, at the receiver), in the first leg's coordinates.
    WaveTransverseSymmetric DistanceWorld{};
    /// Some interface so far magnified anamorphically. While false, M is the identity and D is exactly the scalar
    /// reduced distance times the identity.
    bool IsAstigmatic = false;
};
/// Apply the interface event that begins leg `leg` (at least 1), measured in the previous leg's carried frame.
void EnterWaveAstigmaticLeg(const WaveConnectionChain& chain,
                            const WaveConnectionFrames& frames,
                            uint32 leg,
                            WaveAstigmatism& inoutAstigmatism) noexcept;
/// Advance over a leg of reduced length reducedLengthWorld: D += reducedLengthWorld M^-1 M^-T.
void AdvanceWaveAstigmatism(float64 reducedLengthWorld, WaveAstigmatism& inoutAstigmatism) noexcept;
/// D(s) at reduced depth reducedDepthWorld inside the current leg, which starts at legStartReducedWorld.
[[nodiscard]] WaveTransverseSymmetric ComputeWaveAstigmaticDistance(const WaveAstigmatism& legStart,
                                                                    float64 legStartReducedWorld,
                                                                    float64 reducedDepthWorld) noexcept;
/// The astigmatism of a whole chain: M of its last leg, D at its receiver and whether any interface is anamorphic.
[[nodiscard]] WaveAstigmatism MeasureWaveAstigmatism(const WaveConnectionChain& chain,
                                                     const WaveConnectionFrames& frames) noexcept;
/// One leg's astigmatism, as deviations from the stigmatic mode in the leg's frame basis (AxisXWorld,
/// Cross(DirectionWorld, AxisXWorld)) at virtual (apparent) depth z from the leg's virtual source: the source's
/// apparent-depth matrix is z I + Source and the receiver's (V - z) I + Receiver, with V the virtual distance n L.
/// Both are zero for a stigmatic chain. Units are metres of virtual depth.
struct WaveLegAstigmatism final
{
    WaveTransverseSymmetric SourceWorld{};
    WaveTransverseSymmetric ReceiverWorld{};
    /// The chain is astigmatic; otherwise both deviations are zero and the stigmatic operators apply unchanged.
    bool IsAstigmatic = false;
};
/// Scalar positions of a leg along its chain, in reduced metres.
struct WaveLegDepths final
{
    /// Reduced depth of the leg's start.
    float64 StartReducedWorld = 0;
    /// The chain's reduced length L.
    float64 DistanceReducedWorld = 0;
};
/// The leg astigmatism of the leg that `legStart` begins, given the chain's total astigmatism `total`.
[[nodiscard]] WaveLegAstigmatism MakeWaveLegAstigmatism(const WaveAstigmatism& legStart,
                                                        const WaveAstigmatism& total,
                                                        const WaveConnectionLeg& leg,
                                                        float64 handedness,
                                                        const WaveLegDepths& depths) noexcept;
/// The envelope cone of an astigmatic leg, from leg.BeginWorld along its direction, with zero near and far clips: an
/// elliptical cone that encloses LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS times the bound w0 + (divergence * depth) of
/// MakeWaveEnvelope generalized to the astigmatic mode at both ends of the leg, and so over the whole leg. It equals
/// MakeWaveLegEnvelopeCone for zero deviations, up to rounding. wavenumberWorld is the vacuum wavenumber.
[[nodiscard]] math::EllipticalCone MakeWaveAstigmaticLegEnvelopeCone(const WaveConnectionLeg& leg,
                                                                     math::Vector3d axisXWorld,
                                                                     const WaveLegAstigmatism& astigmatism,
                                                                     const WaveLegDepths& depths,
                                                                     float64 wavenumberWorld,
                                                                     bool isDistantSource) noexcept;
/// Coherent angular-spectrum connection relayed through the chain's interface events. The paraxial Gaussian mode of
/// the reduced length (the sum of each leg's LengthWorld / RefractiveIndex) propagates along the legs in its carried
/// transverse frame, through the interaction regions of every leg, and is observed on the axis at the receiver.
/// The field is divided by the unobstructed field of the same chain, so interface reflectance and transmittance stay
/// with the caller's classical throughput. A one-leg chain is EvaluateWaveConnectionToReceiver. Legs shorter than
/// twice the endpoint escape propagate without interaction regions; the caller's own path traced them clear.
/// Failure preserves outField. No allocation or shared state.
[[nodiscard]] rhi::RasterStatus EvaluateWaveChainConnection(const ReferenceSceneData& scene,
                                                            const WaveConnectionChain& chain,
                                                            float64 wavelengthWorld,
                                                            WaveField& outField) noexcept;

[[nodiscard]] rhi::RasterStatus EvaluateWaveConnection(const ReferenceSceneData& scene,
                                                       math::Vector3d sourceWorld,
                                                       math::Vector3d directionWorld,
                                                       float64 distanceWorld,
                                                       float64 wavelengthWorld,
                                                       WaveField& outField) noexcept;
/// Start a specular chain whose first camera segment begins at the receiver `originWorld`: a non-specular vertex
/// or the camera, where coherence ends.
void BeginWaveRelay(ReferenceOpticalRelay& outRelay, math::Vector3 originWorld) noexcept;
/// Record a glass event at the end of the current camera segment and begin the next one at the event's surface
/// position `nextOriginWorld` (not the offset continuation origin, which lies beyond a transmitting interface). The
/// event infers the medium on both of its sides from the dielectric's convention: a solid dielectric (isSolid) of index
/// eta fills the viewer's side when isViewerInside, and a reflection stays on that side while a transmission crosses.
/// A thin dielectric has air on both sides. A segment that two events infer differently, or a chain longer than
/// LUDUS_WAVE_CONNECTION_LEGS, sets HasConflict.
void AppendWaveRelayEvent(ReferenceOpticalRelay& inoutRelay,
                          bool isSolid,
                          float32 eta,
                          bool isViewerInside,
                          bool isReflected,
                          math::Vector3 nextOriginWorld) noexcept;
/// The light-ordered chain from `sourceWorld` (the emitter the last camera segment reached) back through the relay's
/// glass events to its receiver. Returns false, leaving outChain unspecified, for a conflicting relay, one with no
/// glass event or degenerate legs.
[[nodiscard]] bool TryMakeWaveRelayChain(const ReferenceOpticalRelay& relay,
                                         math::Vector3 sourceWorld,
                                         WaveConnectionChain& outChain) noexcept;
/// The distant chain of a source in the unit direction towardLightWorld, which the relay's last camera segment
/// escaped along, relayed back through the relay's glass events to its receiver: TryMakeWaveRelayChain from the virtual
/// source plane beyond the last glass event (TryMakeDistantWaveSourceDistance), with IsDistantSource set. Returns false
/// where TryMakeWaveRelayChain does or the plane distance is not finite.
[[nodiscard]] bool TryMakeDistantWaveRelayChain(const ReferenceSceneData& scene,
                                                const ReferenceOpticalRelay& relay,
                                                math::Vector3d towardLightWorld,
                                                float64 wavelengthWorld,
                                                WaveConnectionChain& outChain) noexcept;
/// Angular standard deviation in radians, per transverse axis, of the directions of a distant source whose declared
/// spatial coherence width is coherenceWidthWorld at referenceWavelengthWorld: lambda / (2 pi l), the spread of the
/// plane waves that make up a Gaussian Schell-model field of that width. Zero for a zero width, which declares no
/// partial coherence. Both inputs must be finite and nonnegative; the reference wavelength positive.
[[nodiscard]] float64 ComputeDistantCoherenceDeviation(float64 coherenceWidthWorld,
                                                       float64 referenceWavelengthWorld) noexcept;
/// The two unit draws in [0,1) from which SampleDistantCoherenceDirection makes its normal deviates.
struct DistantCoherenceDraws final
{
    /// Draw of the deviates' radius.
    float64 First = 0;
    /// Draw of the deviates' angle.
    float64 Second = 0;
};
/// One direction of a distant source's Gaussian Schell-model ensemble: the unit towardLightWorld tilted along its two
/// transverse axes (MakeWaveConnectionAxis in wave_connection.slang) by deviationRadians times two independent standard
/// normal deviates, which the Box-Muller transform makes from `draws`. Returns towardLightWorld unchanged for a zero
/// deviation. See render-graph-authoring.md, "Distant and environment emission".
[[nodiscard]] math::Vector3d SampleDistantCoherenceDirection(math::Vector3d towardLightWorld,
                                                             float64 deviationRadians,
                                                             DistantCoherenceDraws draws) noexcept;
} // namespace ludus::graphics::renderer::internal
