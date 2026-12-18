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
// Fresnel knife-edge diffraction near the shadow boundary. UtdEdgeDiffraction connections take one diffraction;
// UtdMultipleEdgeDiffraction adds chains of edges in successive regions (see "Multiple diffraction" below). Corner
// diffraction at edge endpoints is omitted. The coefficient is factored so that the incident
// grazing angle and the shadow-boundary singularity cancel analytically, and the path difference is computed
// from the unfolded geometry, so float32 GPU evaluation keeps its phase near the boundaries.
// G is evaluated with its Taylor series for small arguments and Laplace's continued fraction for the
// complementary error function otherwise; this implementation is original.
//
// Conducting edges (render-graph-authoring.md, "Conducting edges"): with the conducting edge model, an edge whose
// covered faces are all conductors (IsWaveTriangleConducting) also takes Kouyoumjian and Pathak's reflection
// shadow-boundary terms, the same form in phi + phi', subtracted for the soft (Dirichlet) coefficient, which applies to
// the field component along the edge-fixed unit vector beta0 (parallel to the edge, across the ray), and added for the
// hard (Neumann) coefficient, which applies to the phi component (their Eq. 25 and Section IV). A connection carries
// no coherent reflected wave, so each reflection term is weighted by 1 - exp(-X /
// LUDUS_WAVE_UTD_REFLECTION_TAPER_ARGUMENT) with X its transition-function argument: it fades to the absorbing edge on
// its own reflection boundary, where the geometrical-optics reflection it would complete is rendered by the faces'
// BSDF, and matches the soft and hard coefficients a few units away. Paraxially, every edge of a connection leg
// resolves its two coefficients along the projection of its tangent on the leg's transverse frame, giving a Jones
// matrix F I - R (cos 2 psi Z + sin 2 psi X) for the absorbing field F, the tapered reflection field R and the
// projection's angle psi; chains multiply these matrices and legs add them in their carried frames
// (EvaluateUtdConductingChainConnection). The taper and the Jones algebra are original.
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
/// Denominators of the Taylor series of h'(epsilon) in EvaluateIncidentTerm.
constexpr float64 SLOPE_LINEAR_INDEX_DIVISOR = 12;
constexpr float64 SLOPE_LINEAR_INVERSE_DIVISOR = 6;
constexpr float64 SLOPE_CUBIC_INDEX_DIVISOR = 480;
constexpr float64 SLOPE_CUBIC_INVERSE_DIVISOR = 72;
constexpr float64 SLOPE_CUBIC_CUBE_DIVISOR = 180;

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
WaveField SubtractFields(WaveField first, WaveField second) noexcept
{
    return {first.Real - second.Real, first.Imaginary - second.Imaginary};
}
/// A Jones matrix a I + l Z + d X + r Y in the Pauli-like basis Z = diag(1, -1), X = [[0, 1], [1, 0]] and
/// Y = [[0, 1], [-1, 0]]: [[a + l, d + r], [d - r, a - l]].
struct WaveJones final
{
    WaveField Isotropic{};
    WaveField Linear{};
    WaveField Diagonal{};
    WaveField Rotation{};
};
/// first * second, from Z^2 = X^2 = I, Y^2 = -I, ZX = Y, XY = -Z and YZ = -X.
WaveJones MultiplyJones(const WaveJones& first, const WaveJones& second) noexcept
{
    const auto product = [](WaveField left, WaveField right) noexcept { return MultiplyFields(left, right); };
    return
    {
        .Isotropic = SubtractFields(
            AddFields(AddFields(product(first.Isotropic, second.Isotropic), product(first.Linear, second.Linear)),
                      product(first.Diagonal, second.Diagonal)),
            product(first.Rotation, second.Rotation)),
        .Linear = AddFields(
            SubtractFields(AddFields(product(first.Isotropic, second.Linear), product(first.Linear, second.Isotropic)),
                           product(first.Diagonal, second.Rotation)),
            product(first.Rotation, second.Diagonal)),
        .Diagonal = SubtractFields(
            AddFields(AddFields(product(first.Isotropic, second.Diagonal), product(first.Diagonal, second.Isotropic)),
                      product(first.Linear, second.Rotation)),
            product(first.Rotation, second.Linear)),
        .Rotation = SubtractFields(
            AddFields(AddFields(product(first.Isotropic, second.Rotation), product(first.Rotation, second.Isotropic)),
                      product(first.Linear, second.Diagonal)),
            product(first.Diagonal, second.Linear)),
    };
}
WaveJones AddJones(const WaveJones& first, const WaveJones& second) noexcept
{
    return
    {
        .Isotropic = AddFields(first.Isotropic, second.Isotropic),
        .Linear = AddFields(first.Linear, second.Linear),
        .Diagonal = AddFields(first.Diagonal, second.Diagonal),
        .Rotation = AddFields(first.Rotation, second.Rotation),
    };
}
WaveJones MultiplyJonesByField(const WaveJones& matrix, WaveField field) noexcept
{
    return
    {
        .Isotropic = MultiplyFields(matrix.Isotropic, field),
        .Linear = MultiplyFields(matrix.Linear, field),
        .Diagonal = MultiplyFields(matrix.Diagonal, field),
        .Rotation = MultiplyFields(matrix.Rotation, field),
    };
}
bool IsWaveFieldFinite(WaveField field) noexcept
{
    return math::IsFinite(field.Real) == true && math::IsFinite(field.Imaginary) == true;
}
bool IsWaveJonesAnisotropyFinite(const WaveJonesAnisotropy& anisotropy) noexcept
{
    return IsWaveFieldFinite(anisotropy.Linear) == true && IsWaveFieldFinite(anisotropy.Diagonal) == true &&
           IsWaveFieldFinite(anisotropy.Rotation) == true;
}
/// A transverse polarization frame: unit propagation, first axis and second axis.
struct WaveTransverseAxes final
{
    math::Vector3d DirectionWorld{};
    math::Vector3d AxisXWorld{};
    math::Vector3d AxisYWorld{};
};
/// cos 2 psi and sin 2 psi of the angle psi from the frame's first axis to the transverse projection of the unit
/// `tangent`: the soft (Dirichlet) axis of a paraxial edge. An edge along the propagation has no transverse direction
/// and returns zeros (it does not diffract the connection anyway).
struct WaveEdgeOrientation final
{
    float64 DoubleCosine = 0;
    float64 DoubleSine = 0;
};
WaveEdgeOrientation MeasureWaveEdgeOrientation(const WaveTransverseAxes& axes, math::Vector3d tangent) noexcept
{
    const float64 x = math::Dot(tangent, axes.AxisXWorld);
    const float64 y = math::Dot(tangent, axes.AxisYWorld);
    const float64 lengthSquared = x * x + y * y;
    if (lengthSquared <= 0 || math::IsFinite(lengthSquared) == false)
    {
        return {};
    }
    return { .DoubleCosine = (x * x - y * y) / lengthSquared, .DoubleSine = 2 * x * y / lengthSquared };
}
/// The polarizing part -R (cos 2 psi Z + sin 2 psi X) of a conducting edge's Jones matrix F I - R (.): soft F - R along
/// the edge's projection, hard F + R across it.
WaveJones MakeWaveEdgeJones(WaveField field, WaveField reflection, WaveEdgeOrientation orientation) noexcept
{
    return
    {
        .Isotropic = field,
        .Linear = ScaleField(reflection, -orientation.DoubleCosine),
        .Diagonal = ScaleField(reflection, -orientation.DoubleSine),
        .Rotation = {},
    };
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
/// The incident term, and with outSlopeOrNull its derivative with respect to epsilon. The factor is
/// sqrt(2) sgn(epsilon) h(epsilon) with h = cot(epsilon / 2n) sin(epsilon / 2), and G'(X) = i (G - 1 / sqrt(X)) with
/// X = 2 kL sin^2(epsilon / 2), so
/// d/d epsilon = sqrt(2) (sgn h' G + i h (sgn G kL sin(epsilon) - sqrt(2 kL) cos(epsilon / 2))), finite at the
/// boundary. h' cancels two terms of order n / epsilon there, so small |epsilon| takes its Taylor series.
WaveField EvaluateIncidentTerm(float64 epsilon, const UtdTermScale& scale, WaveField* outSlopeOrNull) noexcept
{
    const float64 wedgeIndex = scale.WedgeIndex;
    const float64 distanceWavenumber = scale.DistanceWavenumber;
    const float64 halfEpsilon = epsilon * 0.5;
    const float64 sign = epsilon < 0 ? -1.0 : 1.0;
    const float64 factor = math::Sqrt(2.0) * wedgeIndex * sign * math::Cos(halfEpsilon / wedgeIndex) *
                           EvaluateSinc(halfEpsilon) / EvaluateSinc(halfEpsilon / wedgeIndex);
    const float64 sine = math::Sin(halfEpsilon);
    const WaveField ratio = EvaluateUtdTransitionRatio(distanceWavenumber * 2 * sine * sine);
    if (outSlopeOrNull != nullptr)
    {
        const float64 shape = factor * sign / math::Sqrt(2.0);
        float64 shapeSlope = 0;
        if (math::Abs(epsilon) < LUDUS_WAVE_UTD_SLOPE_SERIES_LIMIT)
        {
            // h' = -e (n/12 + 1/(6n)) + e^3 (n/480 + 1/(72n) - 1/(180n^3)).
            const float64 square = epsilon * epsilon;
            shapeSlope =
                epsilon *
                (square * (wedgeIndex / SLOPE_CUBIC_INDEX_DIVISOR + 1 / (SLOPE_CUBIC_INVERSE_DIVISOR * wedgeIndex) -
                           1 / (SLOPE_CUBIC_CUBE_DIVISOR * wedgeIndex * wedgeIndex * wedgeIndex)) -
                 (wedgeIndex / SLOPE_LINEAR_INDEX_DIVISOR + 1 / (SLOPE_LINEAR_INVERSE_DIVISOR * wedgeIndex)));
        }
        else
        {
            const float64 wedgeSine = math::Sin(halfEpsilon / wedgeIndex);
            shapeSlope = -sine / (2 * wedgeIndex * wedgeSine * wedgeSine) +
                         math::Cos(halfEpsilon / wedgeIndex) / wedgeSine * math::Cos(halfEpsilon) * 0.5;
        }
        const WaveField smooth = ScaleField(ratio, sign * distanceWavenumber * math::Sin(epsilon));
        const WaveField bracket{smooth.Real - math::Sqrt(2 * distanceWavenumber) * math::Cos(halfEpsilon),
                                smooth.Imaginary};
        // i h (bracket) + sgn h' G.
        const WaveField rotated{-shape * bracket.Imaginary, shape * bracket.Real};
        *outSlopeOrNull = ScaleField(AddFields(ScaleField(ratio, sign * shapeSlope), rotated), math::Sqrt(2.0));
    }
    return ScaleField(ratio, factor);
}
/// One reflection shadow-boundary term of a conducting edge: the incident form at epsilon, the distance from its
/// reflection boundary, weighted by the taper w = 1 - exp(-X / X0) with X = 2 kL sin^2(epsilon / 2), and with
/// outSlopeOrNull its derivative with respect to epsilon, term' w + term exp(-X / X0) kL sin(epsilon) / X0.
WaveField EvaluateReflectionTerm(float64 epsilon, const UtdTermScale& scale, WaveField* outSlopeOrNull) noexcept
{
    WaveField termSlope{};
    const WaveField term = EvaluateIncidentTerm(epsilon, scale, outSlopeOrNull != nullptr ? &termSlope : nullptr);
    const float64 sine = math::Sin(epsilon * 0.5);
    const float64 fade =
        math::Exp(-scale.DistanceWavenumber * 2 * sine * sine / LUDUS_WAVE_UTD_REFLECTION_TAPER_ARGUMENT);
    const float64 weight = 1 - fade;
    if (outSlopeOrNull != nullptr)
    {
        *outSlopeOrNull = AddFields(ScaleField(termSlope, weight),
                                    ScaleField(term,
                                               fade * scale.DistanceWavenumber * math::Sin(epsilon) /
                                                   LUDUS_WAVE_UTD_REFLECTION_TAPER_ARGUMENT));
    }
    return ScaleField(term, weight);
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
/// radialWorld in the envelope's whitened coordinates, where its cross-section is a circle of its major radius: the
/// vector itself for a circular envelope.
math::Vector3d WhitenEnvelopeRadial(const WaveEdgeConnection& connection, math::Vector3d radialWorld) noexcept
{
    if (connection.EnvelopeMinorToMajor == 1)
    {
        return radialWorld;
    }
    const math::Vector3d minorWorld = math::Cross(connection.DirectionWorld, connection.EnvelopeAxisXWorld);
    return {math::Dot(radialWorld, connection.EnvelopeAxisXWorld),
            math::Dot(radialWorld, minorWorld) / connection.EnvelopeMinorToMajor,
            0};
}
/// An edge's paraxial geometry against a connection's axis, in the frame basis (AxisXWorld, Cross(DirectionWorld,
/// AxisXWorld)): the edge line's transverse direction e, its normal nu = (-e.y, e.x), the signed offset c along nu of
/// its closest approach to the axis in projection, and that point's depth.
struct AstigmaticEdgeFoot final
{
    float64 DepthWorld = 0;
    float64 OffsetWorld = 0;
    float64 TangentX = 0;
    float64 TangentY = 0;
    math::Vector3d TangentWorld{};
};
bool TryMeasureAstigmaticEdgeFoot(const WaveEdgeConnection& connection,
                                  const UtdEdge& edge,
                                  AstigmaticEdgeFoot& outFoot) noexcept
{
    const math::Vector3d axisYWorld = math::Cross(connection.DirectionWorld, connection.AxisXWorld);
    const math::Vector3d edgeWorld = edge.EndWorld - edge.BeginWorld;
    const float64 edgeDepthWorld = math::Dot(edgeWorld, connection.DirectionWorld);
    const math::Vector3d transverseWorld = edgeWorld - connection.DirectionWorld * edgeDepthWorld;
    const float64 transverseLength = math::Sqrt(math::Dot(transverseWorld, transverseWorld));
    if (transverseLength <= 0 || math::IsFinite(transverseLength) == false)
    {
        return false;
    }
    const float64 tangentX = math::Dot(transverseWorld, connection.AxisXWorld) / transverseLength;
    const float64 tangentY = math::Dot(transverseWorld, axisYWorld) / transverseLength;
    const math::Vector3d offsetWorld = edge.BeginWorld - connection.SourceWorld;
    const float64 beginX = math::Dot(offsetWorld, connection.AxisXWorld);
    const float64 beginY = math::Dot(offsetWorld, axisYWorld);
    const float64 alongWorld = -(beginX * tangentX + beginY * tangentY);
    outFoot =
    {
        .DepthWorld =
            math::Dot(offsetWorld, connection.DirectionWorld) + edgeDepthWorld * alongWorld / transverseLength,
        .OffsetWorld = beginY * tangentX - beginX * tangentY,
        .TangentX = tangentX,
        .TangentY = tangentY,
        .TangentWorld = transverseWorld * (1 / transverseLength),
    };
    return true;
}
/// u^T matrix v.
float64 EvaluateBilinear(const WaveTransverseSymmetric& matrix,
                         float64 firstX,
                         float64 firstY,
                         float64 secondX,
                         float64 secondY) noexcept
{
    return firstX * (matrix.XX * secondX + matrix.XY * secondY) + firstY * (matrix.XY * secondX + matrix.YY * secondY);
}
bool IsPositiveDefinite(const WaveTransverseSymmetric& matrix) noexcept
{
    return matrix.XX > 0 && matrix.XX * matrix.YY - matrix.XY * matrix.XY > 0;
}
WaveTransverseSymmetric InvertSymmetric(const WaveTransverseSymmetric& matrix) noexcept
{
    const float64 scale = 1 / (matrix.XX * matrix.YY - matrix.XY * matrix.XY);
    return { .XX = matrix.YY * scale, .XY = -matrix.XY * scale, .YY = matrix.XX * scale };
}
/// A one-sided fit: the apparent distance nu^T B nu across the edge and the shift -c (e^T B^-1 nu) / (e^T B^-1 e) of
/// the stationary point along it, for one end's apparent-depth matrix B alone.
struct AstigmaticSide final
{
    float64 DistanceWorld = 0;
    float64 ShiftWorld = 0;
};
AstigmaticSide FitAstigmaticSide(const WaveTransverseSymmetric& depth, const AstigmaticEdgeFoot& foot) noexcept
{
    const float64 normalX = -foot.TangentY;
    const float64 normalY = foot.TangentX;
    const WaveTransverseSymmetric inverse = InvertSymmetric(depth);
    return
    {
        .DistanceWorld = EvaluateBilinear(depth, normalX, normalY, normalX, normalY),
        .ShiftWorld = -foot.OffsetWorld * EvaluateBilinear(inverse, foot.TangentX, foot.TangentY, normalX, normalY) /
                      EvaluateBilinear(inverse, foot.TangentX, foot.TangentY, foot.TangentX, foot.TangentY),
    };
}
/// A face of an edge found in a region: the triangle, and its corners at the edge's begin and end.
struct RegionEdgeFace final
{
    uint32 TriangleIndex = 0;
    uint32 BeginCorner = 0;
    uint32 EndCorner = 0;
};
/// An edge that may diffract in a chain: its line and faces, and the ordinal of the region within its leg that held it.
struct UtdChainCandidate final
{
    UtdEdge Edge{};
    StaticArray<RegionEdgeFace, UTD_MAX_EDGE_FACES> Faces{};
    uint32 RegionOrdinal = 0;
};
/// The candidate edges that one leg's regions hold, in the order the regions were visited.
struct UtdChainCandidates final
{
    StaticArray<UtdChainCandidate, UTD_CHAIN_CANDIDATES> Entries{};
    uint32 Count = 0;
    /// Ordinal within the leg of the region being visited.
    uint32 CurrentRegion = 0;
    /// Distinct regions among the entries, and the last of them.
    uint32 RegionCount = 0;
    uint32 LastRegion = 0;
};
bool ArePositionsEqual(math::Vector3d first, math::Vector3d second) noexcept
{
    return first.X == second.X && first.Y == second.Y && first.Z == second.Z;
}
/// Whether two edges join the same corners, in either order.
bool AreWaveEdgesEqual(const UtdEdge& first, const UtdEdge& second) noexcept
{
    return (ArePositionsEqual(first.BeginWorld, second.BeginWorld) == true &&
            ArePositionsEqual(first.EndWorld, second.EndWorld) == true) ||
           (ArePositionsEqual(first.BeginWorld, second.EndWorld) == true &&
            ArePositionsEqual(first.EndWorld, second.BeginWorld) == true);
}
/// Record `edge` of `region` as a chain candidate when it is not flat and its segment, clipped to the region's slab,
/// comes within the envelope radius at the slab's deeper clipped end. Too many candidates, or candidates in more than
/// UTD_MAX_CHAIN_EDGES regions, return CapacityExceeded.
rhi::RasterStatus AddChainCandidate(const WaveEdgeConnection& connection,
                                    const WaveInteractionRegion& region,
                                    const UtdEdge& edge,
                                    const StaticArray<RegionEdgeFace, UTD_MAX_EDGE_FACES>& faces,
                                    UtdChainCandidates& inoutCandidates) noexcept
{
    if (edge.FaceCount == UTD_MAX_EDGE_FACES &&
        math::Dot(edge.FaceDirectionsWorld[0], edge.FaceDirectionsWorld[1]) < LUDUS_WAVE_UTD_FLAT_EDGE_COSINE - 1)
    {
        return rhi::RasterStatus::Ready;
    }
    const math::Vector3d beginOffsetWorld = edge.BeginWorld - connection.SourceWorld;
    const math::Vector3d endOffsetWorld = edge.EndWorld - connection.SourceWorld;
    const float64 beginDepthWorld = math::Dot(beginOffsetWorld, connection.DirectionWorld);
    const float64 endDepthWorld = math::Dot(endOffsetWorld, connection.DirectionWorld);
    // Clip the edge's parameter to the slab's depths.
    float64 lowerParameter = 0;
    float64 upperParameter = 1;
    const float64 depthChangeWorld = endDepthWorld - beginDepthWorld;
    if (depthChangeWorld == 0)
    {
        if (beginDepthWorld < region.Frustum.NearWorld || beginDepthWorld > region.Frustum.FarWorld)
        {
            return rhi::RasterStatus::Ready;
        }
    }
    else
    {
        const float64 nearParameter = (region.Frustum.NearWorld - beginDepthWorld) / depthChangeWorld;
        const float64 farParameter = (region.Frustum.FarWorld - beginDepthWorld) / depthChangeWorld;
        lowerParameter = math::Max(lowerParameter, math::Min(nearParameter, farParameter));
        upperParameter = math::Min(upperParameter, math::Max(nearParameter, farParameter));
        if (lowerParameter > upperParameter)
        {
            return rhi::RasterStatus::Ready;
        }
    }
    // In the envelope's whitened coordinates its cross-section is a circle; the map is linear along the edge.
    const math::Vector3d beginRadialWorld =
        WhitenEnvelopeRadial(connection, beginOffsetWorld - connection.DirectionWorld * beginDepthWorld);
    const math::Vector3d radialChangeWorld =
        WhitenEnvelopeRadial(connection, endOffsetWorld - connection.DirectionWorld * endDepthWorld) - beginRadialWorld;
    const float64 radialChangeSquared = math::Dot(radialChangeWorld, radialChangeWorld);
    const float64 closestParameter =
        radialChangeSquared > 0
            ? math::Min(
                  upperParameter,
                  math::Max(lowerParameter, -math::Dot(beginRadialWorld, radialChangeWorld) / radialChangeSquared))
            : lowerParameter;
    const math::Vector3d closestRadialWorld = beginRadialWorld + radialChangeWorld * closestParameter;
    const float64 deepestWorld = math::Max(beginDepthWorld + depthChangeWorld * lowerParameter,
                                           beginDepthWorld + depthChangeWorld * upperParameter);
    const float64 envelopeRadiusWorld = connection.EnvelopeRadiusWorld + connection.EnvelopeSlope * deepestWorld;
    if (math::Dot(closestRadialWorld, closestRadialWorld) > envelopeRadiusWorld * envelopeRadiusWorld)
    {
        return rhi::RasterStatus::Ready;
    }
    // An edge that continues through several regions is one candidate, held by the first.
    for (uint32 entry = 0; entry < inoutCandidates.Count; ++entry)
    {
        if (AreWaveEdgesEqual(inoutCandidates.Entries[entry].Edge, edge) == true)
        {
            return rhi::RasterStatus::Ready;
        }
    }
    if (inoutCandidates.Count == 0 || inoutCandidates.LastRegion != inoutCandidates.CurrentRegion)
    {
        ++inoutCandidates.RegionCount;
        inoutCandidates.LastRegion = inoutCandidates.CurrentRegion;
    }
    if (inoutCandidates.Count == UTD_CHAIN_CANDIDATES || inoutCandidates.RegionCount > UTD_MAX_CHAIN_EDGES)
    {
        return rhi::RasterStatus::CapacityExceeded;
    }
    inoutCandidates.Entries[inoutCandidates.Count++] =
    {
        .Edge = edge,
        .Faces = faces,
        .RegionOrdinal = inoutCandidates.CurrentRegion,
    };
    return rhi::RasterStatus::Ready;
}
/// The connection's transverse polarization frame: its axis, AxisXWorld and the carried frame's second axis.
WaveTransverseAxes MakeConnectionAxes(const WaveEdgeConnection& connection) noexcept
{
    return
    {
        .DirectionWorld = connection.DirectionWorld,
        .AxisXWorld = connection.AxisXWorld,
        .AxisYWorld = math::Cross(connection.DirectionWorld, connection.AxisXWorld) * connection.FrameHandedness,
    };
}
/// Add the polarizing part of a conducting edge with unit `tangent` and reflection field `reflection` to the
/// connection's anisotropy (MakeWaveEdgeJones).
void AddWaveEdgeAnisotropy(const WaveEdgeConnection& connection,
                           math::Vector3d tangent,
                           WaveField reflection,
                           WaveJonesAnisotropy& inoutAnisotropy) noexcept
{
    const WaveJones edge =
        MakeWaveEdgeJones({}, reflection, MeasureWaveEdgeOrientation(MakeConnectionAxes(connection), tangent));
    inoutAnisotropy.Linear = AddFields(inoutAnisotropy.Linear, edge.Linear);
    inoutAnisotropy.Diagonal = AddFields(inoutAnisotropy.Diagonal, edge.Diagonal);
}
/// Add the diffracted fields of the edges in `region` whose diffraction points lie in its axial slab and
/// inside the connection envelope, and record its chain candidates when candidatesOrNull is set. Each edge is visited
/// from the lowest region slot among its faces. With anisotropyOrNull, edges whose covered faces all conduct
/// (IsWaveTriangleConducting) add their reflection terms there; inoutField is the same either way.
rhi::RasterStatus AddRegionEdgeFieldsAndCandidates(const ReferenceSceneData& scene,
                                                   const WaveEdgeConnection& connection,
                                                   const WaveInteractionRegion& region,
                                                   UtdChainCandidates* candidatesOrNull,
                                                   WaveSamplingTerms* termsOrNull,
                                                   WaveField& inoutField,
                                                   WaveJonesAnisotropy* anisotropyOrNull = nullptr) noexcept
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
            if (candidatesOrNull != nullptr)
            {
                const rhi::RasterStatus status = AddChainCandidate(connection, region, edge, faces, *candidatesOrNull);
                if (status != rhi::RasterStatus::Ready)
                {
                    return status;
                }
            }
            // An astigmatic leg diffracts as its paraxially equivalent stigmatic connection for this edge; its
            // rays, not the region's frame, decide the field and the clearance of the incident and diffracted rays.
            const WaveEdgeConnection rays = MakeAstigmaticWaveEdgeConnection(connection, edge, edge, true);
            UtdEdgeField diffracted = EvaluateConnectionEdgeField(edge, rays);
            if (diffracted.IsDiffracting == false)
            {
                continue;
            }
            const math::Vector3d pointOffsetWorld = diffracted.PointWorld - connection.SourceWorld;
            const float64 axialWorld = math::Dot(pointOffsetWorld, connection.DirectionWorld);
            const math::Vector3d radialWorld = pointOffsetWorld - connection.DirectionWorld * axialWorld;
            const float64 envelopeRadiusWorld = connection.EnvelopeRadiusWorld + connection.EnvelopeSlope * axialWorld;
            if (axialWorld < region.Frustum.NearWorld || axialWorld > region.Frustum.FarWorld ||
                IsInsideWaveEdgeEnvelope(connection, radialWorld, envelopeRadiusWorld) == false)
            {
                continue;
            }
            // Faces that are transparent at the diffraction point do not bound the edge there.
            const float64 edgeCoordinate = math::Dot(diffracted.PointWorld - beginWorld, tangent) / lengthWorld;
            UtdEdge covered = edge;
            covered.FaceCount = 0;
            // The conducting model diffracts an edge as conducting when every face that bounds it there conducts.
            covered.IsConducting = anisotropyOrNull != nullptr;
            WaveExcludedTriangles excluded;
            for (uint32 face = 0; face < faceCount; ++face)
            {
                excluded.Triangles[excluded.Count++] = faces[face].TriangleIndex;
                StaticArray<float64, TRIANGLE_CORNERS> weights{};
                weights[faces[face].BeginCorner] = 1 - edgeCoordinate;
                weights[faces[face].EndCorner] = edgeCoordinate;
                const ReferenceTriangle& faceTriangle = scene.Triangles[faces[face].TriangleIndex];
                if (IsWaveTriangleCovered(scene, faceTriangle, weights) == true)
                {
                    covered.FaceDirectionsWorld[covered.FaceCount++] = edge.FaceDirectionsWorld[face];
                    covered.IsConducting =
                        covered.IsConducting == true && IsWaveTriangleConducting(scene, faceTriangle) == true;
                }
            }
            if (covered.FaceCount == 0)
            {
                continue;
            }
            if (covered.FaceCount != edge.FaceCount || covered.IsConducting == true)
            {
                diffracted = EvaluateConnectionEdgeField(covered, rays);
                if (diffracted.IsDiffracting == false)
                {
                    continue;
                }
            }
            // Past an interface event the source is virtual: test the incident and diffracted rays within the leg. A
            // distant source's incident ray runs parallel to the axis from its source plane.
            const math::Vector3d incidentOriginWorld = GetWaveIncidentOriginWorld(rays, diffracted.PointWorld);
            const math::Vector3d incidentWorld = diffracted.PointWorld - incidentOriginWorld;
            const math::Vector3d diffractedWorld = rays.ReceiverWorld - diffracted.PointWorld;
            const float64 incidentAxialWorld = math::Dot(incidentWorld, rays.DirectionWorld);
            const float64 diffractedAxialWorld = math::Dot(diffractedWorld, rays.DirectionWorld);
            const float64 beyondLegWorld = rays.DistanceWorld - rays.LegEndWorld;
            if ((rays.LegBeginWorld > 0 && incidentAxialWorld <= 0) ||
                (beyondLegWorld > 0 && diffractedAxialWorld <= 0))
            {
                continue;
            }
            const float64 incidentNearWorld =
                rays.LegBeginWorld > 0
                    ? rays.EndpointEscapeWorld +
                          rays.LegBeginWorld * math::Sqrt(math::Dot(incidentWorld, incidentWorld)) / incidentAxialWorld
                    : rays.EndpointEscapeWorld;
            const float64 diffractedMarginWorld =
                beyondLegWorld > 0 ? rays.EndpointEscapeWorld +
                                         beyondLegWorld * math::Sqrt(math::Dot(diffractedWorld, diffractedWorld)) /
                                             diffractedAxialWorld
                                   : rays.EndpointEscapeWorld;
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
                                        rays.ReceiverWorld,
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
                if (covered.IsConducting == true && anisotropyOrNull != nullptr)
                {
                    AddWaveEdgeAnisotropy(connection, tangent, diffracted.ReflectionField, *anisotropyOrNull);
                }
                if (termsOrNull != nullptr)
                {
                    AddWaveSamplingTerm(*termsOrNull, diffracted.Field, diffracted.PointWorld);
                }
            }
        }
    }
    return rhi::RasterStatus::Ready;
}
rhi::RasterStatus AddRegionEdgeFields(const ReferenceSceneData& scene,
                                      const WaveEdgeConnection& connection,
                                      const WaveInteractionRegion& region,
                                      WaveField& inoutField) noexcept
{
    return AddRegionEdgeFieldsAndCandidates(scene, connection, region, nullptr, nullptr, inoutField);
}
} // namespace

bool IsInsideWaveEdgeEnvelope(const WaveEdgeConnection& connection,
                              math::Vector3d radialWorld,
                              float64 radiusWorld) noexcept
{
    const math::Vector3d whitenedWorld = WhitenEnvelopeRadial(connection, radialWorld);
    return (math::Dot(whitenedWorld, whitenedWorld) > radiusWorld * radiusWorld) == false;
}
WaveEdgeConnection MakeAstigmaticWaveEdgeConnection(const WaveEdgeConnection& connection,
                                                    const UtdEdge& firstEdge,
                                                    const UtdEdge& lastEdge,
                                                    bool isSingleEdge) noexcept
{
    if (connection.Astigmatism.IsAstigmatic == false)
    {
        return connection;
    }
    AstigmaticEdgeFoot first;
    AstigmaticEdgeFoot last;
    if (TryMeasureAstigmaticEdgeFoot(connection, firstEdge, first) == false ||
        TryMeasureAstigmaticEdgeFoot(connection, lastEdge, last) == false)
    {
        // An edge along the axis has no transverse normal; its distance parameter vanishes with sin(beta0) anyway.
        return connection;
    }
    const WaveTransverseSymmetric& source = connection.Astigmatism.SourceWorld;
    const WaveTransverseSymmetric& receiver = connection.Astigmatism.ReceiverWorld;
    const auto makeSourceDepth = [&](float64 depthWorld) noexcept {
        return WaveTransverseSymmetric
        {
            .XX = source.XX + depthWorld,
            .XY = source.XY,
            .YY = source.YY + depthWorld,
        };
    };
    const auto makeReceiverDepth = [&](float64 depthWorld) noexcept {
        return WaveTransverseSymmetric
        {
            .XX = receiver.XX + connection.DistanceWorld - depthWorld,
            .XY = receiver.XY,
            .YY = receiver.YY + connection.DistanceWorld - depthWorld,
        };
    };
    const WaveTransverseSymmetric firstSource = makeSourceDepth(first.DepthWorld);
    const WaveTransverseSymmetric lastReceiver = makeReceiverDepth(last.DepthWorld);
    if ((connection.IsDistantSource == false && IsPositiveDefinite(firstSource) == false) ||
        IsPositiveDefinite(lastReceiver) == false)
    {
        return connection;
    }
    AstigmaticSide sourceSide = FitAstigmaticSide(firstSource, first);
    AstigmaticSide receiverSide = FitAstigmaticSide(lastReceiver, last);
    if (isSingleEdge == true)
    {
        // The combined form P = Bs^-1 + Br^-1 (Br^-1 alone for a plane wave): its distance parameter across the edge
        // and its stationary point, shared by both ends.
        WaveTransverseSymmetric combined = InvertSymmetric(lastReceiver);
        if (connection.IsDistantSource == false)
        {
            const WaveTransverseSymmetric sourceInverse = InvertSymmetric(firstSource);
            combined =
            {
                .XX = combined.XX + sourceInverse.XX,
                .XY = combined.XY + sourceInverse.XY,
                .YY = combined.YY + sourceInverse.YY,
            };
        }
        const float64 normalX = -first.TangentY;
        const float64 normalY = first.TangentX;
        const float64 parameterWorld = EvaluateBilinear(InvertSymmetric(combined), normalX, normalY, normalX, normalY);
        const float64 shiftWorld =
            -first.OffsetWorld * EvaluateBilinear(combined, first.TangentX, first.TangentY, normalX, normalY) /
            EvaluateBilinear(combined, first.TangentX, first.TangentY, first.TangentX, first.TangentY);
        sourceSide.ShiftWorld = shiftWorld;
        receiverSide.ShiftWorld = shiftWorld;
        if (connection.IsDistantSource == true)
        {
            receiverSide.DistanceWorld = parameterWorld;
        }
        else
        {
            const float64 inverseReceiver = 1 / parameterWorld - 1 / sourceSide.DistanceWorld;
            if (inverseReceiver <= 0 || math::IsFinite(inverseReceiver) == false)
            {
                return connection;
            }
            receiverSide.DistanceWorld = 1 / inverseReceiver;
        }
    }
    if (math::IsFinite(sourceSide.DistanceWorld) == false || math::IsFinite(sourceSide.ShiftWorld) == false ||
        math::IsFinite(receiverSide.DistanceWorld) == false || math::IsFinite(receiverSide.ShiftWorld) == false ||
        receiverSide.DistanceWorld <= 0)
    {
        return connection;
    }
    WaveEdgeConnection result = connection;
    // A distant source keeps its plane wave from the source plane at depth zero.
    const float64 sourceDepthWorld =
        connection.IsDistantSource == true ? 0.0 : first.DepthWorld - sourceSide.DistanceWorld;
    if (connection.IsDistantSource == false)
    {
        result.SourceWorld = connection.SourceWorld + connection.DirectionWorld * sourceDepthWorld +
                             first.TangentWorld * sourceSide.ShiftWorld;
    }
    const float64 receiverDepthWorld = last.DepthWorld + receiverSide.DistanceWorld;
    result.ReceiverWorld = connection.SourceWorld + connection.DirectionWorld * receiverDepthWorld +
                           last.TangentWorld * receiverSide.ShiftWorld;
    result.DistanceWorld = receiverDepthWorld - sourceDepthWorld;
    result.LegBeginWorld = connection.LegBeginWorld - sourceDepthWorld;
    result.LegEndWorld = connection.LegEndWorld - sourceDepthWorld;
    return result;
}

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
bool IsWaveTriangleConducting(const ReferenceSceneData& scene, const ReferenceTriangle& triangle) noexcept
{
    if (triangle.Instance >= scene.Instances.GetSize() || scene.Instances[triangle.Instance].Surface == nullptr)
    {
        return false;
    }
    const content::scene_format::MaterialModel model =
        scene.Instances[triangle.Instance].Surface->Bsdf.Scattering.Model;
    return model == content::scene_format::MaterialModel::Conductor ||
           model == content::scene_format::MaterialModel::AnisotropicMetal;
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
rhi::RasterStatus FindWaveEdgeFacesOutsideRegion(const ReferenceSceneData& scene,
                                                 const WaveInteractionRegion& region,
                                                 math::Vector3 begin,
                                                 math::Vector3 end,
                                                 StaticArray<WaveEdgeFace, WAVE_MAX_EXCLUDED_TRIANGLES>& outFaces,
                                                 uint32& outCount) noexcept
{
    const auto contains = [](const math::Aabb3& bounds, math::Vector3 position) noexcept {
        return position.X >= bounds.Min.X && position.X <= bounds.Max.X && position.Y >= bounds.Min.Y &&
               position.Y <= bounds.Max.Y && position.Z >= bounds.Min.Z && position.Z <= bounds.Max.Z;
    };
    StaticArray<WaveEdgeFace, WAVE_MAX_EXCLUDED_TRIANGLES> faces{};
    uint32 count = 0;
    StaticArray<uint32, LUDUS_REFERENCE_STACK_SIZE> stack;
    usize stackCount = scene.Nodes.IsEmpty() == true ? 0 : 1;
    stack[0] = 0;
    while (stackCount > 0 && count < WAVE_MAX_EXCLUDED_TRIANGLES)
    {
        const uint32 nodeIndex = stack[--stackCount];
        if (nodeIndex >= scene.Nodes.GetSize())
        {
            return rhi::RasterStatus::InvalidDescription;
        }
        const ReferenceBvhNode& node = scene.Nodes[nodeIndex];
        // A face's bounds, and so every node above it, contain both of its corners exactly.
        if (contains(node.Bounds, begin) == false || contains(node.Bounds, end) == false)
        {
            continue;
        }
        if (node.Count == 0)
        {
            if (stackCount > stack.GetSize() - 2)
            {
                return rhi::RasterStatus::InvalidDescription;
            }
            stack[stackCount++] = node.Right;
            stack[stackCount++] = node.Left;
            continue;
        }
        if (node.First > scene.Order.GetSize() || node.Count > scene.Order.GetSize() - node.First)
        {
            return rhi::RasterStatus::InvalidDescription;
        }
        for (uint32 slot = 0; slot < node.Count && count < WAVE_MAX_EXCLUDED_TRIANGLES; ++slot)
        {
            const uint32 triangleIndex = scene.Order[node.First + slot];
            if (triangleIndex >= scene.Triangles.GetSize())
            {
                return rhi::RasterStatus::InvalidDescription;
            }
            bool isInRegion = false;
            for (uint32 member = 0; member < region.TriangleCount; ++member)
            {
                if (region.Triangles[member] == triangleIndex)
                {
                    isInRegion = true;
                    break;
                }
            }
            if (isInRegion == true)
            {
                continue;
            }
            const ReferenceTriangle& candidate = scene.Triangles[triangleIndex];
            const uint32 beginCorner = FindWaveTriangleCorner(candidate, begin);
            const uint32 endCorner = FindWaveTriangleCorner(candidate, end);
            if (beginCorner == WAVE_NO_TRIANGLE_CORNER || endCorner == WAVE_NO_TRIANGLE_CORNER)
            {
                continue;
            }
            faces[count++] = { .TriangleIndex = triangleIndex, .BeginCorner = beginCorner, .EndCorner = endCorner };
        }
    }
    outFaces = faces;
    outCount = count;
    return rhi::RasterStatus::Ready;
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
/// An edge coefficient's derivatives: the incident terms' with respect to the angle difference and a conducting
/// edge's reflection terms' with respect to the angle sum (zero for an absorbing edge).
struct UtdEdgeSlopes
{
    WaveField Angle{};
    WaveField Reflection{};
};
/// The diffracted field of `edge` for an incidence whose point lies inside the edge: Kouyoumjian and Pathak's
/// incident shadow-boundary terms, measured from face 0 across the exterior that holds the source.
UtdEdgeField ComposeUtdEdgeField(const UtdEdge& edge,
                                 const UtdEdgeFrame& frame,
                                 const UtdIncidence& incidence,
                                 float64 wavelengthWorld,
                                 UtdEdgeSlopes* outSlopesOrNull = nullptr) noexcept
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
    WaveField plusSlope{};
    WaveField minusSlope{};
    const bool isSlopeWanted = outSlopesOrNull != nullptr;
    const WaveField terms = AddFields(EvaluateIncidentTerm(math::kPi + angleDifference - period * plusIndex,
                                                           termScale,
                                                           isSlopeWanted == true ? &plusSlope : nullptr),
                                      EvaluateIncidentTerm(math::kPi - angleDifference + period * minusIndex,
                                                           termScale,
                                                           isSlopeWanted == true ? &minusSlope : nullptr));
    const float64 cycles = incidence.PathDifferenceWorld / wavelengthWorld;
    const WaveField delay = MakePhase(-2 * math::kPi * (cycles - math::Floor(cycles)));
    // -exp(-i pi/4) |R - S| / (s + s') (terms) / (2 n sqrt(2 pi)) exp(-ik(s + s' - |R - S|)).
    const float64 scale = -incidence.Spreading / (2 * wedgeIndex * math::Sqrt(2 * math::kPi));
    const WaveField leading = ScaleField(MakePhase(-EIGHTH_TURN_RADIANS), scale);
    result.Field = MultiplyFields(MultiplyFields(leading, terms), delay);
    if (isSlopeWanted == true)
    {
        // The plus term's epsilon grows with the angle difference and the minus term's falls.
        const WaveField termsSlope{plusSlope.Real - minusSlope.Real, plusSlope.Imaginary - minusSlope.Imaginary};
        outSlopesOrNull->Angle = MultiplyFields(MultiplyFields(leading, termsSlope), delay);
    }
    if (edge.IsConducting == true)
    {
        // The reflection terms take the angle sum: N+- most nearly satisfy 2 pi n N+- - (phi + phi') = +-pi. Their
        // slope is with respect to that sum, which both angles raise.
        const float64 angleSum = receiverAngle + sourceAngle;
        const float64 reflectionPlusIndex = math::Floor((angleSum + math::kPi) / period + 0.5);
        const float64 reflectionMinusIndex = math::Floor((angleSum - math::kPi) / period + 0.5);
        WaveField reflectionPlusSlope{};
        WaveField reflectionMinusSlope{};
        const bool isReflectionSlopeWanted = isSlopeWanted;
        const WaveField reflectionTerms =
            AddFields(EvaluateReflectionTerm(math::kPi + angleSum - period * reflectionPlusIndex,
                                             termScale,
                                             isReflectionSlopeWanted == true ? &reflectionPlusSlope : nullptr),
                      EvaluateReflectionTerm(math::kPi - angleSum + period * reflectionMinusIndex,
                                             termScale,
                                             isReflectionSlopeWanted == true ? &reflectionMinusSlope : nullptr));
        result.ReflectionField = MultiplyFields(MultiplyFields(leading, reflectionTerms), delay);
        if (isReflectionSlopeWanted == true)
        {
            outSlopesOrNull->Reflection =
                MultiplyFields(MultiplyFields(leading, SubtractFields(reflectionPlusSlope, reflectionMinusSlope)),
                               delay);
        }
    }
    else if (isSlopeWanted == true)
    {
        outSlopesOrNull->Reflection = {};
    }
    result.PointWorld = edge.BeginWorld + tangent * incidence.PointAlongWorld;
    result.IsDiffracting =
        math::IsFinite(result.Field.Real) == true && math::IsFinite(result.Field.Imaginary) == true &&
        math::IsFinite(result.ReflectionField.Real) == true && math::IsFinite(result.ReflectionField.Imaginary) == true;
    if (result.IsDiffracting == false)
    {
        result.Field = {};
        result.ReflectionField = {};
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

// The edge's endpoints, then each face's opposite corner, mirror the shader's TryMakeUtdEdge and a mesh edge's order.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
bool TryMakeUtdEdge(math::Vector3d beginWorld,
                    math::Vector3d endWorld,
                    math::Vector3d firstOppositeWorld,
                    math::Vector3d secondOppositeWorld,
                    uint32 faceCount,
                    UtdEdge& outEdge) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    outEdge = {};
    if (faceCount == 0 || faceCount > UTD_MAX_EDGE_FACES)
    {
        return false;
    }
    const math::Vector3d edgeWorld = endWorld - beginWorld;
    const float64 lengthWorld = math::Sqrt(math::Dot(edgeWorld, edgeWorld));
    if (lengthWorld <= 0 || math::IsFinite(lengthWorld) == false)
    {
        return false;
    }
    const math::Vector3d tangent = edgeWorld * (1 / lengthWorld);
    UtdEdge edge;
    edge.BeginWorld = beginWorld;
    edge.EndWorld = endWorld;
    edge.FaceCount = faceCount;
    for (uint32 face = 0; face < faceCount; ++face)
    {
        const math::Vector3d offsetWorld = (face == 0 ? firstOppositeWorld : secondOppositeWorld) - beginWorld;
        const math::Vector3d inFaceWorld = offsetWorld - tangent * math::Dot(offsetWorld, tangent);
        const float64 inFaceLength = math::Sqrt(math::Dot(inFaceWorld, inFaceWorld));
        if (inFaceLength <= 0 || math::IsFinite(inFaceLength) == false)
        {
            return false;
        }
        edge.FaceDirectionsWorld[face] = inFaceWorld * (1 / inFaceLength);
    }
    outEdge = edge;
    return true;
}

WaveConnectionField BeginWaveConnectionField(math::Vector3d sourceWorld,
                                             math::Vector3d receiverWorld,
                                             float64 wavelengthWorld,
                                             bool isVisible) noexcept
{
    WaveConnectionField connection;
    connection.Field = {isVisible == true ? 1.0 : 0.0, 0};
    connection.SourceWorld = sourceWorld;
    connection.ReceiverWorld = receiverWorld;
    connection.WavelengthWorld = wavelengthWorld;
    return connection;
}

// Direction, then receiver, as the shader's BeginDistantWaveConnectionField and the plane-wave UTD field take them.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
WaveConnectionField BeginDistantWaveConnectionField(math::Vector3d propagationWorld,
                                                    math::Vector3d receiverWorld,
                                                    float64 wavelengthWorld,
                                                    bool isVisible) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    WaveConnectionField connection = BeginWaveConnectionField({}, receiverWorld, wavelengthWorld, isVisible);
    connection.PropagationWorld = propagationWorld;
    connection.IsPlaneWave = true;
    return connection;
}

bool AddUtdEdgeToWaveConnectionField(WaveConnectionField& inoutConnection, const UtdEdge& edge) noexcept
{
    const UtdEdgeField diffracted =
        inoutConnection.IsPlaneWave == true
            ? EvaluateUtdPlaneWaveEdgeField(edge,
                                            { .PropagationWorld = inoutConnection.PropagationWorld },
                                            inoutConnection.ReceiverWorld,
                                            inoutConnection.WavelengthWorld)
            : EvaluateUtdEdgeField(edge,
                                   inoutConnection.SourceWorld,
                                   inoutConnection.ReceiverWorld,
                                   inoutConnection.WavelengthWorld);
    if (diffracted.IsDiffracting == false)
    {
        return false;
    }
    inoutConnection.Field = AddFields(inoutConnection.Field, diffracted.Field);
    ++inoutConnection.DiffractingEdgeCount;
    return true;
}

float64 GetWaveConnectionPower(const WaveConnectionField& connection) noexcept
{
    return connection.Field.Real * connection.Field.Real + connection.Field.Imaginary * connection.Field.Imaginary;
}

WaveField
EvaluateWaveFreeSpaceField(math::Vector3d sourceWorld, math::Vector3d receiverWorld, float64 wavelengthWorld) noexcept
{
    const math::Vector3d offsetWorld = receiverWorld - sourceWorld;
    const float64 distanceWorld = math::Sqrt(math::Dot(offsetWorld, offsetWorld));
    if (distanceWorld <= 0 || wavelengthWorld <= 0 || math::IsFinite(distanceWorld) == false)
    {
        return {};
    }
    const float64 cycles = distanceWorld / wavelengthWorld;
    return ScaleField(MakePhase(-2 * math::kPi * (cycles - math::Floor(cycles))), 1 / distanceWorld);
}

// Multiple diffraction: chains of edges that diffract in a row. Thanks to Shlomi Steinberg and Matt Pharr, "Wave
// Tracing: Generalizing The Path Integral To Wave Optics", CGF 45(2), e70322 (2026), https://doi.org/10.1111/cgf.70322
// : Section 4.2 (Eq. 9) chains the operators of successive interaction regions, Section 5.2.2 joins the regions before
// and after an edge through it, and Figure 3 shows light diffracted over two successive regions. Here an edge in one
// region joins the source (or the previous edge) to an edge in a later region (or the receiver). Thanks to Robert G.
// Kouyoumjian and Prabhakar H. Pathak (1974, cited above) for the diffracted field of an edge under an arbitrary
// astigmatic incident wave: its caustics at the edge and at the incident wave's caustic in the edge-fixed plane of
// incidence (their Eq. 22 with the straight-edge caustic distance), and the distance parameter L of the incident
// shadow-boundary terms for that wave (their Eq. 29). The cascade's diffraction points are found jointly as the
// stationary point of the convex path length (the generalized Fermat principle of Joseph B. Keller, "Geometrical
// Theory of Diffraction", Journal of the Optical Society of America 52(2), 116-130 (1962),
// https://doi.org/10.1364/JOSA.52.000116 ), by Newton's method. Departures, declared in render-graph-authoring.md
// ("Multiple edge diffraction"): adjacent edges add the first-order slope-diffraction term, but the transition terms
// that make a cascade uniform where one edge lies in the previous edge's transition region (J. B. Andersen, "UTD
// multiple-edge transition zone diffraction", IEEE Transactions on Antennas and Propagation 45(7), 1093-1097 (1997),
// https://doi.org/10.1109/8.596898 ; C. Tzaras and S. R. Saunders, "An improved heuristic UTD solution for
// multiple-edge transition zone diffraction", IEEE TAP 49(12), 1678-1682 (2001), https://doi.org/10.1109/8.982446 )
// are omitted, so the cascade is accurate outside those regions (measured against the double and triple Fresnel
// integrals of the knife-edge fixtures). This implementation is original.
namespace
{
/// A chain's first incident wave: a point source, or a distant source's unit plane wave.
struct UtdChainSource final
{
    math::Vector3d PositionWorld{};
    math::Vector3d PropagationWorld{};
    bool IsPlaneWave = false;
};
/// The Newton system of a chain's path length: its gradient and its symmetric tridiagonal Hessian, whose Off[i]
/// couples coordinates i and i + 1.
struct ChainNewtonSystem final
{
    StaticArray<float64, UTD_MAX_CHAIN_EDGES> Gradient{};
    StaticArray<float64, UTD_MAX_CHAIN_EDGES> Diagonal{};
    StaticArray<float64, UTD_MAX_CHAIN_EDGES> Off{};
};
/// Replace the system's gradient g by the Newton step -H^-1 g, in place. Returns false when a pivot is not positive.
bool SolveChainNewtonStep(uint32 count, ChainNewtonSystem& inoutSystem) noexcept
{
    const StaticArray<float64, UTD_MAX_CHAIN_EDGES>& diagonal = inoutSystem.Diagonal;
    const StaticArray<float64, UTD_MAX_CHAIN_EDGES>& off = inoutSystem.Off;
    StaticArray<float64, UTD_MAX_CHAIN_EDGES>& inoutValues = inoutSystem.Gradient;
    for (uint32 index = 0; index < count; ++index)
    {
        inoutValues[index] = -inoutValues[index];
    }
    StaticArray<float64, UTD_MAX_CHAIN_EDGES> ratio{};
    float64 pivot = diagonal[0];
    if (pivot <= 0 || math::IsFinite(pivot) == false)
    {
        return false;
    }
    ratio[0] = off[0] / pivot;
    inoutValues[0] /= pivot;
    for (uint32 index = 1; index < count; ++index)
    {
        pivot = diagonal[index] - off[index - 1] * ratio[index - 1];
        if (pivot <= 0 || math::IsFinite(pivot) == false)
        {
            return false;
        }
        ratio[index] = off[index] / pivot;
        inoutValues[index] = (inoutValues[index] - off[index - 1] * inoutValues[index - 1]) / pivot;
    }
    for (uint32 index = count - 1; index > 0; --index)
    {
        inoutValues[index - 1] -= ratio[index - 1] * inoutValues[index];
    }
    return true;
}
/// Gradient and Hessian terms of one straight segment's length |end - begin| for the edge coordinates of its ends.
/// beginIndex or endIndex is UTD_MAX_CHAIN_EDGES for a fixed end.
struct ChainSegmentEnds final
{
    uint32 BeginIndex = 0;
    uint32 EndIndex = 0;
};
bool AddChainSegmentTerms(math::Vector3d beginWorld,
                          math::Vector3d endWorld,
                          ChainSegmentEnds ends,
                          const UtdEdgeSequence& sequence,
                          ChainNewtonSystem& inoutSystem) noexcept
{
    StaticArray<float64, UTD_MAX_CHAIN_EDGES>& inoutGradient = inoutSystem.Gradient;
    StaticArray<float64, UTD_MAX_CHAIN_EDGES>& inoutDiagonal = inoutSystem.Diagonal;
    StaticArray<float64, UTD_MAX_CHAIN_EDGES>& inoutOff = inoutSystem.Off;
    const math::Vector3d deltaWorld = endWorld - beginWorld;
    const float64 lengthWorld = math::Sqrt(math::Dot(deltaWorld, deltaWorld));
    if (lengthWorld <= 0 || math::IsFinite(lengthWorld) == false)
    {
        return false;
    }
    const math::Vector3d direction = deltaWorld * (1 / lengthWorld);
    float64 beginCosine = 0;
    float64 endCosine = 0;
    math::Vector3d beginTangent{};
    math::Vector3d endTangent{};
    if (ends.BeginIndex < UTD_MAX_CHAIN_EDGES)
    {
        const UtdEdge& edge = sequence.Edges[ends.BeginIndex];
        const math::Vector3d edgeWorld = edge.EndWorld - edge.BeginWorld;
        beginTangent = edgeWorld * (1 / math::Sqrt(math::Dot(edgeWorld, edgeWorld)));
        beginCosine = math::Dot(direction, beginTangent);
        inoutGradient[ends.BeginIndex] -= beginCosine;
        inoutDiagonal[ends.BeginIndex] += (1 - beginCosine * beginCosine) / lengthWorld;
    }
    if (ends.EndIndex < UTD_MAX_CHAIN_EDGES)
    {
        const UtdEdge& edge = sequence.Edges[ends.EndIndex];
        const math::Vector3d edgeWorld = edge.EndWorld - edge.BeginWorld;
        endTangent = edgeWorld * (1 / math::Sqrt(math::Dot(edgeWorld, edgeWorld)));
        endCosine = math::Dot(direction, endTangent);
        inoutGradient[ends.EndIndex] += endCosine;
        inoutDiagonal[ends.EndIndex] += (1 - endCosine * endCosine) / lengthWorld;
    }
    if (ends.BeginIndex < UTD_MAX_CHAIN_EDGES && ends.EndIndex < UTD_MAX_CHAIN_EDGES)
    {
        inoutOff[ends.BeginIndex] -= (math::Dot(beginTangent, endTangent) - beginCosine * endCosine) / lengthWorld;
    }
    return true;
}
math::Vector3d GetChainEdgePoint(const UtdEdge& edge, float64 alongWorld) noexcept
{
    const math::Vector3d edgeWorld = edge.EndWorld - edge.BeginWorld;
    return edge.BeginWorld + edgeWorld * (alongWorld / math::Sqrt(math::Dot(edgeWorld, edgeWorld)));
}
/// Locate the diffraction points of `sequence` as the stationary point of the path length from the source over every
/// edge line to the receiver, by Newton's method from the points of the edge lines closest to the source-receiver
/// line. outAlongWorld holds each point's distance from its edge's begin. Returns false without convergence within
/// LUDUS_WAVE_UTD_CHAIN_NEWTON_STEPS steps of at most stepToleranceWorld, or for degenerate geometry.
bool SolveUtdChainPoints(const UtdEdgeSequence& sequence,
                         const UtdChainSource& source,
                         math::Vector3d receiverWorld,
                         float64 stepToleranceWorld,
                         StaticArray<float64, UTD_MAX_CHAIN_EDGES>& outAlongWorld) noexcept
{
    const uint32 count = sequence.Count;
    math::Vector3d axisWorld = source.PropagationWorld;
    if (source.IsPlaneWave == false)
    {
        const math::Vector3d directWorld = receiverWorld - source.PositionWorld;
        axisWorld = directWorld * (1 / math::Sqrt(math::Dot(directWorld, directWorld)));
    }
    StaticArray<float64, UTD_MAX_CHAIN_EDGES> along{};
    for (uint32 index = 0; index < count; ++index)
    {
        const UtdEdge& edge = sequence.Edges[index];
        const math::Vector3d edgeWorld = edge.EndWorld - edge.BeginWorld;
        const math::Vector3d tangent = edgeWorld * (1 / math::Sqrt(math::Dot(edgeWorld, edgeWorld)));
        // The point of the edge line closest to the line through the receiver along the axis.
        const math::Vector3d offsetWorld = edge.BeginWorld - receiverWorld;
        const float64 cosine = math::Dot(tangent, axisWorld);
        const float64 tangentOffset = math::Dot(tangent, offsetWorld);
        const float64 axisOffset = math::Dot(axisWorld, offsetWorld);
        const float64 sineSquared = 1 - cosine * cosine;
        along[index] = sineSquared > 0 ? (cosine * axisOffset - tangentOffset) / sineSquared : -tangentOffset;
    }
    for (uint32 step = 0; step < LUDUS_WAVE_UTD_CHAIN_NEWTON_STEPS; ++step)
    {
        ChainNewtonSystem system;
        math::Vector3d previousWorld = GetChainEdgePoint(sequence.Edges[0], along[0]);
        if (source.IsPlaneWave == true)
        {
            // The path from the plane is the projection of the point on the propagation direction.
            const math::Vector3d edgeWorld = sequence.Edges[0].EndWorld - sequence.Edges[0].BeginWorld;
            system.Gradient[0] +=
                math::Dot(source.PropagationWorld, edgeWorld) / math::Sqrt(math::Dot(edgeWorld, edgeWorld));
        }
        else if (AddChainSegmentTerms(source.PositionWorld,
                                      previousWorld,
                                      { .BeginIndex = UTD_MAX_CHAIN_EDGES, .EndIndex = 0 },
                                      sequence,
                                      system) == false)
        {
            return false;
        }
        for (uint32 index = 1; index <= count; ++index)
        {
            const math::Vector3d nextWorld =
                index < count ? GetChainEdgePoint(sequence.Edges[index], along[index]) : receiverWorld;
            const ChainSegmentEnds ends
            {
                .BeginIndex = index - 1,
                .EndIndex = index < count ? index : static_cast<uint32>(UTD_MAX_CHAIN_EDGES),
            };
            if (AddChainSegmentTerms(previousWorld, nextWorld, ends, sequence, system) == false)
            {
                return false;
            }
            previousWorld = nextWorld;
        }
        if (SolveChainNewtonStep(count, system) == false)
        {
            return false;
        }
        float64 largestStepWorld = 0;
        for (uint32 index = 0; index < count; ++index)
        {
            const UtdEdge& edge = sequence.Edges[index];
            const math::Vector3d edgeWorld = edge.EndWorld - edge.BeginWorld;
            const float64 lengthWorld = math::Sqrt(math::Dot(edgeWorld, edgeWorld));
            // Steps longer than the edge cannot end inside it; clamping them keeps far starts finite.
            const float64 stepWorld = math::Max(-lengthWorld, math::Min(lengthWorld, system.Gradient[index]));
            along[index] += stepWorld;
            largestStepWorld = math::Max(largestStepWorld, math::Abs(stepWorld));
        }
        if (largestStepWorld <= stepToleranceWorld)
        {
            outAlongWorld = along;
            return true;
        }
    }
    return false;
}
/// The incident wave at a chain's edge: its principal curvatures and their directions, and the curvature in the plane
/// that holds the incident ray and the edge.
struct ChainIncidentWave final
{
    float64 FirstCurvature = 0;
    float64 SecondCurvature = 0;
    float64 EdgePlaneCurvature = 0;
};
/// The field that `sequence` diffracts at the points outAlongWorld locates, before visibility. Conducting edges make
/// the result a Jones matrix whose anisotropy is in the frame `axes`.
UtdEdgeChainField ComposeUtdChainField(const UtdEdgeSequence& sequence,
                                       const StaticArray<float64, UTD_MAX_CHAIN_EDGES>& alongWorld,
                                       const UtdChainSource& source,
                                       math::Vector3d receiverWorld,
                                       float64 wavelengthWorld,
                                       const WaveTransverseAxes& axes) noexcept
{
    UtdEdgeChainField result;
    const uint32 count = sequence.Count;
    math::Vector3d axisWorld = source.PropagationWorld;
    float64 amplitude = 1;
    if (source.IsPlaneWave == false)
    {
        const math::Vector3d directWorld = receiverWorld - source.PositionWorld;
        const float64 directDistanceWorld = math::Sqrt(math::Dot(directWorld, directWorld));
        axisWorld = directWorld * (1 / directDistanceWorld);
        amplitude = directDistanceWorld;
    }
    for (uint32 index = 0; index < count; ++index)
    {
        const UtdEdge& edge = sequence.Edges[index];
        const math::Vector3d edgeWorld = edge.EndWorld - edge.BeginWorld;
        const float64 lengthWorld = math::Sqrt(math::Dot(edgeWorld, edgeWorld));
        if (alongWorld[index] <= 0 || alongWorld[index] >= lengthWorld || math::IsFinite(alongWorld[index]) == false)
        {
            return {};
        }
        result.PointsWorld[index] = GetChainEdgePoint(edge, alongWorld[index]);
    }
    float64 pathDifferenceWorld = 0;
    // Each edge's coefficient and its derivative with respect to the angle difference, and the geometry of the slope
    // terms that couple each edge to the next.
    StaticArray<WaveField, UTD_MAX_CHAIN_EDGES> coefficients{};
    StaticArray<WaveField, UTD_MAX_CHAIN_EDGES> slopes{};
    // A conducting edge's reflection field and its derivative with respect to the angle sum.
    StaticArray<WaveField, UTD_MAX_CHAIN_EDGES> reflections{};
    StaticArray<WaveField, UTD_MAX_CHAIN_EDGES> reflectionSlopes{};
    bool isConducting = false;
    StaticArray<math::Vector3d, UTD_MAX_CHAIN_EDGES> tangents{};
    StaticArray<math::Vector3d, UTD_MAX_CHAIN_EDGES> sourceDirections{};
    StaticArray<math::Vector3d, UTD_MAX_CHAIN_EDGES> receiverDirections{};
    StaticArray<float64, UTD_MAX_CHAIN_EDGES> sourceRadiiWorld{};
    StaticArray<float64, UTD_MAX_CHAIN_EDGES> receiverRadiiWorld{};
    ChainIncidentWave incident;
    math::Vector3d incidentDirection = source.PropagationWorld;
    math::Vector3d previousTangent{};
    float64 previousDistanceWorld = 0;
    for (uint32 index = 0; index < count; ++index)
    {
        const UtdEdge& edge = sequence.Edges[index];
        const math::Vector3d edgeWorld = edge.EndWorld - edge.BeginWorld;
        const math::Vector3d tangent = edgeWorld * (1 / math::Sqrt(math::Dot(edgeWorld, edgeWorld)));
        const math::Vector3d pointWorld = result.PointsWorld[index];
        if (index == 0 && source.IsPlaneWave == false)
        {
            const math::Vector3d incidentWorld = pointWorld - source.PositionWorld;
            const float64 incidentLengthWorld = math::Sqrt(math::Dot(incidentWorld, incidentWorld));
            incidentDirection = incidentWorld * (1 / incidentLengthWorld);
            amplitude /= incidentLengthWorld;
            const float64 alongAxis = math::Dot(incidentWorld, axisWorld);
            const math::Vector3d acrossWorld = incidentWorld - axisWorld * alongAxis;
            pathDifferenceWorld += math::Dot(acrossWorld, acrossWorld) / (incidentLengthWorld + alongAxis);
            // A spherical wave: equal curvatures in every direction.
            incident.FirstCurvature = 1 / incidentLengthWorld;
            incident.SecondCurvature = incident.FirstCurvature;
            incident.EdgePlaneCurvature = incident.FirstCurvature;
        }
        else if (index > 0)
        {
            // The previous edge's diffracted wave: one caustic on that edge (curvature 1 / s across its Keller cone)
            // and one at its incident caustic in the edge-fixed plane (curvature kappa_e / (1 + kappa_e s)).
            const math::Vector3d acrossCone = math::Cross(previousTangent, incidentDirection);
            const float64 acrossLength = math::Sqrt(math::Dot(acrossCone, acrossCone));
            const math::Vector3d inPlane = tangent - incidentDirection * math::Dot(tangent, incidentDirection);
            const float64 inPlaneLength = math::Sqrt(math::Dot(inPlane, inPlane));
            if (acrossLength <= 0 || inPlaneLength <= 0)
            {
                return {};
            }
            const float64 coneCurvature = 1 / previousDistanceWorld;
            const float64 planeCurvature =
                incident.EdgePlaneCurvature / (1 + incident.EdgePlaneCurvature * previousDistanceWorld);
            const float64 projection = math::Dot(inPlane, acrossCone) / (inPlaneLength * acrossLength);
            incident.FirstCurvature = planeCurvature;
            incident.SecondCurvature = coneCurvature;
            incident.EdgePlaneCurvature = planeCurvature + (coneCurvature - planeCurvature) * projection * projection;
        }
        const math::Vector3d nextWorld = index + 1 < count ? result.PointsWorld[index + 1] : receiverWorld;
        const math::Vector3d diffractedWorld = nextWorld - pointWorld;
        const float64 diffractedLengthWorld = math::Sqrt(math::Dot(diffractedWorld, diffractedWorld));
        if (diffractedLengthWorld <= 0)
        {
            return {};
        }
        const math::Vector3d diffractedDirection = diffractedWorld * (1 / diffractedLengthWorld);
        const math::Vector3d sourceRadial = tangent * math::Dot(incidentDirection, tangent) - incidentDirection;
        const math::Vector3d receiverRadial = diffractedDirection - tangent * math::Dot(diffractedDirection, tangent);
        const float64 sineIncidence = math::Sqrt(math::Dot(sourceRadial, sourceRadial));
        const float64 receiverSine = math::Sqrt(math::Dot(receiverRadial, receiverRadial));
        if (sineIncidence <= 0 || receiverSine <= 0)
        {
            return {};
        }
        const float64 firstSpread = 1 + incident.FirstCurvature * diffractedLengthWorld;
        const float64 secondSpread = 1 + incident.SecondCurvature * diffractedLengthWorld;
        UtdIncidence incidence;
        incidence.PointAlongWorld = alongWorld[index];
        incidence.SourceDirection = sourceRadial * (1 / sineIncidence);
        incidence.ReceiverDirection = receiverRadial * (1 / receiverSine);
        // L = s sin^2(beta0) (1 + kappa_e s) / ((1 + kappa_1 s)(1 + kappa_2 s)), in curvatures so that plane waves
        // (zero curvature) need no limit.
        incidence.DistanceParameterWorld = diffractedLengthWorld * sineIncidence * sineIncidence *
                                           (1 + incident.EdgePlaneCurvature * diffractedLengthWorld) /
                                           (firstSpread * secondSpread);
        incidence.PathDifferenceWorld = 0;
        incidence.Spreading = 1;
        const UtdEdgeFrame frame{ .Tangent = tangent };
        UtdEdgeSlopes edgeSlopes{};
        const UtdEdgeField coefficient = ComposeUtdEdgeField(edge, frame, incidence, wavelengthWorld, &edgeSlopes);
        if (coefficient.IsDiffracting == false)
        {
            return {};
        }
        slopes[index] = edgeSlopes.Angle;
        reflectionSlopes[index] = edgeSlopes.Reflection;
        reflections[index] = coefficient.ReflectionField;
        isConducting = isConducting == true || edge.IsConducting == true;
        // D sqrt(rho / (s (rho + s))) with rho = 1 / kappa_e: the sin(beta0) and sqrt(L) of D cancel with it, leaving
        // the coefficient over the incident wave's spreading.
        coefficients[index] = coefficient.Field;
        tangents[index] = tangent;
        sourceDirections[index] = incidence.SourceDirection;
        receiverDirections[index] = incidence.ReceiverDirection;
        receiverRadiiWorld[index] = diffractedLengthWorld * receiverSine;
        if (index > 0)
        {
            sourceRadiiWorld[index] = previousDistanceWorld * sineIncidence;
        }
        amplitude /= math::Sqrt(firstSpread * secondSpread);
        const float64 alongAxis = math::Dot(diffractedWorld, axisWorld);
        const math::Vector3d acrossWorld = diffractedWorld - axisWorld * alongAxis;
        pathDifferenceWorld += math::Dot(acrossWorld, acrossWorld) / (diffractedLengthWorld + alongAxis);
        incidentDirection = diffractedDirection;
        previousTangent = tangent;
        previousDistanceWorld = diffractedLengthWorld;
    }
    // Slope diffraction: the wave that edge j diffracts varies across edge j + 1, which adds
    // -(s_j / ik) (dD_j / d delta)(dD_{j+1} / d delta) to D_j D_{j+1}, with delta a displacement of point j + 1 across
    // the ray and edge j + 1 and s_j the distance between the points (to first order in the slopes, one adjacent pair
    // at a time). It is the next term of the edge-endpoint asymptotic expansion of the half-line integral at edge j
    // + 1.
    WaveField chainCoefficient{1, 0};
    for (uint32 index = 0; index < count; ++index)
    {
        chainCoefficient = MultiplyFields(chainCoefficient, coefficients[index]);
    }
    // With conducting edges, each edge is the Jones matrix F I - R K with K = cos 2 psi Z + sin 2 psi X, the chain is
    // their product M_m ... M_1 from the source, and a slope pair replaces M_{j+1} M_j by the derivatives of edge
    // j's matrix with respect to its receiver angle (slope I - reflectionSlope K) and of edge j + 1's with respect to
    // its source angle (-(slope I + reflectionSlope K)): the angle difference falls with the source angle, while the
    // angle sum rises with both.
    StaticArray<WaveJones, UTD_MAX_CHAIN_EDGES> matrices{};
    StaticArray<WaveJones, UTD_MAX_CHAIN_EDGES> kernels{};
    WaveJones chainMatrix{ .Isotropic = {1, 0} };
    if (isConducting == true)
    {
        for (uint32 index = 0; index < count; ++index)
        {
            const WaveEdgeOrientation orientation = MeasureWaveEdgeOrientation(axes, tangents[index]);
            matrices[index] = MakeWaveEdgeJones(coefficients[index], reflections[index], orientation);
            kernels[index] = { .Linear = {orientation.DoubleCosine, 0}, .Diagonal = {orientation.DoubleSine, 0} };
            chainMatrix = MultiplyJones(matrices[index], chainMatrix);
        }
    }
    const float64 wavenumber = 2 * math::kPi / wavelengthWorld;
    for (uint32 index = 0; index + 1 < count; ++index)
    {
        const math::Vector3d rayWorld = result.PointsWorld[index + 1] - result.PointsWorld[index];
        const float64 rayLengthWorld = math::Sqrt(math::Dot(rayWorld, rayWorld));
        const math::Vector3d across = math::Cross(rayWorld * (1 / rayLengthWorld), tangents[index + 1]);
        const float64 acrossLength = math::Sqrt(math::Dot(across, across));
        if (acrossLength <= 0)
        {
            return {};
        }
        const math::Vector3d normal = across * (1 / acrossLength);
        // Moving point j + 1 along the normal turns edge j's receiver angle by receiverTurn and edge j + 1's source
        // angle by sourceTurn per metre. The slopes are derivatives with respect to the angle difference, which edge
        // j's receiver angle raises and edge j + 1's source angle lowers.
        const float64 receiverTurn =
            math::Dot(math::Cross(tangents[index], receiverDirections[index]), normal) / receiverRadiiWorld[index];
        const float64 sourceTurn = -math::Dot(math::Cross(tangents[index + 1], sourceDirections[index + 1]), normal) /
                                   sourceRadiiWorld[index + 1];
        if (isConducting == true)
        {
            const WaveJones receiverSlope =
                AddJones({ .Isotropic = slopes[index] },
                         MultiplyJonesByField(kernels[index], ScaleField(reflectionSlopes[index], -1)));
            const WaveJones sourceSlope =
                AddJones({ .Isotropic = slopes[index + 1] },
                         MultiplyJonesByField(kernels[index + 1], reflectionSlopes[index + 1]));
            // M_m ... M_{j+2} P M_{j-1} ... M_1.
            WaveJones sourceSide{ .Isotropic = {1, 0} };
            for (uint32 other = 0; other < index; ++other)
            {
                sourceSide = MultiplyJones(matrices[other], sourceSide);
            }
            WaveJones pairMatrix =
                MultiplyJones(MultiplyJonesByField(MultiplyJones(sourceSlope, receiverSlope),
                                                   {0, -rayLengthWorld * receiverTurn * sourceTurn / wavenumber}),
                              sourceSide);
            for (uint32 other = index + 2; other < count; ++other)
            {
                pairMatrix = MultiplyJones(matrices[other], pairMatrix);
            }
            chainMatrix = AddJones(chainMatrix, pairMatrix);
            continue;
        }
        WaveField pair = MultiplyFields(slopes[index], slopes[index + 1]);
        // -(s / ik) (slope_j receiverTurn) (-slope_{j+1} sourceTurn) = -i s receiverTurn sourceTurn slope_j slope_{j+1}
        // / k.
        pair = ScaleField({pair.Imaginary, -pair.Real}, rayLengthWorld * receiverTurn * sourceTurn / wavenumber);
        for (uint32 other = 0; other < count; ++other)
        {
            if (other != index && other != index + 1)
            {
                pair = MultiplyFields(pair, coefficients[other]);
            }
        }
        chainCoefficient = AddFields(chainCoefficient, pair);
    }
    const float64 cycles = pathDifferenceWorld / wavelengthWorld;
    const WaveField delay = MakePhase(-2 * math::kPi * (cycles - math::Floor(cycles)));
    if (isConducting == true)
    {
        const WaveJones scaled = MultiplyJonesByField(chainMatrix, ScaleField(delay, amplitude));
        result.Field = scaled.Isotropic;
        result.Anisotropy = { .Linear = scaled.Linear, .Diagonal = scaled.Diagonal, .Rotation = scaled.Rotation };
    }
    else
    {
        result.Field = MultiplyFields(ScaleField(chainCoefficient, amplitude), delay);
    }
    result.IsDiffracting = math::IsFinite(result.Field.Real) == true &&
                           math::IsFinite(result.Field.Imaginary) == true &&
                           (isConducting == false || IsWaveJonesAnisotropyFinite(result.Anisotropy) == true);
    if (result.IsDiffracting == false)
    {
        result.Field = {};
        result.Anisotropy = {};
    }
    return result;
}
UtdEdgeChainField EvaluateUtdChainField(const UtdEdgeSequence& sequence,
                                        const UtdChainSource& source,
                                        math::Vector3d receiverWorld,
                                        float64 wavelengthWorld) noexcept
{
    if (sequence.Count == 0 || sequence.Count > UTD_MAX_CHAIN_EDGES || wavelengthWorld <= 0 ||
        math::IsFinite(wavelengthWorld) == false)
    {
        return {};
    }
    for (uint32 index = 0; index < sequence.Count; ++index)
    {
        const UtdEdge& edge = sequence.Edges[index];
        const math::Vector3d edgeWorld = edge.EndWorld - edge.BeginWorld;
        const float64 lengthWorld = math::Sqrt(math::Dot(edgeWorld, edgeWorld));
        if (edge.FaceCount == 0 || edge.FaceCount > UTD_MAX_EDGE_FACES || lengthWorld <= 0 ||
            math::IsFinite(lengthWorld) == false)
        {
            return {};
        }
    }
    StaticArray<float64, UTD_MAX_CHAIN_EDGES> along{};
    if (SolveUtdChainPoints(sequence,
                            source,
                            receiverWorld,
                            LUDUS_WAVE_UTD_CHAIN_STEP_WAVELENGTHS * wavelengthWorld,
                            along) == false)
    {
        return {};
    }
    // Conducting edges report their anisotropy in the default frame about the axis from the source to the receiver.
    math::Vector3d axisWorld = source.PropagationWorld;
    if (source.IsPlaneWave == false)
    {
        axisWorld = receiverWorld - source.PositionWorld;
    }
    axisWorld = axisWorld * (1 / math::Sqrt(math::Dot(axisWorld, axisWorld)));
    const math::Vector3d axisXWorld = MakeWaveFrameAxis(axisWorld);
    const WaveTransverseAxes axes
    {
        .DirectionWorld = axisWorld,
        .AxisXWorld = axisXWorld,
        .AxisYWorld = math::Cross(axisWorld, axisXWorld),
    };
    return ComposeUtdChainField(sequence, along, source, receiverWorld, wavelengthWorld, axes);
}
/// Add the field of the candidates `chosen` (in increasing region order) diffracting in a row along `connection`,
/// when every point lies in the envelope at increasing depth, every face it needs is covered there, and every
/// segment is clear.
rhi::RasterStatus AddUtdChainSequenceField(const ReferenceSceneData& scene,
                                           const WaveEdgeConnection& connection,
                                           const UtdChainCandidates& candidates,
                                           const StaticArray<uint32, UTD_MAX_CHAIN_EDGES>& chosen,
                                           uint32 count,
                                           WaveField& inoutField,
                                           WaveJonesAnisotropy* anisotropyOrNull) noexcept
{
    UtdEdgeSequence sequence;
    sequence.Count = count;
    for (uint32 index = 0; index < count; ++index)
    {
        sequence.Edges[index] = candidates.Entries[chosen[index]].Edge;
    }
    // An astigmatic leg's chain takes its source side from the first edge and its receiver side from the last.
    const WaveEdgeConnection rays =
        MakeAstigmaticWaveEdgeConnection(connection, sequence.Edges[0], sequence.Edges[count - 1], false);
    const UtdChainSource source
    {
        .PositionWorld = rays.SourceWorld,
        .PropagationWorld = rays.DirectionWorld,
        .IsPlaneWave = rays.IsDistantSource,
    };
    StaticArray<float64, UTD_MAX_CHAIN_EDGES> along{};
    if (SolveUtdChainPoints(
            sequence,
            source,
            rays.ReceiverWorld,
            math::Max(LUDUS_WAVE_UTD_CHAIN_STEP_WAVELENGTHS * connection.WavelengthWorld, connection.RoundoffWorld),
            along) == false)
    {
        return rhi::RasterStatus::Ready;
    }
    // Points inside the envelope at increasing depth; faces that are transparent at a point do not bound its edge.
    float64 previousDepthWorld = 0;
    for (uint32 index = 0; index < count; ++index)
    {
        const UtdChainCandidate& candidate = candidates.Entries[chosen[index]];
        const UtdEdge& edge = candidate.Edge;
        const math::Vector3d edgeWorld = edge.EndWorld - edge.BeginWorld;
        const float64 lengthWorld = math::Sqrt(math::Dot(edgeWorld, edgeWorld));
        if (along[index] <= 0 || along[index] >= lengthWorld)
        {
            return rhi::RasterStatus::Ready;
        }
        const math::Vector3d pointOffsetWorld = GetChainEdgePoint(edge, along[index]) - connection.SourceWorld;
        const float64 depthWorld = math::Dot(pointOffsetWorld, connection.DirectionWorld);
        const math::Vector3d radialWorld = pointOffsetWorld - connection.DirectionWorld * depthWorld;
        const float64 envelopeRadiusWorld = connection.EnvelopeRadiusWorld + connection.EnvelopeSlope * depthWorld;
        if (depthWorld <= previousDepthWorld || depthWorld >= connection.DistanceWorld ||
            IsInsideWaveEdgeEnvelope(connection, radialWorld, envelopeRadiusWorld) == false)
        {
            return rhi::RasterStatus::Ready;
        }
        previousDepthWorld = depthWorld;
        const float64 edgeCoordinate = along[index] / lengthWorld;
        UtdEdge covered = edge;
        covered.FaceCount = 0;
        covered.IsConducting = anisotropyOrNull != nullptr;
        for (uint32 face = 0; face < edge.FaceCount; ++face)
        {
            StaticArray<float64, TRIANGLE_CORNERS> weights{};
            weights[candidate.Faces[face].BeginCorner] = 1 - edgeCoordinate;
            weights[candidate.Faces[face].EndCorner] = edgeCoordinate;
            const ReferenceTriangle& faceTriangle = scene.Triangles[candidate.Faces[face].TriangleIndex];
            if (IsWaveTriangleCovered(scene, faceTriangle, weights) == true)
            {
                covered.FaceDirectionsWorld[covered.FaceCount++] = edge.FaceDirectionsWorld[face];
                covered.IsConducting =
                    covered.IsConducting == true && IsWaveTriangleConducting(scene, faceTriangle) == true;
            }
        }
        if (covered.FaceCount == 0)
        {
            return rhi::RasterStatus::Ready;
        }
        sequence.Edges[index] = covered;
    }
    const UtdEdgeChainField chainField = ComposeUtdChainField(sequence,
                                                              along,
                                                              source,
                                                              rays.ReceiverWorld,
                                                              connection.WavelengthWorld,
                                                              MakeConnectionAxes(connection));
    if (chainField.IsDiffracting == false)
    {
        return rhi::RasterStatus::Ready;
    }
    // Segments: the incident ray to the first point, each pair of points (split at the middle so that each half
    // ignores the faces of the edge it touches), and the last point to the receiver. A distant source's incident ray
    // runs parallel to the axis from its source plane; past an interface event the endpoints are virtual, so the
    // outer rays are tested within the leg.
    const math::Vector3d firstWorld = chainField.PointsWorld[0];
    const math::Vector3d lastWorld = chainField.PointsWorld[count - 1];
    const math::Vector3d incidentOriginWorld = GetWaveIncidentOriginWorld(rays, firstWorld);
    const math::Vector3d incidentWorld = firstWorld - incidentOriginWorld;
    const math::Vector3d diffractedWorld = rays.ReceiverWorld - lastWorld;
    const float64 incidentAxialWorld = math::Dot(incidentWorld, rays.DirectionWorld);
    const float64 diffractedAxialWorld = math::Dot(diffractedWorld, rays.DirectionWorld);
    const float64 beyondLegWorld = rays.DistanceWorld - rays.LegEndWorld;
    if ((rays.LegBeginWorld > 0 && incidentAxialWorld <= 0) || (beyondLegWorld > 0 && diffractedAxialWorld <= 0))
    {
        return rhi::RasterStatus::Ready;
    }
    const float64 incidentNearWorld =
        rays.LegBeginWorld > 0
            ? rays.EndpointEscapeWorld +
                  rays.LegBeginWorld * math::Sqrt(math::Dot(incidentWorld, incidentWorld)) / incidentAxialWorld
            : rays.EndpointEscapeWorld;
    const float64 diffractedMarginWorld =
        beyondLegWorld > 0
            ? rays.EndpointEscapeWorld +
                  beyondLegWorld * math::Sqrt(math::Dot(diffractedWorld, diffractedWorld)) / diffractedAxialWorld
            : rays.EndpointEscapeWorld;
    for (uint32 segment = 0; segment <= 2 * count - 1; ++segment)
    {
        // Even segments end at point segment / 2 (from the incident origin or the previous midpoint); odd segments
        // start at point segment / 2 and end at the next midpoint or the receiver.
        const uint32 pointIndex = segment / 2;
        const UtdChainCandidate& candidate = candidates.Entries[chosen[pointIndex]];
        WaveExcludedTriangles excluded;
        for (uint32 face = 0; face < candidate.Edge.FaceCount; ++face)
        {
            excluded.Triangles[excluded.Count++] = candidate.Faces[face].TriangleIndex;
        }
        const math::Vector3d pointWorld = chainField.PointsWorld[pointIndex];
        math::Vector3d beginWorld = pointWorld;
        math::Vector3d endWorld = rays.ReceiverWorld;
        float64 nearWorld = 0;
        float64 marginWorld = 0;
        if (segment % 2 == 0)
        {
            beginWorld =
                pointIndex == 0 ? incidentOriginWorld : (chainField.PointsWorld[pointIndex - 1] + pointWorld) * 0.5;
            endWorld = pointWorld;
            nearWorld = pointIndex == 0 ? incidentNearWorld : 0.0;
        }
        else if (pointIndex + 1 < count)
        {
            endWorld = (pointWorld + chainField.PointsWorld[pointIndex + 1]) * 0.5;
        }
        else
        {
            marginWorld = diffractedMarginWorld;
        }
        bool isClear = false;
        const rhi::RasterStatus status =
            IsWaveSegmentClear(scene, beginWorld, endWorld, nearWorld, marginWorld, excluded, isClear);
        if (status != rhi::RasterStatus::Ready)
        {
            return status;
        }
        if (isClear == false)
        {
            return rhi::RasterStatus::Ready;
        }
    }
    inoutField = AddFields(inoutField, chainField.Field);
    if (anisotropyOrNull != nullptr)
    {
        anisotropyOrNull->Linear = AddFields(anisotropyOrNull->Linear, chainField.Anisotropy.Linear);
        anisotropyOrNull->Diagonal = AddFields(anisotropyOrNull->Diagonal, chainField.Anisotropy.Diagonal);
        anisotropyOrNull->Rotation = AddFields(anisotropyOrNull->Rotation, chainField.Anisotropy.Rotation);
    }
    return rhi::RasterStatus::Ready;
}
/// Add the fields of every chain of two to UTD_MAX_CHAIN_EDGES candidates in strictly increasing region order.
rhi::RasterStatus AddUtdChainFields(const ReferenceSceneData& scene,
                                    const WaveEdgeConnection& connection,
                                    const UtdChainCandidates& candidates,
                                    WaveField& inoutField,
                                    WaveJonesAnisotropy* anisotropyOrNull) noexcept
{
    const uint32 longest = math::Min(static_cast<uint32>(UTD_MAX_CHAIN_EDGES), candidates.Count);
    for (uint32 count = 2; count <= longest; ++count)
    {
        // Visit the increasing index combinations of `count` candidates in lexicographic order.
        StaticArray<uint32, UTD_MAX_CHAIN_EDGES> chosen{};
        for (uint32 index = 0; index < count; ++index)
        {
            chosen[index] = index;
        }
        bool hasNext = true;
        while (hasNext == true)
        {
            bool isOrdered = true;
            for (uint32 index = 1; index < count; ++index)
            {
                isOrdered = isOrdered == true && candidates.Entries[chosen[index]].RegionOrdinal >
                                                     candidates.Entries[chosen[index - 1]].RegionOrdinal;
            }
            if (isOrdered == true)
            {
                const rhi::RasterStatus status = AddUtdChainSequenceField(scene,
                                                                          connection,
                                                                          candidates,
                                                                          chosen,
                                                                          count,
                                                                          inoutField,
                                                                          anisotropyOrNull);
                if (status != rhi::RasterStatus::Ready)
                {
                    return status;
                }
            }
            hasNext = false;
            for (uint32 position = count; position > 0; --position)
            {
                const uint32 index = position - 1;
                if (chosen[index] < candidates.Count - count + index)
                {
                    ++chosen[index];
                    for (uint32 later = index + 1; later < count; ++later)
                    {
                        chosen[later] = chosen[later - 1] + 1;
                    }
                    hasNext = true;
                    break;
                }
            }
        }
    }
    return rhi::RasterStatus::Ready;
}
rhi::RasterStatus EvaluateWaveEdgeChainOperator(const ReferenceSceneData& scene,
                                                const WaveConnectionChain& chain,
                                                float64 wavelengthWorld,
                                                AddWaveEdgeRegionFields addRegionFields,
                                                bool isMultipleEdge,
                                                WaveSamplingTerms* termsOrNull,
                                                WaveField& outField,
                                                WaveJonesAnisotropy* outAnisotropyOrNull = nullptr) noexcept;
} // namespace

UtdEdgeChainField EvaluateUtdEdgeChainField(const UtdEdgeSequence& sequence,
                                            math::Vector3d sourceWorld,
                                            math::Vector3d receiverWorld,
                                            float64 wavelengthWorld) noexcept
{
    return EvaluateUtdChainField(sequence,
                                 { .PositionWorld = sourceWorld, .PropagationWorld = {}, .IsPlaneWave = false },
                                 receiverWorld,
                                 wavelengthWorld);
}
UtdEdgeChainField EvaluateUtdPlaneWaveEdgeChainField(const UtdEdgeSequence& sequence,
                                                     UtdPlaneWave wave,
                                                     math::Vector3d receiverWorld,
                                                     float64 wavelengthWorld) noexcept
{
    const float64 lengthSquared = math::Dot(wave.PropagationWorld, wave.PropagationWorld);
    if (lengthSquared <= 0 || math::IsFinite(lengthSquared) == false)
    {
        return {};
    }
    return EvaluateUtdChainField(sequence,
                                 {
                                     .PositionWorld = {},
                                     .PropagationWorld = wave.PropagationWorld,
                                     .IsPlaneWave = true,
                                 },
                                 receiverWorld,
                                 wavelengthWorld);
}

rhi::RasterStatus EvaluateWaveEdgeChain(const ReferenceSceneData& scene,
                                        const WaveConnectionChain& chain,
                                        float64 wavelengthWorld,
                                        AddWaveEdgeRegionFields addRegionFields,
                                        WaveField& outField) noexcept
{
    return EvaluateWaveEdgeChainOperator(scene, chain, wavelengthWorld, addRegionFields, false, nullptr, outField);
}
namespace
{
/// EvaluateWaveEdgeChain; isMultipleEdge also chains the candidate edges of each leg (multiple-edge UTD, whose region
/// operator is AddRegionEdgeFields). A one-leg chain with termsOrNull records its single-edge UTD terms there, its
/// ballistic term at the receiver and each diffracted edge at its diffraction point, and then uses the UTD operator.
/// outAnisotropyOrNull selects the UTD operator with conducting edges and receives the Jones anisotropy in the first
/// leg's frame; each leg adds its own in its carried frame, which maps to the first leg's coordinates.
rhi::RasterStatus EvaluateWaveEdgeChainOperator(const ReferenceSceneData& scene,
                                                const WaveConnectionChain& chain,
                                                float64 wavelengthWorld,
                                                AddWaveEdgeRegionFields addRegionFields,
                                                bool isMultipleEdge,
                                                WaveSamplingTerms* termsOrNull,
                                                WaveField& outField,
                                                WaveJonesAnisotropy* outAnisotropyOrNull) noexcept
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
    // An astigmatic chain gives each leg its astigmatism and elliptical envelope (MakeWaveLegAstigmatism).
    const WaveAstigmatism total = MeasureWaveAstigmatism(chain, frames);
    WaveAstigmatism walker;
    // Single diffraction along the chain: the ballistic field of every leg, plus one leg's diffracted field with the
    // other legs ballistic. Products of the legs' ballistic terms accumulate as the legs are visited.
    float64 ballisticProduct = 1;
    WaveField diffracted{};
    WaveJonesAnisotropy anisotropy{};
    float64 legStartReducedWorld = 0;
    uint32 interaction = 0;
    for (uint32 index = 0; index < chain.LegCount; ++index)
    {
        const WaveConnectionLeg& leg = chain.Legs[index];
        const float64 refractiveIndex = leg.RefractiveIndex;
        const float64 legStartWorld = legStartReducedWorld;
        legStartReducedWorld += leg.LengthWorld / refractiveIndex;
        if (index > 0)
        {
            EnterWaveAstigmaticLeg(chain, frames, index, walker);
        }
        const WaveAstigmatism legStart = walker;
        AdvanceWaveAstigmatism(leg.LengthWorld / refractiveIndex, walker);
        if (2 * endpointEscapeWorld >= leg.LengthWorld)
        {
            // Inside both endpoint escapes: the caller's own path traced this leg clear, and nothing diffracts.
            continue;
        }
        const WaveLegDepths depths{ .StartReducedWorld = legStartWorld, .DistanceReducedWorld = distanceWorld };
        const WaveLegAstigmatism astigmatism =
            MakeWaveLegAstigmatism(legStart, total, leg, frames.Handedness[index], depths);
        math::EllipticalCone cone =
            total.IsAstigmatic == true
                ? MakeWaveAstigmaticLegEnvelopeCone(leg,
                                                    frames.AxisXWorld[index],
                                                    astigmatism,
                                                    depths,
                                                    wavenumber,
                                                    chain.IsDistantSource)
                : MakeWaveLegEnvelopeCone(envelope, leg, frames.AxisXWorld[index], legStartWorld);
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
        WaveJonesAnisotropy legAnisotropy{};
        WaveJonesAnisotropy* legAnisotropyOrNull = outAnisotropyOrNull != nullptr ? &legAnisotropy : nullptr;
        if (termsOrNull != nullptr && chain.LegCount == 1)
        {
            AddWaveSamplingTerm(*termsOrNull, legField, leg.EndWorld);
        }
        // Paraxially, a leg in a medium of index n sees the chain's source and receiver at n times their reduced
        // distances (apparent depth), with wavenumber n k: a virtual straight connection with the same Gaussian
        // kernel as the reduced chain. Edge operators evaluate that connection over this leg's span alone.
        const float64 legOffsetWorld = refractiveIndex * legStartWorld;
        const float64 remainingWorld = refractiveIndex * math::Max(0.0, distanceWorld - legStartReducedWorld);
        const math::Vector3d sourceWorld = leg.BeginWorld - leg.DirectionWorld * legOffsetWorld;
        // The envelope's major radius at virtual depth z: the leg's cone, extended to the virtual source.
        const bool isAstigmatic = total.IsAstigmatic;
        const WaveEdgeConnection connection
        {
            .SourceWorld = sourceWorld,
            .ReceiverWorld = leg.EndWorld + leg.DirectionWorld * remainingWorld,
            .DirectionWorld = leg.DirectionWorld,
            .AxisXWorld = frames.AxisXWorld[index],
            .FrameHandedness = frames.Handedness[index],
            .DistanceWorld = refractiveIndex * distanceWorld,
            .WavelengthWorld = wavelengthWorld / refractiveIndex,
            .SigmaWorldSquared = sigmaWorldSquared,
            .EnvelopeRadiusWorld =
                isAstigmatic == true ? cone.RadiusWorld - cone.Slope * legOffsetWorld : envelope.SourceRadiusWorld,
            // Virtual depth is the index times reduced depth, so the cone grows by Slope / n per virtual metre.
            .EnvelopeSlope = isAstigmatic == true ? cone.Slope : envelope.Slope / refractiveIndex,
            .EndpointEscapeWorld = endpointEscapeWorld,
            .RoundoffWorld = LUDUS_WAVE_CONNECTION_ENDPOINT_ROUNDOFF_SCALE * coordinateScaleWorld,
            .IsBallisticBlocked = isBlocked,
            .LegBeginWorld = legOffsetWorld,
            .LegEndWorld = legOffsetWorld + leg.LengthWorld,
            // Virtual depths are the index times reduced depths, as for the source and receiver.
            .WaistDepthWorld = refractiveIndex * GetWaveWaistDepth(mode),
            .IsDistantSource = chain.IsDistantSource,
            .Astigmatism = astigmatism,
            .EnvelopeMinorToMajor = cone.MinorToMajor,
            .EnvelopeAxisXWorld = cone.AxisXWorld,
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
            // Each leg chains only its own candidates; regions are counted from the leg's first.
            UtdChainCandidates candidates;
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
                // Projections use the leg's frame; an elliptical cone's major axis need not be its first axis.
                virtualRegion.Frustum.AxisXWorld = frames.AxisXWorld[index];
                virtualRegion.Frustum.NearWorld = region.Frustum.NearWorld + legOffsetWorld;
                virtualRegion.Frustum.FarWorld = region.Frustum.FarWorld + legOffsetWorld;
                if (termsOrNull != nullptr && chain.LegCount == 1)
                {
                    status = AddRegionEdgeFieldsAndCandidates(scene,
                                                              connection,
                                                              virtualRegion,
                                                              nullptr,
                                                              termsOrNull,
                                                              legField);
                }
                else if (isMultipleEdge == true || legAnisotropyOrNull != nullptr)
                {
                    status = AddRegionEdgeFieldsAndCandidates(scene,
                                                              connection,
                                                              virtualRegion,
                                                              isMultipleEdge == true ? &candidates : nullptr,
                                                              nullptr,
                                                              legField,
                                                              legAnisotropyOrNull);
                }
                else
                {
                    status = addRegionFields(scene, connection, virtualRegion, legField);
                }
                if (status != rhi::RasterStatus::Ready)
                {
                    return status;
                }
                ++candidates.CurrentRegion;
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
            if (isMultipleEdge == true)
            {
                status = AddUtdChainFields(scene, connection, candidates, legField, legAnisotropyOrNull);
                if (status != rhi::RasterStatus::Ready)
                {
                    return status;
                }
            }
        }
        if (chain.LegCount == 1)
        {
            outField = legField;
            if (outAnisotropyOrNull != nullptr)
            {
                *outAnisotropyOrNull = legAnisotropy;
            }
            return rhi::RasterStatus::Ready;
        }
        diffracted = {diffracted.Real * legBallistic + legField.Real * ballisticProduct,
                      diffracted.Imaginary * legBallistic + legField.Imaginary * ballisticProduct};
        // The carried frames share the first leg's coordinates, so the legs' anisotropies combine as their fields do.
        anisotropy =
        {
            .Linear = AddFields(ScaleField(anisotropy.Linear, legBallistic),
                                ScaleField(legAnisotropy.Linear, ballisticProduct)),
            .Diagonal = AddFields(ScaleField(anisotropy.Diagonal, legBallistic),
                                  ScaleField(legAnisotropy.Diagonal, ballisticProduct)),
            .Rotation = AddFields(ScaleField(anisotropy.Rotation, legBallistic),
                                  ScaleField(legAnisotropy.Rotation, ballisticProduct)),
        };
        ballisticProduct *= legBallistic;
    }
    outField = {ballisticProduct + diffracted.Real, diffracted.Imaginary};
    if (outAnisotropyOrNull != nullptr)
    {
        *outAnisotropyOrNull = anisotropy;
    }
    return rhi::RasterStatus::Ready;
}
} // namespace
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
rhi::RasterStatus EvaluateUtdMultipleEdgeChainConnection(const ReferenceSceneData& scene,
                                                         const WaveConnectionChain& chain,
                                                         float64 wavelengthWorld,
                                                         WaveField& outField) noexcept
{
    return EvaluateWaveEdgeChainOperator(scene, chain, wavelengthWorld, AddRegionEdgeFields, true, nullptr, outField);
}
rhi::RasterStatus EvaluateUtdMultipleEdgeConnectionToReceiver(const ReferenceSceneData& scene,
                                                              math::Vector3d sourceWorld,
                                                              math::Vector3d receiverWorld,
                                                              math::Vector3d directionWorld,
                                                              float64 distanceWorld,
                                                              float64 wavelengthWorld,
                                                              WaveField& outField) noexcept
{
    return EvaluateUtdMultipleEdgeChainConnection(
        scene,
        MakeStraightWaveConnectionChain(sourceWorld, receiverWorld, directionWorld, distanceWorld),
        wavelengthWorld,
        outField);
}
rhi::RasterStatus CollectWaveSamplingTerms(const ReferenceSceneData& scene,
                                           math::Vector3d sourceWorld,
                                           math::Vector3d receiverWorld,
                                           math::Vector3d directionWorld,
                                           float64 distanceWorld,
                                           float64 wavelengthWorld,
                                           WaveSamplingTerms& outTerms) noexcept
{
    WaveSamplingTerms terms;
    WaveField field;
    const rhi::RasterStatus status = EvaluateWaveEdgeChainOperator(
        scene,
        MakeStraightWaveConnectionChain(sourceWorld, receiverWorld, directionWorld, distanceWorld),
        wavelengthWorld,
        AddRegionEdgeFields,
        false,
        &terms,
        field);
    if (status == rhi::RasterStatus::Ready)
    {
        outTerms = terms;
    }
    return status;
}
rhi::RasterStatus EvaluateUtdConductingChainConnection(const ReferenceSceneData& scene,
                                                       const WaveConnectionChain& chain,
                                                       float64 wavelengthWorld,
                                                       bool isMultipleEdge,
                                                       WavePolarizedField& outField) noexcept
{
    WaveField field{};
    WaveJonesAnisotropy anisotropy{};
    const rhi::RasterStatus status = EvaluateWaveEdgeChainOperator(scene,
                                                                   chain,
                                                                   wavelengthWorld,
                                                                   AddRegionEdgeFields,
                                                                   isMultipleEdge,
                                                                   nullptr,
                                                                   field,
                                                                   &anisotropy);
    if (status != rhi::RasterStatus::Ready)
    {
        return status;
    }
    // The operator accepted the chain, so its first leg has a unit direction and a frame.
    outField =
    {
        .Field = field,
        .Anisotropy = anisotropy,
        .AxisXWorld = MakeWaveFrameAxis(chain.Legs[0].DirectionWorld),
        .DirectionWorld = chain.Legs[0].DirectionWorld,
    };
    return rhi::RasterStatus::Ready;
}
bool IsWaveJonesIsotropic(const WaveJonesAnisotropy& anisotropy) noexcept
{
    return anisotropy.Linear.Real == 0 && anisotropy.Linear.Imaginary == 0 && anisotropy.Diagonal.Real == 0 &&
           anisotropy.Diagonal.Imaginary == 0 && anisotropy.Rotation.Real == 0 && anisotropy.Rotation.Imaginary == 0;
}
float64 GetWaveJonesPower(WaveField field, const WaveJonesAnisotropy& anisotropy) noexcept
{
    const auto power = [](WaveField value) noexcept {
        return value.Real * value.Real + value.Imaginary * value.Imaginary;
    };
    return power(field) + power(anisotropy.Linear) + power(anisotropy.Diagonal) + power(anisotropy.Rotation);
}
math::Vector3d MakeWaveFrameAxis(math::Vector3d directionWorld) noexcept
{
    // TryMakeWaveConnectionFrames's first-leg axis.
    const math::Vector3d helperWorld =
        math::Abs(directionWorld.Y) < FRAME_HELPER_COSINE ? math::Vector3d{0, 1, 0} : math::Vector3d{1, 0, 0};
    const math::Vector3d crossWorld = math::Cross(helperWorld, directionWorld);
    return crossWorld * (1 / math::Sqrt(math::Dot(crossWorld, crossWorld)));
}
} // namespace ludus::graphics::renderer::internal

namespace ludus::graphics::renderer
{
WaveField EvaluateSoftPecEdgeField(const SoftPecEdgeQuery& query) noexcept
{
    internal::UtdEdge edge;
    edge.BeginWorld = query.BeginWorld;
    edge.EndWorld = query.EndWorld;
    edge.FaceCount = 1;
    edge.FaceDirectionsWorld[0] = query.FaceDirectionWorld;
    edge.IsConducting = true;
    const internal::UtdEdgeField response =
        internal::EvaluateUtdEdgeField(edge, query.SourceWorld, query.ReceiverWorld, query.WavelengthWorld);
    return {response.Field.Real - response.ReflectionField.Real,
            response.Field.Imaginary - response.ReflectionField.Imaginary};
}
} // namespace ludus::graphics::renderer
