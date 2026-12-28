#include "internal/building_preview.h"
#include "building/building_world.h"
#include "building/courtyard.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/time/time.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QPalette>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace world_demo::building;
constexpr int MINIMUM_WIDTH = 1130;
constexpr int MINIMUM_HEIGHT = 586;
constexpr int FLOOR_ROWS = 2;
constexpr int PLAN_ROWS = ROWS + FLOOR_ROWS;
constexpr int CHECK_WIDTH = 160;
constexpr int CELL_PADDING = 12;
constexpr uint64 NS_PER_MS = 1000000;

enum class Example : foundation::uint8
{
    Conflict,
    Repaired,
    Boundary,
    Locked,
    Script,
    Missing,
    Shortcut,
    Variation,
    Windows,
    Context,
    Disconnected,
    BrokenWalk,
    Ports,
};

enum class TrialStep : foundation::uint8
{
    Inactive,
    FindBlocked,
    FindPending,
    LocateObstruction,
};

QString GetEvidence(Clearance check)
{
    switch (check)
    {
        case Clearance::Blocked:
            return QStringLiteral("Blocked");
        case Clearance::Pending:
            return QStringLiteral("Pending");
        case Clearance::Clear:
            return QStringLiteral("Clear");
    }
    return {};
}

QTableWidget* MakeGrid(QWidget& inoutParent)
{
    QTableWidget* grid = new QTableWidget(PLAN_ROWS, COLUMNS, &inoutParent);
    grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
    grid->setSelectionMode(QAbstractItemView::NoSelection);
    grid->verticalHeader()->hide();
    for (int x = 0; x < COLUMNS; ++x)
    {
        grid->setHorizontalHeaderItem(x, new QTableWidgetItem(QString::number(x)));
    }
    grid->horizontalHeader()->setMinimumSectionSize(grid->fontMetrics().horizontalAdvance(QStringLiteral("00")) +
                                                    CELL_PADDING);
    grid->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    grid->verticalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    return grid;
}

void Put(QTableWidget& inoutGrid, int row, int column, const QString& label, QPalette::ColorRole role)
{
    QTableWidgetItem* item = new QTableWidgetItem(label);
    item->setToolTip(label);
    item->setTextAlignment(Qt::AlignCenter);
    item->setBackground(inoutGrid.palette().brush(role));
    item->setForeground(
        inoutGrid.palette().brush(role == QPalette::Highlight ? QPalette::HighlightedText : QPalette::Text));
    inoutGrid.setItem(row, column, item);
}

void DrawSlot(QTableWidget& inoutGrid, const FacadeSlot& slot)
{
    const int row = PLAN_ROWS - 1 - slot.Floor;
    if (slot.Width > 1)
    {
        inoutGrid.setSpan(row, slot.Start.X, 1, slot.Width);
    }
    const QString label = QStringLiteral("%1 · %2").arg(slot.Identity.Slot).arg(slot.Module);
    Put(inoutGrid, row, slot.Start.X, label, slot.Sill == 0 ? QPalette::AlternateBase : QPalette::Highlight);
    inoutGrid.item(row, slot.Start.X)
        ->setToolTip(QStringLiteral("Facade %1, slot %2, sill %3 cm")
                         .arg(slot.Identity.Span)
                         .arg(slot.Identity.Slot)
                         .arg(slot.Sill));
}

class BuildingPreview final : public QDialog
{
public:
    explicit BuildingPreview(QWidget& inoutParent) : QDialog(&inoutParent)
    {
        setWindowTitle(QStringLiteral("Courtyard   /   Building trial"));
        resize(MINIMUM_WIDTH, MINIMUM_HEIGHT);
        QVBoxLayout* layout = new QVBoxLayout(this);
        QHBoxLayout* controls = new QHBoxLayout;
        layout->addLayout(controls);
        mExample->addItem(QStringLiteral("Obstruction and pending check"), static_cast<int>(Example::Conflict));
        mExample->addItem(QStringLiteral("Restore entrance"), static_cast<int>(Example::Repaired));
        mExample->addItem(QStringLiteral("Narrow the apron"), static_cast<int>(Example::Boundary));
        mExample->addItem(QStringLiteral("Switch behind lock"), static_cast<int>(Example::Locked));
        mExample->addItem(QStringLiteral("Disable door rule"), static_cast<int>(Example::Script));
        mExample->addItem(QStringLiteral("Remove required door"), static_cast<int>(Example::Missing));
        mExample->addItem(QStringLiteral("Add shortcut"), static_cast<int>(Example::Shortcut));
        mExample->addItem(QStringLiteral("Seed 23"), static_cast<int>(Example::Variation));
        mExample->addItem(QStringLiteral("Change shared windows"), static_cast<int>(Example::Windows));
        mExample->addItem(QStringLiteral("Add neighboring lot"), static_cast<int>(Example::Context));
        mExample->addItem(QStringLiteral("Misalign loop ports"), static_cast<int>(Example::Ports));
        mExample->addItem(QStringLiteral("Learn from disconnected rooms"), static_cast<int>(Example::Disconnected));
        mExample->addItem(QStringLiteral("Skip a route step"), static_cast<int>(Example::BrokenWalk));
        controls->addWidget(mExample, 1);
        controls->addWidget(mLinked);
        QPushButton* discard = new QPushButton(QStringLiteral("Discard"), this);
        controls->addWidget(discard);
        controls->addWidget(mPublish);
        layout->addWidget(mStatus);
        mStatus->setWordWrap(true);
        QHBoxLayout* views = new QHBoxLayout;
        layout->addLayout(views, 1);
        views->addWidget(mChecks);
        mChecks->setFixedWidth(CHECK_WIDTH);
        addView(*views, QStringLiteral("Candidate   /   pages −1 and 0"), *mPlan);
        addView(*views, QStringLiteral("Accepted World   /   floor modules"), *mWorld);
        layout->addWidget(mDetail);
        layout->addWidget(new QLabel(QStringLiteral("Numbers show rooms. D marks clearance, × an obstruction and • the "
                                                    "required walk. The last two rows show slot and module."),
                                     this));
        layout->addWidget(mTrial);
        mLinked->setChecked(true);
        mLinked->setObjectName(QStringLiteral("buildingLinked"));
        mTrial->setObjectName(QStringLiteral("buildingTrial"));
        mPlan->setObjectName(QStringLiteral("buildingCandidate"));
        mChecks->setObjectName(QStringLiteral("buildingChecks"));
        mStatus->setObjectName(QStringLiteral("buildingStatus"));
        mDetail->setObjectName(QStringLiteral("buildingSelection"));
        mPublish->setObjectName(QStringLiteral("buildingPublish"));
        mExample->setObjectName(QStringLiteral("buildingExample"));
        connect(mExample, &QComboBox::currentIndexChanged, this, [this] { stage(); });
        connect(mLinked, &QCheckBox::toggled, this, [this] { stage(); });
        connect(mChecks, &QListWidget::currentRowChanged, this, [this](int row) { selectDoor(row); });
        connect(mPlan, &QTableWidget::cellClicked, this, [this](int row, int column) {
            if (mStep == TrialStep::LocateObstruction)
            {
                recordGeometry({static_cast<uint16>(column), static_cast<uint16>(row)});
                if (mStep == TrialStep::LocateObstruction)
                {
                    return;
                }
            }
            if (mLinked->isChecked() == false)
            {
                return;
            }
            for (usize i = 0; i < mDraft.Input.Doors.GetSize(); ++i)
            {
                const PlanArea area = mDraft.Input.Doors[i].Clearance;
                if (column >= area.Start.X && column < area.Start.X + area.Width && row >= area.Start.Z &&
                    row < area.Start.Z + area.Depth)
                {
                    mChecks->setCurrentRow(static_cast<int>(i));
                    return;
                }
            }
        });
        connect(discard, &QPushButton::clicked, this, [this] {
            mSession.Discard();
            clearSelection();
            mStatus->setText(QStringLiteral("Draft discarded. Choose a new example to stage it."));
        });
        connect(mPublish, &QPushButton::clicked, this, [this] {
            if (mSession.Publish(mSession.GetRevision()) == GenerationStatus::Success)
            {
                drawWorld();
                mPublish->setEnabled(false);
                mStatus->setText(
                    QStringLiteral("Published candidate %1 to the trial World.").arg(mSession.GetRevision()));
            }
            else
            {
                mStatus->setText(QStringLiteral("Publication failed. Restage the example to retry."));
            }
        });
        if (mDraft.Prepare() == true && mSession.Stage(mDraft.Input) == GenerationStatus::Success &&
            mSession.Publish(mSession.GetRevision()) == GenerationStatus::Success)
        {
            drawWorld();
        }
        stage();
    }

private:
    void addView(QHBoxLayout& inoutViews, const QString& title, QTableWidget& inoutGrid)
    {
        QVBoxLayout* column = new QVBoxLayout;
        column->addWidget(new QLabel(title, this));
        column->addWidget(&inoutGrid);
        inoutViews.addLayout(column, 1);
    }

    void clearSelection()
    {
        mChecks->clear();
        mDetail->clear();
        mTrial->clear();
        mPlan->clearContents();
        mPlan->clearSpans();
        mPublish->setEnabled(false);
        mWrong = 0;
        mStep = TrialStep::Inactive;
    }

    void stage()
    {
        clearSelection();
        mDraft.Doors = DOORS;
        mDraft.Rooms = ROOMS;
        if (mDraft.Prepare() == false)
        {
            mSession.Discard();
            mStatus->setText(QStringLiteral("Terrain preparation failed. Reopen the trial to retry."));
            return;
        }
        BuildingInput& input = mDraft.Input;
        const Example example = static_cast<Example>(mExample->currentData().toInt());
        switch (example)
        {
            case Example::Conflict:
                input.Obstacles = {&OBSTRUCTION, 1};
                mDraft.Doors[1].HasEvidence = false;
                break;
            case Example::Repaired:
                break;
            case Example::Boundary:
                mDraft.Rooms[0].Area.Width = 1;
                break;
            case Example::Locked:
                input.Action.At = GOAL;
                break;
            case Example::Script:
                input.Action.CanUnlock = false;
                ++input.Action.Revision;
                break;
            case Example::Missing:
                mDraft.Doors[1] = DOORS.GetLast();
                input.Doors = {mDraft.Doors.GetData(), DOOR_COUNT - 1};
                break;
            case Example::Shortcut:
                mDraft.AddShortcut();
                break;
            case Example::Variation:
                input.Seed = ALTERNATE_SEED;
                break;
            case Example::Windows:
                input.Facade.SharedWindow = EDITED_WINDOW;
                break;
            case Example::Ports:
                mDraft.MoveLoopPorts();
                break;
            case Example::Disconnected:
                mDraft.ApplyExample(false);
                break;
            case Example::BrokenWalk:
                // Remove the intermediate entrance step without changing the shell.
                for (usize i = 0; i < input.Sketch.GetSize() - 1; ++i)
                {
                    mBrokenWalk[i] = input.Sketch[i == 0 ? 0 : i + 1];
                }
                input.Sketch = {mBrokenWalk.GetData(), input.Sketch.GetSize() - 1};
                break;
            case Example::Context:
                input.Context = {&NEIGHBOR, 1};
                break;
        }
        const GenerationStatus status = mSession.Stage(input);
        const BuildingPlan& plan = mSession.GetPreview();
        mPublish->setEnabled(status == GenerationStatus::Success);
        QString message = status == GenerationStatus::Success
                              ? QStringLiteral("Ready to publish.")
                              : QStringLiteral("Choose Restore entrance to repair this candidate.");
        if (plan.Failure == PlanFailure::Adjacency)
        {
            message = QStringLiteral("%1 opening between rooms %2 and %3. Restore the authored door program.")
                          .arg(example == Example::Missing ? QStringLiteral("Missing") : QStringLiteral("Unexpected"))
                          .arg(plan.Subject)
                          .arg(plan.Related);
        }
        if (plan.Failure == PlanFailure::Action)
        {
            message =
                QStringLiteral("Action %1 in room %2 cannot open the gate. Restore the switch position and door rule.")
                    .arg(plan.Subject)
                    .arg(plan.Related);
        }
        if (example == Example::Disconnected && plan.Failure == PlanFailure::Action)
        {
            message = QStringLiteral("Action %1 in room %2 is unreachable. Restore a link to the south room.")
                          .arg(plan.Subject)
                          .arg(plan.Related);
        }
        if (plan.Failure == PlanFailure::Route)
        {
            message = QStringLiteral("Invalid route step at (%1, %2). Restore the step through the entrance.")
                          .arg(plan.Conflict.X)
                          .arg(plan.Conflict.Z);
        }
        if (plan.Failure == PlanFailure::Door)
        {
            message = QStringLiteral("Restore entrance to clear door %1 at (%2, %3).")
                          .arg(plan.Subject)
                          .arg(plan.Conflict.X)
                          .arg(plan.Conflict.Z);
        }
        if (example == Example::Conflict && plan.Failure == PlanFailure::Door)
        {
            message =
                QStringLiteral("An obstruction and a missing check prevent publication. Restore entrance to repair.");
        }
        if (example == Example::Ports)
        {
            message = QStringLiteral("Ports 13 and 15 enter the courtyard. Move both back to column 10.");
        }
        mStatus->setText(QStringLiteral("Candidate %1   ·   Seed %2   ·   %3")
                             .arg(mSession.GetRevision())
                             .arg(input.Seed)
                             .arg(message));
        for (usize i = 0; i < plan.Checks.GetSize(); ++i)
        {
            mChecks->addItem(QStringLiteral("Door %1    %2").arg(input.Doors[i].Id).arg(GetEvidence(plan.Checks[i])));
        }
        drawPlan(0);
        if (example == Example::Conflict && plan.Failure == PlanFailure::Door)
        {
            mStep = TrialStep::FindBlocked;
            mTrial->setText(
                QStringLiteral("Select the door that needs an edit, then the door that still needs evidence."));
            mStarted = foundation::time::Now();
        }
    }

    void selectDoor(int row)
    {
        if (row < 0)
        {
            return;
        }
        const usize index = static_cast<usize>(row);
        const BuildingPlan& plan = mSession.GetPreview();
        const PlanDoor& door = mDraft.Input.Doors[index];
        const Clearance check = plan.Checks[index];
        if (mLinked->isChecked() == true)
        {
            drawPlan(door.Id);
            const PlanArea area = door.Clearance;
            const PlanCell& first = *plan.Find(area.Start);
            const PlanCell& last = *plan.Find({static_cast<uint16>(area.Start.X + area.Width - 1), area.Start.Z});
            mDetail->setText(
                QStringLiteral("Candidate %1   /   Door %2   /   %3   /   %4 × %5 at (%6, %7)   /   pages %8 to %9")
                    .arg(mSession.GetRevision())
                    .arg(door.Id)
                    .arg(GetEvidence(check))
                    .arg(area.Width)
                    .arg(area.Depth)
                    .arg(area.Start.X)
                    .arg(area.Start.Z)
                    .arg(first.Page.X)
                    .arg(last.Page.X));
        }
        if (mStep == TrialStep::FindBlocked && check == Clearance::Blocked)
        {
            mStep = TrialStep::FindPending;
            mTrial->setText(QStringLiteral("Now select the door that needs evidence."));
        }
        else if (mStep == TrialStep::FindPending && check == Clearance::Pending)
        {
            mStep = TrialStep::LocateObstruction;
            mTrial->setText(QStringLiteral("Click the obstructed cell in the candidate plan to finish."));
        }
        else if (mStep == TrialStep::FindBlocked || mStep == TrialStep::FindPending)
        {
            ++mWrong;
        }
    }

    void recordGeometry(PlanPoint point)
    {
        const PlanPoint conflict = mSession.GetPreview().Conflict;
        if (point != conflict)
        {
            ++mWrong;
            mTrial->setText(QStringLiteral("That cell is clear. Click the obstruction in the candidate plan."));
            return;
        }
        mStep = TrialStep::Inactive;
        const bool isLinked = mLinked->isChecked();
        QString& result = isLinked == true ? mLinkedResult : mListResult;
        result = QStringLiteral("%1   /   %2 ms   /   %3")
                     .arg(isLinked == true ? QStringLiteral("Linked") : QStringLiteral("List"))
                     .arg((foundation::time::Now().Nanoseconds - mStarted.Nanoseconds) / NS_PER_MS)
                     .arg(mWrong == 1 ? QStringLiteral("1 wrong selection")
                                      : QStringLiteral("%1 wrong selections").arg(mWrong));
        mTrial->setText(mLinkedResult.isEmpty() == true || mListResult.isEmpty() == true
                            ? result
                            : mLinkedResult + QStringLiteral("      ·      ") + mListResult);
    }

    void drawPlan(uint16 selected)
    {
        const BuildingPlan& plan = mSession.GetPreview();
        mPlan->clearSpans();
        for (uint16 z = 0; z < ROWS; ++z)
        {
            for (uint16 x = 0; x < COLUMNS; ++x)
            {
                const PlanCell* cellOrNull = plan.Find({x, z});
                if (cellOrNull == nullptr)
                {
                    continue;
                }
                const PlanCell& cell = *cellOrNull;
                QString label = cell.Room == 0 ? QString{} : QString::number(cell.Room);
                QPalette::ColorRole role = cell.Room == 0 ? QPalette::Window : QPalette::Base;
                if (cell.IsRoute == true)
                {
                    label = QStringLiteral("•");
                    role = QPalette::AlternateBase;
                }
                for (const PlanDoor& door : mDraft.Input.Doors)
                {
                    const PlanArea area = door.Clearance;
                    if (x >= area.Start.X && x < area.Start.X + area.Width && z >= area.Start.Z &&
                        z < area.Start.Z + area.Depth)
                    {
                        label = cell.IsBlocked == true || cell.Room == 0 ? QStringLiteral("×") : QStringLiteral("D");
                        role = door.Id == selected ? QPalette::Highlight : QPalette::Midlight;
                    }
                }
                Put(*mPlan, z, x, label, role);
                mPlan->item(z, x)->setToolTip(
                    QStringLiteral("Page %1, room %2, module %3").arg(cell.Page.X).arg(cell.Room).arg(cell.Module));
            }
        }
        for (const FacadeSlot& slot : plan.Slots)
        {
            DrawSlot(*mPlan, slot);
        }
    }

    void drawWorld()
    {
        mWorld->clearContents();
        mWorld->clearSpans();
        for (const Placement& placement : mSession.GetActive().Placements.GetValues())
        {
            const FacadeSlot& shape = placement.Shape;
            if (placement.Room == 0)
            {
                DrawSlot(*mWorld, shape);
            }
            else
            {
                Put(*mWorld,
                    shape.Start.Z,
                    shape.Start.X,
                    QString::number(shape.Module),
                    shape.Module == TIMBER ? QPalette::Midlight : QPalette::Base);
            }
        }
    }

    Courtyard mDraft;
    foundation::StaticArray<PlanPoint, MAX_BUILDING_CELLS> mBrokenWalk{};
    BuildingSession mSession;
    QComboBox* mExample = new QComboBox(this);
    QCheckBox* mLinked = new QCheckBox(QStringLiteral("Link plan and checks"), this);
    QPushButton* mPublish = new QPushButton(QStringLiteral("Accept"), this);
    QLabel* mStatus = new QLabel(this);
    QLabel* mDetail = new QLabel(this);
    QLabel* mTrial = new QLabel(this);
    QListWidget* mChecks = new QListWidget(this);
    QTableWidget* mPlan = MakeGrid(*this);
    QTableWidget* mWorld = MakeGrid(*this);
    foundation::time::Timestamp mStarted;
    int mWrong = 0;
    TrialStep mStep = TrialStep::Inactive;
    QString mLinkedResult;
    QString mListResult;
};
} // namespace

QDialog* CreateBuildingPreview(QWidget& inoutParent)
{
    return new BuildingPreview(inoutParent);
}
} // namespace ludus::editor
