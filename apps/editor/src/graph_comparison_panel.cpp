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
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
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
      mResultChooser(new QWidget(mResultView)), mResultTabs(new QTabWidget(mResultView)),
      mGrid(new QWidget(mResultTabs)), mGridLayout(new QGridLayout(mGrid)), mBaselineColumn(new QWidget(mResultTabs)),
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
    mDifferenceView->setToolTip(QStringLiteral("Red: the graph is brighter. Blue: the graph is darker."));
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
    connect(mResult, &QComboBox::currentIndexChanged, this, &GraphComparisonPanel::showSelection);
    // Grid tiles carry their own summaries; the line below the preview describes the selected output.
    connect(mResultTabs, &QTabWidget::currentChanged, this, [this](int32 tab) {
        mDetails->setVisible(tab != GRID_TAB && mDetails->text().isEmpty() == false);
    });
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
    if (mCandidates.size() != 1 || UsesReferenceBaseline() == false || mGraphSamples->value() != 0 ||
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
    const qsizetype count = mCandidates.size() + (UsesReferenceBaseline() == true ? 1 : 0);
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
    mResultsDirectory = Move(directory);
    mDisplayedResults = 0;
    mResult->clear();
    mResultImages.clear();
    QString baselineLabel;
    for (const qsizetype row : getRunOrder())
    {
        QString label = mCandidates.at(row).Target->currentText();
        if (mBaselineKind == GraphComparisonBaselineKind::FirstCandidate && mResult->count() == 0)
        {
            baselineLabel = label;
            label = QStringLiteral("%1 · Baseline").arg(label);
        }
        mResult->addItem(QStringLiteral("%1 · Queued").arg(label), label);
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
    mBaselineTitle->setText(QStringLiteral("Baseline · %1").arg(baselineLabel));
    mBaselineColumn->setVisible(mBaselineKind != GraphComparisonBaselineKind::None);
    mResultTabs->setTabEnabled(DIFFERENCE_TAB, mBaselineKind != GraphComparisonBaselineKind::None);
    mResultTabs->setTabVisible(GRID_TAB, true);
    mResultChooser->setVisible(mResult->count() > 1);
    mDetails->clear();
    mDetails->hide();
    // Several outputs open on the grid so every result is visible at once.
    mResultTabs->setCurrentIndex(mResult->count() > 1 ? GRID_TAB : SIDE_BY_SIDE_TAB);
    mBaselineView->SetImage(baseline.DisplayImage);
    mCandidateView->SetImage({});
    mDifferenceView->SetImage({});
    updateGrid();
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

void GraphComparisonPanel::refresh()
{
    const QJsonArray& results = mRun.GetResults();
    const QDir directory(mRun.GetDirectory());
    bool hasChanged = false;
    if (mBaselineView->GetImage().isNull() == true && mRun.GetBaselineKind() != GraphComparisonBaselineKind::None &&
        (mRun.GetBaselineKind() != GraphComparisonBaselineKind::FirstCandidate || results.isEmpty() == false))
    {
        mBaselineView->SetImage(QImage(directory.filePath(QStringLiteral("baseline.png"))));
        hasChanged = mBaselineView->GetImage().isNull() == false;
    }
    while (mDisplayedResults < results.size())
    {
        const int32 index = static_cast<int32>(mDisplayedResults++);
        const QJsonObject result = results.at(index).toObject();
        // The run names the graph a viewport row resolved to.
        QString label = result.value(QStringLiteral("label")).toString();
        if (result.value(QStringLiteral("isBaseline")).toBool() == true)
        {
            label = QStringLiteral("%1 · Baseline").arg(label);
        }
        mResult->setItemText(index,
                             QStringLiteral("%1 · %2").arg(label, result.value(QStringLiteral("state")).toString()));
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
    if (index < 0 || index >= mRun.GetResults().size())
    {
        mCandidateView->SetImage({});
        mDifferenceView->SetImage({});
        mDetails->setText(mResult->currentText());
        mDetails->setVisible(index >= 0 && mResultTabs->currentIndex() != GRID_TAB);
        return;
    }
    const QDir directory(mRun.GetDirectory());
    const QJsonObject result = mRun.GetResults().at(index).toObject();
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
    mDetails->setVisible(detail.isEmpty() == false && mResultTabs->currentIndex() != GRID_TAB);
}

void GraphComparisonPanel::updateGrid()
{
    while (QLayoutItem* itemOrNull = mGridLayout->takeAt(0))
    {
        delete itemOrNull->widget();
        delete itemOrNull;
    }
    const QJsonArray& results = mRun.GetResults();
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
    const GraphComparisonBaselineKind kind = mRun.GetBaselineKind();
    if (kind == GraphComparisonBaselineKind::Reference || kind == GraphComparisonBaselineKind::DisplayImage)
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
