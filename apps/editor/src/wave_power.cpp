#include "internal/wave_power.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/summation.hpp>

#include <QDataStream>
#include <QFile>

namespace ludus::editor::wave_power
{
namespace
{
constexpr int32 AXES = FACE_COUNT / 2;
constexpr float64 FULL_SOLID_ANGLE = 4 * math::kPi;
constexpr float64 EDGE_TOLERANCE_METRES = 1e-14;
using Coordinates = StaticArray<float64, AXES>;

Result Fail(const QString& problem)
{
    Result result;
    result.Error = problem;
    return result;
}

bool IsValidGrid(int32 grid, float64 wavelength)
{
    return grid >= MIN_GRID && grid <= MAX_GRID && wavelength >= MIN_WAVELENGTH_METRES &&
           wavelength <= MAX_WAVELENGTH_METRES;
}

// Single signed reduction for both measured and predicted fields. Retain
// negative products, including noisy samples, until after integration.
template <class Sample>
Result Integrate(Result result, const Coordinates& extent, const Cancellation& cancelled, Sample sample)
{
    math::CompensatedSum inward;
    math::CompensatedSum outward;
    math::CompensatedSum net;
    for (int32 face = 0; face < FACE_COUNT; ++face)
    {
        const int32 axis = face / 2;
        const int32 u = (axis + 1) % AXES;
        const int32 v = (axis + 2) % AXES;
        const float64 area = extent[u] / result.Grid * (extent[v] / result.Grid);
        math::CompensatedSum sum;
        for (int32 y = 0; y < result.Grid; ++y)
        {
            if (cancelled.isNull() == false && cancelled->loadRelaxed() != 0)
            {
                return Fail(QStringLiteral("Measurement cancelled. Choose a smaller grid for a quicker check."));
            }
            for (int32 x = 0; x < result.Grid; ++x)
            {
                const float64 flux = sample(axis, face % 2 == 0 ? -1.0 : 1.0, u, v, x, y) * area;
                if (math::IsFinite(flux) == false)
                {
                    return Fail(
                        QStringLiteral(
                            "Nonfinite wave power on face %1 at (%2, %3). Check the field scale and probe spacing.")
                            .arg(face)
                            .arg(x)
                            .arg(y));
                }
                sum.Add(flux);
                if (flux < 0)
                    inward.Add(-flux);
                else
                    outward.Add(flux);
            }
        }
        result.Power.Faces[face] = sum.GetResult();
        net.Add(sum.GetResult());
    }
    result.Power.Net = net.GetResult();
    result.Power.Inward = inward.GetResult();
    result.Power.Outward = outward.GetResult();
    if (math::IsFinite(result.Power.Net * PERCENT / result.Reference) == false ||
        math::IsFinite(result.Power.Inward + result.Power.Outward) == false ||
        result.Power.Inward + result.Power.Outward <= 0)
    {
        return Fail(QStringLiteral(
            "No usable power crossing the box. Check illumination, amplitude units and the normal directions."));
    }
    return result;
}

WaveField Rotate(WaveField field, float64 phase)
{
    const float64 c = math::Cos(phase);
    const float64 s = math::Sin(phase);
    return {field.Real * c + field.Imaginary * s, field.Imaginary * c - field.Real * s};
}

struct Solver final
{
    QVector<Edge> Edges;
    float64 Height = 0;
    float64 WaveNumber = 0;
    float64 Wavelength = 0;
    bool HasSpecularReflection = true;

    // A ray crossing a polygon boundary exactly takes the half-field limit.
    float64 GetCoverage(float64 x, float64 y) const
    {
        bool isMetal = false;
        for (const Edge& edge : Edges)
        {
            const float64 along = edge.IsHorizontal ? x : y;
            const float64 across = edge.IsHorizontal ? y : x;
            if (math::Abs(across - edge.Offset) <= EDGE_TOLERANCE_METRES && along >= edge.Low && along <= edge.High)
                return 0.5;
            if (edge.IsHorizontal == false && edge.Offset > x && y >= edge.Low && y < edge.High)
                isMetal = isMetal == false;
        }
        return isMetal ? 1 : 0;
    }

    WaveField Evaluate(const Coordinates& point) const
    {
        const float64 x = point[0];
        const float64 y = point[1];
        const float64 z = point[2];
        const float64 factor = Height / (Height + math::Abs(z));
        const float64 coverage = GetCoverage(x * factor, y * factor);
        const float64 direct = math::Sqrt(x * x + y * y + (z - Height) * (z - Height));
        // Evaluate the production edge operator in its free-space normalization,
        // including in the geometric shadow. Restore absolute phase before taking
        // the normal derivative. The reflected image has a different path length.
        WaveField relative{z > 0 ? 1 : 1 - coverage, 0};
        for (const Edge& edge : Edges)
        {
            const auto position = [&edge](float64 along) {
                return edge.IsHorizontal ? math::Vector3d{along, edge.Offset, 0}
                                         : math::Vector3d{edge.Offset, along, 0};
            };
            const math::Vector3d direction =
                edge.IsHorizontal ? math::Vector3d{0, edge.Face, 0} : math::Vector3d{edge.Face, 0, 0};
            const WaveField term = graphics::renderer::EvaluateSoftPecEdgeField(position(edge.Low),
                                                                                position(edge.High),
                                                                                direction,
                                                                                {0, 0, Height},
                                                                                {x, y, z},
                                                                                Wavelength);
            relative.Real += term.Real;
            relative.Imaginary += term.Imaginary;
        }
        WaveField field = Rotate({relative.Real / direct, relative.Imaginary / direct}, WaveNumber * direct);
        if (HasSpecularReflection == true && z > 0 && coverage != 0)
        {
            const float64 path = math::Sqrt(x * x + y * y + (z + Height) * (z + Height));
            const WaveField reflection = Rotate({-coverage / path, 0}, WaveNumber * path);
            field.Real += reflection.Real;
            field.Imaginary += reflection.Imaginary;
        }
        return field;
    }
};

float64 GetScalarFlux(WaveField field, WaveField derivative, float64 waveNumber)
{
    return (field.Imaginary * derivative.Real - field.Real * derivative.Imaginary) / (waveNumber * FULL_SOLID_ANGLE);
}
} // namespace

Result MeasureScreen(const Screen& screen, Settings settings, float64 stepDivisor)
{
    const float64 pad = settings.Clearance;
    const float64 step = settings.Wavelength / stepDivisor;
    if (IsValidGrid(settings.Grid, settings.Wavelength) == false || settings.Grid % 2 != 0 ||
        math::IsFinite(step) == false || step <= 0 || math::IsFinite(pad) == false || pad <= step ||
        pad + step >= math::Min(screen.SourceHeight, screen.WallDistance))
    {
        return Fail(QStringLiteral("Choose an even grid, positive wavelength and clearance greater than the derivative "
                                   "step and below both source and sensor distances."));
    }
    const Coordinates low = {screen.Minimum.X - pad, screen.Minimum.Y - pad, -pad};
    const Coordinates extent = {screen.Maximum.X - screen.Minimum.X + 2 * pad,
                                screen.Maximum.Y - screen.Minimum.Y + 2 * pad,
                                2 * pad};
    Solver solver;
    solver.WaveNumber = 2 * math::kPi / settings.Wavelength;
    solver.Height = screen.SourceHeight;
    solver.Edges = screen.Edges;
    solver.Wavelength = settings.Wavelength;
    solver.HasSpecularReflection = settings.HasSpecularReflection;
    Result result;
    result.Model =
        QStringLiteral("Scalar soft PEC · %1 · %2 boundary segments").arg(screen.Name).arg(screen.Edges.size());
    if (settings.HasSpecularReflection == false)
    {
        result.Model += QStringLiteral(" · negative control without specular reflection");
    }
    result.Units = QStringLiteral("of free-space power");
    result.Grid = settings.Grid;
    result.Wavelength = settings.Wavelength;
    return Integrate(result,
                     extent,
                     settings.Cancelled,
                     [&](int32 axis, float64 sign, int32 u, int32 v, int32 x, int32 y) {
                         Coordinates point{};
                         point[axis] = low[axis] + (sign > 0 ? extent[axis] : 0);
                         point[u] = low[u] + (x + 0.5) * extent[u] / settings.Grid;
                         point[v] = low[v] + (y + 0.5) * extent[v] / settings.Grid;
                         const WaveField center = solver.Evaluate(point);
                         point[axis] += sign * step;
                         const WaveField plus = solver.Evaluate(point);
                         point[axis] -= 2 * sign * step;
                         const WaveField minus = solver.Evaluate(point);
                         const WaveField derivative{(plus.Real - minus.Real) / (2 * step),
                                                    (plus.Imaginary - minus.Imaginary) / (2 * step)};
                         return GetScalarFlux(center, derivative, solver.WaveNumber);
                     });
}

// Closed-box file version 1. All scalar records are binary64 complex pairs,
// using peak phasors with exp(+i omega t). For independent streams cross
// the field from one stream with the derivative (or H) from the other.
namespace
{
struct Phasors final
{
    StaticArray<WaveField, AXES> First{};
    StaticArray<WaveField, AXES> Second{};
};
float64 GetRealProduct(WaveField a, WaveField b)
{
    return a.Real * b.Real + a.Imaginary * b.Imaginary;
}
} // namespace

Result ReadFields(const QString& path, const Cancellation& cancelled)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false ||
        file.read(QByteArrayLiteral("LUWAVE01").size()) != QByteArrayLiteral("LUWAVE01"))
    {
        return Fail(
            QStringLiteral("Open a LUWAVE01 complex probe file. RGB images and radiance captures have no phase."));
    }
    QDataStream stream(&file);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.setFloatingPointPrecision(QDataStream::DoublePrecision);
    Result result;
    int32 components = 0;
    int32 streams = 0;
    Coordinates extent{};
    stream >> components >> streams >> result.Grid >> result.Wavelength >> result.Reference;
    for (float64& side : extent)
    {
        stream >> side;
        if (math::IsFinite(side) == false || side <= 0)
            return Fail(QStringLiteral("Export positive, finite box dimensions in metres."));
    }
    if (stream.status() != QDataStream::Ok || (components != 1 && components != AXES) ||
        (streams != 1 && streams != 2) || IsValidGrid(result.Grid, result.Wavelength) == false ||
        math::IsFinite(result.Reference) == false || result.Reference <= 0)
    {
        return Fail(QStringLiteral("Check the LUWAVE01 header. Use scalar or XYZ fields, one or two streams, a %1–%2 "
                                   "grid, wavelength 1 µm to 1 m and positive reference power.")
                        .arg(MIN_GRID)
                        .arg(MAX_GRID));
    }
    constexpr int64 BYTES_PER_DOUBLE = 8;
    constexpr int64 BYTES_PER_PAIR = 2 * 2 * BYTES_PER_DOUBLE;
    const int64 expected = BYTES_PER_PAIR * components * streams * FACE_COUNT * result.Grid * result.Grid;
    if (file.size() - file.pos() != expected)
    {
        return Fail(
            QStringLiteral("Expected %1 bytes of probe data, found %2. Export all six faces at the declared grid size.")
                .arg(expected)
                .arg(file.size() - file.pos()));
    }
    const bool isScalar = components == 1;
    result.Model =
        isScalar ? QStringLiteral("Scalar field and normal derivative") : QStringLiteral("Electromagnetic E and H");
    result.Model += streams == 1 ? QStringLiteral(" · deterministic") : QStringLiteral(" · paired estimates");
    result.Units = isScalar ? QStringLiteral("of free-space power") : QStringLiteral("W");
    const float64 waveNumber = 2 * math::kPi / result.Wavelength;
    bool isValid = true;
    const auto read = [&](Phasors& outSample) {
        for (int32 i = 0; i < components; ++i)
        {
            WaveField& value = outSample.First[i];
            stream >> value.Real >> value.Imaginary;
            if (math::IsFinite(value.Real) == false || math::IsFinite(value.Imaginary) == false)
                isValid = false;
        }
        for (int32 i = 0; i < components; ++i)
        {
            WaveField& value = outSample.Second[i];
            stream >> value.Real >> value.Imaginary;
            if (math::IsFinite(value.Real) == false || math::IsFinite(value.Imaginary) == false)
                isValid = false;
        }
    };
    result = Integrate(result, extent, cancelled, [&](int32, float64 sign, int32 u, int32 v, int32, int32) {
        Phasors a;
        read(a);
        Phasors b = a;
        if (streams == 2)
            read(b);
        const auto flux = [&](const Phasors& first, const Phasors& second) {
            if (isScalar == true)
                return GetScalarFlux(first.First[0], second.Second[0], waveNumber);
            // Thanks to D. H. Staelin, Electromagnetics and Applications §2.7,
            // Eq. 2.7.17, https://ocw.mit.edu/courses/6-013-electromagnetics-and-applications-spring-2009/
            // Time-average outward flux from the total peak electric and magnetic fields.
            return 0.5 * sign *
                   (GetRealProduct(first.First[u], second.Second[v]) -
                    GetRealProduct(first.First[v], second.Second[u]));
        };
        return 0.5 * (flux(a, b) + flux(b, a));
    });
    if (result.Error.isEmpty() == false)
        return result;
    if (isValid == false || stream.status() != QDataStream::Ok || file.atEnd() == false)
    {
        return Fail(QStringLiteral("Invalid field data. Re-export complete finite complex values for every probe."));
    }
    return result;
}
} // namespace ludus::editor::wave_power
