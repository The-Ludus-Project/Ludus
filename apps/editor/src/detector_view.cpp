#include "internal/detector_measurement.h"
#include "internal/detector_sweep.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/world_virtual_detector.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

#include <QAbstractTableModel>
#include <QFile>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSaveFile>
#include <QTableView>
#include <QVBoxLayout>
#include <QWidget>
#include <QtConcurrentRun>

namespace ludus::editor
{
using namespace foundation;
namespace renderer = graphics::renderer;
using renderer::VirtualDetectorCell;
using renderer::VirtualDetectorStatus;
namespace
{
constexpr int32 TABLE_DIGITS = 6;
constexpr int32 REPORT_MINIMUM_HEIGHT = 140;

enum class Column : uint8
{
    Column,
    Row,
    X,
    Y,
    Z,
    Real,
    Imaginary,
    Phase,
    Power,
    GraphPower,
    FieldDifference,
    Status,
    Count,
};

QString FormatNumber(float64 value)
{
    return QString::number(value, 'g', TABLE_DIGITS);
}

/// Every cell of a measurement, beside the graph's values when it measured the same detector.
class DetectorCellModel final : public QAbstractTableModel
{
public:
    explicit DetectorCellModel(QObject* parentOrNull) : QAbstractTableModel(parentOrNull) {}

    void Show(const DetectorMeasurement& reference, const DetectorMeasurement& graph)
    {
        beginResetModel();
        mReference = reference;
        mGraph = graph;
        endResetModel();
    }
    [[nodiscard]] LUDUS_INLINE const DetectorMeasurement& GetMeasurement() const noexcept
    {
        return mReference;
    }
    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() == true ? 0 : static_cast<int32>(mReference.Cells.size());
    }
    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() == true ? 0 : static_cast<int32>(Column::Count);
    }
    [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        {
            return QAbstractTableModel::headerData(section, orientation, role);
        }
        switch (static_cast<Column>(section))
        {
            case Column::Column:
                return QStringLiteral("Column");
            case Column::Row:
                return QStringLiteral("Row");
            case Column::X:
                return QStringLiteral("X (m)");
            case Column::Y:
                return QStringLiteral("Y (m)");
            case Column::Z:
                return QStringLiteral("Z (m)");
            case Column::Real:
                return QStringLiteral("Re field");
            case Column::Imaginary:
                return QStringLiteral("Im field");
            case Column::Phase:
                return QStringLiteral("Phase (°)");
            case Column::Power:
                return QStringLiteral("Relative power");
            case Column::GraphPower:
                return QStringLiteral("Graph power");
            case Column::FieldDifference:
                return QStringLiteral("|Field difference|");
            case Column::Status:
                return QStringLiteral("Status");
            case Column::Count:
                break;
        }
        return {};
    }
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override
    {
        if (role != Qt::DisplayRole || index.isValid() == false || index.row() >= mReference.Cells.size())
        {
            return {};
        }
        const VirtualDetectorCell& cell = mReference.Cells[index.row()];
        const int32 columns = static_cast<int32>(mReference.Detector.Columns);
        switch (static_cast<Column>(index.column()))
        {
            case Column::Column:
                return index.row() % columns;
            case Column::Row:
                return index.row() / columns;
            case Column::X:
                return FormatNumber(cell.PositionWorld.X);
            case Column::Y:
                return FormatNumber(cell.PositionWorld.Y);
            case Column::Z:
                return FormatNumber(cell.PositionWorld.Z);
            case Column::Status:
                return QString::fromUtf8(renderer::DescribeVirtualDetectorStatus(cell.Status));
            case Column::GraphPower:
            case Column::FieldDifference:
                return describeGraph(index.row(), static_cast<Column>(index.column()));
            default:
                break;
        }
        // An unresolved cell has no field: show none rather than its zeroes.
        if (cell.Status != VirtualDetectorStatus::Measured)
        {
            return QStringLiteral("—");
        }
        switch (static_cast<Column>(index.column()))
        {
            case Column::Real:
                return FormatNumber(cell.Field.Real);
            case Column::Imaginary:
                return FormatNumber(cell.Field.Imaginary);
            case Column::Phase:
                return DescribeDetectorPhase(cell);
            default:
                return FormatNumber(cell.RelativePower);
        }
    }

private:
    [[nodiscard]] QString describeGraph(qsizetype row, Column column) const
    {
        const VirtualDetectorCell& cell = mReference.Cells[row];
        if (row >= mGraph.Cells.size() || mGraph.Cells[row].Status != VirtualDetectorStatus::Measured ||
            cell.Status != VirtualDetectorStatus::Measured)
        {
            return QStringLiteral("—");
        }
        const VirtualDetectorCell& graph = mGraph.Cells[row];
        if (column == Column::GraphPower)
        {
            return FormatNumber(graph.RelativePower);
        }
        const float64 real = graph.Field.Real - cell.Field.Real;
        const float64 imaginary = graph.Field.Imaginary - cell.Field.Imaginary;
        return FormatNumber(math::Sqrt(real * real + imaginary * imaginary));
    }

    DetectorMeasurement mReference;
    DetectorMeasurement mGraph;
};

struct MeasurementOutcome final
{
    DetectorMeasurement Measurement;
    QString Error;
};

QString DescribeDifference(const DetectorDifference& difference, const QString& name)
{
    QString text = QStringLiteral("%1: %2 cells compared, largest field difference %3, largest power difference %4, "
                                  "largest position difference %5 m.\n")
                       .arg(name)
                       .arg(difference.Compared)
                       .arg(FormatNumber(difference.LargestField),
                            FormatNumber(difference.LargestPower),
                            FormatNumber(difference.LargestDistance));
    if (difference.StatusChanges > 0)
    {
        text += QStringLiteral("%1 cells have another status.\n").arg(difference.StatusChanges);
    }
    if (difference.PrecisionLimited > 0)
    {
        text += QStringLiteral("%1 cells are beyond the graph's single-precision phase; use their CPU values.\n")
                    .arg(difference.PrecisionLimited);
    }
    return text;
}

class DetectorView final : public QWidget
{
public:
    DetectorView(RenderPreview* previewOrNull, QWidget* parentOrNull)
        : QWidget(parentOrNull), mPreviewOrNull(previewOrNull)
    {
        setObjectName(QStringLiteral("detectorTab"));
        QVBoxLayout* layout = new QVBoxLayout(this);
        QLabel* summary = new QLabel(
            QStringLiteral("Measure the field of one light behind analytic half-planes and planar masks on the World's "
                           "Virtual Detector. The viewport camera does not change it. The CPU reference "
                           "always runs; the Virtual detector graph is compared while it draws."),
            this);
        summary->setWordWrap(true);
        layout->addWidget(summary);
        QHBoxLayout* actions = new QHBoxLayout;
        mMeasure->setObjectName(QStringLiteral("measureDetector"));
        mSave->setObjectName(QStringLiteral("saveDetector"));
        mOpen->setObjectName(QStringLiteral("openDetector"));
        actions->addWidget(mMeasure);
        actions->addWidget(mSave);
        actions->addWidget(mOpen);
        mInspect->setObjectName(QStringLiteral("inspectDetector"));
        actions->addWidget(mInspect);
        actions->addStretch();
        layout->addLayout(actions);
        mReport->setReadOnly(true);
        mReport->setObjectName(QStringLiteral("detectorReport"));
        mReport->setMinimumHeight(REPORT_MINIMUM_HEIGHT);
        mReport->setPlaceholderText(QStringLiteral("Add an Analytic Half-Plane or Analytic Planar Mask, one "
                                                   "Directional or Point Light and a Virtual Detector from Add World "
                                                   "Preset, then choose Measure."));
        layout->addWidget(mReport, 1);
        mTable->setObjectName(QStringLiteral("detectorCells"));
        mTable->setAccessibleName(QStringLiteral("Detector cells"));
        mTable->setModel(mModel);
        mTable->setSelectionBehavior(QAbstractItemView::SelectRows);
        mTable->verticalHeader()->hide();
        mTable->horizontalHeader()->setStretchLastSection(true);
        layout->addWidget(mTable, 2);
        connect(mInspect, &QPushButton::clicked, this, [this]() { inspect(); });
        connect(mTable, &QTableView::activated, this, [this]() { inspect(); });
        connect(mMeasure, &QPushButton::clicked, this, [this]() { measure(); });
        connect(mSave, &QPushButton::clicked, this, [this]() { save(); });
        connect(mOpen, &QPushButton::clicked, this, [this]() { open(); });
        connect(&mWatcher, &QFutureWatcher<MeasurementOutcome>::finished, this, [this]() { finishMeasurement(); });
        if (previewOrNull != nullptr)
        {
            connect(previewOrNull, &RenderPreview::Changed, this, [this]() { checkIdentity(); });
            connect(previewOrNull, &QObject::destroyed, this, [this]() { updateActions(); });
        }
        updateActions();
    }
    ~DetectorView() override
    {
        // The worker owns its scene copy; only its result has to be dropped before the watcher goes.
        mWatcher.waitForFinished();
    }

    void SetGraph(RenderGraphPreview* graphOrNull)
    {
        if (mGraphOrNull.data() == graphOrNull)
        {
            return;
        }
        if (mGraphOrNull.isNull() == false)
        {
            disconnect(mGraphOrNull, nullptr, this, nullptr);
        }
        mGraphOrNull = graphOrNull;
        if (graphOrNull != nullptr)
        {
            connect(graphOrNull, &RenderGraphPreview::ResultsReadable, this, [this]() { requestGraph(); });
            connect(graphOrNull, &RenderGraphPreview::DetectorRead, this, [this](const QByteArray& bytes) {
                acceptGraph(bytes);
            });
        }
    }

private:
    void inspect()
    {
        if (mWatcher.isRunning() == true)
        {
            return;
        }
        const bool hasLive =
            mIsStale == false && mReference.Cells.isEmpty() == false && mPreviewOrNull.isNull() == false;
        const RenderScene scene = hasLive == true ? mPreviewOrNull->MakeSequencePreviewScene() : RenderScene{};
        OpenDetectorInspector(*this, scene, mModel->GetMeasurement(), mTable->currentIndex().row());
    }
    void updateActions()
    {
        const bool isBusy = mWatcher.isRunning();
        mMeasure->setEnabled(isBusy == false && mPreviewOrNull.isNull() == false);
        mInspect->setEnabled(isBusy == false);
        mOpen->setEnabled(isBusy == false);
        mSave->setEnabled(isBusy == false && mReference.Cells.isEmpty() == false && mIsStale == false);
    }
    void measure()
    {
        if (mPreviewOrNull.isNull() == true || mWatcher.isRunning() == true)
        {
            return;
        }
        RenderScene scene = mPreviewOrNull->MakeSequencePreviewScene();
        scene.Objects.removeIf([](const PreviewObject& object) { return object.IsSequenceHidden == true; });
        mIdentity = mPreviewOrNull->Scene().Identity;
        mIsStale = false;
        mReport->setPlainText(QStringLiteral("Measuring…"));
        mWatcher.setFuture(QtConcurrent::run([scene]() {
            MeasurementOutcome outcome;
            outcome.Error = MeasureWorldDetector(scene, outcome.Measurement);
            return outcome;
        }));
        updateActions();
    }
    void finishMeasurement()
    {
        const MeasurementOutcome outcome = mWatcher.result();
        mGraph = {};
        mReference = outcome.Measurement;
        mShouldReadGraph = false;
        if (mIsStale == true)
        {
            mReference = {};
            showStale();
        }
        else if (outcome.Error.isEmpty() == false)
        {
            mReport->setPlainText(outcome.Error);
        }
        else
        {
            mShouldReadGraph = mGraphOrNull.isNull() == false;
            mGraphText = mShouldReadGraph == true
                             ? QStringLiteral("Graph: waiting for the Virtual detector graph to draw this World.\n")
                             : QStringLiteral("Graph: none is open. Create the Virtual detector graph to compare.\n");
            showReport();
        }
        showCells();
        updateActions();
    }
    void showCells()
    {
        const int32 selected = mTable->currentIndex().row();
        const bool hasSameGrid = AreDetectorsEqual(mModel->GetMeasurement().Detector, mReference.Detector);
        mModel->Show(mReference, mGraph);
        if (hasSameGrid == true && selected >= 0 && selected < mReference.Cells.size())
        {
            mTable->selectRow(selected);
        }
    }
    void requestGraph()
    {
        if (mShouldReadGraph == false || mGraphOrNull.isNull() == true)
        {
            return;
        }
        QString problem;
        const RenderGraphDetectorRequest request = mGraphOrNull->RequestDetector(mIdentity, problem);
        if (request == RenderGraphDetectorRequest::Waiting)
        {
            return;
        }
        mShouldReadGraph = false;
        if (request == RenderGraphDetectorRequest::Unavailable)
        {
            mGraphText = QStringLiteral("Graph: ") + problem + QLatin1Char('\n');
            showReport();
        }
    }
    void acceptGraph(const QByteArray& bytes)
    {
        if (mReference.Cells.isEmpty() == true || mIsStale == true || mWatcher.isRunning() == true)
        {
            return;
        }
        DetectorMeasurement graph;
        const QString problem = DecodeGraphDetector(bytes, mReference, graph);
        if (problem.isEmpty() == false)
        {
            mGraphText = QStringLiteral("Graph: ") + problem + QLatin1Char('\n');
        }
        else
        {
            mGraph = graph;
            mGraphText = DescribeDifference(
                CompareDetectors(mReference, graph),
                QStringLiteral("Graph (scene generation %1) against the CPU reference").arg(graph.SourceGeneration));
            showCells();
        }
        showReport();
    }
    void checkIdentity()
    {
        if (mIsStale == true || (mReference.Cells.isEmpty() == true && mWatcher.isRunning() == false) ||
            mPreviewOrNull.isNull() == true || mPreviewOrNull->Scene().Identity == mIdentity)
        {
            return;
        }
        mIsStale = true;
        mShouldReadGraph = false;
        showStale();
        updateActions();
    }
    void showStale()
    {
        mReport->setPlainText(QStringLiteral("The World changed. Measure again with the current scene."));
    }
    void showReport()
    {
        QString text = DescribeDetectorMeasurement(mReference) + QLatin1Char('\n') + mGraphText;
        if (mSaved.Cells.isEmpty() == false)
        {
            if (HasMatchingDetectorSampling(mSaved.Detector, mReference.Detector) == false)
            {
                text += QStringLiteral("The opened file measured another detector frame or sampling.\n");
            }
            else
            {
                const QString label = AreDetectorsEqual(mSaved.Detector, mReference.Detector) == true
                                          ? QStringLiteral("Opened file")
                                          : QStringLiteral("Opened file (%1) compared with current response (%2)")
                                                .arg(GetDetectorResponseName(mSaved.Detector.Response),
                                                     GetDetectorResponseName(mReference.Detector.Response));
                text += DescribeDifference(CompareDetectors(mReference, mSaved), label);
            }
        }
        mReport->setPlainText(text);
    }
    void save()
    {
        const QString path = QFileDialog::getSaveFileName(this,
                                                          QStringLiteral("Save detector measurement"),
                                                          QStringLiteral("detector.ludetector"),
                                                          QStringLiteral("Detector measurements (*.ludetector)"));
        if (path.isEmpty() == true)
        {
            return;
        }
        const QByteArray bytes = EncodeDetectorMeasurement(mReference);
        QSaveFile file(path);
        const bool isSaved =
            file.open(QIODevice::WriteOnly) == true && file.write(bytes) == bytes.size() && file.commit() == true;
        mReport->appendPlainText(
            isSaved == true
                ? QStringLiteral("Saved %1").arg(path)
                : QStringLiteral("Could not save %1: %2. Choose a writable folder.").arg(path, file.errorString()));
    }
    void open()
    {
        const QString path = QFileDialog::getOpenFileName(this,
                                                          QStringLiteral("Open detector measurement"),
                                                          {},
                                                          QStringLiteral("Detector measurements (*.ludetector)"));
        if (path.isEmpty() == true)
        {
            return;
        }
        QFile file(path);
        DetectorMeasurement saved;
        const QString problem = file.open(QIODevice::ReadOnly) == true
                                    ? DecodeDetectorMeasurement(file.read(MAX_DETECTOR_FILE_BYTES + 1), saved)
                                    : file.errorString();
        if (problem.isEmpty() == false)
        {
            mReport->appendPlainText(path + QStringLiteral(": ") + problem);
            return;
        }
        mSaved = saved;
        if (mReference.Cells.isEmpty() == false && mIsStale == false)
        {
            showReport();
            return;
        }
        // Without a current measurement the file itself is what the tab shows.
        mReport->setPlainText(path + QLatin1Char('\n') + DescribeDetectorMeasurement(saved));
        mModel->Show(saved, {});
    }

    QPointer<RenderPreview> mPreviewOrNull;
    QPointer<RenderGraphPreview> mGraphOrNull;
    QPushButton* mInspect = new QPushButton(QStringLiteral("Inspect row && sweep…"), this);
    QPushButton* mMeasure = new QPushButton(QStringLiteral("Measure"), this);
    QPushButton* mSave = new QPushButton(QStringLiteral("Save…"), this);
    QPushButton* mOpen = new QPushButton(QStringLiteral("Open…"), this);
    QPlainTextEdit* mReport = new QPlainTextEdit(this);
    QTableView* mTable = new QTableView(this);
    DetectorCellModel* mModel = new DetectorCellModel(this);
    QFutureWatcher<MeasurementOutcome> mWatcher;
    DetectorMeasurement mReference;
    DetectorMeasurement mGraph;
    DetectorMeasurement mSaved;
    QByteArray mIdentity;
    QString mGraphText;
    bool mShouldReadGraph = false;
    bool mIsStale = false;
};
} // namespace

QWidget* CreateDetectorView(RenderPreview* previewOrNull, QWidget* parentOrNull)
{
    return new DetectorView(previewOrNull, parentOrNull);
}

void SetDetectorViewGraph(QWidget& inoutView, RenderGraphPreview* graphOrNull)
{
    static_cast<DetectorView&>(inoutView).SetGraph(graphOrNull);
}
} // namespace ludus::editor
