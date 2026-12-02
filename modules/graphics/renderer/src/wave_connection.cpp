#include "internal/wave_connection.h"
#include "../shaders/wave_connection_layout.h"
#include <ludus/foundation/math/enclosure.hpp>

// Thanks to Shlomi Steinberg and Matt Pharr, "Wave Tracing: Generalizing The Path Integral To Wave Optics",
// CGF45(2), e70322 (2026), Sections3.1 and4.2, https://doi.org/10.1111/cgf.70322, for coherent field sums
// and scene-derived interaction frusta, and Section 5.1 (Eq. 12) for the free-space elliptical cone whose footprint
// grows with its opening angle: MakeWaveEnvelope declares that cone for the connection's Gaussian mode. This scalar
// connection specialization uses a periodic paraxial angular-spectrum lattice instead of their analytic beam
// operators and bidirectional cone paths; wave_edge_diffraction.cpp and wave_fraunhofer_diffraction.cpp implement
// the selectable edge operators. Their Section 4.2 sources emission from a bounded region and Section 5 writes it as
// an incoherent sum of Gaussian beams (Eq. 11); TryMakeDistantWaveConnectionChain declares the original distant-source
// counterpart, one coherent beam per direction from a plane beyond the scene with its waist at the receiver
// (render-graph-authoring.md, "Distant and environment emission").
namespace ludus::graphics::renderer::internal
{
namespace
{
constexpr usize AXIS = LUDUS_WAVE_CONNECTION_AXIS;
constexpr usize CELLS = static_cast<usize>(LUDUS_WAVE_CONNECTION_CELLS);
constexpr usize MASK_SAMPLES = static_cast<usize>(LUDUS_WAVE_CONNECTION_MASK_SAMPLES);
constexpr float64 FRAME_HELPER_COSINE = 0.9;
constexpr float64 MIN_WAVELENGTH_WORLD =
    static_cast<float64>(static_cast<float32>(LUDUS_WAVE_CONNECTION_MIN_WAVELENGTH_WORLD));
constexpr float64 UNIT_DIRECTION_TOLERANCE = 1e-6;
constexpr float64 MAX_WAVELENGTH_TO_DISTANCE = 1.0 / 32;
using WaveGrid = StaticArray<WaveField, CELLS>;
WaveField MultiplyField(WaveField first, WaveField second) noexcept
{
    return {first.Real * second.Real - first.Imaginary * second.Imaginary,
            first.Real * second.Imaginary + first.Imaginary * second.Real};
}
WaveField MakePhase(float64 phase) noexcept
{
    return {math::Cos(phase), math::Sin(phase)};
}
void TransformLine(WaveGrid& inoutGrid, usize offset, usize stride, bool isInverse) noexcept
{
    usize reversed = 0;
    for (usize index = 1; index < AXIS; ++index)
    {
        usize bit = AXIS / 2;
        while ((reversed & bit) != 0)
        {
            reversed ^= bit;
            bit >>= 1;
        }
        reversed ^= bit;
        if (index < reversed)
        {
            const WaveField saved = inoutGrid[offset + index * stride];
            inoutGrid[offset + index * stride] = inoutGrid[offset + reversed * stride];
            inoutGrid[offset + reversed * stride] = saved;
        }
    }
    for (usize length = 2; length <= AXIS; length *= 2)
    {
        const WaveField step = MakePhase((isInverse == true ? 2 : -2) * math::kPi / static_cast<float64>(length));
        for (usize first = 0; first < AXIS; first += length)
        {
            WaveField twiddle{1, 0};
            for (usize index = 0; index < length / 2; ++index)
            {
                const usize left = offset + (first + index) * stride;
                const usize right = left + length / 2 * stride;
                const WaveField value = MultiplyField(inoutGrid[right], twiddle);
                const WaveField original = inoutGrid[left];
                inoutGrid[left] = {original.Real + value.Real, original.Imaginary + value.Imaginary};
                inoutGrid[right] = {original.Real - value.Real, original.Imaginary - value.Imaginary};
                twiddle = MultiplyField(twiddle, step);
            }
        }
    }
    if (isInverse == true)
    {
        for (usize index = 0; index < AXIS; ++index)
        {
            WaveField& value = inoutGrid[offset + index * stride];
            value.Real /= static_cast<float64>(AXIS);
            value.Imaginary /= static_cast<float64>(AXIS);
        }
    }
}
struct WavePropagation final
{
    float64 DistanceWorld;
    float64 WavelengthWorld;
    float64 HalfWidthWorld;
    /// An astigmatic chain's lattice: the reduced-distance matrix of the step in lattice coordinates, which replaces
    /// DistanceWorld, and the lattice's half width along its second axis.
    bool IsAstigmatic = false;
    WaveTransverseSymmetric DistanceMatrixWorld{};
    float64 HalfWidthYWorld = 0;
};
void PropagateGrid(WaveGrid& inoutGrid, const WavePropagation& propagation) noexcept
{
    for (usize index = 0; index < AXIS; ++index)
    {
        TransformLine(inoutGrid, index * AXIS, 1, false);
    }
    for (usize index = 0; index < AXIS; ++index)
    {
        TransformLine(inoutGrid, index, AXIS, false);
    }
    const float64 halfWidthYWorld =
        propagation.IsAstigmatic == true ? propagation.HalfWidthYWorld : propagation.HalfWidthWorld;
    for (usize y = 0; y < AXIS; ++y)
    {
        const float64 frequencyY =
            static_cast<float64>(y <= AXIS / 2 ? static_cast<isize>(y)
                                               : static_cast<isize>(y) - static_cast<isize>(AXIS)) /
            (2 * halfWidthYWorld);
        for (usize x = 0; x < AXIS; ++x)
        {
            const float64 frequencyX =
                static_cast<float64>(x <= AXIS / 2 ? static_cast<isize>(x)
                                                   : static_cast<isize>(x) - static_cast<isize>(AXIS)) /
                (2 * propagation.HalfWidthWorld);
            // The paraxial transfer function exp(-i pi lambda f^T D f) of a matrix reduced distance D.
            const WaveTransverseSymmetric& matrix = propagation.DistanceMatrixWorld;
            const float64 phase =
                propagation.IsAstigmatic == true
                    ? -math::kPi * propagation.WavelengthWorld *
                          (matrix.XX * frequencyX * frequencyX + 2 * matrix.XY * frequencyX * frequencyY +
                           matrix.YY * frequencyY * frequencyY)
                    : -math::kPi * propagation.WavelengthWorld * propagation.DistanceWorld *
                          (frequencyX * frequencyX + frequencyY * frequencyY);
            inoutGrid[y * AXIS + x] = MultiplyField(inoutGrid[y * AXIS + x], MakePhase(phase));
        }
    }
    for (usize index = 0; index < AXIS; ++index)
    {
        TransformLine(inoutGrid, index * AXIS, 1, true);
    }
    for (usize index = 0; index < AXIS; ++index)
    {
        TransformLine(inoutGrid, index, AXIS, true);
    }
}
struct GaussianWaveParameters final
{
    float64 DistanceWorld;
    float64 SigmaWorldSquared;
    float64 Wavenumber;
};
WaveField EvaluateGaussian(float64 radiusSquaredWorld, const GaussianWaveParameters& gaussian) noexcept
{
    const float64 correlation = gaussian.DistanceWorld / gaussian.Wavenumber;
    const float64 denominator = gaussian.SigmaWorldSquared * gaussian.SigmaWorldSquared + correlation * correlation;
    const float64 amplitude = math::Exp(-radiusSquaredWorld * gaussian.SigmaWorldSquared / (2 * denominator));
    const WaveField normalization{gaussian.SigmaWorldSquared * gaussian.SigmaWorldSquared / denominator,
                                  -gaussian.SigmaWorldSquared * correlation / denominator};
    const WaveField phase = MakePhase(radiusSquaredWorld * correlation / (2 * denominator));
    const WaveField value = MultiplyField(normalization, phase);
    return {amplitude * value.Real, amplitude * value.Imaginary};
}
math::Vector3d WidenVector(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
} // namespace
WaveField DivideWaveFields(WaveField numerator, WaveField denominator) noexcept
{
    const float64 power = denominator.Real * denominator.Real + denominator.Imaginary * denominator.Imaginary;
    return {(numerator.Real * denominator.Real + numerator.Imaginary * denominator.Imaginary) / power,
            (numerator.Imaginary * denominator.Real - numerator.Real * denominator.Imaginary) / power};
}
WaveField ComputeWaveFieldSquareRoot(WaveField value) noexcept
{
    const float64 magnitude = math::Sqrt(math::Sqrt(value.Real * value.Real + value.Imaginary * value.Imaginary));
    const float64 angle = math::Atan2(value.Imaginary, value.Real) * 0.5;
    return {magnitude * math::Cos(angle), magnitude * math::Sin(angle)};
}
WaveComplexSymmetric InvertWaveComplexSymmetric(const WaveComplexSymmetric& value) noexcept
{
    const WaveField determinant = ComputeWaveComplexDeterminant(value);
    return
    {
        .XX = DivideWaveFields(value.YY, determinant),
        .XY = DivideWaveFields({-value.XY.Real, -value.XY.Imaginary}, determinant),
        .YY = DivideWaveFields(value.XX, determinant),
    };
}
WaveField ComputeWaveComplexDeterminant(const WaveComplexSymmetric& value) noexcept
{
    const WaveField diagonal = MultiplyField(value.XX, value.YY);
    const WaveField offDiagonal = MultiplyField(value.XY, value.XY);
    return {diagonal.Real - offDiagonal.Real, diagonal.Imaginary - offDiagonal.Imaginary};
}
WaveField EvaluateWaveComplexQuadratic(const WaveComplexSymmetric& value, float64 x, float64 y) noexcept
{
    return {value.XX.Real * x * x + 2 * value.XY.Real * x * y + value.YY.Real * y * y,
            value.XX.Imaginary * x * x + 2 * value.XY.Imaginary * x * y + value.YY.Imaginary * y * y};
}
namespace
{
/// The astigmatic mode at a screen, in lattice coordinates: sqrt(det Sigma0 / det Q) exp(-x^T Q^-1 x / 2) with
/// Q = Sigma0 + i (D - W) / k = (W0 + i Delta) / k, W0 = k Sigma0 = D(L) and Delta = D(s) - W.
struct AstigmaticGaussian final
{
    /// (W0 + i Delta)^-1, scaled by the wavenumber.
    WaveComplexSymmetric Inverse{};
    /// sqrt(det W0 / det(W0 + i Delta)).
    WaveField Normalization{};
};
AstigmaticGaussian MakeAstigmaticGaussian(const WaveTransverseSymmetric& waistWorld,
                                          const WaveTransverseSymmetric& depthWorld,
                                          float64 wavenumber) noexcept
{
    const WaveComplexSymmetric beam
    {
        .XX = {waistWorld.XX, depthWorld.XX},
        .XY = {waistWorld.XY, depthWorld.XY},
        .YY = {waistWorld.YY, depthWorld.YY},
    };
    const WaveComplexSymmetric inverse = InvertWaveComplexSymmetric(beam);
    const float64 waistDeterminant = waistWorld.XX * waistWorld.YY - waistWorld.XY * waistWorld.XY;
    return
    {
        .Inverse =
        {
            .XX = {inverse.XX.Real * wavenumber, inverse.XX.Imaginary * wavenumber},
            .XY = {inverse.XY.Real * wavenumber, inverse.XY.Imaginary * wavenumber},
            .YY = {inverse.YY.Real * wavenumber, inverse.YY.Imaginary * wavenumber},
        },
        .Normalization =
            ComputeWaveFieldSquareRoot(DivideWaveFields({waistDeterminant, 0}, ComputeWaveComplexDeterminant(beam))),
    };
}
WaveField EvaluateAstigmaticGaussian(const AstigmaticGaussian& gaussian, float64 x, float64 y) noexcept
{
    const WaveField exponent = EvaluateWaveComplexQuadratic(gaussian.Inverse, x, y);
    const float64 magnitude = math::Exp(-exponent.Real * 0.5);
    return MultiplyField(
        gaussian.Normalization,
        {magnitude * math::Cos(-exponent.Imaginary * 0.5), magnitude * math::Sin(-exponent.Imaginary * 0.5)});
}
} // namespace
bool IsProjectedPointBlocked(const ReferenceSceneData& scene,
                             const WaveInteractionRegion& region,
                             const ProjectedPointFrustum& positionFrustum) noexcept
{
    const math::Vector3d axisXWorld = region.Frustum.AxisXWorld;
    const math::Vector3d axisYWorld = math::Cross(region.Frustum.DirectionWorld, axisXWorld);
    for (uint32 slot = 0; slot < region.TriangleCount; ++slot)
    {
        const ReferenceTriangle& triangle = scene.Triangles[region.Triangles[slot]];
        const math::Vector3d first = WidenVector(triangle.Positions[0]) - region.Frustum.OriginWorld;
        const math::Vector3d second = WidenVector(triangle.Positions[1]) - region.Frustum.OriginWorld;
        const math::Vector3d third = WidenVector(triangle.Positions[2]) - region.Frustum.OriginWorld;
        const float64 ax = math::Dot(first, axisXWorld) - positionFrustum.X;
        const float64 ay = math::Dot(first, axisYWorld) - positionFrustum.Y;
        const float64 bx = math::Dot(second, axisXWorld) - positionFrustum.X;
        const float64 by = math::Dot(second, axisYWorld) - positionFrustum.Y;
        const float64 cx = math::Dot(third, axisXWorld) - positionFrustum.X;
        const float64 cy = math::Dot(third, axisYWorld) - positionFrustum.Y;
        const float64 firstWeight = bx * cy - by * cx;
        const float64 secondWeight = cx * ay - cy * ax;
        const float64 thirdWeight = ax * by - ay * bx;
        const float64 sum = firstWeight + secondWeight + thirdWeight;
        const bool hasNegative = firstWeight < 0 || secondWeight < 0 || thirdWeight < 0;
        const bool hasPositive = firstWeight > 0 || secondWeight > 0 || thirdWeight > 0;
        if (sum == 0 || (hasNegative == true && hasPositive == true))
        {
            continue;
        }
        // Geometry-only fixtures omit instances. Retained renderer scenes always supply the material owner.
        if (scene.Instances.IsEmpty() == true)
        {
            return true;
        }
        if (triangle.Instance < scene.Instances.GetSize())
        {
            const float32 u = static_cast<float32>(secondWeight / sum);
            const float32 v = static_cast<float32>(thirdWeight / sum);
            if (ReferenceOpacity(scene.Instances[triangle.Instance],
                                 InterpolateReferenceUv(triangle, u, v),
                                 InterpolateReferenceColor(triangle, u, v).W) == true)
            {
                return true;
            }
        }
    }
    return false;
}
rhi::RasterStatus TraceWaveBallistic(const ReferenceSceneData& scene,
                                     math::EllipticalCone rayCone,
                                     const WaveExcludedTriangles& excluded,
                                     bool& outIsBlocked) noexcept
{
    rayCone.RadiusWorld = 0;
    rayCone.Slope = 0;
    // A ray has no cross-section: an astigmatic envelope's ellipse would only condition the bounds test worse.
    rayCone.MinorToMajor = 1;
    StaticArray<uint32, LUDUS_REFERENCE_STACK_SIZE> stack;
    usize stackCount = scene.Nodes.IsEmpty() == true ? 0 : 1;
    stack[0] = 0;
    while (stackCount > 0)
    {
        const uint32 nodeIndex = stack[--stackCount];
        if (nodeIndex >= scene.Nodes.GetSize())
        {
            return rhi::RasterStatus::InvalidDescription;
        }
        const ReferenceBvhNode& node = scene.Nodes[nodeIndex];
        bool canIntersect = false;
        if (math::TryTestEllipticalConeBounds(rayCone,
                                              WidenVector(node.Bounds.Min),
                                              WidenVector(node.Bounds.Max),
                                              canIntersect) == false)
        {
            return rhi::RasterStatus::InvalidDescription;
        }
        if (canIntersect == false)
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
        for (uint32 slot = 0; slot < node.Count; ++slot)
        {
            const uint32 triangleIndex = scene.Order[node.First + slot];
            if (triangleIndex >= scene.Triangles.GetSize())
            {
                return rhi::RasterStatus::InvalidDescription;
            }
            if (excluded.Contains(triangleIndex) == true)
            {
                continue;
            }
            const ReferenceTriangle& triangle = scene.Triangles[triangleIndex];
            const math::ConeTriangle geometry{WidenVector(triangle.Positions[0]),
                                              WidenVector(triangle.Positions[1]),
                                              WidenVector(triangle.Positions[2])};
            math::ConeTriangleIntersection intersection;
            if (math::TryIntersectEllipticalConeTriangle(rayCone, geometry, intersection) == false)
            {
                return rhi::RasterStatus::InvalidDescription;
            }
            if (intersection.IsHit == false)
            {
                continue;
            }
            if (scene.Instances.IsEmpty() == true)
            {
                outIsBlocked = true;
                return rhi::RasterStatus::Ready;
            }
            if (triangle.Instance >= scene.Instances.GetSize())
            {
                return rhi::RasterStatus::InvalidDescription;
            }
            const float32 u = static_cast<float32>(intersection.NearBarycentric.Y);
            const float32 v = static_cast<float32>(intersection.NearBarycentric.Z);
            if (ReferenceOpacity(scene.Instances[triangle.Instance],
                                 InterpolateReferenceUv(triangle, u, v),
                                 InterpolateReferenceColor(triangle, u, v).W) == true)
            {
                outIsBlocked = true;
                return rhi::RasterStatus::Ready;
            }
        }
    }
    outIsBlocked = false;
    return rhi::RasterStatus::Ready;
}
rhi::RasterStatus EscapeWaveOrigin(const ReferenceSceneData& scene,
                                   const math::EllipticalCone& cone,
                                   float64 wavelengthWorld,
                                   bool shouldTraceBallistic,
                                   WaveOriginEscape& outEscape) noexcept
{
    float64 distanceWorld = cone.NearWorld;
    float64 previousWorld = distanceWorld;
    const float64 maximumBallisticWorld =
        math::Max(cone.NearWorld,
                  math::Min(cone.FarWorld, LUDUS_WAVE_CONNECTION_MAX_BALLISTIC_WAVELENGTHS * wavelengthWorld));
    outEscape.IsBlocked = false;
    outEscape.IsEntirelyBallistic = false;
    for (uint32 attempt = 0; attempt < LUDUS_WAVE_CONNECTION_ESCAPE_ATTEMPTS; ++attempt)
    {
        math::EllipticalCone segment = cone;
        segment.NearWorld = previousWorld;
        segment.FarWorld = distanceWorld;
        if (shouldTraceBallistic == true && distanceWorld > previousWorld)
        {
            const rhi::RasterStatus status = TraceWaveBallistic(scene, segment, {}, outEscape.IsBlocked);
            if (status != rhi::RasterStatus::Ready || outEscape.IsBlocked == true)
            {
                return status;
            }
        }
        segment.NearWorld = distanceWorld;
        segment.FarWorld = math::Min(cone.FarWorld, distanceWorld + cone.NearWorld);
        bool hasHit = false;
        const rhi::RasterStatus status = TestWaveInteraction(scene, segment, hasHit);
        if (status != rhi::RasterStatus::Ready)
        {
            return status;
        }
        if (hasHit == false)
        {
            outEscape.DistanceWorld = distanceWorld;
            return rhi::RasterStatus::Ready;
        }
        if (distanceWorld >= maximumBallisticWorld)
        {
            // At the escape cap retain a declared ballistic connection, rather than repeatedly sampling
            // the same grazing surface. This scalar profile does not model its near-wall guided modes.
            segment.NearWorld = distanceWorld;
            segment.FarWorld = cone.FarWorld;
            outEscape.IsEntirelyBallistic = true;
            if (shouldTraceBallistic == false)
            {
                return rhi::RasterStatus::Ready;
            }
            return TraceWaveBallistic(scene, segment, {}, outEscape.IsBlocked);
        }
        previousWorld = distanceWorld;
        distanceWorld = math::Min(maximumBallisticWorld, distanceWorld * LUDUS_WAVE_CONNECTION_BALLISTIC_SCALE);
    }
    return rhi::RasterStatus::Unsupported;
}

WaveEnvelope MakeWaveEnvelope(const WaveMode& mode) noexcept
{
    // Footprint D * w0 at the waist and slope D * w0 / L, the mode's diffraction-limited spread 1 / (k w0).
    const float64 sourceRadiusWorld = LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS * math::Sqrt(mode.SigmaWorldSquared);
    if (mode.IsDistantSource == true)
    {
        // The waist at the receiver: the beam is widest, sqrt(2) * w0, on the source plane one Rayleigh range away.
        return { .SourceRadiusWorld = sourceRadiusWorld * math::Sqrt(2.0), .Slope = 0 };
    }
    return { .SourceRadiusWorld = sourceRadiusWorld, .Slope = sourceRadiusWorld / mode.DistanceWorld };
}
math::EllipticalCone MakeWaveLegEnvelopeCone(const WaveEnvelope& envelope,
                                             const WaveConnectionLeg& leg,
                                             math::Vector3d axisXWorld,
                                             float64 legStartReducedWorld) noexcept
{
    math::EllipticalCone cone;
    cone.OriginWorld = leg.BeginWorld;
    cone.DirectionWorld = leg.DirectionWorld;
    cone.AxisXWorld = axisXWorld;
    cone.RadiusWorld = ComputeWaveEnvelopeRadius(envelope, legStartReducedWorld);
    cone.Slope = envelope.Slope / leg.RefractiveIndex;
    cone.MinorToMajor = 1;
    return cone;
}

// Astigmatic relays. The paraxial matrix (ABCD) optics of a planar interface between indices n1 and n2 magnifies a
// beam's transverse coordinates in the plane of incidence by m = cos(theta_t) / cos(theta_i) and its reduced angles
// by 1 / m, and leaves the perpendicular plane unchanged; this is the anamorphic magnification of a tilted plate and
// its classical tangential/sagittal astigmatism. Thanks to Herwig Kogelnik and Tingye Li, "Laser Beams and
// Resonators", Applied Optics 5(10), 1550-1567 (1966), https://doi.org/10.1364/AO.5.001550 , Section IV, for the
// propagation of Gaussian beams through such systems by their complex beam parameter, and to Jacques A. Arnaud and
// Herwig Kogelnik, "Gaussian Light Beams with General Astigmatism", Applied Optics 8(8), 1687-1693 (1969),
// https://doi.org/10.1364/AO.8.001687 , for its generalization to a symmetric complex 2x2 beam matrix Q, which a
// system of transverse matrices A, B, C, D maps to (A Q + B)(C Q + D)^-1 and which may shear and rotate as successive
// planes of incidence turn. The reduction used here is original: with flat interfaces (B = 0, C = 0 at every event),
// the chain from the first leg's coordinates to a leg's is [[M, M D], [0, M^-T]], so in the first leg's coordinates
// the mode is free propagation over the matrix reduced distance D(s), Q(s) = Sigma0 + i (D(s) - W) / k, and each leg
// sees M Q M^T. Sigma0 = D(L) / k generalizes the matched waist Sigma^2 = L / k of the stigmatic mode.
namespace
{
WaveTransverseMap MultiplyWaveMaps(const WaveTransverseMap& first, const WaveTransverseMap& second) noexcept
{
    return
    {
        .XX = first.XX * second.XX + first.XY * second.YX,
        .XY = first.XX * second.XY + first.XY * second.YY,
        .YX = first.YX * second.XX + first.YY * second.YX,
        .YY = first.YX * second.XY + first.YY * second.YY,
    };
}
/// M^-1 M^-T of an invertible map.
WaveTransverseSymmetric ComputeWaveInverseGram(const WaveTransverseMap& map) noexcept
{
    const float64 determinant = map.XX * map.YY - map.XY * map.YX;
    const float64 scale = 1 / (determinant * determinant);
    return
    {
        .XX = (map.YY * map.YY + map.XY * map.XY) * scale,
        .XY = -(map.YY * map.YX + map.XY * map.XX) * scale,
        .YY = (map.YX * map.YX + map.XX * map.XX) * scale,
    };
}
WaveTransverseSymmetric AddWaveSymmetric(const WaveTransverseSymmetric& first,
                                         const WaveTransverseSymmetric& second) noexcept
{
    return { .XX = first.XX + second.XX, .XY = first.XY + second.XY, .YY = first.YY + second.YY };
}
WaveTransverseSymmetric ScaleWaveSymmetric(const WaveTransverseSymmetric& value, float64 scale) noexcept
{
    return { .XX = value.XX * scale, .XY = value.XY * scale, .YY = value.YY * scale };
}
/// value + shift I.
WaveTransverseSymmetric ShiftWaveSymmetric(const WaveTransverseSymmetric& value, float64 shift) noexcept
{
    return { .XX = value.XX + shift, .XY = value.XY, .YY = value.YY + shift };
}
float64 ComputeWaveDeterminant(const WaveTransverseSymmetric& value) noexcept
{
    return value.XX * value.YY - value.XY * value.XY;
}
WaveTransverseSymmetric InvertWaveSymmetric(const WaveTransverseSymmetric& value) noexcept
{
    const float64 scale = 1 / ComputeWaveDeterminant(value);
    return { .XX = value.YY * scale, .XY = -value.XY * scale, .YY = value.XX * scale };
}
/// The anamorphic map of the interface event between two legs, in the incident leg's carried coordinates (axis
/// axisXWorld, handedness): I + (m - 1) t t^T, with t the plane of incidence's transverse direction. Returns false,
/// for the identity, at a reflection, between equal indices and at normal incidence.
bool TryMakeWaveInterfaceMap(const WaveConnectionLeg& incident,
                             const WaveConnectionLeg& outgoing,
                             math::Vector3d axisXWorld,
                             float64 handedness,
                             WaveTransverseMap& outMap) noexcept
{
    if (outgoing.IsReflectedEntry == true || incident.RefractiveIndex == outgoing.RefractiveIndex)
    {
        return false;
    }
    const math::Vector3d rotationWorld = math::Cross(incident.DirectionWorld, outgoing.DirectionWorld);
    if (math::Dot(rotationWorld, rotationWorld) <= 0)
    {
        return false;
    }
    // Snell's law in vector form: n1 d1 - n2 d2 lies along the interface normal.
    const math::Vector3d normalWorld =
        incident.DirectionWorld * incident.RefractiveIndex - outgoing.DirectionWorld * outgoing.RefractiveIndex;
    const float64 normalLength = math::Sqrt(math::Dot(normalWorld, normalWorld));
    if (normalLength <= 0 || math::IsFinite(normalLength) == false)
    {
        return false;
    }
    const math::Vector3d unitNormalWorld = normalWorld * (1 / normalLength);
    const float64 incidentCosine = math::Abs(math::Dot(incident.DirectionWorld, unitNormalWorld));
    const float64 outgoingCosine = math::Abs(math::Dot(outgoing.DirectionWorld, unitNormalWorld));
    const math::Vector3d tangentialWorld =
        unitNormalWorld - incident.DirectionWorld * math::Dot(unitNormalWorld, incident.DirectionWorld);
    const float64 tangentialLength = math::Sqrt(math::Dot(tangentialWorld, tangentialWorld));
    if (incidentCosine <= 0 || tangentialLength <= 0 || math::IsFinite(tangentialLength) == false)
    {
        return false;
    }
    const float64 magnification = outgoingCosine / incidentCosine;
    const math::Vector3d axisYWorld = math::Cross(incident.DirectionWorld, axisXWorld);
    const float64 tangentX = math::Dot(tangentialWorld, axisXWorld) / tangentialLength;
    const float64 tangentY = handedness * math::Dot(tangentialWorld, axisYWorld) / tangentialLength;
    const float64 stretch = magnification - 1;
    outMap =
    {
        .XX = 1 + stretch * tangentX * tangentX,
        .XY = stretch * tangentX * tangentY,
        .YX = stretch * tangentX * tangentY,
        .YY = 1 + stretch * tangentY * tangentY,
    };
    return true;
}
/// The cross-basis form (Y = Cross(DirectionWorld, AxisXWorld)) of a carried-coordinate matrix.
WaveTransverseSymmetric MakeWaveCrossBasis(const WaveTransverseSymmetric& value, float64 handedness) noexcept
{
    return { .XX = value.XX, .XY = value.XY * handedness, .YY = value.YY };
}
} // namespace
WaveTransverseSymmetric TransformWaveSymmetric(const WaveTransverseMap& map,
                                               const WaveTransverseSymmetric& value) noexcept
{
    const float64 firstX = map.XX * value.XX + map.XY * value.XY;
    const float64 firstY = map.XX * value.XY + map.XY * value.YY;
    const float64 secondX = map.YX * value.XX + map.YY * value.XY;
    const float64 secondY = map.YX * value.XY + map.YY * value.YY;
    return
    {
        .XX = firstX * map.XX + firstY * map.XY,
        .XY = firstX * map.YX + firstY * map.YY,
        .YY = secondX * map.YX + secondY * map.YY,
    };
}
WaveSymmetricAxes DecomposeWaveSymmetric(const WaveTransverseSymmetric& value) noexcept
{
    const float64 mean = (value.XX + value.YY) * 0.5;
    const float64 half = (value.XX - value.YY) * 0.5;
    const float64 radius = math::Sqrt(half * half + value.XY * value.XY);
    const float64 angle = math::Atan2(value.XY, half) * 0.5;
    return { .Larger = mean + radius, .Smaller = mean - radius, .Cosine = math::Cos(angle), .Sine = math::Sin(angle) };
}
void EnterWaveAstigmaticLeg(const WaveConnectionChain& chain,
                            const WaveConnectionFrames& frames,
                            uint32 leg,
                            WaveAstigmatism& inoutAstigmatism) noexcept
{
    WaveTransverseMap map;
    if (TryMakeWaveInterfaceMap(chain.Legs[leg - 1],
                                chain.Legs[leg],
                                frames.AxisXWorld[leg - 1],
                                frames.Handedness[leg - 1],
                                map) == false)
    {
        return;
    }
    inoutAstigmatism.SourceToLeg = MultiplyWaveMaps(map, inoutAstigmatism.SourceToLeg);
    inoutAstigmatism.IsAstigmatic = true;
}
void AdvanceWaveAstigmatism(float64 reducedLengthWorld, WaveAstigmatism& inoutAstigmatism) noexcept
{
    if (inoutAstigmatism.IsAstigmatic == false)
    {
        inoutAstigmatism.DistanceWorld.XX += reducedLengthWorld;
        inoutAstigmatism.DistanceWorld.YY += reducedLengthWorld;
        return;
    }
    inoutAstigmatism.DistanceWorld =
        AddWaveSymmetric(inoutAstigmatism.DistanceWorld,
                         ScaleWaveSymmetric(ComputeWaveInverseGram(inoutAstigmatism.SourceToLeg), reducedLengthWorld));
}
WaveTransverseSymmetric ComputeWaveAstigmaticDistance(const WaveAstigmatism& legStart,
                                                      float64 legStartReducedWorld,
                                                      float64 reducedDepthWorld) noexcept
{
    return AddWaveSymmetric(
        legStart.DistanceWorld,
        ScaleWaveSymmetric(ComputeWaveInverseGram(legStart.SourceToLeg), reducedDepthWorld - legStartReducedWorld));
}
WaveAstigmatism MeasureWaveAstigmatism(const WaveConnectionChain& chain, const WaveConnectionFrames& frames) noexcept
{
    WaveAstigmatism astigmatism;
    for (uint32 leg = 0; leg < chain.LegCount; ++leg)
    {
        if (leg > 0)
        {
            EnterWaveAstigmaticLeg(chain, frames, leg, astigmatism);
        }
        AdvanceWaveAstigmatism(chain.Legs[leg].LengthWorld / chain.Legs[leg].RefractiveIndex, astigmatism);
    }
    return astigmatism;
}
WaveLegAstigmatism MakeWaveLegAstigmatism(const WaveAstigmatism& legStart,
                                          const WaveAstigmatism& total,
                                          const WaveConnectionLeg& leg,
                                          float64 handedness,
                                          const WaveLegDepths& depths) noexcept
{
    if (total.IsAstigmatic == false)
    {
        return {};
    }
    // In the leg's carried coordinates the source's apparent-depth matrix is M D(s) M^T, which grows by the identity
    // per reduced metre, and the receiver's is M (D(L) - D(s)) M^T. Virtual depths are n times reduced ones.
    const WaveTransverseSymmetric sourceDepth =
        MakeWaveCrossBasis(TransformWaveSymmetric(legStart.SourceToLeg, legStart.DistanceWorld), handedness);
    const WaveTransverseSymmetric totalDepth =
        MakeWaveCrossBasis(TransformWaveSymmetric(legStart.SourceToLeg, total.DistanceWorld), handedness);
    const WaveTransverseSymmetric source =
        ScaleWaveSymmetric(ShiftWaveSymmetric(sourceDepth, -depths.StartReducedWorld), leg.RefractiveIndex);
    const WaveTransverseSymmetric receiver = AddWaveSymmetric(
        ScaleWaveSymmetric(ShiftWaveSymmetric(totalDepth, -depths.DistanceReducedWorld), leg.RefractiveIndex),
        ScaleWaveSymmetric(source, -1));
    return { .SourceWorld = source, .ReceiverWorld = receiver, .IsAstigmatic = true };
}
namespace
{
/// An ellipse x^T E^-1 x <= 1 enclosing the Minkowski sum of the ellipses of `first` and `second`: with c the ratio of
/// their root-mean-square radii, (1 + c) first + (1 + 1 / c) second, by the Cauchy-Schwarz inequality
/// (h1 + h2)^2 <= (1 + c) h1^2 + (1 + 1 / c) h2^2 on their support functions. Exact when both are circles.
WaveTransverseSymmetric EncloseWaveEllipseSum(const WaveTransverseSymmetric& first,
                                              const WaveTransverseSymmetric& second) noexcept
{
    const float64 firstTrace = first.XX + first.YY;
    const float64 secondTrace = second.XX + second.YY;
    if (secondTrace <= 0)
    {
        return first;
    }
    const float64 ratio = math::Sqrt(secondTrace / firstTrace);
    return AddWaveSymmetric(ScaleWaveSymmetric(first, 1 + ratio), ScaleWaveSymmetric(second, 1 + 1 / ratio));
}
} // namespace
math::EllipticalCone MakeWaveAstigmaticLegEnvelopeCone(const WaveConnectionLeg& leg,
                                                       math::Vector3d axisXWorld,
                                                       const WaveLegAstigmatism& astigmatism,
                                                       const WaveLegDepths& depths,
                                                       float64 wavenumberWorld,
                                                       bool isDistantSource) noexcept
{
    // Virtual (apparent) depths in the leg's medium: n times reduced ones, at wavenumber n k. The mode's waist matrix
    // is Sigma = W / (n k), with W the waist's virtual-depth matrix V I + Source + Receiver (D(L) in the leg's frame).
    const float64 refractiveIndex = leg.RefractiveIndex;
    const float64 virtualDistanceWorld = refractiveIndex * depths.DistanceReducedWorld;
    const float64 virtualWavenumber = refractiveIndex * wavenumberWorld;
    const WaveTransverseSymmetric waist =
        ShiftWaveSymmetric(AddWaveSymmetric(astigmatism.SourceWorld, astigmatism.ReceiverWorld), virtualDistanceWorld);
    constexpr float64 DEVIATIONS_SQUARED =
        static_cast<float64>(LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS * LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS);
    const WaveTransverseSymmetric footprint = ScaleWaveSymmetric(waist, DEVIATIONS_SQUARED / virtualWavenumber);
    const float64 startWorld = refractiveIndex * depths.StartReducedWorld;
    const float64 endWorld = startWorld + leg.LengthWorld;
    // The envelope at virtual depth z: D (sqrt(v^T Sigma v) + |Sigma^-1/2 B(z) v| / (n k)) on each direction v, with
    // B(z) = z I + Source the source's apparent-depth matrix, as MakeWaveEnvelope's 3 w0 (1 + z / L). A distant
    // source's waist lies at the receiver, where its mode is narrowest; the mode is everywhere inside sqrt(2) times its
    // waist ellipse, so the envelope is that cylinder, MakeWaveEnvelope's 3 sqrt(2) w0.
    const auto bound = [&](float64 depthWorld) noexcept {
        if (isDistantSource == true)
        {
            return ScaleWaveSymmetric(footprint, 2);
        }
        const WaveTransverseSymmetric spread = ShiftWaveSymmetric(astigmatism.SourceWorld, depthWorld);
        const WaveTransverseMap spreadMap{ .XX = spread.XX, .XY = spread.XY, .YX = spread.XY, .YY = spread.YY };
        const WaveTransverseSymmetric growth =
            ScaleWaveSymmetric(TransformWaveSymmetric(spreadMap, InvertWaveSymmetric(waist)),
                               DEVIATIONS_SQUARED / virtualWavenumber);
        return EncloseWaveEllipseSum(footprint, growth);
    };
    // The bound's support grows convexly with depth (the norm of an affine function), so a cone of fixed shape that
    // encloses both ends of the leg encloses the leg. Its shape is the far end's ellipse, scaled to hold the near end.
    const WaveTransverseSymmetric farEllipse = bound(endWorld);
    const WaveTransverseSymmetric nearEllipse = bound(startWorld);
    const float64 farDeterminant = ComputeWaveDeterminant(farEllipse);
    const float64 mixed =
        farEllipse.XX * nearEllipse.YY + farEllipse.YY * nearEllipse.XX - 2 * farEllipse.XY * nearEllipse.XY;
    const float64 discriminant =
        math::Max(0.0, mixed * mixed - 4 * farDeterminant * ComputeWaveDeterminant(nearEllipse));
    const float64 nearScale = math::Sqrt((mixed + math::Sqrt(discriminant)) / (2 * farDeterminant));
    const WaveSymmetricAxes axes = DecomposeWaveSymmetric(farEllipse);
    const float64 majorWorld = math::Sqrt(axes.Larger);
    const math::Vector3d axisYWorld = math::Cross(leg.DirectionWorld, axisXWorld);
    math::EllipticalCone cone;
    cone.OriginWorld = leg.BeginWorld;
    cone.DirectionWorld = leg.DirectionWorld;
    cone.AxisXWorld = axisXWorld * axes.Cosine + axisYWorld * axes.Sine;
    cone.RadiusWorld = majorWorld * nearScale;
    cone.Slope = nearScale < 1 ? majorWorld * (1 - nearScale) / leg.LengthWorld : 0.0;
    cone.MinorToMajor = math::Min(
        1.0,
        math::Max(LUDUS_WAVE_CONNECTION_MIN_MINOR_TO_MAJOR, math::Sqrt(math::Max(0.0, axes.Smaller / axes.Larger))));
    return cone;
}
bool TryAppendWaveConnectionLeg(WaveConnectionChain& inoutChain,
                                math::Vector3d beginWorld,
                                math::Vector3d endWorld,
                                float64 refractiveIndex,
                                bool isReflectedEntry) noexcept
{
    const math::Vector3d deltaWorld = endWorld - beginWorld;
    const float64 lengthWorld = math::Sqrt(math::Dot(deltaWorld, deltaWorld));
    if (inoutChain.LegCount >= WAVE_MAX_CONNECTION_LEGS || math::IsFinite(beginWorld) == false ||
        math::IsFinite(endWorld) == false || math::IsFinite(lengthWorld) == false || lengthWorld <= 0 ||
        math::IsFinite(refractiveIndex) == false || refractiveIndex <= 0)
    {
        return false;
    }
    inoutChain.Legs[inoutChain.LegCount++] =
    {
        .BeginWorld = beginWorld,
        .EndWorld = endWorld,
        .DirectionWorld = deltaWorld * (1 / lengthWorld),
        .LengthWorld = lengthWorld,
        .RefractiveIndex = refractiveIndex,
        .IsReflectedEntry = isReflectedEntry,
    };
    return true;
}
bool TryMakeWaveConnectionFrames(const WaveConnectionChain& chain, WaveConnectionFrames& outFrames) noexcept
{
    if (chain.LegCount == 0 || chain.LegCount > WAVE_MAX_CONNECTION_LEGS)
    {
        return false;
    }
    WaveConnectionFrames frames;
    const math::Vector3d firstWorld = chain.Legs[0].DirectionWorld;
    const math::Vector3d helperWorld =
        math::Abs(firstWorld.Y) < FRAME_HELPER_COSINE ? math::Vector3d{0, 1, 0} : math::Vector3d{1, 0, 0};
    const math::Vector3d crossWorld = math::Cross(helperWorld, firstWorld);
    frames.AxisXWorld[0] = crossWorld * (1 / math::Sqrt(math::Dot(crossWorld, crossWorld)));
    frames.Handedness[0] = 1;
    for (uint32 leg = 1; leg < chain.LegCount; ++leg)
    {
        const math::Vector3d incidentWorld = chain.Legs[leg - 1].DirectionWorld;
        const math::Vector3d outgoingWorld = chain.Legs[leg].DirectionWorld;
        math::Vector3d axisWorld = frames.AxisXWorld[leg - 1];
        frames.Handedness[leg] = frames.Handedness[leg - 1];
        if (chain.Legs[leg].IsReflectedEntry == true)
        {
            // A mirror reflection maps the incident direction to the outgoing one with the Householder transform of
            // the interface normal, which lies along their difference; it reverses the transverse handedness.
            const math::Vector3d normalWorld = incidentWorld - outgoingWorld;
            const float64 normalLength = math::Sqrt(math::Dot(normalWorld, normalWorld));
            if (normalLength <= 0 || math::IsFinite(normalLength) == false)
            {
                return false;
            }
            const math::Vector3d unitNormalWorld = normalWorld * (1 / normalLength);
            axisWorld = axisWorld - unitNormalWorld * (2 * math::Dot(axisWorld, unitNormalWorld));
            frames.Handedness[leg] = -frames.Handedness[leg];
        }
        else
        {
            const float64 cosine = math::Dot(incidentWorld, outgoingWorld);
            const math::Vector3d rotationWorld = math::Cross(incidentWorld, outgoingWorld);
            const float64 sine = math::Sqrt(math::Dot(rotationWorld, rotationWorld));
            if (cosine <= 0 || math::IsFinite(cosine) == false || math::IsFinite(sine) == false)
            {
                return false;
            }
            if (sine > 0)
            {
                // Rodrigues' rotation about the normal of the plane of incidence, by the refraction angle.
                const math::Vector3d unitAxisWorld = rotationWorld * (1 / sine);
                axisWorld = axisWorld * cosine + math::Cross(unitAxisWorld, axisWorld) * sine +
                            unitAxisWorld * (math::Dot(unitAxisWorld, axisWorld) * (1 - cosine));
            }
        }
        // Remove the rounding left by offset endpoints, so the frame stays transverse to the traced leg.
        axisWorld = axisWorld - outgoingWorld * math::Dot(axisWorld, outgoingWorld);
        const float64 axisLength = math::Sqrt(math::Dot(axisWorld, axisWorld));
        if (axisLength <= 0 || math::IsFinite(axisLength) == false)
        {
            return false;
        }
        frames.AxisXWorld[leg] = axisWorld * (1 / axisLength);
    }
    outFrames = frames;
    return true;
}
void BeginWaveRelay(ReferenceOpticalRelay& outRelay, math::Vector3 originWorld) noexcept
{
    outRelay = {};
    outRelay.OriginsWorld[0] = originWorld;
    outRelay.SegmentCount = 1;
}
void AppendWaveRelayEvent(ReferenceOpticalRelay& inoutRelay,
                          bool isSolid,
                          float32 eta,
                          bool isViewerInside,
                          bool isReflected,
                          math::Vector3 nextOriginWorld) noexcept
{
    if (inoutRelay.SegmentCount == 0 || inoutRelay.SegmentCount >= WAVE_MAX_CONNECTION_LEGS)
    {
        inoutRelay.HasConflict = true;
        return;
    }
    const float32 incomingIndex = isSolid == true && isViewerInside == true ? eta : 1;
    const bool isOutgoingInside = isReflected == true ? isViewerInside : isViewerInside == false;
    const float32 outgoingIndex = isSolid == true && isOutgoingInside == true ? eta : 1;
    const uint32 segment = inoutRelay.SegmentCount - 1;
    if (inoutRelay.RefractiveIndices[segment] != 0 && inoutRelay.RefractiveIndices[segment] != incomingIndex)
    {
        inoutRelay.HasConflict = true;
    }
    inoutRelay.RefractiveIndices[segment] = incomingIndex;
    inoutRelay.IsReflected[segment] = isReflected;
    inoutRelay.OriginsWorld[segment + 1] = nextOriginWorld;
    inoutRelay.RefractiveIndices[segment + 1] = outgoingIndex;
    ++inoutRelay.SegmentCount;
}
namespace
{
bool TryMakeRelayChainFrom(const ReferenceOpticalRelay& relay,
                           math::Vector3d sourceWorld,
                           WaveConnectionChain& outChain) noexcept
{
    if (relay.HasConflict == true || relay.SegmentCount < 2 || relay.SegmentCount > WAVE_MAX_CONNECTION_LEGS)
    {
        return false;
    }
    // Light order: the emitter, then the glass events from the last to the first, then the receiver.
    WaveConnectionChain chain;
    math::Vector3d beginWorld = sourceWorld;
    for (uint32 leg = 0; leg < relay.SegmentCount; ++leg)
    {
        const uint32 segment = relay.SegmentCount - 1 - leg;
        const math::Vector3d endWorld = WidenVector(relay.OriginsWorld[segment]);
        if (TryAppendWaveConnectionLeg(chain,
                                       beginWorld,
                                       endWorld,
                                       static_cast<float64>(relay.RefractiveIndices[segment]),
                                       leg > 0 && relay.IsReflected[segment] == true) == false)
        {
            return false;
        }
        beginWorld = endWorld;
    }
    outChain = chain;
    return true;
}
float64 MeasureLargestCoordinate(math::Vector3d positionWorld) noexcept
{
    return math::Max(math::Abs(positionWorld.X), math::Max(math::Abs(positionWorld.Y), math::Abs(positionWorld.Z)));
}
} // namespace
bool TryMakeWaveRelayChain(const ReferenceOpticalRelay& relay,
                           math::Vector3 sourceWorld,
                           WaveConnectionChain& outChain) noexcept
{
    return TryMakeRelayChainFrom(relay, WidenVector(sourceWorld), outChain);
}
bool TryMakeDistantWaveSourceDistance(const ReferenceSceneData& scene,
                                      math::Vector3d originWorld,
                                      math::Vector3d towardLightWorld,
                                      float64 wavelengthWorld,
                                      float64& outDistanceWorld) noexcept
{
    const float64 minimumWorld = LUDUS_WAVE_DISTANT_SOURCE_MIN_WAVELENGTHS * wavelengthWorld;
    if (scene.Nodes.IsEmpty() == true)
    {
        outDistanceWorld = minimumWorld;
        return math::IsFinite(minimumWorld);
    }
    const math::Vector3d lowerWorld = WidenVector(scene.Nodes[0].Bounds.Min);
    const math::Vector3d upperWorld = WidenVector(scene.Nodes[0].Bounds.Max);
    const math::Vector3d centreWorld = (lowerWorld + upperWorld) * 0.5;
    const math::Vector3d halfExtentWorld = upperWorld - centreWorld;
    const float64 radiusWorld = math::Sqrt(math::Dot(halfExtentWorld, halfExtentWorld));
    if (math::IsFinite(centreWorld) == false || math::IsFinite(radiusWorld) == false)
    {
        return false;
    }
    // The tangent plane of the bounding sphere across the light's direction: every triangle lies beyond it.
    const float64 sphereDepthWorld =
        math::Max(0.0, math::Dot(centreWorld - originWorld, towardLightWorld) + radiusWorld);
    // The chain's endpoint escape (EvaluateWaveChainConnection) for a coordinate scale bounded by the receiver's
    // largest coordinate plus the plane's depth.
    const float64 escapeWorld = math::Max(LUDUS_WAVE_CONNECTION_BALLISTIC_WAVELENGTHS * wavelengthWorld,
                                          LUDUS_WAVE_CONNECTION_ENDPOINT_ROUNDOFF_SCALE *
                                              (MeasureLargestCoordinate(originWorld) + sphereDepthWorld));
    const float64 distanceWorld =
        math::Max(minimumWorld, sphereDepthWorld + LUDUS_WAVE_DISTANT_SOURCE_MARGIN_ESCAPES * escapeWorld);
    if (math::IsFinite(distanceWorld) == false)
    {
        return false;
    }
    outDistanceWorld = distanceWorld;
    return true;
}
bool TryMakeDistantWaveConnectionChain(const ReferenceSceneData& scene,
                                       math::Vector3d receiverWorld,
                                       math::Vector3d towardLightWorld,
                                       float64 wavelengthWorld,
                                       WaveConnectionChain& outChain) noexcept
{
    float64 distanceWorld = 0;
    if (math::IsFinite(towardLightWorld) == false ||
        TryMakeDistantWaveSourceDistance(scene, receiverWorld, towardLightWorld, wavelengthWorld, distanceWorld) ==
            false)
    {
        return false;
    }
    const math::Vector3d sourceWorld = receiverWorld + towardLightWorld * distanceWorld;
    if (math::IsFinite(sourceWorld) == false)
    {
        return false;
    }
    WaveConnectionChain chain =
        MakeStraightWaveConnectionChain(sourceWorld, receiverWorld, -towardLightWorld, distanceWorld);
    chain.IsDistantSource = true;
    outChain = chain;
    return true;
}
bool TryMakeDistantWaveRelayChain(const ReferenceSceneData& scene,
                                  const ReferenceOpticalRelay& relay,
                                  math::Vector3d towardLightWorld,
                                  float64 wavelengthWorld,
                                  WaveConnectionChain& outChain) noexcept
{
    if (relay.SegmentCount < 2 || relay.SegmentCount > WAVE_MAX_CONNECTION_LEGS)
    {
        return false;
    }
    const math::Vector3d lastEventWorld = WidenVector(relay.OriginsWorld[relay.SegmentCount - 1]);
    float64 distanceWorld = 0;
    if (math::IsFinite(towardLightWorld) == false ||
        TryMakeDistantWaveSourceDistance(scene, lastEventWorld, towardLightWorld, wavelengthWorld, distanceWorld) ==
            false)
    {
        return false;
    }
    const math::Vector3d sourceWorld = lastEventWorld + towardLightWorld * distanceWorld;
    WaveConnectionChain chain;
    if (math::IsFinite(sourceWorld) == false || TryMakeRelayChainFrom(relay, sourceWorld, chain) == false)
    {
        return false;
    }
    chain.IsDistantSource = true;
    outChain = chain;
    return true;
}
// Thanks to Edward Collett and Emil Wolf, "Is complete spatial coherence necessary for the generation of highly
// directional light beams?", Optics Letters 2(2), 27-29 (1978), https://doi.org/10.1364/OL.2.000027 , for the Gaussian
// Schell-model source: a degree of coherence exp(-d^2 / (2 l^2)) between points d apart. A statistically homogeneous
// field of that degree of coherence is an incoherent superposition of plane waves whose transverse wavenumbers are
// normal with standard deviation 1 / l, which free propagation preserves; its intensity behind any screen is the
// average of the coherent intensities of those plane waves. A distant source's connection therefore draws one such
// direction per evaluation; the derivation and the choice to hold the angular spread fixed across wavelengths are
// original (render-graph-authoring.md, "Distant and environment emission"). Thanks to G. E. P. Box and Mervin E.
// Muller, "A Note on the Generation of Random Normal Deviates", The Annals of Mathematical Statistics 29(2), 610-611
// (1958), https://doi.org/10.1214/aoms/1177706645 , for the normal deviates.
float64 ComputeDistantCoherenceDeviation(float64 coherenceWidthWorld, float64 referenceWavelengthWorld) noexcept
{
    return coherenceWidthWorld > 0 ? referenceWavelengthWorld / (2 * math::kPi * coherenceWidthWorld) : 0.0;
}
math::Vector3d SampleDistantCoherenceDirection(math::Vector3d towardLightWorld,
                                               float64 deviationRadians,
                                               DistantCoherenceDraws draws) noexcept
{
    if (deviationRadians <= 0)
    {
        return towardLightWorld;
    }
    const math::Vector3d helperWorld =
        math::Abs(towardLightWorld.Y) < FRAME_HELPER_COSINE ? math::Vector3d{0, 1, 0} : math::Vector3d{1, 0, 0};
    const math::Vector3d crossWorld = math::Cross(helperWorld, towardLightWorld);
    const math::Vector3d axisXWorld = crossWorld * (1 / math::Sqrt(math::Dot(crossWorld, crossWorld)));
    const math::Vector3d axisYWorld = math::Cross(towardLightWorld, axisXWorld);
    const float64 radius = deviationRadians * math::Sqrt(-2 * math::Log(1 - draws.First));
    const float64 angle = 2 * math::kPi * draws.Second;
    const math::Vector3d tiltedWorld =
        towardLightWorld + axisXWorld * (radius * math::Cos(angle)) + axisYWorld * (radius * math::Sin(angle));
    return tiltedWorld * (1 / math::Sqrt(math::Dot(tiltedWorld, tiltedWorld)));
}
rhi::RasterStatus EvaluateWaveChainConnection(const ReferenceSceneData& scene,
                                              const WaveConnectionChain& chain,
                                              float64 wavelengthWorld,
                                              WaveField& outField) noexcept
{
    if (chain.LegCount == 0 || chain.LegCount > WAVE_MAX_CONNECTION_LEGS || math::IsFinite(wavelengthWorld) == false ||
        wavelengthWorld < MIN_WAVELENGTH_WORLD)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    // Paraxially, a leg of geometric length l in a medium of index n propagates as l / n in vacuum at the vacuum
    // wavelength: the reduced distance. Reflections and normal incidence keep transverse coordinates, so one Gaussian
    // mode spans the chain; oblique refraction makes that mode astigmatic (WaveAstigmatism).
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
    const WaveEnvelope envelope = MakeWaveEnvelope(mode);
    // The beam at reduced depth z from the chain's start is the Gaussian of parameter Sigma^2 + i (z - waist) / k.
    const float64 waistDepthWorld = GetWaveWaistDepth(mode);
    // The periodic lattice holds the mode where it is widest, at the receiver (a distant source's, on its source
    // plane): the same number of amplitude radii, w(L) = sqrt(2) * w0. Its window is narrower than the envelope cone
    // there; geometry outside it is not sampled.
    const float64 halfWidthWorld =
        LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS * math::Sqrt(2.0) * math::Sqrt(sigmaWorldSquared);
    const float64 coordinateScaleWorld = math::Max(geometricLengthWorld, coordinateMagnitudeWorld);
    const float64 endpointEscapeWorld = math::Max(LUDUS_WAVE_CONNECTION_BALLISTIC_WAVELENGTHS * wavelengthWorld,
                                                  LUDUS_WAVE_CONNECTION_ENDPOINT_ROUNDOFF_SCALE * coordinateScaleWorld);
    if (2 * endpointEscapeWorld >= distanceWorld)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    // An astigmatic chain's lattice keeps the first leg's coordinates, with a half width per axis that holds three
    // amplitude radii of the mode where it is widest: the bounding box of sqrt(2) times its waist ellipse, Sigma0 =
    // D(L) / k (the beam stays inside it, Re(Q^-1)^-1 <= 2 Sigma0 at every depth). A stigmatic chain keeps the square
    // lattice of the scalar mode, which this box reduces to.
    const WaveAstigmatism total = MeasureWaveAstigmatism(chain, frames);
    const bool isAstigmatic = total.IsAstigmatic;
    const WaveTransverseSymmetric& waistLatticeWorld = total.DistanceWorld;
    float64 halfWidthYWorld = halfWidthWorld;
    float64 halfWidthXWorld = halfWidthWorld;
    if (isAstigmatic == true)
    {
        halfWidthXWorld =
            LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS * math::Sqrt(2.0) * math::Sqrt(waistLatticeWorld.XX / wavenumber);
        halfWidthYWorld =
            LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS * math::Sqrt(2.0) * math::Sqrt(waistLatticeWorld.YY / wavenumber);
    }
    WaveAstigmatism walker;
    WaveTransverseSymmetric fieldDistanceLatticeWorld{};
    WaveGrid grid;
    bool hasField = false;
    float64 fieldDistanceWorld = 0;
    // Reduced distance from the source to the start of the current leg.
    float64 legStartWorld = 0;
    uint32 interaction = 0;
    for (uint32 index = 0; index < chain.LegCount; ++index)
    {
        const WaveConnectionLeg& leg = chain.Legs[index];
        const float64 handedness = frames.Handedness[index];
        const float64 legStartReducedWorld = legStartWorld;
        legStartWorld += leg.LengthWorld / leg.RefractiveIndex;
        if (index > 0)
        {
            EnterWaveAstigmaticLeg(chain, frames, index, walker);
        }
        const WaveAstigmatism legStart = walker;
        AdvanceWaveAstigmatism(leg.LengthWorld / leg.RefractiveIndex, walker);
        if (2 * endpointEscapeWorld >= leg.LengthWorld)
        {
            // Inside both endpoint escapes: no interaction region is resolvable on this leg.
            continue;
        }
        // The envelope cone encloses the propagated Gaussian along this leg (MakeWaveEnvelope).
        const WaveLegDepths depths{ .StartReducedWorld = legStartReducedWorld, .DistanceReducedWorld = distanceWorld };
        math::EllipticalCone cone =
            isAstigmatic == true
                ? MakeWaveAstigmaticLegEnvelopeCone(leg,
                                                    frames.AxisXWorld[index],
                                                    MakeWaveLegAstigmatism(legStart, total, leg, handedness, depths),
                                                    depths,
                                                    wavenumber,
                                                    chain.IsDistantSource)
                : MakeWaveLegEnvelopeCone(envelope, leg, frames.AxisXWorld[index], legStartReducedWorld);
        cone.NearWorld = endpointEscapeWorld;
        cone.FarWorld = leg.LengthWorld - cone.NearWorld;
        WaveOriginEscape escapeResult;
        rhi::RasterStatus escapeStatus = EscapeWaveOrigin(scene, cone, wavelengthWorld, true, escapeResult);
        const float64 sourceEscapeWorld = escapeResult.DistanceWorld;
        if (escapeStatus != rhi::RasterStatus::Ready)
        {
            return escapeStatus;
        }
        if (escapeResult.IsBlocked == true)
        {
            outField = {};
            return rhi::RasterStatus::Ready;
        }
        if (escapeResult.IsEntirelyBallistic == true)
        {
            continue;
        }
        // The cone narrows towards the source, so the receiver's probe uses a cylinder of the leg's far radius.
        math::EllipticalCone reverse = cone;
        reverse.OriginWorld = leg.EndWorld;
        reverse.DirectionWorld = -leg.DirectionWorld;
        reverse.RadiusWorld = cone.RadiusWorld + cone.Slope * leg.LengthWorld;
        reverse.Slope = 0;
        escapeStatus = EscapeWaveOrigin(scene, reverse, wavelengthWorld, true, escapeResult);
        const float64 receiverEscapeWorld = escapeResult.DistanceWorld;
        if (escapeStatus != rhi::RasterStatus::Ready)
        {
            return escapeStatus;
        }
        if (escapeResult.IsBlocked == true)
        {
            outField = {};
            return rhi::RasterStatus::Ready;
        }
        if (escapeResult.IsEntirelyBallistic == true)
        {
            continue;
        }
        cone.NearWorld = sourceEscapeWorld;
        cone.FarWorld = math::Max(cone.NearWorld, leg.LengthWorld - receiverEscapeWorld);
        for (; interaction < LUDUS_WAVE_CONNECTION_REGIONS; ++interaction)
        {
            WaveInteractionRegion region;
            const rhi::RasterStatus status = cone.NearWorld < cone.FarWorld
                                                 ? FindWaveInteractionRegion(scene, cone, region)
                                                 : rhi::RasterStatus::Ready;
            if (status != rhi::RasterStatus::Ready)
            {
                return status;
            }
            if (region.TriangleCount == 0)
            {
                break;
            }
            // Coverage is projected in the leg's frame; an elliptical cone's major axis need not be its first axis.
            region.Frustum.AxisXWorld = frames.AxisXWorld[index];
            float64 screenDistanceWorld = region.Frustum.NearWorld * 0.5 + region.Frustum.FarWorld * 0.5;
            if (chain.LegCount > 1)
            {
                // A relay projects each region onto the midpoint of its slab in reduced depth, as the unfolded
                // straight connection would: twice the envelope radius at the nearest intersection, clipped at the
                // chain's far end rather than at the end of the leg.
                const float64 nearReducedWorld = legStartReducedWorld + region.Frustum.NearWorld / leg.RefractiveIndex;
                const float64 nearRadiusWorld = isAstigmatic == true
                                                    ? cone.RadiusWorld + cone.Slope * region.Frustum.NearWorld
                                                    : ComputeWaveEnvelopeRadius(envelope, nearReducedWorld);
                const float64 farReducedWorld =
                    math::Max(nearReducedWorld,
                              math::Min(distanceWorld - endpointEscapeWorld, nearReducedWorld + 2 * nearRadiusWorld));
                screenDistanceWorld = nearReducedWorld * 0.5 + farReducedWorld * 0.5;
            }
            // The screen's matrix reduced distance D(s), and the beam there, in lattice coordinates.
            const WaveTransverseSymmetric screenLatticeWorld =
                isAstigmatic == true
                    ? ComputeWaveAstigmaticDistance(legStart, legStartReducedWorld, screenDistanceWorld)
                    : WaveTransverseSymmetric{};
            AstigmaticGaussian astigmaticBeam;
            if (isAstigmatic == true && hasField == false)
            {
                const WaveTransverseSymmetric depthWorld =
                    chain.IsDistantSource == true
                        ? AddWaveSymmetric(screenLatticeWorld, ScaleWaveSymmetric(waistLatticeWorld, -1))
                        : screenLatticeWorld;
                astigmaticBeam = MakeAstigmaticGaussian(waistLatticeWorld, depthWorld, wavenumber);
            }
            // The leg's carried coordinates of a lattice point: M g.
            const WaveTransverseMap& latticeToLeg = legStart.SourceToLeg;
            StaticArray<float64, CELLS> transmission;
            usize blockedCount = 0;
            for (usize y = 0; y < AXIS; ++y)
            {
                for (usize x = 0; x < AXIS; ++x)
                {
                    const float64 positionXWorld =
                        (2 * static_cast<float64>(x) / static_cast<float64>(AXIS) - 1) * halfWidthXWorld;
                    const float64 positionYWorld =
                        (2 * static_cast<float64>(y) / static_cast<float64>(AXIS) - 1) * halfWidthYWorld;
                    const usize cell = y * AXIS + x;
                    usize coveredSamples = 0;
                    const float64 cellWidthWorld = 2 * halfWidthXWorld / static_cast<float64>(AXIS);
                    const float64 cellHeightWorld = 2 * halfWidthYWorld / static_cast<float64>(AXIS);
                    for (uint32 sampleY = 0; sampleY < LUDUS_WAVE_CONNECTION_MASK_AXIS; ++sampleY)
                    {
                        for (uint32 sampleX = 0; sampleX < LUDUS_WAVE_CONNECTION_MASK_AXIS; ++sampleX)
                        {
                            const float64 offsetXWorld =
                                ((static_cast<float64>(sampleX) + 0.5) / LUDUS_WAVE_CONNECTION_MASK_AXIS - 0.5) *
                                cellWidthWorld;
                            const float64 offsetYWorld =
                                ((static_cast<float64>(sampleY) + 0.5) / LUDUS_WAVE_CONNECTION_MASK_AXIS - 0.5) *
                                cellHeightWorld;
                            float64 legXWorld = positionXWorld + offsetXWorld;
                            float64 legYWorld = positionYWorld + offsetYWorld;
                            if (isAstigmatic == true)
                            {
                                const float64 latticeXWorld = legXWorld;
                                legXWorld = latticeToLeg.XX * latticeXWorld + latticeToLeg.XY * legYWorld;
                                legYWorld = latticeToLeg.YX * latticeXWorld + latticeToLeg.YY * legYWorld;
                            }
                            // The lattice keeps the first leg's transverse coordinates; a mirrored leg's frame has
                            // the opposite handedness, so its second coordinate changes sign.
                            coveredSamples += IsProjectedPointBlocked(scene,
                                                                      region,
                                                                      {
                                                                          .X = legXWorld,
                                                                          .Y = legYWorld * handedness,
                                                                      }) == true
                                                  ? 1
                                                  : 0;
                        }
                    }
                    transmission[cell] = 1 - static_cast<float64>(coveredSamples) / static_cast<float64>(MASK_SAMPLES);
                    blockedCount += coveredSamples;
                    if (hasField == false)
                    {
                        grid[cell] =
                            isAstigmatic == true
                                ? EvaluateAstigmaticGaussian(astigmaticBeam, positionXWorld, positionYWorld)
                                : EvaluateGaussian(positionXWorld * positionXWorld + positionYWorld * positionYWorld,
                                                   {
                                                       .DistanceWorld = screenDistanceWorld - waistDepthWorld,
                                                       .SigmaWorldSquared = sigmaWorldSquared,
                                                       .Wavenumber = wavenumber,
                                                   });
                    }
                }
            }
            if (blockedCount == CELLS * MASK_SAMPLES)
            {
                outField = {};
                return rhi::RasterStatus::Ready;
            }
            if (blockedCount > 0)
            {
                if (hasField == true)
                {
                    PropagateGrid(
                        grid,
                        {
                            .DistanceWorld = screenDistanceWorld - fieldDistanceWorld,
                            .WavelengthWorld = wavelengthWorld,
                            .HalfWidthWorld = halfWidthXWorld,
                            .IsAstigmatic = isAstigmatic,
                            .DistanceMatrixWorld =
                                AddWaveSymmetric(screenLatticeWorld, ScaleWaveSymmetric(fieldDistanceLatticeWorld, -1)),
                            .HalfWidthYWorld = halfWidthYWorld,
                        });
                }
                for (usize cell = 0; cell < CELLS; ++cell)
                {
                    grid[cell].Real *= transmission[cell];
                    grid[cell].Imaginary *= transmission[cell];
                }
                hasField = true;
                fieldDistanceWorld = screenDistanceWorld;
                fieldDistanceLatticeWorld = screenLatticeWorld;
            }
            const float64 nextNearWorld = math::NextFloat64Up(region.Frustum.FarWorld);
            if (nextNearWorld > cone.FarWorld)
            {
                cone.NearWorld = cone.FarWorld;
            }
            else
            {
                cone.NearWorld = nextNearWorld;
            }
            if (cone.FarWorld - cone.NearWorld > LUDUS_WAVE_CONNECTION_BALLISTIC_WAVELENGTHS * wavelengthWorld)
            {
                math::EllipticalCone escape = cone;
                escape.OriginWorld = leg.BeginWorld + leg.DirectionWorld * cone.NearWorld;
                escape.RadiusWorld = cone.RadiusWorld + cone.Slope * cone.NearWorld;
                escape.FarWorld = cone.FarWorld - cone.NearWorld;
                escape.NearWorld = math::Min(escape.FarWorld, endpointEscapeWorld);
                const rhi::RasterStatus escaped = EscapeWaveOrigin(scene, escape, wavelengthWorld, true, escapeResult);
                const float64 escapedWorld = escapeResult.DistanceWorld;
                if (escaped != rhi::RasterStatus::Ready)
                {
                    return escaped;
                }
                if (escapeResult.IsBlocked == true)
                {
                    outField = {};
                    return rhi::RasterStatus::Ready;
                }
                cone.NearWorld = escapeResult.IsEntirelyBallistic == true
                                     ? cone.FarWorld
                                     : math::Min(cone.FarWorld, cone.NearWorld + escapedWorld);
            }
            // No remaining interval: finish this leg through the empty-region path on the next iteration.
            if (nextNearWorld > cone.FarWorld)
            {
                cone.FarWorld = cone.NearWorld;
            }
        }
        if (interaction == LUDUS_WAVE_CONNECTION_REGIONS)
        {
            return rhi::RasterStatus::Unsupported;
        }
        // The empty region that ended this leg used one step, as it does for a one-leg connection.
        ++interaction;
    }
    if (hasField == false)
    {
        outField = {1, 0};
        return rhi::RasterStatus::Ready;
    }
    PropagateGrid(grid,
                  {
                      .DistanceWorld = distanceWorld - fieldDistanceWorld,
                      .WavelengthWorld = wavelengthWorld,
                      .HalfWidthWorld = halfWidthXWorld,
                      .IsAstigmatic = isAstigmatic,
                      .DistanceMatrixWorld =
                          AddWaveSymmetric(waistLatticeWorld, ScaleWaveSymmetric(fieldDistanceLatticeWorld, -1)),
                      .HalfWidthYWorld = halfWidthYWorld,
                  });
    // The unobstructed astigmatic mode at the receiver equals the stigmatic one there, sqrt(det Sigma0 / det Q(L)):
    // 1 / (1 + i) for a finite source and 1 for a distant one, because Sigma0 = D(L) / k.
    const WaveField field = grid[(AXIS / 2) * AXIS + AXIS / 2];
    const WaveField normalization = EvaluateGaussian(0,
                                                     {
                                                         .DistanceWorld = distanceWorld - waistDepthWorld,
                                                         .SigmaWorldSquared = sigmaWorldSquared,
                                                         .Wavenumber = wavenumber,
                                                     });
    const float64 power = normalization.Real * normalization.Real + normalization.Imaginary * normalization.Imaginary;
    const WaveField result{(field.Real * normalization.Real + field.Imaginary * normalization.Imaginary) / power,
                           (field.Imaginary * normalization.Real - field.Real * normalization.Imaginary) / power};
    if (math::IsFinite(result.Real) == false || math::IsFinite(result.Imaginary) == false)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    outField = result;
    return rhi::RasterStatus::Ready;
}
WaveConnectionChain MakeStraightWaveConnectionChain(math::Vector3d sourceWorld,
                                                    math::Vector3d receiverWorld,
                                                    math::Vector3d directionWorld,
                                                    float64 distanceWorld) noexcept
{
    WaveConnectionChain chain;
    chain.Legs[0] =
    {
        .BeginWorld = sourceWorld,
        .EndWorld = receiverWorld,
        .DirectionWorld = directionWorld,
        .LengthWorld = distanceWorld,
        .RefractiveIndex = 1,
        .IsReflectedEntry = false,
    };
    chain.LegCount = 1;
    return chain;
}
rhi::RasterStatus EvaluateWaveConnectionToReceiver(const ReferenceSceneData& scene,
                                                   math::Vector3d sourceWorld,
                                                   math::Vector3d receiverWorld,
                                                   math::Vector3d directionWorld,
                                                   float64 distanceWorld,
                                                   float64 wavelengthWorld,
                                                   WaveField& outField) noexcept
{
    return EvaluateWaveChainConnection(
        scene,
        MakeStraightWaveConnectionChain(sourceWorld, receiverWorld, directionWorld, distanceWorld),
        wavelengthWorld,
        outField);
}
rhi::RasterStatus EvaluateWaveConnection(const ReferenceSceneData& scene,
                                         math::Vector3d sourceWorld,
                                         math::Vector3d directionWorld,
                                         float64 distanceWorld,
                                         float64 wavelengthWorld,
                                         WaveField& outField) noexcept
{
    return EvaluateWaveConnectionToReceiver(scene,
                                            sourceWorld,
                                            sourceWorld + directionWorld * distanceWorld,
                                            directionWorld,
                                            distanceWorld,
                                            wavelengthWorld,
                                            outField);
}
} // namespace ludus::graphics::renderer::internal
