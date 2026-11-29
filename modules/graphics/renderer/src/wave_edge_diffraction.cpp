#include "internal/wave_edge_diffraction.h"
#include "../shaders/wave_connection_layout.h"
#include <ludus/foundation/math/enclosure.hpp>

// Thanks to Shlomi Steinberg and Matt Pharr, "Wave Tracing: Generalizing The Path Integral To Wave Optics",
// Computer Graphics Forum 45(2), e70322 (2026), Section 5.2.2 ("UTD-based diffraction"),
// https://doi.org/10.1111/cgf.70322 : a connection's interaction regions supply the edges, and each edge
// joins the regions before and after it through its diffraction point, summed coherently with the free-space
// term. Thanks to Robert G. Kouyoumjian and Prabhakar H. Pathak, "A Uniform Geometrical Theory of
// Diffraction for an Edge in a Perfectly Conducting Surface", Proceedings of the IEEE 62(11), 1448-1461
// (1974), https://doi.org/10.1109/PROC.1974.9651 (NASA CR-139956, https://ntrs.nasa.gov/citations/19750029381),
// for the wedge coefficient (their Eq. 25), its transition function F (Eq. 26), the spherical-wave distance
// parameter L and spreading factor, and the shadow-boundary limit used at grazing alignment. A distant source's
// plane wave takes the same coefficient's plane-wave incidence: L = s sin^2(beta0) and a unit spreading factor, the
// spherical forms' limit as the source recedes (EvaluateUtdPlaneWaveEdgeField).
//
// Departures, each declared in render-graph-authoring.md ("Edge diffraction"): this scalar operator keeps the
// coefficient's incident shadow-boundary terms only. Ludus surfaces scatter through their classical BSDFs, so
// there is no coherent reflected field for the reflection shadow-boundary terms to complete; the remaining
// terms are identical for both polarizations and behave as an absorbing (Kirchhoff) edge, which matches
// Fresnel knife-edge diffraction near the shadow boundary. Connections take one diffraction; corner diffraction
// at edge endpoints and multiple diffraction are omitted. The coefficient is factored so that the incident
// grazing angle and the shadow-boundary singularity cancel analytically, and the path difference is computed
// from the unfolded geometry, so float32 GPU evaluation keeps its phase near the boundaries.
// G is evaluated with its Taylor series for small arguments and Laplace's continued fraction for the
// complementary error function otherwise; this implementation is original.
namespace ludus::graphics::renderer::internal
{
namespace
{
constexpr float64 FRAME_HELPER_COSINE = 0.9;
constexpr float64 MIN_WAVELENGTH_WORLD =
    static_cast<float64>(static_cast<float32>(LUDUS_WAVE_CONNECTION_MIN_WAVELENGTH_WORLD));
constexpr float64 UNIT_DIRECTION_TOLERANCE = 1e-6;
constexpr float64 MAX_WAVELENGTH_TO_DISTANCE = 1.0 / 32;
/// pi / 4, the phase of G(0) and of the coefficient's leading factor.
constexpr float64 EIGHTH_TURN_RADIANS = math::kPi / 4;
/// Sixth: the second Taylor coefficient of sin(x) / x.
constexpr float64 SINC_SECOND_TERM = 1.0 / 6;
constexpr uint32 TRIANGLE_CORNERS = WAVE_TRIANGLE_CORNERS;
/// 0 + 1 + 2: subtracting two corner indices from it gives the third.
constexpr uint32 CORNER_INDEX_SUM = 3;

WaveField AddFields(WaveField first, WaveField second) noexcept
{
    return {first.Real + second.Real, first.Imaginary + second.Imaginary};
}
WaveField MultiplyFields(WaveField first, WaveField second) noexcept
{
    return {first.Real * second.Real - first.Imaginary * second.Imaginary,
            first.Real * second.Imaginary + first.Imaginary * second.Real};
}
WaveField ScaleField(WaveField field, float64 scale) noexcept
{
    return {field.Real * scale, field.Imaginary * scale};
}
WaveField DivideFields(WaveField numerator, WaveField denominator) noexcept
{
    const float64 power = denominator.Real * denominator.Real + denominator.Imaginary * denominator.Imaginary;
    return {(numerator.Real * denominator.Real + numerator.Imaginary * denominator.Imaginary) / power,
            (numerator.Imaginary * denominator.Real - numerator.Real * denominator.Imaginary) / power};
}
WaveField MakePhase(float64 phase) noexcept
{
    return {math::Cos(phase), math::Sin(phase)};
}
float64 EvaluateSinc(float64 value) noexcept
{
    return math::Abs(value) < LUDUS_WAVE_UTD_SINC_LIMIT ? 1 - value * value * SINC_SECOND_TERM
                                                        : math::Sin(value) / value;
}
math::Vector3d WidenPosition(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
/// Angle in [0, 2 pi) that rotates the unit `reference` to the unit `direction` about the unit `axis`; both
/// directions are perpendicular to the axis.
float64 MeasureAngleAbout(math::Vector3d axis, math::Vector3d reference, math::Vector3d direction) noexcept
{
    const float64 angle =
        math::Atan2(math::Dot(math::Cross(reference, direction), axis), math::Dot(reference, direction));
    return angle < 0 ? angle + 2 * math::kPi : angle;
}
/// One incident shadow-boundary term, cot((pi + sign beta) / 2n) F(kL a_sign(beta)), divided by sqrt(kL).
/// epsilon is the term's distance from its shadow boundary; the factor sqrt(2) n sgn(epsilon) cos(epsilon/2n)
/// sinc(epsilon/2) / sinc(epsilon/2n) equals cot(.) sqrt(a), which stays finite where cot diverges.
/// The wedge and distance that every incident term of one edge shares.
struct UtdTermScale final
{
    /// n: the exterior wedge angle divided by pi.
    float64 WedgeIndex = 2;
    /// kL: the wavenumber times Kouyoumjian and Pathak's distance parameter.
    float64 DistanceWavenumber = 0;
};
WaveField EvaluateIncidentTerm(float64 epsilon, const UtdTermScale& scale) noexcept
{
    const float64 wedgeIndex = scale.WedgeIndex;
    const float64 distanceWavenumber = scale.DistanceWavenumber;
    const float64 halfEpsilon = epsilon * 0.5;
    const float64 sign = epsilon < 0 ? -1.0 : 1.0;
    const float64 factor = math::Sqrt(2.0) * wedgeIndex * sign * math::Cos(halfEpsilon / wedgeIndex) *
                           EvaluateSinc(halfEpsilon) / EvaluateSinc(halfEpsilon / wedgeIndex);
    const float64 sine = math::Sin(halfEpsilon);
    return ScaleField(EvaluateUtdTransitionRatio(distanceWavenumber * 2 * sine * sine), factor);
}
/// The UTD field of `edge` for the connection's source: a point source, or a distant source's plane wave.
UtdEdgeField EvaluateConnectionEdgeField(const UtdEdge& edge, const WaveEdgeConnection& connection) noexcept
{
    if (connection.IsDistantSource == true)
    {
        return EvaluateUtdPlaneWaveEdgeField(edge,
                                             { .PropagationWorld = connection.DirectionWorld },
                                             connection.ReceiverWorld,
                                             connection.WavelengthWorld);
    }
    return EvaluateUtdEdgeField(edge, connection.SourceWorld, connection.ReceiverWorld, connection.WavelengthWorld);
}
/// A face of an edge found in a region: the triangle, and its corners at the edge's begin and end.
struct RegionEdgeFace final
{
    uint32 TriangleIndex = 0;
    uint32 BeginCorner = 0;
    uint32 EndCorner = 0;
};
/// Add the diffracted fields of the edges in `region` whose diffraction points lie in its axial slab and
/// inside the connection envelope. Each edge is visited from the lowest region slot among its faces.
rhi::RasterStatus AddRegionEdgeFields(const ReferenceSceneData& scene,
                                      const WaveEdgeConnection& connection,
                                      const WaveInteractionRegion& region,
                                      WaveField& inoutField) noexcept
{
    for (uint32 slot = 0; slot < region.TriangleCount; ++slot)
    {
        const ReferenceTriangle& triangle = scene.Triangles[region.Triangles[slot]];
        for (uint32 corner = 0; corner < TRIANGLE_CORNERS; ++corner)
        {
            const uint32 endCorner = (corner + 1) % TRIANGLE_CORNERS;
            const math::Vector3 begin = triangle.Positions[corner];
            const math::Vector3 end = triangle.Positions[endCorner];
            if (begin.X == end.X && begin.Y == end.Y && begin.Z == end.Z)
            {
                continue;
            }
            StaticArray<RegionEdgeFace, UTD_MAX_EDGE_FACES> faces{};
            faces[0] = { .TriangleIndex = region.Triangles[slot], .BeginCorner = corner, .EndCorner = endCorner };
            uint32 faceCount = 1;
            bool isVisitedElsewhere = false;
            for (uint32 other = 0; other < region.TriangleCount; ++other)
            {
                if (other == slot)
                {
                    continue;
                }
                const ReferenceTriangle& candidate = scene.Triangles[region.Triangles[other]];
                const uint32 candidateBegin = FindWaveTriangleCorner(candidate, begin);
                const uint32 candidateEnd = FindWaveTriangleCorner(candidate, end);
                if (candidateBegin == WAVE_NO_TRIANGLE_CORNER || candidateEnd == WAVE_NO_TRIANGLE_CORNER)
                {
                    continue;
                }
                if (other < slot || faceCount == UTD_MAX_EDGE_FACES)
                {
                    // An earlier face visits this edge; three or more faces make a non-manifold edge, which
                    // has no single exterior and is not diffracted.
                    isVisitedElsewhere = true;
                    break;
                }
                faces[faceCount++] =
                {
                    .TriangleIndex = region.Triangles[other],
                    .BeginCorner = candidateBegin,
                    .EndCorner = candidateEnd,
                };
            }
            if (isVisitedElsewhere == true)
            {
                continue;
            }
            const math::Vector3d beginWorld = WidenPosition(begin);
            const math::Vector3d edgeWorld = WidenPosition(end) - beginWorld;
            const float64 lengthWorld = math::Sqrt(math::Dot(edgeWorld, edgeWorld));
            const math::Vector3d tangent = edgeWorld * (1 / lengthWorld);
            UtdEdge edge;
            edge.BeginWorld = beginWorld;
            edge.EndWorld = WidenPosition(end);
            // Diffraction points depend only on the edge line, so coverage is tested after locating one.
            StaticArray<math::Vector3d, UTD_MAX_EDGE_FACES> directions{};
            bool isDegenerate = false;
            for (uint32 face = 0; face < faceCount; ++face)
            {
                const ReferenceTriangle& owner = scene.Triangles[faces[face].TriangleIndex];
                const uint32 third = CORNER_INDEX_SUM - faces[face].BeginCorner - faces[face].EndCorner;
                const math::Vector3d offsetWorld = WidenPosition(owner.Positions[third]) - beginWorld;
                const math::Vector3d inFaceWorld = offsetWorld - tangent * math::Dot(offsetWorld, tangent);
                const float64 inFaceLength = math::Sqrt(math::Dot(inFaceWorld, inFaceWorld));
                if (inFaceLength <= 0 || math::IsFinite(inFaceLength) == false)
                {
                    isDegenerate = true;
                    break;
                }
                directions[face] = inFaceWorld * (1 / inFaceLength);
            }
            if (isDegenerate == true)
            {
                continue;
            }
            edge.FaceCount = faceCount;
            edge.FaceDirectionsWorld = directions;
            UtdEdgeField diffracted = EvaluateConnectionEdgeField(edge, connection);
            if (diffracted.IsDiffracting == false)
            {
                continue;
            }
            const math::Vector3d pointOffsetWorld = diffracted.PointWorld - connection.SourceWorld;
            const float64 axialWorld = math::Dot(pointOffsetWorld, connection.DirectionWorld);
            const math::Vector3d radialWorld = pointOffsetWorld - connection.DirectionWorld * axialWorld;
            const float64 envelopeRadiusWorld = connection.EnvelopeRadiusWorld + connection.EnvelopeSlope * axialWorld;
            if (axialWorld < region.Frustum.NearWorld || axialWorld > region.Frustum.FarWorld ||
                math::Dot(radialWorld, radialWorld) > envelopeRadiusWorld * envelopeRadiusWorld)
            {
                continue;
            }
            // Faces that are transparent at the diffraction point do not bound the edge there.
            const float64 edgeCoordinate = math::Dot(diffracted.PointWorld - beginWorld, tangent) / lengthWorld;
            UtdEdge covered = edge;
            covered.FaceCount = 0;
            WaveExcludedTriangles excluded;
            for (uint32 face = 0; face < faceCount; ++face)
            {
                excluded.Triangles[excluded.Count++] = faces[face].TriangleIndex;
                StaticArray<float64, TRIANGLE_CORNERS> weights{};
                weights[faces[face].BeginCorner] = 1 - edgeCoordinate;
                weights[faces[face].EndCorner] = edgeCoordinate;
                if (IsWaveTriangleCovered(scene, scene.Triangles[faces[face].TriangleIndex], weights) == true)
                {
                    covered.FaceDirectionsWorld[covered.FaceCount++] = edge.FaceDirectionsWorld[face];
                }
            }
            if (covered.FaceCount == 0)
            {
                continue;
            }
            if (covered.FaceCount != edge.FaceCount)
            {
                diffracted = EvaluateConnectionEdgeField(covered, connection);
                if (diffracted.IsDiffracting == false)
                {
                    continue;
                }
            }
            // Past an interface event the source is virtual: test the incident and diffracted rays within the leg. A
            // distant source's incident ray runs parallel to the axis from its source plane.
            const math::Vector3d incidentOriginWorld = GetWaveIncidentOriginWorld(connection, diffracted.PointWorld);
            const math::Vector3d incidentWorld = diffracted.PointWorld - incidentOriginWorld;
            const math::Vector3d diffractedWorld = connection.ReceiverWorld - diffracted.PointWorld;
            const float64 incidentAxialWorld = math::Dot(incidentWorld, connection.DirectionWorld);
            const float64 diffractedAxialWorld = math::Dot(diffractedWorld, connection.DirectionWorld);
            const float64 beyondLegWorld = connection.DistanceWorld - connection.LegEndWorld;
            if ((connection.LegBeginWorld > 0 && incidentAxialWorld <= 0) ||
                (beyondLegWorld > 0 && diffractedAxialWorld <= 0))
            {
                continue;
            }
            const float64 incidentNearWorld =
                connection.LegBeginWorld > 0
                    ? connection.EndpointEscapeWorld + connection.LegBeginWorld *
                                                           math::Sqrt(math::Dot(incidentWorld, incidentWorld)) /
                                                           incidentAxialWorld
                    : connection.EndpointEscapeWorld;
            const float64 diffractedMarginWorld =
                beyondLegWorld > 0 ? connection.EndpointEscapeWorld +
                                         beyondLegWorld * math::Sqrt(math::Dot(diffractedWorld, diffractedWorld)) /
                                             diffractedAxialWorld
                                   : connection.EndpointEscapeWorld;
            bool isIncidentClear = false;
            rhi::RasterStatus status = IsWaveSegmentClear(scene,
                                                          incidentOriginWorld,
                                                          diffracted.PointWorld,
                                                          incidentNearWorld,
                                                          0,
                                                          excluded,
                                                          isIncidentClear);
            if (status != rhi::RasterStatus::Ready)
            {
                return status;
            }
            if (isIncidentClear == false)
            {
                continue;
            }
            bool isDiffractedClear = false;
            status = IsWaveSegmentClear(scene,
                                        diffracted.PointWorld,
                                        connection.ReceiverWorld,
                                        0,
                                        diffractedMarginWorld,
                                        excluded,
                                        isDiffractedClear);
            if (status != rhi::RasterStatus::Ready)
            {
                return status;
            }
            if (isDiffractedClear == true)
            {
                inoutField = AddFields(inoutField, diffracted.Field);
            }
        }
    }
    return rhi::RasterStatus::Ready;
}
} // namespace

bool IsWaveTriangleCovered(const ReferenceSceneData& scene,
                           const ReferenceTriangle& triangle,
                           const StaticArray<float64, WAVE_TRIANGLE_CORNERS>& weights) noexcept
{
    const float64 u = weights[1];
    const float64 v = weights[2];
    // Geometry-only fixtures omit instances. Retained renderer scenes always supply the material owner.
    if (scene.Instances.IsEmpty() == true)
    {
        return true;
    }
    if (triangle.Instance >= scene.Instances.GetSize())
    {
        return false;
    }
    const float32 narrowU = static_cast<float32>(u);
    const float32 narrowV = static_cast<float32>(v);
    return ReferenceOpacity(scene.Instances[triangle.Instance],
                            InterpolateReferenceUv(triangle, narrowU, narrowV),
                            InterpolateReferenceColor(triangle, narrowU, narrowV).W);
}
uint32 FindWaveTriangleCorner(const ReferenceTriangle& triangle, math::Vector3 position) noexcept
{
    for (uint32 corner = 0; corner < TRIANGLE_CORNERS; ++corner)
    {
        const math::Vector3& candidate = triangle.Positions[corner];
        if (candidate.X == position.X && candidate.Y == position.Y && candidate.Z == position.Z)
        {
            return corner;
        }
    }
    return WAVE_NO_TRIANGLE_CORNER;
}
rhi::RasterStatus IsWaveSegmentClear(const ReferenceSceneData& scene,
                                     math::Vector3d beginWorld,
                                     math::Vector3d endWorld,
                                     float64 nearWorld,
                                     float64 farMarginWorld,
                                     const WaveExcludedTriangles& excluded,
                                     bool& outIsClear) noexcept
{
    const math::Vector3d deltaWorld = endWorld - beginWorld;
    const float64 lengthWorld = math::Sqrt(math::Dot(deltaWorld, deltaWorld));
    if (lengthWorld - farMarginWorld <= nearWorld)
    {
        outIsClear = true;
        return rhi::RasterStatus::Ready;
    }
    math::EllipticalCone ray;
    ray.OriginWorld = beginWorld;
    ray.DirectionWorld = deltaWorld * (1 / lengthWorld);
    const math::Vector3d helperWorld =
        math::Abs(ray.DirectionWorld.Y) < FRAME_HELPER_COSINE ? math::Vector3d{0, 1, 0} : math::Vector3d{1, 0, 0};
    const math::Vector3d crossWorld = math::Cross(helperWorld, ray.DirectionWorld);
    ray.AxisXWorld = crossWorld * (1 / math::Sqrt(math::Dot(crossWorld, crossWorld)));
    ray.NearWorld = nearWorld;
    ray.FarWorld = lengthWorld - farMarginWorld;
    bool isBlocked = false;
    const rhi::RasterStatus status = TraceWaveBallistic(scene, ray, excluded, isBlocked);
    if (status == rhi::RasterStatus::Ready)
    {
        outIsClear = isBlocked == false;
    }
    return status;
}

WaveField EvaluateUtdTransitionRatio(float64 argument) noexcept
{
    const float64 root = math::Sqrt(argument);
    if (argument < LUDUS_WAVE_UTD_SERIES_LIMIT)
    {
        // G = 2i exp(iX) (sqrt(pi)/2 exp(-i pi/4) - sum_m (-i)^m w^(2m+1) / (m! (2m+1))), w = sqrt(X).
        WaveField sum{};
        WaveField rotation{1, 0};
        float64 magnitude = root;
        for (uint32 term = 0; term < LUDUS_WAVE_UTD_SERIES_TERMS; ++term)
        {
            sum = AddFields(sum, ScaleField(rotation, magnitude / static_cast<float64>(2 * term + 1)));
            rotation = {rotation.Imaginary, -rotation.Real};
            magnitude *= argument / static_cast<float64>(term + 1);
        }
        const float64 halfRootPi = math::Sqrt(math::kPi) * 0.5;
        const WaveField tail = {halfRootPi * math::Cos(EIGHTH_TURN_RADIANS) - sum.Real,
                                -halfRootPi * math::Sin(EIGHTH_TURN_RADIANS) - sum.Imaginary};
        const WaveField rotated = MultiplyFields(MakePhase(argument), tail);
        return {-2 * rotated.Imaginary, 2 * rotated.Real};
    }
    // G = exp(i pi/4) / (z + (1/2) / (z + 1 / (z + (3/2) / ...))), z = exp(i pi/4) sqrt(X), evaluated bottom up.
    const WaveField rotation = MakePhase(EIGHTH_TURN_RADIANS);
    const WaveField z = ScaleField(rotation, root);
    WaveField denominator = z;
    for (uint32 level = LUDUS_WAVE_UTD_FRACTION_DEPTH; level > 0; --level)
    {
        denominator = AddFields(z, DivideFields({static_cast<float64>(level) * 0.5, 0}, denominator));
    }
    return DivideFields(rotation, denominator);
}

namespace
{
/// The incidence of one edge's diffraction: where the diffracted ray leaves the edge and the factors that the point
/// source or the plane wave fixes there.
struct UtdIncidence final
{
    /// Coordinate of the diffraction point along the edge from its begin.
    float64 PointAlongWorld = 0;
    /// Unit direction perpendicular to the edge, from it towards the source (against a plane wave's propagation).
    math::Vector3d SourceDirection{};
    /// Unit direction perpendicular to the edge, from it towards the receiver.
    math::Vector3d ReceiverDirection{};
    /// Kouyoumjian and Pathak's distance parameter L.
    float64 DistanceParameterWorld = 0;
    /// Diffracted path length minus the direct one, measured as the field's phase delay.
    float64 PathDifferenceWorld = 0;
    /// Spreading of the diffracted field relative to the direct one: |R - S| / (s + s'), and one for a plane wave.
    float64 Spreading = 1;
};
/// Edge frame shared by both incidences: the unit tangent and the receiver's offsets from the edge line.
struct UtdEdgeFrame final
{
    math::Vector3d Tangent{};
    float64 LengthWorld = 0;
    float64 ReceiverAlongWorld = 0;
    math::Vector3d ReceiverRadialWorld{};
    float64 ReceiverRadiusWorld = 0;
};
bool TryMakeUtdEdgeFrame(const UtdEdge& edge,
                         math::Vector3d receiverWorld,
                         float64 wavelengthWorld,
                         UtdEdgeFrame& outFrame) noexcept
{
    if (edge.FaceCount == 0 || edge.FaceCount > UTD_MAX_EDGE_FACES || wavelengthWorld <= 0)
    {
        return false;
    }
    const math::Vector3d edgeWorld = edge.EndWorld - edge.BeginWorld;
    const float64 lengthWorld = math::Sqrt(math::Dot(edgeWorld, edgeWorld));
    if (lengthWorld <= 0 || math::IsFinite(lengthWorld) == false)
    {
        return false;
    }
    UtdEdgeFrame frame;
    frame.Tangent = edgeWorld * (1 / lengthWorld);
    frame.LengthWorld = lengthWorld;
    const math::Vector3d receiverOffsetWorld = receiverWorld - edge.BeginWorld;
    frame.ReceiverAlongWorld = math::Dot(receiverOffsetWorld, frame.Tangent);
    frame.ReceiverRadialWorld = receiverOffsetWorld - frame.Tangent * frame.ReceiverAlongWorld;
    frame.ReceiverRadiusWorld = math::Sqrt(math::Dot(frame.ReceiverRadialWorld, frame.ReceiverRadialWorld));
    if (frame.ReceiverRadiusWorld <= 0)
    {
        return false;
    }
    outFrame = frame;
    return true;
}
/// The diffracted field of `edge` for an incidence whose point lies inside the edge: Kouyoumjian and Pathak's
/// incident shadow-boundary terms, measured from face 0 across the exterior that holds the source.
UtdEdgeField ComposeUtdEdgeField(const UtdEdge& edge,
                                 const UtdEdgeFrame& frame,
                                 const UtdIncidence& incidence,
                                 float64 wavelengthWorld) noexcept
{
    UtdEdgeField result;
    const math::Vector3d tangent = frame.Tangent;
    const math::Vector3d sourceDirection = incidence.SourceDirection;
    const math::Vector3d receiverDirection = incidence.ReceiverDirection;
    // Measure both angles from face 0 across the exterior, the sector between the faces that holds the source.
    math::Vector3d firstFace = edge.FaceDirectionsWorld[0];
    float64 exteriorAngle = 2 * math::kPi;
    if (edge.FaceCount == UTD_MAX_EDGE_FACES)
    {
        const float64 between = MeasureAngleAbout(tangent, edge.FaceDirectionsWorld[0], edge.FaceDirectionsWorld[1]);
        const float64 sourceFromFirst = MeasureAngleAbout(tangent, edge.FaceDirectionsWorld[0], sourceDirection);
        if (sourceFromFirst < between)
        {
            exteriorAngle = between;
        }
        else
        {
            firstFace = edge.FaceDirectionsWorld[1];
            exteriorAngle = 2 * math::kPi - between;
        }
    }
    const float64 sourceAngle = MeasureAngleAbout(tangent, firstFace, sourceDirection);
    const float64 receiverAngle = MeasureAngleAbout(tangent, firstFace, receiverDirection);
    if (sourceAngle <= 0 || sourceAngle >= exteriorAngle || receiverAngle <= 0 || receiverAngle >= exteriorAngle)
    {
        return result;
    }
    const float64 wedgeIndex = exteriorAngle / math::kPi;
    // Only silhouette edges, where exactly one face is front-facing, cast an incident shadow boundary. A point
    // sees face 0 below pi and face n above (n - 1) pi; testing both ends keeps the operator reciprocal.
    const bool isSourceSilhouette = (sourceAngle < math::kPi) != (sourceAngle > (wedgeIndex - 1) * math::kPi);
    const bool isReceiverSilhouette = (receiverAngle < math::kPi) != (receiverAngle > (wedgeIndex - 1) * math::kPi);
    if (isSourceSilhouette == false && isReceiverSilhouette == false)
    {
        return result;
    }
    const float64 wavenumber = 2 * math::kPi / wavelengthWorld;
    const float64 distanceWavenumber = wavenumber * incidence.DistanceParameterWorld;
    const float64 angleDifference = receiverAngle - sourceAngle;
    const float64 period = 2 * math::kPi * wedgeIndex;
    const float64 plusIndex = math::Floor((angleDifference + math::kPi) / period + 0.5);
    const float64 minusIndex = math::Floor((angleDifference - math::kPi) / period + 0.5);
    const UtdTermScale termScale{ .WedgeIndex = wedgeIndex, .DistanceWavenumber = distanceWavenumber };
    const WaveField terms =
        AddFields(EvaluateIncidentTerm(math::kPi + angleDifference - period * plusIndex, termScale),
                  EvaluateIncidentTerm(math::kPi - angleDifference + period * minusIndex, termScale));
    const float64 cycles = incidence.PathDifferenceWorld / wavelengthWorld;
    const WaveField delay = MakePhase(-2 * math::kPi * (cycles - math::Floor(cycles)));
    // -exp(-i pi/4) |R - S| / (s + s') (terms) / (2 n sqrt(2 pi)) exp(-ik(s + s' - |R - S|)).
    const float64 scale = -incidence.Spreading / (2 * wedgeIndex * math::Sqrt(2 * math::kPi));
    const WaveField leading = ScaleField(MakePhase(-EIGHTH_TURN_RADIANS), scale);
    result.Field = MultiplyFields(MultiplyFields(leading, terms), delay);
    result.PointWorld = edge.BeginWorld + tangent * incidence.PointAlongWorld;
    result.IsDiffracting = math::IsFinite(result.Field.Real) == true && math::IsFinite(result.Field.Imaginary) == true;
    if (result.IsDiffracting == false)
    {
        result.Field = {};
    }
    return result;
}
} // namespace

UtdEdgeField EvaluateUtdEdgeField(const UtdEdge& edge,
                                  math::Vector3d sourceWorld,
                                  math::Vector3d receiverWorld,
                                  float64 wavelengthWorld) noexcept
{
    UtdEdgeFrame frame;
    if (TryMakeUtdEdgeFrame(edge, receiverWorld, wavelengthWorld, frame) == false)
    {
        return {};
    }
    const math::Vector3d tangent = frame.Tangent;
    const math::Vector3d sourceOffsetWorld = sourceWorld - edge.BeginWorld;
    const float64 sourceAlongWorld = math::Dot(sourceOffsetWorld, tangent);
    const float64 receiverAlongWorld = frame.ReceiverAlongWorld;
    const math::Vector3d sourceRadialWorld = sourceOffsetWorld - tangent * sourceAlongWorld;
    const float64 sourceRadiusWorld = math::Sqrt(math::Dot(sourceRadialWorld, sourceRadialWorld));
    const float64 receiverRadiusWorld = frame.ReceiverRadiusWorld;
    if (sourceRadiusWorld <= 0)
    {
        return {};
    }
    // Keller's law: unfold the receiver about the edge; the diffraction point divides the axial offset in the
    // ratio of the two radial distances. Endpoints would be corner diffraction, which is omitted.
    const float64 pointAlongWorld = sourceAlongWorld + (receiverAlongWorld - sourceAlongWorld) * sourceRadiusWorld /
                                                           (sourceRadiusWorld + receiverRadiusWorld);
    if (pointAlongWorld <= 0 || pointAlongWorld >= frame.LengthWorld || math::IsFinite(pointAlongWorld) == false)
    {
        return {};
    }
    UtdIncidence incidence;
    incidence.PointAlongWorld = pointAlongWorld;
    incidence.SourceDirection = sourceRadialWorld * (1 / sourceRadiusWorld);
    incidence.ReceiverDirection = frame.ReceiverRadialWorld * (1 / receiverRadiusWorld);
    const float64 incidentAlongWorld = pointAlongWorld - sourceAlongWorld;
    const float64 diffractedAlongWorld = receiverAlongWorld - pointAlongWorld;
    const float64 incidentWorld =
        math::Sqrt(sourceRadiusWorld * sourceRadiusWorld + incidentAlongWorld * incidentAlongWorld);
    const float64 diffractedWorld =
        math::Sqrt(receiverRadiusWorld * receiverRadiusWorld + diffractedAlongWorld * diffractedAlongWorld);
    const float64 pathWorld = incidentWorld + diffractedWorld;
    const math::Vector3d directWorld = receiverWorld - sourceWorld;
    const float64 directDistanceWorld = math::Sqrt(math::Dot(directWorld, directWorld));
    // L = s s' sin^2(beta0) / (s + s'); sin(beta0) = rho' / s'.
    const float64 sineIncidence = sourceRadiusWorld / incidentWorld;
    incidence.DistanceParameterWorld = diffractedWorld * incidentWorld * sineIncidence * sineIncidence / pathWorld;
    // s + s' - |R - S| = 2 rho rho' (1 + cos(phi - phi')) / (s + s' + |R - S|), with 1 + cos = |u + u'|^2 / 2.
    const math::Vector3d directionSum = incidence.SourceDirection + incidence.ReceiverDirection;
    incidence.PathDifferenceWorld = sourceRadiusWorld * receiverRadiusWorld * math::Dot(directionSum, directionSum) /
                                    (pathWorld + directDistanceWorld);
    incidence.Spreading = directDistanceWorld / pathWorld;
    return ComposeUtdEdgeField(edge, frame, incidence, wavelengthWorld);
}

UtdEdgeField EvaluateUtdPlaneWaveEdgeField(const UtdEdge& edge,
                                           UtdPlaneWave wave,
                                           math::Vector3d receiverWorld,
                                           float64 wavelengthWorld) noexcept
{
    const math::Vector3d propagationWorld = wave.PropagationWorld;
    UtdEdgeFrame frame;
    if (TryMakeUtdEdgeFrame(edge, receiverWorld, wavelengthWorld, frame) == false)
    {
        return {};
    }
    // The plane wave meets the edge at the angle beta0 with cos(beta0) = d . t; Keller's cone sends the diffracted ray
    // to the receiver at the same angle, so the point lies rho cot(beta0) before the receiver along the edge.
    const float64 propagationAlong = math::Dot(propagationWorld, frame.Tangent);
    const math::Vector3d propagationRadial = propagationWorld - frame.Tangent * propagationAlong;
    const float64 sineIncidence = math::Sqrt(math::Dot(propagationRadial, propagationRadial));
    if (sineIncidence <= 0 || math::IsFinite(sineIncidence) == false)
    {
        return {};
    }
    const float64 receiverRadiusWorld = frame.ReceiverRadiusWorld;
    const float64 pointAlongWorld = frame.ReceiverAlongWorld - receiverRadiusWorld * propagationAlong / sineIncidence;
    if (pointAlongWorld <= 0 || pointAlongWorld >= frame.LengthWorld || math::IsFinite(pointAlongWorld) == false)
    {
        return {};
    }
    UtdIncidence incidence;
    incidence.PointAlongWorld = pointAlongWorld;
    incidence.SourceDirection = propagationRadial * (-1 / sineIncidence);
    incidence.ReceiverDirection = frame.ReceiverRadialWorld * (1 / receiverRadiusWorld);
    // The point-source factors as s' grows without bound: L = s sin^2(beta0) = rho sin(beta0), the path difference
    // s - d . (R - Q) = L |u + u'|^2 / 2, and the spreading |R - S| / (s + s') tends to one.
    incidence.DistanceParameterWorld = receiverRadiusWorld * sineIncidence;
    const math::Vector3d directionSum = incidence.SourceDirection + incidence.ReceiverDirection;
    incidence.PathDifferenceWorld = incidence.DistanceParameterWorld * math::Dot(directionSum, directionSum) * 0.5;
    incidence.Spreading = 1;
    return ComposeUtdEdgeField(edge, frame, incidence, wavelengthWorld);
}

rhi::RasterStatus EvaluateWaveEdgeChain(const ReferenceSceneData& scene,
                                        const WaveConnectionChain& chain,
                                        float64 wavelengthWorld,
                                        AddWaveEdgeRegionFields addRegionFields,
                                        WaveField& outField) noexcept
{
    if (chain.LegCount == 0 || chain.LegCount > WAVE_MAX_CONNECTION_LEGS || math::IsFinite(wavelengthWorld) == false ||
        wavelengthWorld < MIN_WAVELENGTH_WORLD || addRegionFields == nullptr)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    float64 distanceWorld = 0;
    float64 geometricLengthWorld = 0;
    float64 coordinateMagnitudeWorld = 0;
    for (uint32 index = 0; index < chain.LegCount; ++index)
    {
        const WaveConnectionLeg& leg = chain.Legs[index];
        if (math::IsFinite(leg.BeginWorld) == false || math::IsFinite(leg.EndWorld) == false ||
            math::IsFinite(leg.DirectionWorld) == false || math::IsFinite(leg.LengthWorld) == false ||
            leg.LengthWorld <= 0 || math::IsFinite(leg.RefractiveIndex) == false || leg.RefractiveIndex <= 0 ||
            math::Abs(math::Dot(leg.DirectionWorld, leg.DirectionWorld) - 1) > UNIT_DIRECTION_TOLERANCE)
        {
            return rhi::RasterStatus::InvalidDescription;
        }
        distanceWorld += leg.LengthWorld / leg.RefractiveIndex;
        geometricLengthWorld += leg.LengthWorld;
        coordinateMagnitudeWorld =
            math::Max(coordinateMagnitudeWorld,
                      math::Max(math::Max(math::Abs(leg.BeginWorld.X),
                                          math::Max(math::Abs(leg.BeginWorld.Y), math::Abs(leg.BeginWorld.Z))),
                                math::Max(math::Abs(leg.EndWorld.X),
                                          math::Max(math::Abs(leg.EndWorld.Y), math::Abs(leg.EndWorld.Z)))));
    }
    if (math::IsFinite(distanceWorld) == false || wavelengthWorld / distanceWorld > MAX_WAVELENGTH_TO_DISTANCE)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    WaveConnectionFrames frames;
    if (TryMakeWaveConnectionFrames(chain, frames) == false)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    const float64 wavenumber = 2 * math::kPi / wavelengthWorld;
    const float64 sigmaWorldSquared = distanceWorld / wavenumber;
    const WaveMode mode
    {
        .SigmaWorldSquared = sigmaWorldSquared,
        .DistanceWorld = distanceWorld,
        .IsDistantSource = chain.IsDistantSource,
    };
    // The same envelope cone as the angular-spectrum operator bounds which edges this connection sees.
    const WaveEnvelope envelope = MakeWaveEnvelope(mode);
    const float64 coordinateScaleWorld = math::Max(geometricLengthWorld, coordinateMagnitudeWorld);
    const float64 endpointEscapeWorld = math::Max(LUDUS_WAVE_CONNECTION_BALLISTIC_WAVELENGTHS * wavelengthWorld,
                                                  LUDUS_WAVE_CONNECTION_ENDPOINT_ROUNDOFF_SCALE * coordinateScaleWorld);
    if (2 * endpointEscapeWorld >= distanceWorld)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    // Single diffraction along the chain: the ballistic field of every leg, plus one leg's diffracted field with the
    // other legs ballistic. Products of the legs' ballistic terms accumulate as the legs are visited.
    float64 ballisticProduct = 1;
    WaveField diffracted{};
    float64 legStartReducedWorld = 0;
    uint32 interaction = 0;
    for (uint32 index = 0; index < chain.LegCount; ++index)
    {
        const WaveConnectionLeg& leg = chain.Legs[index];
        const float64 refractiveIndex = leg.RefractiveIndex;
        const float64 legStartWorld = legStartReducedWorld;
        legStartReducedWorld += leg.LengthWorld / refractiveIndex;
        if (2 * endpointEscapeWorld >= leg.LengthWorld)
        {
            // Inside both endpoint escapes: the caller's own path traced this leg clear, and nothing diffracts.
            continue;
        }
        math::EllipticalCone cone = MakeWaveLegEnvelopeCone(envelope, leg, frames.AxisXWorld[index], legStartWorld);
        cone.NearWorld = endpointEscapeWorld;
        cone.FarWorld = leg.LengthWorld - endpointEscapeWorld;
        // Ballistic term: the straight leg between its offset endpoints.
        bool isBlocked = false;
        rhi::RasterStatus status = TraceWaveBallistic(scene, cone, {}, isBlocked);
        if (status != rhi::RasterStatus::Ready)
        {
            return status;
        }
        const float64 legBallistic = isBlocked == true ? 0.0 : 1.0;
        // A one-leg connection adds its edge fields to its ballistic field directly, as it always has.
        WaveField legField{chain.LegCount == 1 ? legBallistic : 0.0, 0};
        // Paraxially, a leg in a medium of index n sees the chain's source and receiver at n times their reduced
        // distances (apparent depth), with wavenumber n k: a virtual straight connection with the same Gaussian
        // kernel as the reduced chain. Edge operators evaluate that connection over this leg's span alone.
        const float64 legOffsetWorld = refractiveIndex * legStartWorld;
        const float64 remainingWorld = refractiveIndex * math::Max(0.0, distanceWorld - legStartReducedWorld);
        const math::Vector3d sourceWorld = leg.BeginWorld - leg.DirectionWorld * legOffsetWorld;
        const WaveEdgeConnection connection
        {
            .SourceWorld = sourceWorld,
            .ReceiverWorld = leg.EndWorld + leg.DirectionWorld * remainingWorld,
            .DirectionWorld = leg.DirectionWorld,
            .AxisXWorld = frames.AxisXWorld[index],
            .DistanceWorld = refractiveIndex * distanceWorld,
            .WavelengthWorld = wavelengthWorld / refractiveIndex,
            .SigmaWorldSquared = sigmaWorldSquared,
            .EnvelopeRadiusWorld = envelope.SourceRadiusWorld,
            // Virtual depth is the index times reduced depth, so the cone grows by Slope / n per virtual metre.
            .EnvelopeSlope = envelope.Slope / refractiveIndex,
            .EndpointEscapeWorld = endpointEscapeWorld,
            .RoundoffWorld = LUDUS_WAVE_CONNECTION_ENDPOINT_ROUNDOFF_SCALE * coordinateScaleWorld,
            .IsBallisticBlocked = isBlocked,
            .LegBeginWorld = legOffsetWorld,
            .LegEndWorld = legOffsetWorld + leg.LengthWorld,
            // Virtual depths are the index times reduced depths, as for the source and receiver.
            .WaistDepthWorld = refractiveIndex * GetWaveWaistDepth(mode),
            .IsDistantSource = chain.IsDistantSource,
        };
        // Edges at the endpoints' own surfaces lie inside their escapes and are not diffracted.
        WaveOriginEscape escape;
        status = EscapeWaveOrigin(scene, cone, wavelengthWorld, false, escape);
        if (status != rhi::RasterStatus::Ready)
        {
            return status;
        }
        bool hasRegions = escape.IsEntirelyBallistic == false;
        const float64 sourceEscapeWorld = escape.DistanceWorld;
        if (hasRegions == true)
        {
            // The cone narrows towards the source: the receiver's probe uses a cylinder of the leg's far radius.
            math::EllipticalCone reverse = cone;
            reverse.OriginWorld = leg.EndWorld;
            reverse.DirectionWorld = -leg.DirectionWorld;
            reverse.RadiusWorld = cone.RadiusWorld + cone.Slope * leg.LengthWorld;
            reverse.Slope = 0;
            status = EscapeWaveOrigin(scene, reverse, wavelengthWorld, false, escape);
            if (status != rhi::RasterStatus::Ready)
            {
                return status;
            }
            hasRegions = escape.IsEntirelyBallistic == false;
        }
        if (hasRegions == true)
        {
            cone.NearWorld = sourceEscapeWorld;
            cone.FarWorld = math::Max(cone.NearWorld, leg.LengthWorld - escape.DistanceWorld);
            bool isLegComplete = false;
            for (; interaction < LUDUS_WAVE_CONNECTION_REGIONS; ++interaction)
            {
                if (cone.NearWorld >= cone.FarWorld)
                {
                    isLegComplete = true;
                    break;
                }
                WaveInteractionRegion region;
                status = FindWaveInteractionRegion(scene, cone, region);
                if (status != rhi::RasterStatus::Ready)
                {
                    return status;
                }
                if (region.TriangleCount == 0)
                {
                    isLegComplete = true;
                    break;
                }
                // Operators measure depths from the virtual source on the same axis.
                WaveInteractionRegion virtualRegion = region;
                virtualRegion.Frustum.OriginWorld = sourceWorld;
                virtualRegion.Frustum.NearWorld = region.Frustum.NearWorld + legOffsetWorld;
                virtualRegion.Frustum.FarWorld = region.Frustum.FarWorld + legOffsetWorld;
                status = addRegionFields(scene, connection, virtualRegion, legField);
                if (status != rhi::RasterStatus::Ready)
                {
                    return status;
                }
                const float64 nextNearWorld = math::NextFloat64Up(region.Frustum.FarWorld);
                cone.NearWorld = math::Min(cone.FarWorld, nextNearWorld);
                if (cone.FarWorld - cone.NearWorld > LUDUS_WAVE_CONNECTION_BALLISTIC_WAVELENGTHS * wavelengthWorld)
                {
                    // Skip geometry that continues straight past the region, as the angular-spectrum operator does.
                    math::EllipticalCone skip = cone;
                    skip.OriginWorld = leg.BeginWorld + leg.DirectionWorld * cone.NearWorld;
                    skip.RadiusWorld = cone.RadiusWorld + cone.Slope * cone.NearWorld;
                    skip.FarWorld = cone.FarWorld - cone.NearWorld;
                    skip.NearWorld = math::Min(skip.FarWorld, endpointEscapeWorld);
                    status = EscapeWaveOrigin(scene, skip, wavelengthWorld, false, escape);
                    if (status != rhi::RasterStatus::Ready)
                    {
                        return status;
                    }
                    cone.NearWorld = escape.IsEntirelyBallistic == true
                                         ? cone.FarWorld
                                         : math::Min(cone.FarWorld, cone.NearWorld + escape.DistanceWorld);
                }
            }
            if (isLegComplete == false)
            {
                return rhi::RasterStatus::Unsupported;
            }
            ++interaction;
        }
        if (chain.LegCount == 1)
        {
            outField = legField;
            return rhi::RasterStatus::Ready;
        }
        diffracted = {diffracted.Real * legBallistic + legField.Real * ballisticProduct,
                      diffracted.Imaginary * legBallistic + legField.Imaginary * ballisticProduct};
        ballisticProduct *= legBallistic;
    }
    outField = {ballisticProduct + diffracted.Real, diffracted.Imaginary};
    return rhi::RasterStatus::Ready;
}
rhi::RasterStatus EvaluateWaveEdgeConnection(const ReferenceSceneData& scene,
                                             math::Vector3d sourceWorld,
                                             math::Vector3d receiverWorld,
                                             math::Vector3d directionWorld,
                                             float64 distanceWorld,
                                             float64 wavelengthWorld,
                                             AddWaveEdgeRegionFields addRegionFields,
                                             WaveField& outField) noexcept
{
    return EvaluateWaveEdgeChain(
        scene,
        MakeStraightWaveConnectionChain(sourceWorld, receiverWorld, directionWorld, distanceWorld),
        wavelengthWorld,
        addRegionFields,
        outField);
}
rhi::RasterStatus EvaluateUtdChainConnection(const ReferenceSceneData& scene,
                                             const WaveConnectionChain& chain,
                                             float64 wavelengthWorld,
                                             WaveField& outField) noexcept
{
    return EvaluateWaveEdgeChain(scene, chain, wavelengthWorld, AddRegionEdgeFields, outField);
}
rhi::RasterStatus EvaluateUtdConnectionToReceiver(const ReferenceSceneData& scene,
                                                  math::Vector3d sourceWorld,
                                                  math::Vector3d receiverWorld,
                                                  math::Vector3d directionWorld,
                                                  float64 distanceWorld,
                                                  float64 wavelengthWorld,
                                                  WaveField& outField) noexcept
{
    return EvaluateWaveEdgeConnection(scene,
                                      sourceWorld,
                                      receiverWorld,
                                      directionWorld,
                                      distanceWorld,
                                      wavelengthWorld,
                                      AddRegionEdgeFields,
                                      outField);
}
} // namespace ludus::graphics::renderer::internal
