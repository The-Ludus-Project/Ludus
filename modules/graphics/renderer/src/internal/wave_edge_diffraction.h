#pragma once
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/geometry.hpp>

#include "../../shaders/wave_connection_layout.h"
#include "wave_connection.h"
#include "wave_sampling.h"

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
    /// +1 or -1: the carried frame's handedness (WaveConnectionFrames::Handedness), whose second polarization axis is
    /// FrameHandedness * Cross(DirectionWorld, AxisXWorld). Only the polarization of conducting edges reads it.
    float64 FrameHandedness = 1;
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
    /// The leg's astigmatism in the frame basis (AxisXWorld, Cross(DirectionWorld, AxisXWorld)), in virtual metres
    /// (WaveLegAstigmatism): the source's apparent-depth matrix at depth z is z I + Source, the receiver's
    /// (DistanceWorld - z) I + Receiver. Zero for a stigmatic chain, which leaves every operator unchanged.
    WaveLegAstigmatism Astigmatism{};
    /// Minor/major radius ratio of the envelope's elliptical cross-section, whose major radius at depth z is
    /// EnvelopeRadiusWorld + EnvelopeSlope z; one for a circular envelope.
    float64 EnvelopeMinorToMajor = 1;
    /// Unit major axis of the envelope's cross-section, transverse to DirectionWorld. Unused for a circular envelope.
    math::Vector3d EnvelopeAxisXWorld{};
};
/// Whether radialWorld, a vector transverse to the connection's axis, lies inside the envelope's cross-section of
/// major radius radiusWorld (an ellipse of EnvelopeMinorToMajor about EnvelopeAxisXWorld, or a circle).
[[nodiscard]] bool IsInsideWaveEdgeEnvelope(const WaveEdgeConnection& connection,
                                            math::Vector3d radialWorld,
                                            float64 radiusWorld) noexcept;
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
/// The anisotropic part of a connection's coherent Jones matrix, relative to its unobstructed field, in the transverse
/// frame (x, y) of its first leg: with the isotropic field I that a scalar operator returns, the matrix is
/// [[I + Linear, Diagonal + Rotation], [Diagonal - Rotation, I - Linear]]. Fields keep the operators' exp(-i k r)
/// convention. Zero for every operator but conducting UTD edges (wave_edge_diffraction.cpp, "Conducting edges"), so a
/// zero anisotropy leaves polarization unchanged.
struct WaveJonesAnisotropy final
{
    WaveField Linear{};
    WaveField Diagonal{};
    WaveField Rotation{};
};
/// Whether every component of `anisotropy` is zero.
[[nodiscard]] bool IsWaveJonesIsotropic(const WaveJonesAnisotropy& anisotropy) noexcept;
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
/// reduced chain's Gaussian kernel; an astigmatic chain gives it the leg's astigmatism (WaveLegAstigmatism) and
/// elliptical envelope. Only the leg's own interaction regions are visited, and diffracted rays are tested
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
/// Whether `bounds` hold both ends of an edge (IsUtdEdgeInsideBounds in wave_edge_diffraction.slang). A face's bounds,
/// and so every hierarchy node above it, contain both of its corners exactly, so an edge search descends only into
/// nodes that pass.
[[nodiscard]] bool IsWaveEdgeInsideBounds(const math::Aabb3& bounds, math::Vector3 begin, math::Vector3 end) noexcept;
/// Corner of `triangle` whose position equals `position` bit for bit, or WAVE_NO_TRIANGLE_CORNER.
[[nodiscard]] uint32 FindWaveTriangleCorner(const ReferenceTriangle& triangle, math::Vector3 position) noexcept;
/// A scene triangle that has an edge's two endpoints as corners.
struct WaveEdgeFace final
{
    uint32 TriangleIndex = 0;
    uint32 BeginCorner = 0;
    uint32 EndCorner = 0;
};
/// The faces of the edge from `begin` to `end` outside `region`: the scene triangles that are not in the region and
/// have both endpoints as corners, bit for bit. A region holds the triangles within its depth slab, so the other face
/// of an edge can lie beyond it, as for the diagonal of a quad that the slab cuts. Ready publishes up to
/// WAVE_MAX_EXCLUDED_TRIANGLES faces in outFaces and their count in outCount; a count of WAVE_MAX_EXCLUDED_TRIANGLES
/// means at least that many. A malformed hierarchy returns InvalidDescription and preserves both outputs.
[[nodiscard]] rhi::RasterStatus
FindWaveEdgeFacesOutsideRegion(const ReferenceSceneData& scene,
                               const WaveInteractionRegion& region,
                               math::Vector3 begin,
                               math::Vector3 end,
                               StaticArray<WaveEdgeFace, WAVE_MAX_EXCLUDED_TRIANGLES>& outFaces,
                               uint32& outCount) noexcept;
/// Coverage of `triangle` at barycentric `weights` of its corners, as ordinary visibility sees it. Geometry-only
/// scenes without instances are opaque.
[[nodiscard]] bool IsWaveTriangleCovered(const ReferenceSceneData& scene,
                                         const ReferenceTriangle& triangle,
                                         const StaticArray<float64, WAVE_TRIANGLE_CORNERS>& weights) noexcept;
/// Whether `triangle`'s material is a conductor (Conductor or AnisotropicMetal), whose edges the conducting edge model
/// treats as perfectly conducting. Geometry-only scenes without instances conduct nowhere.
[[nodiscard]] bool IsWaveTriangleConducting(const ReferenceSceneData& scene,
                                            const ReferenceTriangle& triangle) noexcept;
/// Most faces that meet at a diffracting edge: one for a half-plane, two for a wedge.
inline constexpr usize UTD_MAX_EDGE_FACES = LUDUS_WAVE_UTD_MAX_EDGE_FACES;
/// A straight edge segment and the faces that meet along it.
struct UtdEdge final
{
    math::Vector3d BeginWorld{};
    math::Vector3d EndWorld{};
    /// Unit directions perpendicular to the edge, each lying in one face and pointing into it.
    StaticArray<math::Vector3d, UTD_MAX_EDGE_FACES> FaceDirectionsWorld{};
    /// One face is a thin half-plane; two faces bound a wedge.
    uint32 FaceCount = 0;
    /// The faces are perfect conductors: the field adds Kouyoumjian and Pathak's reflection shadow-boundary terms,
    /// tapered at their boundaries, as UtdEdgeField::ReflectionField. False is the absorbing edge.
    bool IsConducting = false;
    /// The edge is the whole line through BeginWorld and EndWorld: it has no ends, so every diffraction point lies on
    /// it. False is the segment between them, whose end (corner) diffraction is omitted.
    bool IsUnbounded = false;
};
/// The stigmatic connection whose UTD diffraction by an edge matches, paraxially, the astigmatic leg's
/// (render-graph-authoring.md, "Astigmatic relays"). For a single edge (isSingleEdge) with transverse direction e,
/// normal nu and signed offset c from the axis at depth z, the Fresnel-Kirchhoff integral over the edge's half plane
/// reduces to one dimension across the edge, with the distance parameter nu^T P^-1 nu, P = Bs^-1 + Br^-1 of the
/// source's and receiver's apparent-depth matrices, and a stationary point shifted by -c (e^T P nu) / (e^T P e) along
/// the edge. The returned connection keeps the source at nu^T Bs nu before the edge's foot and sets the receiver
/// distance to give that parameter, both shifted along the edge to put its stationary point there. A distant source
/// keeps its plane wave, and Bs^-1 is zero. For a chain of edges (isSingleEdge false), the source side is fitted
/// from firstEdge alone and the receiver side from lastEdge alone. A stigmatic connection is returned unchanged.
[[nodiscard]] WaveEdgeConnection MakeAstigmaticWaveEdgeConnection(const WaveEdgeConnection& connection,
                                                                  const UtdEdge& firstEdge,
                                                                  const UtdEdge& lastEdge,
                                                                  bool isSingleEdge) noexcept;
/// One edge's diffracted contribution to a source/receiver connection.
struct UtdEdgeField final
{
    /// Diffracted field divided by the unobstructed free-space field at the receiver: the absorbing edge's, which is
    /// the mean of the soft and hard fields of a conducting edge.
    WaveField Field{};
    /// A conducting edge's tapered reflection shadow-boundary terms in the same normalization: its soft (Dirichlet)
    /// field is Field - ReflectionField and its hard (Neumann) field Field + ReflectionField. Zero for an absorbing
    /// edge.
    WaveField ReflectionField{};
    /// Diffraction point on the edge, where incident and diffracted rays make equal angles with the edge.
    math::Vector3d PointWorld{};
    /// The receiver's angle about the edge minus the source's, in radians: the straight connection crosses a half-plane
    /// (one face) exactly when its magnitude exceeds pi. Field's incident terms read the same angle, so a direct term
    /// chosen by it changes on the side of the shadow boundary where Field changes sign.
    float64 AngleDifference = 0;
    /// Kouyoumjian and Pathak's kL: the wavenumber times the distance parameter. The coefficient is asymptotic in it
    /// for a point source and exact at every value for a half-plane in a plane wave.
    float64 DistanceWavenumber = 0;
    /// Length of the diffracted path minus the direct one, in metres.
    float64 PathDifferenceWorld = 0;
    /// The edge diffracts this connection: the point lies inside the segment (anywhere on an unbounded edge), source
    /// and receiver share the exterior, and the edge is a silhouette seen from one of them.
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
/// CPU twin of the shader's TryMakeUtdEdge: the edge from beginWorld to endWorld of a triangle mesh, with one face per
/// triangle that has the edge. Each opposite corner is that triangle's third corner; the face direction is its offset
/// from the edge line, perpendicular to the edge and normalized. faceCount is 1 for a boundary edge (a half-plane) or
/// 2 for an edge two triangles share (a wedge); secondOppositeWorld is ignored for one face. Returns false, with
/// outEdge empty, for another face count, a zero-length edge or a triangle whose third corner lies on the edge line.
[[nodiscard]] bool TryMakeUtdEdge(math::Vector3d beginWorld,
                                  math::Vector3d endWorld,
                                  math::Vector3d firstOppositeWorld,
                                  math::Vector3d secondOppositeWorld,
                                  uint32 faceCount,
                                  UtdEdge& outEdge) noexcept;
/// CPU twin of the shader's WaveConnectionField: one light-to-receiver connection's coherent field at a single
/// wavelength, relative to the unobstructed free-space field of its source at the receiver (the normalization of
/// UtdEdgeField::Field). The geometric-optics term is one when the straight connection is visible and zero when it is
/// blocked; each diffracting edge adds its UtdEdgeField::Field. The power is |Field|^2: the factor that multiplies the
/// connection's unobstructed (unshadowed) contribution.
struct WaveConnectionField final
{
    /// Sum of the direct and diffracted fields, relative to the unobstructed field at ReceiverWorld.
    WaveField Field{};
    /// Point source, unused for a plane wave.
    math::Vector3d SourceWorld{};
    /// Unit propagation direction of a plane wave (a distant source), from the source towards the receiver.
    math::Vector3d PropagationWorld{};
    math::Vector3d ReceiverWorld{};
    float64 WavelengthWorld = 0;
    bool IsPlaneWave = false;
    /// Edges whose fields were added because they diffract this connection.
    uint32 DiffractingEdgeCount = 0;
};
/// A point source's connection, holding only its geometric-optics field: one when isVisible, otherwise zero.
[[nodiscard]] WaveConnectionField BeginWaveConnectionField(math::Vector3d sourceWorld,
                                                           math::Vector3d receiverWorld,
                                                           float64 wavelengthWorld,
                                                           bool isVisible) noexcept;
/// A distant source's connection: a unit plane wave along the unit propagationWorld, relative to that plane wave at
/// the receiver.
[[nodiscard]] WaveConnectionField BeginDistantWaveConnectionField(math::Vector3d propagationWorld,
                                                                  math::Vector3d receiverWorld,
                                                                  float64 wavelengthWorld,
                                                                  bool isVisible) noexcept;
/// Add `edge`'s diffracted field to the connection (EvaluateUtdEdgeField or EvaluateUtdPlaneWaveEdgeField). Returns
/// whether the edge diffracts it; a non-diffracting edge leaves the connection unchanged.
bool AddUtdEdgeToWaveConnectionField(WaveConnectionField& inoutConnection, const UtdEdge& edge) noexcept;
/// |Field|^2: the connection's power relative to its unobstructed power.
[[nodiscard]] float64 GetWaveConnectionPower(const WaveConnectionField& connection) noexcept;
/// CPU twin of the shader's EvaluateWaveFreeSpaceField: exp(-i k r) / r for a unit point source at sourceWorld, with r
/// the distance in metres; the reference of every relative field above. Zero for a zero distance or a nonpositive
/// wavelength.
[[nodiscard]] WaveField
EvaluateWaveFreeSpaceField(math::Vector3d sourceWorld, math::Vector3d receiverWorld, float64 wavelengthWorld) noexcept;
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
/// The single-edge UTD terms of the straight connection of EvaluateUtdConnectionToReceiver, for wave-aware light
/// sampling (wave_sampling.h): its ballistic field at the receiver when the connection is clear, and each clear
/// diffracted edge field at its diffraction point, the strongest WAVE_SAMPLING_TERMS of them. Fails as
/// EvaluateUtdConnectionToReceiver does and then preserves outTerms.
[[nodiscard]] rhi::RasterStatus CollectWaveSamplingTerms(const ReferenceSceneData& scene,
                                                         math::Vector3d sourceWorld,
                                                         math::Vector3d receiverWorld,
                                                         math::Vector3d directionWorld,
                                                         float64 distanceWorld,
                                                         float64 wavelengthWorld,
                                                         WaveSamplingTerms& outTerms) noexcept;
/// UTD connection relayed through the chain's interface events: EvaluateWaveEdgeChain with the UTD edge operator.
[[nodiscard]] rhi::RasterStatus EvaluateUtdChainConnection(const ReferenceSceneData& scene,
                                                           const WaveConnectionChain& chain,
                                                           float64 wavelengthWorld,
                                                           WaveField& outField) noexcept;

/// Most edges that diffract in a row along one leg of a multiple-edge UTD connection.
inline constexpr usize UTD_MAX_CHAIN_EDGES = LUDUS_WAVE_UTD_MAX_CHAIN_EDGES;
/// Most candidate edges that one leg of a multiple-edge UTD connection holds.
inline constexpr usize UTD_CHAIN_CANDIDATES = LUDUS_WAVE_UTD_CHAIN_CANDIDATES;
/// Edges that diffract in a row, ordered from the source towards the receiver.
struct UtdEdgeSequence final
{
    StaticArray<UtdEdge, UTD_MAX_CHAIN_EDGES> Edges{};
    /// Edges in use: from 1 to UTD_MAX_CHAIN_EDGES.
    uint32 Count = 0;
};
/// The field that a sequence of edges diffracts in a row.
struct UtdEdgeChainField final
{
    /// Diffracted field divided by the unobstructed free-space field at the receiver; with conducting edges, the
    /// isotropic part of the chain's Jones matrix.
    WaveField Field{};
    /// With conducting edges (UtdEdge::IsConducting), the anisotropic part of the chain's Jones matrix in the frame
    /// (MakeWaveFrameAxis(axis), Cross(axis, MakeWaveFrameAxis(axis))) about the unit axis from the source to the
    /// receiver (a plane wave's propagation). Zero when no edge of the sequence conducts.
    WaveJonesAnisotropy Anisotropy{};
    /// Diffraction points: the stationary point of the path length from the source over every edge to the receiver,
    /// where each edge's incident and diffracted rays make equal angles with it (Keller's law).
    StaticArray<math::Vector3d, UTD_MAX_CHAIN_EDGES> PointsWorld{};
    /// Every point lies inside its segment and every edge diffracts its neighbours as an exterior silhouette.
    bool IsDiffracting = false;
};
/// Field that `sequence` diffracts in a row from a point source to a receiver, relative to the unobstructed field: a
/// cascade of Kouyoumjian and Pathak's incident shadow-boundary terms. Each edge after the first sees the astigmatic
/// wave the previous edge diffracts, with caustics at that edge and at the previous caustic, and takes their general
/// distance parameter. A one-edge sequence is EvaluateUtdEdgeField. Visibility is not tested. Returns IsDiffracting
/// false, with a zero field, when the path has no stationary point inside every edge, an edge does not diffract its
/// neighbours, or the geometry is degenerate.
[[nodiscard]] UtdEdgeChainField EvaluateUtdEdgeChainField(const UtdEdgeSequence& sequence,
                                                          math::Vector3d sourceWorld,
                                                          math::Vector3d receiverWorld,
                                                          float64 wavelengthWorld) noexcept;
/// EvaluateUtdEdgeChainField for the unit plane `wave` of a distant source, relative to that plane wave at the
/// receiver: the first edge sees a plane wave, as in EvaluateUtdPlaneWaveEdgeField.
[[nodiscard]] UtdEdgeChainField EvaluateUtdPlaneWaveEdgeChainField(const UtdEdgeSequence& sequence,
                                                                   UtdPlaneWave wave,
                                                                   math::Vector3d receiverWorld,
                                                                   float64 wavelengthWorld) noexcept;
/// Multiple-edge UTD connection through the current scene: EvaluateUtdConnectionToReceiver plus, coherently, the fields
/// of chains of two to UTD_MAX_CHAIN_EDGES edges that diffract in a row along the connection, each edge in a later
/// interaction region than the one before (EvaluateUtdEdgeChainField). Every diffraction point lies in the envelope
/// cone, and the segments between the source, the points and the receiver are clear. A connection with more than
/// UTD_CHAIN_CANDIDATES candidate edges, or candidates in more than UTD_MAX_CHAIN_EDGES regions, returns
/// CapacityExceeded; otherwise it fails as EvaluateUtdConnectionToReceiver does. Failure preserves outField.
[[nodiscard]] rhi::RasterStatus EvaluateUtdMultipleEdgeConnectionToReceiver(const ReferenceSceneData& scene,
                                                                            math::Vector3d sourceWorld,
                                                                            math::Vector3d receiverWorld,
                                                                            math::Vector3d directionWorld,
                                                                            float64 distanceWorld,
                                                                            float64 wavelengthWorld,
                                                                            WaveField& outField) noexcept;
/// Multiple-edge UTD connection relayed through the chain's interface events: EvaluateWaveEdgeChain with the
/// multiple-edge UTD operator. Edges diffract in a row within one leg; the legs combine by single diffraction.
[[nodiscard]] rhi::RasterStatus EvaluateUtdMultipleEdgeChainConnection(const ReferenceSceneData& scene,
                                                                       const WaveConnectionChain& chain,
                                                                       float64 wavelengthWorld,
                                                                       WaveField& outField) noexcept;

/// A connection's coherent Jones matrix relative to its unobstructed field (WaveJonesAnisotropy): the isotropic Field
/// that the scalar operator returns, and the anisotropy of its conducting edges in the transverse frame (AxisXWorld,
/// Cross(DirectionWorld, AxisXWorld)) of the chain's first leg, whose DirectionWorld runs from the source. Later legs
/// add their anisotropy in their carried frames (WaveConnectionFrames).
struct WavePolarizedField final
{
    WaveField Field{};
    WaveJonesAnisotropy Anisotropy{};
    math::Vector3d AxisXWorld{};
    math::Vector3d DirectionWorld{};
};
/// The UTD connection along `chain` with the conducting edge model: EvaluateUtdChainConnection, or with isMultipleEdge
/// EvaluateUtdMultipleEdgeChainConnection, whose edges diffract each polarization separately where every face is a
/// conductor (IsWaveTriangleConducting). Without such edges the result is the scalar operator's field, bit for bit,
/// with zero anisotropy; a single conducting edge leaves Field unchanged too (its coefficients' mean is the absorbing
/// one), while chains of conducting edges also change the isotropic part. Accepts, rejects and fails as the scalar
/// operator does; failure preserves outField.
[[nodiscard]] rhi::RasterStatus EvaluateUtdConductingChainConnection(const ReferenceSceneData& scene,
                                                                     const WaveConnectionChain& chain,
                                                                     float64 wavelengthWorld,
                                                                     bool isMultipleEdge,
                                                                     WavePolarizedField& outField) noexcept;
/// Power of unpolarized light through the Jones matrix of `field` and `anisotropy`, relative to the unobstructed
/// power: |Field|^2 + |Linear|^2 + |Diagonal|^2 + |Rotation|^2, which is |Field|^2 for an isotropic matrix.
[[nodiscard]] float64 GetWaveJonesPower(WaveField field, const WaveJonesAnisotropy& anisotropy) noexcept;
/// The frame axis that a polarized connection along unit directionWorld uses when no chain supplies one: the first
/// leg's axis of TryMakeWaveConnectionFrames.
[[nodiscard]] math::Vector3d MakeWaveFrameAxis(math::Vector3d directionWorld) noexcept;
} // namespace ludus::graphics::renderer::internal
