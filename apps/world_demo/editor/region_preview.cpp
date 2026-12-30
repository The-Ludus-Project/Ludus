#include "internal/region_preview.h"
#include "internal/plan_grid.h"
#include "region/crossing.h"
#include "region/region_world.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPalette>
#include <QPushButton>
#include <QStringList>
#include <QTableWidget>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace world_demo::region;
constexpr int MINIMUM_WIDTH = 1130;
constexpr int MINIMUM_HEIGHT = 860;
constexpr int ROW_PADDING = 2;
constexpr uint16 EQUAL_FRONTAGE = 2;

enum class Example : foundation::uint8
{
    Authored,
    Detour,
    Severed,
    FarOnly,
    NoCommon,
    Renamed,
    LostLot,
    Ambiguous,
    Missing,
    Landlocked,
    Overlap,
};

QString JoinInterfaces(const RegionInterfaceIds& ids)
{
    QStringList names;
    for (const uint16 id : ids)
    {
        if (id != 0)
        {
            names.append(QString::number(id));
        }
    }
    return names.join(QStringLiteral(", "));
}

QString DescribeSlot(uint16 slot)
{
    const PlanPoint point = GetPlanPoint(slot);
    return QStringLiteral("(%1, %2)").arg(point.X).arg(point.Z);
}

/// The broken rule, the authored input behind it and the next step.
QString Explain(const RegionPlan& plan)
{
    switch (plan.Failure)
    {
        case RegionFailure::None:
            break;
        case RegionFailure::Terrain:
            return QStringLiteral("Tile %1 does not match its neighbor or the region's terrain revision. Cook both "
                                  "tiles from one revision.")
                .arg(plan.Location);
        case RegionFailure::Corridor:
            if (plan.Subject == 0)
            {
                return QStringLiteral("Tile %1 has no road to (%2, %3). Open a path to it or move it.")
                    .arg(plan.Location)
                    .arg(plan.Conflict.X)
                    .arg(plan.Conflict.Z);
            }
            return QStringLiteral("Tile %1 cannot reach junction %2 at (%3, %4). Open a path to it or move it.")
                .arg(plan.Location)
                .arg(plan.Subject)
                .arg(plan.Conflict.X)
                .arg(plan.Conflict.Z);
        case RegionFailure::Boundary:
            return QStringLiteral("Tiles %1 and %2 have no common crossing. The west can use %3 and the east can use "
                                  "%4. Open one of them on both sides.")
                .arg(plan.Location)
                .arg(plan.Location + 1)
                .arg(JoinInterfaces(plan.WestInterfaces), JoinInterfaces(plan.EastInterfaces));
        case RegionFailure::Overlap:
            return QStringLiteral("The authored lot at %1 overlaps another or leaves the block at (%2, %3). Redraw it.")
                .arg(DescribeSlot(plan.Related))
                .arg(plan.Conflict.X)
                .arg(plan.Conflict.Z);
        case RegionFailure::Coverage:
            return QStringLiteral("No authored lot covers (%1, %2). Extend a lot over it.")
                .arg(plan.Conflict.X)
                .arg(plan.Conflict.Z);
        case RegionFailure::Frontage:
            return QStringLiteral("The parcel at %1 has %2 of the required edges on street %3. Extend the street, join "
                                  "the parcel to a lot or mark it as an interior.")
                .arg(DescribeSlot(plan.Related))
                .arg(plan.Frontage)
                .arg(plan.Subject);
        case RegionFailure::AnchorMissing:
            return QStringLiteral("No lot matches assignment %1 at anchor %2. Rebind it or relax its selector.")
                .arg(plan.Related)
                .arg(plan.Subject);
        case RegionFailure::AnchorAmbiguous:
            return QStringLiteral("Several lots match assignment %1 at anchor %2. Narrow its selector or name one lot.")
                .arg(plan.Related)
                .arg(plan.Subject);
        case RegionFailure::AnchorContested:
            return QStringLiteral("Assignment %1 at anchor %2 selects a lot that is already assigned. Narrow its "
                                  "selector.")
                .arg(plan.Related)
                .arg(plan.Subject);
    }
    return QStringLiteral("Planning stopped. Restore the authored region and stage it again.");
}

/// A plan of the region. Diagnostics give cells as (column, row), so both are numbered and every row stays visible.
QTableWidget* MakeRegionGrid(QWidget& inoutParent)
{
    QTableWidget* grid = MakePlanGrid(inoutParent, TILE_EDGE, COLUMNS);
    for (int row = 0; row < TILE_EDGE; ++row)
    {
        grid->setVerticalHeaderItem(row, new QTableWidgetItem(QString::number(row)));
    }
    const int rowHeight = grid->fontMetrics().height() + ROW_PADDING;
    grid->verticalHeader()->setMinimumSectionSize(rowHeight);
    grid->verticalHeader()->show();
    // The window grows for a taller or wider font, so no row needs scrolling and no scroll bar covers one.
    const QHeaderView& columns = *grid->horizontalHeader();
    const int frame = 2 * grid->frameWidth();
    grid->setMinimumSize(COLUMNS * columns.minimumSectionSize() + grid->verticalHeader()->sizeHint().width() + frame,
                         TILE_EDGE * rowHeight + columns.sizeHint().height() + frame);
    return grid;
}

class RegionPreview final : public QDialog
{
public:
    explicit RegionPreview(QWidget& inoutParent) : QDialog(&inoutParent)
    {
        setWindowTitle(QStringLiteral("Crossing   /   Regional trial"));
        resize(MINIMUM_WIDTH, MINIMUM_HEIGHT);
        QVBoxLayout* layout = new QVBoxLayout(this);
        QHBoxLayout* controls = new QHBoxLayout;
        layout->addLayout(controls);
        addExample(QStringLiteral("Authored region"), Example::Authored);
        addExample(QStringLiteral("Close a western road segment"), Example::Detour);
        addExample(QStringLiteral("Cut off the western junction"), Example::Severed);
        addExample(QStringLiteral("Leave one common crossing"), Example::FarOnly);
        addExample(QStringLiteral("Leave no common crossing"), Example::NoCommon);
        addExample(QStringLiteral("Widen lots, landmark by selector"), Example::Renamed);
        addExample(QStringLiteral("Widen lots, landmark by lot"), Example::LostLot);
        addExample(QStringLiteral("Two equal landmark lots"), Example::Ambiguous);
        addExample(QStringLiteral("No matching landmark lot"), Example::Missing);
        addExample(QStringLiteral("Shorten the street"), Example::Landlocked);
        addExample(QStringLiteral("Draw a lot over the notch"), Example::Overlap);
        controls->addWidget(mExample, 1);
        controls->addWidget(mEastFirst);
        controls->addWidget(mHold);
        controls->addWidget(mRestore);
        controls->addWidget(mPublish);
        layout->addWidget(mStatus);
        mStatus->setWordWrap(true);
        layout->addWidget(new QLabel(QStringLiteral("Candidate   /   tiles 0 and 1 meet at column 16"), this));
        layout->addWidget(mPlan, 1);
        layout->addWidget(new QLabel(QStringLiteral("Accepted World"), this));
        layout->addWidget(mWorldGrid, 1);
        layout->addWidget(mDetail);
        layout->addWidget(new QLabel(QStringLiteral("• road, = street, × closed, i interior, ★ landmark. Letters show "
                                                    "lots. A highlighted cell needs repair."),
                                     this));
        mExample->setObjectName(QStringLiteral("regionExample"));
        mEastFirst->setObjectName(QStringLiteral("regionEastFirst"));
        mHold->setObjectName(QStringLiteral("regionHold"));
        mRestore->setObjectName(QStringLiteral("regionRestore"));
        mPublish->setObjectName(QStringLiteral("regionPublish"));
        mStatus->setObjectName(QStringLiteral("regionStatus"));
        mDetail->setObjectName(QStringLiteral("regionWork"));
        mPlan->setObjectName(QStringLiteral("regionCandidate"));
        mWorldGrid->setObjectName(QStringLiteral("regionWorld"));
        connect(mExample, &QComboBox::currentIndexChanged, this, [this] { stage(); });
        connect(mEastFirst, &QCheckBox::toggled, this, [this] { stage(); });
        connect(mHold, &QCheckBox::toggled, this, [this] { stage(); });
        connect(mRestore, &QPushButton::clicked, this, [this] {
            mHold->setChecked(false);
            mExample->setCurrentIndex(0);
        });
        connect(mPublish, &QPushButton::clicked, this, [this] { publish(); });
        stage();
        publish();
    }

private:
    void addExample(const QString& name, Example example)
    {
        mExample->addItem(name, static_cast<int>(example));
    }

    void prepare(Example example)
    {
        switch (example)
        {
            case Example::Authored:
                break;
            case Example::Detour:
                mDraft.CloseWestSegment();
                break;
            case Example::Severed:
                mDraft.SeverWestJunction();
                break;
            case Example::FarOnly:
                mDraft.CloseNearCrossingFromEast();
                break;
            case Example::NoCommon:
                mDraft.CloseNearCrossingFromEast();
                mDraft.CloseFarCrossingFromWest();
                break;
            case Example::Renamed:
                mDraft.Input.Rule.MinimumFrontage = WIDE_FRONTAGE;
                break;
            case Example::LostLot:
                mDraft.Input.Rule.MinimumFrontage = WIDE_FRONTAGE;
                mDraft.BindLot(CORNER_LOT);
                break;
            case Example::Ambiguous:
                mDraft.Input.Rule.MinimumFrontage = EQUAL_FRONTAGE;
                mDraft.Assignment.MinimumFrontage = EQUAL_FRONTAGE;
                break;
            case Example::Missing:
                mDraft.Input.Rule.MinimumFrontage = EQUAL_FRONTAGE;
                break;
            case Example::Landlocked:
                mDraft.ShortenStreet();
                break;
            case Example::Overlap:
                mDraft.SplitByHand(false);
                break;
        }
    }

    void stage()
    {
        mPublish->setEnabled(false);
        mDetail->clear();
        if (mDraft.Prepare() == false)
        {
            mPlanner.Discard();
            mPlan->clearContents();
            mStatus->setText(QStringLiteral("Terrain preparation failed. Reopen the trial to retry."));
            return;
        }
        prepare(static_cast<Example>(mExample->currentData().toInt()));
        const bool isEastFirst = mEastFirst->isChecked();
        const usize first = isEastFirst == true ? 1 : 0;
        GenerationStatus status = mPlanner.TryBegin(mDraft.Input);
        const auto arrive = [&](usize tile) {
            if (status == GenerationStatus::Success)
            {
                status = mPlanner.TryArrive(mDraft.Tiles[tile]);
            }
            while (mPlanner.GetProgress() == RegionProgress::Working)
            {
                (void)mPlanner.Step();
            }
        };
        arrive(first);
        if (mHold->isChecked() == false && mPlanner.GetProgress() == RegionProgress::Waiting)
        {
            arrive(1 - first);
        }
        const RegionPlan& plan = mPlanner.GetPreview();
        const RegionProgress progress = mPlanner.GetProgress();
        QString message = Explain(plan);
        if (progress == RegionProgress::Ready)
        {
            message = QStringLiteral("Ready to accept. Crossing %1 suits both tiles.").arg(plan.Tiles[0].ExitInterface);
        }
        else if (progress == RegionProgress::Waiting)
        {
            message = QStringLiteral("Waiting for tile %1. The accepted World is unchanged.").arg(1 - first);
        }
        mPublish->setEnabled(progress == RegionProgress::Ready);
        mStatus->setText(QStringLiteral("Candidate %1   ·   %2").arg(mPlanner.GetRevision()).arg(message));
        const RegionWork& work = plan.Work;
        mDetail->setText(QStringLiteral("Stages performed %1   ·   reused %2   ·   search states %3   ·   largest step "
                                        "%4   ·   crossings ruled out %5")
                             .arg(work.Executed)
                             .arg(work.Reused)
                             .arg(work.SettledStates)
                             .arg(work.PeakUnitStates)
                             .arg(work.RejectedInterfaces));
        drawCandidate();
    }

    void publish()
    {
        if (mPlanner.TryPublish(mPlanner.GetRevision()) != GenerationStatus::Success)
        {
            mStatus->setText(QStringLiteral("The candidate was not accepted. Restore the authored region to retry."));
            return;
        }
        const RegionPlan& accepted = mPlanner.GetAccepted();
        mPublish->setEnabled(false);
        // Load the accepted products as the game does, in the chosen order.
        const usize first = mEastFirst->isChecked() == true ? 1 : 0;
        RegionWorld next;
        if (next.TryOpen(MakeManifest(accepted), START) == false ||
            next.TryLoadTile(accepted.Products[first]) == false ||
            next.TryLoadTile(accepted.Products[1 - first]) == false)
        {
            mStatus->setText(QStringLiteral("The accepted tiles could not be loaded. Reopen the trial to retry."));
            return;
        }
        mWorld = foundation::Move(next);
        mStatus->setText(QStringLiteral("Accepted candidate %1 into the trial World.").arg(mPlanner.GetRevision()));
        drawPlan(*mWorldGrid, accepted);
        for (const Placement& placement : mWorld.GetPlacements())
        {
            if (placement.Kind != PlacementKind::Road || placement.IsStreet == false)
            {
                continue;
            }
            mWorldGrid->item(placement.At.Z, placement.At.X)
                ->setToolTip(QStringLiteral("Street %1, tile %2").arg(STREET).arg(placement.Tile));
        }
    }

    void clear(QTableWidget& inoutGrid)
    {
        inoutGrid.clearContents();
        for (uint16 z = 0; z < TILE_EDGE; ++z)
        {
            for (uint16 x = 0; x < COLUMNS; ++x)
            {
                PutPlanCell(inoutGrid, z, x, {}, QPalette::Base);
            }
        }
    }

    // Lots come from the preview list, so they also show when a later rule fails.
    void drawPlan(QTableWidget& inoutGrid, const RegionPlan& plan)
    {
        clear(inoutGrid);
        char16_t letter = u'A';
        for (const RegionLot& lot : plan.Lots)
        {
            const bool isInterior = lot.Use == RegionLotUse::Interior;
            const QString name = isInterior == true ? QStringLiteral("i") : QString(QChar(letter));
            const QPalette::ColorRole role = (letter - u'A') % 2 == 0 ? QPalette::Midlight : QPalette::AlternateBase;
            letter = static_cast<char16_t>(letter + (isInterior == true ? 0 : 1));
            for (const PlanPoint cell : lot.Cells)
            {
                PutPlanCell(inoutGrid, cell.Z, cell.X, lot.Style != 0 ? QStringLiteral("★") : name, role);
                inoutGrid.item(cell.Z, cell.X)
                    ->setToolTip(QStringLiteral("Lot %1 of block %2, %3 street edges")
                                     .arg(lot.Identity.Slot)
                                     .arg(lot.Identity.Block)
                                     .arg(lot.Frontage));
            }
        }
        for (const RegionTile& tile : plan.Tiles)
        {
            for (const RegionRoad& road : tile.Roads)
            {
                PutPlanCell(inoutGrid,
                            road.At.Z,
                            road.At.X,
                            road.IsThrough == true ? QStringLiteral("•") : QStringLiteral("="),
                            QPalette::Mid);
            }
        }
    }

    void drawCandidate()
    {
        const RegionPlan& plan = mPlanner.GetPreview();
        drawPlan(*mPlan, plan);
        for (const PlanArea& area : mDraft.Input.Obstacles)
        {
            for (int z = area.Start.Z; z < area.Start.Z + area.Depth; ++z)
            {
                for (int x = area.Start.X; x < area.Start.X + area.Width; ++x)
                {
                    PutPlanCell(*mPlan, z, x, QStringLiteral("×"), QPalette::Dark);
                }
            }
        }
        if (plan.Tiles.IsEmpty() == true)
        {
            for (const RegionStop& stop : mDraft.Input.Stops)
            {
                PutPlanCell(*mPlan, stop.At.Z, stop.At.X, QStringLiteral("J"), QPalette::Mid);
            }
        }
        for (const RegionInterface& crossing : mDraft.Interfaces)
        {
            const auto isUsable = [&](const RegionInterfaceIds& ids) {
                bool isFound = false;
                for (const uint16 id : ids)
                {
                    isFound = isFound == true || id == crossing.Id;
                }
                return isFound;
            };
            const bool hasFailed = plan.Failure == RegionFailure::Boundary;
            const auto put = [&](int column, bool canUse) {
                const QPalette::ColorRole role =
                    hasFailed == true && canUse == false ? QPalette::Highlight : QPalette::Mid;
                PutPlanCell(*mPlan, crossing.Row, column, QString::number(crossing.Id), role);
                mPlan->item(crossing.Row, column)
                    ->setToolTip(hasFailed == true && canUse == false
                                     ? QStringLiteral("Crossing %1 is closed on this side").arg(crossing.Id)
                                     : QStringLiteral("Crossing %1").arg(crossing.Id));
            };
            const int column = (crossing.Boundary + 1) * TILE_EDGE;
            put(column - 1, isUsable(plan.WestInterfaces));
            put(column, isUsable(plan.EastInterfaces));
        }
        if (plan.Failure == RegionFailure::Corridor || plan.Failure == RegionFailure::Overlap ||
            plan.Failure == RegionFailure::Coverage || plan.Failure == RegionFailure::Frontage)
        {
            PutPlanCell(*mPlan, plan.Conflict.Z, plan.Conflict.X, QStringLiteral("!"), QPalette::Highlight);
        }
        for (const RegionAnchor& anchor : mDraft.Input.Anchors)
        {
            if (plan.Failure >= RegionFailure::AnchorMissing && anchor.Id == plan.Subject)
            {
                PutPlanCell(*mPlan, anchor.At.Z, anchor.At.X, QStringLiteral("!"), QPalette::Highlight);
            }
        }
    }

    Crossing mDraft;
    MemoryGenerationCacheStore mCache{CACHE_LIMITS};
    RegionPlanner mPlanner{mCache};
    RegionWorld mWorld;
    QComboBox* mExample = new QComboBox(this);
    QCheckBox* mEastFirst = new QCheckBox(QStringLiteral("East arrives first"), this);
    QCheckBox* mHold = new QCheckBox(QStringLiteral("Hold the second tile"), this);
    QPushButton* mRestore = new QPushButton(QStringLiteral("Restore"), this);
    QPushButton* mPublish = new QPushButton(QStringLiteral("Accept"), this);
    QLabel* mStatus = new QLabel(this);
    QLabel* mDetail = new QLabel(this);
    QTableWidget* mPlan = MakeRegionGrid(*this);
    QTableWidget* mWorldGrid = MakeRegionGrid(*this);
};
} // namespace

QDialog* CreateRegionPreview(QWidget& inoutParent)
{
    return new RegionPreview(inoutParent);
}
} // namespace ludus::editor
