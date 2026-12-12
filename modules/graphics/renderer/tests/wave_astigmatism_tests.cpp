#include "../src/internal/wave_fraunhofer_diffraction.h"
#include "wave_fresnel_reference.h"
#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

// Checks of the astigmatic relay mode (issue #2283; render-graph-authoring.md, "Astigmatic relays"). A tilted glass
// plate is the classical astigmatic element: oblique refraction magnifies a beam in the plane of incidence by
// m = cos(theta_t) / cos(theta_i), so a plate of geometric path l in glass adds l / (n m^2) of reduced distance in the
// plane of incidence (tangential) and l / n across it (sagittal). These references are written from that textbook
// form and from Gaussian-beam and Fresnel-Kirchhoff integrals; they share no code with the production operators:
// - the Gaussian beam behind a half plane, U / U0 = sqrt(b / 2 pi) times the integral of exp(-b x^2 / 2) over the open
//   half line, with b = 1 / (nu^T beta^-1 nu) the Schur complement across the edge of the matrix kernel
//   beta = k ((C + i Bs)^-1 - i Br^-1), Bs and Br the source's and receiver's reduced apparent-depth matrices at the
//   edge in the leg's transverse coordinates and C = Bs + Br (the lattice and Fraunhofer operators);
// - a point source's Fresnel knife edge at the distance parameter nu^T (Bs^-1 + Br^-1)^-1 nu (the UTD operator).
namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace internal = ludus::graphics::renderer::internal;
namespace rhi = ludus::graphics::rhi;
using ludus::graphics::renderer::WaveField;

constexpr float64 LATTICE_WAVELENGTH_WORLD = 0.01;
constexpr float64 EDGE_WAVELENGTH_WORLD = 0.005;
constexpr float64 GLASS_INDEX = 1.5;
/// Incidence angle on the plates, in radians, and their thickness along the normal.
constexpr float64 TILT_RADIANS = 1.0;
constexpr float64 PLATE_THICKNESS_WORLD = 1;
/// The source sits this far before the first plate, and the receiver this far behind the last.
constexpr float64 SOURCE_GAP_WORLD = 0.4;
constexpr float64 RECEIVER_GAP_WORLD = 0.8;
/// Air between the two plates of the sheared chain.
constexpr float64 PLATE_GAP_WORLD = 0.3;
/// Half extent of the knife-edge rectangles, outside every envelope.
constexpr float64 FAR_WORLD = 2;
/// Matrix composition of float64 chains to rounding.
constexpr float64 MATRIX_TOLERANCE = 1e-9;
/// Fraunhofer agreement with the Gaussian area integral, as for its straight knife edge.
constexpr float64 FRAUNHOFER_FIELD_TOLERANCE = 0.003;
/// UTD power agreement with Fresnel-Kirchhoff, relative, on the admitted Fresnel numbers, as for its straight knife
/// edge.
constexpr float64 UTD_RELATIVE_TOLERANCE = 0.015;
/// The lattice's 16 by 16 window quantizes an edge to half a cell and projects it onto its region's midpoint screen. On
/// a normal-incidence slab (a stigmatic chain) its knife-edge fields differ from the same Gaussian integral by up to
/// 0.125 at these Fresnel numbers and edge orientations, so it is held to its discretization here.
constexpr float64 LATTICE_FIELD_TOLERANCE = 0.15;
/// Where astigmatism changes the Gaussian field of some edge by more than this, the lattice's squared error summed over
/// the sweep must be smaller against the astigmatic reference than against the stigmatic one. The edges inside the
/// glass change it by 0.09-0.12, and their squared errors are 5-18 times smaller against the astigmatic reference;
/// behind the plates the change (under 0.02) is below the lattice's discretization.
constexpr float64 LATTICE_RESOLVED_CHANGE = 0.05;
/// Astigmatism must change the UTD power of some edge of each sweep by more than this.
constexpr float64 MEASURABLE_POWER_DIFFERENCE = 0.02;
/// The sheared chain's off-diagonal reduced distance must exceed this, in metres.
constexpr float64 MEASURABLE_SHEAR_WORLD = 0.02;

using ComplexValue = WaveField;
ComplexValue Multiply(ComplexValue first, ComplexValue second)
{
    return {first.Real * second.Real - first.Imaginary * second.Imaginary,
            first.Real * second.Imaginary + first.Imaginary * second.Real};
}
ComplexValue Divide(ComplexValue numerator, ComplexValue denominator)
{
    const float64 power = denominator.Real * denominator.Real + denominator.Imaginary * denominator.Imaginary;
    return {(numerator.Real * denominator.Real + numerator.Imaginary * denominator.Imaginary) / power,
            (numerator.Imaginary * denominator.Real - numerator.Real * denominator.Imaginary) / power};
}
ComplexValue Subtract(ComplexValue first, ComplexValue second)
{
    return {first.Real - second.Real, first.Imaginary - second.Imaginary};
}
float64 MeasurePower(WaveField field)
{
    return field.Real * field.Real + field.Imaginary * field.Imaginary;
}
float64 MeasureDistance(WaveField first, WaveField second)
{
    return math::Sqrt(MeasurePower(Subtract(first, second)));
}
/// A real symmetric 2x2 matrix (xx, xy, yy).
struct Symmetric final
{
    float64 XX = 0;
    float64 XY = 0;
    float64 YY = 0;
};
Symmetric Add(Symmetric first, Symmetric second)
{
    return {first.XX + second.XX, first.XY + second.XY, first.YY + second.YY};
}
Symmetric Invert(Symmetric value)
{
    const float64 determinant = value.XX * value.YY - value.XY * value.XY;
    return {value.YY / determinant, -value.XY / determinant, value.XX / determinant};
}
Symmetric MakeIsotropic(float64 value)
{
    return {value, 0, value};
}
/// A transverse unit direction (X, Y) in the first leg's coordinates.
struct PlaneTangent final
{
    float64 X = 1;
    float64 Y = 0;
};
/// One plate's glass path and its anamorphic magnification m = cos(theta_t) / cos(theta_i).
struct PlateGlass final
{
    float64 PathWorld = 0;
    float64 Magnification = 1;
};
/// The reduced distance l / n of a glass path l in a plate whose plane of incidence has transverse unit direction
/// `tangent`: l / (n m^2) tangentially, l / n sagittally.
Symmetric MakePlateDistance(PlateGlass glass, PlaneTangent tangent)
{
    const float64 tangentX = tangent.X;
    const float64 tangentY = tangent.Y;
    const float64 sagittal = glass.PathWorld / GLASS_INDEX;
    const float64 tangential = sagittal / (glass.Magnification * glass.Magnification);
    return {sagittal + (tangential - sagittal) * tangentX * tangentX,
            (tangential - sagittal) * tangentX * tangentY,
            sagittal + (tangential - sagittal) * tangentY * tangentY};
}
/// nu^T value nu for the unit normal at angle `normalAngle`.
float64 EvaluateAcross(Symmetric value, float64 normalAngle)
{
    const float64 x = math::Cos(normalAngle);
    const float64 y = math::Sin(normalAngle);
    return value.XX * x * x + 2 * value.XY * x * y + value.YY * y * y;
}
/// The edge's paraxial references at one depth: Bs and Br in a leg's transverse coordinates, reduced metres.
struct EdgeDepths final
{
    Symmetric Source{};
    Symmetric Receiver{};
};
/// A knife edge's line: the half plane nu . x >= EdgeWorld, with nu at NormalAngle in the leg's transverse basis.
struct KnifeEdgeLine final
{
    float64 NormalAngle = 0;
    float64 EdgeWorld = 0;
};
/// U / U0 of the Gaussian beam behind the half plane (beta at the edge, see the file comment).
WaveField EvaluateGaussianHalfPlane(const EdgeDepths& depths, KnifeEdgeLine line, float64 wavelength)
{
    const float64 normalAngle = line.NormalAngle;
    const float64 edgeWorld = line.EdgeWorld;
    const float64 wavenumber = 2 * math::kPi / wavelength;
    const Symmetric waist = Add(depths.Source, depths.Receiver);
    // (C + i Bs)^-1 by its adjugate.
    const ComplexValue xx{waist.XX, depths.Source.XX};
    const ComplexValue xy{waist.XY, depths.Source.XY};
    const ComplexValue yy{waist.YY, depths.Source.YY};
    const ComplexValue determinant = Subtract(Multiply(xx, yy), Multiply(xy, xy));
    const Symmetric receiverInverse = Invert(depths.Receiver);
    const ComplexValue betaXX = Subtract(Divide(yy, determinant), {0, receiverInverse.XX});
    const ComplexValue betaXY = Subtract(Divide({-xy.Real, -xy.Imaginary}, determinant), {0, receiverInverse.XY});
    const ComplexValue betaYY = Subtract(Divide(xx, determinant), {0, receiverInverse.YY});
    // b = 1 / (nu^T beta^-1 nu) = det(beta) / (t^T beta t), t the edge's tangent.
    const float64 tangentX = -math::Sin(normalAngle);
    const float64 tangentY = math::Cos(normalAngle);
    const ComplexValue betaDeterminant = Subtract(Multiply(betaXX, betaYY), Multiply(betaXY, betaXY));
    const ComplexValue along{betaXX.Real * tangentX * tangentX + 2 * betaXY.Real * tangentX * tangentY +
                                 betaYY.Real * tangentY * tangentY,
                             betaXX.Imaginary * tangentX * tangentX + 2 * betaXY.Imaginary * tangentX * tangentY +
                                 betaYY.Imaginary * tangentY * tangentY};
    const ComplexValue across = Divide(betaDeterminant, along);
    const ComplexValue b{across.Real * wavenumber, across.Imaginary * wavenumber};
    // sqrt(b / 2 pi) times the integral of exp(-b x^2 / 2) over x < edge, by Simpson quadrature where it is resolvable.
    constexpr usize INTERVALS = 20000;
    constexpr float64 TAIL_EXPONENT = 30;
    const float64 low = -math::Sqrt(2 * TAIL_EXPONENT / b.Real);
    if (edgeWorld <= low)
    {
        return {};
    }
    const float64 step = (edgeWorld - low) / static_cast<float64>(INTERVALS);
    ComplexValue sum{};
    for (usize index = 0; index <= INTERVALS; ++index)
    {
        const float64 x = low + static_cast<float64>(index) * step;
        const float64 weight = index == 0 || index == INTERVALS ? 1 : (index % 2 == 1 ? 4 : 2);
        const float64 magnitude = math::Exp(-b.Real * x * x * 0.5);
        const float64 phase = -b.Imaginary * x * x * 0.5;
        sum.Real += weight * magnitude * math::Cos(phase);
        sum.Imaginary += weight * magnitude * math::Sin(phase);
    }
    const ComplexValue integral{sum.Real * step / 3, sum.Imaginary * step / 3};
    const float64 magnitude = math::Sqrt(math::Sqrt(b.Real * b.Real + b.Imaginary * b.Imaginary) / (2 * math::kPi));
    const float64 angle = math::Atan2(b.Imaginary, b.Real) * 0.5;
    return Multiply({magnitude * math::Cos(angle), magnitude * math::Sin(angle)}, integral);
}
/// Fresnel number per metre of edge offset for a point source at the distance parameter across the edge.
float64 ComputeFresnelScale(const EdgeDepths& depths, float64 normalAngle)
{
    const float64 parameterWorld =
        EvaluateAcross(Invert(Add(Invert(depths.Source), Invert(depths.Receiver))), normalAngle);
    return math::Sqrt(2 / (EDGE_WAVELENGTH_WORLD * parameterWorld));
}

/// One plate crossing of a chain under construction: the entry point, and where the axis leaves the plate.
struct PlateCrossing final
{
    math::Vector3d EntryWorld{};
    math::Vector3d ExitWorld{};
    math::Vector3d GlassDirectionWorld{};
    float64 GlassPathWorld = 0;
    float64 Magnification = 1;
};
/// The axis along +z through a plate of thickness PLATE_THICKNESS_WORLD whose normal tilts by TILT_RADIANS towards the
/// transverse unit direction (tangentX, tangentY), entering at entryWorld. Snell's law in angles, independently of the
/// production's vector form.
PlateCrossing CrossPlate(math::Vector3d entryWorld, float64 tangentX, float64 tangentY)
{
    const float64 incidentCosine = math::Cos(TILT_RADIANS);
    const float64 refractedSine = math::Sin(TILT_RADIANS) / GLASS_INDEX;
    const float64 refractedCosine = math::Sqrt(1 - refractedSine * refractedSine);
    // The refracted ray turns from +z towards the normal by TILT - theta_t, within the plane of incidence.
    const float64 turn = TILT_RADIANS - math::Atan2(refractedSine, refractedCosine);
    const math::Vector3d glassWorld{math::Sin(turn) * tangentX, math::Sin(turn) * tangentY, math::Cos(turn)};
    const float64 glassPathWorld = PLATE_THICKNESS_WORLD / refractedCosine;
    return
    {
        .EntryWorld = entryWorld,
        .ExitWorld = entryWorld + glassWorld * glassPathWorld,
        .GlassDirectionWorld = glassWorld,
        .GlassPathWorld = glassPathWorld,
        .Magnification = refractedCosine / incidentCosine,
    };
}
void AppendLeg(internal::WaveConnectionChain& inoutChain,
               math::Vector3d beginWorld,
               math::Vector3d endWorld,
               float64 refractiveIndex)
{
    REQUIRE(internal::TryAppendWaveConnectionLeg(inoutChain, beginWorld, endWorld, refractiveIndex, false) == true);
}
/// One plate tilted in the x-z plane: legs from the source at the origin to the plate, through it, and on to the
/// receiver.
struct PlateChain final
{
    internal::WaveConnectionChain Chain{};
    PlateCrossing Plate{};
    math::Vector3d ReceiverWorld{};
};
PlateChain MakePlateChain()
{
    PlateChain result;
    result.Plate = CrossPlate({0, 0, SOURCE_GAP_WORLD}, 1, 0);
    result.ReceiverWorld = result.Plate.ExitWorld + math::Vector3d{0, 0, RECEIVER_GAP_WORLD};
    AppendLeg(result.Chain, {0, 0, 0}, result.Plate.EntryWorld, 1);
    AppendLeg(result.Chain, result.Plate.EntryWorld, result.Plate.ExitWorld, GLASS_INDEX);
    AppendLeg(result.Chain, result.Plate.ExitWorld, result.ReceiverWorld, 1);
    return result;
}
/// The x-z plate's reduced distance from the source to the end of the glass, in the first leg's coordinates.
Symmetric MeasurePlateDistance(const PlateCrossing& plate)
{
    return Add(MakeIsotropic(SOURCE_GAP_WORLD),
               MakePlateDistance(
                   {
                       .PathWorld = plate.GlassPathWorld,
                       .Magnification = plate.Magnification,
                   },
                   {
                       .X = 1,
                       .Y = 0,
                   }));
}

void AddTriangle(internal::ReferenceSceneData& inoutScene,
                 math::Vector3d first,
                 math::Vector3d second,
                 math::Vector3d third)
{
    internal::ReferenceTriangle triangle;
    triangle.Positions[0] = {static_cast<float32>(first.X),
                             static_cast<float32>(first.Y),
                             static_cast<float32>(first.Z)};
    triangle.Positions[1] = {static_cast<float32>(second.X),
                             static_cast<float32>(second.Y),
                             static_cast<float32>(second.Z)};
    triangle.Positions[2] = {static_cast<float32>(third.X),
                             static_cast<float32>(third.Y),
                             static_cast<float32>(third.Z)};
    triangle.Area = 1;
    triangle.GeometricNormal = {0, 0, 1};
    REQUIRE(inoutScene.Triangles.TryAdd(triangle) == true);
}
enum class Operator : uint8
{
    AngularSpectrum,
    UtdEdgeDiffraction,
    FraunhoferEdgeDiffraction,
    UtdMultipleEdgeDiffraction,
};
WaveField EvaluateChain(const internal::ReferenceSceneData& scene,
                        const internal::WaveConnectionChain& chain,
                        Operator connection)
{
    WaveField field{7, 8};
    rhi::RasterStatus status = rhi::RasterStatus::Failed;
    switch (connection)
    {
        case Operator::AngularSpectrum:
            status = internal::EvaluateWaveChainConnection(scene, chain, LATTICE_WAVELENGTH_WORLD, field);
            break;
        case Operator::UtdEdgeDiffraction:
            status = internal::EvaluateUtdChainConnection(scene, chain, EDGE_WAVELENGTH_WORLD, field);
            break;
        case Operator::FraunhoferEdgeDiffraction:
            status = internal::EvaluateFraunhoferChainConnection(scene, chain, EDGE_WAVELENGTH_WORLD, field);
            break;
        case Operator::UtdMultipleEdgeDiffraction:
            status = internal::EvaluateUtdMultipleEdgeChainConnection(scene, chain, EDGE_WAVELENGTH_WORLD, field);
            break;
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    return field;
}
/// A knife-edge sweep: the edge's leg, axis point and basis, its normal's angle, and the paraxial references at it.
struct KnifeEdgeSweep final
{
    math::Vector3d CentreWorld{};
    math::Vector3d AxisXWorld{};
    math::Vector3d AxisYWorld{};
    float64 NormalAngle = 0;
    EdgeDepths Astigmatic{};
    /// The stigmatic mode's references: the scalar reduced distances, which ignore the anamorphic magnification.
    EdgeDepths Stigmatic{};
};
/// The half plane of `sweep` across its leg at its axis point, in its transverse basis: it covers nu . x >= edgeWorld
/// for the unit normal nu at sweep.NormalAngle.
internal::ReferenceSceneData MakeKnifeEdge(const KnifeEdgeSweep& sweep, float64 edgeWorld)
{
    const math::Vector3d normalWorld =
        sweep.AxisXWorld * math::Cos(sweep.NormalAngle) + sweep.AxisYWorld * math::Sin(sweep.NormalAngle);
    const math::Vector3d tangentWorld =
        sweep.AxisYWorld * math::Cos(sweep.NormalAngle) - sweep.AxisXWorld * math::Sin(sweep.NormalAngle);
    const math::Vector3d nearWorld = sweep.CentreWorld + normalWorld * edgeWorld;
    const math::Vector3d farWorld = sweep.CentreWorld + normalWorld * FAR_WORLD;
    internal::ReferenceSceneData scene;
    AddTriangle(scene,
                nearWorld - tangentWorld * FAR_WORLD,
                farWorld - tangentWorld * FAR_WORLD,
                farWorld + tangentWorld * FAR_WORLD);
    AddTriangle(scene,
                nearWorld - tangentWorld * FAR_WORLD,
                farWorld + tangentWorld * FAR_WORLD,
                nearWorld + tangentWorld * FAR_WORLD);
    REQUIRE(internal::BuildReferenceBvh(scene) == rhi::RasterStatus::Ready);
    return scene;
}
/// Sweep the edge across the beam and compare each operator with its astigmatic reference. Astigmatism must change the
/// UTD power by MEASURABLE_POWER_DIFFERENCE and the Gaussian field by more than twice the Fraunhofer tolerance for
/// some edge; where it changes the Gaussian field by more than LATTICE_RESOLVED_CHANGE, the lattice must be closer to
/// the astigmatic reference than to the stigmatic one.
void CheckKnifeEdgeSweep(const internal::WaveConnectionChain& chain, const KnifeEdgeSweep& sweep)
{
    constexpr StaticArray<float64, 6> FRESNEL_NUMBERS{{-1, -0.5, 0.5, 1, 1.5, 2.5}};
    const float64 fresnelScale = ComputeFresnelScale(sweep.Astigmatic, sweep.NormalAngle);
    float64 utdLargestChange = 0;
    float64 fraunhoferLargestChange = 0;
    float64 latticeLargestChange = 0;
    float64 latticeAstigmaticError = 0;
    float64 latticeStigmaticError = 0;
    for (const float64 fresnelNumber : FRESNEL_NUMBERS)
    {
        // The half plane covers Fresnel numbers below v = -edge * scale.
        const float64 edgeWorld = -fresnelNumber / fresnelScale;
        CAPTURE(sweep.NormalAngle, edgeWorld);
        const internal::ReferenceSceneData scene = MakeKnifeEdge(sweep, edgeWorld);
        // UTD: a point source's Fresnel knife edge at the astigmatic distance parameter.
        const float64 utd = MeasurePower(EvaluateChain(scene, chain, Operator::UtdEdgeDiffraction));
        const float64 utdExpected = MeasurePower(wave_test::EvaluateFresnelEdge(fresnelNumber));
        const float64 stigmaticNumber = -edgeWorld * ComputeFresnelScale(sweep.Stigmatic, sweep.NormalAngle);
        const float64 utdStigmatic = MeasurePower(wave_test::EvaluateFresnelEdge(stigmaticNumber));
        CAPTURE(utd, utdExpected, utdStigmatic);
        CHECK(math::Abs(utd - utdExpected) < UTD_RELATIVE_TOLERANCE * utdExpected);
        utdLargestChange = math::Max(utdLargestChange, math::Abs(utdExpected - utdStigmatic));
        // One edge: the multiple-edge operator adds no chain.
        const WaveField multiple = EvaluateChain(scene, chain, Operator::UtdMultipleEdgeDiffraction);
        CHECK(math::Abs(MeasurePower(multiple) - utd) < MATRIX_TOLERANCE);
        // Fraunhofer: the Gaussian beam's area integral.
        const WaveField fraunhofer = EvaluateChain(scene, chain, Operator::FraunhoferEdgeDiffraction);
        const WaveField fraunhoferExpected =
            EvaluateGaussianHalfPlane(sweep.Astigmatic,
                                      { .NormalAngle = sweep.NormalAngle, .EdgeWorld = edgeWorld },
                                      EDGE_WAVELENGTH_WORLD);
        const WaveField fraunhoferStigmatic =
            EvaluateGaussianHalfPlane(sweep.Stigmatic,
                                      { .NormalAngle = sweep.NormalAngle, .EdgeWorld = edgeWorld },
                                      EDGE_WAVELENGTH_WORLD);
        CAPTURE(fraunhofer.Real, fraunhofer.Imaginary, fraunhoferExpected.Real, fraunhoferExpected.Imaginary);
        CHECK(math::Abs(fraunhofer.Real - fraunhoferExpected.Real) < FRAUNHOFER_FIELD_TOLERANCE);
        CHECK(math::Abs(fraunhofer.Imaginary - fraunhoferExpected.Imaginary) < FRAUNHOFER_FIELD_TOLERANCE);
        fraunhoferLargestChange =
            math::Max(fraunhoferLargestChange, MeasureDistance(fraunhoferExpected, fraunhoferStigmatic));
        // The lattice: the same Gaussian integral at its own wavelength, within its discretization.
        const WaveField lattice = EvaluateChain(scene, chain, Operator::AngularSpectrum);
        const WaveField latticeExpected =
            EvaluateGaussianHalfPlane(sweep.Astigmatic,
                                      { .NormalAngle = sweep.NormalAngle, .EdgeWorld = edgeWorld },
                                      LATTICE_WAVELENGTH_WORLD);
        const WaveField latticeStigmatic =
            EvaluateGaussianHalfPlane(sweep.Stigmatic,
                                      { .NormalAngle = sweep.NormalAngle, .EdgeWorld = edgeWorld },
                                      LATTICE_WAVELENGTH_WORLD);
        CAPTURE(lattice.Real, lattice.Imaginary, latticeExpected.Real, latticeExpected.Imaginary);
        CHECK(math::Abs(lattice.Real - latticeExpected.Real) < LATTICE_FIELD_TOLERANCE);
        CHECK(math::Abs(lattice.Imaginary - latticeExpected.Imaginary) < LATTICE_FIELD_TOLERANCE);
        latticeLargestChange = math::Max(latticeLargestChange, MeasureDistance(latticeExpected, latticeStigmatic));
        latticeAstigmaticError += MeasurePower(Subtract(lattice, latticeExpected));
        latticeStigmaticError += MeasurePower(Subtract(lattice, latticeStigmatic));
    }
    CAPTURE(utdLargestChange,
            fraunhoferLargestChange,
            latticeLargestChange,
            latticeAstigmaticError,
            latticeStigmaticError);
    CHECK(utdLargestChange > MEASURABLE_POWER_DIFFERENCE);
    CHECK(fraunhoferLargestChange > 2 * FRAUNHOFER_FIELD_TOLERANCE);
    if (latticeLargestChange > LATTICE_RESOLVED_CHANGE)
    {
        CHECK(latticeAstigmaticError < latticeStigmaticError);
    }
}
} // namespace

TEST_CASE("Oblique refraction makes a relayed mode astigmatic as a tilted plate does", "[renderer][wave-astigmatic]")
{
    const PlateChain plate = MakePlateChain();
    internal::WaveConnectionFrames frames;
    REQUIRE(internal::TryMakeWaveConnectionFrames(plate.Chain, frames) == true);
    const internal::WaveAstigmatism total = internal::MeasureWaveAstigmatism(plate.Chain, frames);
    REQUIRE(total.IsAstigmatic == true);
    // Tangential (x) and sagittal (y) reduced distances of the textbook tilted plate.
    const Symmetric expected = Add(MeasurePlateDistance(plate.Plate), MakeIsotropic(RECEIVER_GAP_WORLD));
    CAPTURE(total.DistanceWorld.XX, total.DistanceWorld.XY, total.DistanceWorld.YY, expected.XX, expected.YY);
    CHECK(math::Abs(total.DistanceWorld.XX - expected.XX) < MATRIX_TOLERANCE);
    CHECK(math::Abs(total.DistanceWorld.XY) < MATRIX_TOLERANCE);
    CHECK(math::Abs(total.DistanceWorld.YY - expected.YY) < MATRIX_TOLERANCE);
    // The plate's two faces magnify by m and 1 / m: the beam leaves it unmagnified.
    CHECK(math::Abs(total.SourceToLeg.XX - 1) < MATRIX_TOLERANCE);
    CHECK(math::Abs(total.SourceToLeg.XY) < MATRIX_TOLERANCE);
    CHECK(math::Abs(total.SourceToLeg.YX) < MATRIX_TOLERANCE);
    CHECK(math::Abs(total.SourceToLeg.YY - 1) < MATRIX_TOLERANCE);
    // Normal incidence, mirrors and index-matched transmissions keep the stigmatic mode exactly.
    internal::WaveConnectionChain slab;
    AppendLeg(slab, {0, 0, 0}, {0, 0, 1}, 1);
    AppendLeg(slab, {0, 0, 1}, {0, 0, 2}, GLASS_INDEX);
    AppendLeg(slab, {0, 0, 2}, {0, 0, 3}, 1);
    REQUIRE(internal::TryMakeWaveConnectionFrames(slab, frames) == true);
    const internal::WaveAstigmatism stigmatic = internal::MeasureWaveAstigmatism(slab, frames);
    CHECK(stigmatic.IsAstigmatic == false);
    CHECK(stigmatic.DistanceWorld.XX == 1 + 1 / GLASS_INDEX + 1);
    CHECK(stigmatic.DistanceWorld.XY == 0);
    CHECK(stigmatic.DistanceWorld.YY == stigmatic.DistanceWorld.XX);
}

TEST_CASE("The symmetric decomposition resolves equal diagonals without atan2", "[renderer][wave-astigmatic]")
{
    // Issue #2954: a leg the interfaces barely turn has an isotropic footprint. Metal's atan2(0, 0) is NaN and its
    // atan2(1, -0) is -pi/2, so both implementations resolve a zero half difference explicitly: an isotropic matrix
    // keeps the first axis, and equal diagonals put the larger axis on the diagonal the off-diagonal term selects.
    const float64 diagonal = math::Sqrt(0.5);
    const internal::WaveSymmetricAxes isotropic = internal::DecomposeWaveSymmetric({ .XX = 2, .XY = 0, .YY = 2 });
    CHECK(isotropic.Larger == 2);
    CHECK(isotropic.Smaller == 2);
    CHECK(isotropic.Cosine == 1);
    CHECK(isotropic.Sine == 0);
    const internal::WaveSymmetricAxes rising = internal::DecomposeWaveSymmetric({ .XX = 2, .XY = 0.5, .YY = 2 });
    CHECK(rising.Larger == 2.5);
    CHECK(rising.Smaller == 1.5);
    CHECK(math::Abs(rising.Cosine - diagonal) <= MATRIX_TOLERANCE);
    CHECK(math::Abs(rising.Sine - diagonal) <= MATRIX_TOLERANCE);
    const internal::WaveSymmetricAxes falling = internal::DecomposeWaveSymmetric({ .XX = 2, .XY = -0.5, .YY = 2 });
    CHECK(math::Abs(falling.Cosine - diagonal) <= MATRIX_TOLERANCE);
    CHECK(math::Abs(falling.Sine + diagonal) <= MATRIX_TOLERANCE);
    // A negative-zero half difference selects the same axis as a positive zero.
    const internal::WaveSymmetricAxes signedZero = internal::DecomposeWaveSymmetric({ .XX = -0.0, .XY = 1, .YY = 0 });
    CHECK(math::Abs(signedZero.Cosine - diagonal) <= MATRIX_TOLERANCE);
    CHECK(math::Abs(signedZero.Sine - diagonal) <= MATRIX_TOLERANCE);
}

TEST_CASE("The astigmatic envelope is an elliptical cone that holds three amplitude radii of the mode",
          "[renderer][wave-astigmatic]")
{
    const PlateChain plate = MakePlateChain();
    internal::WaveConnectionFrames frames;
    REQUIRE(internal::TryMakeWaveConnectionFrames(plate.Chain, frames) == true);
    const internal::WaveAstigmatism total = internal::MeasureWaveAstigmatism(plate.Chain, frames);
    const float64 wavenumber = 2 * math::kPi / LATTICE_WAVELENGTH_WORLD;
    float64 reducedLengthWorld = 0;
    for (uint32 leg = 0; leg < plate.Chain.LegCount; ++leg)
    {
        reducedLengthWorld += plate.Chain.Legs[leg].LengthWorld / plate.Chain.Legs[leg].RefractiveIndex;
    }
    internal::WaveAstigmatism walker;
    float64 legStartWorld = 0;
    for (uint32 leg = 0; leg < plate.Chain.LegCount; ++leg)
    {
        CAPTURE(leg);
        const internal::WaveConnectionLeg& chainLeg = plate.Chain.Legs[leg];
        if (leg > 0)
        {
            internal::EnterWaveAstigmaticLeg(plate.Chain, frames, leg, walker);
        }
        const internal::WaveLegDepths depths
        {
            .StartReducedWorld = legStartWorld,
            .DistanceReducedWorld = reducedLengthWorld,
        };
        const internal::WaveLegAstigmatism astigmatism =
            internal::MakeWaveLegAstigmatism(walker, total, chainLeg, frames.Handedness[leg], depths);
        const math::EllipticalCone cone = internal::MakeWaveAstigmaticLegEnvelopeCone(chainLeg,
                                                                                      frames.AxisXWorld[leg],
                                                                                      astigmatism,
                                                                                      depths,
                                                                                      wavenumber,
                                                                                      false);
        CHECK(cone.MinorToMajor < 1);
        CHECK(cone.Slope >= 0);
        // The beam's amplitude radius matrix at reduced depth s, in the leg's carried coordinates:
        // M Re(Q^-1)^-1 M^T with Q = (D(L) + i D(s)) / k, Re(Q^-1)^-1 = (D(L) + D(s) D(L)^-1 D(s)) / k.
        const math::Vector3d axisYWorld = math::Cross(chainLeg.DirectionWorld, frames.AxisXWorld[leg]);
        constexpr uint32 SAMPLES = 8;
        for (uint32 sample = 0; sample <= SAMPLES; ++sample)
        {
            const float64 geometricWorld = chainLeg.LengthWorld * static_cast<float64>(sample) / SAMPLES;
            const float64 reducedWorld = legStartWorld + geometricWorld / chainLeg.RefractiveIndex;
            const internal::WaveTransverseSymmetric depth =
                internal::ComputeWaveAstigmaticDistance(walker, legStartWorld, reducedWorld);
            const Symmetric distance{depth.XX, depth.XY, depth.YY};
            const Symmetric receiver{total.DistanceWorld.XX, total.DistanceWorld.XY, total.DistanceWorld.YY};
            const Symmetric inverse = Invert(receiver);
            // D(s) D(L)^-1 D(s).
            const Symmetric spread{
                distance.XX * (inverse.XX * distance.XX + inverse.XY * distance.XY) +
                    distance.XY * (inverse.XY * distance.XX + inverse.YY * distance.XY),
                distance.XX * (inverse.XX * distance.XY + inverse.XY * distance.YY) +
                    distance.XY * (inverse.XY * distance.XY + inverse.YY * distance.YY),
                distance.XY * (inverse.XX * distance.XY + inverse.XY * distance.YY) +
                    distance.YY * (inverse.XY * distance.XY + inverse.YY * distance.YY),
            };
            const internal::WaveTransverseSymmetric radius =
                internal::TransformWaveSymmetric(walker.SourceToLeg,
                                                 {
                                                     .XX = (receiver.XX + spread.XX) / wavenumber,
                                                     .XY = (receiver.XY + spread.XY) / wavenumber,
                                                     .YY = (receiver.YY + spread.YY) / wavenumber,
                                                 });
            // Every direction v: the beam's support 3 sqrt(v^T W v) must lie inside the cone's ellipse there.
            const float64 majorWorld = cone.RadiusWorld + cone.Slope * geometricWorld;
            constexpr uint32 DIRECTIONS = 36;
            for (uint32 direction = 0; direction < DIRECTIONS; ++direction)
            {
                const float64 angle = 2 * math::kPi * static_cast<float64>(direction) / DIRECTIONS;
                // Carried coordinates of the direction; the cross basis flips the second for a mirrored leg.
                const float64 x = math::Cos(angle);
                const float64 y = math::Sin(angle);
                const float64 support = LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS *
                                        math::Sqrt(radius.XX * x * x + 2 * radius.XY * x * y + radius.YY * y * y);
                const math::Vector3d directionWorld =
                    frames.AxisXWorld[leg] * x + axisYWorld * (y * frames.Handedness[leg]);
                // The ellipse's support along directionWorld.
                const float64 major = math::Dot(directionWorld, cone.AxisXWorld);
                const float64 minor = math::Dot(directionWorld, math::Cross(cone.DirectionWorld, cone.AxisXWorld));
                const float64 coneSupport =
                    majorWorld * math::Sqrt(major * major + cone.MinorToMajor * cone.MinorToMajor * minor * minor);
                CAPTURE(sample, direction, support, coneSupport);
                CHECK(support <= coneSupport * (1 + MATRIX_TOLERANCE));
            }
        }
        internal::AdvanceWaveAstigmatism(chainLeg.LengthWorld / chainLeg.RefractiveIndex, walker);
        legStartWorld += chainLeg.LengthWorld / chainLeg.RefractiveIndex;
    }
    // At the receiver the bound is 6 w0 along each principal axis, as MakeWaveEnvelope's circle is: the sagittal axis
    // is the larger, D(L) / k is the waist matrix, and the cone ends there.
    const internal::WaveConnectionLeg& last = plate.Chain.Legs[2];
    const internal::WaveLegDepths depths
    {
        .StartReducedWorld = legStartWorld - last.LengthWorld,
        .DistanceReducedWorld = reducedLengthWorld,
    };
    internal::WaveAstigmatism lastStart = total;
    lastStart.DistanceWorld =
        internal::ComputeWaveAstigmaticDistance(total, reducedLengthWorld, depths.StartReducedWorld);
    const math::EllipticalCone cone = internal::MakeWaveAstigmaticLegEnvelopeCone(
        last,
        frames.AxisXWorld[2],
        internal::MakeWaveLegAstigmatism(lastStart, total, last, frames.Handedness[2], depths),
        depths,
        wavenumber,
        false);
    constexpr float64 RECEIVER_DEVIATIONS = 2 * LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS;
    const float64 majorWorld = cone.RadiusWorld + cone.Slope * last.LengthWorld;
    CHECK(math::Abs(majorWorld - RECEIVER_DEVIATIONS * math::Sqrt(total.DistanceWorld.YY / wavenumber)) <
          MATRIX_TOLERANCE);
    CHECK(math::Abs(cone.MinorToMajor - math::Sqrt(total.DistanceWorld.XX / total.DistanceWorld.YY)) <
          MATRIX_TOLERANCE);
    CHECK(math::Abs(math::Abs(cone.AxisXWorld.Y) - 1) < MATRIX_TOLERANCE);
}

TEST_CASE("A knife edge behind a tilted plate diffracts at the tangential and sagittal distances",
          "[renderer][wave-astigmatic]")
{
    const PlateChain plate = MakePlateChain();
    constexpr float64 EDGE_GAP_WORLD = 0.2;
    const Symmetric throughGlass = MeasurePlateDistance(plate.Plate);
    const float64 throughGlassScalar = SOURCE_GAP_WORLD + plate.Plate.GlassPathWorld / GLASS_INDEX;
    KnifeEdgeSweep sweep;
    sweep.CentreWorld = plate.Plate.ExitWorld + math::Vector3d{0, 0, EDGE_GAP_WORLD};
    sweep.AxisXWorld = {1, 0, 0};
    sweep.AxisYWorld = {0, 1, 0};
    sweep.Astigmatic =
    {
        .Source = Add(throughGlass, MakeIsotropic(EDGE_GAP_WORLD)),
        .Receiver = MakeIsotropic(RECEIVER_GAP_WORLD - EDGE_GAP_WORLD),
    };
    sweep.Stigmatic =
    {
        .Source = MakeIsotropic(throughGlassScalar + EDGE_GAP_WORLD),
        .Receiver = MakeIsotropic(RECEIVER_GAP_WORLD - EDGE_GAP_WORLD),
    };
    SECTION("An edge across the plane of incidence sees the tangential distance")
    {
        sweep.NormalAngle = 0;
        CheckKnifeEdgeSweep(plate.Chain, sweep);
    }
    SECTION("An oblique edge sees the sheared distance of its normal")
    {
        sweep.NormalAngle = math::kPi / 6;
        CheckKnifeEdgeSweep(plate.Chain, sweep);
    }
}

TEST_CASE("A knife edge inside a tilted plate sees the anamorphic magnification", "[renderer][wave-astigmatic]")
{
    const PlateChain plate = MakePlateChain();
    // Halfway through the glass. In the glass leg's frame, transverse coordinates are m times the first leg's in the
    // plane of incidence: Bs = M D(s) M^T and Br = M (D(L) - D(s)) M^T.
    const float64 glassDepthWorld = plate.Plate.GlassPathWorld * 0.5;
    const float64 magnification = plate.Plate.Magnification;
    const float64 squared = magnification * magnification;
    const float64 sourceGlassWorld = glassDepthWorld / GLASS_INDEX;
    const float64 receiverGlassWorld = (plate.Plate.GlassPathWorld - glassDepthWorld) / GLASS_INDEX;
    KnifeEdgeSweep sweep;
    sweep.CentreWorld = plate.Plate.EntryWorld + plate.Plate.GlassDirectionWorld * glassDepthWorld;
    const math::Vector3d glassWorld = plate.Plate.GlassDirectionWorld;
    sweep.AxisXWorld = {glassWorld.Z, 0, -glassWorld.X};
    sweep.AxisYWorld = {0, 1, 0};
    sweep.Astigmatic =
    {
        .Source = {squared * SOURCE_GAP_WORLD + sourceGlassWorld, 0, SOURCE_GAP_WORLD + sourceGlassWorld},
        .Receiver = {receiverGlassWorld + squared * RECEIVER_GAP_WORLD, 0, receiverGlassWorld + RECEIVER_GAP_WORLD},
    };
    sweep.Stigmatic =
    {
        .Source = MakeIsotropic(SOURCE_GAP_WORLD + sourceGlassWorld),
        .Receiver = MakeIsotropic(receiverGlassWorld + RECEIVER_GAP_WORLD),
    };
    SECTION("An edge across the plane of incidence")
    {
        sweep.NormalAngle = 0;
        CheckKnifeEdgeSweep(plate.Chain, sweep);
    }
    SECTION("An oblique edge")
    {
        sweep.NormalAngle = math::kPi / 6;
        CheckKnifeEdgeSweep(plate.Chain, sweep);
    }
}

TEST_CASE("Two plates whose planes of incidence differ shear the footprint", "[renderer][wave-astigmatic]")
{
    // The first plate tilts in the x-z plane, the second in the plane at 45 degrees to it. Their tangential directions
    // differ, so the reduced-distance matrix behind them has principal axes along neither.
    const float64 diagonal = math::Sqrt(0.5);
    const PlateCrossing first = CrossPlate({0, 0, SOURCE_GAP_WORLD}, 1, 0);
    const PlateCrossing second =
        CrossPlate(first.ExitWorld + math::Vector3d{0, 0, PLATE_GAP_WORLD}, diagonal, diagonal);
    constexpr float64 EDGE_GAP_WORLD = 0.2;
    const math::Vector3d receiverWorld = second.ExitWorld + math::Vector3d{0, 0, RECEIVER_GAP_WORLD};
    internal::WaveConnectionChain chain;
    AppendLeg(chain, {0, 0, 0}, first.EntryWorld, 1);
    AppendLeg(chain, first.EntryWorld, first.ExitWorld, GLASS_INDEX);
    AppendLeg(chain, first.ExitWorld, second.EntryWorld, 1);
    AppendLeg(chain, second.EntryWorld, second.ExitWorld, GLASS_INDEX);
    AppendLeg(chain, second.ExitWorld, receiverWorld, 1);
    const Symmetric throughGlass =
        Add(Add(MakeIsotropic(SOURCE_GAP_WORLD + PLATE_GAP_WORLD),
                MakePlateDistance({ .PathWorld = first.GlassPathWorld, .Magnification = first.Magnification },
                                  { .X = 1, .Y = 0 })),
            MakePlateDistance({ .PathWorld = second.GlassPathWorld, .Magnification = second.Magnification },
                              { .X = diagonal, .Y = diagonal }));
    internal::WaveConnectionFrames frames;
    REQUIRE(internal::TryMakeWaveConnectionFrames(chain, frames) == true);
    const internal::WaveAstigmatism total = internal::MeasureWaveAstigmatism(chain, frames);
    const Symmetric expected = Add(throughGlass, MakeIsotropic(RECEIVER_GAP_WORLD));
    CHECK(math::Abs(total.DistanceWorld.XX - expected.XX) < MATRIX_TOLERANCE);
    CHECK(math::Abs(total.DistanceWorld.XY - expected.XY) < MATRIX_TOLERANCE);
    CHECK(math::Abs(total.DistanceWorld.YY - expected.YY) < MATRIX_TOLERANCE);
    CHECK(math::Abs(expected.XY) > MEASURABLE_SHEAR_WORLD);
    KnifeEdgeSweep sweep;
    sweep.CentreWorld = second.ExitWorld + math::Vector3d{0, 0, EDGE_GAP_WORLD};
    sweep.AxisXWorld = {1, 0, 0};
    sweep.AxisYWorld = {0, 1, 0};
    sweep.NormalAngle = math::kPi / 8;
    sweep.Astigmatic =
    {
        .Source = Add(throughGlass, MakeIsotropic(EDGE_GAP_WORLD)),
        .Receiver = MakeIsotropic(RECEIVER_GAP_WORLD - EDGE_GAP_WORLD),
    };
    const float64 scalarWorld =
        SOURCE_GAP_WORLD + PLATE_GAP_WORLD + (first.GlassPathWorld + second.GlassPathWorld) / GLASS_INDEX;
    sweep.Stigmatic =
    {
        .Source = MakeIsotropic(scalarWorld + EDGE_GAP_WORLD),
        .Receiver = MakeIsotropic(RECEIVER_GAP_WORLD - EDGE_GAP_WORLD),
    };
    CheckKnifeEdgeSweep(chain, sweep);
}

TEST_CASE("An astigmatic Fraunhofer edge matches the matrix Gaussian-beam integral", "[renderer][wave-astigmatic]")
{
    // The operator's edge entry point with a sheared beam: deviations Source and Receiver in the beam's frame.
    const float64 wavenumber = 2 * math::kPi / EDGE_WAVELENGTH_WORLD;
    constexpr float64 DISTANCE_WORLD = 1.5;
    constexpr float64 DEPTH_WORLD = 0.6;
    const internal::WaveTransverseSymmetric source{ .XX = -0.2, .XY = 0.15, .YY = 0.1 };
    const internal::WaveTransverseSymmetric receiver{ .XX = 0.25, .XY = -0.05, .YY = -0.1 };
    internal::FraunhoferBeam beam
    {
        .Wavenumber = wavenumber,
        .SigmaWorldSquared = DISTANCE_WORLD / wavenumber,
        .DistanceWorld = DISTANCE_WORLD,
        .WaistDepthWorld = 0,
        .IsDistantSource = false,
        .Astigmatism = { .SourceWorld = source, .ReceiverWorld = receiver, .IsAstigmatic = true },
        // A circle wide enough to admit the whole edge.
        .EnvelopeRadiusWorld = 1,
        .EnvelopeSlope = 0,
        .EnvelopeMinorToMajor = 1,
    };
    const EdgeDepths depths
    {
        .Source = {DEPTH_WORLD + source.XX, source.XY, DEPTH_WORLD + source.YY},
        .Receiver = {DISTANCE_WORLD - DEPTH_WORLD + receiver.XX,
                     receiver.XY,
                     DISTANCE_WORLD - DEPTH_WORLD + receiver.YY},
    };
    constexpr float64 NORMAL_ANGLE = 0.7;
    constexpr StaticArray<float64, 7> EDGES_WORLD{{-0.04, -0.02, -0.01, 0, 0.01, 0.02, 0.04}};
    for (const float64 edgeWorld : EDGES_WORLD)
    {
        // The edge line nu . x = edge, with the obstacle on the side nu points to (its right, walking along nu's
        // rotation by +90 degrees).
        const float64 normalX = math::Cos(NORMAL_ANGLE);
        const float64 normalY = math::Sin(NORMAL_ANGLE);
        constexpr float64 HALF_LENGTH_WORLD = 0.5;
        const internal::FraunhoferEdge edge
        {
            .BeginFrustum =
            {
                .X = normalX * edgeWorld + normalY * HALF_LENGTH_WORLD,
                .Y = normalY * edgeWorld - normalX * HALF_LENGTH_WORLD,
            },
            .EndFrustum =
            {
                .X = normalX * edgeWorld - normalY * HALF_LENGTH_WORLD,
                .Y = normalY * edgeWorld + normalX * HALF_LENGTH_WORLD,
            },
            .BeginDepthWorld = DEPTH_WORLD,
            .EndDepthWorld = DEPTH_WORLD,
            .IsObstacleLeft = false,
        };
        const bool isAxisBlocked = edgeWorld < 0;
        WaveField field{};
        REQUIRE(internal::EvaluateFraunhoferEdgeField(edge, beam, isAxisBlocked, field) == rhi::RasterStatus::Ready);
        field.Real += isAxisBlocked == true ? 0.0 : 1.0;
        const WaveField expected = EvaluateGaussianHalfPlane(depths,
                                                             { .NormalAngle = NORMAL_ANGLE, .EdgeWorld = edgeWorld },
                                                             EDGE_WAVELENGTH_WORLD);
        CAPTURE(edgeWorld, field.Real, field.Imaginary, expected.Real, expected.Imaginary);
        CHECK(math::Abs(field.Real - expected.Real) < FRAUNHOFER_FIELD_TOLERANCE);
        CHECK(math::Abs(field.Imaginary - expected.Imaginary) < FRAUNHOFER_FIELD_TOLERANCE);
    }
}
