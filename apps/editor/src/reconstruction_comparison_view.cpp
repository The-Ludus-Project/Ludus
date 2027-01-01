#include "internal/reconstruction_comparison_view.h"

#include "design_tokens.h"
#include "internal/captured_image_view.h"
#include "internal/reference_capture_window.h"
#include "internal/render_preview.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>

#include <QAction>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardPaths>
#include <QVBoxLayout>

#include <utility>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace format = content::render_graph_format;
namespace renderer = graphics::renderer;

constexpr int32 CONTROLS_COLUMN_WIDTH = 340;
constexpr int32 TILE_MINIMUM_WIDTH = 180;
constexpr int32 TILE_MINIMUM_HEIGHT = 140;
constexpr int32 CROSSHAIR_ARM_PIXELS = 7;
constexpr int32 CROSSHAIR_CENTER_RADIUS = 2;
constexpr int32 CROSSHAIR_OUTLINE_WIDTH = 3;
constexpr int32 DELTA_SIGNIFICANT_DIGITS = 4;
constexpr int32 KEYBOARD_COARSE_STEP = 10;
constexpr int32 SHORT_HASH_CHARACTERS = 16;
constexpr int32 MILLISECOND_DECIMALS = 2;
constexpr int32 ALPHA_DECIMALS = 2;
constexpr float64 ALPHA_SINGLE_STEP = 0.05;
constexpr float64 BYTES_PER_KIBIBYTE = 1024.0;
constexpr float64 BYTES_PER_MEBIBYTE = 1024.0 * 1024.0;

constexpr int32 ROUTE_CHOICE_RAW = 0;
constexpr int32 ROUTE_CHOICE_OIDN_FAST = 1;
constexpr int32 ROUTE_CHOICE_OIDN_BALANCED = 2;
constexpr int32 ROUTE_CHOICE_OIDN_HIGH = 3;
constexpr int32 ROUTE_CHOICE_TEMPORAL = 4;

[[nodiscard]] QString FormatByteCount(uint64 bytes)
{
    if (bytes >= static_cast<uint64>(BYTES_PER_MEBIBYTE))
    {
        return QStringLiteral("%1 MiB").arg(static_cast<float64>(bytes) / BYTES_PER_MEBIBYTE, 0, 'f', 2);
    }
    if (bytes >= static_cast<uint64>(BYTES_PER_KIBIBYTE))
    {
        return QStringLiteral("%1 KiB").arg(static_cast<float64>(bytes) / BYTES_PER_KIBIBYTE, 0, 'f', 1);
    }
    return QStringLiteral("%1 B").arg(bytes);
}

[[nodiscard]] QString ShortenHash(const QString& hash)
{
    if (hash.size() <= SHORT_HASH_CHARACTERS)
    {
        return hash;
    }
    return hash.left(SHORT_HASH_CHARACTERS) + QStringLiteral("…");
}

void PopulateRouteCombo(QComboBox& inoutCombo)
{
    inoutCombo.addItem(QStringLiteral("Raw accumulation (unfiltered)"), ROUTE_CHOICE_RAW);
    inoutCombo.addItem(QStringLiteral("OIDN RT HDR (Fast)"), ROUTE_CHOICE_OIDN_FAST);
    inoutCombo.addItem(QStringLiteral("OIDN RT HDR (Balanced)"), ROUTE_CHOICE_OIDN_BALANCED);
    inoutCombo.addItem(QStringLiteral("OIDN RT HDR (High)"), ROUTE_CHOICE_OIDN_HIGH);
    inoutCombo.addItem(QStringLiteral("Temporal history (EMA)"), ROUTE_CHOICE_TEMPORAL);
}

[[nodiscard]] QString DescribeRouteSummary(const ReconstructionRouteResult& route)
{
    const QString statusText = GetReconstructionRouteStatusName(route.Status);
    QStringList lines;
    lines.append(QStringLiteral("%1 · %2").arg(route.Spec.Label, statusText));
    if (route.ConversionOrder.isEmpty() == false)
    {
        lines.append(QStringLiteral("Order: %1").arg(route.ConversionOrder));
    }
    if (route.Status == ReconstructionRouteStatus::Completed)
    {
        lines.append(QStringLiteral("Time: prepare %1 ms · execute %2 ms · total %3 ms")
                         .arg(route.Cost.PrepareMilliseconds, 0, 'f', MILLISECOND_DECIMALS)
                         .arg(route.Cost.ExecuteMilliseconds, 0, 'f', MILLISECOND_DECIMALS)
                         .arg(route.Cost.TotalProcessingMilliseconds, 0, 'f', MILLISECOND_DECIMALS));
        QString memoryLine =
            QStringLiteral("Memory: host %1 · device %2")
                .arg(FormatByteCount(route.Cost.HostWorkingBytes), FormatByteCount(route.Cost.DeviceBufferBytes));
        if (route.Cost.FilterScratchTargetBytes > 0)
        {
            memoryLine += QStringLiteral(" · OIDN scratch target %1 (external)")
                              .arg(FormatByteCount(route.Cost.FilterScratchTargetBytes));
        }
        if (route.Cost.HistoryStateBytes > 0)
        {
            memoryLine += QStringLiteral(" · history %1").arg(FormatByteCount(route.Cost.HistoryStateBytes));
        }
        lines.append(memoryLine);
        if (route.HasDeltaVsInput == true)
        {
            lines.append(QStringLiteral("Delta vs input: MAE %1 · RMSE %2 · max %3")
                             .arg(route.DeltaVsInput.MeanAbsoluteError, 0, 'g', DELTA_SIGNIFICANT_DIGITS)
                             .arg(route.DeltaVsInput.RootMeanSquareError, 0, 'g', DELTA_SIGNIFICANT_DIGITS)
                             .arg(route.DeltaVsInput.MaximumAbsoluteError, 0, 'g', DELTA_SIGNIFICANT_DIGITS));
        }
        if (route.Spec.IsHistoryEnabled == true)
        {
            lines.append(QStringLiteral("History: %1 frame(s) · resets %2 (%3)")
                             .arg(route.AccumulatedHistoryFrames)
                             .arg(route.HistoryResetCount)
                             .arg(GetReconstructionHistoryResetReasonName(route.LastHistoryResetReason)));
        }
        if (route.IsFiltered == true)
        {
            lines.append(QStringLiteral("Role: filtered reconstruction (not reference transport evidence)"));
        }
        else
        {
            lines.append(QStringLiteral("Role: raw accumulation passthrough (unfiltered)"));
        }
    }
    else if (route.Error.isEmpty() == false)
    {
        lines.append(route.Error);
        if (route.RepairGuidance.isEmpty() == false)
        {
            lines.append(QStringLiteral("Next step: %1").arg(route.RepairGuidance));
        }
    }
    if (route.IsSourceIntegrityVerified == true)
    {
        lines.append(QStringLiteral("Source bytes verified unchanged (%1)").arg(ShortenHash(route.SourceSha256After)));
    }
    return lines.join(QLatin1Char('\n'));
}
} // namespace

namespace detail
{
/// Interactive image tile showing a scaled capture with a synchronized pixel crosshair, mouse picking,
/// keyboard arrow nudging and Copy/Save context menu.
class ReconstructionPixelImageView final : public QWidget
{
    Q_OBJECT
public:
    explicit ReconstructionPixelImageView(const QString& fileStem, QWidget* parentOrNull = nullptr)
        : QWidget(parentOrNull), mFileStem(fileStem),
          mSaveDirectory(QStandardPaths::writableLocation(QStandardPaths::PicturesLocation)),
          mCopyAction(new QAction(QStringLiteral("Copy image"), this)),
          mSaveAction(new QAction(QStringLiteral("Save image as…"), this))
    {
        setMinimumSize(TILE_MINIMUM_WIDTH, TILE_MINIMUM_HEIGHT);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setFocusPolicy(Qt::StrongFocus);
        setCursor(Qt::CrossCursor);
        mCopyAction->setEnabled(false);
        mSaveAction->setEnabled(false);
        connect(mCopyAction, &QAction::triggered, this, [this]() {
            if (mImage.isNull() == false)
            {
                QGuiApplication::clipboard()->setImage(mImage);
            }
        });
        connect(mSaveAction, &QAction::triggered, this, &ReconstructionPixelImageView::saveWithDialog);
    }

    void SetImage(const QImage& image)
    {
        mImage = image;
        mCopyAction->setEnabled(mImage.isNull() == false);
        mSaveAction->setEnabled(mImage.isNull() == false);
        update();
    }

    [[nodiscard]] const QImage& GetImage() const noexcept
    {
        return mImage;
    }

    void SetSelectedPixel(const QPoint& pixel, bool isVisible)
    {
        mSelectedX = static_cast<uint32>(math::Max(pixel.x(), 0));
        mSelectedY = static_cast<uint32>(math::Max(pixel.y(), 0));
        mHasSelection = isVisible;
        update();
    }

Q_SIGNALS:
    void PixelPicked(foundation::uint32, foundation::uint32);
    void SaveReported(const QString&);

protected:
    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event);
        QPainter painter(this);
        painter.fillRect(rect(), palette().color(QPalette::Base));
        if (mImage.isNull() == true)
        {
            painter.setPen(palette().color(QPalette::PlaceholderText));
            painter.drawText(rect(), Qt::AlignCenter, QStringLiteral("No image"));
            return;
        }
        const QRect target = computeImageRect();
        painter.drawImage(target, mImage);
        if (mHasSelection == true && mImage.width() > 0 && mImage.height() > 0)
        {
            const float64 pixelCenterX =
                static_cast<float64>(target.left()) + (static_cast<float64>(mSelectedX) + 0.5) *
                                                          static_cast<float64>(target.width()) /
                                                          static_cast<float64>(mImage.width());
            const float64 pixelCenterY =
                static_cast<float64>(target.top()) + (static_cast<float64>(mSelectedY) + 0.5) *
                                                         static_cast<float64>(target.height()) /
                                                         static_cast<float64>(mImage.height());
            const int32 centerX = static_cast<int32>(pixelCenterX);
            const int32 centerY = static_cast<int32>(pixelCenterY);
            painter.setPen(QPen(Qt::black, CROSSHAIR_OUTLINE_WIDTH));
            painter.drawLine(centerX - CROSSHAIR_ARM_PIXELS, centerY, centerX + CROSSHAIR_ARM_PIXELS, centerY);
            painter.drawLine(centerX, centerY - CROSSHAIR_ARM_PIXELS, centerX, centerY + CROSSHAIR_ARM_PIXELS);
            painter.setPen(QPen(Qt::yellow, 1));
            painter.drawLine(centerX - CROSSHAIR_ARM_PIXELS, centerY, centerX + CROSSHAIR_ARM_PIXELS, centerY);
            painter.drawLine(centerX, centerY - CROSSHAIR_ARM_PIXELS, centerX, centerY + CROSSHAIR_ARM_PIXELS);
            painter.drawRect(centerX - CROSSHAIR_CENTER_RADIUS,
                             centerY - CROSSHAIR_CENTER_RADIUS,
                             CROSSHAIR_CENTER_RADIUS * 2,
                             CROSSHAIR_CENTER_RADIUS * 2);
        }
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton)
        {
            pickAtWidgetPosition(event->pos());
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if ((event->buttons() & Qt::LeftButton) != 0)
        {
            pickAtWidgetPosition(event->pos());
            event->accept();
            return;
        }
        QWidget::mouseMoveEvent(event);
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        if (mImage.isNull() == true || mImage.width() <= 0 || mImage.height() <= 0)
        {
            QWidget::keyPressEvent(event);
            return;
        }
        const int32 step = (event->modifiers() & Qt::ShiftModifier) != 0 ? KEYBOARD_COARSE_STEP : 1;
        int32 nextX = static_cast<int32>(mSelectedX);
        int32 nextY = static_cast<int32>(mSelectedY);
        switch (event->key())
        {
            case Qt::Key_Left:
                nextX -= step;
                break;
            case Qt::Key_Right:
                nextX += step;
                break;
            case Qt::Key_Up:
                nextY -= step;
                break;
            case Qt::Key_Down:
                nextY += step;
                break;
            default:
                QWidget::keyPressEvent(event);
                return;
        }
        nextX = math::Clamp(nextX, 0, mImage.width() - 1);
        nextY = math::Clamp(nextY, 0, mImage.height() - 1);
        Q_EMIT PixelPicked(static_cast<uint32>(nextX), static_cast<uint32>(nextY));
        event->accept();
    }

    void contextMenuEvent(QContextMenuEvent* event) override
    {
        QMenu menu(this);
        menu.addAction(mCopyAction);
        menu.addAction(mSaveAction);
        menu.exec(event->globalPos());
        event->accept();
    }

private:
    [[nodiscard]] QRect computeImageRect() const
    {
        if (mImage.isNull() == true || mImage.width() <= 0 || mImage.height() <= 0 || width() <= 0 || height() <= 0)
        {
            return {};
        }
        const QSize scaled = mImage.size().scaled(size(), Qt::KeepAspectRatio);
        const int32 left = (width() - scaled.width()) / 2;
        const int32 top = (height() - scaled.height()) / 2;
        return QRect(left, top, scaled.width(), scaled.height());
    }

    void pickAtWidgetPosition(const QPoint& position)
    {
        const QRect target = computeImageRect();
        if (target.isEmpty() == true || mImage.width() <= 0 || mImage.height() <= 0)
        {
            return;
        }
        const int32 clampedX = math::Clamp(position.x(), target.left(), target.right());
        const int32 clampedY = math::Clamp(position.y(), target.top(), target.bottom());
        const float64 u = static_cast<float64>(clampedX - target.left()) / static_cast<float64>(target.width());
        const float64 v = static_cast<float64>(clampedY - target.top()) / static_cast<float64>(target.height());
        const uint32 pixelX = static_cast<uint32>(
            math::Clamp(static_cast<int32>(u * static_cast<float64>(mImage.width())), 0, mImage.width() - 1));
        const uint32 pixelY = static_cast<uint32>(
            math::Clamp(static_cast<int32>(v * static_cast<float64>(mImage.height())), 0, mImage.height() - 1));
        Q_EMIT PixelPicked(pixelX, pixelY);
    }

    void saveWithDialog()
    {
        if (mImage.isNull() == true)
        {
            return;
        }
        QString path = QFileDialog::getSaveFileName(this,
                                                    QStringLiteral("Save image"),
                                                    QDir(mSaveDirectory).filePath(mFileStem + QStringLiteral(".png")),
                                                    QStringLiteral("PNG image (*.png)"));
        if (path.isEmpty() == true)
        {
            return;
        }
        if (QFileInfo(path).suffix().compare(QStringLiteral("png"), Qt::CaseInsensitive) != 0)
        {
            path += QStringLiteral(".png");
        }
        QString error;
        if (WritePngAtomically(path, mImage, error) == false)
        {
            Q_EMIT SaveReported(error);
            return;
        }
        mSaveDirectory = QFileInfo(path).absolutePath();
        Q_EMIT SaveReported(QStringLiteral("Saved %1.").arg(path));
    }

    QImage mImage;
    QString mFileStem;
    QString mSaveDirectory;
    QAction* const mCopyAction;
    QAction* const mSaveAction;
    uint32 mSelectedX = 0;
    uint32 mSelectedY = 0;
    bool mHasSelection = false;
};
} // namespace detail

ReconstructionComparisonView::ReconstructionComparisonView(RenderPreview* previewOrNull,
                                                           ReferenceCaptureWindow& inoutCaptureWindow,
                                                           QWidget* parentOrNull)
    : QWidget(parentOrNull), mPreview(previewOrNull), mCaptureWindow(&inoutCaptureWindow),
      mRouteSpecA(MakeRawPassthroughRouteSpec(QStringLiteral("route_a"))),
      mRouteSpecB(MakeOidnRouteSpec(QStringLiteral("route_b"), format::ProcessingQuality::Balanced)),
      mLastDirectory(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)),
      mFreezeCurrentButton(new QPushButton(QStringLiteral("Freeze current capture"), this)),
      mLoadFileButton(new QPushButton(QStringLiteral("Load raw capture…"), this)), mInputSummary(new QLabel(this)),
      mRouteACombo(new QComboBox(this)), mRouteBCombo(new QComboBox(this)), mAvailabilityLabel(new QLabel(this)),
      mHistoryControls(new QWidget(this)),
      mSupplyHistoryCheck(new QCheckBox(QStringLiteral("Supply declared history inputs (motion + depth)"), this)),
      mTemporalAlphaSpin(new QDoubleSpinBox(this)),
      mCameraCutButton(new QPushButton(QStringLiteral("Mark next step as camera cut"), this)),
      mResetHistoryButton(new QPushButton(QStringLiteral("Reset history now"), this)),
      mHistoryStatusLabel(new QLabel(this)),
      mRunButton(new QPushButton(QStringLiteral("Run reconstruction routes"), this)),
      mStopButton(new QPushButton(QStringLiteral("Stop"), this)),
      mSaveChainButton(new QPushButton(QStringLiteral("Save processing chain…"), this)),
      mReopenChainButton(new QPushButton(QStringLiteral("Reopen processing chain…"), this)),
      mEvidenceNotice(new QLabel(this)), mStatusLabel(new QLabel(this)), mPixelXSpin(new QSpinBox(this)),
      mPixelYSpin(new QSpinBox(this)), mPixelReadout(new QLabel(this)),
      mInputImageView(new detail::ReconstructionPixelImageView(QStringLiteral("frozen_input"), this)),
      mRouteAImageView(new detail::ReconstructionPixelImageView(QStringLiteral("route_a_output"), this)),
      mRouteAResidualView(new detail::ReconstructionPixelImageView(QStringLiteral("route_a_residual"), this)),
      mCrossDifferenceView(new detail::ReconstructionPixelImageView(QStringLiteral("route_b_minus_a"), this)),
      mRouteBImageView(new detail::ReconstructionPixelImageView(QStringLiteral("route_b_output"), this)),
      mRouteBResidualView(new detail::ReconstructionPixelImageView(QStringLiteral("route_b_residual"), this)),
      mRouteADetails(new QLabel(this)), mRouteBDetails(new QLabel(this)), mCrossDetails(new QLabel(this))
{
    setObjectName(QStringLiteral("reconstructionComparisonView"));
    setAccessibleName(QStringLiteral("Reconstruction comparison"));

    mFreezeCurrentButton->setObjectName(QStringLiteral("reconstructionFreezeCurrent"));
    mLoadFileButton->setObjectName(QStringLiteral("reconstructionLoadFile"));
    mInputSummary->setObjectName(QStringLiteral("reconstructionInputSummary"));
    mInputSummary->setWordWrap(true);
    mInputSummary->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);

    PopulateRouteCombo(*mRouteACombo);
    PopulateRouteCombo(*mRouteBCombo);
    mRouteACombo->setObjectName(QStringLiteral("reconstructionRouteA"));
    mRouteACombo->setAccessibleName(QStringLiteral("Route A reconstruction"));
    mRouteBCombo->setObjectName(QStringLiteral("reconstructionRouteB"));
    mRouteBCombo->setAccessibleName(QStringLiteral("Route B reconstruction"));
    applyComboRouteChoice(*mRouteACombo, mRouteSpecA);
    applyComboRouteChoice(*mRouteBCombo, mRouteSpecB);

    mAvailabilityLabel->setObjectName(QStringLiteral("reconstructionAvailability"));
    mAvailabilityLabel->setWordWrap(true);
    mAvailabilityLabel->setText(
        renderer::IsDenoisingAvailable() == true
            ? QStringLiteral("OIDN 2.5.1 RT HDR is compiled in (Apple silicon Metal GPU required at runtime).")
            : QStringLiteral("OIDN RT HDR is unavailable in this build. Run ./init.sh --with-denoiser on Apple "
                             "silicon macOS. Raw comparison stays available."));

    mHistoryControls->setObjectName(QStringLiteral("reconstructionHistoryControls"));
    mSupplyHistoryCheck->setObjectName(QStringLiteral("reconstructionSupplyHistoryInputs"));
    mSupplyHistoryCheck->setChecked(true);
    mTemporalAlphaSpin->setObjectName(QStringLiteral("reconstructionTemporalAlpha"));
    mTemporalAlphaSpin->setRange(static_cast<float64>(MINIMUM_TEMPORAL_BLEND_ALPHA),
                                 static_cast<float64>(MAXIMUM_TEMPORAL_BLEND_ALPHA));
    mTemporalAlphaSpin->setDecimals(ALPHA_DECIMALS);
    mTemporalAlphaSpin->setSingleStep(ALPHA_SINGLE_STEP);
    mTemporalAlphaSpin->setValue(static_cast<float64>(DEFAULT_TEMPORAL_BLEND_ALPHA));
    mCameraCutButton->setObjectName(QStringLiteral("reconstructionTriggerCut"));
    mCameraCutButton->setCheckable(true);
    mResetHistoryButton->setObjectName(QStringLiteral("reconstructionResetHistory"));
    mHistoryStatusLabel->setObjectName(QStringLiteral("reconstructionHistoryStatus"));
    mHistoryStatusLabel->setWordWrap(true);

    QVBoxLayout* historyLayout = new QVBoxLayout(mHistoryControls);
    historyLayout->setContentsMargins(0, 0, 0, 0);
    historyLayout->setSpacing(design::SPACING_SMALL);
    historyLayout->addWidget(mSupplyHistoryCheck);
    QFormLayout* alphaForm = new QFormLayout;
    alphaForm->setContentsMargins(0, 0, 0, 0);
    alphaForm->addRow(QStringLiteral("Temporal blend α:"), mTemporalAlphaSpin);
    historyLayout->addLayout(alphaForm);
    QHBoxLayout* historyButtons = new QHBoxLayout;
    historyButtons->setSpacing(design::SPACING_SMALL);
    historyButtons->addWidget(mCameraCutButton);
    historyButtons->addWidget(mResetHistoryButton);
    historyLayout->addLayout(historyButtons);
    historyLayout->addWidget(mHistoryStatusLabel);

    mRunButton->setObjectName(QStringLiteral("reconstructionRun"));
    mStopButton->setObjectName(QStringLiteral("reconstructionStop"));
    mSaveChainButton->setObjectName(QStringLiteral("reconstructionSaveChain"));
    mReopenChainButton->setObjectName(QStringLiteral("reconstructionReopenChain"));

    mEvidenceNotice->setObjectName(QStringLiteral("reconstructionEvidenceNotice"));
    mEvidenceNotice->setWordWrap(true);
    mEvidenceNotice->setText(
        QStringLiteral("Note: Filtered reconstruction outputs are never reference transport evidence. Use unfiltered "
                       "linear captures for transport parity."));
    mStatusLabel->setObjectName(QStringLiteral("reconstructionStatus"));
    mStatusLabel->setWordWrap(true);
    mStatusLabel->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);

    // Left controls column.
    QWidget* controls = new QWidget(this);
    QVBoxLayout* controlsLayout = new QVBoxLayout(controls);
    controlsLayout->setContentsMargins(0, 0, 0, 0);
    controlsLayout->setSpacing(design::SPACING_MEDIUM);

    QLabel* purposeLabel = new QLabel(
        QStringLiteral("Freeze one immutable raw buffer and replay those exact samples through two reconstruction "
                       "routes to inspect outputs, residuals, timings and memory."),
        controls);
    purposeLabel->setWordWrap(true);
    controlsLayout->addWidget(purposeLabel);

    QGroupBox* inputGroup = new QGroupBox(QStringLiteral("1. Frozen raw input"), controls);
    QVBoxLayout* inputLayout = new QVBoxLayout(inputGroup);
    inputLayout->setSpacing(design::SPACING_SMALL);
    QHBoxLayout* inputButtons = new QHBoxLayout;
    inputButtons->setSpacing(design::SPACING_SMALL);
    inputButtons->addWidget(mFreezeCurrentButton);
    inputButtons->addWidget(mLoadFileButton);
    inputLayout->addLayout(inputButtons);
    inputLayout->addWidget(mInputSummary);
    controlsLayout->addWidget(inputGroup);

    QGroupBox* routesGroup = new QGroupBox(QStringLiteral("2. Reconstruction routes"), controls);
    QVBoxLayout* routesLayout = new QVBoxLayout(routesGroup);
    routesLayout->setSpacing(design::SPACING_SMALL);
    QFormLayout* routeForm = new QFormLayout;
    routeForm->setContentsMargins(0, 0, 0, 0);
    routeForm->addRow(QStringLiteral("Route A:"), mRouteACombo);
    routeForm->addRow(QStringLiteral("Route B:"), mRouteBCombo);
    routesLayout->addLayout(routeForm);
    routesLayout->addWidget(mAvailabilityLabel);
    routesLayout->addWidget(mHistoryControls);
    controlsLayout->addWidget(routesGroup);

    QHBoxLayout* runButtons = new QHBoxLayout;
    runButtons->setSpacing(design::SPACING_SMALL);
    runButtons->addWidget(mRunButton);
    runButtons->addWidget(mStopButton);
    controlsLayout->addLayout(runButtons);

    QHBoxLayout* chainButtons = new QHBoxLayout;
    chainButtons->setSpacing(design::SPACING_SMALL);
    chainButtons->addWidget(mSaveChainButton);
    chainButtons->addWidget(mReopenChainButton);
    controlsLayout->addLayout(chainButtons);

    controlsLayout->addWidget(mEvidenceNotice);
    controlsLayout->addWidget(mStatusLabel);
    controlsLayout->addStretch(1);

    QScrollArea* controlsScroll = new QScrollArea(this);
    controlsScroll->setWidget(controls);
    controlsScroll->setWidgetResizable(true);
    controlsScroll->setFrameShape(QFrame::NoFrame);
    controlsScroll->setFixedWidth(CONTROLS_COLUMN_WIDTH);

    // Right synchronized inspection area.
    mPixelXSpin->setObjectName(QStringLiteral("reconstructionPixelX"));
    mPixelXSpin->setAccessibleName(QStringLiteral("Selected pixel X"));
    mPixelXSpin->setRange(0, 0);
    mPixelYSpin->setObjectName(QStringLiteral("reconstructionPixelY"));
    mPixelYSpin->setAccessibleName(QStringLiteral("Selected pixel Y"));
    mPixelYSpin->setRange(0, 0);
    mPixelReadout->setObjectName(QStringLiteral("reconstructionPixelReadout"));
    mPixelReadout->setWordWrap(true);
    mPixelReadout->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);

    mInputImageView->setObjectName(QStringLiteral("reconstructionInputImage"));
    mInputImageView->setAccessibleName(QStringLiteral("Frozen raw input image"));
    mRouteAImageView->setObjectName(QStringLiteral("reconstructionRouteAImage"));
    mRouteAImageView->setAccessibleName(QStringLiteral("Route A reconstructed image"));
    mRouteAResidualView->setObjectName(QStringLiteral("reconstructionRouteAResidualImage"));
    mRouteAResidualView->setAccessibleName(QStringLiteral("Route A residual image"));
    mCrossDifferenceView->setObjectName(QStringLiteral("reconstructionCrossDifferenceImage"));
    mCrossDifferenceView->setAccessibleName(QStringLiteral("Route B minus Route A difference image"));
    mCrossDifferenceView->setToolTip(QStringLiteral("Orange: Route B is brighter. Blue: Route B is darker."));
    mRouteBImageView->setObjectName(QStringLiteral("reconstructionRouteBImage"));
    mRouteBImageView->setAccessibleName(QStringLiteral("Route B reconstructed image"));
    mRouteBResidualView->setObjectName(QStringLiteral("reconstructionRouteBResidualImage"));
    mRouteBResidualView->setAccessibleName(QStringLiteral("Route B residual image"));

    mRouteADetails->setObjectName(QStringLiteral("reconstructionRouteADetails"));
    mRouteADetails->setWordWrap(true);
    mRouteADetails->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    mRouteBDetails->setObjectName(QStringLiteral("reconstructionRouteBDetails"));
    mRouteBDetails->setWordWrap(true);
    mRouteBDetails->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    mCrossDetails->setObjectName(QStringLiteral("reconstructionCrossDetails"));
    mCrossDetails->setWordWrap(true);
    mCrossDetails->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);

    const auto makeTile =
        [this](const QString& heading, detail::ReconstructionPixelImageView* view, QLabel* captionOrNull) {
            QWidget* tile = new QWidget(this);
            QVBoxLayout* tileLayout = new QVBoxLayout(tile);
            tileLayout->setContentsMargins(0, 0, 0, 0);
            tileLayout->setSpacing(design::SPACING_SMALL);
            QLabel* title = new QLabel(heading, tile);
            QFont bold = title->font();
            bold.setBold(true);
            title->setFont(bold);
            tileLayout->addWidget(title);
            tileLayout->addWidget(view, 1);
            if (captionOrNull != nullptr)
            {
                tileLayout->addWidget(captionOrNull);
            }
            return tile;
        };

    QWidget* rightArea = new QWidget(this);
    QVBoxLayout* rightLayout = new QVBoxLayout(rightArea);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(design::SPACING_SMALL);

    QHBoxLayout* pixelBar = new QHBoxLayout;
    pixelBar->setSpacing(design::SPACING_SMALL);
    pixelBar->addWidget(new QLabel(QStringLiteral("Selected pixel X:"), rightArea));
    pixelBar->addWidget(mPixelXSpin);
    pixelBar->addWidget(new QLabel(QStringLiteral("Y:"), rightArea));
    pixelBar->addWidget(mPixelYSpin);
    pixelBar->addWidget(new QLabel(QStringLiteral("(click any image or use arrow keys)"), rightArea));
    pixelBar->addStretch(1);
    rightLayout->addLayout(pixelBar);
    rightLayout->addWidget(mPixelReadout);

    QGridLayout* imageGrid = new QGridLayout;
    imageGrid->setSpacing(design::SPACING_MEDIUM);
    imageGrid->addWidget(makeTile(QStringLiteral("Frozen raw input"), mInputImageView, nullptr), 0, 0);
    imageGrid->addWidget(makeTile(QStringLiteral("Route A output"), mRouteAImageView, mRouteADetails), 0, 1);
    imageGrid->addWidget(makeTile(QStringLiteral("Route A residual (A − Input)"), mRouteAResidualView, nullptr), 0, 2);
    imageGrid->addWidget(
        makeTile(QStringLiteral("Cross-route difference (B − A)"), mCrossDifferenceView, mCrossDetails),
        1,
        0);
    imageGrid->addWidget(makeTile(QStringLiteral("Route B output"), mRouteBImageView, mRouteBDetails), 1, 1);
    imageGrid->addWidget(makeTile(QStringLiteral("Route B residual (B − Input)"), mRouteBResidualView, nullptr), 1, 2);
    imageGrid->setColumnStretch(0, 1);
    imageGrid->setColumnStretch(1, 1);
    imageGrid->setColumnStretch(2, 1);
    imageGrid->setRowStretch(0, 1);
    imageGrid->setRowStretch(1, 1);
    rightLayout->addLayout(imageGrid, 1);

    QHBoxLayout* mainLayout = new QHBoxLayout(this);
    mainLayout->setContentsMargins(design::SPACING_MEDIUM,
                                   design::SPACING_MEDIUM,
                                   design::SPACING_MEDIUM,
                                   design::SPACING_MEDIUM);
    mainLayout->setSpacing(design::SPACING_LARGE);
    mainLayout->addWidget(controlsScroll);
    mainLayout->addWidget(rightArea, 1);

    mServiceTimer.setInterval(0);
    connect(&mServiceTimer, &QTimer::timeout, this, &ReconstructionComparisonView::serviceRun);

    connect(mFreezeCurrentButton, &QPushButton::clicked, this, [this]() {
        QString error;
        if (FreezeFromCaptureWindow(error) == false)
        {
            mStatusText = std::move(error);
            mStatusLabel->setText(mStatusText);
        }
    });
    connect(mLoadFileButton, &QPushButton::clicked, this, &ReconstructionComparisonView::loadRawFileWithDialog);
    connect(mRouteACombo, &QComboBox::currentIndexChanged, this, [this]() {
        mRouteSpecA = buildSpecFromCombo(*mRouteACombo, QStringLiteral("route_a"), mRouteSpecA);
        updateRouteControls();
    });
    connect(mRouteBCombo, &QComboBox::currentIndexChanged, this, [this]() {
        mRouteSpecB = buildSpecFromCombo(*mRouteBCombo, QStringLiteral("route_b"), mRouteSpecB);
        updateRouteControls();
    });
    connect(mTemporalAlphaSpin, &QDoubleSpinBox::valueChanged, this, [this](float64 value) {
        const float32 alpha = static_cast<float32>(value);
        mRouteSpecA.TemporalBlendAlpha = alpha;
        mRouteSpecB.TemporalBlendAlpha = alpha;
        if (mRouteSpecA.Kind == ReconstructionRouteKind::TemporalHistory)
        {
            mRouteSpecA.Label = MakeTemporalHistoryRouteSpec(mRouteSpecA.RouteId, alpha).Label;
        }
        if (mRouteSpecB.Kind == ReconstructionRouteKind::TemporalHistory)
        {
            mRouteSpecB.Label = MakeTemporalHistoryRouteSpec(mRouteSpecB.RouteId, alpha).Label;
        }
    });
    connect(mCameraCutButton, &QPushButton::toggled, this, [this](bool isChecked) {
        mIsNextStepCameraCut = isChecked;
        updateRouteControls();
    });
    connect(mResetHistoryButton, &QPushButton::clicked, this, &ReconstructionComparisonView::ResetTemporalHistory);
    connect(mRunButton, &QPushButton::clicked, this, [this]() {
        QString error;
        if (StartReplay(error) == false)
        {
            mStatusText = std::move(error);
            mStatusLabel->setText(mStatusText);
        }
    });
    connect(mStopButton, &QPushButton::clicked, this, &ReconstructionComparisonView::StopReplay);
    connect(mSaveChainButton, &QPushButton::clicked, this, &ReconstructionComparisonView::saveChainWithDialog);
    connect(mReopenChainButton, &QPushButton::clicked, this, &ReconstructionComparisonView::reopenChainWithDialog);

    connect(mPixelXSpin, &QSpinBox::valueChanged, this, [this](int32 value) {
        SetSelectedPixel(static_cast<uint32>(value), mSelectedPixelY);
    });
    connect(mPixelYSpin, &QSpinBox::valueChanged, this, [this](int32 value) {
        SetSelectedPixel(mSelectedPixelX, static_cast<uint32>(value));
    });

    const auto connectImageView = [this](detail::ReconstructionPixelImageView* view) {
        connect(view,
                &detail::ReconstructionPixelImageView::PixelPicked,
                this,
                &ReconstructionComparisonView::SetSelectedPixel);
        connect(view, &detail::ReconstructionPixelImageView::SaveReported, this, [this](const QString& message) {
            mStatusText = message;
            mStatusLabel->setText(mStatusText);
        });
    };
    connectImageView(mInputImageView);
    connectImageView(mRouteAImageView);
    connectImageView(mRouteAResidualView);
    connectImageView(mCrossDifferenceView);
    connectImageView(mRouteBImageView);
    connectImageView(mRouteBResidualView);

    if (mPreview.isNull() == false)
    {
        connect(mPreview, &RenderPreview::Stopped, this, &ReconstructionComparisonView::StopReplay);
    }

    updateInputSummary();
    updateRouteControls();
    updateRouteDisplays();
    updatePixelReadout();
    updateControls();
}

ReconstructionComparisonView::~ReconstructionComparisonView()
{
    StopReplay();
}

bool ReconstructionComparisonView::FreezeFromCaptureWindow(QString& outError)
{
    if (mCaptureWindow.isNull() == true)
    {
        outError = QStringLiteral("Capture window is no longer available.");
        return false;
    }
    if (mRun.IsRunning() == true)
    {
        outError = QStringLiteral("Stop the active reconstruction replay before freezing a new input.");
        return false;
    }
    const ViewportDisplayTransform display = mCaptureWindow->GetDisplayTransform();
    FrozenRawBuffer frozen;
    if (mCaptureWindow->IsCapturingGraph() == true && mCaptureWindow->GetGraphCapture().GetPixels().GetSize() > 0)
    {
        const ViewportGraphCapture& graphCapture = mCaptureWindow->GetGraphCapture();
        const renderer::RenderGraphCaptureInfo info = graphCapture.GetInfo();
        if (FreezeRawBufferFromGraphCapture(graphCapture.GetPixels(),
                                            info.Width,
                                            info.Height,
                                            info.TargetSamples,
                                            mCaptureWindow->GetGraphText(),
                                            graphCapture.GetPackageIdentityHex(),
                                            {},
                                            display,
                                            frozen,
                                            outError) == false)
        {
            return false;
        }
    }
    else
    {
        const ViewportReferenceCapture& referenceCapture = mCaptureWindow->GetCapture();
        renderer::ReferenceCaptureInfo referenceInfo{};
        Array<renderer::ReferencePixel> referencePixels;
        if (referenceCapture.GetInfo(referenceInfo) == true &&
            referenceCapture.CopyPixels(referencePixels, outError) == true)
        {
            if (FreezeRawBufferFromReferenceCapture({referencePixels.GetData(), referencePixels.GetSize()},
                                                    referenceInfo,
                                                    QStringLiteral("RT1 reference capture"),
                                                    referenceCapture.GetDisplayTransform(),
                                                    frozen,
                                                    outError) == false)
            {
                return false;
            }
        }
        else
        {
            outError = QStringLiteral("No linear capture is available in Capture images yet. Run a Render graph or RT1 "
                                      "capture first, or load a saved .lurgcap/.luhdr file.");
            return false;
        }
    }
    FreezeRawBuffer(frozen);
    return true;
}

void ReconstructionComparisonView::FreezeRawBuffer(const FrozenRawBuffer& buffer)
{
    StopReplay();
    mFrozenInput = buffer;
    mRouteResultA = {};
    mRouteResultA.Spec = BuildRouteSpecA();
    mRouteResultB = {};
    mRouteResultB.Spec = BuildRouteSpecB();
    mHasCrossRouteComparison = false;
    mCrossRouteComparison = {};
    mCrossRouteDifference = {};

    const uint32 maxX = mFrozenInput.Width > 0 ? mFrozenInput.Width - 1 : 0;
    const uint32 maxY = mFrozenInput.Height > 0 ? mFrozenInput.Height - 1 : 0;
    {
        const QSignalBlocker blockX(mPixelXSpin);
        const QSignalBlocker blockY(mPixelYSpin);
        mPixelXSpin->setRange(0, static_cast<int32>(maxX));
        mPixelYSpin->setRange(0, static_cast<int32>(maxY));
    }
    mSelectedPixelX = mFrozenInput.Width / 2;
    mSelectedPixelY = mFrozenInput.Height / 2;
    {
        const QSignalBlocker blockX(mPixelXSpin);
        const QSignalBlocker blockY(mPixelYSpin);
        mPixelXSpin->setValue(static_cast<int32>(mSelectedPixelX));
        mPixelYSpin->setValue(static_cast<int32>(mSelectedPixelY));
    }
    mStatusText = QStringLiteral("Froze raw buffer (%1 × %2, %3, SHA-256 %4).")
                      .arg(mFrozenInput.Width)
                      .arg(mFrozenInput.Height)
                      .arg(DescribeReconstructionColorSpace(mFrozenInput.Space), ShortenHash(mFrozenInput.InputSha256));
    mStatusLabel->setText(mStatusText);
    updateInputSummary();
    updateRouteDisplays();
    updatePixelReadout();
    updateControls();
}

bool ReconstructionComparisonView::FreezeFromFile(const QString& path, QString& outError)
{
    const ViewportDisplayTransform display =
        mCaptureWindow.isNull() == false ? mCaptureWindow->GetDisplayTransform() : ViewportDisplayTransform{};
    FrozenRawBuffer frozen;
    if (FreezeRawBufferFromFile(path, display, frozen, outError) == false)
    {
        return false;
    }
    FreezeRawBuffer(frozen);
    return true;
}

void ReconstructionComparisonView::SetRouteA(const ReconstructionRouteSpec& spec)
{
    mRouteSpecA = spec;
    if (mRouteSpecA.RouteId.isEmpty() == true)
    {
        mRouteSpecA.RouteId = QStringLiteral("route_a");
    }
    applyComboRouteChoice(*mRouteACombo, mRouteSpecA);
    updateRouteControls();
}

void ReconstructionComparisonView::SetRouteB(const ReconstructionRouteSpec& spec)
{
    mRouteSpecB = spec;
    if (mRouteSpecB.RouteId.isEmpty() == true)
    {
        mRouteSpecB.RouteId = QStringLiteral("route_b");
    }
    applyComboRouteChoice(*mRouteBCombo, mRouteSpecB);
    updateRouteControls();
}

ReconstructionRouteSpec ReconstructionComparisonView::BuildRouteSpecA() const
{
    return buildSpecFromCombo(*mRouteACombo, QStringLiteral("route_a"), mRouteSpecA);
}

ReconstructionRouteSpec ReconstructionComparisonView::BuildRouteSpecB() const
{
    return buildSpecFromCombo(*mRouteBCombo, QStringLiteral("route_b"), mRouteSpecB);
}

void ReconstructionComparisonView::SetHistoryInputsA(const TemporalHistoryInputs* inputsOrNull)
{
    mHasExplicitHistoryInputsA = inputsOrNull != nullptr;
    if (inputsOrNull != nullptr)
    {
        mExplicitHistoryInputsA = *inputsOrNull;
    }
    else
    {
        mExplicitHistoryInputsA = {};
    }
}

void ReconstructionComparisonView::SetHistoryInputsB(const TemporalHistoryInputs* inputsOrNull)
{
    mHasExplicitHistoryInputsB = inputsOrNull != nullptr;
    if (inputsOrNull != nullptr)
    {
        mExplicitHistoryInputsB = *inputsOrNull;
    }
    else
    {
        mExplicitHistoryInputsB = {};
    }
}

void ReconstructionComparisonView::SetNextStepCameraCut(bool isCameraCut)
{
    mIsNextStepCameraCut = isCameraCut;
    const QSignalBlocker blocker(mCameraCutButton);
    mCameraCutButton->setChecked(isCameraCut);
    updateRouteControls();
}

void ReconstructionComparisonView::ResetTemporalHistory()
{
    mHistoryStateA.Reset(ReconstructionHistoryResetReason::ManualReset);
    mHistoryStateB.Reset(ReconstructionHistoryResetReason::ManualReset);
    mHistoryFrameIndex = 0;
    mStatusText = QStringLiteral("Temporal history state reset manually.");
    mStatusLabel->setText(mStatusText);
    updateRouteControls();
}

void ReconstructionComparisonView::SetSelectedPixel(uint32 x, uint32 y)
{
    if (mFrozenInput.IsValid() == false)
    {
        return;
    }
    const uint32 clampedX = math::Min(x, mFrozenInput.Width - 1);
    const uint32 clampedY = math::Min(y, mFrozenInput.Height - 1);
    mSelectedPixelX = clampedX;
    mSelectedPixelY = clampedY;
    {
        const QSignalBlocker blockX(mPixelXSpin);
        const QSignalBlocker blockY(mPixelYSpin);
        mPixelXSpin->setValue(static_cast<int32>(clampedX));
        mPixelYSpin->setValue(static_cast<int32>(clampedY));
    }
    updatePixelReadout();
}

uint32 ReconstructionComparisonView::GetSelectedPixelX() const noexcept
{
    return mSelectedPixelX;
}

uint32 ReconstructionComparisonView::GetSelectedPixelY() const noexcept
{
    return mSelectedPixelY;
}

ReconstructionPixelInspection ReconstructionComparisonView::GetPixelInspection() const
{
    return InspectReconstructionPixel(mFrozenInput, mRouteResultA, mRouteResultB, mSelectedPixelX, mSelectedPixelY);
}

bool ReconstructionComparisonView::StartReplay(QString& outError)
{
    if (mFrozenInput.IsValid() == false)
    {
        outError = QStringLiteral("Freeze a raw capture buffer before running reconstruction routes.");
        return false;
    }

    const ReconstructionRouteSpec specA = BuildRouteSpecA();
    const ReconstructionRouteSpec specB = BuildRouteSpecB();
    TemporalHistoryInputs resolvedHistoryA;
    TemporalHistoryInputs resolvedHistoryB;
    const bool hasHistoryA =
        resolveHistoryInputs(specA, mHasExplicitHistoryInputsA, mExplicitHistoryInputsA, resolvedHistoryA);
    const bool hasHistoryB =
        resolveHistoryInputs(specB, mHasExplicitHistoryInputsB, mExplicitHistoryInputsB, resolvedHistoryB);

    const graphics::rhi::DeviceHandle device =
        mPreview.isNull() == false ? mPreview->GetDevice() : graphics::rhi::DeviceHandle{};
    const graphics::rhi::SurfaceHandle surface =
        mPreview.isNull() == false ? mPreview->GetSurface() : graphics::rhi::SurfaceHandle{};

    const ReconstructionRouteRequest requestA
    {
        .Spec = specA,
        .HistoryInputsOrNull = hasHistoryA == true ? &resolvedHistoryA : nullptr,
        .HistoryStateOrNull = &mHistoryStateA,
    };
    const ReconstructionRouteRequest requestB
    {
        .Spec = specB,
        .HistoryInputsOrNull = hasHistoryB == true ? &resolvedHistoryB : nullptr,
        .HistoryStateOrNull = &mHistoryStateB,
    };
    if (mRun.Start(device, surface, mFrozenInput, requestA, requestB, outError) == false)
    {
        return false;
    }

    ++mHistoryFrameIndex;
    if (mIsNextStepCameraCut == true)
    {
        mIsNextStepCameraCut = false;
        const QSignalBlocker blocker(mCameraCutButton);
        mCameraCutButton->setChecked(false);
    }

    mStatusText = mRun.GetStatus();
    mStatusLabel->setText(mStatusText);
    if (mRun.IsRunning() == true)
    {
        mServiceTimer.start();
        updateControls();
        return true;
    }

    // Both routes finished synchronously.
    mRouteResultA = mRun.GetRouteA();
    mRouteResultB = mRun.GetRouteB();
    mHasCrossRouteComparison = mRun.HasCrossRouteComparison();
    mCrossRouteComparison = mRun.GetCrossRouteComparison();
    mCrossRouteDifference = mRun.GetCrossRouteDifference();
    mEnvironmentProvenance = mRun.GetEnvironmentProvenance();
    updateInputSummary();
    updateRouteControls();
    updateRouteDisplays();
    updatePixelReadout();
    updateControls();
    Q_EMIT ReplayFinished();
    return true;
}

void ReconstructionComparisonView::StopReplay()
{
    mServiceTimer.stop();
    if (mRun.IsRunning() == true)
    {
        mRun.Stop();
        mRouteResultA = mRun.GetRouteA();
        mRouteResultB = mRun.GetRouteB();
        mHasCrossRouteComparison = mRun.HasCrossRouteComparison();
        mCrossRouteComparison = mRun.GetCrossRouteComparison();
        mCrossRouteDifference = mRun.GetCrossRouteDifference();
        mStatusText = mRun.GetStatus();
        mStatusLabel->setText(mStatusText);
        updateRouteDisplays();
        updatePixelReadout();
        updateControls();
        Q_EMIT ReplayFinished();
    }
}

bool ReconstructionComparisonView::IsRunning() const noexcept
{
    return mRun.IsRunning();
}

bool ReconstructionComparisonView::SaveChainToDirectory(const QString& directory,
                                                        QString& outManifestPath,
                                                        QString& outError) const
{
    ReconstructionChainSnapshot snapshot;
    snapshot.Input = mFrozenInput;
    snapshot.RouteA = mRouteResultA;
    snapshot.RouteB = mRouteResultB;
    snapshot.HasCrossRouteComparison = mHasCrossRouteComparison;
    snapshot.CrossRouteComparison = mCrossRouteComparison;
    snapshot.CrossRouteDifference = mCrossRouteDifference;
    snapshot.SelectedPixelX = mSelectedPixelX;
    snapshot.SelectedPixelY = mSelectedPixelY;
    snapshot.EnvironmentProvenance = mEnvironmentProvenance;
    return SaveReconstructionChain(directory, outManifestPath, snapshot, outError);
}

bool ReconstructionComparisonView::ReopenChainFromFile(const QString& manifestPath, QString& outError)
{
    StopReplay();
    ReconstructionChainSnapshot snapshot;
    if (LoadReconstructionChain(manifestPath, snapshot, outError) == false)
    {
        return false;
    }
    mFrozenInput = Move(snapshot.Input);
    mRouteResultA = Move(snapshot.RouteA);
    mRouteResultB = Move(snapshot.RouteB);
    mRouteSpecA = mRouteResultA.Spec;
    mRouteSpecB = mRouteResultB.Spec;
    mHasCrossRouteComparison = snapshot.HasCrossRouteComparison;
    mCrossRouteComparison = snapshot.CrossRouteComparison;
    mCrossRouteDifference = snapshot.CrossRouteDifference;
    mEnvironmentProvenance = snapshot.EnvironmentProvenance;
    applyComboRouteChoice(*mRouteACombo, mRouteSpecA);
    applyComboRouteChoice(*mRouteBCombo, mRouteSpecB);

    const uint32 maxX = mFrozenInput.Width > 0 ? mFrozenInput.Width - 1 : 0;
    const uint32 maxY = mFrozenInput.Height > 0 ? mFrozenInput.Height - 1 : 0;
    {
        const QSignalBlocker blockX(mPixelXSpin);
        const QSignalBlocker blockY(mPixelYSpin);
        mPixelXSpin->setRange(0, static_cast<int32>(maxX));
        mPixelYSpin->setRange(0, static_cast<int32>(maxY));
        mSelectedPixelX = math::Min(snapshot.SelectedPixelX, maxX);
        mSelectedPixelY = math::Min(snapshot.SelectedPixelY, maxY);
        mPixelXSpin->setValue(static_cast<int32>(mSelectedPixelX));
        mPixelYSpin->setValue(static_cast<int32>(mSelectedPixelY));
    }

    mStatusText = QStringLiteral("Reopened processing chain %1 · frozen SHA-256 %2 verified.")
                      .arg(QFileInfo(manifestPath).fileName(), ShortenHash(mFrozenInput.InputSha256));
    mStatusLabel->setText(mStatusText);
    updateInputSummary();
    updateRouteControls();
    updateRouteDisplays();
    updatePixelReadout();
    updateControls();
    return true;
}

const FrozenRawBuffer& ReconstructionComparisonView::GetFrozenInput() const noexcept
{
    return mFrozenInput;
}

const ReconstructionRouteResult& ReconstructionComparisonView::GetRouteA() const noexcept
{
    return mRouteResultA;
}

const ReconstructionRouteResult& ReconstructionComparisonView::GetRouteB() const noexcept
{
    return mRouteResultB;
}

const QString& ReconstructionComparisonView::GetStatusText() const noexcept
{
    return mStatusText;
}

void ReconstructionComparisonView::serviceRun()
{
    if (mRun.IsRunning() == false)
    {
        mServiceTimer.stop();
        return;
    }
    mRun.Service();
    mStatusText = mRun.GetStatus();
    mStatusLabel->setText(mStatusText);
    if (mRun.IsRunning() == false)
    {
        mServiceTimer.stop();
        mRouteResultA = mRun.GetRouteA();
        mRouteResultB = mRun.GetRouteB();
        mHasCrossRouteComparison = mRun.HasCrossRouteComparison();
        mCrossRouteComparison = mRun.GetCrossRouteComparison();
        mCrossRouteDifference = mRun.GetCrossRouteDifference();
        mEnvironmentProvenance = mRun.GetEnvironmentProvenance();
        updateInputSummary();
        updateRouteControls();
        updateRouteDisplays();
        updatePixelReadout();
        updateControls();
        Q_EMIT ReplayFinished();
    }
}

void ReconstructionComparisonView::updateRouteControls()
{
    const bool hasHistoryRoute = mRouteSpecA.Kind == ReconstructionRouteKind::TemporalHistory ||
                                 mRouteSpecB.Kind == ReconstructionRouteKind::TemporalHistory;
    mHistoryControls->setVisible(hasHistoryRoute);
    if (hasHistoryRoute == true)
    {
        const TemporalHistoryState& activeHistory =
            mRouteSpecB.Kind == ReconstructionRouteKind::TemporalHistory ? mHistoryStateB : mHistoryStateA;
        mHistoryStatusLabel->setText(
            QStringLiteral("History state: %1 frame(s) · resets: %2 (last: %3)%4")
                .arg(activeHistory.AccumulatedFrames)
                .arg(activeHistory.ResetCount)
                .arg(GetReconstructionHistoryResetReasonName(activeHistory.LastResetReason),
                     mIsNextStepCameraCut == true ? QStringLiteral(" · Camera cut armed") : QString()));
    }
}

void ReconstructionComparisonView::updateInputSummary()
{
    if (mFrozenInput.IsValid() == false)
    {
        mInputSummary->setText(
            QStringLiteral("No frozen input yet. Run a capture in Capture images and click Freeze current capture, or "
                           "load a saved .lurgcap/.luhdr file."));
        return;
    }
    QStringList lines;
    lines.append(QStringLiteral("Source: %1 (%2)")
                     .arg(mFrozenInput.SourceLabel, GetReconstructionSourceKindName(mFrozenInput.SourceKind)));
    lines.append(QStringLiteral("Input SHA-256: %1").arg(mFrozenInput.InputSha256));
    lines.append(QStringLiteral("Resolution: %1 × %2 · Samples: min %3 / max %4 / target %5 spp")
                     .arg(mFrozenInput.Width)
                     .arg(mFrozenInput.Height)
                     .arg(mFrozenInput.MinimumSamples)
                     .arg(mFrozenInput.MaximumSamples)
                     .arg(mFrozenInput.TargetSamples));
    lines.append(QStringLiteral("Space: %1").arg(DescribeReconstructionColorSpace(mFrozenInput.Space)));
    lines.append(QStringLiteral("Conversion order: %1").arg(mFrozenInput.ConversionOrder));
    lines.append(QStringLiteral("Raw buffer: %1 · Freeze time: %2 ms")
                     .arg(FormatByteCount(mFrozenInput.SourceRawBytes))
                     .arg(mFrozenInput.FreezeMilliseconds, 0, 'f', MILLISECOND_DECIMALS));
    mInputSummary->setText(lines.join(QLatin1Char('\n')));
}

void ReconstructionComparisonView::updateRouteDisplays()
{
    mInputImageView->SetImage(mFrozenInput.DisplayImage);
    mRouteAImageView->SetImage(mRouteResultA.DisplayOutput);
    mRouteAResidualView->SetImage(mRouteResultA.ResidualImage);
    mRouteBImageView->SetImage(mRouteResultB.DisplayOutput);
    mRouteBResidualView->SetImage(mRouteResultB.ResidualImage);
    mCrossDifferenceView->SetImage(mCrossRouteDifference);

    mRouteADetails->setText(DescribeRouteSummary(mRouteResultA));
    mRouteBDetails->setText(DescribeRouteSummary(mRouteResultB));
    if (mHasCrossRouteComparison == true)
    {
        mCrossDetails->setText(
            QStringLiteral("Route B vs Route A: %1").arg(DescribeReferenceComparison(mCrossRouteComparison)));
    }
    else
    {
        mCrossDetails->setText(QStringLiteral("Cross-route delta appears when both routes complete."));
    }
}

void ReconstructionComparisonView::updatePixelReadout()
{
    const bool hasInput = mFrozenInput.IsValid();
    const QPoint selectedPixel(static_cast<int32>(mSelectedPixelX), static_cast<int32>(mSelectedPixelY));
    mInputImageView->SetSelectedPixel(selectedPixel, hasInput);
    mRouteAImageView->SetSelectedPixel(selectedPixel, hasInput);
    mRouteAResidualView->SetSelectedPixel(selectedPixel, hasInput);
    mCrossDifferenceView->SetSelectedPixel(selectedPixel, hasInput);
    mRouteBImageView->SetSelectedPixel(selectedPixel, hasInput);
    mRouteBResidualView->SetSelectedPixel(selectedPixel, hasInput);

    const ReconstructionPixelInspection inspection = GetPixelInspection();
    mPixelReadout->setText(DescribeReconstructionPixelInspection(inspection, mRouteSpecA.Label, mRouteSpecB.Label));
}

void ReconstructionComparisonView::updateControls()
{
    const bool isRunning = mRun.IsRunning();
    const bool hasInput = mFrozenInput.IsValid();
    mFreezeCurrentButton->setEnabled(isRunning == false);
    mLoadFileButton->setEnabled(isRunning == false);
    mRouteACombo->setEnabled(isRunning == false);
    mRouteBCombo->setEnabled(isRunning == false);
    mRunButton->setEnabled(isRunning == false && hasInput == true);
    mStopButton->setEnabled(isRunning == true);
    mSaveChainButton->setEnabled(isRunning == false && hasInput == true);
    mReopenChainButton->setEnabled(isRunning == false);
    mPixelXSpin->setEnabled(hasInput == true);
    mPixelYSpin->setEnabled(hasInput == true);
}

void ReconstructionComparisonView::loadRawFileWithDialog()
{
    const QString path = QFileDialog::getOpenFileName(
        this,
        QStringLiteral("Load raw capture or image"),
        mLastDirectory,
        QStringLiteral("Ludus captures & images (*.lurgcap *.luhdr *.png);;All files (*)"));
    if (path.isEmpty() == true)
    {
        return;
    }
    mLastDirectory = QFileInfo(path).absolutePath();
    QString error;
    if (FreezeFromFile(path, error) == false)
    {
        mStatusText = std::move(error);
        mStatusLabel->setText(mStatusText);
    }
}

void ReconstructionComparisonView::saveChainWithDialog()
{
    const QString directory =
        QFileDialog::getExistingDirectory(this, QStringLiteral("Choose folder for processing chain"), mLastDirectory);
    if (directory.isEmpty() == true)
    {
        return;
    }
    mLastDirectory = directory;
    QString manifestPath;
    QString error;
    if (SaveChainToDirectory(directory, manifestPath, error) == false)
    {
        mStatusText = std::move(error);
        mStatusLabel->setText(mStatusText);
        return;
    }
    mStatusText = QStringLiteral("Saved processing chain to %1.").arg(manifestPath);
    mStatusLabel->setText(mStatusText);
}

void ReconstructionComparisonView::reopenChainWithDialog()
{
    const QString path =
        QFileDialog::getOpenFileName(this,
                                     QStringLiteral("Reopen reconstruction processing chain"),
                                     mLastDirectory,
                                     QStringLiteral("Reconstruction chains (*.lurecon.json);;JSON files (*.json)"));
    if (path.isEmpty() == true)
    {
        return;
    }
    mLastDirectory = QFileInfo(path).absolutePath();
    QString error;
    if (ReopenChainFromFile(path, error) == false)
    {
        mStatusText = std::move(error);
        mStatusLabel->setText(mStatusText);
    }
}

void ReconstructionComparisonView::applyComboRouteChoice(QComboBox& inoutCombo, const ReconstructionRouteSpec& spec)
{
    const QSignalBlocker blocker(&inoutCombo);
    int32 choice = ROUTE_CHOICE_RAW;
    if (spec.Kind == ReconstructionRouteKind::OidnRtHdr)
    {
        if (spec.OidnQuality == format::ProcessingQuality::Fast)
        {
            choice = ROUTE_CHOICE_OIDN_FAST;
        }
        else if (spec.OidnQuality == format::ProcessingQuality::High)
        {
            choice = ROUTE_CHOICE_OIDN_HIGH;
        }
        else
        {
            choice = ROUTE_CHOICE_OIDN_BALANCED;
        }
    }
    else if (spec.Kind == ReconstructionRouteKind::TemporalHistory)
    {
        choice = ROUTE_CHOICE_TEMPORAL;
    }
    const int32 index = inoutCombo.findData(choice);
    if (index >= 0)
    {
        inoutCombo.setCurrentIndex(index);
    }
}

ReconstructionRouteSpec ReconstructionComparisonView::buildSpecFromCombo(const QComboBox& combo,
                                                                         const QString& routeId,
                                                                         const ReconstructionRouteSpec& baseSpec) const
{
    const int32 choice = combo.currentData().toInt();
    ReconstructionRouteSpec spec;
    switch (choice)
    {
        case ROUTE_CHOICE_OIDN_FAST:
            spec = MakeOidnRouteSpec(routeId, format::ProcessingQuality::Fast);
            break;
        case ROUTE_CHOICE_OIDN_BALANCED:
            spec = MakeOidnRouteSpec(routeId, format::ProcessingQuality::Balanced);
            break;
        case ROUTE_CHOICE_OIDN_HIGH:
            spec = MakeOidnRouteSpec(routeId, format::ProcessingQuality::High);
            break;
        case ROUTE_CHOICE_TEMPORAL:
            spec = MakeTemporalHistoryRouteSpec(routeId, static_cast<float32>(mTemporalAlphaSpin->value()));
            break;
        default:
            spec = MakeRawPassthroughRouteSpec(routeId);
            break;
    }
    spec.ExpectedExtent = baseSpec.ExpectedExtent;
    spec.ShouldSimulateUnavailable = baseSpec.ShouldSimulateUnavailable;
    return spec;
}

bool ReconstructionComparisonView::resolveHistoryInputs(const ReconstructionRouteSpec& spec,
                                                        bool hasExplicitInputs,
                                                        const TemporalHistoryInputs& explicitInputs,
                                                        TemporalHistoryInputs& outResolved) const
{
    if (spec.IsHistoryEnabled == false && spec.Kind != ReconstructionRouteKind::TemporalHistory)
    {
        return false;
    }
    if (hasExplicitInputs == true)
    {
        outResolved = explicitInputs;
        return true;
    }
    if (mSupplyHistoryCheck->isChecked() == false)
    {
        return false;
    }
    return MakeStationaryTemporalHistoryInputs(
        QSize(static_cast<int32>(mFrozenInput.Width), static_cast<int32>(mFrozenInput.Height)),
        mHistoryFrameIndex,
        mIsNextStepCameraCut,
        outResolved);
}
} // namespace ludus::editor

#include "reconstruction_comparison_view.moc"
