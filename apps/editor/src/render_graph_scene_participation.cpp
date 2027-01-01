#include "internal/render_graph_scene_participation.h"

#include "internal/render_graph_scene_domains.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/geometry.hpp>

#include <QAbstractItemView>
#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>

namespace ludus::editor
{
using namespace foundation;
namespace format = content::render_graph_format;
namespace renderer = graphics::renderer;
namespace
{
constexpr int32 ROLE_COLUMN = 0;
constexpr int32 STATUS_COLUMN = 1;
constexpr int32 PASS_COLUMN = 2;
constexpr int32 COLUMN_COUNT = 3;
constexpr int32 LATEST_EXTRACTION = 1;

bool AreAlike(const renderer::SceneParticipationRecord& left, const renderer::SceneParticipationRecord& right) noexcept
{
    return left.Role == right.Role && left.Class == right.Class && left.Status == right.Status &&
           left.Pass == right.Pass && left.IsApproximate == right.IsApproximate &&
           left.IsOutsideView == right.IsOutsideView && left.HasBounds == right.HasBounds &&
           (left.HasBounds == false || left.SourceId == right.SourceId);
}

QString DescribeStatus(const RenderGraphParticipationRow& row)
{
    QStringList parts{GetSceneParticipationName(row.Record.Status)};
    if (row.Record.Status == renderer::SceneParticipation::Covered)
    {
        if (row.Record.IsApproximate == true)
        {
            parts.append(QStringLiteral("approximate"));
        }
        if (row.Record.IsOutsideView == true)
        {
            parts.append(row.Record.Role == format::SceneRole::Receiver ? QStringLiteral("culled, off camera")
                                                                        : QStringLiteral("off camera"));
        }
    }
    if (row.MemberCount > 1)
    {
        parts.append(QStringLiteral("%1 parts").arg(row.MemberCount));
    }
    return parts.join(QStringLiteral(" · "));
}

/// Whether changing the Scene's domains can repair the row, and in which direction.
bool FindRepair(const renderer::SceneParticipationRecord& record, bool& outIsIncluded) noexcept
{
    if (record.IsDeclared == false || format::HasSceneRoleModel(record.Role, record.Class) == false)
    {
        return false;
    }
    if (record.Status == renderer::SceneParticipation::IntentionallyExcluded ||
        record.Status == renderer::SceneParticipation::Conflicting)
    {
        outIsIncluded = true;
        return true;
    }
    if (record.Status == renderer::SceneParticipation::Unsupported)
    {
        outIsIncluded = false;
        return true;
    }
    return false;
}

QLabel* AddText(QVBoxLayout& inoutLayout, QWidget& inoutParent, const char* name)
{
    QLabel* label = new QLabel(&inoutParent);
    label->setObjectName(QString::fromLatin1(name));
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    inoutLayout.addWidget(label);
    return label;
}
} // namespace

QString GetSceneParticipationName(renderer::SceneParticipation status)
{
    switch (status)
    {
        case renderer::SceneParticipation::Covered:
            return QStringLiteral("Covered");
        case renderer::SceneParticipation::IntentionallyExcluded:
            return QStringLiteral("Intentionally excluded");
        case renderer::SceneParticipation::Unsupported:
            return QStringLiteral("Unsupported");
        case renderer::SceneParticipation::Conflicting:
            return QStringLiteral("Conflicting");
        case renderer::SceneParticipation::Unknown:
            return QStringLiteral("Unknown");
        case renderer::SceneParticipation::Pending:
            return QStringLiteral("Loading");
    }
    return QStringLiteral("Unknown");
}

QString DescribeSceneParticipation(const renderer::SceneParticipationRecord& record, const QString& pass)
{
    const QString role = GetSceneRoleName(record.Role);
    const QString sceneClass = GetSceneClassName(record.Class);
    const QString passName = pass.isEmpty() == true ? QStringLiteral("a pass") : pass;
    if (format::HasSceneRoleModel(record.Role, record.Class) == false)
    {
        if (record.Status == renderer::SceneParticipation::IntentionallyExcluded)
        {
            return QStringLiteral("This distance field supplies no diffracting edges, as its Exclude from diffraction "
                                  "property or the Scene's Boundary role states. It still blocks light where the "
                                  "Blocker role covers it.");
        }
        if (record.Status == renderer::SceneParticipation::Unsupported)
        {
            return QStringLiteral("Distance fields have no edge feature model, so no graph can diffract light at this "
                                  "object. Its other roles are unaffected: it still blocks light. Turn on Exclude from "
                                  "diffraction on its Distance Field, or use a mesh where edges must diffract.");
        }
    }
    switch (record.Status)
    {
        case renderer::SceneParticipation::Covered: {
            QString text = QStringLiteral("%1 serves %2 objects in the %3 role.").arg(passName, sceneClass, role);
            if (record.IsApproximate == true)
            {
                text += QStringLiteral(" It approximates them, as a shadow map does with its texels and depth bias.");
            }
            if (record.IsOutsideView == true)
            {
                text += record.Role == format::SceneRole::Receiver
                            ? QStringLiteral(" The object is outside the camera's view, so culling skips it until it "
                                             "comes back into view.")
                            : QStringLiteral(" The object is outside the camera's view and still takes part.");
            }
            if (record.HasBounds == true)
            {
                const math::Aabb3& bounds = record.BoundsWorld;
                text += QStringLiteral(" Source %1 has World bounds (%2, %3, %4) to (%5, %6, %7) m.")
                            .arg(record.SourceId)
                            .arg(static_cast<float64>(bounds.Min.X))
                            .arg(static_cast<float64>(bounds.Min.Y))
                            .arg(static_cast<float64>(bounds.Min.Z))
                            .arg(static_cast<float64>(bounds.Max.X))
                            .arg(static_cast<float64>(bounds.Max.Y))
                            .arg(static_cast<float64>(bounds.Max.Z));
            }
            const renderer::CameraPreparationReport& selection = record.Preparation;
            if (selection.InputCount != 0)
            {
                text += QStringLiteral(" Camera candidates in this pass: %1 of %2.")
                            .arg(selection.Retained)
                            .arg(selection.InputCount);
                if (selection.HasOverflow == true)
                {
                    text += QStringLiteral(" Capacity %1 was exceeded. A full scan replaced the list.")
                                .arg(selection.Capacity);
                }
                if (selection.FirstFalseNegative.SourceId != 0)
                {
                    text += QStringLiteral(" The selector incorrectly rejected source %1. A full scan restored it. "
                                           "Check its World bounds and camera margin.")
                                .arg(selection.FirstFalseNegative.SourceId);
                }
            }
            return text;
        }
        case renderer::SceneParticipation::IntentionallyExcluded:
            return record.IsDeclared == true
                       ? QStringLiteral("The Scene leaves %1 objects out of the %2 role. To use them, include %1 in "
                                        "the Scene's %2 role.")
                             .arg(sceneClass, role)
                       : QStringLiteral("The World excludes this object from the render.");
        case renderer::SceneParticipation::Unsupported:
            return QStringLiteral("No pass of this graph can serve %1 objects in the %2 role. Add a pass that does, or "
                                  "exclude %1 from the Scene's %2 role.")
                .arg(sceneClass, role);
        case renderer::SceneParticipation::Conflicting:
            return QStringLiteral("The Scene excludes %1 objects from the %2 role, but %3 still includes them. Include "
                                  "%1 in the Scene's %2 role, or change that pass. Two objects with the same identity "
                                  "also conflict.")
                .arg(sceneClass, role, passName);
        case renderer::SceneParticipation::Unknown:
            return pass.isEmpty() == true
                       ? QStringLiteral("The graph does not declare whether it uses %1 objects in the %2 role. Declare "
                                        "the role on the Scene to have it checked.")
                             .arg(sceneClass, role)
                       : QStringLiteral("%1 may use %2 objects in the %3 role, but its shader makes that choice and "
                                        "nothing declares it.")
                             .arg(pass, sceneClass, role);
        case renderer::SceneParticipation::Pending:
            return QStringLiteral("The object's content is still loading, so no pass has it yet.");
    }
    return {};
}

QVector<RenderGraphParticipationRow>
MakeRenderGraphParticipationRows(const QVector<renderer::SceneParticipationRecord>& records,
                                 const QVector<QString>& passes)
{
    QVector<RenderGraphParticipationRow> rows;
    for (usize roleIndex = 0; roleIndex < format::SCENE_ROLE_COUNT; ++roleIndex)
    {
        const qsizetype firstOfRole = rows.size();
        for (const renderer::SceneParticipationRecord& record : records)
        {
            if (static_cast<usize>(record.Role) != roleIndex)
            {
                continue;
            }
            bool isCombined = false;
            for (qsizetype i = firstOfRole; i < rows.size() && isCombined == false; ++i)
            {
                if (AreAlike(rows[i].Record, record) == true)
                {
                    ++rows[i].MemberCount;
                    isCombined = true;
                }
            }
            if (isCombined == false)
            {
                const bool isNamed = record.Pass < static_cast<uint32>(passes.size());
                rows.append(
                {
                    .Record = record,
                    .Pass = isNamed == true ? passes[static_cast<qsizetype>(record.Pass)] : QString(),
                });
            }
        }
    }
    return rows;
}

RenderGraphSceneParticipationView::RenderGraphSceneParticipationView(QWidget* parentOrNull) : QWidget(parentOrNull)
{
    setObjectName(QStringLiteral("renderGraphSceneParticipation"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    QLabel* heading = new QLabel(QStringLiteral("Scene participation"), this);
    heading->setObjectName(QStringLiteral("renderGraphSceneParticipationHeading"));
    layout->addWidget(heading);
    mPlan = AddText(*layout, *this, "renderGraphParticipationPlan");
    mReplacement = AddText(*layout, *this, "renderGraphParticipationReplacement");
    mObject = AddText(*layout, *this, "renderGraphParticipationObject");
    QHBoxLayout* objectRow = new QHBoxLayout;
    mExtraction = new QComboBox(this);
    mExtraction->setObjectName(QStringLiteral("renderGraphParticipationExtraction"));
    mExtraction->setAccessibleName(QStringLiteral("World shown by Scene participation"));
    mExtraction->addItem(QStringLiteral("Drawing now"));
    mExtraction->addItem(QStringLiteral("Latest World"));
    mExtraction->setToolTip(QStringLiteral("Compare the World the graph draws with a newer one that is still "
                                           "preparing or was refused."));
    mShowObject = new QPushButton(QStringLiteral("Show in World"), this);
    mShowObject->setObjectName(QStringLiteral("renderGraphParticipationShowObject"));
    objectRow->addWidget(mExtraction, 1);
    mInspectCamera = new QPushButton(QStringLiteral("Inspect camera culling"), this);
    mInspectCamera->setObjectName(QStringLiteral("renderGraphInspectCamera"));
    mInspectCamera->setToolTip(QStringLiteral("Inspect a rejected receiver, or a retained one if none were culled."));
    connect(mInspectCamera, &QPushButton::clicked, this, [this]() {
        mExtraction->setCurrentIndex(0);
        Q_EMIT CameraExampleRequested();
    });
    layout->addWidget(mInspectCamera);
    objectRow->addWidget(mShowObject);
    layout->addLayout(objectRow);
    mRows = new QTableWidget(0, COLUMN_COUNT, this);
    mRows->setObjectName(QStringLiteral("renderGraphParticipationRows"));
    mRows->setAccessibleName(QStringLiteral("Scene participation"));
    heading->setBuddy(mRows);
    mRows->setHorizontalHeaderLabels({QStringLiteral("Role"), QStringLiteral("Status"), QStringLiteral("Pass")});
    mRows->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mRows->setSelectionBehavior(QAbstractItemView::SelectRows);
    mRows->setSelectionMode(QAbstractItemView::SingleSelection);
    mRows->setTabKeyNavigation(false);
    mRows->setWordWrap(false);
    mRows->setShowGrid(false);
    mRows->verticalHeader()->hide();
    mRows->horizontalHeader()->setSectionResizeMode(ROLE_COLUMN, QHeaderView::ResizeToContents);
    mRows->horizontalHeader()->setSectionResizeMode(STATUS_COLUMN, QHeaderView::ResizeToContents);
    mRows->horizontalHeader()->setSectionResizeMode(PASS_COLUMN, QHeaderView::Stretch);
    mRows->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
    mRows->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    layout->addWidget(mRows);
    mDetail = AddText(*layout, *this, "renderGraphParticipationDetail");
    mProblem = AddText(*layout, *this, "renderGraphParticipationProblem");
    QHBoxLayout* actions = new QHBoxLayout;
    mOpenPass = new QPushButton(QStringLiteral("Open Pass"), this);
    mOpenPass->setObjectName(QStringLiteral("renderGraphParticipationOpenPass"));
    mOpenPass->setToolTip(QStringLiteral("Show the node of this pass, inside its nested graph."));
    mEditDomains = new QPushButton(QStringLiteral("Edit Domains..."), this);
    mEditDomains->setObjectName(QStringLiteral("renderGraphParticipationEditDomains"));
    mEditDomains->setToolTip(QStringLiteral("Choose the classes that the Scene supplies to each role."));
    mRepair = new QPushButton(this);
    mRepair->setObjectName(QStringLiteral("renderGraphParticipationRepair"));
    actions->addWidget(mOpenPass);
    actions->addWidget(mEditDomains);
    actions->addStretch();
    layout->addLayout(actions);
    // On its own line, so the row above fits a narrow dock.
    layout->addWidget(mRepair, 0, Qt::AlignLeft);

    const auto requestPass = [this]() {
        const RenderGraphParticipationRow* rowOrNull = findCurrentRowOrNull();
        if (rowOrNull != nullptr && rowOrNull->Pass.isEmpty() == false)
        {
            Q_EMIT PassRequested(rowOrNull->Pass);
        }
    };
    connect(mRows, &QTableWidget::currentCellChanged, this, [this]() { refreshDetail(); });
    connect(mRows, &QTableWidget::cellActivated, this, requestPass);
    connect(mExtraction, &QComboBox::currentIndexChanged, this, [this]() { refreshRows(); });
    connect(mOpenPass, &QPushButton::clicked, this, requestPass);
    connect(mShowObject, &QPushButton::clicked, this, [this]() { Q_EMIT ObjectRequested(mSnapshot.ObjectId); });
    connect(mEditDomains, &QPushButton::clicked, this, &RenderGraphSceneParticipationView::DomainsRequested);
    connect(mRepair, &QPushButton::clicked, this, [this]() {
        const RenderGraphParticipationRow* rowOrNull = findCurrentRowOrNull();
        bool isIncluded = false;
        if (rowOrNull != nullptr && FindRepair(rowOrNull->Record, isIncluded) == true)
        {
            Q_EMIT RepairRequested(rowOrNull->Record.Role, rowOrNull->Record.Class, isIncluded);
        }
    });
    SetSnapshot({});
}

void RenderGraphSceneParticipationView::SetSnapshot(const RenderGraphParticipationSnapshot& snapshot)
{
    mSnapshot = snapshot;
    // Without a graph or an object the panel is one hint, so it leaves a small dock to the lists around it.
    const bool hasObject = snapshot.ObjectId.isEmpty() == false;
    mPlan->setText(snapshot.HasGraph == true ? snapshot.Plan : QStringLiteral("No graph draws the World yet."));
    mPlan->setVisible(snapshot.HasGraph == true || hasObject == true);
    mReplacement->setText(snapshot.Replacement);
    mReplacement->setVisible(snapshot.Replacement.isEmpty() == false);
    QString object = hasObject == false
                         ? QStringLiteral("Right-click an object in the World and choose Show Render Participation.")
                         : QStringLiteral("Object: %1").arg(snapshot.ObjectName);
    if (snapshot.HasGraph == true && snapshot.Members == 0)
    {
        object += snapshot.PendingMembers == 0
                      ? QStringLiteral("\nThe drawn World has no objects.")
                      : QStringLiteral("\nThe drawn World has no objects yet; %1 are still loading.")
                            .arg(snapshot.PendingMembers);
    }
    mObject->setText(object);
    mInspectCamera->setVisible(snapshot.HasCameraCandidates);
    mShowObject->setVisible(hasObject);
    mOpenPass->setVisible(hasObject);
    mEditDomains->setVisible(snapshot.HasGraph);
    {
        const QSignalBlocker blocker(mExtraction);
        mExtraction->setVisible(hasObject == true && snapshot.HasNewerExtraction == true);
        if (snapshot.HasNewerExtraction == false)
        {
            mExtraction->setCurrentIndex(0);
        }
    }
    mProblem->clear();
    mProblem->hide();
    refreshRows();
}

const RenderGraphParticipationSnapshot& RenderGraphSceneParticipationView::GetSnapshot() const noexcept
{
    return mSnapshot;
}

void RenderGraphSceneParticipationView::ShowProblem(const QString& message)
{
    mProblem->setText(message);
    mProblem->setVisible(message.isEmpty() == false);
}

const QVector<RenderGraphParticipationRow>& RenderGraphSceneParticipationView::getRows() const noexcept
{
    return mExtraction->currentIndex() == LATEST_EXTRACTION ? mSnapshot.Latest : mSnapshot.Drawing;
}

const RenderGraphParticipationRow* RenderGraphSceneParticipationView::findCurrentRowOrNull() const noexcept
{
    const QVector<RenderGraphParticipationRow>& rows = getRows();
    const int32 row = mRows->currentRow();
    return row >= 0 && row < rows.size() ? &rows[row] : nullptr;
}

void RenderGraphSceneParticipationView::refreshRows()
{
    const QVector<RenderGraphParticipationRow>& rows = getRows();
    const int32 selected = mRows->currentRow();
    {
        const QSignalBlocker blocker(mRows);
        mRows->setRowCount(static_cast<int32>(rows.size()));
        for (int32 row = 0; row < rows.size(); ++row)
        {
            const RenderGraphParticipationRow& entry = rows[row];
            const StaticArray<QString, COLUMN_COUNT> cells{
                {GetSceneRoleName(entry.Record.Role), DescribeStatus(entry), entry.Pass}};
            for (int32 column = 0; column < COLUMN_COUNT; ++column)
            {
                QTableWidgetItem* cell = new QTableWidgetItem(cells[static_cast<usize>(column)]);
                cell->setToolTip(column == ROLE_COLUMN ? DescribeSceneRole(entry.Record.Role)
                                                       : DescribeSceneParticipation(entry.Record, entry.Pass));
                mRows->setItem(row, column, cell);
            }
        }
        if (rows.isEmpty() == false)
        {
            mRows->setCurrentCell(selected >= 0 && selected < rows.size() ? selected : 0, 0);
        }
    }
    mRows->setVisible(rows.isEmpty() == false);
    refreshDetail();
}

void RenderGraphSceneParticipationView::refreshDetail()
{
    const RenderGraphParticipationRow* rowOrNull = findCurrentRowOrNull();
    bool isIncluded = false;
    const bool hasRepair = rowOrNull != nullptr && FindRepair(rowOrNull->Record, isIncluded) == true;
    mOpenPass->setEnabled(rowOrNull != nullptr && rowOrNull->Pass.isEmpty() == false);
    mRepair->setVisible(hasRepair);
    if (rowOrNull == nullptr)
    {
        mDetail->setText(mSnapshot.ObjectId.isEmpty() == true || mSnapshot.HasGraph == false
                             ? QString()
                             : QStringLiteral("This World extraction has no drawable content for the object. It may be "
                                              "hidden, removed, or an entity without a mesh, such as a light."));
        mDetail->setVisible(mDetail->text().isEmpty() == false);
        return;
    }
    mDetail->setText(DescribeSceneParticipation(rowOrNull->Record, rowOrNull->Pass));
    mDetail->show();
    if (hasRepair == true)
    {
        const QString sceneClass = GetSceneClassName(rowOrNull->Record.Class);
        const QString role = GetSceneRoleName(rowOrNull->Record.Role);
        mRepair->setText(
            (isIncluded == true ? QStringLiteral("Include %1") : QStringLiteral("Exclude %1...")).arg(sceneClass));
        mRepair->setToolTip((isIncluded == true ? QStringLiteral("Include %1 objects in the Scene's %2 role.")
                                                : QStringLiteral("Exclude %1 objects from the Scene's %2 role."))
                                .arg(sceneClass, role));
    }
}
} // namespace ludus::editor
