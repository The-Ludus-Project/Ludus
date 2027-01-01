#include "internal/reference_power_view.h"

#include "design_tokens.h"
#include "internal/captured_image_view.h"
#include "internal/preview_viewport.h"
#include "internal/reference_capture_window.h"
#include "internal/reference_comparison.h"
#include "internal/viewport_reference_capture.h"

#include <ludus/content/render_graph_format/capture.h>
#include <ludus/foundation/base/assert.hpp>
#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <QCheckBox>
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
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSharedPointer>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QToolButton>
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
constexpr int32 MAXIMUM_DISPLAY_CHANNEL = 255;
/// Smallest drawn fraction, so every residual that is not zero keeps one colour level.
constexpr float64 MINIMUM_DISPLAY_FRACTION = 1.0 / MAXIMUM_DISPLAY_CHANNEL;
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
constexpr int32 RECEIVER_PICK_DIGITS = 9;
enum class PowerModel : uint8
{
    MeasureTransmission,
    ManualTransmission,
    KnifeEdge,
    SingleSlit,
    DoubleSlit,
};

enum class PowerChannel : uint8
{
    Red,
    Green,
    Blue,
    RgbTotal,
};

QString GetPowerChannelName(PowerChannel channel)
{
    switch (channel)
    {
        case PowerChannel::Red:
            return QStringLiteral("Red");
        case PowerChannel::Green:
            return QStringLiteral("Green");
        case PowerChannel::Blue:
            return QStringLiteral("Blue");
        case PowerChannel::RgbTotal:
            return QStringLiteral("RGB total");
    }
    return {};
}

bool IsGaussianModel(PowerModel model) noexcept
{
    return model != PowerModel::MeasureTransmission && model != PowerModel::ManualTransmission;
}

bool TryReadNumber(const QLineEdit& field, float64 minimum, float64 maximum, float64& outValue)
{
    bool isNumber = false;
    const float64 value = field.text().toDouble(&isNumber);
    if (isNumber == false || std::isfinite(value) == false || value < minimum || value > maximum)
    {
        return false;
    }
    outValue = value;
    return true;
}

struct GaussianFixture final
{
    PowerModel Model = PowerModel::MeasureTransmission;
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

    [[nodiscard]] bool ReadPower(usize pixel, PowerChannel channel, float64& outValue) const noexcept
    {
        if (channel != PowerChannel::RgbTotal)
        {
            return ReadChannel(pixel, static_cast<usize>(channel), outValue);
        }
        float64 total = 0;
        for (usize component = 0; component < RADIANCE_CHANNELS; ++component)
        {
            float64 value = 0;
            if (ReadChannel(pixel, component, value) == false)
            {
                return false;
            }
            total += value;
        }
        outValue = total;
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

struct PowerCaptureFile final
{
    QString Path;
    // Session captures must remain on disk until the measurement worker has finished reading them.
    QSharedPointer<QTemporaryDir> Directory;
};

class PowerCaptureInput final : public QWidget
{
public:
    PowerCaptureInput(const QString& label,
                      const QString& name,
                      const QString& placeholder,
                      const QString& help,
                      const QString& captureButtonName)
        : mField(new QLineEdit(this)), mLoadButton(new QPushButton(QStringLiteral("Load file…"), this))
    {
        QHBoxLayout* row = new QHBoxLayout(this);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(design::SPACING_SMALL);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        mField->setObjectName(name);
        mField->setAccessibleName(label);
        mField->setAccessibleDescription(help);
        mField->setToolTip(help);
        mField->setPlaceholderText(placeholder);
        row->addWidget(mField, 1);
        if (captureButtonName.isEmpty() == false)
        {
            mCaptureButtonOrNull = new QPushButton(QStringLiteral("Capture here"), this);
            mCaptureButtonOrNull->setObjectName(captureButtonName);
            mCaptureButtonOrNull->setAccessibleName(QStringLiteral("Capture %1 from the viewport").arg(label));
            mCaptureButtonOrNull->setToolTip(help);
            row->addWidget(mCaptureButtonOrNull);
        }
        mLoadButton->setAccessibleName(QStringLiteral("Load a file for %1").arg(label));
        row->addWidget(mLoadButton);
        connect(mField, &QLineEdit::textEdited, this, [this]() { mCaptured = {}; });
    }

    [[nodiscard]] bool ChooseFile()
    {
        const PowerCaptureFile current = GetFile();
        const QString selected =
            QFileDialog::getOpenFileName(this,
                                         mField->accessibleName(),
                                         current.Directory.isNull() == true ? current.Path : QString{},
                                         QStringLiteral("Linear captures (*.luhdr *.lurgcap)"));
        if (selected.isEmpty() == true)
        {
            return false;
        }
        if (selected != current.Path || current.Directory.isNull() == true)
        {
            mCaptured = {};
            mField->setText(selected);
        }
        return true;
    }

    [[nodiscard]] LUDUS_INLINE QPushButton* GetLoadButton() const noexcept
    {
        return mLoadButton;
    }

    [[nodiscard]] PowerCaptureFile GetFile() const
    {
        const QString text = mField->text().trimmed();
        return mCaptured.Directory.isNull() == false && text == getCapturedLabel()
                   ? mCaptured
                   : PowerCaptureFile{ .Path = text, .Directory = {} };
    }

    void SetCapturedFile(const QString& path, const QSharedPointer<QTemporaryDir>& directory)
    {
        mCaptured = { .Path = path, .Directory = directory };
        mField->setText(getCapturedLabel());
        mField->setCursorPosition(0);
    }

    [[nodiscard]] LUDUS_INLINE QLineEdit* GetField() const noexcept
    {
        return mField;
    }
    [[nodiscard]] LUDUS_INLINE QPushButton* GetCaptureButtonOrNull() const noexcept
    {
        return mCaptureButtonOrNull;
    }
    [[nodiscard]] LUDUS_INLINE bool HasPendingCapture() const noexcept
    {
        return mHasPendingCapture;
    }
    LUDUS_INLINE void SetPendingCapture(bool hasPendingCapture) noexcept
    {
        mHasPendingCapture = hasPendingCapture;
    }

private:
    [[nodiscard]] static QString getCapturedLabel()
    {
        return QStringLiteral("Captured from viewport");
    }
    QLineEdit* mField;
    QPushButton* mLoadButton;
    QPushButton* mCaptureButtonOrNull = nullptr;
    PowerCaptureFile mCaptured;
    bool mHasPendingCapture = false;
};

struct PowerRequest final
{
    PowerCaptureFile Candidate;
    PowerCaptureFile Open;
    QString Expected;
    float64 ReceiverZWorld = 0;
    float64 ExpectedFraction = 0;
    float64 Tolerance = 0;
    PowerChannel Channel = PowerChannel::RgbTotal;
    GaussianFixture Fixture;
};

struct PowerMaskSelection final
{
    QString ObjectId;
    QByteArray WorldIdentity;
    QSharedPointer<QTemporaryDir> PendingDirectory;
    PowerRequest PendingRequest;
};

struct PowerResult final
{
    QString Message;
    QImage Heatmap;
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
    const bool isFixture = IsGaussianModel(request.Fixture.Model);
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
    if (ReadCapture(request.Open.Path, open, error) == false ||
        ReadCapture(request.Candidate.Path, candidate, error) == false ||
        (hasExpected == true && ReadCapture(request.Expected, expected, error) == false))
    {
        return {error, {}};
    }
    if (AreViewsEqual(open, candidate) == false || (hasExpected == true && AreViewsEqual(open, expected) == false))
    {
        return {
            QStringLiteral(
                "The captures have different views. Capture or load both inputs with the same camera and resolution."),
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
            if (open.ReadPower(index, request.Channel, openValue) == false ||
                candidate.ReadPower(index, request.Channel, candidateValue) == false ||
                (hasExpected == true && expected.ReadPower(index, request.Channel, expectedValue) == false))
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
        return {QStringLiteral("The capture without the mesh or the reference pattern has no light to compare. "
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
    else if (request.Fixture.Model == PowerModel::ManualTransmission)
    {
        const bool isWithinTolerance = std::abs(measuredFraction - expectedTransmission) <= request.Tolerance;
        message = QStringLiteral("%1 · With mesh %2% · Expected %3% of the light without mesh")
                      .arg(isWithinTolerance ? QStringLiteral("Within tolerance") : QStringLiteral("Outside tolerance"))
                      .arg(measuredFraction * PERCENT_SCALE, 0, 'f', PERCENT_DECIMALS)
                      .arg(expectedTransmission * PERCENT_SCALE, 0, 'f', PERCENT_DECIMALS);
    }
    else
    {
        message = QStringLiteral("%1% as much light in frame with the mesh as without it · %2")
                      .arg(measuredFraction * PERCENT_SCALE, 0, 'f', PERCENT_DECIMALS)
                      .arg(GetPowerChannelName(request.Channel));
    }
    if (hasExpected == false)
    {
        return {message, {}};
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
            const float64 fraction = residual == 0 ? 0 : qMax(MINIMUM_DISPLAY_FRACTION, std::abs(residual) / fullScale);
            output[column] = GetSignedDifferenceColour(residual >= 0 ? fraction : -fraction);
        }
    }

    message += QStringLiteral("\nExcess %1% · Deficit %2% of %3")
                   .arg(excess * PERCENT_SCALE, 0, 'f', PERCENT_DECIMALS)
                   .arg(deficit * PERCENT_SCALE, 0, 'f', PERCENT_DECIMALS)
                   .arg(isFixture ? QStringLiteral("total beam power") : QStringLiteral("light without the mesh"));
    return {message, heatmap};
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
    dialog->setWindowTitle(QStringLiteral("Compare surface light"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    QVBoxLayout* layout = new QVBoxLayout(dialog);
    QTextBrowser* guide = new QTextBrowser(dialog);
    guide->setObjectName(QStringLiteral("referencePowerTutorialGuide"));
    guide->setAccessibleName(QStringLiteral("Surface light comparison guide"));
    guide->setMarkdown(QString::fromUtf8(document.readAll()));
    layout->addWidget(guide);
    dialog->resize(GUIDE_WINDOW_WIDTH, GUIDE_WINDOW_HEIGHT);
    dialog->show();
}

} // namespace

ReferencePowerView::ReferencePowerView(QTabWidget& inoutWorkflows,
                                       QWidget& inoutCapturePage,
                                       ReferenceCaptureWindow& inoutCaptureWindow,
                                       PreviewViewport* viewportOrNull)
    : QWidget(&inoutWorkflows)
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
    QWidget* setup = new QWidget(content);
    setup->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    setup->setMaximumWidth(DIFFRACTION_FORM_MAXIMUM_WIDTH);
    QHBoxLayout* setupRow = new QHBoxLayout;
    setupRow->addWidget(setup, 1);
    setupRow->addStretch();
    layout->addLayout(setupRow);
    QVBoxLayout* setupLayout = new QVBoxLayout(setup);
    setupLayout->setContentsMargins(0, 0, 0, 0);
    setupLayout->setSpacing(design::SPACING_MEDIUM);

    QLabel* captureSettings = new QLabel(QStringLiteral("<a href='capture'>Capture settings</a>"), setup);
    captureSettings->setObjectName(QStringLiteral("referencePowerCaptureLink"));
    captureSettings->setTextInteractionFlags(Qt::TextBrowserInteraction);
    connect(captureSettings, &QLabel::linkActivated, this, [&inoutWorkflows, &inoutCapturePage]() {
        inoutWorkflows.setCurrentWidget(&inoutCapturePage);
    });
    QLabel* guide = new QLabel(QStringLiteral("<a href='guide'>Guide</a>"), setup);
    guide->setObjectName(QStringLiteral("openReferenceDiffractionTutorial"));
    guide->setTextInteractionFlags(Qt::TextBrowserInteraction);
    QLabel* instructions = new QLabel(
        viewportOrNull != nullptr ? QStringLiteral("Compare light reaching the same surface with and without one mesh.")
                                  : QStringLiteral("Use matching captures with and without the same mesh."),
        setup);
    instructions->setWordWrap(true);
    QHBoxLayout* header = new QHBoxLayout;
    header->addWidget(instructions, 1);
    header->addWidget(captureSettings);
    header->addWidget(guide);
    setupLayout->addLayout(header);

    QWidget* settings = new QWidget(setup);
    QVBoxLayout* settingsLayout = new QVBoxLayout(settings);
    settingsLayout->setContentsMargins(0, 0, 0, 0);
    const auto makeForm = []() {
        QFormLayout* form = new QFormLayout;
        form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
        form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        form->setHorizontalSpacing(design::SPACING_MEDIUM);
        return form;
    };
    const auto addDisclosure = [settings,
                                settingsLayout](QWidget& inoutFields, const QString& label, const QString& name) {
        QToolButton* button = new QToolButton(settings);
        button->setObjectName(name);
        button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        button->setArrowType(Qt::RightArrow);
        button->setText(label);
        button->setCheckable(true);
        settingsLayout->addWidget(button, 0, Qt::AlignLeft);
        inoutFields.hide();
        settingsLayout->addWidget(&inoutFields);
        connect(button, &QToolButton::toggled, &inoutFields, [button, &inoutFields](bool isExpanded) {
            button->setArrowType(isExpanded ? Qt::DownArrow : Qt::RightArrow);
            inoutFields.setVisible(isExpanded);
        });
        return button;
    };
    const auto addField = [](QFormLayout& inoutForm, const QString& name, QWidget& inoutField, const QString& help) {
        QLabel* caption = new QLabel(name);
        caption->setMinimumWidth(DIFFRACTION_SETTING_LABEL_WIDTH);
        caption->setBuddy(&inoutField);
        caption->setToolTip(help);
        inoutField.setAccessibleName(name);
        inoutField.setAccessibleDescription(help);
        inoutField.setToolTip(help);
        inoutForm.addRow(caption, &inoutField);
    };
    const auto addCapture = [&addField](QFormLayout& inoutForm,
                                        const QString& label,
                                        const QString& name,
                                        const QString& placeholder,
                                        const QString& help,
                                        const QString& captureButtonName) {
        PowerCaptureInput* input = new PowerCaptureInput(label, name, placeholder, help, captureButtonName);
        addField(inoutForm, label, *input, help);
        QLabel* captionOrNull = qobject_cast<QLabel*>(inoutForm.labelForField(input));
        if (captionOrNull != nullptr)
        {
            captionOrNull->setBuddy(input->GetField());
        }
        return input;
    };

    QLineEdit* maskNameOrNull = nullptr;
    QPushButton* pickMaskOrNull = nullptr;
    if (viewportOrNull != nullptr)
    {
        QWidget* maskPicker = new QWidget(settings);
        QHBoxLayout* row = new QHBoxLayout(maskPicker);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(design::SPACING_SMALL);
        maskNameOrNull = new QLineEdit(maskPicker);
        maskNameOrNull->setObjectName(QStringLiteral("referencePowerMaskName"));
        maskNameOrNull->setAccessibleName(QStringLiteral("Selected mesh to omit"));
        maskNameOrNull->setPlaceholderText(QStringLiteral("No mesh selected"));
        maskNameOrNull->setReadOnly(true);
        row->addWidget(maskNameOrNull, 1);
        pickMaskOrNull = new QPushButton(QStringLiteral("Pick mesh"), maskPicker);
        pickMaskOrNull->setObjectName(QStringLiteral("pickReferencePowerMask"));
        pickMaskOrNull->setAccessibleName(QStringLiteral("Pick the mesh to omit in the viewport"));
        pickMaskOrNull->setToolTip(QStringLiteral("Click the mesh that should be omitted from the second render."));
        row->addWidget(pickMaskOrNull);
        QFormLayout* maskForm = makeForm();
        settingsLayout->addLayout(maskForm);
        addField(*maskForm,
                 QStringLiteral("Mesh to omit"),
                 *maskPicker,
                 QStringLiteral("Ludus omits this mesh from the second capture when you measure."));
    }
    QFormLayout* receiverForm = makeForm();
    settingsLayout->addLayout(receiverForm);
    QWidget* captureFields = new QWidget(settings);
    QToolButton* loadCaptures = addDisclosure(*captureFields,
                                              QStringLiteral("Load existing captures"),
                                              QStringLiteral("referencePowerLoadCaptures"));
    QFormLayout* captures = makeForm();
    captures->setContentsMargins(0, 0, 0, 0);
    captureFields->setLayout(captures);
    PowerCaptureInput* candidate =
        addCapture(*captures,
                   QStringLiteral("With mesh"),
                   QStringLiteral("powerMeasured"),
                   QStringLiteral("Selected mesh in place"),
                   QStringLiteral("Capture the World with the selected mesh in place, or load that capture."),
                   QStringLiteral("capturePowerWithMask"));
    PowerCaptureInput* open = addCapture(
        *captures,
        QStringLiteral("Without mesh"),
        QStringLiteral("powerOpen"),
        QStringLiteral("Same setup, mesh omitted"),
        QStringLiteral(
            "Omit only the selected mesh. Keep the other meshes, lights, camera, and receiving surface fixed."),
        QStringLiteral("capturePowerWithoutMask"));
    QWidget* receiverPicker = new QWidget(settings);
    QHBoxLayout* receiverRow = new QHBoxLayout(receiverPicker);
    receiverRow->setContentsMargins(0, 0, 0, 0);
    receiverRow->setSpacing(design::SPACING_SMALL);
    QLineEdit* receiverName = new QLineEdit(receiverPicker);
    receiverName->setObjectName(QStringLiteral("referencePowerReceiverName"));
    receiverName->setAccessibleName(QStringLiteral("Selected receiving surface"));
    receiverName->setPlaceholderText(QStringLiteral("No surface selected"));
    receiverName->setReadOnly(true);
    receiverRow->addWidget(receiverName, 1);
    const QString receiverHelp = QStringLiteral("Pick the flat face where you want to measure the light.");
    receiverName->setToolTip(receiverHelp);
    addField(*receiverForm, QStringLiteral("Receiving surface"), *receiverPicker, receiverHelp);
    QLabel* receiverLabelOrNull = qobject_cast<QLabel*>(receiverForm->labelForField(receiverPicker));
    if (receiverLabelOrNull != nullptr)
    {
        receiverLabelOrNull->setBuddy(receiverName);
    }

    QWidget* optionFields = new QWidget(settings);
    QToolButton* options =
        addDisclosure(*optionFields, QStringLiteral("Optional settings"), QStringLiteral("referencePowerOptions"));
    QFormLayout* form = makeForm();
    form->setContentsMargins(0, 0, 0, 0);
    optionFields->setLayout(form);
    QLineEdit* receiverZ = new QLineEdit(optionFields);
    receiverZ->setObjectName(QStringLiteral("referencePowerReceiverZ"));
    receiverZ->setPlaceholderText(QStringLiteral("Enter world Z manually"));
    addField(*form,
             QStringLiteral("World Z (m)"),
             *receiverZ,
             QStringLiteral("Set the receiving plane by coordinate. Selecting a face also fills in this value."));
    receiverZ->setAccessibleName(QStringLiteral("Receiving plane world Z in metres"));
    connect(receiverZ, &QLineEdit::textChanged, receiverName, [receiverZ, receiverName]() {
        float64 entered = 0;
        const bool hasPlane =
            TryReadNumber(*receiverZ, -MAXIMUM_RECEIVER_DISTANCE_METRES, MAXIMUM_RECEIVER_DISTANCE_METRES, entered);
        receiverName->setText(hasPlane == true ? QStringLiteral("Manual plane") : QString{});
    });
    if (viewportOrNull != nullptr)
    {
        QCheckBox* separate = new QCheckBox(QStringLiteral("Capture inputs separately"), optionFields);
        separate->setObjectName(QStringLiteral("capturePowerInputsSeparately"));
        separate->setToolTip(QStringLiteral("Show individual Capture here buttons for a manually prepared pair."));
        form->addRow(separate);
        QPushButton* maskedOrNull = candidate->GetCaptureButtonOrNull();
        QPushButton* unmaskedOrNull = open->GetCaptureButtonOrNull();
        LUDUS_REQUIRE(maskedOrNull != nullptr && unmaskedOrNull != nullptr);
        maskedOrNull->hide();
        unmaskedOrNull->hide();
        connect(separate, &QCheckBox::toggled, this, [maskedOrNull, unmaskedOrNull, loadCaptures](bool shouldShow) {
            maskedOrNull->setVisible(shouldShow);
            unmaskedOrNull->setVisible(shouldShow);
            if (shouldShow == true)
            {
                loadCaptures->setChecked(true);
            }
        });
    }

    QComboBox* model = new QComboBox(optionFields);
    model->setObjectName(QStringLiteral("referencePowerModel"));
    model->addItem(QStringLiteral("Measure only"), static_cast<int32>(PowerModel::MeasureTransmission));
    model->addItem(QStringLiteral("Enter a prediction"), static_cast<int32>(PowerModel::ManualTransmission));
    model->addItem(QStringLiteral("Gaussian knife edge"), static_cast<int32>(PowerModel::KnifeEdge));
    model->addItem(QStringLiteral("Gaussian single slit"), static_cast<int32>(PowerModel::SingleSlit));
    model->addItem(QStringLiteral("Gaussian double slit"), static_cast<int32>(PowerModel::DoubleSlit));
    addField(*form,
             QStringLiteral("Comparison"),
             *model,
             QStringLiteral("Compare with an independent prediction or a Gaussian beam model."));

    QComboBox* channel = new QComboBox(optionFields);
    channel->setObjectName(QStringLiteral("referencePowerChannel"));
    for (PowerChannel colour : {PowerChannel::RgbTotal, PowerChannel::Red, PowerChannel::Green, PowerChannel::Blue})
    {
        channel->addItem(GetPowerChannelName(colour), static_cast<int32>(colour));
    }
    addField(*form,
             QStringLiteral("Light colour"),
             *channel,
             QStringLiteral("RGB total sums the three linear channels. Select a single channel to isolate it."));

    QLineEdit* fraction = new QLineEdit(optionFields);
    fraction->setObjectName(QStringLiteral("referencePowerPredictedFraction"));
    fraction->setPlaceholderText(QStringLiteral("Independently predicted percentage"));
    addField(*form,
             QStringLiteral("Expected light with mesh (%)"),
             *fraction,
             QStringLiteral("Enter the expected percentage relative to the capture without the mesh."));

    QDoubleSpinBox* tolerance = new QDoubleSpinBox(optionFields);
    tolerance->setDecimals(PERCENT_DECIMALS);
    tolerance->setRange(0, PERCENT_SCALE);
    tolerance->setValue(1);
    tolerance->setSuffix(QStringLiteral(" %"));
    addField(*form,
             QStringLiteral("Allowed difference"),
             *tolerance,
             QStringLiteral("A 50% prediction with a 1 percentage point allowance passes from 49% to 51%."));

    PowerCaptureInput* expectedInput =
        addCapture(*form,
                   QStringLiteral("Reference pattern (optional)"),
                   QStringLiteral("powerExpected"),
                   QStringLiteral("Independent capture for a heatmap"),
                   QStringLiteral("Use a matching capture with the mesh from an independent renderer."),
                   {});
    QLineEdit* expected = expectedInput->GetField();
    connect(expectedInput->GetLoadButton(), &QPushButton::clicked, expectedInput, [expectedInput]() {
        static_cast<void>(expectedInput->ChooseFile());
    });

    const auto addLength = [optionFields, form, &addField](const QString& label, const QString& name, float64 value) {
        QDoubleSpinBox* field = new QDoubleSpinBox(optionFields);
        field->setObjectName(name);
        field->setDecimals(BEAM_DECIMALS);
        field->setRange(MINIMUM_BEAM_LENGTH_METRES, MAXIMUM_RECEIVER_DISTANCE_METRES);
        field->setValue(value);
        field->setSuffix(QStringLiteral(" m"));
        addField(*form, label, *field, {});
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
    QDoubleSpinBox* emitted = new QDoubleSpinBox(optionFields);
    emitted->setObjectName(QStringLiteral("powerEmittedWatts"));
    emitted->setDecimals(BEAM_DECIMALS);
    emitted->setRange(0, MAXIMUM_SOURCE_POWER_WATTS);
    emitted->setSuffix(QStringLiteral(" W"));
    emitted->setSpecialValueText(QStringLiteral("Relative power"));
    addField(*form,
             QStringLiteral("Emitted power"),
             *emitted,
             QStringLiteral("Enter calibrated watts or measure each term as a share of the source."));

    QPushButton* measure = new QPushButton(settings);
    measure->setObjectName(QStringLiteral("measureReferencePower"));
    measure->setProperty("visualRole", QStringLiteral("primary"));
    settingsLayout->addWidget(measure, 0, Qt::AlignLeft);
    setupLayout->addWidget(settings);

    QLabel* status = new QLabel(setup);
    status->setObjectName(QStringLiteral("referencePowerStatus"));
    status->setWordWrap(true);
    status->setTextFormat(Qt::PlainText);
    status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    setupLayout->addWidget(status);
    QHBoxLayout* captureFeedback = new QHBoxLayout;
    QProgressBar* captureProgress = new QProgressBar(setup);
    captureProgress->setAccessibleName(QStringLiteral("Diffraction capture progress"));
    captureProgress->setRange(0, 0);
    captureProgress->setTextVisible(false);
    captureProgress->hide();
    captureFeedback->addWidget(captureProgress, 1);
    QPushButton* cancelCapture = new QPushButton(QStringLiteral("Cancel capture"), setup);
    cancelCapture->setObjectName(QStringLiteral("cancelPowerCapture"));
    cancelCapture->hide();
    captureFeedback->addWidget(cancelCapture);
    setupLayout->addLayout(captureFeedback);
    connect(cancelCapture, &QPushButton::clicked, &inoutCaptureWindow, &ReferenceCaptureWindow::StopCapture);
    connect(guide, &QLabel::linkActivated, this, [this, status]() { OpenDiffractionGuide(*this, *status); });
    const auto showViewportForPick = [this, viewportOrNull]() {
        LUDUS_REQUIRE(viewportOrNull != nullptr);
        mIsPickingPowerInput = true;
        window()->hide();
        viewportOrNull->window()->raise();
        viewportOrNull->window()->activateWindow();
        viewportOrNull->setFocus(Qt::OtherFocusReason);
    };
    const auto returnFromPick = [this]() {
        mIsPickingPowerInput = false;
        window()->show();
        window()->raise();
        window()->activateWindow();
    };
    if (viewportOrNull != nullptr)
    {
        QPushButton* pick = new QPushButton(QStringLiteral("Pick in viewport"), receiverPicker);
        pick->setObjectName(QStringLiteral("pickReferencePowerReceiver"));
        pick->setAccessibleName(QStringLiteral("Pick the receiving surface in the viewport"));
        pick->setToolTip(QStringLiteral("Click the flat face where you want to measure the light."));
        receiverRow->addWidget(pick);
        connect(pick, &QPushButton::clicked, this, [viewportOrNull, status, showViewportForPick]() {
            QString error;
            if (viewportOrNull->BeginReceiverPick(error) == false)
            {
                status->setText(error);
                return;
            }
            showViewportForPick();
        });
        connect(viewportOrNull,
                &PreviewViewport::ReceiverPickFinished,
                this,
                [this, receiverName, receiverZ, status, returnFromPick](float32 zWorld,
                                                                        const QString& name,
                                                                        const QString& error) {
                    if (mIsPickingPowerInput == false)
                    {
                        return;
                    }
                    if (error.isEmpty() == false)
                    {
                        status->setText(error);
                    }
                    else if (std::isfinite(zWorld) == false ||
                             std::abs(static_cast<float64>(zWorld)) > MAXIMUM_RECEIVER_DISTANCE_METRES)
                    {
                        status->setText(QStringLiteral("The receiving surface is outside the supported Z range. Use a "
                                                       "surface closer to the world origin."));
                    }
                    else
                    {
                        receiverZ->setText(QString::number(static_cast<float64>(zWorld), 'g', RECEIVER_PICK_DIGITS));
                        receiverName->setText(name);
                        receiverName->setCursorPosition(0);
                    }
                    returnFromPick();
                });
    }

    QWidget* output = new QWidget(content);
    QVBoxLayout* outputLayout = new QVBoxLayout(output);
    outputLayout->setContentsMargins(0, 0, 0, 0);
    QLabel* legend = new QLabel(QStringLiteral("Orange shows excess light · Blue shows a deficit"), output);
    legend->hide();
    outputLayout->addWidget(legend);
    CapturedImageView* image = new CapturedImageView(QStringLiteral("power-error"), output);
    image->setObjectName(QStringLiteral("referencePowerImage"));
    image->setAccessibleName(QStringLiteral("Signed receiver power heatmap"));
    image->hide();
    outputLayout->addWidget(image, 1);
    layout->addWidget(output, 1);

    const auto updateModel = [form,
                              model,
                              fraction,
                              tolerance,
                              expected,
                              maskRadius,
                              receiverRadius,
                              slitWidth,
                              slitHeight,
                              slitSeparation,
                              emitted]() {
        const PowerModel selected = static_cast<PowerModel>(model->currentData().toInt());
        const bool isFixture = IsGaussianModel(selected);
        const bool hasSlit = selected == PowerModel::SingleSlit || selected == PowerModel::DoubleSlit;
        const bool hasComparison = selected != PowerModel::MeasureTransmission;
        form->setRowVisible(fraction, selected == PowerModel::ManualTransmission);
        form->setRowVisible(tolerance, hasComparison);
        form->setRowVisible(expected->parentWidget(), hasComparison);
        form->setRowVisible(receiverRadius, isFixture);
        form->setRowVisible(maskRadius, hasSlit);
        form->setRowVisible(slitWidth, hasSlit);
        form->setRowVisible(slitHeight, hasSlit);
        form->setRowVisible(slitSeparation, selected == PowerModel::DoubleSlit);
        form->setRowVisible(emitted, isFixture);
        const QString help =
            isFixture
                ? QStringLiteral("Percent of total beam power allowed for mismatch or power missing from the frame.")
                : QStringLiteral("A 50% prediction with a 1 percentage point allowance passes from 49% to 51%.");
        tolerance->setToolTip(help);
        tolerance->setAccessibleDescription(help);
    };
    updateModel();
    connect(model, &QComboBox::currentIndexChanged, this, updateModel);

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
    const QSharedPointer<PowerMaskSelection> mask = QSharedPointer<PowerMaskSelection>::create();
    const auto updateInputs = [mask,
                               candidate,
                               open,
                               receiverZ,
                               model,
                               fraction,
                               channel,
                               options,
                               loadCaptures,
                               measure,
                               image,
                               legend,
                               status,
                               viewportOrNull]() {
        image->SetImage({});
        image->hide();
        legend->hide();
        const QString masked = candidate->GetFile().Path;
        const QString unmasked = open->GetFile().Path;
        const PowerModel selected = static_cast<PowerModel>(model->currentData().toInt());
        const bool hasComparison = selected != PowerModel::MeasureTransmission;
        const bool hasCustomOptions =
            hasComparison || static_cast<PowerChannel>(channel->currentData().toInt()) != PowerChannel::RgbTotal;
        options->setText(hasCustomOptions ? QStringLiteral("Optional settings · active")
                                          : QStringLiteral("Optional settings"));
        measure->setText(hasComparison ? QStringLiteral("Check prediction") : QStringLiteral("Compare light"));
        const bool shouldCapture = mask->ObjectId.isEmpty() == false;
        const bool hasExistingPair =
            shouldCapture == false && masked.isEmpty() == false && unmasked.isEmpty() == false && masked != unmasked;
        loadCaptures->setText(hasExistingPair == true ? QStringLiteral("Existing captures · 2 selected")
                                                      : QStringLiteral("Load existing captures"));
        measure->setToolTip(shouldCapture == true ? QStringLiteral("Capture both versions from the World and measure.")
                                                  : QStringLiteral("Measure from the two captures."));
        QString next;
        float64 entered = 0;
        if (shouldCapture == false && masked.isEmpty() == true)
        {
            next = viewportOrNull != nullptr ? QStringLiteral("Pick a mesh to omit or load both captures.")
                                             : QStringLiteral("Capture or load the scene with the mesh.");
        }
        else if (shouldCapture == false && unmasked.isEmpty() == true)
        {
            next = viewportOrNull != nullptr
                       ? QStringLiteral("Load the capture without the mesh, or pick a mesh to omit.")
                       : QStringLiteral("Omit only the selected mesh, then capture or load the matching scene.");
        }
        else if (shouldCapture == false && unmasked == masked)
        {
            next = QStringLiteral("Use a different capture for the scene without the mesh.");
        }
        else if (TryReadNumber(*receiverZ,
                               -MAXIMUM_RECEIVER_DISTANCE_METRES,
                               MAXIMUM_RECEIVER_DISTANCE_METRES,
                               entered) == false)
        {
            next = viewportOrNull != nullptr
                       ? QStringLiteral("Pick a receiving surface, or enter its world Z in Optional settings.")
                       : QStringLiteral("Enter the receiving plane’s world Z in Optional settings.");
        }
        else if (selected == PowerModel::ManualTransmission &&
                 TryReadNumber(*fraction, 0, PERCENT_SCALE, entered) == false)
        {
            next = QStringLiteral("Enter the expected percentage from 0 to 100%.");
        }
        measure->setEnabled(next.isEmpty());
        status->setText(next);
    };
    const auto useExistingCaptures = [mask, maskNameOrNull, updateInputs]() {
        mask->ObjectId.clear();
        mask->WorldIdentity.clear();
        if (maskNameOrNull != nullptr)
        {
            maskNameOrNull->clear();
        }
        updateInputs();
    };
    for (PowerCaptureInput* input : {candidate, open})
    {
        connect(input->GetField(), &QLineEdit::textChanged, this, useExistingCaptures);
        connect(input->GetLoadButton(), &QPushButton::clicked, this, [input, useExistingCaptures]() {
            const QSignalBlocker blocker(input->GetField());
            if (input->ChooseFile() == true)
            {
                useExistingCaptures();
            }
        });
    }
    const auto runMeasurement = [settings, status, watcher, updateInputs](const PowerRequest& request) {
        updateInputs();
        settings->setEnabled(false);
        status->setText(QStringLiteral("Comparing light…"));
        watcher->setFuture(QtConcurrent::run([request]() { return ComputePower(request); }));
    };
    if (viewportOrNull != nullptr && maskNameOrNull != nullptr && pickMaskOrNull != nullptr)
    {
        connect(pickMaskOrNull, &QPushButton::clicked, this, [viewportOrNull, status, showViewportForPick]() {
            QString error;
            if (viewportOrNull->BeginMaskPick(error) == false)
            {
                status->setText(error);
                return;
            }
            showViewportForPick();
        });
        connect(viewportOrNull,
                &PreviewViewport::MaskPickFinished,
                this,
                [this, mask, maskNameOrNull, loadCaptures, status, returnFromPick, updateInputs](
                    const QString& objectId,
                    const QString& name,
                    const QByteArray& worldIdentity,
                    const QString& error) {
                    if (mIsPickingPowerInput == false)
                    {
                        return;
                    }
                    if (error.isEmpty() == true)
                    {
                        mask->ObjectId = objectId;
                        mask->WorldIdentity = worldIdentity;
                        maskNameOrNull->setText(name);
                        maskNameOrNull->setCursorPosition(0);
                        loadCaptures->setChecked(false);
                        updateInputs();
                    }
                    else
                    {
                        status->setText(error);
                    }
                    returnFromPick();
                });
        connect(&inoutCaptureWindow,
                &ReferenceCaptureWindow::CaptureFinished,
                this,
                [&inoutCaptureWindow,
                 mask,
                 candidate,
                 open,
                 settings,
                 status,
                 captureProgress,
                 cancelCapture,
                 runMeasurement]() {
                    const QSharedPointer<QTemporaryDir> directory = mask->PendingDirectory;
                    if (directory.isNull() == true)
                    {
                        return;
                    }
                    mask->PendingDirectory.clear();
                    PowerRequest request = Move(mask->PendingRequest);
                    mask->PendingRequest = {};
                    captureProgress->hide();
                    cancelCapture->hide();
                    QString withMask;
                    QString withoutMask;
                    QString error;
                    if (inoutCaptureWindow.GetCompletedPowerCapturePair(withMask, withoutMask, error) == false)
                    {
                        settings->setEnabled(true);
                        status->setText(error);
                        return;
                    }
                    const QSignalBlocker maskedSignals(candidate->GetField());
                    const QSignalBlocker unmaskedSignals(open->GetField());
                    candidate->SetCapturedFile(withMask, directory);
                    open->SetCapturedFile(withoutMask, directory);
                    request.Candidate = candidate->GetFile();
                    request.Open = open->GetFile();
                    runMeasurement(request);
                });
    }
    const auto bindCapture = [this,
                              &inoutCaptureWindow,
                              settings,
                              status,
                              captureProgress,
                              cancelCapture,
                              useExistingCaptures](PowerCaptureInput& inoutInput, const QString& runningText) {
        QPushButton* captureOrNull = inoutInput.GetCaptureButtonOrNull();
        LUDUS_REQUIRE(captureOrNull != nullptr);
        connect(captureOrNull,
                &QPushButton::clicked,
                this,
                [&inoutCaptureWindow, &inoutInput, settings, status, captureProgress, cancelCapture, runningText]() {
                    QString error;
                    if (inoutCaptureWindow.StartPowerCapture(error) == false)
                    {
                        status->setText(error);
                        return;
                    }
                    inoutInput.SetPendingCapture(true);
                    settings->setEnabled(false);
                    captureProgress->show();
                    cancelCapture->show();
                    status->setText(runningText);
                });
        connect(&inoutCaptureWindow,
                &ReferenceCaptureWindow::CaptureFinished,
                this,
                [&inoutCaptureWindow,
                 &inoutInput,
                 settings,
                 status,
                 captureProgress,
                 cancelCapture,
                 useExistingCaptures]() {
                    if (inoutInput.HasPendingCapture() == false)
                    {
                        return;
                    }
                    inoutInput.SetPendingCapture(false);
                    captureProgress->hide();
                    cancelCapture->hide();
                    settings->setEnabled(true);
                    const QSharedPointer<QTemporaryDir> directory = QSharedPointer<QTemporaryDir>::create();
                    if (directory->isValid() == false)
                    {
                        status->setText(QStringLiteral(
                            "Could not open temporary storage. Free disk space or load a capture file."));
                        return;
                    }
                    QString path;
                    QString error;
                    if (inoutCaptureWindow.SaveCompletedPowerCapture(directory->path(), path, error) == false)
                    {
                        status->setText(error);
                        return;
                    }
                    const QSignalBlocker blocker(inoutInput.GetField());
                    inoutInput.SetCapturedFile(path, directory);
                    useExistingCaptures();
                });
    };
    bindCapture(*candidate, QStringLiteral("Capturing the scene with the mesh…"));
    bindCapture(*open, QStringLiteral("Capturing the scene without the mesh…"));
    updateInputs();
    for (QLineEdit* field : {receiverZ, expected, fraction})
    {
        connect(field, &QLineEdit::textChanged, this, updateInputs);
    }
    for (QDoubleSpinBox* field :
         {tolerance, maskRadius, receiverRadius, slitWidth, slitHeight, slitSeparation, emitted})
    {
        connect(field, &QDoubleSpinBox::valueChanged, this, updateInputs);
    }
    connect(channel, &QComboBox::currentIndexChanged, this, updateInputs);
    connect(model, &QComboBox::currentIndexChanged, this, updateInputs);
    connect(measure,
            &QPushButton::clicked,
            this,
            [&inoutCaptureWindow,
             mask,
             candidate,
             open,
             expected,
             receiverZ,
             fraction,
             tolerance,
             channel,
             status,
             settings,
             captureProgress,
             cancelCapture,
             updateInputs,
             runMeasurement,
             model,
             maskRadius,
             receiverRadius,
             slitWidth,
             slitHeight,
             slitSeparation,
             emitted]() {
                float64 receiverPosition = 0;
                float64 prediction = 0;
                const PowerModel selected = static_cast<PowerModel>(model->currentData().toInt());
                if (TryReadNumber(*receiverZ,
                                  -MAXIMUM_RECEIVER_DISTANCE_METRES,
                                  MAXIMUM_RECEIVER_DISTANCE_METRES,
                                  receiverPosition) == false ||
                    (selected == PowerModel::ManualTransmission &&
                     TryReadNumber(*fraction, 0, PERCENT_SCALE, prediction) == false))
                {
                    updateInputs();
                    return;
                }
                PowerRequest request
                {
                    .Candidate = candidate->GetFile(),
                    .Open = open->GetFile(),
                    .Expected = selected != PowerModel::MeasureTransmission ? expected->text().trimmed() : QString{},
                    .ReceiverZWorld = receiverPosition,
                    .ExpectedFraction = prediction / PERCENT_SCALE,
                    .Tolerance = tolerance->value() / PERCENT_SCALE,
                    .Channel = static_cast<PowerChannel>(channel->currentData().toInt()),
                    .Fixture =
                    {
                        .Model = selected,
                        .MaskRadiusMetres = maskRadius->value(),
                        .ReceiverRadiusMetres = receiverRadius->value(),
                        .SlitWidthMetres = slitWidth->value(),
                        .SlitHeightMetres = slitHeight->value(),
                        .SlitSeparationMetres = slitSeparation->value(),
                        .EmittedWatts = emitted->value(),
                    },
                };
                if (mask->ObjectId.isEmpty() == true)
                {
                    runMeasurement(request);
                    return;
                }
                const QSharedPointer<QTemporaryDir> directory = QSharedPointer<QTemporaryDir>::create();
                if (directory->isValid() == false)
                {
                    status->setText(
                        QStringLiteral("Could not open temporary storage. Free disk space or load capture files."));
                    return;
                }
                QString error;
                if (inoutCaptureWindow.StartPowerCapturePair(mask->ObjectId,
                                                             mask->WorldIdentity,
                                                             directory->path(),
                                                             error) == false)
                {
                    status->setText(error);
                    return;
                }
                mask->PendingRequest = Move(request);
                mask->PendingDirectory = directory;
                settings->setEnabled(false);
                captureProgress->show();
                cancelCapture->show();
                status->setText(QStringLiteral("Capturing both versions…"));
            });
    scroll->setWidget(content);
}
} // namespace ludus::editor
