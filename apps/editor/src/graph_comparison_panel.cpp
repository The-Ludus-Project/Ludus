#include "internal/graph_comparison_panel.h"

#include "design_tokens.h"
#include "internal/captured_image_view.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_preview.h"
#include "internal/renderer_workspace.h"

#include <new>

#include <QColorSpace>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QSizePolicy>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStringList>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace foundation;
constexpr int32 AUTOMATIC_MODE_INDEX = 0;
constexpr int32 ACCUMULATE_MODE_INDEX = 1;
constexpr int32 DISPLAY_FRAME_INDEX = 2;
constexpr int32 RT1_BASELINE_INDEX = 0;
constexpr int32 FILE_BASELINE_INDEX = 1;
constexpr int32 SERVICE_INTERVAL_MILLISECONDS = 16;
constexpr uint32 DEFAULT_DISPLAY_COMPARISON_SAMPLES = 16;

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
} // namespace

GraphComparisonPanel::GraphComparisonPanel(QWidget& inoutParent)
    : QWidget(&inoutParent), mCandidateLayout(new QVBoxLayout),
      mAdd(new QPushButton(QStringLiteral("Add graph output"), this)), mBaseline(new QComboBox(this)),
      mBaselineName(new QLabel(this)), mCount(new QLabel(this)), mGraphSamples(new QSpinBox(this)),
      mGraphBounces(new QSpinBox(this)), mAdvancedToggle(new QPushButton(QStringLiteral("Graph settings"), this)),
      mAdvanced(new QWidget(this)), mResultView(new QWidget(&inoutParent)), mResult(new QComboBox(mResultView)),
      mResultTabs(new QTabWidget(mResultView)), mDetails(new QLabel(mResultView)),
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
    mBaseline->addItems({QStringLiteral("RT1 reference"), QStringLiteral("Choose display image…")});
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
    connect(mAdvancedToggle, &QPushButton::toggled, mAdvanced, &QWidget::setVisible);
    connect(mGraphSamples, &QSpinBox::valueChanged, this, &GraphComparisonPanel::ConfigurationChanged);
    connect(mGraphBounces, &QSpinBox::valueChanged, this, &GraphComparisonPanel::ConfigurationChanged);
    connect(mAdd, &QPushButton::clicked, this, [this]() {
        for (int32 index = 0; index <= mTargets.size(); ++index)
        {
            bool isUsed = false;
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
    connect(mBaseline, &QComboBox::activated, this, [this](int32 index) {
        if (index == FILE_BASELINE_INDEX)
        {
            selectBaseline();
            return;
        }
        mBaselinePath.clear();
        updateConfiguration();
    });

    mResultView->setObjectName(QStringLiteral("graphComparisonResults"));
    ConfigureChooser(*mResult, QStringLiteral("Graph result"));
    mResult->setObjectName(QStringLiteral("graphComparisonResult"));
    mResult->hide();
    QVBoxLayout* results = new QVBoxLayout(mResultView);
    results->setContentsMargins(0, 0, 0, 0);
    results->addWidget(mResult, 0, Qt::AlignLeft);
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
    mDifferenceView->setToolTip(QStringLiteral("Red: the graph is brighter. Blue: the graph is darker."));
    for (CapturedImageView* view : {mBaselineView, mCandidateView, mDifferenceView})
    {
        connect(view, &CapturedImageView::SaveReported, this, &GraphComparisonPanel::ImageSaveReported);
    }
    QVBoxLayout* baselineColumn = new QVBoxLayout;
    baselineColumn->addWidget(new QLabel(QStringLiteral("Baseline"), pair));
    baselineColumn->addWidget(mBaselineView, 1);
    images->addLayout(baselineColumn, 1);
    QVBoxLayout* outputColumn = new QVBoxLayout;
    outputColumn->addWidget(new QLabel(QStringLiteral("Graph output"), pair));
    outputColumn->addWidget(mCandidateView, 1);
    images->addLayout(outputColumn, 1);
    mResultTabs->addTab(pair, QStringLiteral("Side by side"));
    mResultTabs->addTab(mDifferenceView, QStringLiteral("Difference"));
    connect(mResult, &QComboBox::currentIndexChanged, this, &GraphComparisonPanel::showSelection);
    mTimer.setInterval(SERVICE_INTERVAL_MILLISECONDS);
    connect(&mTimer, &QTimer::timeout, this, [this]() {
        mRun.Service();
        refresh();
    });
}

GraphComparisonPanel::~GraphComparisonPanel()
{
    mRun.Stop();
}

void GraphComparisonPanel::Expand(RendererWorkspace& inoutWorkspace,
                                  const RenderGraphCaptureTarget* initialTargetOrNull)
{
    if (IsConfigured() == true)
    {
        return;
    }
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
    addCandidate(targetIndex);
}

bool GraphComparisonPanel::IsConfigured() const noexcept
{
    return mCandidates.isEmpty() == false;
}

bool GraphComparisonPanel::HasFileBaseline() const noexcept
{
    return mBaselinePath.isEmpty() == false;
}

bool GraphComparisonPanel::UsesPairedCapture(const RenderGraphCaptureTarget* targetOrNull) const
{
    if (mCandidates.size() != 1 || HasFileBaseline() == true || mGraphSamples->value() != 0 ||
        mGraphBounces->value() != 0)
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
        target->addItem(output.GetLabel());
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
    connect(target, &QComboBox::currentIndexChanged, this, &GraphComparisonPanel::ConfigurationChanged);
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
        mGraphSamples->setValue(0);
        mGraphBounces->setValue(0);
        mAdvancedToggle->setChecked(false);
    }
    updateConfiguration();
    if (IsConfigured() == true)
    {
        mCandidates.back().Target->setFocus(Qt::OtherFocusReason);
    }
}

void GraphComparisonPanel::selectBaseline()
{
    const QString path = QFileDialog::getOpenFileName(this,
                                                      QStringLiteral("Choose display baseline"),
                                                      mBaselinePath,
                                                      QStringLiteral("Display images (*.png *.jpg *.jpeg *.webp)"));
    if (path.isEmpty() == false)
    {
        mBaselinePath = path;
    }
    updateConfiguration();
}

void GraphComparisonPanel::updateConfiguration()
{
    const bool isConfigured = IsConfigured();
    const bool hasFileBaseline = HasFileBaseline();
    setVisible(isConfigured);
    mBaseline->setCurrentIndex(hasFileBaseline == true ? FILE_BASELINE_INDEX : RT1_BASELINE_INDEX);
    mBaselineName->setText(QFileInfo(mBaselinePath).fileName());
    mBaselineName->setToolTip(mBaselinePath);
    mBaselineName->setVisible(hasFileBaseline);
    mGraphSamples->setSpecialValueText(hasFileBaseline == true
                                           ? QStringLiteral("%1 spp").arg(DEFAULT_DISPLAY_COMPARISON_SAMPLES)
                                           : QStringLiteral("Match RT1"));
    const qsizetype count = mCandidates.size() + (hasFileBaseline == true ? 0 : 1);
    mCount->setText(count == 1 ? QStringLiteral("Renders 1 image") : QStringLiteral("Renders %1 images").arg(count));
    mAdd->setEnabled(mCandidates.size() < MAXIMUM_GRAPH_COMPARISON_CANDIDATES);
    Q_EMIT ConfigurationChanged();
}

QVector<GraphComparisonCandidate> GraphComparisonPanel::readCandidates(const RenderGraphPreview* graphOrNull,
                                                                       uint32 defaultSamples) const
{
    QVector<GraphComparisonCandidate> candidates;
    for (const CandidateControls& controls : mCandidates)
    {
        const int32 index = controls.Target->currentIndex();
        const int32 mode = controls.Mode->currentIndex();
        GraphComparisonCandidate candidate;
        candidate.HasSavedTarget = index > 0;
        if (candidate.HasSavedTarget == true)
        {
            candidate.Target = mTargets.at(index - 1);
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

bool GraphComparisonPanel::Start(RenderPreview& inoutPreview,
                                 RendererWorkspace& inoutWorkspace,
                                 const ViewportReferenceSettings& settings,
                                 QString& outError)
{
    QImage baseline;
    if (HasFileBaseline() == true)
    {
        baseline = ReadDisplayBaseline(mBaselinePath, outError);
        if (baseline.isNull() == true)
        {
            return false;
        }
    }
    UniquePtr<QTemporaryDir> directory;
    directory.Reset(new (std::nothrow) QTemporaryDir(QDir::temp().filePath(QStringLiteral("ludus-comparison-XXXXXX"))));
    if (directory.Get() == nullptr || directory->isValid() == false)
    {
        outError =
            QStringLiteral("Could not prepare temporary comparison storage. Free space on the system disk and retry.");
        return false;
    }
    const uint32 defaultSamples = HasFileBaseline() == true ? DEFAULT_DISPLAY_COMPARISON_SAMPLES : settings.Samples;
    const QVector<GraphComparisonCandidate> candidates =
        readCandidates(inoutWorkspace.GetPreviewOrNull(), defaultSamples);
    if (mRun.Start(inoutPreview,
                   inoutWorkspace,
                   settings,
                   candidates,
                   baseline,
                   mBaselinePath,
                   directory->path(),
                   outError) == false)
    {
        return false;
    }
    mResultsDirectory = Move(directory);
    mDisplayedResults = 0;
    mResult->clear();
    for (const CandidateControls& candidate : mCandidates)
    {
        mResult->addItem(QStringLiteral("%1 · Queued").arg(candidate.Target->currentText()),
                         candidate.Target->currentText());
    }
    mResult->setVisible(mResult->count() > 1);
    mDetails->hide();
    mResultTabs->setCurrentIndex(0);
    mBaselineView->SetImage(baseline);
    mCandidateView->SetImage({});
    mDifferenceView->SetImage({});
    mTimer.start();
    return true;
}

void GraphComparisonPanel::Stop()
{
    if (IsRunning() == true)
    {
        mRun.Stop();
        refresh();
    }
}

bool GraphComparisonPanel::IsRunning() const noexcept
{
    return mRun.IsRunning();
}

const QString& GraphComparisonPanel::GetStatus() const noexcept
{
    return mRun.GetStatus();
}

bool GraphComparisonPanel::CanSave() const
{
    return mResultsDirectory.Get() != nullptr && IsRunning() == false && mRun.HasWrittenManifest() == true;
}

bool GraphComparisonPanel::Save(const QString& parentDirectory, QString& outDirectory, QString& outError) const
{
    if (CanSave() == false)
    {
        outError = QStringLiteral("Finish or stop a comparison before saving its results.");
        return false;
    }
    QTemporaryDir destination(QDir(parentDirectory).filePath(QStringLiteral("render-comparison-XXXXXX")));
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

void GraphComparisonPanel::SetPairedImages(const QImage& baseline, const QImage& graph, const QImage& difference)
{
    mResult->hide();
    mDetails->hide();
    mBaselineView->SetImage(baseline);
    mCandidateView->SetImage(graph);
    mDifferenceView->SetImage(difference);
}

QWidget* GraphComparisonPanel::GetResultView() const noexcept
{
    return mResultView;
}

void GraphComparisonPanel::refresh()
{
    const QJsonArray& results = mRun.GetResults();
    if (mBaselineView->GetImage().isNull() == true)
    {
        mBaselineView->SetImage(QImage(QDir(mRun.GetDirectory()).filePath(QStringLiteral("baseline.png"))));
    }
    while (mDisplayedResults < results.size())
    {
        const int32 index = static_cast<int32>(mDisplayedResults++);
        const QJsonObject result = results.at(index).toObject();
        mResult->setItemText(index,
                             QStringLiteral("%1 · %2").arg(result.value(QStringLiteral("label")).toString(),
                                                           result.value(QStringLiteral("state")).toString()));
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
    if (index < 0 || index >= mRun.GetResults().size())
    {
        mCandidateView->SetImage({});
        mDifferenceView->SetImage({});
        mDetails->setText(mResult->currentText());
        mDetails->setVisible(index >= 0);
        return;
    }
    const QDir directory(mRun.GetDirectory());
    const QJsonObject result = mRun.GetResults().at(index).toObject();
    const QString image = result.value(QStringLiteral("image")).toString();
    const QString difference = result.value(QStringLiteral("difference")).toString();
    mCandidateView->SetImage(image.isEmpty() == true ? QImage{} : QImage(directory.filePath(image)));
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
    mDetails->setVisible(detail.isEmpty() == false);
}
} // namespace ludus::editor
