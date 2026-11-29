#pragma once
#include <ludus/foundation/base/core.h>

#include "wave_connection.h"

// Edge-diffraction connections of the wave-tracing profile: the shared connection driver and the Uniform Theory
// of Diffraction (UTD) operator. See wave_edge_diffraction.cpp for the UTD field, attribution and limits, and
// wave_fraunhofer_diffraction.h for the Fraunhofer edge operator.
namespace ludus::graphics::renderer::internal
{
/// Corners of a triangle.
inline constexpr uint32 WAVE_TRIANGLE_CORNERS = 3;
/// FindWaveTriangleCorner's result when no corner matches.
inline constexpr uint32 WAVE_NO_TRIANGLE_CORNER = WAVE_TRIANGLE_CORNERS;
/// Inputs that an edge operator shares across the interaction regions of one connection.
struct WaveEdgeConnection final
{
    math::Vector3d SourceWorld{};
    math::Vector3d ReceiverWorld{};
    /// Unit propagation axis from the source towards the receiver.
    math::Vector3d DirectionWorld{};
    /// Unit transverse axis of the connection frame; the other is Cross(DirectionWorld, AxisXWorld).
    math::Vector3d AxisXWorld{};
    float64 DistanceWorld = 0;
    float64 WavelengthWorld = 0;
    /// Sigma^2 = distance / wavenumber of the connection's Gaussian beam, in square metres.
    float64 SigmaWorldSquared = 0;
    /// Radius of the envelope cone (MakeWaveEnvelope) at SourceWorld, beyond which the connection ignores geometry.
    float64 EnvelopeRadiusWorld = 0;
    /// Growth of the envelope radius per metre of depth from SourceWorld along DirectionWorld.
    float64 EnvelopeSlope = 0;
    /// Span at each endpoint whose own surface geometry is not diffracted.
    float64 EndpointEscapeWorld = 0;
    /// Coordinate rounding scale of the connection, for offsets that must stay resolvable.
    float64 RoundoffWorld = 0;
    /// The centre ray between the escaped endpoints is blocked.
    bool IsBallisticBlocked = false;
    /// Depth from SourceWorld at which this leg's own geometry begins: zero for a straight connection. Past a
    /// relay's interface event, SourceWorld is the virtual (apparent-depth) source, so the incident ray is tested for
    /// clearance only beyond this depth.
    float64 LegBeginWorld = 0;
    /// Depth from SourceWorld at which this leg's geometry ends: DistanceWorld for a straight connection. The
    /// diffracted ray is tested for clearance only before it.
    float64 LegEndWorld = 0;
    /// Depth from SourceWorld of the Gaussian mode's waist: zero for a finite source, DistanceWorld for a distant one.
    float64 WaistDepthWorld = 0;
    /// The source is distant (WaveConnectionChain::IsDistantSource): SourceWorld lies on its virtual source plane
    /// across DirectionWorld, incident rays run parallel to DirectionWorld, and the UTD operator diffracts a plane
    /// wave.
    bool IsDistantSource = false;
};
/// Start of the incident ray that reaches pointWorld: SourceWorld for a finite source, and the point's foot on the
/// virtual source plane for a distant one.
[[nodiscard]] LUDUS_INLINE math::Vector3d GetWaveIncidentOriginWorld(const WaveEdgeConnection& connection,
                                                                     math::Vector3d pointWorld) noexcept
{
    if (connection.IsDistantSource == false)
    {
        return connection.SourceWorld;
    }
    return pointWorld -
           connection.DirectionWorld * math::Dot(pointWorld - connection.SourceWorld, connection.DirectionWorld);
}
/// Adds one operator's diffracted fields for the edges of `region` to inoutField; failure may leave it partial.
using AddWaveEdgeRegionFields = rhi::RasterStatus (*)(const ReferenceSceneData& scene,
                                                      const WaveEdgeConnection& connection,
                                                      const WaveInteractionRegion& region,
                                                      WaveField& inoutField) noexcept;
/// Shared edge-connection driver: the ballistic field (one when the centre ray between the escaped endpoints is
/// clear, otherwise zero) plus the fields `addRegionFields` adds for each interaction region along the connection.
/// Endpoint escapes are excluded, and geometry continuing straight past a region is skipped as the angular-spectrum
/// operator skips it. Accepts and rejects the same inputs as EvaluateWaveConnectionToReceiver; too many regions
/// return Unsupported. Failure preserves outField. No allocation or shared state.
[[nodiscard]] rhi::RasterStatus EvaluateWaveEdgeConnection(const ReferenceSceneData& scene,
                                                           math::Vector3d sourceWorld,
                                                           math::Vector3d receiverWorld,
                                                           math::Vector3d directionWorld,
                                                           float64 distanceWorld,
                                                           float64 wavelengthWorld,
                                                           AddWaveEdgeRegionFields addRegionFields,
                                                           WaveField& outField) noexcept;
/// The shared edge-connection driver relayed through a chain of legs. Each leg is evaluated as the virtual straight
/// connection a paraxial observer in its medium sees: the source and receiver at the refractive index times their
/// reduced distances (apparent depth) along the leg's axis, at the wavelength in the medium. That connection has the
/// reduced chain's Gaussian kernel. Only the leg's own interaction regions are visited, and diffracted rays are tested
/// for clearance within the leg. The result is single diffraction along the chain: the product of the legs' ballistic
/// fields plus each leg's diffracted field times the other legs' ballistic fields. A one-leg chain is
/// EvaluateWaveEdgeConnection. Accepts and rejects what EvaluateWaveChainConnection does; failure preserves outField.
[[nodiscard]] rhi::RasterStatus EvaluateWaveEdgeChain(const ReferenceSceneData& scene,
                                                      const WaveConnectionChain& chain,
                                                      float64 wavelengthWorld,
                                                      AddWaveEdgeRegionFields addRegionFields,
                                                      WaveField& outField) noexcept;
/// Whether the segment from nearWorld past `beginWorld` to farMarginWorld before `endWorld` is clear of covered
/// triangles other than `excluded`. Ready publishes outIsClear; a malformed hierarchy returns InvalidDescription.
[[nodiscard]] rhi::RasterStatus IsWaveSegmentClear(const ReferenceSceneData& scene,
                                                   math::Vector3d beginWorld,
                                                   math::Vector3d endWorld,
                                                   float64 nearWorld,
                                                   float64 farMarginWorld,
                                                   const WaveExcludedTriangles& excluded,
                                                   bool& outIsClear) noexcept;
/// Corner of `triangle` whose position equals `position` bit for bit, or WAVE_NO_TRIANGLE_CORNER.
[[nodiscard]] uint32 FindWaveTriangleCorner(const ReferenceTriangle& triangle, math::Vector3 position) noexcept;
/// Coverage of `triangle` at barycentric `weights` of its corners, as ordinary visibility sees it. Geometry-only
/// scenes without instances are opaque.
[[nodiscard]] bool IsWaveTriangleCovered(const ReferenceSceneData& scene,
                                         const ReferenceTriangle& triangle,
                                         const StaticArray<float64, WAVE_TRIANGLE_CORNERS>& weights) noexcept;
/// Most faces that meet at a diffracting edge: one for a half-plane, two for a wedge.
inline constexpr usize UTD_MAX_EDGE_FACES = 2;
/// A straight edge segment and the faces that meet along it.
struct UtdEdge final
{
    math::Vector3d BeginWorld{};
    math::Vector3d EndWorld{};
    /// Unit directions perpendicular to the edge, each lying in one face and pointing into it.
    StaticArray<math::Vector3d, UTD_MAX_EDGE_FACES> FaceDirectionsWorld{};
    /// One face is a thin half-plane; two faces bound a wedge.
    uint32 FaceCount = 0;
};
/// One edge's diffracted contribution to a source/receiver connection.
struct UtdEdgeField final
{
    /// Diffracted field divided by the unobstructed free-space field at the receiver.
    WaveField Field{};
    /// Diffraction point on the edge, where incident and diffracted rays make equal angles with the edge.
    math::Vector3d PointWorld{};
    /// The edge diffracts this connection: the point lies inside the segment, source and receiver share the
    /// exterior, and the edge is a silhouette seen from one of them.
    bool IsDiffracting = false;
};
/// G(X) = F(X) / sqrt(X) of Kouyoumjian and Pathak's transition function F, for X >= 0. G(0) is
/// sqrt(pi) exp(i pi / 4); G(X) approaches 1 / sqrt(X) for large X.
[[nodiscard]] WaveField EvaluateUtdTransitionRatio(float64 argument) noexcept;
/// Diffracted field of `edge` for a point source and a receiver, using the incident shadow-boundary terms of
/// the Kouyoumjian-Pathak wedge coefficient. Geometry is in metres. Returns IsDiffracting false, with a zero
/// field, when the edge does not diffract this pair or the geometry is degenerate.
[[nodiscard]] UtdEdgeField EvaluateUtdEdgeField(const UtdEdge& edge,
                                                math::Vector3d sourceWorld,
                                                math::Vector3d receiverWorld,
                                                float64 wavelengthWorld) noexcept;
/// A unit plane wave incident on an edge: a distant source's field.
struct UtdPlaneWave final
{
    /// Unit propagation direction, from the source towards the receiver.
    math::Vector3d PropagationWorld{};
};
/// Diffracted field of `edge` for the unit plane `wave`, relative to that plane wave at the receiver:
/// EvaluateUtdEdgeField's limit as the source recedes against the propagation direction. The distance parameter becomes
/// rho sin(beta0), with rho the receiver's distance from the edge line, and the spreading factor tends to one. Returns
/// IsDiffracting false when the wave runs along the edge or the edge does not diffract.
[[nodiscard]] UtdEdgeField EvaluateUtdPlaneWaveEdgeField(const UtdEdge& edge,
                                                         UtdPlaneWave wave,
                                                         math::Vector3d receiverWorld,
                                                         float64 wavelengthWorld) noexcept;
/// UTD connection through the current scene: the ballistic field (one when the straight segment is clear,
/// otherwise zero) plus the coherent single-diffraction fields of scene edges whose diffraction points lie in
/// the connection's envelope cone. Fields are relative to the unobstructed free-space field. Accepts the
/// same inputs as EvaluateWaveConnectionToReceiver and fails the same way: invalid input returns
/// InvalidDescription, a full interaction region CapacityExceeded and too many regions or escape attempts
/// Unsupported. Failure preserves outField. No allocation or shared state.
[[nodiscard]] rhi::RasterStatus EvaluateUtdConnectionToReceiver(const ReferenceSceneData& scene,
                                                                math::Vector3d sourceWorld,
                                                                math::Vector3d receiverWorld,
                                                                math::Vector3d directionWorld,
                                                                float64 distanceWorld,
                                                                float64 wavelengthWorld,
                                                                WaveField& outField) noexcept;
/// UTD connection relayed through the chain's interface events: EvaluateWaveEdgeChain with the UTD edge operator.
[[nodiscard]] rhi::RasterStatus EvaluateUtdChainConnection(const ReferenceSceneData& scene,
                                                           const WaveConnectionChain& chain,
                                                           float64 wavelengthWorld,
                                                           WaveField& outField) noexcept;
} // namespace ludus::graphics::renderer::internal
