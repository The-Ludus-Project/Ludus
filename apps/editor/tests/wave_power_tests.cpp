#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "internal/wave_power.h"

#    include <ludus/foundation/math/scalar.hpp>

#    include <QDataStream>
#    include <QFile>
#    include <QTemporaryDir>
#    include <catch2/catch_approx.hpp>
#    include <catch2/catch_test_macros.hpp>

namespace ludus::editor::wave_power
{
namespace
{
constexpr int32 GRID = 16;
constexpr int32 AXES = 3;
constexpr float64 UNIT = 1;
constexpr float64 ZERO = 0;

void WriteHeader(QDataStream& inoutStream, int32 components, int32 streams)
{
    inoutStream.setByteOrder(QDataStream::LittleEndian);
    inoutStream.setFloatingPointPrecision(QDataStream::DoublePrecision);
    REQUIRE(inoutStream.writeRawData("LUWAVE01", 8) == 8);
    inoutStream << components << streams << GRID << DEFAULT_WAVELENGTH_METRES << UNIT << UNIT << UNIT << UNIT;
}
} // namespace

TEST_CASE("Wave power integrates signed Poynting flux including quadrature and paired noise", "[editor][wave-power]")
{
    QTemporaryDir directory;
    QFile file(directory.filePath(QStringLiteral("plane.luwave")));
    for (int32 streams : {1, 2})
    {
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        QDataStream data(&file);
        WriteHeader(data, AXES, streams);
        for (int32 face = 0; face < FACE_COUNT; ++face)
        {
            for (int32 cell = 0; cell < GRID * GRID; ++cell)
            {
                for (int32 i = 0; i < streams; ++i)
                {
                    // E along X and H along Y. Both are imaginary and H has
                    // an additional real component, which carries no real power.
                    const float64 amplitude = i == 0 ? 1.0 : 3.0;
                    data << ZERO << amplitude << ZERO << ZERO << ZERO << ZERO;
                    data << ZERO << ZERO << UNIT << amplitude << ZERO << ZERO;
                }
            }
        }
        file.close();
        const Result result = ReadFields(file.fileName());
        INFO(result.Error.toStdString());
        REQUIRE(result.Error.isEmpty() == true);
        const float64 power = streams == 1 ? 0.5 : 1.5;
        CHECK(result.Power.Faces[4] == -power);
        CHECK(result.Power.Faces[5] == power);
        CHECK(result.Power.Inward == power);
        CHECK(result.Power.Outward == power);
        CHECK(result.Power.Net == 0);
    }
    REQUIRE(file.resize(file.size() - 1) == true);
    CHECK(ReadFields(file.fileName()).Error.isEmpty() == false);
}

TEST_CASE("Scalar probe audit detects an outward wave, sink and standing field", "[editor][wave-power]")
{
    QTemporaryDir directory;
    QFile file(directory.filePath(QStringLiteral("scalar.luwave")));
    const float64 k = 2 * math::kPi / DEFAULT_WAVELENGTH_METRES;
    for (float64 sign : {-1.0, 1.0, 0.0})
    {
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        QDataStream data(&file);
        WriteHeader(data, 1, 1);
        for (int32 cell = 0; cell < GRID * GRID * FACE_COUNT; ++cell)
        {
            data << UNIT << ZERO << UNIT << -sign * k;
        }
        file.close();
        const Result result = ReadFields(file.fileName());
        if (sign == 0)
        {
            // Zero transport is insufficient evidence for a powered fixture.
            CHECK(result.Error.isEmpty() == false);
        }
        else
        {
            REQUIRE(result.Error.isEmpty() == true);
            CHECK(result.Power.Net == Catch::Approx(sign * FACE_COUNT / (4 * math::kPi)));
        }
    }
}

TEST_CASE("Wave power uses the full complex field and rejects a box touching the source", "[editor][wave-power]")
{
    Screen screen;
    screen.SourceHeight = 0.5;
    screen.WallDistance = 1;
    screen.Minimum = {-1.5, -1.5, 0};
    screen.Maximum = {1.5, 1.5, 0};
    Settings settings;
    settings.Grid = 64;
    const Result empty = MeasureScreen(screen, settings, 256);
    REQUIRE(empty.Error.isEmpty() == true);
    CHECK(empty.Power.Inward > 0.3);
    CHECK(math::Abs(empty.Power.Net) < 0.0001);
    // The point-lit slit fixture with its four internal and four external edges.
    for (float64 sign : {-1.0, 1.0})
    {
        for (bool isHorizontal : {true, false})
        {
            screen.Edges.append(Edge{sign * 1.5, -1.5, 1.5, -sign, isHorizontal});
            const float64 end = isHorizontal ? 0.025 : 0.4;
            screen.Edges.append(Edge{sign * (isHorizontal ? 0.4 : 0.025), -end, end, sign, isHorizontal});
        }
    }
    // Independent midpoint integration of the n=2 half-plane coefficient with
    // reflection weight 1-exp(-X), including the same finite-difference step.
    // This coarse-grid regression checks the integral, not its convergence.
    settings.Grid = 32;
    const Result slit = MeasureScreen(screen, settings, 256);
    REQUIRE(slit.Error.isEmpty() == true);
    CHECK(slit.Power.Faces[4] == Catch::Approx(0.00136434326).margin(0.00001));
    CHECK(slit.Power.Faces[5] == Catch::Approx(-0.07027440071).margin(0.00001));
    CHECK(slit.Power.Net == Catch::Approx(0.00456763120).margin(0.00001));
    settings.HasSpecularReflection = false;
    const Result missing = MeasureScreen(screen, settings, 256);
    REQUIRE(missing.Error.isEmpty() == true);
    CHECK(missing.Power.Net < -0.3);
    settings.Cancelled = Cancellation::create(1);
    CHECK(MeasureScreen(screen, settings, 256).Error.contains(QStringLiteral("cancelled")) == true);
    settings.Cancelled.clear();
    settings.Clearance = screen.SourceHeight;
    CHECK(MeasureScreen(screen, settings, 256).Error.isEmpty() == false);
}
} // namespace ludus::editor::wave_power
#endif
