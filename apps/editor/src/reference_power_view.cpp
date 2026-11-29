#include "internal/reference_power_view.h"

#include "design_tokens.h"
#include "internal/captured_image_view.h"
#include "internal/reference_power_practice.h"
#include "internal/viewport_reference_capture.h"

#include <ludus/content/render_graph_format/capture.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QSharedPointer>
#include <QSizePolicy>
#include <QTextBrowser>
#include <QVBoxLayout>
#include <QtConcurrentRun>
#include <QtEndian>

#include <bit>
#include <cmath>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace format = content::render_graph_format;

// RT1's LUHDR01 layout is documented under Reference workflow and frozen profile in renderer-systems.md.
// Width, height, target and the pixel record have the same layout as LURGCAP.
constexpr char REFERENCE_MAGIC[] = "LUHDR01";
constexpr usize REFERENCE_HEADER_SIZE_OFFSET = 20;
constexpr usize REFERENCE_FLAGS_OFFSET = 44;
constexpr uint32 REFERENCE_PARTIAL_FLAG = 32;
constexpr usize REFERENCE_MATRIX_OFFSET = 96;
constexpr usize REFERENCE_CAMERA_OFFSET = 160;
constexpr usize CLIP_COMPONENTS = 4;
constexpr usize RADIANCE_CHANNELS = 3;
constexpr usize SAMPLE_OFFSET = RADIANCE_CHANNELS * sizeof(float32);
constexpr usize MAXIMUM_FILE_BYTES = format::CAPTURE_HEADER_BYTES + usize{MAXIMUM_REFERENCE_LONG_SIDE} *
                                                                        MAXIMUM_REFERENCE_LONG_SIDE *
                                                                        format::CAPTURE_PIXEL_BYTES;
constexpr float64 MAXIMUM_RECEIVER_DISTANCE_METRES = 2'000'000;
constexpr float64 PERCENT_SCALE = 100;
constexpr int32 PERCENT_DECIMALS = 3;
constexpr int32 RECEIVER_DECIMALS = 6;
constexpr float64 DEFAULT_EXPECTED_PERCENT = 50;
constexpr int32 MAXIMUM_DISPLAY_CHANNEL = 255;
constexpr int32 TINT_SECONDARY_DIVISOR = 3;
constexpr float64 RECEIVER_BORDER_FRACTION = 0.05;
constexpr float64 FRAME_ALIGNMENT_TOLERANCE = 1e-6;
constexpr float64 MINIMUM_BEAM_LENGTH_METRES = 1e-9;
constexpr float64 DEFAULT_BEAM_RADIUS_METRES = 0.01;
constexpr float64 DEFAULT_SLIT_WIDTH_METRES = 0.005;
constexpr float64 DEFAULT_SLIT_HEIGHT_METRES = 0.05;
constexpr float64 DEFAULT_SLIT_SEPARATION_METRES = 0.02;
constexpr int32 BEAM_DECIMALS = 9;
constexpr float64 MAXIMUM_SOURCE_POWER_WATTS = 1e9;
constexpr int32 DIFFRACTION_FORM_MAXIMUM_WIDTH = 720;
constexpr int32 DIFFRACTION_SETTING_LABEL_WIDTH = 192;
constexpr int32 GUIDE_WINDOW_WIDTH = 520;
constexpr int32 GUIDE_WINDOW_HEIGHT = 600;
constexpr int32 PRACTICE_WINDOW_WIDTH = 540;
constexpr int32 PRACTICE_WINDOW_HEIGHT = 210;
constexpr int32 PRACTICE_HEATMAP_WINDOW_HEIGHT = 450;
constexpr int32 PRACTICE_PREVIEW_WIDTH = 192;
constexpr float64 PRACTICE_ALTERNATE_PERCENT = 60;

enum class PowerModel : uint8
{
    ManualTransmission,
    KnifeEdge,
    SingleSlit,
    DoubleSlit,
};

struct GaussianFixture final
{
    PowerModel Model = PowerModel::ManualTransmission;
    float64 MaskRadiusMetres = 0;
    float64 ReceiverRadiusMetres = 0;
    float64 SlitWidthMetres = 0;
    float64 SlitHeightMetres = 0;
    float64 SlitSeparationMetres = 0;
    float64 EmittedWatts = 0;
};

uint32 ReadWord(const QByteArray& bytes, usize offset) noexcept
{
    return qFromLittleEndian<uint32>(bytes.constData() + offset);
}

float32 ReadFloat(const QByteArray& bytes, usize offset) noexcept
{
    return std::bit_cast<float32>(ReadWord(bytes, offset));
}

struct RawPowerCapture final
{
    QByteArray Bytes;
    StaticArray<float64, format::CAPTURE_MATRIX_VALUES> WorldToClip{};
    StaticArray<float32, format::CAPTURE_POSITION_VALUES> CameraWorld{};
    uint32 Width = 0;
    uint32 Height = 0;
    uint32 TargetSamples = 0;

    [[nodiscard]] bool ReadChannel(usize pixel, usize channel, float64& outValue) const noexcept
    {
        const usize offset = format::CAPTURE_HEADER_BYTES + pixel * format::CAPTURE_PIXEL_BYTES;
        const float32 value = ReadFloat(Bytes, offset + channel * sizeof(float32));
        if (std::isfinite(value) == false || value < 0 || ReadWord(Bytes, offset + SAMPLE_OFFSET) < TargetSamples)
        {
            return false;
        }
        outValue = static_cast<float64>(value);
        return true;
    }
};

bool ReadCapture(const QString& path, RawPowerCapture& outCapture, QString& outError)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false)
    {
        outError = QStringLiteral("Could not open %1. Choose a readable raw capture.").arg(path);
        return false;
    }
    const qint64 size = file.size();
    const QString exportHelp =
        QStringLiteral("In Capture images, finish the render, then use Save to write a .luhdr or .lurgcap file.");
    if (size < format::CAPTURE_HEADER_BYTES)
    {
        outError = QStringLiteral("Could not read %1 as a Ludus capture. %2").arg(path, exportHelp);
        return false;
    }
    if (size > static_cast<qint64>(MAXIMUM_FILE_BYTES))
    {
        outError = QStringLiteral("%1 is outside the capture size limits. Export a completed capture at up to %2 px.")
                       .arg(path)
                       .arg(MAXIMUM_REFERENCE_LONG_SIDE);
        return false;
    }
    outCapture.Bytes = file.read(size);
    const QByteArray& bytes = outCapture.Bytes;
    const bool isGraph = bytes.startsWith(QByteArrayView(format::CAPTURE_MAGIC, sizeof(format::CAPTURE_MAGIC)));
    const bool isReference = bytes.startsWith(QByteArrayView(REFERENCE_MAGIC, sizeof(REFERENCE_MAGIC)));
    if (bytes.size() != size || (isGraph == false && isReference == false) ||
        ReadWord(bytes, format::CAPTURE_VERSION_OFFSET) != format::CAPTURE_VERSION ||
        ReadWord(bytes, isGraph ? format::CAPTURE_HEADER_SIZE_OFFSET : REFERENCE_HEADER_SIZE_OFFSET) !=
            format::CAPTURE_HEADER_BYTES ||
        (isGraph == true && ReadWord(bytes, format::CAPTURE_PIXEL_SIZE_OFFSET) != format::CAPTURE_PIXEL_BYTES))
    {
        outError = QStringLiteral("Could not read %1 as a Ludus capture. %2").arg(path, exportHelp);
        return false;
    }

    const uint32 flags = ReadWord(bytes, isGraph ? format::CAPTURE_FLAGS_OFFSET : REFERENCE_FLAGS_OFFSET);
    constexpr uint32 GRAPH_INCOMPLETE_FLAGS =
        static_cast<uint32>(format::CaptureFlag::Partial) | static_cast<uint32>(format::CaptureFlag::Failed);
    const bool isIncomplete = (flags & (isGraph ? GRAPH_INCOMPLETE_FLAGS : REFERENCE_PARTIAL_FLAG)) != 0 ||
                              (isGraph == true && ReadWord(bytes, format::CAPTURE_FAILED_PIXELS_OFFSET) != 0);
    outCapture.TargetSamples = ReadWord(bytes, format::CAPTURE_TARGET_SAMPLES_OFFSET);
    outCapture.Width = ReadWord(bytes, format::CAPTURE_WIDTH_OFFSET);
    outCapture.Height = ReadWord(bytes, format::CAPTURE_HEIGHT_OFFSET);
    if (isIncomplete == true || outCapture.TargetSamples == 0 || outCapture.Width == 0 ||
        outCapture.Width > MAXIMUM_REFERENCE_LONG_SIDE || outCapture.Height == 0 ||
        outCapture.Height > MAXIMUM_REFERENCE_LONG_SIDE ||
        static_cast<usize>(size) !=
            format::CAPTURE_HEADER_BYTES + usize{outCapture.Width} * outCapture.Height * format::CAPTURE_PIXEL_BYTES)
    {
        outError =
            QStringLiteral("%1 is incomplete or invalid. Run the capture to completion and save it again.").arg(path);
        return false;
    }

    const usize matrixOffset = isGraph ? format::CAPTURE_WORLD_TO_CLIP_OFFSET : REFERENCE_MATRIX_OFFSET;
    const usize cameraOffset = isGraph ? format::CAPTURE_CAMERA_POSITION_OFFSET : REFERENCE_CAMERA_OFFSET;
    for (usize i = 0; i < outCapture.WorldToClip.GetSize(); ++i)
    {
        outCapture.WorldToClip[i] = static_cast<float64>(ReadFloat(bytes, matrixOffset + i * sizeof(float32)));
    }
    for (usize i = 0; i < outCapture.CameraWorld.GetSize(); ++i)
    {
        outCapture.CameraWorld[i] = ReadFloat(bytes, cameraOffset + i * sizeof(float32));
    }
    return true;
}

bool AreViewsEqual(const RawPowerCapture& first, const RawPowerCapture& second) noexcept
{
    if (first.Width != second.Width || first.Height != second.Height)
    {
        return false;
    }
    for (usize i = 0; i < first.WorldToClip.GetSize(); ++i)
    {
        if (first.WorldToClip[i] != second.WorldToClip[i] || std::isfinite(first.WorldToClip[i]) == false)
        {
            return false;
        }
    }
    for (usize i = 0; i < first.CameraWorld.GetSize(); ++i)
    {
        if (first.CameraWorld[i] != second.CameraWorld[i] || std::isfinite(first.CameraWorld[i]) == false)
        {
            return false;
        }
    }
    return true;
}

struct ReceiverPoint final
{
    float64 X = 0;
    float64 Y = 0;
};

class ReceiverProjection final
{
public:
    ReceiverProjection(const RawPowerCapture& capture, float64 receiverZWorld) noexcept
    {
        // The capture is column-major. Restrict the transform to one world XY plane.
        for (usize row = 0; row < CLIP_COMPONENTS; ++row)
        {
            mX[row] = capture.WorldToClip[row];
            mY[row] = capture.WorldToClip[row + CLIP_COMPONENTS];
            mConstant[row] = capture.WorldToClip[row + 2 * CLIP_COMPONENTS] * receiverZWorld +
                             capture.WorldToClip[row + (CLIP_COMPONENTS - 1) * CLIP_COMPONENTS];
        }
    }

    [[nodiscard]] bool ProjectCorner(float64 xNdc, float64 yNdc, ReceiverPoint& outPoint) const noexcept
    {
        constexpr usize X = 0;
        constexpr usize Y = 1;
        constexpr usize Z = 2;
        constexpr usize W = CLIP_COMPONENTS - 1;
        const float64 xFromX = mX[X] - xNdc * mX[W];
        const float64 xFromY = mY[X] - xNdc * mY[W];
        const float64 xConstant = mConstant[X] - xNdc * mConstant[W];
        const float64 yFromX = mX[Y] - yNdc * mX[W];
        const float64 yFromY = mY[Y] - yNdc * mY[W];
        const float64 yConstant = mConstant[Y] - yNdc * mConstant[W];
        const float64 determinant = xFromX * yFromY - yFromX * xFromY;
        if (determinant == 0 || std::isfinite(determinant) == false)
        {
            return false;
        }
        outPoint.X = (xFromY * yConstant - yFromY * xConstant) / determinant;
        outPoint.Y = (yFromX * xConstant - xFromX * yConstant) / determinant;
        const float64 depth = mX[Z] * outPoint.X + mY[Z] * outPoint.Y + mConstant[Z];
        const float64 weight = mX[W] * outPoint.X + mY[W] * outPoint.Y + mConstant[W];
        return std::isfinite(outPoint.X) && std::isfinite(outPoint.Y) && std::isfinite(weight) && weight > 0 &&
               depth >= 0 && depth <= weight;
    }

private:
    StaticArray<float64, CLIP_COMPONENTS> mX{};
    StaticArray<float64, CLIP_COMPONENTS> mY{};
    StaticArray<float64, CLIP_COMPONENTS> mConstant{};
};

float64
ComputeArea(ReceiverPoint topLeft, ReceiverPoint topRight, ReceiverPoint bottomRight, ReceiverPoint bottomLeft) noexcept
{
    return 0.5 * std::abs((bottomRight.X - topLeft.X) * (bottomLeft.Y - topRight.Y) -
                          (bottomRight.Y - topLeft.Y) * (bottomLeft.X - topRight.X));
}

// Normalized flux in one transverse interval of I(x,y) proportional to exp(-2 r² / w²).
float64 ComputeGaussianFraction(float64 lowerMetres, float64 upperMetres, float64 radiusMetres) noexcept
{
    const float64 scale = std::sqrt(2.0) / radiusMetres;
    if (lowerMetres >= 0)
    {
        return 0.5 * (std::erfc(lowerMetres * scale) - std::erfc(upperMetres * scale));
    }
    if (upperMetres <= 0)
    {
        return 0.5 * (std::erfc(-upperMetres * scale) - std::erfc(-lowerMetres * scale));
    }
    return 0.5 * (std::erf(upperMetres * scale) - std::erf(lowerMetres * scale));
}

float64 ComputeFixtureTransmission(const GaussianFixture& fixture) noexcept
{
    if (fixture.Model == PowerModel::KnifeEdge)
    {
        return 0.5;
    }
    const float64 halfWidth = fixture.SlitWidthMetres * 0.5;
    const float64 halfHeight = fixture.SlitHeightMetres * 0.5;
    const float64 vertical = ComputeGaussianFraction(-halfHeight, halfHeight, fixture.MaskRadiusMetres);
    if (fixture.Model == PowerModel::SingleSlit)
    {
        return vertical * ComputeGaussianFraction(-halfWidth, halfWidth, fixture.MaskRadiusMetres);
    }
    const float64 halfSeparation = fixture.SlitSeparationMetres * 0.5;
    const float64 opening =
        ComputeGaussianFraction(halfSeparation - halfWidth, halfSeparation + halfWidth, fixture.MaskRadiusMetres);
    return 2 * opening * vertical;
}

bool MeasureGaussianFrame(const ReceiverProjection& projection,
                          float64 xNdc,
                          float64 yNdc,
                          float64 radiusMetres,
                          float64& outCoverage) noexcept
{
    ReceiverPoint topLeft;
    ReceiverPoint topRight;
    ReceiverPoint bottomLeft;
    ReceiverPoint bottomRight;
    if (projection.ProjectCorner(-xNdc, yNdc, topLeft) == false ||
        projection.ProjectCorner(xNdc, yNdc, topRight) == false ||
        projection.ProjectCorner(-xNdc, -yNdc, bottomLeft) == false ||
        projection.ProjectCorner(xNdc, -yNdc, bottomRight) == false)
    {
        return false;
    }
    const float64 width = std::abs(topRight.X - topLeft.X);
    const float64 height = std::abs(bottomLeft.Y - topLeft.Y);
    if (width <= 0 || height <= 0 || std::abs(topLeft.Y - topRight.Y) > height * FRAME_ALIGNMENT_TOLERANCE ||
        std::abs(bottomLeft.Y - bottomRight.Y) > height * FRAME_ALIGNMENT_TOLERANCE ||
        std::abs(topLeft.X - bottomLeft.X) > width * FRAME_ALIGNMENT_TOLERANCE ||
        std::abs(topRight.X - bottomRight.X) > width * FRAME_ALIGNMENT_TOLERANCE)
    {
        return false;
    }
    const float64 xLow = qMin(topLeft.X, topRight.X);
    const float64 xHigh = qMax(topLeft.X, topRight.X);
    const float64 yLow = qMin(topLeft.Y, bottomLeft.Y);
    const float64 yHigh = qMax(topLeft.Y, bottomLeft.Y);
    outCoverage =
        ComputeGaussianFraction(xLow, xHigh, radiusMetres) * ComputeGaussianFraction(yLow, yHigh, radiusMetres);
    return true;
}

QString DescribeFixtureBudget(const GaussianFixture& fixture,
                              float64 expectedTransmission,
                              float64 escape,
                              float64 escapeBorder,
                              float64 openCoverage,
                              float64 controlBorderError,
                              float64 tolerance)
{
    const float64 absorbed = 1 - expectedTransmission;
    const float64 residual = expectedTransmission - escape;
    const auto formatPower = [&fixture](float64 fraction) {
        const QString percent = QStringLiteral("%1%").arg(fraction * PERCENT_SCALE, 0, 'f', PERCENT_DECIMALS);
        if (fixture.EmittedWatts <= 0)
        {
            return percent;
        }
        return QStringLiteral("%1 W (%2)").arg(fraction * fixture.EmittedWatts, 0, 'g', PERCENT_DECIMALS).arg(percent);
    };

    QString check;
    if (controlBorderError > tolerance)
    {
        check = QStringLiteral("The open control disagrees with the Gaussian beam at the frame border. "
                               "Check the receiver radius or the beam alignment.");
    }
    else if (residual < -tolerance)
    {
        check = QStringLiteral("The measured escape exceeds the transmitted budget.");
    }
    else if (1 - openCoverage > tolerance || escapeBorder > tolerance)
    {
        check = QStringLiteral("The frame may miss appreciable power. Widen the receiver and repeat the captures.");
    }
    else if (std::abs(residual) > tolerance)
    {
        check = QStringLiteral("Power is unaccounted for in this frame. Repeat with wider framing and finer sampling.");
    }
    else
    {
        check = QStringLiteral("The measured fixture budget closes within tolerance.");
    }
    return QStringLiteral("Emitted %1 · Absorbed by mask %2 · Escaped in frame %3\n"
                          "Unaccounted %4 · Escape in outer band %5 · Open beam coverage %6\n%7")
        .arg(formatPower(1),
             formatPower(absorbed),
             formatPower(escape),
             formatPower(residual),
             formatPower(escapeBorder))
        .arg(QStringLiteral("%1%").arg(openCoverage * PERCENT_SCALE, 0, 'f', PERCENT_DECIMALS), check);
}

struct PowerRequest final
{
    QString Candidate;
    QString Open;
    QString Expected;
    float64 ReceiverZWorld = 0;
    float64 ExpectedFraction = 0;
    float64 Tolerance = 0;
    usize Channel = 0;
    GaussianFixture Fixture;
};

struct PowerResult final
{
    QString Message;
    QImage Heatmap;
    bool HasMeasurement = false;
};

struct PowerPixel final
{
    float64 Candidate = 0;
    float64 Expected = 0;
};

// Thanks to Steinberg et al., A Free-Space Diffraction BSDF, supplemental Eq. S1.4,
// for the aperture/receiver balance. See scripts/check-render-power for the offline report.
PowerResult ComputePower(const PowerRequest& request)
{
    RawPowerCapture open;
    RawPowerCapture candidate;
    RawPowerCapture expected;
    const bool isFixture = request.Fixture.Model != PowerModel::ManualTransmission;
    const bool hasExpected = request.Expected.isEmpty() == false;
    if (request.Fixture.Model == PowerModel::DoubleSlit &&
        request.Fixture.SlitSeparationMetres < request.Fixture.SlitWidthMetres)
    {
        return {QStringLiteral("The two openings overlap. Set the slit centre separation at least to the slit width."),
                {}};
    }
    const float64 expectedTransmission =
        isFixture ? ComputeFixtureTransmission(request.Fixture) : request.ExpectedFraction;
    QString error;
    if (ReadCapture(request.Open, open, error) == false || ReadCapture(request.Candidate, candidate, error) == false ||
        (hasExpected == true && ReadCapture(request.Expected, expected, error) == false))
    {
        return {error, {}};
    }
    if (AreViewsEqual(open, candidate) == false || (hasExpected == true && AreViewsEqual(open, expected) == false))
    {
        return {
            QStringLiteral("The captures have different views. Save the captures from the same camera and resolution."),
            {}};
    }

    const ReceiverProjection projection(open, request.ReceiverZWorld);
    Array<ReceiverPoint> top;
    Array<ReceiverPoint> bottom;
    Array<PowerPixel> powers;
    if (top.TryResize(open.Width + 1) == false || bottom.TryResize(open.Width + 1) == false ||
        (hasExpected == true && powers.TryResize(usize{open.Width} * open.Height) == false))
    {
        return {QStringLiteral("Could not allocate the power report. Capture the images at a smaller resolution."), {}};
    }
    const auto projectRow = [&projection, &open](uint32 row, Array<ReceiverPoint>& outRow) {
        for (uint32 column = 0; column <= open.Width; ++column)
        {
            const float64 x = 2 * static_cast<float64>(column) / open.Width - 1;
            const float64 y = 1 - 2 * static_cast<float64>(row) / open.Height;
            if (projection.ProjectCorner(x, y, outRow[column]) == false)
            {
                return false;
            }
        }
        return true;
    };
    const QString projectionError = QStringLiteral("The receiver plane does not cover the view. Check the receiver’s "
                                                   "world Z position and the camera framing.");
    if (projectRow(0, top) == false)
    {
        return {projectionError, {}};
    }

    const uint32 borderWidth = static_cast<uint32>(std::ceil(open.Width * RECEIVER_BORDER_FRACTION));
    const uint32 borderHeight = static_cast<uint32>(std::ceil(open.Height * RECEIVER_BORDER_FRACTION));
    float64 openInnerPower = 0;
    float64 measuredInnerPower = 0;
    float64 openPower = 0;
    float64 measuredPower = 0;
    float64 expectedPower = 0;
    for (uint32 row = 0; row < open.Height; ++row)
    {
        if (projectRow(row + 1, bottom) == false)
        {
            return {projectionError, {}};
        }
        for (uint32 column = 0; column < open.Width; ++column)
        {
            const usize index = usize{row} * open.Width + column;
            const float64 area = ComputeArea(top[column], top[column + 1], bottom[column + 1], bottom[column]);
            if (area <= 0 || std::isfinite(area) == false)
            {
                return {projectionError, {}};
            }
            float64 openValue = 0;
            float64 candidateValue = 0;
            float64 expectedValue = 0;
            if (open.ReadChannel(index, request.Channel, openValue) == false ||
                candidate.ReadChannel(index, request.Channel, candidateValue) == false ||
                (hasExpected == true && expected.ReadChannel(index, request.Channel, expectedValue) == false))
            {
                return {
                    QStringLiteral("A pixel has invalid radiance or too few samples. Save completed linear captures."),
                    {}};
            }
            const float64 openPixelPower = openValue * area;
            const float64 measuredPixelPower = candidateValue * area;
            if (hasExpected == true)
            {
                powers[index].Candidate = measuredPixelPower;
                powers[index].Expected = expectedValue * area;
                expectedPower += powers[index].Expected;
            }
            openPower += openPixelPower;
            measuredPower += measuredPixelPower;
            if (row >= borderHeight && row < open.Height - borderHeight && column >= borderWidth &&
                column < open.Width - borderWidth)
            {
                openInnerPower += openPixelPower;
                measuredInnerPower += measuredPixelPower;
            }
        }
        qSwap(top, bottom);
    }
    if (openPower <= 0 || (hasExpected == true && expectedPower <= 0 && expectedTransmission > 0))
    {
        return {
            QStringLiteral("The render without the mask, or the reference pattern for positive transmission, is dark. "
                           "Check the source or select a lit channel."),
            {}};
    }

    float64 openCoverage = 1;
    float64 innerCoverage = 0;
    if (isFixture == true)
    {
        const float64 radius = request.Fixture.ReceiverRadiusMetres;
        const float64 innerX = 1 - 2 * static_cast<float64>(borderWidth) / open.Width;
        const float64 innerY = 1 - 2 * static_cast<float64>(borderHeight) / open.Height;
        if (MeasureGaussianFrame(projection, 1, 1, radius, openCoverage) == false ||
            (innerX > 0 && innerY > 0 &&
             MeasureGaussianFrame(projection, innerX, innerY, radius, innerCoverage) == false))
        {
            return {QStringLiteral("Gaussian budgets require a face-on receiver aligned with world X and Y. "
                                   "Align the camera with the receiver and recapture the inputs."),
                    {}};
        }
        if (openCoverage <= 0)
        {
            return {QStringLiteral("The frame misses the declared Gaussian beam. Centre the view on the beam "
                                   "or check its radius."),
                    {}};
        }
    }

    const float64 measuredFraction = measuredPower / openPower * openCoverage;
    if (std::isfinite(openPower) == false || std::isfinite(expectedPower) == false ||
        std::isfinite(measuredFraction * PERCENT_SCALE) == false)
    {
        return {
            QStringLiteral("The receiver power exceeds the supported range. Check the captures and receiver position."),
            {}};
    }

    QString message;
    if (isFixture == true)
    {
        const float64 escapeBorder = qMax(0.0, measuredPower - measuredInnerPower) / openPower * openCoverage;
        const float64 controlBorderError = std::abs(openInnerPower / openPower * openCoverage - innerCoverage);
        message = DescribeFixtureBudget(request.Fixture,
                                        expectedTransmission,
                                        measuredFraction,
                                        escapeBorder,
                                        openCoverage,
                                        controlBorderError,
                                        request.Tolerance);
    }
    else
    {
        const bool isWithinTolerance = std::abs(measuredFraction - expectedTransmission) <= request.Tolerance;
        message = QStringLiteral("%1 · Measured %2% · Expected %3% of unmasked power")
                      .arg(isWithinTolerance ? QStringLiteral("Within tolerance") : QStringLiteral("Outside tolerance"))
                      .arg(measuredFraction * PERCENT_SCALE, 0, 'f', PERCENT_DECIMALS)
                      .arg(expectedTransmission * PERCENT_SCALE, 0, 'f', PERCENT_DECIMALS);
    }
    if (hasExpected == false)
    {
        return {message, {}, true};
    }

    float64 fullScale = 0;
    float64 excess = 0;
    float64 deficit = 0;
    for (PowerPixel& pixel : powers)
    {
        const float64 expectedShare = expectedPower > 0 ? pixel.Expected / expectedPower : 0;
        pixel.Candidate = pixel.Candidate / openPower * openCoverage - expectedTransmission * expectedShare;
        if (pixel.Candidate > 0)
        {
            excess += pixel.Candidate;
        }
        else
        {
            deficit -= pixel.Candidate;
        }
        fullScale = qMax(fullScale, std::abs(pixel.Candidate));
    }

    QImage heatmap(static_cast<int32>(open.Width), static_cast<int32>(open.Height), QImage::Format_RGB32);
    if (heatmap.isNull() == true)
    {
        return {QStringLiteral("Could not allocate the heatmap. Capture the images at a smaller resolution."), {}};
    }
    for (uint32 row = 0; row < open.Height; ++row)
    {
        QRgb* output = reinterpret_cast<QRgb*>(heatmap.scanLine(static_cast<int32>(row)));
        for (uint32 column = 0; column < open.Width; ++column)
        {
            const float64 residual = powers[usize{row} * open.Width + column].Candidate;
            const int32 brightness =
                residual == 0 ? 0 : qMax(1, qRound(MAXIMUM_DISPLAY_CHANNEL * (std::abs(residual) / fullScale)));
            const int32 green = brightness * 2 / TINT_SECONDARY_DIVISOR;
            output[column] = residual >= 0 ? qRgb(brightness, green, 0) : qRgb(0, green, brightness);
        }
    }

    message += QStringLiteral("\nExcess %1% · Deficit %2% of %3 power")
                   .arg(excess * PERCENT_SCALE, 0, 'f', PERCENT_DECIMALS)
                   .arg(deficit * PERCENT_SCALE, 0, 'f', PERCENT_DECIMALS)
                   .arg(isFixture ? QStringLiteral("total beam") : QStringLiteral("unmasked"));
    return {message, heatmap, true};
}

bool RaiseDiffractionDialog(QWidget& inoutParent, const QString& name)
{
    QDialog* dialogOrNull = inoutParent.findChild<QDialog*>(name, Qt::FindDirectChildrenOnly);
    if (dialogOrNull == nullptr)
    {
        return false;
    }
    dialogOrNull->raise();
    dialogOrNull->activateWindow();
    return true;
}

void OpenDiffractionGuide(QWidget& inoutParent, QLabel& inoutStatus)
{
    const QString name = QStringLiteral("referenceDiffractionTutorial");
    if (RaiseDiffractionDialog(inoutParent, name) == true)
    {
        return;
    }
    QFile document(QStringLiteral(":/editor-help/diffraction-power.md"));
    if (document.open(QIODevice::ReadOnly) == false)
    {
        inoutStatus.setText(QStringLiteral("The bundled tutorial is missing. Repair or reinstall the Ludus Editor."));
        return;
    }
    QDialog* dialog = new QDialog(&inoutParent);
    dialog->setObjectName(name);
    dialog->setWindowTitle(QStringLiteral("Measure diffraction power"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    QVBoxLayout* layout = new QVBoxLayout(dialog);
    QTextBrowser* guide = new QTextBrowser(dialog);
    guide->setObjectName(QStringLiteral("referencePowerTutorialGuide"));
    guide->setAccessibleName(QStringLiteral("Diffraction power tutorial"));
    guide->setMarkdown(QString::fromUtf8(document.readAll()));
    layout->addWidget(guide);
    dialog->resize(GUIDE_WINDOW_WIDTH, GUIDE_WINDOW_HEIGHT);
    dialog->show();
}

QPixmap ReadPracticePreview(const QString& path)
{
    RawPowerCapture capture;
    QString error;
    if (ReadCapture(path, capture, error) == false)
    {
        return {};
    }
    QImage preview(static_cast<int32>(capture.Width), static_cast<int32>(capture.Height), QImage::Format_RGB32);
    if (preview.isNull() == true)
    {
        return {};
    }
    for (uint32 row = 0; row < capture.Height; ++row)
    {
        QRgb* output = reinterpret_cast<QRgb*>(preview.scanLine(static_cast<int32>(row)));
        for (uint32 column = 0; column < capture.Width; ++column)
        {
            float64 radiance = 0;
            if (capture.ReadChannel(usize{row} * capture.Width + column, 0, radiance) == false)
            {
                return {};
            }
            const int32 luma = qRound(qMin(radiance, 1.0) * MAXIMUM_DISPLAY_CHANNEL);
            output[column] = qRgb(luma, luma, luma);
        }
    }
    return QPixmap::fromImage(preview.scaledToWidth(PRACTICE_PREVIEW_WIDTH));
}

enum class PracticeStep : uint8
{
    Measure,
    ChangePrediction,
    ShowHeatmap,
    Restart,
};

void OpenDiffractionPractice(QWidget& inoutParent, QLabel& inoutStatus)
{
    const QString name = QStringLiteral("referenceDiffractionPractice");
    if (RaiseDiffractionDialog(inoutParent, name) == true)
    {
        return;
    }
    const QSharedPointer<ReferencePowerPractice> files = QSharedPointer<ReferencePowerPractice>::create();
    QString error;
    if (PrepareReferencePowerPractice(*files, error) == false)
    {
        inoutStatus.setText(error);
        return;
    }
    QDialog* dialog = new QDialog(&inoutParent);
    dialog->setObjectName(name);
    dialog->setWindowTitle(QStringLiteral("Diffraction practice"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    QVBoxLayout* layout = new QVBoxLayout(dialog);
    QHBoxLayout* previews = new QHBoxLayout;
    const auto addPreview = [dialog, previews](const QString& title, const QString& path) {
        QVBoxLayout* tile = new QVBoxLayout;
        tile->setAlignment(Qt::AlignTop);
        QLabel* image = new QLabel(dialog);
        image->setPixmap(ReadPracticePreview(path));
        image->setAccessibleName(title);
        tile->addWidget(new QLabel(title, dialog));
        tile->addWidget(image);
        previews->addLayout(tile);
    };
    addPreview(QStringLiteral("With mask"), files->Directory.filePath(files->MaskedFile));
    addPreview(QStringLiteral("Without mask"), files->Directory.filePath(files->UnmaskedFile));
    previews->addStretch(1);
    layout->addLayout(previews);

    QLabel* result = new QLabel(QStringLiteral("50% predicted"), dialog);
    result->setObjectName(QStringLiteral("referencePowerPracticeResult"));
    result->setWordWrap(true);
    layout->addWidget(result);
    QLabel* legend = new QLabel(QStringLiteral("Orange means more light · Blue means less"), dialog);
    legend->hide();
    layout->addWidget(legend);
    CapturedImageView* heatmap = new CapturedImageView(QStringLiteral("practice-power-error"), dialog);
    heatmap->setObjectName(QStringLiteral("referencePowerPracticeHeatmap"));
    heatmap->setAccessibleName(QStringLiteral("Diffraction power difference heatmap"));
    heatmap->hide();
    layout->addWidget(heatmap, 1);

    QPushButton* next = new QPushButton(QStringLiteral("Measure transmission"), dialog);
    next->setObjectName(QStringLiteral("referencePowerPracticeAction"));
    next->setProperty("visualRole", QStringLiteral("primary"));
    next->setDefault(true);
    layout->addWidget(next, 0, Qt::AlignLeft);
    QObject::connect(
        next,
        &QPushButton::clicked,
        dialog,
        [dialog, files, result, legend, heatmap, next, step = PracticeStep::Measure]() mutable {
            if (step == PracticeStep::Restart)
            {
                step = PracticeStep::Measure;
                heatmap->SetImage({});
                heatmap->hide();
                legend->hide();
                result->setText(QStringLiteral("50% predicted"));
                next->setText(QStringLiteral("Measure transmission"));
                dialog->resize(dialog->width(), PRACTICE_WINDOW_HEIGHT);
                return;
            }
            const float64 prediction =
                step == PracticeStep::ChangePrediction ? PRACTICE_ALTERNATE_PERCENT : DEFAULT_EXPECTED_PERCENT;
            const bool hasPattern = step == PracticeStep::ShowHeatmap;
            const PowerRequest request
            {
                .Candidate = files->Directory.filePath(files->MaskedFile),
                .Open = files->Directory.filePath(files->UnmaskedFile),
                .Expected = hasPattern ? files->Directory.filePath(files->PatternFile) : QString{},
                .ReceiverZWorld = -1,
                .ExpectedFraction = prediction / PERCENT_SCALE,
                .Tolerance = 1 / PERCENT_SCALE,
                .Fixture = {},
            };
            const PowerResult measurement = ComputePower(request);
            if (measurement.HasMeasurement == false)
            {
                result->setText(
                    QStringLiteral("%1\nReopen Practice to reload the sample captures.").arg(measurement.Message));
                return;
            }
            result->setText(measurement.Message);
            switch (step)
            {
                case PracticeStep::Measure:
                    step = PracticeStep::ChangePrediction;
                    next->setText(QStringLiteral("Try a 60% prediction"));
                    break;
                case PracticeStep::ChangePrediction:
                    step = PracticeStep::ShowHeatmap;
                    next->setText(QStringLiteral("Show where the light lands"));
                    break;
                case PracticeStep::ShowHeatmap:
                    step = PracticeStep::Restart;
                    heatmap->SetImage(measurement.Heatmap);
                    heatmap->show();
                    legend->show();
                    next->setText(QStringLiteral("Start over"));
                    dialog->resize(dialog->width(), qMax(dialog->height(), PRACTICE_HEATMAP_WINDOW_HEIGHT));
                    break;
                case PracticeStep::Restart:
                    break;
            }
        });
    dialog->resize(PRACTICE_WINDOW_WIDTH, PRACTICE_WINDOW_HEIGHT);
    dialog->show();
}
} // namespace

ReferencePowerView::ReferencePowerView(QWidget* parentOrNull) : QWidget(parentOrNull)
{
    setObjectName(QStringLiteral("referencePowerTab"));
    QScrollArea* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    QWidget* content = new QWidget;
    QVBoxLayout* page = new QVBoxLayout(this);
    page->setContentsMargins(0, 0, 0, 0);
    page->addWidget(scroll);

    QVBoxLayout* layout = new QVBoxLayout(content);
    layout->setSpacing(design::SPACING_SMALL);
    QWidget* setup = new QWidget(content);
    setup->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    setup->setMaximumWidth(DIFFRACTION_FORM_MAXIMUM_WIDTH);
    QHBoxLayout* setupRow = new QHBoxLayout;
    setupRow->addWidget(setup, 1);
    setupRow->addStretch();
    layout->addLayout(setupRow);
    QVBoxLayout* setupLayout = new QVBoxLayout(setup);
    setupLayout->setContentsMargins(0, 0, 0, 0);
    setupLayout->setSpacing(design::SPACING_SMALL);
    QLabel* purpose = new QLabel(QStringLiteral("Compare matching .luhdr or .lurgcap renders."), setup);
    purpose->setWordWrap(true);
    QHBoxLayout* heading = new QHBoxLayout;
    heading->addWidget(purpose, 1);
    QPushButton* openPractice = new QPushButton(QStringLiteral("Practice…"), setup);
    openPractice->setObjectName(QStringLiteral("openReferenceDiffractionPractice"));
    heading->addWidget(openPractice);
    QPushButton* openTutorial = new QPushButton(QStringLiteral("Tutorial…"), setup);
    openTutorial->setObjectName(QStringLiteral("openReferenceDiffractionTutorial"));
    heading->addWidget(openTutorial);
    setupLayout->addLayout(heading);
    setupLayout->addSpacing(design::SPACING_SMALL);

    QWidget* settings = new QWidget(setup);
    QVBoxLayout* measurementLayout = new QVBoxLayout(settings);
    measurementLayout->setContentsMargins(0, 0, 0, 0);
    QFormLayout* captures = new QFormLayout;
    captures->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    captures->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    captures->setHorizontalSpacing(design::SPACING_MEDIUM);
    measurementLayout->addLayout(captures);
    const auto addCapture = [settings, captures](const QString& label, const QString& name) {
        QWidget* picker = new QWidget(settings);
        picker->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        QHBoxLayout* row = new QHBoxLayout(picker);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(design::SPACING_SMALL);
        QLineEdit* path = new QLineEdit(picker);
        path->setObjectName(name);
        path->setAccessibleName(label);
        row->addWidget(path, 1);
        QLabel* caption = new QLabel(label, settings);
        caption->setMinimumWidth(DIFFRACTION_SETTING_LABEL_WIDTH);
        caption->setBuddy(path);
        captures->addRow(caption, picker);
        QPushButton* browse = new QPushButton(QStringLiteral("Browse…"), picker);
        browse->setAccessibleName(QStringLiteral("Browse for %1").arg(label));
        row->addWidget(browse);
        connect(browse, &QPushButton::clicked, picker, [picker, label, path]() {
            const QString selected =
                QFileDialog::getOpenFileName(picker,
                                             label,
                                             path->text(),
                                             QStringLiteral("Linear captures (*.luhdr *.lurgcap)"));
            if (selected.isEmpty() == false)
            {
                path->setText(selected);
            }
        });
        return path;
    };
    QLineEdit* candidate = addCapture(QStringLiteral("Render with mask"), QStringLiteral("powerMeasured"));
    QLineEdit* open = addCapture(QStringLiteral("Render without mask"), QStringLiteral("powerOpen"));
    QLineEdit* expected = addCapture(QStringLiteral("Reference pattern (optional)"), QStringLiteral("powerExpected"));
    candidate->setPlaceholderText(QStringLiteral("Capture to measure"));
    candidate->setToolTip(QStringLiteral("Save a completed capture of the scene with the mask in place."));
    open->setPlaceholderText(QStringLiteral("Baseline capture"));
    open->setToolTip(QStringLiteral("Render again with only the mask removed. Keep the light, camera, resolution and "
                                    "receiving surface fixed."));
    expected->setPlaceholderText(QStringLiteral("Add a heatmap"));
    expected->setToolTip(
        QStringLiteral("Use an independent diffraction capture that matches the masked scene and camera. "
                       "It shows where the light lands differently."));

    const auto addSetting = [settings, measurementLayout](const QString& name, QWidget* field, const QString& help) {
        QHBoxLayout* row = new QHBoxLayout;
        row->setSpacing(design::SPACING_MEDIUM);
        QLabel* label = new QLabel(name, settings);
        label->setMinimumWidth(DIFFRACTION_SETTING_LABEL_WIDTH);
        label->setBuddy(field);
        field->setAccessibleName(name);
        label->setToolTip(help);
        field->setToolTip(help);
        field->setAccessibleDescription(help);
        row->addWidget(label);
        row->addWidget(field);
        row->addStretch(1);
        measurementLayout->addLayout(row);
        return label;
    };

    QComboBox* model = new QComboBox(settings);
    model->setObjectName(QStringLiteral("referencePowerModel"));
    model->addItem(QStringLiteral("Enter a percentage"), static_cast<int32>(PowerModel::ManualTransmission));
    model->addItem(QStringLiteral("Gaussian knife edge"), static_cast<int32>(PowerModel::KnifeEdge));
    model->addItem(QStringLiteral("Gaussian single slit"), static_cast<int32>(PowerModel::SingleSlit));
    model->addItem(QStringLiteral("Gaussian double slit"), static_cast<int32>(PowerModel::DoubleSlit));
    QLabel* modelLabel = addSetting(QStringLiteral("How to predict power"), model, {});

    QDoubleSpinBox* receiverZ = new QDoubleSpinBox(settings);
    receiverZ->setObjectName(QStringLiteral("referencePowerReceiverZ"));
    receiverZ->setDecimals(RECEIVER_DECIMALS);
    receiverZ->setRange(-MAXIMUM_RECEIVER_DISTANCE_METRES, MAXIMUM_RECEIVER_DISTANCE_METRES);
    receiverZ->setValue(-1);
    receiverZ->setSuffix(QStringLiteral(" m"));
    addSetting(QStringLiteral("Receiver position (world Z)"),
               receiverZ,
               QStringLiteral("Z coordinate in metres of the flat surface catching the light."));
    QComboBox* channel = new QComboBox(settings);
    channel->addItems({QStringLiteral("Red"), QStringLiteral("Green"), QStringLiteral("Blue")});
    addSetting(QStringLiteral("Light colour (RGB)"),
               channel,
               QStringLiteral("Pick a channel that contains light in the render without the mask."));
    const auto makePercent = [settings](float64 value) {
        QDoubleSpinBox* field = new QDoubleSpinBox(settings);
        field->setDecimals(PERCENT_DECIMALS);
        field->setRange(0, PERCENT_SCALE);
        field->setValue(value);
        field->setSuffix(QStringLiteral("%"));
        return field;
    };
    QDoubleSpinBox* fraction = makePercent(DEFAULT_EXPECTED_PERCENT);
    fraction->setObjectName(QStringLiteral("referencePowerPredictedFraction"));
    QLabel* fractionLabel =
        addSetting(QStringLiteral("Predicted power through mask"),
                   fraction,
                   QStringLiteral("Share of unmasked power expected to get through. A straight edge "
                                  "through the centre of a symmetric beam gives 50%."));
    QDoubleSpinBox* tolerance = makePercent(1);
    QLabel* toleranceLabel = addSetting(QStringLiteral("Allowed difference"), tolerance, {});

    QFormLayout* form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    measurementLayout->addLayout(form);
    const auto addLength = [settings, form](const QString& label, const QString& name, float64 value) {
        QDoubleSpinBox* field = new QDoubleSpinBox(settings);
        field->setObjectName(name);
        field->setDecimals(BEAM_DECIMALS);
        field->setRange(MINIMUM_BEAM_LENGTH_METRES, MAXIMUM_RECEIVER_DISTANCE_METRES);
        field->setValue(value);
        field->setSuffix(QStringLiteral(" m"));
        form->addRow(label, field);
        return field;
    };
    QDoubleSpinBox* maskRadius =
        addLength(QStringLiteral("Beam radius at mask"), QStringLiteral("powerMaskRadius"), DEFAULT_BEAM_RADIUS_METRES);
    QDoubleSpinBox* receiverRadius = addLength(QStringLiteral("Open beam radius at receiver"),
                                               QStringLiteral("powerReceiverRadius"),
                                               DEFAULT_BEAM_RADIUS_METRES);
    const QString radiusHelp = QStringLiteral("Distance from the centred beam axis where irradiance drops to 1/e².");
    maskRadius->setToolTip(radiusHelp);
    receiverRadius->setToolTip(radiusHelp);
    QDoubleSpinBox* slitWidth =
        addLength(QStringLiteral("Slit width"), QStringLiteral("powerSlitWidth"), DEFAULT_SLIT_WIDTH_METRES);
    QDoubleSpinBox* slitHeight =
        addLength(QStringLiteral("Slit height"), QStringLiteral("powerSlitHeight"), DEFAULT_SLIT_HEIGHT_METRES);
    QDoubleSpinBox* slitSeparation = addLength(QStringLiteral("Slit centre separation"),
                                               QStringLiteral("powerSlitSeparation"),
                                               DEFAULT_SLIT_SEPARATION_METRES);
    QDoubleSpinBox* emitted = new QDoubleSpinBox(settings);
    emitted->setObjectName(QStringLiteral("powerEmittedWatts"));
    emitted->setDecimals(BEAM_DECIMALS);
    emitted->setRange(0, MAXIMUM_SOURCE_POWER_WATTS);
    emitted->setSuffix(QStringLiteral(" W"));
    emitted->setSpecialValueText(QStringLiteral("Relative power"));
    emitted->setToolTip(QStringLiteral("Optional independently calibrated beam power. Leave at Relative power to "
                                       "report each term as a share of the source."));
    form->addRow(QStringLiteral("Emitted power"), emitted);

    const auto updateModel = [form,
                              model,
                              fraction,
                              fractionLabel,
                              maskRadius,
                              receiverRadius,
                              slitWidth,
                              slitHeight,
                              slitSeparation,
                              emitted,
                              modelLabel,
                              tolerance,
                              toleranceLabel]() {
        const PowerModel selected = static_cast<PowerModel>(model->currentData().toInt());
        const bool isFixture = selected != PowerModel::ManualTransmission;
        const bool hasSlit = selected == PowerModel::SingleSlit || selected == PowerModel::DoubleSlit;
        fraction->setVisible(isFixture == false);
        fractionLabel->setVisible(isFixture == false);
        form->setRowVisible(receiverRadius, isFixture);
        form->setRowVisible(maskRadius, hasSlit);
        form->setRowVisible(slitWidth, hasSlit);
        form->setRowVisible(slitHeight, hasSlit);
        form->setRowVisible(slitSeparation, selected == PowerModel::DoubleSlit);
        form->setRowVisible(emitted, isFixture);
        const QString modelHelp =
            isFixture ? QStringLiteral("Predict power for a centred Gaussian beam and thin absorbing mask.")
                      : QStringLiteral("Use a prediction calculated independently of the test render.");
        modelLabel->setToolTip(modelHelp);
        model->setToolTip(modelHelp);
        model->setAccessibleDescription(modelHelp);
        const QString toleranceHelp =
            isFixture
                ? QStringLiteral("Percent of total beam power allowed for mismatch or power missing from the frame.")
                : QStringLiteral("Percentage points of unmasked power. At 50% with a 1% allowance, 49% to 51% passes.");
        toleranceLabel->setToolTip(toleranceHelp);
        tolerance->setToolTip(toleranceHelp);
        tolerance->setAccessibleDescription(toleranceHelp);
    };
    updateModel();
    connect(model, &QComboBox::currentIndexChanged, this, updateModel);

    QPushButton* measure = new QPushButton(QStringLiteral("Measure diffraction power"), settings);
    measure->setObjectName(QStringLiteral("measureReferencePower"));
    measure->setProperty("visualRole", QStringLiteral("primary"));
    QHBoxLayout* actions = new QHBoxLayout;
    actions->addWidget(measure);
    actions->addStretch(1);
    form->addRow(actions);
    setupLayout->addWidget(settings);

    QLabel* status = new QLabel(setup);
    status->setObjectName(QStringLiteral("referencePowerStatus"));
    status->setWordWrap(true);
    status->setTextFormat(Qt::PlainText);
    status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    setupLayout->addWidget(status);
    connect(openPractice, &QPushButton::clicked, this, [this, status]() { OpenDiffractionPractice(*this, *status); });
    connect(openTutorial, &QPushButton::clicked, this, [this, status]() { OpenDiffractionGuide(*this, *status); });
    QWidget* output = new QWidget(content);
    QVBoxLayout* outputLayout = new QVBoxLayout(output);
    outputLayout->setContentsMargins(0, 0, 0, 0);
    QLabel* legend = new QLabel(QStringLiteral("Orange indicates excess power, blue indicates a deficit, and black "
                                               "indicates a match."),
                                output);
    legend->hide();
    outputLayout->addWidget(legend);
    CapturedImageView* image = new CapturedImageView(QStringLiteral("power-error"), output);
    image->setObjectName(QStringLiteral("referencePowerImage"));
    image->setAccessibleName(QStringLiteral("Signed receiver power heatmap"));
    image->hide();
    outputLayout->addWidget(image, 1);
    layout->addWidget(output, 1);

    QFutureWatcher<PowerResult>* watcher = new QFutureWatcher<PowerResult>(this);
    connect(watcher, &QFutureWatcher<PowerResult>::finished, this, [watcher, settings, status, legend, image]() {
        const PowerResult result = watcher->result();
        status->setText(result.Message);
        image->SetImage(result.Heatmap);
        const bool hasHeatmap = result.Heatmap.isNull() == false;
        image->setVisible(hasHeatmap);
        legend->setVisible(hasHeatmap);
        settings->setEnabled(true);
    });
    connect(image, &CapturedImageView::SaveReported, status, &QLabel::setText);
    const auto updateInputs = [candidate, open, measure, image, legend, status]() {
        image->SetImage({});
        image->hide();
        legend->hide();
        const bool hasMaskedCapture = candidate->text().trimmed().isEmpty() == false;
        const bool hasUnobstructedCapture = open->text().trimmed().isEmpty() == false;
        measure->setEnabled(hasMaskedCapture == true && hasUnobstructedCapture == true);
        if (hasMaskedCapture == false || hasUnobstructedCapture == false)
        {
            status->setText(QStringLiteral("Choose both renders to start."));
        }
        else
        {
            status->clear();
        }
    };
    updateInputs();
    for (QLineEdit* path : {candidate, open, expected})
    {
        connect(path, &QLineEdit::textChanged, this, updateInputs);
    }
    for (QDoubleSpinBox* field :
         {receiverZ, fraction, tolerance, maskRadius, receiverRadius, slitWidth, slitHeight, slitSeparation, emitted})
    {
        connect(field, &QDoubleSpinBox::valueChanged, this, updateInputs);
    }
    connect(channel, &QComboBox::currentIndexChanged, this, updateInputs);
    connect(model, &QComboBox::currentIndexChanged, this, updateInputs);
    connect(measure,
            &QPushButton::clicked,
            this,
            [candidate,
             open,
             expected,
             receiverZ,
             fraction,
             tolerance,
             channel,
             status,
             settings,
             watcher,
             updateInputs,
             model,
             maskRadius,
             receiverRadius,
             slitWidth,
             slitHeight,
             slitSeparation,
             emitted]() {
                const PowerRequest request
                {
                    .Candidate = candidate->text().trimmed(),
                    .Open = open->text().trimmed(),
                    .Expected = expected->text().trimmed(),
                    .ReceiverZWorld = receiverZ->value(),
                    .ExpectedFraction = fraction->value() / PERCENT_SCALE,
                    .Tolerance = tolerance->value() / PERCENT_SCALE,
                    .Channel = static_cast<usize>(channel->currentIndex()),
                    .Fixture =
                    {
                        .Model = static_cast<PowerModel>(model->currentData().toInt()),
                        .MaskRadiusMetres = maskRadius->value(),
                        .ReceiverRadiusMetres = receiverRadius->value(),
                        .SlitWidthMetres = slitWidth->value(),
                        .SlitHeightMetres = slitHeight->value(),
                        .SlitSeparationMetres = slitSeparation->value(),
                        .EmittedWatts = emitted->value(),
                    },
                };
                updateInputs();
                settings->setEnabled(false);
                status->setText(QStringLiteral("Measuring receiver power…"));
                watcher->setFuture(QtConcurrent::run([request]() { return ComputePower(request); }));
            });
    scroll->setWidget(content);
}
} // namespace ludus::editor
