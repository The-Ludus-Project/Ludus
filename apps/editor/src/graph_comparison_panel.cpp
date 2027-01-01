#include "internal/graph_comparison_panel.h"

#include "design_tokens.h"
#include "internal/captured_image_view.h"
#include "internal/render_graph_defaults.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/saved_graph_comparison_view.h"

#include <limits>
#include <new>

#include <QCheckBox>
#include <QColorSpace>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStringList>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace foundation;
constexpr int32 AUTOMATIC_MODE_INDEX = 0;
constexpr int32 ACCUMULATE_MODE_INDEX = 1;
constexpr int32 DISPLAY_FRAME_INDEX = 2;
constexpr int32 SERVICE_INTERVAL_MILLISECONDS = 16;
constexpr uint32 DEFAULT_DISPLAY_COMPARISON_SAMPLES = 16;
/// Baseline chooser item roles: the GraphComparisonBaselineKind, and the row of a graph output baseline.
constexpr int32 BASELINE_KIND_ROLE = Qt::UserRole;
constexpr int32 BASELINE_ROW_ROLE = Qt::UserRole + 1;
/// Characters the result chooser always shows, so a graph label and its state stay readable.
constexpr int32 RESULT_CHOOSER_CHARACTERS = 32;
constexpr int32 SIDE_BY_SIDE_TAB = 0;
constexpr int32 DIFFERENCE_TAB = 1;
constexpr int32 GRID_TAB = 2;
constexpr int32 PREVIEW_TAB = 3;
constexpr int32 POSE_LIST_HEIGHT = 84;
constexpr int32 TOLERANCE_DECIMALS = 5;
constexpr float64 TOLERANCE_STEP = 0.001;
constexpr float64 MAXIMUM_TOLERANCE_VALUE = 1000.0;
constexpr uint64 BYTES_PER_MEBIBYTE = uint64{1024} * 1024;
constexpr int32 STORAGE_DECIMAL_PLACES = 1;
constexpr int32 METRICS_VISIBLE_TIMING_ROW = 3;
constexpr int32 PREVIEW_COLUMN_POSE = 3;
constexpr int32 PREVIEW_COLUMN_SEED = 4;
constexpr int32 PREVIEW_COLUMN_SAMPLES = 5;
constexpr int32 PREVIEW_COLUMN_SPACE = 6;

QVector<RenderGraphCaptureTarget> GetComparisonTargets(RendererWorkspace& inoutWorkspace)
{
    RenderGraphDocument& document = inoutWorkspace.GetDocument();
    const QString root = document.GetRootGraph();
    const QJsonObject graph = QJsonDocument::fromJson(document.GetSaved(root)).object();
    const QString graphId = graph.value(QStringLiteral("id")).toString();
    QVector<RenderGraphCaptureTarget> targets;
    for (const QJsonValueConstRef value : graph.value(QStringLiteral("configurations")).toArray())
    {
        const QJsonObject configuration = value.toObject();
        const QString name = configuration.value(QStringLiteral("id")).toString();
        targets.append({root, name, {}, true});
        for (const QJsonValueConstRef nodeValue : configuration.value(QStringLiteral("nodes")).toArray())
        {
            const QJsonObject node = nodeValue.toObject();
            if (node.value(QStringLiteral("kind")).toString() == QStringLiteral("Export") &&
                node.value(QStringLiteral("type")).toString() == QStringLiteral("ColorTexture"))
            {
                targets.append(
                    {root, name, graphId + QLatin1Char('/') + node.value(QStringLiteral("id")).toString(), true});
            }
        }
    }
    targets.append(inoutWorkspace.GetCaptureTargets());
    return targets;
}

QImage ReadDisplayBaseline(const QString& path, QString& outError)
{
    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QSize size = reader.size();
    if (size.isValid() == false || size.width() > static_cast<int32>(MAXIMUM_REFERENCE_LONG_SIDE) ||
        size.height() > static_cast<int32>(MAXIMUM_REFERENCE_LONG_SIDE))
    {
        outError = QStringLiteral("Export a readable PNG, JPEG or WebP with a long side no larger than %1.")
                       .arg(MAXIMUM_REFERENCE_LONG_SIDE);
        return {};
    }
    QImage source = reader.read();
    if (source.isNull() == true)
    {
        outError =
            QStringLiteral("Could not read the baseline: %1. Export the image as sRGB PNG.").arg(reader.errorString());
        return {};
    }
    const QColorSpace srgb(QColorSpace::SRgb);
    if (source.colorSpace().isValid() == true && source.colorSpace() != srgb)
    {
        source.convertToColorSpace(srgb);
    }
    QImage opaque(source.size(), QImage::Format_RGB32);
    if (opaque.isNull() == true)
    {
        outError = QStringLiteral("Could not allocate the baseline image. Export it at a smaller resolution.");
        return {};
    }
    opaque.fill(Qt::black);
    QPainter painter(&opaque);
    painter.drawImage(QPoint{}, source);
    painter.end();
    opaque.setColorSpace(srgb);
    return opaque;
}

void ConfigureOptionalBudget(QSpinBox& inoutControl, uint32 maximum, const QString& defaultText)
{
    inoutControl.setRange(0, static_cast<int32>(maximum));
    inoutControl.setSpecialValueText(defaultText);
}

void ConfigureOptionalTolerance(QDoubleSpinBox& inoutControl)
{
    inoutControl.setDecimals(TOLERANCE_DECIMALS);
    inoutControl.setSingleStep(TOLERANCE_STEP);
    inoutControl.setRange(-TOLERANCE_STEP, MAXIMUM_TOLERANCE_VALUE);
    inoutControl.setSpecialValueText(QStringLiteral("Off"));
    inoutControl.setValue(-TOLERANCE_STEP);
}

void ConfigureChooser(QComboBox& inoutChooser, const QString& name)
{
    inoutChooser.setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    inoutChooser.setAccessibleName(name);
    QObject::connect(&inoutChooser, &QComboBox::currentTextChanged, &inoutChooser, &QComboBox::setToolTip);
}

void ConfigureCaption(QLabel& inoutLabel)
{
    inoutLabel.setWordWrap(true);
    inoutLabel.setTextFormat(Qt::PlainText);
    inoutLabel.setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    inoutLabel.setTextInteractionFlags(Qt::TextSelectableByMouse);
}

int32 FindMatchingTargetIndex(const QVector<RenderGraphCaptureTarget>& targets, const QString& configurationToken)
{
    for (int32 index = 0; index < static_cast<int32>(targets.size()); ++index)
    {
        const RenderGraphCaptureTarget& target = targets.at(index);
        if (target.Configuration.compare(configurationToken, Qt::CaseInsensitive) == 0 &&
            target.Output.isEmpty() == false)
        {
            return index + 1;
        }
    }
    for (int32 index = 0; index < static_cast<int32>(targets.size()); ++index)
    {
        const RenderGraphCaptureTarget& target = targets.at(index);
        if (target.Configuration.compare(configurationToken, Qt::CaseInsensitive) == 0)
        {
            return index + 1;
        }
    }
    return -1;
}
} // namespace

GraphComparisonPanel::GraphComparisonPanel(QWidget& inoutParent)
    : QWidget(&inoutParent), mCandidateLayout(new QVBoxLayout),
      mAdd(new QPushButton(QStringLiteral("Add graph output"), this)), mBaseline(new QComboBox(this)),
      mBaselineName(new QLabel(this)), mCount(new QLabel(this)), mGraphSamples(new QSpinBox(this)),
      mGraphBounces(new QSpinBox(this)), mAdvancedToggle(new QPushButton(QStringLiteral("Graph settings"), this)),
      mAdvanced(new QWidget(this)),
      mExperimentToggle(new QPushButton(QStringLiteral("Experiment recipe & sweep"), this)),
      mExperimentSection(new QWidget(this)),
      mPresetTraversal(new QPushButton(QStringLiteral("TriangleLoop vs ComputeBvh (3 poses)"), this)),
      mPoseList(new QListWidget(this)), mAddCurrentPose(new QPushButton(QStringLiteral("Add camera"), this)),
      mAddThreePoses(new QPushButton(QStringLiteral("Add 3 World poses"), this)),
      mRemovePose(new QPushButton(QStringLiteral("Remove pose"), this)), mMeasurementSpace(new QComboBox(this)),
      mSeedPolicy(new QComboBox(this)), mBaseSeed(new QSpinBox(this)), mRepetitions(new QSpinBox(this)),
      mMetricMae(new QCheckBox(QStringLiteral("MAE"), this)), mMetricRmse(new QCheckBox(QStringLiteral("RMSE"), this)),
      mMetricMax(new QCheckBox(QStringLiteral("Max error"), this)),
      mMetricBias(new QCheckBox(QStringLiteral("Luminance bias"), this)),
      mMetricRelMse(new QCheckBox(QStringLiteral("Relative MSE"), this)),
      mMetricPsnr(new QCheckBox(QStringLiteral("PSNR"), this)),
      mMetricVisible(new QCheckBox(QStringLiteral("Visibly different"), this)),
      mMetricTiming(new QCheckBox(QStringLiteral("End-to-end time"), this)), mToleranceRmse(new QDoubleSpinBox(this)),
      mToleranceMax(new QDoubleSpinBox(this)), mBudgetRows(new QSpinBox(this)), mBudgetSamples(new QSpinBox(this)),
      mBudgetStorage(new QSpinBox(this)), mSaveRecipe(new QPushButton(QStringLiteral("Save recipe…"), this)),
      mLoadRecipe(new QPushButton(QStringLiteral("Load recipe…"), this)),
      mOpenSaved(new QPushButton(QStringLiteral("Open saved…"), this)), mBudgetSummary(new QLabel(this)),
      mValidationLabel(new QLabel(this)), mResultView(new QWidget(&inoutParent)), mResult(new QComboBox(mResultView)),
      mResultChooser(new QWidget(mResultView)), mResultTabs(new QTabWidget(mResultView)),
      mGrid(new QWidget(mResultTabs)), mGridLayout(new QGridLayout(mGrid)), mPreviewPage(new QWidget(mResultTabs)),
      mPreviewTable(new QTreeWidget(mPreviewPage)), mPreviewHeader(new QLabel(mPreviewPage)),
      mBaselineColumn(new QWidget(mResultTabs)),
      mBaselineTitle(new QLabel(QStringLiteral("Baseline"), mBaselineColumn)), mDetails(new QLabel(mResultView)),
      mBaselineView(new CapturedImageView(QStringLiteral("baseline"), mResultView)),
      mCandidateView(new CapturedImageView(QStringLiteral("graph"), mResultView)),
      mDifferenceView(new CapturedImageView(QStringLiteral("difference"), mResultView))
{
    setObjectName(QStringLiteral("graphComparisonPanel"));
    hide();
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(design::SPACING_SMALL);
    QLabel* baselineLabel = new QLabel(QStringLiteral("Baseline"), this);
    baselineLabel->setBuddy(mBaseline);
    layout->addWidget(baselineLabel);
    mBaseline->setObjectName(QStringLiteral("graphComparisonBaseline"));
    mBaseline->setToolTip(QStringLiteral("What every graph output is measured against. Choose a graph output to "
                                         "compare graphs with each other, or None to render them only."));
    layout->addWidget(mBaseline);
    ConfigureCaption(*mBaselineName);
    layout->addWidget(mBaselineName);
    mBaselineName->hide();
    layout->addWidget(new QLabel(QStringLiteral("Graph outputs"), this));
    mCandidateLayout->setSpacing(design::SPACING_SMALL);
    layout->addLayout(mCandidateLayout);
    mAdd->setObjectName(QStringLiteral("graphComparisonAddOutput"));
    mAdd->setProperty("visualRole", QStringLiteral("ghost"));
    layout->addWidget(mAdd, 0, Qt::AlignLeft);
    layout->addWidget(mCount);
    mCount->setProperty("visualRole", QStringLiteral("secondary"));

    mAdvancedToggle->setCheckable(true);
    mAdvancedToggle->setFlat(true);
    mAdvancedToggle->setProperty("visualRole", QStringLiteral("ghost"));
    mAdvancedToggle->setAccessibleName(QStringLiteral("Show graph settings and output overrides"));
    layout->addWidget(mAdvancedToggle, 0, Qt::AlignLeft);
    QFormLayout* defaults = new QFormLayout(mAdvanced);
    defaults->setContentsMargins(0, 0, 0, 0);
    ConfigureOptionalBudget(*mGraphSamples, MAXIMUM_REFERENCE_SAMPLES, QStringLiteral("Match RT1"));
    ConfigureOptionalBudget(*mGraphBounces, MAXIMUM_REFERENCE_DEPTH, QStringLiteral("Authored / unknown"));
    defaults->addRow(QStringLiteral("Graph samples"), mGraphSamples);
    defaults->addRow(QStringLiteral("Expected bounces"), mGraphBounces);
    mGraphBounces->setToolTip(
        QStringLiteral("Recorded for matching authored variants. The shader sets the actual limit."));
    layout->addWidget(mAdvanced);
    mAdvanced->hide();

    // Expandable Experiment recipe & sweep controls.
    mExperimentToggle->setObjectName(QStringLiteral("graphComparisonExperimentToggle"));
    mExperimentToggle->setCheckable(true);
    mExperimentToggle->setFlat(true);
    mExperimentToggle->setProperty("visualRole", QStringLiteral("ghost"));
    mExperimentToggle->setAccessibleName(QStringLiteral("Show experiment recipe, poses, budgets and row preview"));
    layout->addWidget(mExperimentToggle, 0, Qt::AlignLeft);

    mExperimentSection->setObjectName(QStringLiteral("graphComparisonExperimentSection"));
    QVBoxLayout* experimentLayout = new QVBoxLayout(mExperimentSection);
    experimentLayout->setContentsMargins(0, 0, 0, 0);
    experimentLayout->setSpacing(design::SPACING_SMALL);

    mPresetTraversal->setObjectName(QStringLiteral("graphExperimentPresetTraversal"));
    mPresetTraversal->setToolTip(
        QStringLiteral("Configure TriangleLoop (baseline) vs ComputeBvh across 3 World camera poses (6 rows)."));
    experimentLayout->addWidget(mPresetTraversal);

    experimentLayout->addWidget(new QLabel(QStringLiteral("Camera poses"), mExperimentSection));
    mPoseList->setObjectName(QStringLiteral("graphExperimentPoseList"));
    mPoseList->setAccessibleName(QStringLiteral("Experiment camera poses"));
    mPoseList->setMaximumHeight(POSE_LIST_HEIGHT);
    experimentLayout->addWidget(mPoseList);

    QHBoxLayout* poseButtons = new QHBoxLayout;
    poseButtons->setSpacing(design::SPACING_SMALL);
    mAddCurrentPose->setObjectName(QStringLiteral("graphExperimentAddCamera"));
    mAddThreePoses->setObjectName(QStringLiteral("graphExperimentAddThreePoses"));
    mRemovePose->setObjectName(QStringLiteral("graphExperimentRemovePose"));
    poseButtons->addWidget(mAddCurrentPose);
    poseButtons->addWidget(mAddThreePoses);
    poseButtons->addWidget(mRemovePose);
    experimentLayout->addLayout(poseButtons);

    QFormLayout* experimentForm = new QFormLayout;
    experimentForm->setContentsMargins(0, 0, 0, 0);
    mMeasurementSpace->setObjectName(QStringLiteral("graphExperimentSpace"));
    mMeasurementSpace->addItem(QStringLiteral("Scene-linear radiance"),
                               static_cast<int32>(ExperimentMeasurementSpace::LinearRadiance));
    mMeasurementSpace->addItem(QStringLiteral("Display sRGB"),
                               static_cast<int32>(ExperimentMeasurementSpace::DisplaySrgb));
    mMeasurementSpace->addItem(QStringLiteral("Relative power"),
                               static_cast<int32>(ExperimentMeasurementSpace::RelativePower));
    experimentForm->addRow(QStringLiteral("Space / units"), mMeasurementSpace);

    mSeedPolicy->setObjectName(QStringLiteral("graphExperimentSeedPolicy"));
    mSeedPolicy->addItem(QStringLiteral("Matched samples (fixed per pose)"),
                         static_cast<int32>(ExperimentSeedPolicy::MatchedSamples));
    mSeedPolicy->addItem(QStringLiteral("Independent stochastic repeats"),
                         static_cast<int32>(ExperimentSeedPolicy::IndependentRepeats));
    experimentForm->addRow(QStringLiteral("Seed policy"), mSeedPolicy);

    mBaseSeed->setObjectName(QStringLiteral("graphExperimentSeed"));
    mBaseSeed->setRange(1, std::numeric_limits<int32>::max());
    mBaseSeed->setValue(static_cast<int32>(DEFAULT_EXPERIMENT_SEED));
    experimentForm->addRow(QStringLiteral("Fixed seed"), mBaseSeed);

    mRepetitions->setObjectName(QStringLiteral("graphExperimentRepetitions"));
    mRepetitions->setRange(1, MAXIMUM_EXPERIMENT_REPETITIONS);
    mRepetitions->setValue(1);
    experimentForm->addRow(QStringLiteral("Repetitions"), mRepetitions);

    ConfigureOptionalTolerance(*mToleranceRmse);
    mToleranceRmse->setObjectName(QStringLiteral("graphExperimentToleranceRmse"));
    experimentForm->addRow(QStringLiteral("Max RMSE"), mToleranceRmse);

    ConfigureOptionalTolerance(*mToleranceMax);
    mToleranceMax->setObjectName(QStringLiteral("graphExperimentToleranceMax"));
    experimentForm->addRow(QStringLiteral("Max error"), mToleranceMax);

    mBudgetRows->setObjectName(QStringLiteral("graphExperimentBudgetRows"));
    mBudgetRows->setRange(1, MAXIMUM_EXPERIMENT_ROWS);
    mBudgetRows->setValue(DEFAULT_EXPERIMENT_MAX_ROWS);
    experimentForm->addRow(QStringLiteral("Max rows"), mBudgetRows);

    mBudgetSamples->setObjectName(QStringLiteral("graphExperimentBudgetSamples"));
    mBudgetSamples->setRange(1, static_cast<int32>(MAXIMUM_EXPERIMENT_TOTAL_SAMPLES));
    mBudgetSamples->setValue(static_cast<int32>(DEFAULT_EXPERIMENT_MAX_TOTAL_SAMPLES));
    experimentForm->addRow(QStringLiteral("Max total spp"), mBudgetSamples);

    mBudgetStorage->setObjectName(QStringLiteral("graphExperimentBudgetStorage"));
    mBudgetStorage->setRange(1, static_cast<int32>(MAXIMUM_EXPERIMENT_STORAGE_MIB));
    mBudgetStorage->setValue(static_cast<int32>(DEFAULT_EXPERIMENT_MAX_STORAGE_MIB));
    mBudgetStorage->setSuffix(QStringLiteral(" MiB"));
    experimentForm->addRow(QStringLiteral("Max storage"), mBudgetStorage);
    experimentLayout->addLayout(experimentForm);

    experimentLayout->addWidget(new QLabel(QStringLiteral("Selected metrics"), mExperimentSection));
    QGridLayout* metricsGrid = new QGridLayout;
    metricsGrid->setContentsMargins(0, 0, 0, 0);
    mMetricMae->setObjectName(QStringLiteral("graphExperimentMetricMae"));
    mMetricRmse->setObjectName(QStringLiteral("graphExperimentMetricRmse"));
    mMetricMax->setObjectName(QStringLiteral("graphExperimentMetricMax"));
    mMetricBias->setObjectName(QStringLiteral("graphExperimentMetricBias"));
    mMetricRelMse->setObjectName(QStringLiteral("graphExperimentMetricRelMse"));
    mMetricPsnr->setObjectName(QStringLiteral("graphExperimentMetricPsnr"));
    mMetricVisible->setObjectName(QStringLiteral("graphExperimentMetricVisible"));
    mMetricTiming->setObjectName(QStringLiteral("graphExperimentMetricTiming"));
    mMetricMae->setChecked(true);
    mMetricRmse->setChecked(true);
    mMetricMax->setChecked(true);
    mMetricBias->setChecked(true);
    mMetricRelMse->setChecked(true);
    mMetricPsnr->setChecked(false);
    mMetricVisible->setChecked(true);
    mMetricTiming->setChecked(true);
    metricsGrid->addWidget(mMetricMae, 0, 0);
    metricsGrid->addWidget(mMetricRmse, 0, 1);
    metricsGrid->addWidget(mMetricMax, 1, 0);
    metricsGrid->addWidget(mMetricBias, 1, 1);
    metricsGrid->addWidget(mMetricRelMse, 2, 0);
    metricsGrid->addWidget(mMetricPsnr, 2, 1);
    metricsGrid->addWidget(mMetricVisible, METRICS_VISIBLE_TIMING_ROW, 0);
    metricsGrid->addWidget(mMetricTiming, METRICS_VISIBLE_TIMING_ROW, 1);
    experimentLayout->addLayout(metricsGrid);

    QHBoxLayout* recipeButtons = new QHBoxLayout;
    recipeButtons->setSpacing(design::SPACING_SMALL);
    mSaveRecipe->setObjectName(QStringLiteral("graphExperimentSaveRecipe"));
    mLoadRecipe->setObjectName(QStringLiteral("graphExperimentLoadRecipe"));
    mOpenSaved->setObjectName(QStringLiteral("graphExperimentOpenSaved"));
    recipeButtons->addWidget(mSaveRecipe);
    recipeButtons->addWidget(mLoadRecipe);
    recipeButtons->addWidget(mOpenSaved);
    experimentLayout->addLayout(recipeButtons);

    mBudgetSummary->setObjectName(QStringLiteral("graphExperimentBudgetSummary"));
    ConfigureCaption(*mBudgetSummary);
    mBudgetSummary->setProperty("visualRole", QStringLiteral("secondary"));
    experimentLayout->addWidget(mBudgetSummary);

    mValidationLabel->setObjectName(QStringLiteral("graphExperimentValidation"));
    ConfigureCaption(*mValidationLabel);
    mValidationLabel->hide();
    experimentLayout->addWidget(mValidationLabel);

    layout->addWidget(mExperimentSection);
    mExperimentSection->hide();

    connect(mAdvancedToggle, &QPushButton::toggled, mAdvanced, &QWidget::setVisible);
    connect(mExperimentToggle, &QPushButton::toggled, this, [this](bool isChecked) {
        mExperimentSection->setVisible(isChecked);
        mResultTabs->setTabVisible(PREVIEW_TAB, isChecked);
        if (isChecked == true && IsRunning() == false)
        {
            mResultTabs->setCurrentIndex(PREVIEW_TAB);
        }
        updateConfiguration();
    });
    connect(mPresetTraversal, &QPushButton::clicked, this, [this]() {
        QString error;
        if (ApplyTraversalPreset(error) == false)
        {
            mValidationLabel->setText(error);
            mValidationLabel->show();
        }
    });
    connect(mAddCurrentPose, &QPushButton::clicked, this, [this]() {
        QString error;
        if (AddCurrentCameraPose(error) == false)
        {
            mValidationLabel->setText(error);
            mValidationLabel->show();
        }
    });
    connect(mAddThreePoses, &QPushButton::clicked, this, [this]() {
        QString error;
        if (AddThreeWorldPoses(error) == false)
        {
            mValidationLabel->setText(error);
            mValidationLabel->show();
        }
    });
    connect(mRemovePose, &QPushButton::clicked, this, [this]() {
        const int32 row = mPoseList->currentRow();
        if (row >= 0 && row < mPoses.size())
        {
            mPoses.removeAt(row);
            updatePoseList();
            updateConfiguration();
        }
    });
    connect(mMeasurementSpace, &QComboBox::currentIndexChanged, this, [this]() {
        syncMetricDefaultsForSpace();
        updateConfiguration();
    });
    connect(mSeedPolicy, &QComboBox::currentIndexChanged, this, &GraphComparisonPanel::updateConfiguration);
    connect(mBaseSeed, &QSpinBox::valueChanged, this, &GraphComparisonPanel::updateConfiguration);
    connect(mRepetitions, &QSpinBox::valueChanged, this, &GraphComparisonPanel::updateConfiguration);
    connect(mToleranceRmse, &QDoubleSpinBox::valueChanged, this, &GraphComparisonPanel::updateConfiguration);
    connect(mToleranceMax, &QDoubleSpinBox::valueChanged, this, &GraphComparisonPanel::updateConfiguration);
    connect(mBudgetRows, &QSpinBox::valueChanged, this, &GraphComparisonPanel::updateConfiguration);
    connect(mBudgetSamples, &QSpinBox::valueChanged, this, &GraphComparisonPanel::updateConfiguration);
    connect(mBudgetStorage, &QSpinBox::valueChanged, this, &GraphComparisonPanel::updateConfiguration);
    for (QCheckBox* metricBox :
         {mMetricMae, mMetricRmse, mMetricMax, mMetricBias, mMetricRelMse, mMetricPsnr, mMetricVisible, mMetricTiming})
    {
        connect(metricBox, &QCheckBox::toggled, this, &GraphComparisonPanel::updateConfiguration);
    }
    connect(mSaveRecipe, &QPushButton::clicked, this, &GraphComparisonPanel::saveRecipeWithDialog);
    connect(mLoadRecipe, &QPushButton::clicked, this, &GraphComparisonPanel::loadRecipeWithDialog);
    connect(mOpenSaved, &QPushButton::clicked, this, &GraphComparisonPanel::openSavedExperimentWithDialog);

    connect(mGraphSamples, &QSpinBox::valueChanged, this, &GraphComparisonPanel::ConfigurationChanged);
    connect(mGraphBounces, &QSpinBox::valueChanged, this, &GraphComparisonPanel::ConfigurationChanged);
    connect(mAdd, &QPushButton::clicked, this, [this]() {
        for (int32 index = 0; index <= mTargets.size(); ++index)
        {
            bool isUsed = IsExperimentMode() == true && mBuiltPackages.contains(index) == true;
            for (const CandidateControls& candidate : mCandidates)
            {
                isUsed = isUsed == true || candidate.Target->currentIndex() == index;
            }
            if (isUsed == false)
            {
                addCandidate(index);
                return;
            }
        }
        addCandidate(0);
    });
    connect(mBaseline, &QComboBox::activated, this, &GraphComparisonPanel::selectBaseline);

    mResultView->setObjectName(QStringLiteral("graphComparisonResults"));
    ConfigureChooser(*mResult, QStringLiteral("Graph result"));
    mResult->setObjectName(QStringLiteral("graphComparisonResult"));
    mResult->setMinimumContentsLength(RESULT_CHOOSER_CHARACTERS);
    mResultChooser->setObjectName(QStringLiteral("graphComparisonResultChooser"));
    QHBoxLayout* chooser = new QHBoxLayout(mResultChooser);
    chooser->setContentsMargins(0, 0, 0, 0);
    QLabel* chooserLabel = new QLabel(QStringLiteral("Graph output"), mResultChooser);
    chooserLabel->setBuddy(mResult);
    chooser->addWidget(chooserLabel);
    chooser->addWidget(mResult, 1);
    mResultChooser->hide();
    QVBoxLayout* results = new QVBoxLayout(mResultView);
    results->setContentsMargins(0, 0, 0, 0);
    results->addWidget(mResultChooser);
    results->addWidget(mResultTabs, 1);
    ConfigureCaption(*mDetails);
    mDetails->hide();
    results->addWidget(mDetails);
    QWidget* pair = new QWidget(mResultTabs);
    QHBoxLayout* images = new QHBoxLayout(pair);
    images->setContentsMargins(0, 0, 0, 0);
    images->setSpacing(0);
    mBaselineView->setObjectName(QStringLiteral("graphComparisonBaselineImage"));
    mCandidateView->setObjectName(QStringLiteral("graphComparisonGraphImage"));
    mDifferenceView->setObjectName(QStringLiteral("graphComparisonDifferenceImage"));
    mBaselineView->setAccessibleName(QStringLiteral("Comparison baseline"));
    mCandidateView->setAccessibleName(QStringLiteral("Selected graph output"));
    mDifferenceView->setAccessibleName(QStringLiteral("Signed difference, graph minus baseline"));
    mDifferenceView->setToolTip(QStringLiteral("Orange: the graph is brighter. Blue: the graph is darker."));
    for (CapturedImageView* view : {mBaselineView, mCandidateView, mDifferenceView})
    {
        connect(view, &CapturedImageView::SaveReported, this, &GraphComparisonPanel::ImageSaveReported);
    }
    mBaselineColumn->setParent(pair);
    mBaselineColumn->setObjectName(QStringLiteral("graphComparisonBaselineColumn"));
    QVBoxLayout* baselineColumn = new QVBoxLayout(mBaselineColumn);
    baselineColumn->setContentsMargins(0, 0, 0, 0);
    ConfigureCaption(*mBaselineTitle);
    baselineColumn->addWidget(mBaselineTitle);
    mBaselineView->setParent(mBaselineColumn);
    baselineColumn->addWidget(mBaselineView, 1);
    images->addWidget(mBaselineColumn, 1);
    QVBoxLayout* outputColumn = new QVBoxLayout;
    outputColumn->addWidget(new QLabel(QStringLiteral("Graph output"), pair));
    outputColumn->addWidget(mCandidateView, 1);
    images->addLayout(outputColumn, 1);
    mResultTabs->addTab(pair, QStringLiteral("Side by side"));
    mResultTabs->addTab(mDifferenceView, QStringLiteral("Difference"));
    mGrid->setObjectName(QStringLiteral("graphComparisonGrid"));
    mGridLayout->setContentsMargins(0, 0, 0, 0);
    mResultTabs->addTab(mGrid, QStringLiteral("Grid"));
    mResultTabs->setTabToolTip(GRID_TAB, QStringLiteral("Every graph output of the run, with its metrics"));

    mPreviewPage->setObjectName(QStringLiteral("graphExperimentPreviewPage"));
    QVBoxLayout* previewLayout = new QVBoxLayout(mPreviewPage);
    previewLayout->setContentsMargins(0, 0, 0, 0);
    previewLayout->setSpacing(design::SPACING_SMALL);
    mPreviewHeader->setObjectName(QStringLiteral("graphExperimentPreviewHeader"));
    ConfigureCaption(*mPreviewHeader);
    previewLayout->addWidget(mPreviewHeader);
    mPreviewTable->setObjectName(QStringLiteral("graphExperimentPreviewTable"));
    mPreviewTable->setAccessibleName(QStringLiteral("Planned experiment rows"));
    mPreviewTable->setRootIsDecorated(false);
    mPreviewTable->setAlternatingRowColors(true);
    mPreviewTable->setHeaderLabels({QStringLiteral("#"),
                                    QStringLiteral("Role"),
                                    QStringLiteral("Output"),
                                    QStringLiteral("Pose"),
                                    QStringLiteral("Repeat / Seed"),
                                    QStringLiteral("Samples"),
                                    QStringLiteral("Space")});
    mPreviewTable->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    mPreviewTable->header()->setStretchLastSection(true);
    previewLayout->addWidget(mPreviewTable, 1);
    mResultTabs->addTab(mPreviewPage, QStringLiteral("Planned rows"));
    mResultTabs->setTabToolTip(PREVIEW_TAB,
                               QStringLiteral("Preview every planned experiment row, seed and budget before launch"));
    mResultTabs->setTabVisible(PREVIEW_TAB, false);

    connect(mResult, &QComboBox::currentIndexChanged, this, &GraphComparisonPanel::showSelection);
    // Grid tiles and planned preview carry their own summaries; the line below describes the selected output.
    connect(mResultTabs, &QTabWidget::currentChanged, this, [this](int32 tab) {
        mDetails->setVisible(tab != GRID_TAB && tab != PREVIEW_TAB && mDetails->text().isEmpty() == false);
    });
    mTimer.setInterval(SERVICE_INTERVAL_MILLISECONDS);
    connect(&mTimer, &QTimer::timeout, this, [this]() {
        if (mIsUsingExperimentRun == true)
        {
            mExperimentRun.Service();
        }
        else
        {
            mRun.Service();
        }
        refresh();
    });
}

GraphComparisonPanel::~GraphComparisonPanel()
{
    mRun.Stop();
    mExperimentRun.Stop();
}

void GraphComparisonPanel::Expand(RendererWorkspace& inoutWorkspace,
                                  const RenderGraphCaptureTarget* initialTargetOrNull)
{
    if (IsConfigured() == true)
    {
        return;
    }
    const QString root = inoutWorkspace.GetDocument().GetPackageRoot();
    mFolderPrefix = root.isEmpty() == true || root.startsWith(QLatin1Char(':')) == true
                        ? QString{}
                        : QFileInfo(root).fileName() + QLatin1Char('/');
    mTargets = GetComparisonTargets(inoutWorkspace);
    int32 targetIndex = 0;
    if (initialTargetOrNull != nullptr)
    {
        qsizetype index = mTargets.indexOf(*initialTargetOrNull);
        if (index < 0)
        {
            index = mTargets.size();
            mTargets.append(*initialTargetOrNull);
        }
        targetIndex = static_cast<int32>(index + 1);
    }
    mBuiltPackages.clear();
    const QMap<QString, QString> packages = inoutWorkspace.GetBuiltGraphPackages();
    for (QMap<QString, QString>::const_iterator package = packages.cbegin(); package != packages.cend(); ++package)
    {
        mTargets.append(
            {package.key() + QLatin1Char('/') + DEFAULT_RENDER_GRAPH_ROOT, QStringLiteral("Last build"), {}, true});
        mBuiltPackages.insert(static_cast<int32>(mTargets.size()), package.value());
    }
    addCandidate(targetIndex);
}

void GraphComparisonPanel::SetWorldContext(RenderPreview* previewOrNull, const QString& worldPath)
{
    mPreview = previewOrNull;
    if (worldPath.isEmpty() == false)
    {
        mWorldPath = worldPath;
    }
}

bool GraphComparisonPanel::IsConfigured() const noexcept
{
    return mCandidates.isEmpty() == false;
}

bool GraphComparisonPanel::IsExperimentMode() const noexcept
{
    return mExperimentToggle->isChecked();
}

void GraphComparisonPanel::SetExperimentMode(bool isEnabled)
{
    mExperimentToggle->setChecked(isEnabled);
}

bool GraphComparisonPanel::AddCurrentCameraPose(QString& outError)
{
    if (mPreview.isNull() == true)
    {
        outError = QStringLiteral("Open a World viewport before adding its camera pose.");
        return false;
    }
    PreviewStartView view;
    if (mPreview->TryDescribeStartView(view) == false)
    {
        outError = QStringLiteral("Switch the World viewport to a perspective view to capture a camera pose.");
        return false;
    }
    if (mPoses.size() >= MAXIMUM_EXPERIMENT_POSES)
    {
        outError = QStringLiteral("At most %1 camera poses are admitted per experiment.").arg(MAXIMUM_EXPERIMENT_POSES);
        return false;
    }
    mPoses.append({QStringLiteral("Pose %1").arg(mPoses.size() + 1), view});
    updatePoseList();
    updateConfiguration();
    return true;
}

bool GraphComparisonPanel::AddThreeWorldPoses(QString& outError)
{
    if (mPreview.isNull() == true)
    {
        outError = QStringLiteral("Open a World viewport before populating World camera poses.");
        return false;
    }
    PreviewStartView currentView;
    const bool hasCurrent = mPreview->TryDescribeStartView(currentView);
    const QVector<ExperimentCameraPose> generated =
        BuildDefaultExperimentPoses(mPreview->Scene(), hasCurrent == true ? &currentView : nullptr);
    if (generated.isEmpty() == true)
    {
        outError = QStringLiteral("Could not derive camera poses from the current World.");
        return false;
    }
    mPoses = generated;
    updatePoseList();
    updateConfiguration();
    return true;
}

bool GraphComparisonPanel::ApplyTraversalPreset(QString& outError)
{
    const int32 triangleIndex = FindMatchingTargetIndex(mTargets, QStringLiteral("TriangleLoop"));
    const int32 bvhIndex = FindMatchingTargetIndex(mTargets, QStringLiteral("ComputeBvh"));
    if (triangleIndex < 0 || bvhIndex < 0)
    {
        outError = QStringLiteral("Add and save TriangleLoop and ComputeBvh configurations in the project render "
                                  "graph first, then apply the traversal preset.");
        return false;
    }
    if (AddThreeWorldPoses(outError) == false)
    {
        return false;
    }
    while (mCandidates.size() > 2)
    {
        removeCandidate(mCandidates.back().Container);
    }
    while (mCandidates.size() < 2)
    {
        addCandidate(0);
    }
    mCandidates.at(0).Target->setCurrentIndex(triangleIndex);
    mCandidates.at(0).Mode->setCurrentIndex(ACCUMULATE_MODE_INDEX);
    mCandidates.at(1).Target->setCurrentIndex(bvhIndex);
    mCandidates.at(1).Mode->setCurrentIndex(ACCUMULATE_MODE_INDEX);
    mBaselineKind = GraphComparisonBaselineKind::FirstCandidate;
    mBaselineRowOrNull = mCandidates.at(0).Container;
    mMeasurementSpace->setCurrentIndex(static_cast<int32>(ExperimentMeasurementSpace::LinearRadiance));
    mSeedPolicy->setCurrentIndex(static_cast<int32>(ExperimentSeedPolicy::MatchedSamples));
    mRepetitions->setValue(1);
    SetExperimentMode(true);
    updateConfiguration();
    return true;
}

ExperimentRecipe GraphComparisonPanel::BuildRecipe(const ViewportReferenceSettings& settings) const
{
    ExperimentRecipe recipe;
    recipe.Name = QStringLiteral("Rendering experiment");
    recipe.WorldPath = mWorldPath;
    recipe.WorldFileSha256 = ComputeFileSha256Hex(mWorldPath);
    recipe.BaselineKind = mBaselineKind;
    recipe.BaselineDisplayImagePath = mBaselinePath;
    recipe.BaselineOutputIndex = 0;
    for (qsizetype row = 0; row < mCandidates.size(); ++row)
    {
        if (mCandidates.at(row).Container == mBaselineRowOrNull)
        {
            recipe.BaselineOutputIndex = static_cast<int32>(row);
            break;
        }
    }
    recipe.ReferenceSettings = settings;
    recipe.BaseSeed = static_cast<uint64>(mBaseSeed->value());
    recipe.ReferenceSettings.Seed = recipe.BaseSeed;
    recipe.MeasurementSpace = static_cast<ExperimentMeasurementSpace>(mMeasurementSpace->currentData().toInt());
    recipe.SeedPolicy = static_cast<ExperimentSeedPolicy>(mSeedPolicy->currentData().toInt());
    recipe.Repetitions = static_cast<uint32>(mRepetitions->value());
    recipe.Metrics.HasMae = mMetricMae->isChecked();
    recipe.Metrics.HasRmse = mMetricRmse->isChecked();
    recipe.Metrics.HasMaxError = mMetricMax->isChecked();
    recipe.Metrics.HasLuminanceBias = mMetricBias->isChecked();
    recipe.Metrics.HasRelativeMse = mMetricRelMse->isChecked();
    recipe.Metrics.HasPsnr = mMetricPsnr->isChecked();
    recipe.Metrics.HasVisiblyDifferent = mMetricVisible->isChecked();
    recipe.Metrics.HasTiming = mMetricTiming->isChecked();
    if (mToleranceRmse->value() >= 0)
    {
        recipe.Tolerances.HasMaxRmse = true;
        recipe.Tolerances.MaxRmse = mToleranceRmse->value();
    }
    if (mToleranceMax->value() >= 0)
    {
        recipe.Tolerances.HasMaxAbsoluteError = true;
        recipe.Tolerances.MaxAbsoluteError = mToleranceMax->value();
    }
    recipe.Budgets.MaxRows = mBudgetRows->value();
    recipe.Budgets.MaxTotalSamples = static_cast<uint64>(mBudgetSamples->value());
    recipe.Budgets.MaxStorageMiB = static_cast<uint64>(mBudgetStorage->value());

    recipe.Poses = mPoses;
    if (recipe.Poses.isEmpty() == true && mPreview.isNull() == false)
    {
        PreviewStartView currentView;
        if (mPreview->TryDescribeStartView(currentView) == true)
        {
            recipe.Poses.append({QStringLiteral("Current viewport"), currentView});
        }
    }

    const uint32 defaultSamples = HasFileBaseline() == true ? DEFAULT_DISPLAY_COMPARISON_SAMPLES : settings.Samples;
    for (const CandidateControls& controls : mCandidates)
    {
        ExperimentOutputSpec output;
        const int32 index = controls.Target->currentIndex();
        const int32 mode = controls.Mode->currentIndex();
        output.HasSavedTarget = index > 0;
        if (output.HasSavedTarget == true)
        {
            output.Target = mTargets.at(index - 1);
        }
        output.IsDisplayFrame = mode == DISPLAY_FRAME_INDEX;
        output.OutputSpace = output.IsDisplayFrame == true ? ExperimentMeasurementSpace::DisplaySrgb
                                                           : ExperimentMeasurementSpace::LinearRadiance;
        if (output.IsDisplayFrame == false)
        {
            const int32 samples = controls.Samples->value() > 0 ? controls.Samples->value() : mGraphSamples->value();
            const int32 bounces = controls.Bounces->value() > 0 ? controls.Bounces->value() : mGraphBounces->value();
            output.Samples = samples > 0 ? static_cast<uint32>(samples) : defaultSamples;
            output.ExpectedBounces = static_cast<uint32>(bounces);
        }
        recipe.Outputs.append(output);
    }
    return recipe;
}

void GraphComparisonPanel::ApplyRecipe(const ExperimentRecipe& recipe)
{
    if (recipe.WorldPath.isEmpty() == false)
    {
        mWorldPath = recipe.WorldPath;
    }
    mPoses = recipe.Poses;
    updatePoseList();
    while (mCandidates.isEmpty() == false)
    {
        removeCandidate(mCandidates.back().Container);
    }
    for (const ExperimentOutputSpec& output : recipe.Outputs)
    {
        int32 targetIndex = 0;
        if (output.HasSavedTarget == true)
        {
            qsizetype existing = mTargets.indexOf(output.Target);
            if (existing < 0)
            {
                existing = mTargets.size();
                mTargets.append(output.Target);
            }
            targetIndex = static_cast<int32>(existing + 1);
        }
        addCandidate(targetIndex);
        CandidateControls& controls = mCandidates.back();
        controls.Mode->setCurrentIndex(output.IsDisplayFrame == true ? DISPLAY_FRAME_INDEX : ACCUMULATE_MODE_INDEX);
        controls.Samples->setValue(static_cast<int32>(output.Samples));
        controls.Bounces->setValue(static_cast<int32>(output.ExpectedBounces));
    }
    mBaselineKind = recipe.BaselineKind;
    mBaselinePath = recipe.BaselineDisplayImagePath;
    mBaselineRowOrNull = nullptr;
    if (recipe.BaselineKind == GraphComparisonBaselineKind::FirstCandidate && recipe.BaselineOutputIndex >= 0 &&
        recipe.BaselineOutputIndex < mCandidates.size())
    {
        mBaselineRowOrNull = mCandidates.at(recipe.BaselineOutputIndex).Container;
    }
    {
        const QSignalBlocker spaceBlocker(mMeasurementSpace);
        mMeasurementSpace->setCurrentIndex(mMeasurementSpace->findData(static_cast<int32>(recipe.MeasurementSpace)));
    }
    mSeedPolicy->setCurrentIndex(mSeedPolicy->findData(static_cast<int32>(recipe.SeedPolicy)));
    const uint64 clampedSeed = recipe.BaseSeed > static_cast<uint64>(std::numeric_limits<int32>::max())
                                   ? static_cast<uint64>(std::numeric_limits<int32>::max())
                                   : (recipe.BaseSeed == 0 ? DEFAULT_EXPERIMENT_SEED : recipe.BaseSeed);
    mBaseSeed->setValue(static_cast<int32>(clampedSeed));
    mRepetitions->setValue(static_cast<int32>(recipe.Repetitions > 0 ? recipe.Repetitions : 1));
    mMetricMae->setChecked(recipe.Metrics.HasMae);
    mMetricRmse->setChecked(recipe.Metrics.HasRmse);
    mMetricMax->setChecked(recipe.Metrics.HasMaxError);
    mMetricBias->setChecked(recipe.Metrics.HasLuminanceBias);
    mMetricRelMse->setChecked(recipe.Metrics.HasRelativeMse);
    mMetricPsnr->setChecked(recipe.Metrics.HasPsnr);
    mMetricVisible->setChecked(recipe.Metrics.HasVisiblyDifferent);
    mMetricTiming->setChecked(recipe.Metrics.HasTiming);
    mToleranceRmse->setValue(recipe.Tolerances.HasMaxRmse == true ? recipe.Tolerances.MaxRmse : -TOLERANCE_STEP);
    mToleranceMax->setValue(recipe.Tolerances.HasMaxAbsoluteError == true ? recipe.Tolerances.MaxAbsoluteError
                                                                          : -TOLERANCE_STEP);
    mBudgetRows->setValue(recipe.Budgets.MaxRows);
    mBudgetSamples->setValue(static_cast<int32>(recipe.Budgets.MaxTotalSamples));
    mBudgetStorage->setValue(static_cast<int32>(recipe.Budgets.MaxStorageMiB));
    SetExperimentMode(true);
    updateConfiguration();
}

ExperimentValidationResult GraphComparisonPanel::ValidateRecipe(const ViewportReferenceSettings& settings,
                                                                const QSize& drawableSize) const
{
    return ValidateAndPlanExperiment(BuildRecipe(settings), drawableSize);
}

void GraphComparisonPanel::RefreshExperimentPreview(const ViewportReferenceSettings& settings,
                                                    const QSize& drawableSize)
{
    if (IsExperimentMode() == false)
    {
        return;
    }
    const ExperimentRecipe recipe = BuildRecipe(settings);
    const ExperimentValidationResult validation = ValidateAndPlanExperiment(recipe, drawableSize);
    const float64 storageMiB =
        static_cast<float64>(validation.EstimatedStorageBytes) / static_cast<float64>(BYTES_PER_MEBIBYTE);
    const QString summary =
        QStringLiteral("%1 rows · %2 poses · %3 total spp · ~%4 MiB · %5 · Metrics: %6")
            .arg(validation.Rows.size())
            .arg(recipe.Poses.size())
            .arg(validation.TotalSamples)
            .arg(storageMiB, 0, 'f', STORAGE_DECIMAL_PLACES)
            .arg(DescribeExperimentSeedPolicy(recipe.SeedPolicy), DescribeExperimentMetrics(recipe.Metrics));
    mBudgetSummary->setText(summary);
    mPreviewHeader->setText(QStringLiteral("%1 · Extent %2 × %3 · %4")
                                .arg(summary)
                                .arg(validation.ResolvedExtent.width())
                                .arg(validation.ResolvedExtent.height())
                                .arg(DescribeExperimentMeasurementUnits(recipe.MeasurementSpace)));

    QStringList messages = validation.Errors;
    messages.append(validation.Warnings);
    mValidationLabel->setText(messages.join(QLatin1Char('\n')));
    mValidationLabel->setVisible(messages.isEmpty() == false);

    mPreviewTable->clear();
    const QString unitLabel = DescribeExperimentMeasurementUnits(recipe.MeasurementSpace);
    for (qsizetype index = 0; index < validation.Rows.size(); ++index)
    {
        const ExperimentPlannedRow& row = validation.Rows.at(index);
        const QString outputLabel = row.IsReferenceBaseline == true
                                        ? QStringLiteral("RT1 reference")
                                        : (row.Output.HasSavedTarget == true ? row.Output.Target.GetLabel()
                                                                             : QStringLiteral("Viewport output"));
        QTreeWidgetItem* item = new QTreeWidgetItem(mPreviewTable);
        item->setText(0, QString::number(index + 1));
        item->setText(1, row.IsBaseline == true ? QStringLiteral("Baseline") : QStringLiteral("Candidate"));
        item->setText(2, outputLabel);
        item->setText(PREVIEW_COLUMN_POSE, row.PoseName);
        item->setText(PREVIEW_COLUMN_SEED,
                      QStringLiteral("%1/%2 · seed %3").arg(row.RepeatIndex + 1).arg(row.RepeatCount).arg(row.Seed));
        item->setText(PREVIEW_COLUMN_SAMPLES, QStringLiteral("%1 spp").arg(row.EffectiveSamples));
        item->setText(PREVIEW_COLUMN_SPACE, unitLabel);
    }
}

bool GraphComparisonPanel::HasFileBaseline() const noexcept
{
    return mBaselineKind == GraphComparisonBaselineKind::DisplayImage;
}

bool GraphComparisonPanel::UsesReferenceBaseline() const noexcept
{
    return mBaselineKind == GraphComparisonBaselineKind::Reference;
}

GraphComparisonBaselineKind GraphComparisonPanel::GetBaselineKind() const noexcept
{
    return mBaselineKind;
}

bool GraphComparisonPanel::UsesPairedCapture(const RenderGraphCaptureTarget* targetOrNull) const
{
    if (IsExperimentMode() == true || mCandidates.size() != 1 || UsesReferenceBaseline() == false ||
        mGraphSamples->value() != 0 || mGraphBounces->value() != 0)
    {
        return false;
    }
    const CandidateControls& candidate = mCandidates.front();
    const int32 index = candidate.Target->currentIndex();
    const bool isSelectedTarget =
        targetOrNull == nullptr ? index == 0 : index > 0 && mTargets.at(index - 1) == *targetOrNull;
    return isSelectedTarget == true && candidate.Mode->currentIndex() == AUTOMATIC_MODE_INDEX &&
           candidate.Samples->value() == 0 && candidate.Bounces->value() == 0;
}

void GraphComparisonPanel::addCandidate(int32 targetIndex)
{
    if (mCandidates.size() >= MAXIMUM_GRAPH_COMPARISON_CANDIDATES)
    {
        return;
    }
    QWidget* row = new QWidget(this);
    QVBoxLayout* rowLayout = new QVBoxLayout(row);
    rowLayout->setContentsMargins(0, 0, 0, 0);
    rowLayout->setSpacing(design::SPACING_SMALL);
    QHBoxLayout* actions = new QHBoxLayout;
    actions->setSpacing(design::SPACING_SMALL);
    QComboBox* target = new QComboBox(row);
    ConfigureChooser(*target, QStringLiteral("Graph output"));
    target->setObjectName(QStringLiteral("graphComparisonTarget"));
    target->addItem(QStringLiteral("Viewport output"));
    for (const RenderGraphCaptureTarget& output : mTargets)
    {
        const QString prefix = mBuiltPackages.contains(target->count()) == true ? QString{} : mFolderPrefix;
        target->addItem(prefix + output.GetLabel());
    }
    target->setCurrentIndex(targetIndex);
    actions->addWidget(target, 1);
    QPushButton* remove = new QPushButton(QStringLiteral("Remove"), row);
    remove->setObjectName(QStringLiteral("graphComparisonRemoveOutput"));
    remove->setAccessibleName(QStringLiteral("Remove graph output"));
    actions->addWidget(remove);
    rowLayout->addLayout(actions);
    QWidget* overrides = new QWidget(row);
    QFormLayout* options = new QFormLayout(overrides);
    options->setContentsMargins(0, 0, 0, 0);
    QComboBox* mode = new QComboBox(overrides);
    mode->addItems({QStringLiteral("Automatic"), QStringLiteral("Accumulate"), QStringLiteral("Display frame")});
    options->addRow(QStringLiteral("Mode"), mode);
    QSpinBox* samples = new QSpinBox(overrides);
    ConfigureOptionalBudget(*samples, MAXIMUM_REFERENCE_SAMPLES, QStringLiteral("Default"));
    options->addRow(QStringLiteral("Samples"), samples);
    QSpinBox* bounces = new QSpinBox(overrides);
    ConfigureOptionalBudget(*bounces, MAXIMUM_REFERENCE_DEPTH, QStringLiteral("Default"));
    options->addRow(QStringLiteral("Bounces"), bounces);
    rowLayout->addWidget(overrides);
    overrides->setVisible(mAdvancedToggle->isChecked());
    connect(mAdvancedToggle, &QPushButton::toggled, overrides, &QWidget::setVisible);
    connect(remove, &QPushButton::clicked, this, [this, row]() { removeCandidate(row); });
    const auto updateMode = [this, target, mode, samples, bounces]() {
        const int32 index = target->currentIndex();
        const bool canUseDisplayFrame = index == 0 || (mTargets.at(index - 1).IsRootConfiguration == true &&
                                                       mTargets.at(index - 1).Output.isEmpty());
        QStandardItemModel* modelOrNull = qobject_cast<QStandardItemModel*>(mode->model());
        if (modelOrNull != nullptr)
        {
            modelOrNull->item(DISPLAY_FRAME_INDEX)->setEnabled(canUseDisplayFrame);
        }
        if (canUseDisplayFrame == false && mode->currentIndex() == DISPLAY_FRAME_INDEX)
        {
            mode->setCurrentIndex(ACCUMULATE_MODE_INDEX);
        }
        const bool isAccumulating = mode->currentIndex() != DISPLAY_FRAME_INDEX;
        samples->setEnabled(isAccumulating);
        bounces->setEnabled(isAccumulating);
    };
    updateMode();
    connect(target, &QComboBox::currentIndexChanged, this, updateMode);
    connect(mode, &QComboBox::currentIndexChanged, this, updateMode);
    // The baseline chooser and caption name each row's output.
    connect(target, &QComboBox::currentIndexChanged, this, &GraphComparisonPanel::updateConfiguration);
    connect(mode, &QComboBox::currentIndexChanged, this, &GraphComparisonPanel::ConfigurationChanged);
    connect(samples, &QSpinBox::valueChanged, this, &GraphComparisonPanel::ConfigurationChanged);
    connect(bounces, &QSpinBox::valueChanged, this, &GraphComparisonPanel::ConfigurationChanged);
    mCandidates.append({row, target, mode, samples, bounces});
    mCandidateLayout->addWidget(row);
    updateConfiguration();
    target->setFocus(Qt::OtherFocusReason);
}

void GraphComparisonPanel::removeCandidate(QWidget* container)
{
    for (qsizetype index = 0; index < mCandidates.size(); ++index)
    {
        if (mCandidates.at(index).Container == container)
        {
            if (mBaselineRowOrNull == container)
            {
                mBaselineRowOrNull = nullptr;
                mBaselineKind = GraphComparisonBaselineKind::Reference;
            }
            mCandidates.removeAt(index);
            mCandidateLayout->removeWidget(container);
            container->hide();
            container->deleteLater();
            break;
        }
    }
    if (mCandidates.isEmpty() == true)
    {
        mBaselinePath.clear();
        mBaselineKind = GraphComparisonBaselineKind::Reference;
        mGraphSamples->setValue(0);
        mGraphBounces->setValue(0);
        mAdvancedToggle->setChecked(false);
        mExperimentToggle->setChecked(false);
    }
    updateConfiguration();
    if (IsConfigured() == true)
    {
        mCandidates.back().Target->setFocus(Qt::OtherFocusReason);
    }
}

void GraphComparisonPanel::selectBaseline(int32 index)
{
    const GraphComparisonBaselineKind kind =
        static_cast<GraphComparisonBaselineKind>(mBaseline->itemData(index, BASELINE_KIND_ROLE).toInt());
    if (kind == GraphComparisonBaselineKind::DisplayImage)
    {
        chooseBaselineFile();
        return;
    }
    mBaselineKind = kind;
    mBaselineRowOrNull = nullptr;
    if (kind == GraphComparisonBaselineKind::FirstCandidate)
    {
        const qsizetype row = mBaseline->itemData(index, BASELINE_ROW_ROLE).toLongLong();
        mBaselineRowOrNull = mCandidates.at(row).Container;
    }
    updateConfiguration();
}

void GraphComparisonPanel::chooseBaselineFile()
{
    const QString path = QFileDialog::getOpenFileName(this,
                                                      QStringLiteral("Choose display baseline"),
                                                      mBaselinePath,
                                                      QStringLiteral("Display images (*.png *.jpg *.jpeg *.webp)"));
    if (path.isEmpty() == false)
    {
        mBaselinePath = path;
        mBaselineKind = GraphComparisonBaselineKind::DisplayImage;
        mBaselineRowOrNull = nullptr;
    }
    updateConfiguration();
}

void GraphComparisonPanel::updatePoseList()
{
    mPoseList->clear();
    for (qsizetype index = 0; index < mPoses.size(); ++index)
    {
        const ExperimentCameraPose& pose = mPoses.at(index);
        mPoseList->addItem(QStringLiteral("%1. %2 (eye %3, %4, %5)")
                               .arg(index + 1)
                               .arg(pose.Name)
                               .arg(pose.View.EyeWorld.X, 0, 'f', 1)
                               .arg(pose.View.EyeWorld.Y, 0, 'f', 1)
                               .arg(pose.View.EyeWorld.Z, 0, 'f', 1));
    }
    mRemovePose->setEnabled(mPoses.isEmpty() == false);
}

void GraphComparisonPanel::syncMetricDefaultsForSpace()
{
    const ExperimentMeasurementSpace space =
        static_cast<ExperimentMeasurementSpace>(mMeasurementSpace->currentData().toInt());
    const QSignalBlocker relBlocker(mMetricRelMse);
    const QSignalBlocker psnrBlocker(mMetricPsnr);
    if (space == ExperimentMeasurementSpace::LinearRadiance)
    {
        mMetricRelMse->setChecked(true);
        mMetricPsnr->setChecked(false);
    }
    else if (space == ExperimentMeasurementSpace::DisplaySrgb)
    {
        mMetricRelMse->setChecked(false);
        mMetricPsnr->setChecked(true);
    }
}

void GraphComparisonPanel::saveRecipeWithDialog()
{
    const QString path = QFileDialog::getSaveFileName(this,
                                                      QStringLiteral("Save experiment recipe"),
                                                      QStringLiteral("experiment.luexperiment.json"),
                                                      QStringLiteral("Ludus experiment recipes (*.luexperiment.json)"));
    if (path.isEmpty() == true)
    {
        return;
    }
    QString error;
    if (SaveExperimentRecipeFile(path, BuildRecipe({}), error) == false)
    {
        QMessageBox::warning(this, QStringLiteral("Could not save experiment recipe"), error);
    }
}

void GraphComparisonPanel::loadRecipeWithDialog()
{
    const QString path = QFileDialog::getOpenFileName(this,
                                                      QStringLiteral("Load experiment recipe"),
                                                      {},
                                                      QStringLiteral("Ludus experiment recipes (*.luexperiment.json)"));
    if (path.isEmpty() == true)
    {
        return;
    }
    ExperimentRecipe loaded;
    QString error;
    if (LoadExperimentRecipeFile(path, loaded, error) == false)
    {
        QMessageBox::warning(this, QStringLiteral("Could not load experiment recipe"), error);
        return;
    }
    ApplyRecipe(loaded);
}

void GraphComparisonPanel::openSavedExperimentWithDialog()
{
    SavedGraphComparisonView* viewOrNull = OpenSavedGraphComparison(*this, {}, true);
    if (viewOrNull != nullptr)
    {
        connect(viewOrNull,
                &SavedGraphComparisonView::RepeatRowRequested,
                this,
                &GraphComparisonPanel::RepeatRowActivated);
    }
}

void GraphComparisonPanel::updateBaselineChoices()
{
    const QSignalBlocker blocker(mBaseline);
    mBaseline->clear();
    const auto addChoice = [this](const QString& text, GraphComparisonBaselineKind kind, qsizetype row) {
        mBaseline->addItem(text);
        const int32 index = mBaseline->count() - 1;
        mBaseline->setItemData(index, static_cast<int32>(kind), BASELINE_KIND_ROLE);
        mBaseline->setItemData(index, static_cast<qlonglong>(row), BASELINE_ROW_ROLE);
    };
    addChoice(QStringLiteral("RT1 reference"), GraphComparisonBaselineKind::Reference, 0);
    int32 selected = 0;
    for (qsizetype row = 0; row < mCandidates.size(); ++row)
    {
        addChoice(QStringLiteral("Graph output %1").arg(row + 1), GraphComparisonBaselineKind::FirstCandidate, row);
        mBaseline->setItemData(mBaseline->count() - 1, mCandidates.at(row).Target->currentText(), Qt::ToolTipRole);
        if (mBaselineKind == GraphComparisonBaselineKind::FirstCandidate &&
            mCandidates.at(row).Container == mBaselineRowOrNull)
        {
            selected = mBaseline->count() - 1;
        }
    }
    addChoice(QStringLiteral("None"), GraphComparisonBaselineKind::None, 0);
    if (mBaselineKind == GraphComparisonBaselineKind::None)
    {
        selected = mBaseline->count() - 1;
    }
    addChoice(QStringLiteral("Choose display image…"), GraphComparisonBaselineKind::DisplayImage, 0);
    if (mBaselineKind == GraphComparisonBaselineKind::DisplayImage)
    {
        selected = mBaseline->count() - 1;
    }
    mBaseline->setCurrentIndex(selected);
}

void GraphComparisonPanel::updateConfiguration()
{
    const bool isConfigured = IsConfigured();
    if (mBaselineKind == GraphComparisonBaselineKind::FirstCandidate)
    {
        bool hasRow = false;
        for (const CandidateControls& candidate : mCandidates)
        {
            hasRow = hasRow == true || candidate.Container == mBaselineRowOrNull;
        }
        if (hasRow == false)
        {
            mBaselineKind = GraphComparisonBaselineKind::Reference;
            mBaselineRowOrNull = nullptr;
        }
    }
    bool hasBuiltPackage = false;
    for (const CandidateControls& row : mCandidates)
    {
        hasBuiltPackage = hasBuiltPackage == true || mBuiltPackages.contains(row.Target->currentIndex()) == true;
        QStandardItemModel* modelOrNull = qobject_cast<QStandardItemModel*>(row.Target->model());
        if (modelOrNull != nullptr)
        {
            for (QMap<int32, QString>::const_iterator package = mBuiltPackages.cbegin();
                 package != mBuiltPackages.cend();
                 ++package)
            {
                modelOrNull->item(package.key())->setEnabled(IsExperimentMode() == false);
            }
        }
    }
    mExperimentToggle->setEnabled(hasBuiltPackage == false);
    mExperimentToggle->setToolTip(
        hasBuiltPackage == true ? QStringLiteral("Remove Last build rows to use a single-graph experiment recipe.")
                                : QString{});
    setVisible(isConfigured);
    updateBaselineChoices();
    QString caption;
    QString captionToolTip;
    switch (mBaselineKind)
    {
        case GraphComparisonBaselineKind::Reference:
            break;
        case GraphComparisonBaselineKind::DisplayImage:
            caption = QFileInfo(mBaselinePath).fileName();
            captionToolTip = mBaselinePath;
            break;
        case GraphComparisonBaselineKind::FirstCandidate:
            for (const CandidateControls& candidate : mCandidates)
            {
                if (candidate.Container == mBaselineRowOrNull)
                {
                    caption = QStringLiteral("%1 renders first; the other outputs are measured against it.")
                                  .arg(candidate.Target->currentText());
                }
            }
            break;
        case GraphComparisonBaselineKind::None:
            caption = QStringLiteral("Outputs render side by side without differences or metrics.");
            break;
    }
    mBaselineName->setText(caption);
    mBaselineName->setToolTip(captionToolTip);
    mBaselineName->setVisible(caption.isEmpty() == false);
    mGraphSamples->setSpecialValueText(mBaselineKind == GraphComparisonBaselineKind::DisplayImage
                                           ? QStringLiteral("%1 spp").arg(DEFAULT_DISPLAY_COMPARISON_SAMPLES)
                                           : (mBaselineKind == GraphComparisonBaselineKind::Reference
                                                  ? QStringLiteral("Match RT1")
                                                  : QStringLiteral("Match Samples")));
    const qsizetype poseCount = IsExperimentMode() == true ? (mPoses.isEmpty() == false ? mPoses.size() : 1) : 1;
    const qsizetype repeatCount = IsExperimentMode() == true ? mRepetitions->value() : 1;
    const qsizetype perPose = mCandidates.size() + (UsesReferenceBaseline() == true ? 1 : 0);
    const qsizetype count = perPose * poseCount * repeatCount;
    mCount->setText(count == 1 ? QStringLiteral("Renders 1 image") : QStringLiteral("Renders %1 images").arg(count));
    mAdd->setEnabled(mCandidates.size() < MAXIMUM_GRAPH_COMPARISON_CANDIDATES);
    Q_EMIT ConfigurationChanged();
}

QVector<qsizetype> GraphComparisonPanel::getRunOrder() const
{
    QVector<qsizetype> order;
    for (qsizetype row = 0; row < mCandidates.size(); ++row)
    {
        if (mBaselineKind == GraphComparisonBaselineKind::FirstCandidate &&
            mCandidates.at(row).Container == mBaselineRowOrNull)
        {
            order.prepend(row);
        }
        else
        {
            order.append(row);
        }
    }
    return order;
}

QVector<GraphComparisonCandidate> GraphComparisonPanel::readCandidates(const RenderGraphPreview* graphOrNull,
                                                                       uint32 defaultSamples) const
{
    QVector<GraphComparisonCandidate> candidates;
    for (const qsizetype row : getRunOrder())
    {
        const CandidateControls& controls = mCandidates.at(row);
        const int32 index = controls.Target->currentIndex();
        const int32 mode = controls.Mode->currentIndex();
        GraphComparisonCandidate candidate;
        candidate.HasSavedTarget = index > 0;
        if (candidate.HasSavedTarget == true)
        {
            candidate.Target = mTargets.at(index - 1);
            candidate.BuiltPackage = mBuiltPackages.value(index);
            if (candidate.BuiltPackage.isEmpty() == true)
            {
                candidate.LabelPrefix = mFolderPrefix;
            }
            candidate.IsAutomatic = mode == AUTOMATIC_MODE_INDEX;
        }
        candidate.IsDisplayFrame =
            mode == DISPLAY_FRAME_INDEX || (mode == AUTOMATIC_MODE_INDEX && index == 0 && graphOrNull != nullptr &&
                                            FindViewportGraphCaptureProblem(*graphOrNull).isEmpty() == false);
        if (candidate.IsDisplayFrame == false)
        {
            const int32 samples = controls.Samples->value() > 0 ? controls.Samples->value() : mGraphSamples->value();
            const int32 bounces = controls.Bounces->value() > 0 ? controls.Bounces->value() : mGraphBounces->value();
            candidate.Samples = samples > 0 ? static_cast<uint32>(samples) : defaultSamples;
            candidate.ExpectedBounces = static_cast<uint32>(bounces);
        }
        candidates.append(candidate);
    }
    return candidates;
}

void GraphComparisonPanel::beginResultDisplay(const QStringList& rowLabels,
                                              GraphComparisonBaselineKind baselineKind,
                                              const QString& baselineLabel,
                                              const QImage& initialBaseline)
{
    mDisplayedResults = 0;
    mResult->clear();
    mResultImages.clear();
    for (const QString& label : rowLabels)
    {
        mResult->addItem(QStringLiteral("%1 · Queued").arg(label), label);
    }
    mBaselineTitle->setText(QStringLiteral("Baseline · %1").arg(baselineLabel));
    mBaselineColumn->setVisible(baselineKind != GraphComparisonBaselineKind::None);
    mResultTabs->setTabEnabled(DIFFERENCE_TAB, baselineKind != GraphComparisonBaselineKind::None);
    mResultTabs->setTabVisible(GRID_TAB, true);
    mResultChooser->setVisible(mResult->count() > 1);
    mDetails->clear();
    mDetails->hide();
    // Several outputs open on the grid so every result is visible at once.
    mResultTabs->setCurrentIndex(mResult->count() > 1 ? GRID_TAB : SIDE_BY_SIDE_TAB);
    mBaselineView->SetImage(initialBaseline);
    mCandidateView->SetImage({});
    mDifferenceView->SetImage({});
    updateGrid();
    mTimer.start();
}

bool GraphComparisonPanel::Start(RenderPreview& inoutPreview,
                                 RendererWorkspace& inoutWorkspace,
                                 const ViewportReferenceSettings& settings,
                                 QString& outError)
{
    if (IsExperimentMode() == true)
    {
        const ExperimentRecipe recipe = BuildRecipe(settings);
        UniquePtr<QTemporaryDir> directory;
        directory.Reset(new (std::nothrow)
                            QTemporaryDir(QDir::temp().filePath(QStringLiteral("ludus-experiment-XXXXXX"))));
        if (directory.Get() == nullptr || directory->isValid() == false)
        {
            outError = QStringLiteral("Could not prepare temporary experiment storage. Free disk space and retry.");
            return false;
        }
        if (mExperimentRun.Start(inoutPreview, inoutWorkspace, recipe, directory->path(), outError, mWorldPath) ==
            false)
        {
            return false;
        }
        mIsUsingExperimentRun = true;
        mResultsDirectory = Move(directory);
        QStringList labels;
        QString baselineLabel = QStringLiteral("RT1 reference");
        for (const ExperimentPlannedRow& row : mExperimentRun.GetPlannedRows())
        {
            QString label = QStringLiteral("%1 · %2").arg(
                row.PoseName,
                row.IsReferenceBaseline == true ? QStringLiteral("RT1 reference") : row.Output.Target.GetLabel());
            if (row.IsBaseline == true)
            {
                if (row.IsReferenceBaseline == false)
                {
                    baselineLabel = row.Output.Target.GetLabel();
                }
                label += QStringLiteral(" · Baseline");
            }
            labels.append(label);
        }
        if (recipe.BaselineKind == GraphComparisonBaselineKind::DisplayImage)
        {
            baselineLabel = QFileInfo(recipe.BaselineDisplayImagePath).fileName();
        }
        beginResultDisplay(labels, recipe.BaselineKind, baselineLabel, {});
        return true;
    }

    GraphComparisonBaseline baseline;
    baseline.Kind = mBaselineKind;
    if (HasFileBaseline() == true)
    {
        baseline.DisplayImage = ReadDisplayBaseline(mBaselinePath, outError);
        if (baseline.DisplayImage.isNull() == true)
        {
            return false;
        }
        baseline.Source = mBaselinePath;
    }
    UniquePtr<QTemporaryDir> directory;
    directory.Reset(new (std::nothrow) QTemporaryDir(QDir::temp().filePath(QStringLiteral("ludus-comparison-XXXXXX"))));
    if (directory.Get() == nullptr || directory->isValid() == false)
    {
        outError =
            QStringLiteral("Could not prepare temporary comparison storage. Free space on the system disk and retry.");
        return false;
    }
    // RT1, graph-output and absent baselines use the window's Samples; a display image has no sample count.
    const uint32 defaultSamples = HasFileBaseline() == true ? DEFAULT_DISPLAY_COMPARISON_SAMPLES : settings.Samples;
    const QVector<GraphComparisonCandidate> candidates =
        readCandidates(inoutWorkspace.GetPreviewOrNull(), defaultSamples);
    if (mRun.Start(inoutPreview, inoutWorkspace, settings, candidates, baseline, directory->path(), outError) == false)
    {
        return false;
    }
    mIsUsingExperimentRun = false;
    mResultsDirectory = Move(directory);
    QStringList labels;
    QString baselineLabel;
    for (const qsizetype row : getRunOrder())
    {
        QString label = mCandidates.at(row).Target->currentText();
        if (mBaselineKind == GraphComparisonBaselineKind::FirstCandidate && labels.isEmpty() == true)
        {
            baselineLabel = label;
            label = QStringLiteral("%1 · Baseline").arg(label);
        }
        labels.append(label);
    }
    switch (mBaselineKind)
    {
        case GraphComparisonBaselineKind::Reference:
            baselineLabel = QStringLiteral("RT1 reference");
            break;
        case GraphComparisonBaselineKind::DisplayImage:
            baselineLabel = QFileInfo(mBaselinePath).fileName();
            break;
        case GraphComparisonBaselineKind::FirstCandidate:
        case GraphComparisonBaselineKind::None:
            break;
    }
    beginResultDisplay(labels, mBaselineKind, baselineLabel, baseline.DisplayImage);
    return true;
}

bool GraphComparisonPanel::StartRepeatRow(RenderPreview& inoutPreview,
                                          RendererWorkspace& inoutWorkspace,
                                          const QString& parentManifestPath,
                                          const QString& rowId,
                                          QString& outError)
{
    UniquePtr<QTemporaryDir> directory;
    directory.Reset(new (std::nothrow)
                        QTemporaryDir(QDir::temp().filePath(QStringLiteral("ludus-experiment-repeat-XXXXXX"))));
    if (directory.Get() == nullptr || directory->isValid() == false)
    {
        outError =
            QStringLiteral("Could not prepare temporary storage for the repeated row. Free disk space and retry.");
        return false;
    }
    if (mExperimentRun.StartRepeatRow(inoutPreview,
                                      inoutWorkspace,
                                      parentManifestPath,
                                      rowId,
                                      directory->path(),
                                      outError,
                                      mWorldPath) == false)
    {
        return false;
    }
    mIsUsingExperimentRun = true;
    mResultsDirectory = Move(directory);
    QStringList labels;
    for (const ExperimentPlannedRow& row : mExperimentRun.GetPlannedRows())
    {
        labels.append(
            QStringLiteral("Repeat · %1 · %2")
                .arg(row.PoseName,
                     row.IsReferenceBaseline == true ? QStringLiteral("RT1 reference") : row.Output.Target.GetLabel()));
    }
    beginResultDisplay(labels, mExperimentRun.GetBaselineKind(), QStringLiteral("Parent baseline"), {});
    return true;
}

void GraphComparisonPanel::Stop()
{
    if (IsRunning() == true)
    {
        if (mIsUsingExperimentRun == true)
        {
            mExperimentRun.Stop();
        }
        else
        {
            mRun.Stop();
        }
        refresh();
    }
}

bool GraphComparisonPanel::IsRunning() const noexcept
{
    return mIsUsingExperimentRun == true ? mExperimentRun.IsRunning() : mRun.IsRunning();
}

const QString& GraphComparisonPanel::GetStatus() const noexcept
{
    return mIsUsingExperimentRun == true ? mExperimentRun.GetStatus() : mRun.GetStatus();
}

bool GraphComparisonPanel::CanSave() const
{
    return mResultsDirectory.Get() != nullptr && IsRunning() == false && hasWrittenActiveManifest() == true;
}

bool GraphComparisonPanel::Save(const QString& parentDirectory, QString& outDirectory, QString& outError) const
{
    if (CanSave() == false)
    {
        outError = QStringLiteral("Finish or stop a comparison before saving its results.");
        return false;
    }
    const QString prefix = mIsUsingExperimentRun == true ? QStringLiteral("render-experiment-XXXXXX")
                                                         : QStringLiteral("render-comparison-XXXXXX");
    QTemporaryDir destination(QDir(parentDirectory).filePath(prefix));
    if (destination.isValid() == false)
    {
        outError = QStringLiteral("Could not create a results folder: %1. Choose a writable location.")
                       .arg(destination.errorString());
        return false;
    }
    const QDir source(mResultsDirectory->path());
    const QDir target(destination.path());
    for (const QString& name : source.entryList(QDir::Files))
    {
        if (QFile::copy(source.filePath(name), target.filePath(name)) == false)
        {
            outError = QStringLiteral("Could not save %1. Choose a results folder with enough free space.").arg(name);
            return false;
        }
    }
    destination.setAutoRemove(false);
    outDirectory = destination.path();
    return true;
}

const QString& GraphComparisonPanel::GetActiveRunDirectory() const noexcept
{
    return activeDirectory();
}

void GraphComparisonPanel::SetPairedImages(const QImage& baseline, const QImage& graph, const QImage& difference)
{
    mResultChooser->hide();
    mDetails->clear();
    mDetails->hide();
    mBaselineTitle->setText(QStringLiteral("Baseline · RT1 reference"));
    mBaselineColumn->show();
    mResultTabs->setTabEnabled(DIFFERENCE_TAB, true);
    mResultTabs->setTabVisible(GRID_TAB, false);
    if (mResultTabs->currentIndex() == GRID_TAB)
    {
        mResultTabs->setCurrentIndex(SIDE_BY_SIDE_TAB);
    }
    mBaselineView->SetImage(baseline);
    mCandidateView->SetImage(graph);
    mDifferenceView->SetImage(difference);
}

QWidget* GraphComparisonPanel::GetResultView() const noexcept
{
    return mResultView;
}

const QJsonArray& GraphComparisonPanel::activeResults() const noexcept
{
    return mIsUsingExperimentRun == true ? mExperimentRun.GetResults() : mRun.GetResults();
}

const QString& GraphComparisonPanel::activeDirectory() const noexcept
{
    return mIsUsingExperimentRun == true ? mExperimentRun.GetDirectory() : mRun.GetDirectory();
}

GraphComparisonBaselineKind GraphComparisonPanel::activeBaselineKind() const noexcept
{
    return mIsUsingExperimentRun == true ? mExperimentRun.GetBaselineKind() : mRun.GetBaselineKind();
}

bool GraphComparisonPanel::hasWrittenActiveManifest() const noexcept
{
    return mIsUsingExperimentRun == true ? mExperimentRun.HasWrittenManifest() : mRun.HasWrittenManifest();
}

void GraphComparisonPanel::refresh()
{
    const QJsonArray& results = activeResults();
    const QDir directory(activeDirectory());
    bool hasChanged = false;
    if (mBaselineView->GetImage().isNull() == true && activeBaselineKind() != GraphComparisonBaselineKind::None &&
        (activeBaselineKind() != GraphComparisonBaselineKind::FirstCandidate || results.isEmpty() == false))
    {
        mBaselineView->SetImage(QImage(directory.filePath(QStringLiteral("baseline.png"))));
        hasChanged = mBaselineView->GetImage().isNull() == false;
    }
    while (mDisplayedResults < results.size())
    {
        const int32 index = static_cast<int32>(mDisplayedResults++);
        const QJsonObject result = results.at(index).toObject();
        QString label = result.value(QStringLiteral("label")).toString();
        const QString poseName = result.value(QStringLiteral("poseName")).toString();
        if (poseName.isEmpty() == false)
        {
            label = QStringLiteral("%1 · %2").arg(poseName, label);
        }
        if (result.value(QStringLiteral("isBaseline")).toBool() == true)
        {
            label = QStringLiteral("%1 · Baseline").arg(label);
        }
        if (index < mResult->count())
        {
            mResult->setItemText(
                index,
                QStringLiteral("%1 · %2").arg(label, result.value(QStringLiteral("state")).toString()));
        }
        const QString image = result.value(QStringLiteral("image")).toString();
        mResultImages.append(image.isEmpty() == true ? QImage{} : QImage(directory.filePath(image)));
        hasChanged = true;
        if (index == mResult->currentIndex())
        {
            showSelection();
        }
    }
    const bool isFinished = IsRunning() == false;
    if (isFinished == true)
    {
        mTimer.stop();
        for (int32 index = static_cast<int32>(mDisplayedResults); index < mResult->count(); ++index)
        {
            mResult->setItemText(index, QStringLiteral("%1 · Skipped").arg(mResult->itemData(index).toString()));
        }
        if (mResult->currentIndex() >= mDisplayedResults)
        {
            showSelection();
        }
        hasChanged = true;
    }
    if (hasChanged == true)
    {
        updateGrid();
    }
    Q_EMIT RunChanged();
    if (isFinished == true)
    {
        Q_EMIT Finished();
    }
}

void GraphComparisonPanel::showSelection()
{
    const int32 index = mResult->currentIndex();
    const QJsonArray& results = activeResults();
    if (index < 0 || index >= results.size())
    {
        mCandidateView->SetImage({});
        mDifferenceView->SetImage({});
        mDetails->setText(mResult->currentText());
        mDetails->setVisible(index >= 0 && mResultTabs->currentIndex() != GRID_TAB &&
                             mResultTabs->currentIndex() != PREVIEW_TAB);
        return;
    }
    const QDir directory(activeDirectory());
    const QJsonObject result = results.at(index).toObject();
    const QString difference = result.value(QStringLiteral("difference")).toString();
    mCandidateView->SetImage(index < mResultImages.size() ? mResultImages.at(index) : QImage{});
    mDifferenceView->SetImage(difference.isEmpty() == true ? QImage{} : QImage(directory.filePath(difference)));
    QStringList detail;
    for (const QString& field : {QStringLiteral("summary"),
                                 QStringLiteral("message"),
                                 QStringLiteral("exportError"),
                                 QStringLiteral("comparisonError"),
                                 QStringLiteral("differenceError")})
    {
        const QString message = result.value(field).toString();
        if (message.isEmpty() == false)
        {
            detail.append(message);
        }
    }
    mDetails->setText(detail.join(QLatin1Char('\n')));
    mDetails->setVisible(detail.isEmpty() == false && mResultTabs->currentIndex() != GRID_TAB &&
                         mResultTabs->currentIndex() != PREVIEW_TAB);
}

void GraphComparisonPanel::updateGrid()
{
    while (QLayoutItem* itemOrNull = mGridLayout->takeAt(0))
    {
        delete itemOrNull->widget();
        delete itemOrNull;
    }
    const QJsonArray& results = activeResults();
    const auto addTile = [this](const QString& title, const QImage& image, const QString& caption, int32 row) {
        QFrame* tile = new QFrame(mGrid);
        tile->setObjectName(QStringLiteral("graphComparisonTile"));
        tile->setFrameShape(QFrame::StyledPanel);
        QVBoxLayout* tileLayout = new QVBoxLayout(tile);
        tileLayout->setContentsMargins(design::SPACING_SMALL,
                                       design::SPACING_SMALL,
                                       design::SPACING_SMALL,
                                       design::SPACING_SMALL);
        tileLayout->setSpacing(design::SPACING_SMALL);
        QLabel* heading = new QLabel(title, tile);
        ConfigureCaption(*heading);
        tileLayout->addWidget(heading);
        CapturedImageView* view =
            new CapturedImageView(row < 0 ? QStringLiteral("baseline") : QStringLiteral("graph-%1").arg(row + 1), tile);
        view->setObjectName(QStringLiteral("graphComparisonTileImage"));
        view->setAccessibleName(title);
        view->SetImage(image);
        connect(view, &CapturedImageView::SaveReported, this, &GraphComparisonPanel::ImageSaveReported);
        tileLayout->addWidget(view, 1);
        if (caption.isEmpty() == false)
        {
            QLabel* summary = new QLabel(caption, tile);
            summary->setObjectName(QStringLiteral("graphComparisonTileSummary"));
            ConfigureCaption(*summary);
            summary->setProperty("visualRole", QStringLiteral("secondary"));
            tileLayout->addWidget(summary);
        }
        if (row >= 0)
        {
            QPushButton* inspect = new QPushButton(QStringLiteral("Side by side"), tile);
            inspect->setObjectName(QStringLiteral("graphComparisonTileInspect"));
            inspect->setProperty("visualRole", QStringLiteral("ghost"));
            inspect->setAccessibleName(QStringLiteral("Show %1 side by side").arg(title));
            connect(inspect, &QPushButton::clicked, this, [this, row]() {
                mResult->setCurrentIndex(row);
                mResultTabs->setCurrentIndex(SIDE_BY_SIDE_TAB);
            });
            tileLayout->addWidget(inspect, 0, Qt::AlignLeft);
        }
        return tile;
    };
    QVector<QWidget*> tiles;
    const GraphComparisonBaselineKind kind = activeBaselineKind();
    if (mIsUsingExperimentRun == false &&
        (kind == GraphComparisonBaselineKind::Reference || kind == GraphComparisonBaselineKind::DisplayImage))
    {
        tiles.append(addTile(mBaselineTitle->text(), mBaselineView->GetImage(), {}, -1));
    }
    for (int32 row = 0; row < mResult->count(); ++row)
    {
        QString caption;
        if (row < results.size())
        {
            const QJsonObject result = results.at(row).toObject();
            for (const QString& field : {QStringLiteral("summary"),
                                         QStringLiteral("message"),
                                         QStringLiteral("exportError"),
                                         QStringLiteral("comparisonError")})
            {
                const QString message = result.value(field).toString();
                if (caption.isEmpty() == true && message.isEmpty() == false)
                {
                    caption = message;
                }
            }
        }
        tiles.append(addTile(mResult->itemText(row),
                             row < mResultImages.size() ? mResultImages.at(row) : QImage{},
                             caption,
                             row));
    }
    // The smallest square grid that holds every tile.
    qsizetype columns = 1;
    while (columns * columns < tiles.size())
    {
        ++columns;
    }
    for (qsizetype index = 0; index < tiles.size(); ++index)
    {
        mGridLayout->addWidget(tiles.at(index),
                               static_cast<int32>(index / columns),
                               static_cast<int32>(index % columns));
    }
}
} // namespace ludus::editor
