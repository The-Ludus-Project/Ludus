#include "internal/reference_capture_window.h"
#include "design_tokens.h"

#include "internal/captured_image_view.h"
#include "internal/detector_measurement.h"
#include "internal/inspector_fields.h"
#include "internal/reference_comparison.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "internal/celestial_time_lapse_window.h"
#    include "internal/cpu_graph_run.h"
#    include "internal/graph_comparison_panel.h"
#    include "internal/preview_viewport.h"
#    include "internal/reconstruction_comparison_view.h"
#    include "internal/reference_power_view.h"
#    include "internal/render_graph_capture_profile.h"
#    include "internal/render_graph_preview.h"
#    include "internal/rt1_ray_path_view.h"
#endif
#include "internal/texture_inspection.h"
#include "internal/viewport_reference_capture.h"
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "internal/render_graph_document.h"
#    include "internal/render_graph_preview.h"
#    include "internal/renderer_workspace.h"
#    include "internal/viewport_graph_binding.h"
#    include "internal/viewport_graph_capture.h"
#    include "internal/viewport_raster_capture.h"
#    include "internal/wave_power.h"
#    include "internal/world_power_budget.h"
#    include "internal/world_workspace.h"
#endif

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/ray.h>

#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/tone_mapping.hpp>

#include <new>

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSpinBox>
#include <QStackedLayout>
#include <QStandardItemModel>
#include <QStringList>
#include <QTabWidget>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace renderer = graphics::renderer;
/// Combo indices; they equal ReferenceTraversal values.
constexpr int32 CPU_ORACLE_INDEX = static_cast<int32>(renderer::ReferenceTraversal::CpuOracle);
constexpr int32 NATIVE_QUERIES_INDEX = static_cast<int32>(renderer::ReferenceTraversal::NativeQueries);
constexpr int32 GPU_COMPUTE_INDEX = static_cast<int32>(renderer::ReferenceTraversal::GpuCompute);
constexpr float64 MILLISECONDS_PER_SECOND = 1000;
constexpr int32 QUICK_INSPECTION_SAMPLES = 16;
constexpr int32 DETAILED_COMPARISON_SAMPLES = 128;
constexpr int32 CUSTOM_SAMPLE_PRESET_INDEX = 2;
/// The settings column beside the image, in logical pixels: room for the "Long side" label and a field that shows
/// "Native ray queries" whole.
constexpr int32 SETTINGS_COLUMN_WIDTH = 288;
/// The image tabs never shrink below a preview that still shows a scene's shapes. With the column, the window
/// still fits a 680 px wide floating window beside the editor on a MacBook Air.
constexpr int32 PREVIEW_MINIMUM_WIDTH = 320;
constexpr int32 PREVIEW_MINIMUM_HEIGHT = 240;
/// The window opens at this size: the settings column and a 16:10 image beside it.
constexpr int32 DEFAULT_WINDOW_WIDTH = 1040;
constexpr int32 DEFAULT_WINDOW_HEIGHT = 660;

void FitCaptureMessage(QLabel& inoutLabel)
{
    // A path or package hash may be wider than the column. Keep its text selectable while letting the label
    // use the available width and wrap at word boundaries.
    inoutLabel.setTextFormat(Qt::PlainText);
    inoutLabel.setWordWrap(true);
    inoutLabel.setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    QSizePolicy policy = inoutLabel.sizePolicy();
    policy.setHorizontalPolicy(QSizePolicy::Ignored);
    inoutLabel.setSizePolicy(policy);
}

bool WriteAtomically(const QString& path, const QByteArray& bytes, QString& outError)
{
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly) == false || file.write(bytes) != bytes.size() || file.commit() == false)
    {
        outError = QStringLiteral("Could not write %1: %2").arg(path, file.errorString());
        return false;
    }
    return true;
}

/// One sentence on the thin lens a capture traces; empty for a pinhole.
QString DescribeLens(const renderer::ReferenceThinLens& lens)
{
    // Significant digits of a length, as the Camera tab's derived values show them.
    constexpr int32 LENGTH_DIGITS = 4;
    if (lens.ApertureDiameterWorld == 0)
    {
        return {};
    }
    const QString focus = lens.IsFocusedAtInfinity == true
                              ? QStringLiteral("infinity")
                              : QString::number(static_cast<float64>(lens.FocusDistanceWorld), 'g', LENGTH_DIGITS);
    return QStringLiteral(" Traces the World camera's aperture of %1 world units, focused at %2.")
        .arg(QString::number(static_cast<float64>(lens.ApertureDiameterWorld), 'g', LENGTH_DIGITS), focus);
}

/// One sentence on how a capture's images are displayed: the viewport's exposure when a ToneMap draws its output.
QString DescribeDisplay(const renderer::ViewDescription& view, const ViewportDisplayTransform& display, bool hasToneMap)
{
    // Decimal places of an exposure value or compensation, as the viewport's Exposure menu shows them.
    constexpr int32 EXPOSURE_DECIMALS = 1;
    const QString curve =
        display.Curve == renderer::ToneCurve::PbrNeutral ? QStringLiteral("PBR Neutral") : QStringLiteral("Reinhard");
    if (hasToneMap == false)
    {
        return QStringLiteral(" Displayed at exposure one with %1.").arg(curve);
    }
    const QString compensation =
        view.RasterExposureStops != 0
            ? QStringLiteral(", %1 stops")
                  .arg(static_cast<float64>(view.RasterExposureStops), 0, 'f', EXPOSURE_DECIMALS)
            : QString{};
    const QString base =
        view.Exposure == renderer::ExposureMode::Physical
            ? QStringLiteral("EV100 %1").arg(static_cast<float64>(view.ExposureValue100), 0, 'f', EXPOSURE_DECIMALS)
            : QStringLiteral("graph exposure");
    return QStringLiteral(" Displayed with the viewport's exposure: %1%2, %3.").arg(base, compensation, curve);
}
/// A sentence for a capture whose image ignores the World's medium, or empty when the World has none.
QString DescribeUntransportedMedium(const PreviewMedium& medium)
{
    return medium.IsPresent() == true
               ? QStringLiteral(" Render graph and raster images do not transport the Absorbing Medium '%1'; only "
                                "the RT1 reference shows it.")
                     .arg(medium.Name)
               : QString();
}
} // namespace

CaptureProgressView DescribeCaptureProgress(bool isRunning, int32 samples, int32 targetSamples) noexcept
{
    CaptureProgressView view;
    if (isRunning == false && samples <= 0)
    {
        return view;
    }
    view.IsVisible = true;
    if (targetSamples <= 0 || (isRunning == true && samples <= 0))
    {
        view.IsBusy = true;
        return view;
    }
    view.Maximum = targetSamples;
    view.Value = samples < targetSamples ? samples : targetSamples;
    return view;
}

QString DescribeReferenceTraversal(renderer::ReferenceTraversal traversal)
{
    switch (traversal)
    {
        case renderer::ReferenceTraversal::CpuOracle:
            return QStringLiteral("CPU oracle");
        case renderer::ReferenceTraversal::GpuCompute:
            return QStringLiteral("GPU compute");
        default:
            return QStringLiteral("native ray queries");
    }
}

QString DescribeGlassBlockedLight(const renderer::ReferenceCaptureInfo& info)
{
    if (info.GlassBlockedLightSamples == 0 || info.CommittedSamples == 0)
    {
        return {};
    }
    constexpr float64 PERCENT = 100;
    const float64 share =
        PERCENT * static_cast<float64>(info.GlassBlockedLightSamples) / static_cast<float64>(info.CommittedSamples);
    return QStringLiteral("Light is missing behind solid glass: a light was blocked on %1% of samples. For flat window "
                          "glass, use a thin dielectric material (pbrt thindielectric), which lets this light through.")
        .arg(share, 0, 'g', 2);
}

void PopulateReferenceTraversalChoices(QComboBox& inoutChoice, renderer::ReferenceTraversal traversal)
{
    // Item order follows ReferenceTraversal so indices convert directly.
    inoutChoice.insertItem(NATIVE_QUERIES_INDEX, QStringLiteral("Native ray queries"));
    inoutChoice.insertItem(CPU_ORACLE_INDEX, QStringLiteral("CPU oracle"));
    inoutChoice.insertItem(GPU_COMPUTE_INDEX, QStringLiteral("GPU compute"));
    inoutChoice.setCurrentIndex(static_cast<int32>(traversal));
    inoutChoice.setToolTip(QStringLiteral("CPU oracle traces a CPU BVH and runs everywhere. GPU compute runs the "
                                          "same path tracer, BVH included, in compute shaders on any GPU with "
                                          "compute support. Native ray queries use the GPU's ray tracing "
                                          "hardware. Neither GPU option falls back to the CPU."));
}

void UpdateReferenceTraversalAvailability(QComboBox& inoutChoice,
                                          const RenderPreview* previewOrNull,
                                          bool shouldSelectDefault)
{
    bool isNativeAvailable = false;
    bool isComputeAvailable = false;
    if (previewOrNull != nullptr && previewOrNull->HasDevice() == true)
    {
#if defined(LUDUS_EDITOR_REFERENCE_NATIVE_QUERIES)
        graphics::rhi::RayCapabilities rayCapabilities;
        isNativeAvailable = graphics::rhi::GetRayCapabilities(previewOrNull->GetDevice(), rayCapabilities) ==
                                graphics::rhi::RasterStatus::Ready &&
                            rayCapabilities.MaxRays >= 2;
#endif
#if defined(LUDUS_EDITOR_REFERENCE_COMPUTE)
        graphics::rhi::ComputeCapabilities computeCapabilities;
        isComputeAvailable = graphics::rhi::GetComputeCapabilities(previewOrNull->GetDevice(), computeCapabilities) ==
                             graphics::rhi::RasterStatus::Ready;
#endif
    }
    // Native ray queries transport neither an absorbing medium nor skin's subsurface light, so a World with either
    // offers the other two.
    const bool hasMedium = previewOrNull != nullptr && previewOrNull->Scene().Medium.IsPresent() == true;
    const QString subsurface =
        previewOrNull != nullptr ? FindReferenceSubsurfaceMaterialName(previewOrNull->Scene()) : QString();
    const bool isNativeExcluded = hasMedium == true || subsurface.isEmpty() == false;
    QStandardItemModel* modelOrNull = qobject_cast<QStandardItemModel*>(inoutChoice.model());
    if (modelOrNull != nullptr)
    {
        QStandardItem* nativeItem = modelOrNull->item(NATIVE_QUERIES_INDEX);
        nativeItem->setEnabled(isNativeAvailable == true && isNativeExcluded == false);
        QString tip;
        if (hasMedium == true)
        {
            tip = QStringLiteral("The World's Absorbing Medium '%1' needs the CPU oracle or GPU compute; native ray "
                                 "queries do not transport media.")
                      .arg(previewOrNull->Scene().Medium.Name);
        }
        else if (subsurface.isEmpty() == false)
        {
            tip = QStringLiteral("The skin material '%1' scatters light below its surface, which needs the CPU oracle "
                                 "or GPU compute; native ray queries do not trace it.")
                      .arg(subsurface);
        }
        nativeItem->setToolTip(tip);
        modelOrNull->item(GPU_COMPUTE_INDEX)->setEnabled(isComputeAvailable);
    }
    // Leaving native ray queries changes only the next capture's setting, so it needs no confirmation.
    if (shouldSelectDefault == true || (isNativeExcluded == true && inoutChoice.currentIndex() == NATIVE_QUERIES_INDEX))
    {
        inoutChoice.setCurrentIndex(isComputeAvailable == true ? GPU_COMPUTE_INDEX : CPU_ORACLE_INDEX);
    }
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
struct ReferenceCaptureWindow::PowerCapturePair final
{
    enum class Phase : uint8
    {
        WithMask,
        WithoutMask,
        Complete,
        Failed
    };
    Phase Stage = Phase::WithMask;
    RenderScene WithMask;
    RenderScene WithoutMask;
    ViewportReferenceSettings Reference;
    ViewportRasterSource Graph;
    renderer::ViewDescription View;
    QSize RequestedExtent;
    QSize Extent;
    QString GraphProfile;
    QString WithMaskPath;
    QString WithoutMaskPath;
    QString Error;
    bool ShouldCaptureGraph = false;
};
#endif

ReferenceCaptureWindow::ReferenceCaptureWindow(RenderPreview* preview,
                                               QWidget* parentOrNull,
                                               [[maybe_unused]] WorldWorkspace* workspaceOrNull)
    : QWidget(parentOrNull, Qt::Window), mPreview(preview),
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
      mWorldWorkspace(workspaceOrNull),
#endif
      mLongSide(new QSpinBox(this)), mSamples(new QSpinBox(this)), mSamplePreset(new QComboBox(this)),
      mSamplePresetDescription(new QLabel(this)), mGraphSamples(new QSpinBox(this)), mMaxDepth(new QSpinBox(this)),
      mTraversal(new QComboBox(this)), mCenterRays(new QCheckBox(QStringLiteral("Trace pixel centres"), this)),
      mCaptureButton(new QPushButton(QStringLiteral("Capture"), this)),
      mStopButton(new QPushButton(QStringLiteral("Stop"), this)),
      mSaveButton(new QPushButton(QStringLiteral("Save…"), this)), mProgress(new QProgressBar(this)),
      mStatus(new QLabel(this)), mComparisonText(new QLabel(this)),
      mImageView(new CapturedImageView(QStringLiteral("reference"), this)), mSource(new QComboBox(this)),
      mGraph(new ElidedLabel(QString(), this)), mGraphProblem(new QLabel(this)), mGraphTarget(new QComboBox(this)),
      mSettingsForm(new QFormLayout)
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
      ,
      mComparisonPanel(new GraphComparisonPanel(*this)),
      mCompareWith(new QPushButton(QStringLiteral("Compare with…"), this)), mResultLayout(new QStackedLayout)
#endif
{
    setObjectName(QStringLiteral("referenceCaptureWindow"));
    setWindowTitle(QStringLiteral("Reference capture"));
    mLongSide->setObjectName(QStringLiteral("referenceLongSide"));
    mLongSide->setRange(static_cast<int32>(MINIMUM_REFERENCE_LONG_SIDE),
                        static_cast<int32>(MAXIMUM_REFERENCE_LONG_SIDE));
    mLongSide->setValue(static_cast<int32>(ViewportReferenceSettings{}.LongSide));
    mLongSide->setSuffix(QStringLiteral(" px"));
    mLongSide->setToolTip(QStringLiteral("Long side of the image; the short side follows the viewport's aspect. "
                                         "A comparison uses the render graph's output extent for this size."));
    mSamples->setObjectName(QStringLiteral("referenceSamples"));
    mSamples->setRange(1, static_cast<int32>(MAXIMUM_REFERENCE_SAMPLES));
    mSamples->setValue(QUICK_INSPECTION_SAMPLES);
    mSamples->setSuffix(QStringLiteral(" spp"));
    mSamples->setToolTip(QStringLiteral("Samples per pixel at completion. Noise falls with the square root "
                                        "of the sample count."));
    // Thanks to Gregory J. Ward, Making Global Illumination User-Friendly (RT '95, §§4–5), for
    // mapping qualitative choices to explicit settings. Here the presets only set the RT1 sample budget.
    // https://radsite.lbl.gov/radiance/papers/erw95.1/paper.pdf
    mSamplePreset->setObjectName(QStringLiteral("referenceSamplePreset"));
    mSamplePreset->addItem(QStringLiteral("Quick inspection"), QUICK_INSPECTION_SAMPLES);
    mSamplePreset->addItem(QStringLiteral("Detailed comparison"), DETAILED_COMPARISON_SAMPLES);
    mSamplePreset->addItem(QStringLiteral("Custom"), 0);
    mSamplePresetDescription->setWordWrap(true);
    mSamplePresetDescription->setProperty("visualRole", QStringLiteral("secondary"));
    mGraphSamples->setObjectName(QStringLiteral("referenceGraphSamples"));
    mGraphSamples->setRange(1, static_cast<int32>(MAXIMUM_REFERENCE_SAMPLES));
    mGraphSamples->setValue(static_cast<int32>(ViewportReferenceSettings{}.Samples));
    mMaxDepth->setObjectName(QStringLiteral("referenceMaxDepth"));
    mMaxDepth->setRange(1, static_cast<int32>(MAXIMUM_REFERENCE_DEPTH));
    mMaxDepth->setValue(static_cast<int32>(ViewportReferenceSettings{}.MaxDepth));
    mMaxDepth->setToolTip(QStringLiteral("Maximum scattering events per path. Light needing more bounces is "
                                         "omitted, which darkens the image slightly."));
    mTraversal->setObjectName(QStringLiteral("referenceTraversal"));
    PopulateReferenceTraversalChoices(*mTraversal, ViewportReferenceSettings{}.Traversal);
    mCenterRays->setObjectName(QStringLiteral("referenceCenterRays"));
    mCenterRays->setChecked(ViewportReferenceSettings{}.ShouldCenterRays);
    mCenterRays->setToolTip(QStringLiteral("Trace each camera ray through its pixel's centre, as a render graph does, "
                                           "instead of a random point in the pixel. Edges then alias as the graph's "
                                           "do, so a comparison measures shading rather than antialiasing."));
    mSource->setObjectName(QStringLiteral("referenceSource"));
    mSource->insertItem(CAPTURE_SOURCE_REFERENCE_INDEX, QStringLiteral("RT1 reference"));
    mSource->insertItem(CAPTURE_SOURCE_GRAPH_INDEX, QStringLiteral("Render graph"));
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mSource->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    mSource->insertItem(CAPTURE_SOURCE_CPU_INDEX, QStringLiteral("Render graph · CPU"));
    mCpu = new CpuGraphRun(this);
    connect(mCpu, &CpuGraphRun::Progress, this, [this](const QString& text) {
        mProgressSamples = 0;
        mProgressTarget = 0;
        mMessage = text;
        updateControls();
        updateStatus();
    });
    connect(mCpu, &CpuGraphRun::Finished, this, [this](const CpuGraphImage& image, const QString& error) {
        mMessage = error;
        if (error.isEmpty() == true)
        {
            mIsComparing = false;
            mIsCapturingGraph = false;
            resetCaptureResult();
            mHasCpuResult = true;
            mImage = image.Image;
            mImageView->setAccessibleName(QStringLiteral("CPU render graph image"));
            showImages();
            mMessage = QStringLiteral("CPU · %1 · %2 · %3 × %4 · Frame %5")
                           .arg(mCpu->GetOrigin().Configuration, image.Output)
                           .arg(mImage.width())
                           .arg(mImage.height())
                           .arg(image.Frame);
        }
        updateControls();
        updateStatus();
        Q_EMIT CaptureFinished();
    });
    mSource->setToolTip(
        QStringLiteral("RT1 reference path-traces the scene as ground truth. Render graph saves "
                       "the linear mean of its Accumulate. CPU renders one frame of the selected "
                       "configuration and output from trusted graph sources. Set placement and export devices "
                       "in World Graph → Execution."));
#else
    mSource->setToolTip(QStringLiteral("RT1 reference path-traces the scene as ground truth. Render graph saves "
                                       "the linear mean of its Accumulate."));
#endif
    // Settings sit in one column of aligned labels and fields that fill it on every platform; macOS would keep each
    // field at its own width and leave a ragged edge.
    QFormLayout* form = mSettingsForm;
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setRowWrapPolicy(QFormLayout::DontWrapRows);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    form->setContentsMargins(0, 0, 0, 0);
    // The graph summary is one quiet line under the Graph choice; its tooltip carries the whole of it.
    mGraph->setObjectName(QStringLiteral("referenceGraph"));
    mGraph->setProperty("visualRole", QStringLiteral("secondary"));
    mGraphTarget->setObjectName(QStringLiteral("referenceGraphTarget"));
    // Library entries can contain a full graph path, configuration and output name.
    mGraphTarget->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    mGraphTarget->insertItem(CAPTURE_GRAPH_VIEWPORT_INDEX, QStringLiteral("Viewport output"));
    form->addRow(QStringLiteral("Source"), mSource);
    mGraphProblem->setObjectName(QStringLiteral("referenceGraphProblem"));
    FitCaptureMessage(*mGraphProblem);
    mGraphProblem->hide();
    form->addRow(QStringLiteral("Graph"), mGraphTarget);
    form->addRow(QString(), mGraph);
    form->addRow(QString(), mGraphProblem);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mCompareWith->setObjectName(QStringLiteral("referenceCompareWith"));
    mCompareWith->setFlat(true);
    mCompareWith->setProperty("visualRole", QStringLiteral("ghost"));
    QWidget* comparisonSettings = new QWidget(this);
    QVBoxLayout* comparisonLayout = new QVBoxLayout(comparisonSettings);
    comparisonLayout->setContentsMargins(0, 0, 0, 0);
    comparisonLayout->setSpacing(0);
    comparisonLayout->addWidget(mCompareWith, 0, Qt::AlignLeft);
    comparisonLayout->addWidget(mComparisonPanel);
    form->addRow(comparisonSettings);
    connect(mCompareWith, &QPushButton::clicked, this, &ReferenceCaptureWindow::expandGraphComparison);
    connect(mComparisonPanel, &GraphComparisonPanel::ConfigurationChanged, this, [this]() {
        mComparisonPanel->SetWorldContext(mPreview.data(),
                                          mWorldWorkspace.isNull() == false ? mWorldWorkspace->Path() : QString{});
        if (mComparisonPanel->IsExperimentMode() == true)
        {
            const QSize drawable = mPreview.isNull() == false ? mPreview->GetDrawableSize() : QSize{};
            mComparisonPanel->RefreshExperimentPreview(getReferenceSettings(), drawable);
            mResultLayout->setCurrentWidget(mComparisonPanel->GetResultView());
        }
        requestCaptureProfile();
        updateControls();
        updateStatus();
        if (mComparisonPanel->IsConfigured() == false)
        {
            mCompareWith->setFocus(Qt::OtherFocusReason);
        }
    });
    connect(mComparisonPanel, &GraphComparisonPanel::RunChanged, this, [this]() {
        mMessage = mComparisonPanel->GetStatus();
        updateControls();
        updateStatus();
    });
    connect(mComparisonPanel, &GraphComparisonPanel::Finished, this, [this]() { Q_EMIT CaptureFinished(); });
    connect(mComparisonPanel,
            &GraphComparisonPanel::RepeatRowActivated,
            this,
            [this](const QString& manifestPath, const QString& rowId) {
                QString error;
                if (StartRepeatExperimentRow(manifestPath, rowId, error) == false)
                {
                    mMessage = Move(error);
                    updateStatus();
                }
            });
    mComparisonPanel->SetWorldContext(mPreview.data(),
                                      mWorldWorkspace.isNull() == false ? mWorldWorkspace->Path() : QString{});
#endif
    form->addRow(QStringLiteral("Long side"), mLongSide);
    form->addRow(QStringLiteral("Sample preset"), mSamplePreset);
    form->addRow(mSamplePresetDescription);
    form->addRow(QStringLiteral("Samples"), mSamples);
    form->addRow(QStringLiteral("Samples"), mGraphSamples);
    form->setRowVisible(mGraphSamples, false);
    form->addRow(QStringLiteral("Max depth"), mMaxDepth);
    form->addRow(QStringLiteral("Traversal"), mTraversal);
    form->addRow(mCenterRays);

    mCaptureButton->setObjectName(QStringLiteral("referenceCapture"));
    mCaptureButton->setProperty("visualRole", QStringLiteral("primary"));
    mCaptureButton->setToolTip(QStringLiteral("Render the viewport's current camera and scene. Navigating or "
                                              "editing afterwards does not change a running capture."));
    mStopButton->setObjectName(QStringLiteral("referenceStop"));
    mSaveButton->setObjectName(QStringLiteral("referenceSave"));
    mSaveButton->setToolTip(QStringLiteral("Write the linear LUHDR01 capture and a display PNG beside it, plus the "
                                           "render graph image, difference image and metrics of a comparison. An "
                                           "unfinished capture is saved as partial."));
    // The primary action and Stop share the first row; the actions on a finished capture follow.
    QHBoxLayout* buttons = new QHBoxLayout;
    buttons->setSpacing(design::SPACING_SMALL);
    buttons->addWidget(mCaptureButton, 1);
    buttons->addWidget(mStopButton);
    QHBoxLayout* resultButtons = new QHBoxLayout;
    resultButtons->setSpacing(design::SPACING_SMALL);
    resultButtons->addStretch(1);
    resultButtons->addWidget(mSaveButton);

    mProgress->setObjectName(QStringLiteral("referenceProgress"));
    mProgress->setAccessibleName(QStringLiteral("Capture progress"));
    mProgress->setTextVisible(false);
    mProgress->setRange(0, 1);
    mProgress->setValue(0);
    mProgress->hide();
    mStatus->setObjectName(QStringLiteral("referenceStatus"));
    FitCaptureMessage(*mStatus);
    mComparisonText->setObjectName(QStringLiteral("referenceComparison"));
    FitCaptureMessage(*mComparisonText);
    mImageView->setObjectName(QStringLiteral("referenceImage"));
    mImageView->setAccessibleName(QStringLiteral("Reference image"));
    mImageView->setMinimumSize(PREVIEW_MINIMUM_WIDTH, PREVIEW_MINIMUM_HEIGHT);

    // Settings, actions and what the capture is doing read top to bottom in a column at the leading edge; the
    // images take the rest of the window. A short window scrolls the column rather than squeezing it.
    QWidget* settings = new QWidget;
    settings->setObjectName(QStringLiteral("referenceSettings"));
    QVBoxLayout* settingsLayout = new QVBoxLayout(settings);
    settingsLayout->setContentsMargins(0, 0, 0, 0);
    settingsLayout->setSpacing(design::SPACING_SMALL);
    QLabel* capturePurpose = new QLabel(
        QStringLiteral("Render the current viewport camera to inspect lighting or compare with a reference image."),
        settings);
    capturePurpose->setWordWrap(true);
    settingsLayout->addWidget(capturePurpose);
    settingsLayout->addSpacing(design::SPACING_SMALL);
    settingsLayout->addLayout(form);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mTimeLapseButtonOrNull = new QPushButton(QStringLiteral("Time-lapse…"), this);
    mTimeLapseButtonOrNull->setObjectName(QStringLiteral("referenceTimeLapse"));
    mTimeLapseButtonOrNull->setToolTip(QStringLiteral("Set a range of Earth times and export from the saved World "
                                                      "camera with this Source, Graph and quality."));
    settingsLayout->addWidget(mTimeLapseButtonOrNull);
    connect(mTimeLapseButtonOrNull, &QPushButton::clicked, this, &ReferenceCaptureWindow::openTimeLapse);
#endif
    settingsLayout->addWidget(mProgress);
    settingsLayout->addWidget(mStatus);
    settingsLayout->addWidget(mComparisonText);
    settingsLayout->addStretch(1);
    QScrollArea* settingsScroll = new QScrollArea(this);
    settingsScroll->setObjectName(QStringLiteral("referenceSettingsScroll"));
    settingsScroll->setWidget(settings);
    settingsScroll->setWidgetResizable(true);
    settingsScroll->setFrameShape(QFrame::NoFrame);
    settingsScroll->setFixedWidth(SETTINGS_COLUMN_WIDTH);

    QWidget* capturePage = new QWidget(this);
    QGridLayout* captureLayout = new QGridLayout(capturePage);
    captureLayout->setContentsMargins(design::SPACING_MEDIUM,
                                      design::SPACING_MEDIUM,
                                      design::SPACING_MEDIUM,
                                      design::SPACING_MEDIUM);
    captureLayout->setHorizontalSpacing(design::SPACING_LARGE);
    captureLayout->setVerticalSpacing(design::SPACING_SMALL);
    captureLayout->setColumnStretch(1, 1);
    captureLayout->setRowStretch(0, 1);
    captureLayout->addWidget(settingsScroll, 0, 0);
    QVBoxLayout* actions = new QVBoxLayout;
    actions->setSpacing(design::SPACING_SMALL);
    actions->addLayout(buttons);
    actions->addLayout(resultButtons);
    captureLayout->addLayout(actions, 1, 0);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mResultLayout->addWidget(mImageView);
    mResultLayout->addWidget(mComparisonPanel->GetResultView());
    captureLayout->addLayout(mResultLayout, 0, 1, 2, 1);
#else
    captureLayout->addWidget(mImageView, 0, 1, 2, 1);
#endif

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    QTabWidget* workflows = new QTabWidget(this);
    workflows->setObjectName(QStringLiteral("referenceWorkflows"));
    workflows->setAccessibleName(QStringLiteral("Reference capture tools"));
    const int32 captureIndex = workflows->addTab(capturePage, QStringLiteral("Capture images"));
    workflows->setTabToolTip(captureIndex, QStringLiteral("Render or compare images from the viewport camera."));
    const int32 surfaceLightIndex = workflows->addTab(
        new ReferencePowerView(*workflows, *capturePage, *this, qobject_cast<PreviewViewport*>(parentOrNull)),
        QStringLiteral("Surface light comparison"));
    workflows->setTabToolTip(surfaceLightIndex,
                             QStringLiteral("Compare light reaching a surface with and without one mesh."));
    const int32 worldIndex = workflows->addTab(CreateWorldPowerBudgetView(preview, workspaceOrNull, workflows),
                                               QStringLiteral("World power"));
    workflows->setTabToolTip(worldIndex, QStringLiteral("Measure where light goes in the loaded World."));
    const int32 waveIndex = workflows->addTab(wave_power::CreateView(preview, workflows), QStringLiteral("Wave power"));
    workflows->setTabToolTip(waveIndex,
                             QStringLiteral("Measure signed wave flux on a closed surface around a PEC screen."));
    mDetectorView = CreateDetectorView(preview, workflows);
    const int32 detectorIndex = workflows->addTab(mDetectorView, QStringLiteral("Detector"));
    workflows->setTabToolTip(
        detectorIndex,
        QStringLiteral("Measure the field behind half-planes and planar masks on the World's Virtual Detector."));
    // Its controls column and three image columns need more width than the floating window has; scroll them
    // there rather than widening every tab of the window.
    QScrollArea* reconstructionScroll = new QScrollArea(workflows);
    reconstructionScroll->setObjectName(QStringLiteral("reconstructionComparisonScroll"));
    reconstructionScroll->setWidgetResizable(true);
    reconstructionScroll->setFrameShape(QFrame::NoFrame);
    reconstructionScroll->setWidget(new ReconstructionComparisonView(preview, *this, reconstructionScroll));
    const int32 reconstructionIndex =
        workflows->addTab(reconstructionScroll, QStringLiteral("Reconstruction comparison"));
    workflows->setTabToolTip(
        reconstructionIndex,
        QStringLiteral("Freeze one raw linear buffer and replay it through two reconstruction routes."));
    const int32 rt1PathIndex =
        workflows->addTab(new Rt1RayPathView(preview, *this, workflows), QStringLiteral("RT1 ray path"));
    workflows->setTabToolTip(
        rt1PathIndex,
        QStringLiteral("Replay one addressed RT1 pixel and sample and inspect its bounded path in World."));
    layout->addWidget(workflows);
#else
    layout->addWidget(capturePage);
#endif
    resize(DEFAULT_WINDOW_WIDTH, DEFAULT_WINDOW_HEIGHT);

    mServiceTimer.setInterval(0);
    connect(&mServiceTimer, &QTimer::timeout, this, &ReferenceCaptureWindow::service);
    connect(mCaptureButton, &QPushButton::clicked, this, [this]() { static_cast<void>(StartCapture()); });
    connect(mStopButton, &QPushButton::clicked, this, &ReferenceCaptureWindow::StopCapture);
    connect(mSaveButton, &QPushButton::clicked, this, &ReferenceCaptureWindow::saveWithDialog);
    const auto reportImageSave = [this](const QString& message) {
        mMessage = message;
        updateStatus();
    };
    connect(mImageView, &CapturedImageView::SaveReported, this, reportImageSave);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    connect(mComparisonPanel, &GraphComparisonPanel::ImageSaveReported, this, reportImageSave);
#endif
    const auto applySamplePreset = [this](int32 index) {
        const int32 samples = mSamplePreset->itemData(index).toInt();
        if (samples > 0)
        {
            const QSignalBlocker blocker(mSamples);
            mSamples->setValue(samples);
        }
        switch (samples)
        {
            case QUICK_INSPECTION_SAMPLES:
                mSamplePresetDescription->setText(
                    QStringLiteral("Shorter wait for broad lighting and material checks."));
                break;
            case DETAILED_COMPARISON_SAMPLES:
                mSamplePresetDescription->setText(
                    QStringLiteral("Longer wait for less noise in subtle lighting comparisons."));
                break;
            default:
                mSamplePresetDescription->setText(QStringLiteral("Enter your own samples per pixel."));
                break;
        }
    };
    connect(mSamplePreset, &QComboBox::currentIndexChanged, this, applySamplePreset);
    connect(mSamples, &QSpinBox::valueChanged, this, [this]() {
        mSamplePreset->setCurrentIndex(CUSTOM_SAMPLE_PRESET_INDEX);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        if (mComparisonPanel->IsExperimentMode() == true)
        {
            const QSize drawable = mPreview.isNull() == false ? mPreview->GetDrawableSize() : QSize{};
            mComparisonPanel->RefreshExperimentPreview(getReferenceSettings(), drawable);
            updateControls();
        }
#endif
    });
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    connect(mLongSide, &QSpinBox::valueChanged, this, [this]() {
        if (mComparisonPanel->IsExperimentMode() == true)
        {
            const QSize drawable = mPreview.isNull() == false ? mPreview->GetDrawableSize() : QSize{};
            mComparisonPanel->RefreshExperimentPreview(getReferenceSettings(), drawable);
            updateControls();
        }
    });
#endif
    applySamplePreset(mSamplePreset->currentIndex());
    connect(mSource, &QComboBox::currentIndexChanged, this, [this]() {
        updateGraphDescription();
        requestCaptureProfile();
        updateControls();
        updateStatus();
    });
    connect(mGraphTarget, &QComboBox::currentIndexChanged, this, [this]() {
        updateGraphDescription();
        requestCaptureProfile();
        updateControls();
        updateStatus();
    });
    connect(mTraversal, &QComboBox::activated, this, [this]() { mHasSelectedTraversal = true; });
    if (mPreview.isNull() == false)
    {
        connect(mPreview, &RenderPreview::Changed, this, &ReferenceCaptureWindow::updateTraversalAvailability);
        connect(mPreview, &RenderPreview::Stopped, this, &ReferenceCaptureWindow::updateTraversalAvailability);
        // Both captures' renderers live on the preview's device and must go before it.
        connect(mPreview, &RenderPreview::DeviceStopping, this, [this]() {
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
            mComparisonPanel->Stop();
#endif
            if (mServiceTimer.isActive() == true || mCapture.GetPhase() != ViewportReferencePhase::Idle ||
                isRasterRendering() == true)
            {
                stopService();
                releaseCaptures();
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
                mPowerCapturePair.Reset();
#endif
                mMessage = QStringLiteral("The viewport device stopped; the capture was cancelled.");
                updateControls();
                updateStatus();
                Q_EMIT CaptureFinished();
            }
        });
    }
    updateTraversalAvailability();
    updateComparisonAvailability();
    updateGraphDescription();
    updateControls();
    updateStatus();
}

ReferenceCaptureWindow::~ReferenceCaptureWindow()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mTimeLapse.isNull() == false)
    {
        disconnect(mTimeLapse, nullptr, this, nullptr);
        delete mTimeLapse.data();
    }
    disconnect(mComparisonPanel, nullptr, this, nullptr);
    mComparisonPanel->Stop();
#endif
    stopService();
    releaseCaptures();
}

void ReferenceCaptureWindow::SetProjectGraph(RendererWorkspace* workspaceOrNull)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    RenderGraphPreview* graphOrNull = workspaceOrNull != nullptr ? workspaceOrNull->GetPreviewOrNull() : nullptr;
    SetDetectorViewGraph(*mDetectorView, graphOrNull);
    if (mProjectWorkspace.data() != workspaceOrNull || mProjectGraph.data() != graphOrNull)
    {
        if (mProjectWorkspace.isNull() == false)
        {
            disconnect(mProjectWorkspace, nullptr, this, nullptr);
        }
        if (mProjectGraph.isNull() == false)
        {
            disconnect(mProjectGraph, nullptr, this, nullptr);
        }
        if (mCaptureProfile.isNull() == false)
        {
            disconnect(mCaptureProfile, nullptr, this, nullptr);
        }
        if (mLibraryCapture.isNull() == false)
        {
            disconnect(mLibraryCapture, nullptr, this, nullptr);
        }
        mProjectWorkspace = workspaceOrNull;
        mCpu->Reset();
        mProjectGraph = graphOrNull;
        mCaptureProfile = workspaceOrNull != nullptr ? workspaceOrNull->GetCaptureProfileOrNull() : nullptr;
        mLibraryCapture = workspaceOrNull != nullptr ? workspaceOrNull->GetLibraryCaptureOrNull() : nullptr;
        // The configuration, output and Force raster choice live in the viewport toolbar and can change while
        // this window is open; keep naming what a capture would use now.
        if (mProjectWorkspace.isNull() == false)
        {
            connect(mProjectWorkspace,
                    &RendererWorkspace::DocumentChanged,
                    this,
                    &ReferenceCaptureWindow::updateGraphDescription);
            // Saving a graph can add, rename or remove library outputs.
            connect(mProjectWorkspace,
                    &RendererWorkspace::DocumentChanged,
                    this,
                    &ReferenceCaptureWindow::refreshGraphTargets);
        }
        if (mProjectGraph.isNull() == false)
        {
            connect(mProjectGraph, &RenderGraphPreview::Changed, this, &ReferenceCaptureWindow::updateGraphDescription);
            connect(mProjectGraph, &RenderGraphPreview::FramePresented, this, [this]() {
                if (mIsComparisonAvailable == false && mProjectGraph->CanCaptureTarget() == true)
                {
                    updateGraphDescription();
                    requestCaptureProfile();
                }
            });
            // A new active generation can change whether its output accumulates.
            connect(mProjectGraph,
                    &RenderGraphPreview::TargetsChanged,
                    this,
                    &ReferenceCaptureWindow::updateGraphDescription);
            // A new generation needs its own capture profile.
            connect(mProjectGraph, &RenderGraphPreview::Changed, this, &ReferenceCaptureWindow::requestCaptureProfile);
        }
        // The profile's progress decides whether Capture may start and what the status line says.
        if (mCaptureProfile.isNull() == false)
        {
            connect(mCaptureProfile, &RenderGraphCaptureProfile::Changed, this, [this]() {
                updateControls();
                updateStatus();
            });
        }
        // So does a library capture's build.
        if (mLibraryCapture.isNull() == false)
        {
            connect(mLibraryCapture, &RenderGraphLibraryCapture::Changed, this, [this]() {
                updateControls();
                updateStatus();
            });
        }
    }
    refreshGraphTargets();
#else
    static_cast<void>(workspaceOrNull);
#endif
    updateComparisonAvailability();
    updateGraphDescription();
    requestCaptureProfile();
}

void ReferenceCaptureWindow::refreshGraphTargets()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    RenderGraphCaptureTarget selected;
    const bool hasSelected = getLibraryTarget(selected);
    mCaptureTargets = mProjectWorkspace.isNull() == false && mLibraryCapture.isNull() == false
                          ? mProjectWorkspace->GetCaptureTargets()
                          : QVector<RenderGraphCaptureTarget>{};
    const QSignalBlocker blocker(mGraphTarget);
    while (mGraphTarget->count() > CAPTURE_GRAPH_VIEWPORT_INDEX + 1)
    {
        mGraphTarget->removeItem(mGraphTarget->count() - 1);
    }
    int32 index = CAPTURE_GRAPH_VIEWPORT_INDEX;
    for (qsizetype i = 0; i < mCaptureTargets.size(); ++i)
    {
        mGraphTarget->addItem(mCaptureTargets.at(i).GetLabel());
        if (hasSelected == true && mCaptureTargets.at(i) == selected)
        {
            index = static_cast<int32>(i) + CAPTURE_GRAPH_VIEWPORT_INDEX + 1;
        }
    }
    mGraphTarget->setCurrentIndex(index);
#endif
    updateGraphDescription();
    updateControls();
    updateStatus();
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
bool ReferenceCaptureWindow::getLibraryTarget(RenderGraphCaptureTarget& outTarget) const
{
    const qsizetype index = mGraphTarget->currentIndex() - (CAPTURE_GRAPH_VIEWPORT_INDEX + 1);
    if (index < 0 || index >= mCaptureTargets.size())
    {
        return false;
    }
    outTarget = mCaptureTargets.at(index);
    return true;
}
#endif

QString ReferenceCaptureWindow::GetGraphText() const
{
    return mGraph->text();
}

void ReferenceCaptureWindow::updateGraphDescription()
{
    mGraphTarget->setToolTip(
        QStringLiteral("%1\n\nWhat the Render graph source and the comparison render. Viewport output is what the "
                       "World viewport shows. A library output is built once from the viewport's generation into its "
                       "own package, so slow estimators can be captured offline while the viewport stays interactive.")
            .arg(mGraphTarget->currentText()));
    // Short enough for the settings column; the tooltip says why.
    QString text = QStringLiteral("None. RT1 reference only");
    QString explanation = QStringLiteral("This viewport has no project render graph, so only the RT1 reference can "
                                         "be captured.");
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    const bool hasRequestedGraph = mProjectGraph.isNull() == false && mProjectGraph->CanCaptureTarget() == true &&
                                   mProjectGraph->GetRequestedPackagePath().isEmpty() == false;
    // The viewport may request its graph after this window opened; offer the Render graph source and the
    // comparison as soon as it does, not only when Reference… is clicked again.
    if (hasRequestedGraph != mIsComparisonAvailable)
    {
        updateComparisonAvailability();
    }
    RenderGraphCaptureTarget library;
    if (mProjectWorkspace.isNull() == false && hasRequestedGraph == true && getLibraryTarget(library) == true)
    {
        text = QStringLiteral("Library %1 · configuration %2 · output %3, built from the viewport's generation")
                   .arg(library.Library, library.Configuration, library.Output);
        explanation = text;
    }
    else if (mProjectWorkspace.isNull() == false && hasRequestedGraph == true)
    {
        QStringList parts;
        const ViewportGraphBinding* binding = mProjectWorkspace->GetViewportBindingOrNull();
        LUDUS_REQUIRE(binding != nullptr);
        if (binding->IsBound() == true)
        {
            parts.append(binding->DescribeChoice());
        }
        else if (mProjectWorkspace->IsUsingDefaultRenderer() == true)
        {
            // The engine default is one prebuilt generation; the configuration selector does not change it.
            parts.append(QStringLiteral("Engine default renderer"));
        }
        else
        {
            parts.append(QStringLiteral("Project graph %1").arg(mProjectWorkspace->GetDocument().GetRootGraph()));
            const QString configuration = mProjectWorkspace->GetConfiguration();
            if (configuration.isEmpty() == false)
            {
                parts.append(QStringLiteral("configuration %1").arg(configuration));
            }
        }
        const QString& output = mProjectGraph->GetOutputTarget();
        parts.append(output.isEmpty() == true ? QStringLiteral("Final output")
                                              : QStringLiteral("output %1").arg(output));
        if (mProjectGraph->ShouldForceRaster() == true)
        {
            parts.append(QStringLiteral("Force raster"));
        }
        text = parts.join(QStringLiteral(" · "));
        explanation = text;
    }
    if (mSource->currentIndex() == CAPTURE_SOURCE_CPU_INDEX)
    {
        updateControls();
        return;
    }
#endif
    mGraph->setText(text);
    mGraph->setToolTip(QStringLiteral("%1\n\nViewport output uses the graph, configuration and output selected in "
                                      "the viewport's toolbar; change them there. A library output renders one "
                                      "output of a library configuration, such as a slow reference template, "
                                      "without changing the viewport.")
                           .arg(explanation));
    QString problem;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    // The viewport output's route decides only its own capture; a library output has its own package.
    RenderGraphCaptureTarget selected;
    if (mProjectGraph.isNull() == false && getLibraryTarget(selected) == false)
    {
        problem = FindViewportGraphCaptureProblem(*mProjectGraph);
    }
#endif
    if (problem != mGraphCaptureProblem)
    {
        mGraphCaptureProblem = problem;
        mGraphProblem->setText(QStringLiteral("Cannot capture this output: %1").arg(problem));
        updateControls();
    }
}

void ReferenceCaptureWindow::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    updateTraversalAvailability();
    requestCaptureProfile();
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
void ReferenceCaptureWindow::expandGraphComparison()
{
    if (mProjectWorkspace.isNull() == false && mIsComparisonAvailable == true)
    {
        mComparisonPanel->SetWorldContext(mPreview.data(),
                                          mWorldWorkspace.isNull() == false ? mWorldWorkspace->Path() : QString{});
        RenderGraphCaptureTarget selected;
        const bool hasSelectedTarget = getLibraryTarget(selected);
        mComparisonPanel->Expand(*mProjectWorkspace, hasSelectedTarget == true ? &selected : nullptr);
    }
}

bool ReferenceCaptureWindow::StartRepeatExperimentRow(const QString& parentManifestPath,
                                                      const QString& rowId,
                                                      QString& outError)
{
    if (mPreview.isNull() == true || mProjectWorkspace.isNull() == true)
    {
        outError = QStringLiteral("Open a World with a ready project render graph before repeating a row.");
        return false;
    }
    if (mComparisonPanel->IsRunning() == true || mTimeLapse.isNull() == false || mServiceTimer.isActive() == true)
    {
        outError = QStringLiteral("Wait for the active capture to finish or stop it before repeating a row.");
        return false;
    }
    mComparisonPanel->SetWorldContext(mPreview.data(),
                                      mWorldWorkspace.isNull() == false ? mWorldWorkspace->Path() : QString{});
    if (mComparisonPanel->StartRepeatRow(*mPreview, *mProjectWorkspace, parentManifestPath, rowId, outError) == false)
    {
        return false;
    }
    mIsComparing = false;
    mIsCapturingGraph = false;
    resetCaptureResult();
    mHasBatchComparisonResult = true;
    mResultLayout->setCurrentWidget(mComparisonPanel->GetResultView());
    mMessage = mComparisonPanel->GetStatus();
    updateControls();
    updateStatus();
    return true;
}

bool ReferenceCaptureWindow::isPairedComparisonConfigured() const
{
    RenderGraphCaptureTarget selected;
    const bool hasSelectedTarget = getLibraryTarget(selected);
    return mComparisonPanel->UsesPairedCapture(hasSelectedTarget == true ? &selected : nullptr);
}

bool ReferenceCaptureWindow::startGraphComparison()
{
    if (mPreview.isNull() == true || mProjectWorkspace.isNull() == true)
    {
        mMessage = QStringLiteral("Open a World with a ready project render graph and capture again.");
        updateStatus();
        return false;
    }
    updateTraversalAvailability();
    QString error;
    if (mComparisonPanel->Start(*mPreview, *mProjectWorkspace, getReferenceSettings(), error) == false)
    {
        mMessage = error;
        updateStatus();
        return false;
    }
    mIsComparing = false;
    mIsCapturingGraph = false;
    resetCaptureResult();
    mHasBatchComparisonResult = true;
    mResultLayout->setCurrentWidget(mComparisonPanel->GetResultView());
    mMessage = mComparisonPanel->GetStatus();
    updateControls();
    updateStatus();
    return true;
}
#endif

void ReferenceCaptureWindow::requestCaptureProfile()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mComparisonPanel->IsRunning() == true)
    {
        return;
    }
    const bool isGraphSelected =
        mComparisonPanel->IsConfigured() == true ? isPairedComparisonConfigured() : isGraphSource();
    if (isVisible() == false || isGraphSelected == false || mCaptureProfile.isNull() == true ||
        mProjectGraph.isNull() == true || isRasterRendering() == true)
    {
        return;
    }
    const ViewportRasterSource source = GetViewportRasterSource(*mProjectGraph);
    const QFileInfo package(source.PackagePath);
    const QString key = QStringLiteral("%1|%2|%3")
                            .arg(source.PackagePath)
                            .arg(package.size())
                            .arg(package.lastModified().toMSecsSinceEpoch());
    if (key != mCaptureProfileSourceKey)
    {
        QByteArray identity;
        QString error;
        // Without a readable generation there is nothing to compile yet; the capture itself reports why.
        if (ViewportGraphCapture::ReadGenerationIdentity(source, identity, error) == false)
        {
            return;
        }
        mCaptureProfileSourceKey = key;
        mCaptureProfileSourceIdentity = identity;
    }
    // A library output builds its own package and capture profile from the viewport's generation.
    RenderGraphCaptureTarget library;
    if (getLibraryTarget(library) == true)
    {
        if (mLibraryCapture.isNull() == false)
        {
            mLibraryCapture->Request(mCaptureProfileSourceIdentity, library);
        }
        return;
    }
    mCaptureProfile->Request(mCaptureProfileSourceIdentity);
#endif
}

bool ReferenceCaptureWindow::isAwaitingCaptureProfile() const noexcept
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    const bool isGraphSelected =
        mComparisonPanel->IsConfigured() == true ? isPairedComparisonConfigured() : isGraphSource();
    RenderGraphCaptureTarget library;
    if (getLibraryTarget(library) == true)
    {
        return isGraphSelected == true && mLibraryCapture.isNull() == false &&
               mLibraryCapture->GetState() == LibraryCaptureState::Building;
    }
    return isGraphSelected == true && mCaptureProfile.isNull() == false &&
           mCaptureProfile->GetState() == CaptureProfileState::Building;
#else
    return false;
#endif
}

QString ReferenceCaptureWindow::describeCaptureProfile() const
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    const bool isGraphSelected =
        mComparisonPanel->IsConfigured() == true ? isPairedComparisonConfigured() : isGraphSource();
    RenderGraphCaptureTarget library;
    if (isGraphSelected == true && getLibraryTarget(library) == true && mLibraryCapture.isNull() == false)
    {
        switch (mLibraryCapture->GetState())
        {
            case LibraryCaptureState::Idle:
                return {};
            case LibraryCaptureState::Building:
                return QStringLiteral("Building the capture package of %1 from the viewport's generation. The first "
                                      "build of a generation compiles the package's shaders; Capture is available "
                                      "when it is ready.")
                    .arg(library.GetLabel());
            case LibraryCaptureState::Ready:
                return QStringLiteral("Graph captures render %1 from %2.")
                    .arg(library.GetLabel(), QFileInfo(mLibraryCapture->GetPackagePath()).fileName());
            case LibraryCaptureState::Failed:
                return QStringLiteral("The capture package of %1 could not be built: %2")
                    .arg(library.GetLabel(), mLibraryCapture->GetError());
        }
    }
    if (isGraphSelected == false || mCaptureProfile.isNull() == true)
    {
        return {};
    }
    switch (mCaptureProfile->GetState())
    {
        case CaptureProfileState::Idle:
            return {};
        case CaptureProfileState::Building:
            return QStringLiteral("Building the graph's capture profile, which links its capture shadow-query "
                                  "budget; Capture is available when it is ready.");
        case CaptureProfileState::Ready:
            return mCaptureProfile->GetPackagePath().isEmpty() == true
                       ? QStringLiteral("The graph declares no larger capture budget; captures use its runtime "
                                        "package.")
                       : QStringLiteral("Graph captures use the capture profile %1.")
                             .arg(QFileInfo(mCaptureProfile->GetPackagePath()).fileName());
        case CaptureProfileState::Failed:
            return QStringLiteral("The capture profile could not be built: %1").arg(mCaptureProfile->GetError());
    }
#endif
    return {};
}

void ReferenceCaptureWindow::releaseCaptures() noexcept
{
    cancelRefresh();
    mCapture.Release();
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mRasterCapture.Release();
    mGraphCapture.Release();
#endif
}

bool ReferenceCaptureWindow::isRasterRendering() const noexcept
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    return mRasterCapture.GetPhase() == ViewportRasterPhase::Rendering || mGraphCapture.IsRunning() == true;
#else
    return false;
#endif
}

bool ReferenceCaptureWindow::isGraphSource() const noexcept
{
    return mSource->currentIndex() == CAPTURE_SOURCE_GRAPH_INDEX;
}

void ReferenceCaptureWindow::updateTraversalAvailability()
{
    UpdateReferenceTraversalAvailability(*mTraversal, mPreview.data(), mHasSelectedTraversal == false);
}

void ReferenceCaptureWindow::updateComparisonAvailability()
{
    bool isAvailable = false;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    isAvailable = mProjectGraph.isNull() == false && mProjectGraph->CanCaptureTarget() == true &&
                  mProjectGraph->GetRequestedPackagePath().isEmpty() == false;
#endif
    mIsComparisonAvailable = isAvailable;
    // The Render graph source needs the same live project graph as a comparison.
    QStandardItemModel* sources = qobject_cast<QStandardItemModel*>(mSource->model());
    if (sources != nullptr)
    {
        sources->item(CAPTURE_SOURCE_GRAPH_INDEX)->setEnabled(isAvailable);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        sources->item(CAPTURE_SOURCE_CPU_INDEX)->setEnabled(mProjectWorkspace.isNull() == false);
#endif
    }
    if (isAvailable == false && isGraphSource() == true)
    {
        mSource->setCurrentIndex(CAPTURE_SOURCE_REFERENCE_INDEX);
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mCompareWith->setToolTip(isAvailable == true
                                 ? QStringLiteral("Compare graph outputs against one shared baseline.")
                                 : QStringLiteral("Open a World with a project render graph to compare outputs."));
#endif
    updateControls();
}

void ReferenceCaptureWindow::prepareCaptureView(renderer::ViewDescription& inoutView) const
{
    inoutView.WorldGrid.IsVisible = false;
    if (mPreview.isNull() == true)
    {
        return;
    }
    // The viewport's graph view takes the same fields (RendererWorkspace's World preview update).
    const ViewportExposure exposure = mPreview->ResolveExposure();
    inoutView.Exposure = exposure.Mode;
    inoutView.ExposureValue100 = exposure.ExposureValue100;
    inoutView.RasterExposureStops = mPreview->GetRasterExposureStops();
}

ViewportDisplayTransform ReferenceCaptureWindow::resolveDisplayTransform(const renderer::ViewDescription& view) const
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mProjectGraph.isNull() == false)
    {
        return ComputeReferenceDisplayTransform(view,
                                                mProjectGraph->GetRasterToneMappingExposure(),
                                                mProjectGraph->GetRasterToneCurve());
    }
#endif
    static_cast<void>(view);
    return {};
}

bool ReferenceCaptureWindow::startRasterCapture(const QSize& requestedSize, QSize& outExtent, QString& outError)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mRasterSource = GetViewportRasterSource(*mProjectGraph);
    QSize extent;
    if (mRasterCapture
            .Load(mPreview->GetDevice(), mPreview->GetSurface(), mRasterSource, requestedSize, extent, outError) ==
        false)
    {
        return false;
    }
    renderer::ViewDescription view;
    QString error;
    if (mPreview->DescribeConventionalView(static_cast<uint32>(extent.width()),
                                           static_cast<uint32>(extent.height()),
                                           view,
                                           error) == false)
    {
        mRasterCapture.Release();
        outError = QStringLiteral("The viewport camera cannot be described for the raster capture: %1").arg(error);
        return false;
    }
    prepareCaptureView(view);
    if (mRasterCapture.Begin(mPreview->Scene(), view, outError) == false)
    {
        return false;
    }
    outExtent = extent;
    return true;
#else
    static_cast<void>(requestedSize);
    static_cast<void>(outExtent);
    outError = QStringLiteral("Comparison needs the native editor's project render graph viewport.");
    return false;
#endif
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
bool ReferenceCaptureWindow::resolveGraphSource(ViewportRasterSource& outSource,
                                                QString& outProfilePath,
                                                QString& outError) const
{
    if (mProjectGraph.isNull() == true)
    {
        outError = QStringLiteral("Select a project render graph in the World viewport first.");
        return false;
    }
    ViewportRasterSource source = GetViewportRasterSource(*mProjectGraph);
    if (source.PackagePath.isEmpty() == true)
    {
        outError =
            QStringLiteral("Turn off Force raster and wait for the selected World graph to present before capturing.");
        return false;
    }
    // The profile must belong to the generation this capture decodes; a newer generation needs its own.
    QString profilePath;
    RenderGraphCaptureTarget library;
    if (getLibraryTarget(library) == true)
    {
        // A library output renders its own package, built from the viewport's current generation.
        QByteArray identity;
        if (mLibraryCapture.isNull() == true ||
            ViewportGraphCapture::ReadGenerationIdentity(source, identity, outError) == false)
        {
            outError =
                outError.isEmpty() == true ? QStringLiteral("This viewport cannot build library captures.") : outError;
            return false;
        }
        mLibraryCapture->Request(identity, library);
        if (mLibraryCapture->IsReadyFor(identity, library) == false)
        {
            outError = mLibraryCapture->GetState() == LibraryCaptureState::Failed
                           ? QStringLiteral("The capture package of %1 could not be built: %2")
                                 .arg(library.GetLabel(), mLibraryCapture->GetError())
                           : QStringLiteral("The capture package of %1 is still building; capture again when it is "
                                            "ready.")
                                 .arg(library.GetLabel());
            return false;
        }
        // The package also exports the library's other required outputs; capture the generated root's Export.
        source = ViewportRasterSource{};
        source.PackagePath = mLibraryCapture->GetPackagePath();
        source.OutputTarget = QString::fromLatin1(LIBRARY_CAPTURE_EXPORT);
        if (ViewportGraphCapture::FindExportResource(source.PackagePath,
                                                     source.OutputTarget,
                                                     source.OutputResource,
                                                     outError) == false)
        {
            return false;
        }
        profilePath = mLibraryCapture->GetProfilePath();
    }
    else if (mCaptureProfile.isNull() == false)
    {
        QByteArray identity;
        if (ViewportGraphCapture::ReadGenerationIdentity(source, identity, outError) == false)
        {
            return false;
        }
        mCaptureProfile->Request(identity);
        if (mCaptureProfile->IsReadyFor(identity) == false)
        {
            outError =
                mCaptureProfile->GetState() == CaptureProfileState::Failed
                    ? QStringLiteral("The capture profile could not be built: %1").arg(mCaptureProfile->GetError())
                    : QStringLiteral("The graph's capture profile is still building; capture again when it "
                                     "is ready.");
            return false;
        }
        profilePath = mCaptureProfile->GetPackagePath();
    }
    outSource = foundation::Move(source);
    outProfilePath = foundation::Move(profilePath);
    return true;
}

void ReferenceCaptureWindow::openTimeLapse()
{
    if (mTimeLapse.isNull() == false)
    {
        mTimeLapse->raise();
        mTimeLapse->activateWindow();
        return;
    }
    if (mServiceTimer.isActive() == true || mComparisonPanel->IsRunning() == true)
    {
        return;
    }
    if (mPreview.isNull() == true || mPreview->HasDevice() == false)
    {
        mMessage = QStringLiteral("Open a World and wait for its first viewport frame before opening Time-lapse.");
        updateStatus();
        return;
    }
    CelestialTimeLapseSettings settings;
    settings.ShouldCaptureGraph = isGraphSource();
    settings.SourceLabel = mSource->currentText();
    if (settings.ShouldCaptureGraph == true)
    {
        QString error;
        if (resolveGraphSource(settings.Graph, settings.GraphProfile, error) == false)
        {
            mMessage = error;
            updateStatus();
            return;
        }
        settings.SourceLabel = GetGraphText();
    }
    settings.Reference.LongSide = static_cast<uint32>(mLongSide->value());
    settings.Reference.Samples =
        static_cast<uint32>(settings.ShouldCaptureGraph == true ? mGraphSamples->value() : mSamples->value());
    settings.Reference.MaxDepth = static_cast<uint32>(mMaxDepth->value());
    settings.Reference.Traversal = static_cast<renderer::ReferenceTraversal>(mTraversal->currentIndex());
    settings.Reference.ShouldCenterRays = mCenterRays->isChecked();
    settings.Extent = ComputeReferenceExtent(mPreview->GetDrawableSize(), settings.Reference.LongSide);
    prepareCaptureView(settings.Exposure);
    settings.Display = resolveDisplayTransform(settings.Exposure);
    settings.ShouldMeterAtmosphere = mPreview->GetExposureMode() == ViewportExposureMode::Automatic;
    if (mProjectGraph.isNull() == false)
    {
        settings.ToneMappingExposure = mProjectGraph->GetRasterToneMappingExposure();
    }
    mTimeLapse = new CelestialTimeLapseWindow(*mPreview, mProjectGraph.data(), settings, *this);
    connect(mTimeLapse, &QObject::destroyed, this, [this]() {
        mTimeLapse.clear();
        updateControls();
    });
    mTimeLapse->show();
    updateControls();
}
#endif

bool ReferenceCaptureWindow::startGraphCapture(const QSize& requestedSize,
                                               uint32 samples,
                                               QSize& outExtent,
                                               QString& outError)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    QString profilePath;
    if (resolveGraphSource(mRasterSource, profilePath, outError) == false)
    {
        return false;
    }
    QSize extent;
    if (mGraphCapture.Load(mPreview->GetDevice(),
                           mPreview->GetSurface(),
                           mRasterSource,
                           profilePath,
                           requestedSize,
                           samples,
                           extent,
                           outError,
                           mPreview->Scene().Identity) == false)
    {
        return false;
    }
    renderer::ViewDescription view;
    QString error;
    if (mPreview->DescribeConventionalView(static_cast<uint32>(extent.width()),
                                           static_cast<uint32>(extent.height()),
                                           view,
                                           error) == false)
    {
        mGraphCapture.Release();
        outError = QStringLiteral("The viewport camera cannot be described for the graph capture: %1").arg(error);
        return false;
    }
    prepareCaptureView(view);
    if (mGraphCapture.Begin(mPreview->Scene(), view, outError) == false)
    {
        return false;
    }
    outExtent = extent;
    return true;
#else
    static_cast<void>(requestedSize);
    static_cast<void>(samples);
    static_cast<void>(outExtent);
    outError = QStringLiteral("Graph capture needs the native editor's project render graph viewport.");
    return false;
#endif
}

bool ReferenceCaptureWindow::startGraphSource()
{
    const QSize requestedExtent =
        ComputeReferenceExtent(mPreview->GetDrawableSize(), static_cast<uint32>(mLongSide->value()));
    QSize extent;
    QString error;
    const uint32 samples = static_cast<uint32>(mGraphSamples->value());
    if (mIsComparisonAvailable == false || startGraphCapture(requestedExtent, samples, extent, error) == false)
    {
        releaseCaptures();
        mMessage = error.isEmpty() == true ? QStringLiteral("Graph capture needs the viewport's project render graph.")
                                           : error;
        updateControls();
        updateStatus();
        return false;
    }
    mMessage = QStringLiteral("Render graph capture, %1 × %2, %3 requested samples/pixel.")
                   .arg(extent.width())
                   .arg(extent.height())
                   .arg(samples);
    mMessage += DescribeUntransportedMedium(mPreview->Scene().Medium);
    mProgressTarget = static_cast<int32>(samples);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mDisplay = mGraphCapture.GetDisplayTransform();
    const renderer::RenderGraphCaptureInfo info = mGraphCapture.GetInfo();
    if (info.WarmupSamples != 0)
    {
        mMessage +=
            QStringLiteral(" %1 warm-up invocations run before collecting those samples.").arg(info.WarmupSamples);
    }
    mProgressTarget = static_cast<int32>(info.TargetSamples);
#endif
    mProgressSamples = 0;
    mCaptureTimer.start();
    mRefreshTimer.start();
    startService();
    updateControls();
    updateStatus();
    return true;
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
bool ReferenceCaptureWindow::canStartPowerCapture(QString& outError)
{
    if (mServiceTimer.isActive() == true || mComparisonPanel->IsRunning() == true || mTimeLapse.isNull() == false)
    {
        outError = QStringLiteral("Finish or stop the capture already running, then capture this input.");
        return false;
    }
    if (mPreview.isNull() == true || mPreview->HasDevice() == false)
    {
        outError = QStringLiteral("The viewport has no GPU device yet; open a World and wait for its first frame.");
        return false;
    }
    if (isGraphSource() == true)
    {
        requestCaptureProfile();
        if (mGraphCaptureProblem.isEmpty() == false)
        {
            outError = QStringLiteral("%1 Choose a linear source in Capture settings.").arg(mGraphCaptureProblem);
            return false;
        }
        if (isAwaitingCaptureProfile() == true)
        {
            outError = QStringLiteral("The render graph is preparing. Capture again once it is ready.");
            return false;
        }
    }
    return true;
}

bool ReferenceCaptureWindow::StartPowerCapture(QString& outError)
{
    if (canStartPowerCapture(outError) == false)
    {
        return false;
    }
    mPowerCapturePair.Reset();
    if (startCapture(false) == false)
    {
        outError = GetStatusText();
        return false;
    }
    return true;
}

bool ReferenceCaptureWindow::StartPowerCapturePair(const QString& maskId,
                                                   const QByteArray& worldIdentity,
                                                   const QString& directory,
                                                   QString& outError)
{
    if (canStartPowerCapture(outError) == false)
    {
        return false;
    }
    const RenderScene& scene = mPreview->Scene();
    if (worldIdentity != scene.Identity)
    {
        outError = QStringLiteral("The World changed after you picked the mesh. Pick it again to compare light.");
        return false;
    }
    UniquePtr<PowerCapturePair> pair;
    pair.Reset(new (std::nothrow) PowerCapturePair);
    if (pair.Get() == nullptr)
    {
        outError = QStringLiteral("Could not prepare both captures. Close other Worlds or load captures from disk.");
        return false;
    }
    pair->WithMask = scene;
    if (scene.TryExcludeCaptureObject(maskId, pair->WithoutMask, outError) == false)
    {
        return false;
    }
    pair->Reference = getReferenceSettings();
    pair->RequestedExtent = ComputeReferenceExtent(mPreview->GetDrawableSize(), pair->Reference.LongSide);
    pair->ShouldCaptureGraph = isGraphSource();
    const QDir destination(directory);
    if (pair->ShouldCaptureGraph == true)
    {
        if (resolveGraphSource(pair->Graph, pair->GraphProfile, outError) == false)
        {
            return false;
        }
        // Freeze the graph bytes used by Load so a shader reload or cook cannot change the second render.
        QString& package = pair->GraphProfile.isEmpty() == true ? pair->Graph.PackagePath : pair->GraphProfile;
        const QString staged = destination.filePath(QStringLiteral("capture-graph"));
        if (QFile::copy(package, staged) == false)
        {
            outError = QStringLiteral("Could not keep the selected graph for both captures. Free temporary disk space "
                                      "and try again.");
            return false;
        }
        package = staged;
        pair->Reference.Samples = static_cast<uint32>(mGraphSamples->value());
        pair->WithMaskPath = destination.filePath(QStringLiteral("with-mask.lurgcap"));
        pair->WithoutMaskPath = destination.filePath(QStringLiteral("without-mask.lurgcap"));
    }
    else
    {
        pair->WithMaskPath = destination.filePath(QStringLiteral("with-mask.luhdr"));
        pair->WithoutMaskPath = destination.filePath(QStringLiteral("without-mask.luhdr"));
    }
    mPowerCapturePair.Reset();
    if (startPowerPairFrame(*pair, outError) == false)
    {
        mMessage = outError;
        updateControls();
        updateStatus();
        return false;
    }
    mPowerCapturePair = Move(pair);
    return true;
}

bool ReferenceCaptureWindow::startPowerPairFrame(PowerCapturePair& inoutPair, QString& outError)
{
    resetCaptureResult();
    mIsCapturingGraph = inoutPair.ShouldCaptureGraph;
    mIsComparing = false;
    mIsGraphComparison = false;
    mGraphFallbackReason.clear();
    const bool isFirst = inoutPair.Stage == PowerCapturePair::Phase::WithMask;
    const RenderScene& scene = isFirst == true ? inoutPair.WithMask : inoutPair.WithoutMask;
    QSize extent = inoutPair.RequestedExtent;
    if (mIsCapturingGraph == true && mGraphCapture.Load(mPreview->GetDevice(),
                                                        mPreview->GetSurface(),
                                                        inoutPair.Graph,
                                                        inoutPair.GraphProfile,
                                                        inoutPair.RequestedExtent,
                                                        inoutPair.Reference.Samples,
                                                        extent,
                                                        outError,
                                                        scene.Identity) == false)
    {
        return false;
    }
    if (isFirst == true)
    {
        const uint32 width = static_cast<uint32>(extent.width());
        const uint32 height = static_cast<uint32>(extent.height());
        const bool hasView =
            extent.isEmpty() == false &&
            (mIsCapturingGraph == true ? mPreview->DescribeConventionalView(width, height, inoutPair.View, outError)
                                       : mPreview->DescribeView(width, height, inoutPair.View, outError));
        if (hasView == false)
        {
            releaseCaptures();
            outError =
                QStringLiteral("Could not freeze the viewport camera. Open a World with a valid view and retry. %1")
                    .arg(outError);
            return false;
        }
        inoutPair.Extent = extent;
        prepareCaptureView(inoutPair.View);
        inoutPair.Reference.Display = resolveDisplayTransform(inoutPair.View);
        static_cast<void>(mPreview->TryResolveCamera(inoutPair.Reference.Camera));
    }
    if (extent != inoutPair.Extent)
    {
        releaseCaptures();
        outError = QStringLiteral("The graph changed the capture dimensions. Capture both again at the same size.");
        return false;
    }
    const bool hasStarted = mIsCapturingGraph == true ? mGraphCapture.Begin(scene, inoutPair.View, outError)
                                                      : mCapture.Start(mPreview->GetDevice(),
                                                                       mPreview->GetSurface(),
                                                                       scene,
                                                                       inoutPair.View,
                                                                       extent,
                                                                       inoutPair.Reference,
                                                                       outError);
    if (hasStarted == false)
    {
        releaseCaptures();
        return false;
    }
    mDisplay = mIsCapturingGraph == true ? mGraphCapture.GetDisplayTransform() : inoutPair.Reference.Display;
    mProgressTarget = mIsCapturingGraph == true ? static_cast<int32>(mGraphCapture.GetInfo().TargetSamples)
                                                : static_cast<int32>(inoutPair.Reference.Samples);
    mMessage =
        isFirst == true ? QStringLiteral("Capturing with the mesh.") : QStringLiteral("Capturing without the mesh.");
    mCaptureTimer.start();
    mRefreshTimer.start();
    startService();
    updateControls();
    updateStatus();
    return true;
}

bool ReferenceCaptureWindow::advancePowerCapturePair()
{
    if (mPowerCapturePair.Get() == nullptr)
    {
        return false;
    }
    PowerCapturePair& pair = *mPowerCapturePair;
    const bool isFirst = pair.Stage == PowerCapturePair::Phase::WithMask;
    if (hasCompletedPowerCapture() == false)
    {
        pair.Error = GetStatusText();
        pair.Stage = PowerCapturePair::Phase::Failed;
    }
    else if (SaveCapture(isFirst == true ? pair.WithMaskPath : pair.WithoutMaskPath, pair.Error) == false)
    {
        pair.Stage = PowerCapturePair::Phase::Failed;
    }
    else if (isFirst == true)
    {
        pair.Stage = PowerCapturePair::Phase::WithoutMask;
        pair.WithMask = {};
        if (startPowerPairFrame(pair, pair.Error) == true)
        {
            pair.WithoutMask = {};
            return true;
        }
        pair.Stage = PowerCapturePair::Phase::Failed;
    }
    else
    {
        pair.Stage = PowerCapturePair::Phase::Complete;
    }
    pair.WithMask = {};
    pair.WithoutMask = {};
    if (pair.Stage == PowerCapturePair::Phase::Failed)
    {
        mMessage = pair.Error;
        updateControls();
        updateStatus();
    }
    return false;
}

bool ReferenceCaptureWindow::GetCompletedPowerCapturePair(QString& outWithMask,
                                                          QString& outWithoutMask,
                                                          QString& outError) const
{
    if (mPowerCapturePair.Get() == nullptr || mPowerCapturePair->Stage != PowerCapturePair::Phase::Complete)
    {
        outError = mPowerCapturePair.Get() != nullptr && mPowerCapturePair->Error.isEmpty() == false
                       ? mPowerCapturePair->Error
                       : GetStatusText();
        return false;
    }
    outWithMask = mPowerCapturePair->WithMaskPath;
    outWithoutMask = mPowerCapturePair->WithoutMaskPath;
    return true;
}

bool ReferenceCaptureWindow::hasCompletedPowerCapture() const noexcept
{
    return mIsCapturingGraph == true ? mGraphCapture.GetPhase() == renderer::RenderGraphCapturePhase::Complete
                                     : mCapture.GetPhase() == ViewportReferencePhase::Complete;
}

bool ReferenceCaptureWindow::SaveCompletedPowerCapture(const QString& directory,
                                                       QString& outPath,
                                                       QString& outError) const
{
    if (hasCompletedPowerCapture() == false)
    {
        outError = GetStatusText();
        return false;
    }
    const QString path = QDir(directory).filePath(mIsCapturingGraph == true ? QStringLiteral("viewport.lurgcap")
                                                                            : QStringLiteral("viewport.luhdr"));
    if (SaveCapture(path, outError) == false)
    {
        return false;
    }
    outPath = path;
    return true;
}
#endif

bool ReferenceCaptureWindow::StartCapture()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mPowerCapturePair.Get() != nullptr && mServiceTimer.isActive() == true)
    {
        return false;
    }
    if (mComparisonPanel->IsRunning() == true || mTimeLapse.isNull() == false || mServiceTimer.isActive() == true)
    {
        return false;
    }
    if (mCpu->IsBusy() == true)
    {
        return false;
    }
    if (mSource->currentIndex() == CAPTURE_SOURCE_CPU_INDEX && mComparisonPanel->IsConfigured() == false)
    {
        QString error;
        if (mPreview.isNull() == true || mProjectWorkspace.isNull() == true)
        {
            error = QStringLiteral("Open a World and a project render graph before capturing on CPU.");
        }
        else
        {
            const QSize size =
                ComputeReferenceExtent(mPreview->GetDrawableSize(), static_cast<uint32>(mLongSide->value()));
            if (mCpu->Start(*this, *mProjectWorkspace, *mPreview, size, false, error) == true)
            {
                return true;
            }
        }
        mMessage = error;
        updateStatus();
        return false;
    }
    mPowerCapturePair.Reset();
    if (mComparisonPanel->IsConfigured() == true)
    {
        return isPairedComparisonConfigured() == true ? startCapture(true) : startGraphComparison();
    }
#endif
    return startCapture(false);
}

void ReferenceCaptureWindow::resetCaptureResult()
{
    stopService();
    releaseCaptures();
    mProgressSamples = 0;
    mProgressTarget = 0;
    mImage = {};
    mRasterImage = {};
    mDifferenceImage = {};
    mHasComparison = false;
    mComparisonError.clear();
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mHasCpuResult = false;
    mHasBatchComparisonResult = false;
    mResultLayout->setCurrentWidget(mImageView);
#endif
    showImages();
}

ViewportReferenceSettings ReferenceCaptureWindow::getReferenceSettings() const
{
    ViewportReferenceSettings settings;
    settings.LongSide = static_cast<uint32>(mLongSide->value());
    settings.Samples = static_cast<uint32>(mSamples->value());
    settings.MaxDepth = static_cast<uint32>(mMaxDepth->value());
    settings.Traversal = static_cast<renderer::ReferenceTraversal>(mTraversal->currentIndex());
    settings.ShouldCenterRays = mCenterRays->isChecked();
    return settings;
}

bool ReferenceCaptureWindow::startCapture(bool shouldCompare)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mComparisonPanel->IsRunning() == true || mTimeLapse.isNull() == false)
    {
        return false;
    }
#endif
    resetCaptureResult();
    updateTraversalAvailability();
    QString error;
    if (mPreview.isNull() == true || mPreview->HasDevice() == false)
    {
        mMessage = QStringLiteral("The viewport has no GPU device yet; open a World and wait for its first frame.");
        updateControls();
        updateStatus();
        return false;
    }
    mIsCapturingGraph = shouldCompare == false && isGraphSource();
    mImageView->setAccessibleName(mIsCapturingGraph == true ? QStringLiteral("Render graph image")
                                                            : QStringLiteral("Reference image"));
    // Every image of this capture is displayed as the viewport output was when it started.
    renderer::ViewDescription exposureView;
    prepareCaptureView(exposureView);
    mDisplay = resolveDisplayTransform(exposureView);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mIsGraphComparison = false;
    mGraphFallbackReason.clear();
#endif
    if (mIsCapturingGraph == true)
    {
        mIsComparing = false;
        return startGraphSource();
    }
    ViewportReferenceSettings settings = getReferenceSettings();
    const QSize requestedExtent = ComputeReferenceExtent(mPreview->GetDrawableSize(), settings.LongSide);
    QSize extent = requestedExtent;
    mIsComparing = shouldCompare == true && mIsComparisonAvailable == true;
    // The comparison side fixes the extent first: a graph may render at a scaled resolution, and the
    // reference must cover exactly the pixels it is compared with. A converged graph capture is preferred;
    // an output it cannot capture (raster, no Accumulate, Force raster) falls back to one raster frame.
    if (mIsComparing == true)
    {
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        const RenderGraphPreviewSource& active = mProjectGraph->GetActiveSource();
        RenderGraphCaptureTarget selected;
        if (getLibraryTarget(selected) == false)
        {
            selected = {active.RootFile, active.Configuration, mProjectGraph->GetOutputTarget(), true};
        }
        if (active.ModelDirectory.isEmpty() == false)
        {
            selected.ProjectFolder = QDir(active.ModelDirectory).dirName();
        }
        mComparisonLabel = selected.Library.isEmpty() == true ? GetGraphText() : selected.GetLabel();
        QString graphError;
        mIsGraphComparison = startGraphCapture(requestedExtent, settings.Samples, extent, graphError);
        mGraphFallbackReason = mIsGraphComparison == true ? QString{} : graphError;
        if (mIsGraphComparison == false && startRasterCapture(requestedExtent, extent, error) == false)
#else
        if (startRasterCapture(requestedExtent, extent, error) == false)
#endif
        {
            mMessage = error;
            updateControls();
            updateStatus();
            return false;
        }
    }
    renderer::ViewDescription view;
    if (extent.isEmpty() == true || mPreview->DescribeView(static_cast<uint32>(extent.width()),
                                                           static_cast<uint32>(extent.height()),
                                                           view,
                                                           error) == false)
    {
        releaseCaptures();
        mMessage = QStringLiteral("The viewport camera cannot be described: %1").arg(error);
        updateControls();
        updateStatus();
        return false;
    }
    prepareCaptureView(view);
    settings.Display = mDisplay;
    static_cast<void>(mPreview->TryResolveCamera(settings.Camera));
    if (mCapture
            .Start(mPreview->GetDevice(), mPreview->GetSurface(), mPreview->Scene(), view, extent, settings, error) ==
        false)
    {
        releaseCaptures();
        mMessage = error;
        updateControls();
        updateStatus();
        return false;
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mIsComparing == true)
    {
        mComparisonPanel->SetPairedImages({}, {}, {});
        mResultLayout->setCurrentWidget(mComparisonPanel->GetResultView());
    }
#endif
    mMessage = QStringLiteral("%1 × %2, %3 requested samples/pixel, depth %4, %5%6.")
                   .arg(extent.width())
                   .arg(extent.height())
                   .arg(settings.Samples)
                   .arg(settings.MaxDepth)
                   .arg(DescribeReferenceTraversal(settings.Traversal))
                   .arg(settings.ShouldCenterRays == true ? QStringLiteral(", pixel centres") : QString{});
    bool hasToneMap = false;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    hasToneMap = mProjectGraph.isNull() == false && mProjectGraph->GetRasterToneMappingExposure() > 0;
#endif
    mMessage += DescribeDisplay(exposureView, mDisplay, hasToneMap);
    mMessage += DescribeLens(mCapture.GetDescription().Lens);
    if (mPreview->Scene().GroomOrNull != nullptr)
    {
        mMessage += QStringLiteral(" Static groom with backlight. Direct tracks one strand ID, Indirect tracks "
                                   "two or more. Raster does not draw these strands.");
    }
    const PreviewMedium& medium = mPreview->Scene().Medium;
    if (medium.IsPresent() == true)
    {
        mMessage += QStringLiteral(" Transports the Absorbing Medium '%1'.").arg(medium.Name);
        if (mIsComparing == true)
        {
            mMessage += DescribeUntransportedMedium(medium);
        }
    }
    mProgressTarget = static_cast<int32>(settings.Samples);
    mProgressSamples = 0;
    mCaptureTimer.start();
    mRefreshTimer.start();
    startService();
    updateControls();
    updateStatus();
    return true;
}

void ReferenceCaptureWindow::StopCapture()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mCpu->IsBusy() == true)
    {
        mCpu->Cancel();
        return;
    }
    if (mComparisonPanel->IsRunning() == true)
    {
        mComparisonPanel->Stop();
        return;
    }
#endif
    if (mCapture.GetPhase() == ViewportReferencePhase::Idle && isRasterRendering() == false)
    {
        return;
    }
    stopService();
    releaseCaptures();
    mHasComparison = false;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mPowerCapturePair.Reset();
#endif
    mMessage = QStringLiteral("Capture stopped.");
    updateControls();
    updateStatus();
    Q_EMIT CaptureFinished();
}

QString ReferenceCaptureWindow::GetComparisonPath(const QString& hdrPath, const QString& suffix)
{
    const QFileInfo info(hdrPath);
    return info.dir().filePath(info.completeBaseName() + QStringLiteral(".") + suffix);
}

bool ReferenceCaptureWindow::SaveCapture(const QString& hdrPath, QString& outError) const
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mHasCpuResult == true)
    {
        return WritePngAtomically(hdrPath, mImage, outError);
    }
    if (mIsCapturingGraph == true)
    {
        return mGraphCapture.Save(hdrPath, outError, mDisplay);
    }
#endif
    if (mCapture.Save(hdrPath, outError) == false)
    {
        return false;
    }
    return mHasComparison == false || saveComparison(hdrPath, outError);
}

bool ReferenceCaptureWindow::saveComparison(const QString& hdrPath, QString& outError) const
{
    QJsonObject raster;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    raster.insert(QStringLiteral("label"), mComparisonLabel);
    raster.insert(QStringLiteral("package"), mRasterSource.PackagePath);
    raster.insert(QStringLiteral("rasterFallback"), mRasterSource.FallbackPath);
    raster.insert(QStringLiteral("outputTarget"), mRasterSource.OutputTarget);
    raster.insert(QStringLiteral("forceRaster"), mRasterSource.ShouldForceRaster);
    raster.insert(QStringLiteral("capture"),
                  mIsGraphComparison == true ? QStringLiteral("graph") : QStringLiteral("raster"));
    if (mIsGraphComparison == true)
    {
        const QString graphPath = GetComparisonPath(hdrPath, QStringLiteral("graph.lurgcap"));
        if (mGraphCapture.Save(graphPath, outError, mDisplay) == false)
        {
            return false;
        }
        raster.insert(QStringLiteral("file"), QFileInfo(graphPath).fileName());
        raster.insert(QStringLiteral("samples"), static_cast<qint64>(mGraphCapture.GetInfo().ReadbackSamples));
    }
    else
    {
        raster.insert(QStringLiteral("encoding"), GetEncodingName(mRasterCapture.GetTexture().Encoding));
        raster.insert(QStringLiteral("frames"), static_cast<qint64>(mRasterCapture.GetFrameCount()));
        raster.insert(QStringLiteral("stillAccumulating"), mRasterCapture.WasStillAccumulating());
        raster.insert(QStringLiteral("graphCaptureUnavailable"), mGraphFallbackReason);
    }
#endif
    graphics::renderer::ReferenceCaptureInfo info;
    QJsonObject reference;
    if (mCapture.GetInfo(info) == true)
    {
        reference.insert(QStringLiteral("file"), QFileInfo(hdrPath).fileName());
        reference.insert(QStringLiteral("minimumSamples"), static_cast<qint64>(info.MinimumSamples));
        reference.insert(QStringLiteral("targetSamples"), static_cast<qint64>(info.TargetSamples));
        reference.insert(QStringLiteral("maxDepth"), static_cast<qint64>(info.MaxDepth));
        reference.insert(QStringLiteral("complete"), info.Complete);
        reference.insert(QStringLiteral("failed"), mCapture.GetPhase() == ViewportReferencePhase::Failed);
        reference.insert(QStringLiteral("error"), mCapture.GetError());
        reference.insert(QStringLiteral("traversal"), DescribeReferenceTraversal(info.Traversal));
        reference.insert(QStringLiteral("seed"), QString::number(info.Seed));
        reference.insert(QStringLiteral("glassBlockedLightSamples"),
                         static_cast<qint64>(info.GlassBlockedLightSamples));
        reference.insert(QStringLiteral("centerRays"), mCapture.AreRaysCentered());
        const ViewportDisplayTransform& display = mCapture.GetDisplayTransform();
        reference.insert(QStringLiteral("displayExposure"), static_cast<float64>(display.Exposure));
        reference.insert(QStringLiteral("displayCurve"),
                         display.Curve == renderer::ToneCurve::PbrNeutral ? QStringLiteral("PbrNeutral")
                                                                          : QStringLiteral("Reinhard"));
    }
    const QJsonObject report{
        {QStringLiteral("reference"), reference},
        {QStringLiteral("raster"), raster},
        {QStringLiteral("metrics"), MakeReferenceComparisonJson(mComparison)},
    };
    return WritePngAtomically(GetComparisonPath(hdrPath, QStringLiteral("raster.png")), mRasterImage, outError) ==
               true &&
           WritePngAtomically(GetComparisonPath(hdrPath, QStringLiteral("difference.png")),
                              mDifferenceImage,
                              outError) == true &&
           WriteAtomically(GetComparisonPath(hdrPath, QStringLiteral("comparison.json")),
                           QJsonDocument(report).toJson(),
                           outError) == true;
}

void ReferenceCaptureWindow::startService()
{
    mPreview->BeginGpuCapture();
    mHasFinalDisplayBegun = false;
    mServiceTimer.start();
}

void ReferenceCaptureWindow::stopService()
{
    if (mServiceTimer.isActive() == true)
    {
        mServiceTimer.stop();
        if (mPreview.isNull() == false)
        {
            mPreview->EndGpuCapture();
        }
    }
}

void ReferenceCaptureWindow::service()
{
    if (mPreview.isNull() == true || mPreview->HasOpenViewportSubmission() == true)
    {
        return;
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mProjectGraph.isNull() == false && mProjectGraph->HasOpenSubmission() == true)
    {
        return;
    }
#endif
    // One tick's budget covers both tracing and converting rows for the display.
    const bool isConverting = mRefreshStage != RefreshStage::Idle;
    const ViewportReferencePhase phase = mCapture.Service(isConverting == true ? REFERENCE_SERVICE_BUDGET_NANOSECONDS -
                                                                                     REFERENCE_DISPLAY_SLICE_NANOSECONDS
                                                                               : REFERENCE_SERVICE_BUDGET_NANOSECONDS);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (phase == ViewportReferencePhase::Failed && isRasterRendering() == true)
    {
        // An unfinished comparison must not keep the window locked after RT1 fails.
        if (mRasterCapture.GetPhase() == ViewportRasterPhase::Rendering)
        {
            mRasterCapture.Release();
        }
        if (mGraphCapture.IsRunning() == true)
        {
            mGraphCapture.Release();
        }
        mComparisonError = QStringLiteral("the reference capture failed before the comparison finished");
    }
    const bool wasRasterRendering = mRasterCapture.GetPhase() == ViewportRasterPhase::Rendering;
    const ViewportRasterPhase rasterPhase = mRasterCapture.Service();
    const bool hasRasterFinished = wasRasterRendering == true && rasterPhase != ViewportRasterPhase::Rendering;
    if (hasRasterFinished == true && rasterPhase == ViewportRasterPhase::Complete)
    {
        mRasterImage = mRasterCapture.GetImage();
    }
    else if (hasRasterFinished == true)
    {
        mComparisonError = mRasterCapture.GetError();
    }
    const bool wasGraphRunning = mGraphCapture.IsRunning();
    if (wasGraphRunning == true)
    {
        static_cast<void>(mGraphCapture.Service());
    }
    const bool hasGraphFinished = wasGraphRunning == true && mGraphCapture.IsRunning() == false;
    if (hasGraphFinished == true && mGraphCapture.GetPhase() == renderer::RenderGraphCapturePhase::Failed &&
        mIsCapturingGraph == false)
    {
        mComparisonError = mGraphCapture.GetError();
    }
#else
    const bool hasRasterFinished = false;
#endif
    const bool isReferenceFinished =
        phase != ViewportReferencePhase::Preparing && phase != ViewportReferencePhase::Tracing;
    const bool isFinished = isReferenceFinished == true && isRasterRendering() == false;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    const bool hasSideFinished = hasRasterFinished == true || hasGraphFinished == true;
#else
    const bool hasSideFinished = hasRasterFinished;
#endif
    if (advanceDisplay(isFinished, hasSideFinished) == false)
    {
        return;
    }
    // The capture ends once its final images are shown, so CaptureFinished always finds them.
    if (isFinished == true)
    {
        stopService();
    }
    showImages();
    mRefreshTimer.restart();
    updateControls();
    updateStatus();
    if (isFinished == true)
    {
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        if (advancePowerCapturePair() == true)
        {
            return;
        }
#endif
        Q_EMIT CaptureFinished();
    }
}

bool ReferenceCaptureWindow::advanceDisplay(bool isFinished, bool hasSideFinished)
{
    QElapsedTimer timer;
    timer.start();
    const uint64 budget =
        isFinished == true ? REFERENCE_SERVICE_BUDGET_NANOSECONDS : REFERENCE_DISPLAY_SLICE_NANOSECONDS;
    const bool shouldBeginFinal = isFinished == true && mHasFinalDisplayBegun == false;
    if (shouldBeginFinal == true || mRefreshStage == RefreshStage::Idle)
    {
        if (isFinished == false && hasSideFinished == false &&
            mRefreshTimer.elapsed() < REFERENCE_DISPLAY_REFRESH_MILLISECONDS)
        {
            return false;
        }
        mHasFinalDisplayBegun = isFinished;
        if (isFinished == true)
        {
            // Nothing is left to stop: a click while the final image converts must not discard the finished capture.
            mStopButton->setEnabled(false);
            // As updateControls: the comparison still describes older pixels than Save would write.
            mSaveButton->setEnabled(false);
        }
        // The final refresh restarts from the first row: rows converted before the last samples are stale.
        cancelRefresh();
        beginRefreshStage(RefreshStage::Image);
    }
    while (mRefreshStage != RefreshStage::Idle)
    {
        const uint64 elapsed = static_cast<uint64>(timer.nsecsElapsed());
        if (elapsed >= budget)
        {
            return false;
        }
        advanceRefreshStage(budget - elapsed);
    }
    publishRefresh();
    return true;
}

void ReferenceCaptureWindow::beginRefreshStage(RefreshStage stage)
{
    mRefreshStage = stage;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if ((stage == RefreshStage::Image && mIsCapturingGraph == true) ||
        (stage == RefreshStage::ComparedImage && mIsGraphComparison == true))
    {
        static_cast<void>(mDisplayPass.Begin(mGraphCapture));
        return;
    }
    if (stage == RefreshStage::Comparison && mIsGraphComparison == true)
    {
        static_cast<void>(mComparisonPass.Begin(mCapture, mGraphCapture, mDisplay));
        return;
    }
    if (stage == RefreshStage::Comparison && mRasterCapture.GetPhase() == ViewportRasterPhase::Complete)
    {
        static_cast<void>(mComparisonPass.Begin(mCapture, mRasterCapture.GetTexture(), mDisplay));
        return;
    }
#endif
    if (stage == RefreshStage::Image)
    {
        static_cast<void>(mDisplayPass.Begin(mCapture));
    }
}

void ReferenceCaptureWindow::advanceRefreshStage(uint64 budgetNanoseconds)
{
    ReferenceDisplayPassStatus status = ReferenceDisplayPassStatus::Idle;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mRefreshStage == RefreshStage::Comparison)
    {
        status = mIsGraphComparison == true
                     ? mComparisonPass.Advance(mCapture, mGraphCapture, budgetNanoseconds)
                     : mComparisonPass.Advance(mCapture, mRasterCapture.GetTexture(), budgetNanoseconds);
    }
    else if (mIsCapturingGraph == true || mRefreshStage == RefreshStage::ComparedImage)
    {
        status = mDisplayPass.Advance(mGraphCapture, mDisplay, budgetNanoseconds);
    }
    else
#endif
    {
        status = mDisplayPass.Advance(mCapture, budgetNanoseconds);
    }
    if (status == ReferenceDisplayPassStatus::Converting)
    {
        return;
    }
    // A failed or skipped pass hands over a null image, which keeps the last one shown; the next refresh tries again.
    if (mRefreshStage == RefreshStage::Image)
    {
        mNextImage = mDisplayPass.TakeImage();
        mDisplayPass.Cancel();
        beginRefreshStage(mIsComparing == true ? RefreshStage::ComparedImage : RefreshStage::Idle);
    }
    else if (mRefreshStage == RefreshStage::ComparedImage)
    {
        mNextRasterImage = mDisplayPass.TakeImage();
        mDisplayPass.Cancel();
        beginRefreshStage(RefreshStage::Comparison);
    }
    else
    {
        beginRefreshStage(RefreshStage::Idle);
    }
}

void ReferenceCaptureWindow::publishRefresh()
{
    if (mNextImage.isNull() == false)
    {
        mImage = Move(mNextImage);
    }
    if (mNextRasterImage.isNull() == false)
    {
        mRasterImage = Move(mNextRasterImage);
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mComparisonPass.TakeResult(mComparison, mDifferenceImage) == true)
    {
        mHasComparison = true;
        mComparisonError.clear();
    }
    else if (mComparisonPass.GetStatus() == ReferenceDisplayPassStatus::Failed)
    {
        mComparisonError = mComparisonPass.GetError();
    }
    if (mIsCapturingGraph == true)
    {
        mProgressSamples = static_cast<int32>(mGraphCapture.GetInfo().ReadbackSamples);
    }
#endif
    graphics::renderer::ReferenceCaptureInfo info;
    if (mIsCapturingGraph == false && mCapture.GetInfo(info) == true)
    {
        mProgressSamples = static_cast<int32>(info.MinimumSamples);
    }
    cancelRefresh();
}

void ReferenceCaptureWindow::cancelRefresh() noexcept
{
    mRefreshStage = RefreshStage::Idle;
    mDisplayPass.Cancel();
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mComparisonPass.Cancel();
#endif
    mNextImage = {};
    mNextRasterImage = {};
}

void ReferenceCaptureWindow::showImages()
{
    mImageView->SetImage(mImage);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mIsComparing == true)
    {
        mComparisonPanel->SetPairedImages(mImage, mRasterImage, mDifferenceImage);
    }
#endif
}

void ReferenceCaptureWindow::updateControls()
{
    const ViewportReferencePhase phase = mCapture.GetPhase();
    bool isRunning = phase == ViewportReferencePhase::Preparing || phase == ViewportReferencePhase::Tracing ||
                     isRasterRendering() == true;
    bool isComparisonConfigured = false;
    bool isCpuSelected = false;
    bool hasFileBaseline = false;
    bool hasReferenceBaseline = true;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    isRunning = isRunning == true || mComparisonPanel->IsRunning() == true || mCpu->IsBusy() == true;
    isCpuSelected = mSource->currentIndex() == CAPTURE_SOURCE_CPU_INDEX && mComparisonPanel->IsConfigured() == false;
    isComparisonConfigured = mComparisonPanel->IsConfigured();
    hasFileBaseline = mComparisonPanel->HasFileBaseline();
    hasReferenceBaseline = isComparisonConfigured == false || mComparisonPanel->UsesReferenceBaseline() == true;
#endif
    graphics::renderer::ReferenceCaptureInfo info;
    bool canSaveCapture = mCapture.GetInfo(info) == true;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    canSaveCapture = mIsCapturingGraph == true
                         ? mGraphCapture.IsRunning() == false && mGraphCapture.GetPixels().IsEmpty() == false
                         : canSaveCapture;
#endif
    const bool isGraphSelected = isComparisonConfigured == false && isGraphSource() == true;
    const bool isReference = isCpuSelected == false && isGraphSelected == false && hasReferenceBaseline == true;
    // A graph-output or absent baseline renders no RT1, but Samples still sets each graph output's default.
    const bool hasSamples = isReference == true || (isComparisonConfigured == true && hasFileBaseline == false);
    const bool canCaptureGraph = mGraphCaptureProblem.isEmpty() == true;
    const bool canCaptureSource =
        isComparisonConfigured == true ? mIsComparisonAvailable : isGraphSelected == false || canCaptureGraph == true;
    // The service outlasts the capture by its final display pass.
    mCaptureButton->setEnabled(isRunning == false && mServiceTimer.isActive() == false &&
                               isAwaitingCaptureProfile() == false && canCaptureSource == true);
    mSettingsForm->setRowVisible(mSource, isComparisonConfigured == false);
    mSettingsForm->setRowVisible(mGraphTarget, isGraphSelected);
    mSettingsForm->setRowVisible(mGraph, isGraphSelected || isCpuSelected);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (isCpuSelected == true && mProjectWorkspace.isNull() == false)
    {
        const ViewportGraphBinding* bindingOrNull = mProjectWorkspace->GetViewportBindingOrNull();
        const QString choice = bindingOrNull != nullptr && bindingOrNull->IsBound() == true
                                   ? bindingOrNull->DescribeChoice()
                                   : QStringLiteral("%1 · %2").arg(mProjectWorkspace->GetDocument().GetRootGraph(),
                                                                   mProjectWorkspace->GetConfiguration());
        mGraph->setText(choice);
        mGraph->setToolTip(choice);
    }
#endif
    mSettingsForm->setRowVisible(mGraphProblem, isGraphSelected == true && canCaptureGraph == false);
    mSettingsForm->setRowVisible(mLongSide, hasFileBaseline == false);
    mSettingsForm->setRowVisible(mSamplePreset, isReference);
    mSettingsForm->setRowVisible(mSamplePresetDescription, isReference);
    mSettingsForm->setRowVisible(mSamples, hasSamples);
    mSettingsForm->setRowVisible(mMaxDepth, isReference);
    mSettingsForm->setRowVisible(mTraversal, isReference);
    mSettingsForm->setRowVisible(mCenterRays, isReference);
    mSettingsForm->setRowVisible(mGraphSamples, isGraphSelected);
    mStopButton->setEnabled(isRunning);
    mSource->setEnabled(isRunning == false);
    mGraphTarget->setEnabled(isRunning == false);
    mLongSide->setEnabled(isRunning == false);
    mSamples->setEnabled(isRunning == false);
    mSamplePreset->setEnabled(isRunning == false);
    mGraphSamples->setEnabled(isRunning == false);
    mMaxDepth->setEnabled(isRunning == false && isReference == true);
    mTraversal->setEnabled(isRunning == false && isReference == true);
    mCenterRays->setEnabled(isRunning == false && isReference == true);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mHasCpuResult == true)
    {
        canSaveCapture = true;
    }
    mCompareWith->setVisible(isComparisonConfigured == false && isCpuSelected == false);
    mCompareWith->setEnabled(isRunning == false && mIsComparisonAvailable == true && mTimeLapse.isNull() == true);
    mComparisonPanel->setEnabled(isRunning == false && mTimeLapse.isNull() == true);
    if (mTimeLapseButtonOrNull != nullptr)
    {
        mTimeLapseButtonOrNull->setVisible(isComparisonConfigured == false && isCpuSelected == false);
        mTimeLapseButtonOrNull->setEnabled(isRunning == false && isAwaitingCaptureProfile() == false &&
                                           canCaptureSource == true);
    }
    if (mComparisonPanel->IsExperimentMode() == true && isRunning == false)
    {
        const QSize drawable = mPreview.isNull() == false ? mPreview->GetDrawableSize() : QSize{};
        if (mComparisonPanel->ValidateRecipe(getReferenceSettings(), drawable).IsValid == false)
        {
            mCaptureButton->setEnabled(false);
        }
    }
    if (mTimeLapse.isNull() == false)
    {
        mCaptureButton->setEnabled(false);
    }
    if (mHasBatchComparisonResult == true)
    {
        canSaveCapture = mComparisonPanel->CanSave();
    }
#endif
    // Until the final refresh ends, the comparison still describes older pixels than Save would write.
    mSaveButton->setEnabled(canSaveCapture == true &&
                            (mServiceTimer.isActive() == false || mHasFinalDisplayBegun == false));
    updateProgress(isRunning);
}

void ReferenceCaptureWindow::updateProgress(bool isRunning)
{
    // A sample count, once known, shows how far the capture is; before it (building the scene, rendering the
    // comparison side) the bar moves without claiming a fraction, rather than sitting empty beside "Rendering…".
    const CaptureProgressView view = DescribeCaptureProgress(isRunning, mProgressSamples, mProgressTarget);
    mProgress->setVisible(view.IsVisible);
    if (view.IsBusy == true)
    {
        mProgress->setRange(0, 0);
        mProgress->setAccessibleDescription(QStringLiteral("Preparing"));
        return;
    }
    mProgress->setRange(0, view.Maximum > 0 ? view.Maximum : 1);
    mProgress->setValue(view.Value);
    mProgress->setAccessibleDescription(QStringLiteral("%1 of %2 samples per pixel").arg(view.Value).arg(view.Maximum));
}

QString ReferenceCaptureWindow::describeRaster() const
{
    if (mIsComparing == false)
    {
        return {};
    }
    if (mCapture.GetPhase() == ViewportReferencePhase::Failed && mHasComparison == false)
    {
        return QStringLiteral("Reference FAILED / INCOMPLETE. Comparison unavailable: %1")
            .arg(mComparisonError.isEmpty() == true ? QStringLiteral("no sampled pixels") : mComparisonError);
    }
    if (mComparisonError.isEmpty() == false)
    {
        return QStringLiteral("Comparison unavailable: %1").arg(mComparisonError);
    }
    if (mHasComparison == true)
    {
        QString text = DescribeReferenceComparison(mComparison);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        if (mIsGraphComparison == true)
        {
            text += QStringLiteral(" The render graph side is a converged capture of %1 samples per pixel.")
                        .arg(mGraphCapture.GetInfo().ReadbackSamples);
        }
        else if (mGraphFallbackReason.isEmpty() == false)
        {
            text += QStringLiteral(" One raster frame was compared: %1").arg(mGraphFallbackReason);
        }
        if (mRasterCapture.WasStillAccumulating() == true)
        {
            text += QStringLiteral(" The render graph was still accumulating after %1 frames.")
                        .arg(mRasterCapture.GetFrameCount());
        }
#endif
        return text;
    }
    return isRasterRendering() == true ? QStringLiteral("Rendering the viewport's render graph output…")
                                       : QStringLiteral("Waiting for reference samples to compare.");
}

QString ReferenceCaptureWindow::GetStatusText() const
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mCpu->IsBusy() == true || mHasCpuResult == true || mSource->currentIndex() == CAPTURE_SOURCE_CPU_INDEX)
    {
        return mMessage;
    }
    if (mIsCapturingGraph == true && mGraphCapture.GetPhase() != renderer::RenderGraphCapturePhase::Idle)
    {
        const renderer::RenderGraphCaptureInfo info = mGraphCapture.GetInfo();
        QString graphPhase;
        switch (info.Phase)
        {
            case renderer::RenderGraphCapturePhase::Complete:
                graphPhase = QStringLiteral("Complete");
                break;
            case renderer::RenderGraphCapturePhase::Stopped:
                graphPhase = QStringLiteral("Stopped");
                break;
            case renderer::RenderGraphCapturePhase::Failed:
                return QStringLiteral("%1\n%2").arg(mMessage, mGraphCapture.GetError());
            case renderer::RenderGraphCapturePhase::Rendering:
            case renderer::RenderGraphCapturePhase::ReadingBack:
                // Each sample of a long capture is split into bands submitted one at a time; their count is known once
                // the first sample was submitted.
                graphPhase = info.TileCount > 1 && info.SubmittedSamples != 0
                                 ? QStringLiteral("Rendering in %1 bands").arg(info.TileCount)
                                 : QStringLiteral("Rendering");
                break;
            default:
                graphPhase = QStringLiteral("Preparing the render graph");
                break;
        }
        const uint32 collected =
            info.SubmittedSamples > info.WarmupSamples ? info.SubmittedSamples - info.WarmupSamples : 0;
        if (info.WarmupSamples != 0 && info.SubmittedSamples < info.WarmupSamples &&
            (info.Phase == renderer::RenderGraphCapturePhase::Rendering ||
             info.Phase == renderer::RenderGraphCapturePhase::ReadingBack))
        {
            graphPhase = QStringLiteral("Warming up %1/%2").arg(info.SubmittedSamples).arg(info.WarmupSamples);
        }
        return QStringLiteral("%1\n%2 · %3/%4 samples per pixel · %5 s")
            .arg(mMessage, graphPhase)
            .arg(collected)
            .arg(info.TargetSamples - info.WarmupSamples)
            .arg(static_cast<float64>(mCaptureTimer.elapsed()) / MILLISECONDS_PER_SECOND, 0, 'f', 1);
    }
#endif
    QString phase;
    switch (mCapture.GetPhase())
    {
        case ViewportReferencePhase::Idle:
            return mMessage;
        case ViewportReferencePhase::Preparing:
            phase = QStringLiteral("Preparing the reference scene");
            break;
        case ViewportReferencePhase::Tracing:
            phase = QStringLiteral("Tracing");
            break;
        case ViewportReferencePhase::Complete:
            phase = QStringLiteral("Complete");
            break;
        case ViewportReferencePhase::Failed:
            return QStringLiteral("%1\n%2").arg(mMessage, mCapture.GetError());
    }
    QString progress;
    QString glassWarning;
    graphics::renderer::ReferenceCaptureInfo info;
    if (mCapture.GetInfo(info) == true)
    {
        progress = QStringLiteral(" · %1/%2 samples per pixel · %3 analytic lights%4 · %5 s")
                       .arg(info.MinimumSamples)
                       .arg(info.TargetSamples)
                       .arg(mCapture.GetLightCount())
                       .arg(mCapture.HasAtmosphereSky() == true ? QStringLiteral(" · Atmosphere sky") : QString{})
                       .arg(static_cast<float64>(mCaptureTimer.elapsed()) / MILLISECONDS_PER_SECOND, 0, 'f', 1);
        glassWarning = DescribeGlassBlockedLight(info);
    }
    const QString separator = glassWarning.isEmpty() == true ? QString{} : QStringLiteral("\n");
    return QStringLiteral("%1\n%2%3").arg(mMessage, phase, progress) + separator + glassWarning;
}

void ReferenceCaptureWindow::updateStatus()
{
    const QString profile = isRasterRendering() == true || mCapture.GetPhase() == ViewportReferencePhase::Failed
                                ? QString{}
                                : describeCaptureProfile();
    const QString status = GetStatusText();
    const QString separator = status.isEmpty() == true || profile.isEmpty() == true ? QString{} : QStringLiteral("\n");
    mStatus->setText(status + separator + profile);
    const QString comparison = describeRaster();
    mComparisonText->setText(comparison);
    mComparisonText->setVisible(comparison.isEmpty() == false);
}

void ReferenceCaptureWindow::saveWithDialog()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mHasCpuResult == true)
    {
        const QString path = QFileDialog::getSaveFileName(this,
                                                          QStringLiteral("Save CPU graph frame"),
                                                          QStringLiteral("render_graph.png"),
                                                          QStringLiteral("PNG image (*.png)"));
        if (path.isEmpty() == false)
        {
            QString error;
            mMessage = SaveCapture(path, error) == true ? QStringLiteral("Saved %1").arg(path) : error;
            updateStatus();
        }
        return;
    }
    if (mHasBatchComparisonResult == true)
    {
        const QString parent = QFileDialog::getExistingDirectory(this, QStringLiteral("Save comparison results in"));
        if (parent.isEmpty() == false)
        {
            QString directory;
            QString error;
            const bool hasSaved = mComparisonPanel->Save(parent, directory, error);
            mMessage = hasSaved == true
                           ? QStringLiteral(
                                 "Saved comparison to %1. Open its comparison.json from Tools → Open saved comparison.")
                                 .arg(QDir::toNativeSeparators(directory))
                           : error;
            updateStatus();
        }
        return;
    }
#endif
    const QString path = mIsCapturingGraph == true
                             ? QFileDialog::getSaveFileName(this,
                                                            QStringLiteral("Save render graph capture"),
                                                            QStringLiteral("render_graph.lurgcap"),
                                                            QStringLiteral("Ludus render graph capture (*.lurgcap)"))
                             : QFileDialog::getSaveFileName(this,
                                                            QStringLiteral("Save reference capture"),
                                                            QStringLiteral("reference.luhdr"),
                                                            QStringLiteral("Ludus HDR capture (*.luhdr)"));
    if (path.isEmpty() == true)
    {
        return;
    }
    QString error;
    if (SaveCapture(path, error) == false)
    {
        mMessage = error;
    }
    else if (mHasComparison == true)
    {
        mMessage = QStringLiteral("Saved %1, its PNG and the comparison beside it (%2).")
                       .arg(path, GetComparisonPath(path, QStringLiteral("comparison.json")));
    }
    else
    {
        mMessage = QStringLiteral("Saved %1 and %2.").arg(path, ViewportReferenceCapture::GetDisplayImagePath(path));
    }
    if (error.isEmpty() == true && mIsCapturingGraph == false && mCapture.GetCamera().HasPhysicalSettings == true)
    {
        mMessage += QStringLiteral(" The camera's settings are in %1.")
                        .arg(ViewportReferenceCapture::GetCameraReportPath(path));
    }
    updateStatus();
}
} // namespace ludus::editor
