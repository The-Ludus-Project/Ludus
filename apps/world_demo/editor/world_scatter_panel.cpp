#include "internal/world_scatter_panel.h"

#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

#include <string_view>

namespace ludus::editor
{
namespace
{
namespace procedural = content::procedural;
using foundation::float64;
using foundation::int32;
using foundation::uint16;
using foundation::uint64;
using foundation::usize;
using procedural::GenerationStageOutcome;
using procedural::GenerationStageRecord;
using procedural::GenerationStatus;
using procedural::ScatterChange;
using procedural::ScatterChangeKind;
using procedural::ScatterDecisionCounts;
using procedural::ScatterDecisionRule;
using procedural::ScatterEvidenceSource;
using procedural::ScatterIdentity;
using procedural::ScatterLayerEvidence;
using procedural::ScatterLockConflict;
using procedural::ScatterOverrideConflict;
using procedural::ScatterOverrideProperty;
using procedural::ScatterPlacement;
using procedural::ScatterQualityComparison;

/// Placement list columns.
constexpr int32 PLACEMENT_COLUMN = 0;
constexpr int32 POSITION_COLUMN = 1;
constexpr int32 VARIANT_COLUMN = 2;
constexpr int32 ROTATION_COLUMN = 3;
constexpr int32 SCALE_COLUMN = 4;
constexpr int32 OVERRIDE_COLUMN = 5;
/// Conflict list columns.
constexpr int32 CONFLICT_PLACEMENT_COLUMN = 0;
constexpr int32 CONFLICT_PROPERTY_COLUMN = 1;
constexpr int32 CONFLICT_AUTHORED_COLUMN = 2;
constexpr int32 CONFLICT_CANDIDATE_COLUMN = 3;
/// Trace list columns.
/// Layer quality list columns; a layer's child rows show a changed placement, its change and its rule.
constexpr int32 QUALITY_LAYER_COLUMN = 0;
constexpr int32 QUALITY_ACCEPTED_COLUMN = 1;
constexpr int32 QUALITY_CANDIDATE_COLUMN = 2;

constexpr int32 TRACE_ROOM_COLUMN = 0;
constexpr int32 TRACE_LAYER_COLUMN = 1;
constexpr int32 TRACE_OUTCOME_COLUMN = 2;
/// Rotation units per turn of a placement (1/65536 turns), and degrees per turn for display.
constexpr float64 ROTATION_UNITS_PER_TURN = 65536.0;
constexpr float64 DEGREES_PER_TURN = 360.0;
/// Largest rotation an override may hold: one unit short of a full turn.
constexpr int32 MAX_ROTATION = static_cast<int32>(ROTATION_UNITS_PER_TURN) - 1;
/// Decimals of a displayed rotation in degrees.
constexpr int32 ROTATION_DECIMALS = 1;
/// The smallest height a list keeps in a narrow sidebar.
constexpr int32 MIN_LIST_HEIGHT = 96;

[[nodiscard]] QJsonObject MakePlacementJson(const ScatterPlacement& placement)
{
    return {
        {QStringLiteral("layer"), static_cast<int32>(placement.Identity.Layer)},
        {QStringLiteral("candidate"), static_cast<int32>(placement.Identity.Candidate)},
        {QStringLiteral("cell_x"), static_cast<int32>(placement.Identity.CellX)},
        {QStringLiteral("cell_y"), static_cast<int32>(placement.Identity.CellY)},
        {QStringLiteral("x"), placement.LatticeX},
        {QStringLiteral("y"), placement.LatticeY},
        {QStringLiteral("variant"), static_cast<qint64>(placement.Variant)},
        {QStringLiteral("rotation"), static_cast<int32>(placement.Rotation)},
        {QStringLiteral("scale"), static_cast<int32>(placement.Scale)},
    };
}

[[nodiscard]] QJsonArray MakePlacementsJson(const ScatterPlacement* placements, usize count)
{
    QJsonArray array;
    for (usize i = 0; i < count; ++i)
    {
        array.append(MakePlacementJson(placements[i]));
    }
    return array;
}

[[nodiscard]] QString MakeDigestText(const procedural::GenerationDigest& digest)
{
    return QString::fromLatin1(
        QByteArray(reinterpret_cast<const char*>(digest.Data), static_cast<qsizetype>(sizeof(digest.Data))).toHex());
}

[[nodiscard]] QString ToText(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

[[nodiscard]] QString DescribePosition(const ScatterPlacement& placement)
{
    return QStringLiteral("(%1, %2)").arg(placement.LatticeX).arg(placement.LatticeY);
}

[[nodiscard]] QString DescribeRotation(uint16 rotation)
{
    const float64 degrees = static_cast<float64>(rotation) * DEGREES_PER_TURN / ROTATION_UNITS_PER_TURN;
    return QStringLiteral("%1 (%2°)").arg(static_cast<int32>(rotation)).arg(degrees, 0, 'f', ROTATION_DECIMALS);
}

/// The stage counts of a trace, for status lines.
struct TraceCounts final
{
    usize Executed = 0;
    usize CacheHits = 0;
    usize Failed = 0;
};

[[nodiscard]] TraceCounts CountTrace(foundation::BorrowedView<const GenerationStageRecord> records)
{
    TraceCounts counts;
    for (const GenerationStageRecord& record : records)
    {
        counts.Executed += record.Outcome == GenerationStageOutcome::Executed ? 1 : 0;
        counts.CacheHits += record.Outcome == GenerationStageOutcome::CacheHit ? 1 : 0;
        counts.Failed += record.Outcome == GenerationStageOutcome::Failed ? 1 : 0;
    }
    return counts;
}

[[nodiscard]] QString DescribeTrace(const TraceCounts& counts)
{
    return QStringLiteral("%1 layer(s) ran and %2 came from the cache.").arg(counts.Executed).arg(counts.CacheHits);
}

/// Why staging failed, for an outcome other than Success and ConstraintFailed.
[[nodiscard]] QString DescribeStageFailure(GenerationStatus status)
{
    switch (status)
    {
        case GenerationStatus::InvalidInput:
            return QStringLiteral("The rooms' scatter recipes or overrides are invalid. Check the scatter, layer and "
                                  "variant entities of each room, then stage again.");
        case GenerationStatus::CapacityExceeded:
            return QStringLiteral("A scatter layer has more candidates than generation allows. Raise its cell size or "
                                  "lower its candidates per cell, then stage again.");
        case GenerationStatus::OutOfMemory:
            return QStringLiteral("There was not enough memory to stage a candidate. Close other Worlds, then stage "
                                  "again.");
        case GenerationStatus::SearchExhausted:
            return QStringLiteral("A scatter layer exhausted its bounded draws. Lower its candidates per cell, then "
                                  "stage again.");
        default:
            return QStringLiteral("The candidate could not be staged.");
    }
}
} // namespace

QString GetScatterPropertyLabel(ScatterOverrideProperty property)
{
    switch (property)
    {
        case ScatterOverrideProperty::Lock:
            return QStringLiteral("Override removed");
        case ScatterOverrideProperty::Presence:
            return QStringLiteral("Presence");
        case ScatterOverrideProperty::Position:
            return QStringLiteral("Position");
        case ScatterOverrideProperty::Variant:
            return QStringLiteral("Variant");
        case ScatterOverrideProperty::Rotation:
            return QStringLiteral("Rotation");
        case ScatterOverrideProperty::Scale:
            return QStringLiteral("Scale");
    }
    return QString();
}

QString DescribeScatterValue(ScatterOverrideProperty property, bool isPresent, const ScatterPlacement& placement)
{
    if (isPresent == false)
    {
        return property == ScatterOverrideProperty::Lock ? QStringLiteral("No override") : QStringLiteral("Absent");
    }
    switch (property)
    {
        case ScatterOverrideProperty::Lock:
        case ScatterOverrideProperty::Presence:
            return QStringLiteral("%1, variant %2, rotation %3, scale %4")
                .arg(DescribePosition(placement))
                .arg(placement.Variant)
                .arg(DescribeRotation(placement.Rotation))
                .arg(static_cast<int32>(placement.Scale));
        case ScatterOverrideProperty::Position:
            return DescribePosition(placement);
        case ScatterOverrideProperty::Variant:
            return QString::number(placement.Variant);
        case ScatterOverrideProperty::Rotation:
            return DescribeRotation(placement.Rotation);
        case ScatterOverrideProperty::Scale:
            return QString::number(static_cast<int32>(placement.Scale));
    }
    return QString();
}

QString DescribeScatterLockConflict(const ScatterLockConflict& conflict)
{
    if (conflict.IsMissing == false)
    {
        return QStringLiteral("Generated with other values");
    }
    switch (conflict.Decision.Rule)
    {
        case ScatterDecisionRule::CandidateIndex:
        case ScatterDecisionRule::CellOutsideRegion:
            return QStringLiteral("Not a candidate of its layer");
        case ScatterDecisionRule::OutsideRegion:
            return QStringLiteral("Outside the scatter region");
        case ScatterDecisionRule::KeepOut:
            return QStringLiteral("Inside keep-out %1 (a spawn point, exit or collision box)")
                .arg(conflict.Decision.KeepOut);
        case ScatterDecisionRule::LockOutsideRecipe:
            return QStringLiteral("Outside its cell, or variant or scale outside the layer's range");
        case ScatterDecisionRule::Conflict:
            return QStringLiteral("Too close to a higher-ranked override");
        case ScatterDecisionRule::ScopeRemoved:
            return QStringLiteral("Its room is no longer generated");
        case ScatterDecisionRule::LayerRemoved:
            return QStringLiteral("Its layer was removed");
        case ScatterDecisionRule::Accepted:
            break;
    }
    return QStringLiteral("Not generated");
}

QString DescribeScatterCounts(const ScatterDecisionCounts& counts)
{
    return QStringLiteral("%1 accepted (%2 locked); excluded: %3 keep-out, %4 thinned, %5 outside region, %6 lock "
                          "outside recipe")
        .arg(counts.Accepted)
        .arg(counts.AcceptedLocks)
        .arg(counts.KeepOut)
        .arg(counts.Conflict)
        .arg(counts.OutsideRegion)
        .arg(counts.LockOutsideRecipe);
}

QString DescribeScatterEvidence(const ScatterLayerEvidence& evidence)
{
    switch (evidence.Source)
    {
        case ScatterEvidenceSource::Executed:
            return QStringLiteral("%1 — ran in candidate %2")
                .arg(DescribeScatterCounts(evidence.Counts))
                .arg(evidence.Revision);
        case ScatterEvidenceSource::Reused:
            return QStringLiteral("%1 — reused from candidate %2")
                .arg(DescribeScatterCounts(evidence.Counts))
                .arg(evidence.Revision);
        case ScatterEvidenceSource::Missing:
            break;
    }
    return QStringLiteral("Not recorded: this layer came from a cache entry no stage of this session ran. Edit the "
                          "layer and stage it to count it.");
}

QJsonValue MakeScatterGenerationJson(const world_demo::RoomScatterGeneration& record)
{
    if (record.OverrideCount == 0 && record.HasAccepted == false)
    {
        return QJsonValue(QJsonValue::Undefined);
    }
    QJsonObject member{
        {QStringLiteral("version"), static_cast<qint64>(world_demo::SCATTER_GENERATION_RECORD_VERSION)},
        {QStringLiteral("overrides"), MakePlacementsJson(record.Overrides, record.OverrideCount)},
    };
    if (record.HasAccepted == true)
    {
        member.insert(QStringLiteral("accepted"),
                      QJsonObject{
                          {QStringLiteral("input"), MakeDigestText(record.Input)},
                          {QStringLiteral("digest"), MakeDigestText(record.Digest)},
                          {QStringLiteral("placements"), MakePlacementsJson(record.Placements, record.PlacementCount)},
                      });
    }
    return member;
}

WorldScatterPanel::WorldScatterPanel(QWidget* parentOrNull) : QWidget(parentOrNull)
{
    setObjectName(QStringLiteral("worldScatterPanel"));
    // The World tab widget sizes itself for every page, hidden tabs included, so the controls scroll instead of
    // setting the World window's minimum height (batch 45956714997: a small styled World grew to 826 px).
    QVBoxLayout* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    QScrollArea* scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("scatterScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    QWidget* content = new QWidget(scroll);
    QVBoxLayout* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    scroll->setWidget(content);
    outer->addWidget(scroll);

    mStatusOrNull = new QLabel(this);
    mStatusOrNull->setObjectName(QStringLiteral("scatterStatus"));
    mStatusOrNull->setTextFormat(Qt::PlainText);
    mStatusOrNull->setWordWrap(true);
    mStatusOrNull->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(mStatusOrNull);
    // What the game places for each room: its saved accepted placements, and whether they are current.
    mSavedStateOrNull = new QLabel(this);
    mSavedStateOrNull->setObjectName(QStringLiteral("scatterSavedState"));
    mSavedStateOrNull->setTextFormat(Qt::PlainText);
    mSavedStateOrNull->setWordWrap(true);
    mSavedStateOrNull->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(mSavedStateOrNull);

    QHBoxLayout* commands = new QHBoxLayout;
    mStageOrNull = new QPushButton(QStringLiteral("Stage Candidate"), this);
    mStageOrNull->setObjectName(QStringLiteral("scatterStage"));
    mStageOrNull->setToolTip(QStringLiteral("Generate every room with the current overrides. The accepted "
                                            "placements stay unchanged until you publish."));
    mPublishOrNull = new QPushButton(QStringLiteral("Publish"), this);
    mPublishOrNull->setObjectName(QStringLiteral("scatterPublish"));
    mPublishOrNull->setToolTip(QStringLiteral("Accept the pending candidate. It is refused if the overrides or "
                                              "recipes changed after it was staged."));
    mRejectOrNull = new QPushButton(QStringLiteral("Reject"), this);
    mRejectOrNull->setObjectName(QStringLiteral("scatterReject"));
    mRejectOrNull->setToolTip(QStringLiteral("Discard the pending candidate and keep the accepted placements."));
    for (QPushButton* button : {mStageOrNull, mPublishOrNull, mRejectOrNull})
    {
        button->setProperty("density", QStringLiteral("compact"));
        button->setMinimumHeight(button->sizeHint().height());
        commands->addWidget(button);
    }
    layout->addLayout(commands);

    mPlacementsOrNull = new QTreeWidget(this);
    mPlacementsOrNull->setObjectName(QStringLiteral("scatterPlacements"));
    mPlacementsOrNull->setAccessibleName(QStringLiteral("Accepted scatter placements"));
    mPlacementsOrNull->setHeaderLabels({QStringLiteral("Placement"),
                                        QStringLiteral("Position"),
                                        QStringLiteral("Variant"),
                                        QStringLiteral("Rotation"),
                                        QStringLiteral("Scale"),
                                        QStringLiteral("Override")});
    mPlacementsOrNull->setRootIsDecorated(false);
    mPlacementsOrNull->setItemsExpandable(false);
    mPlacementsOrNull->setAllColumnsShowFocus(true);
    mPlacementsOrNull->setMinimumHeight(MIN_LIST_HEIGHT);
    mPlacementsOrNull->setTextElideMode(Qt::ElideMiddle);
    mPlacementsOrNull->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    layout->addWidget(mPlacementsOrNull, 1);

    mOverrideOrNull = new QGroupBox(QStringLiteral("Override"), this);
    mOverrideOrNull->setObjectName(QStringLiteral("scatterOverride"));
    QFormLayout* form = new QFormLayout(mOverrideOrNull);
    const auto makeSpin = [this, form](const QString& key, const QString& label) {
        QSpinBox* spin = new QSpinBox(mOverrideOrNull);
        spin->setObjectName(QStringLiteral("scatterOverride:") + key);
        spin->setAccessibleName(label);
        form->addRow(label, spin);
        return spin;
    };
    mPositionXOrNull = makeSpin(QStringLiteral("x"), QStringLiteral("Position X"));
    mPositionYOrNull = makeSpin(QStringLiteral("y"), QStringLiteral("Position Y"));
    mVariantOrNull = makeSpin(QStringLiteral("variant"), QStringLiteral("Variant"));
    mRotationOrNull = makeSpin(QStringLiteral("rotation"), QStringLiteral("Rotation"));
    mRotationOrNull->setRange(0, MAX_ROTATION);
    mRotationOrNull->setToolTip(QStringLiteral("In 1/65536 turns."));
    mScaleOrNull = makeSpin(QStringLiteral("scale"), QStringLiteral("Scale"));
    mScaleOrNull->setToolTip(QStringLiteral("In thousandths of the variant's authored size, within the layer's "
                                            "range."));
    mPositionXOrNull->setToolTip(QStringLiteral("In lattice units, within the placement's cell."));
    mPositionYOrNull->setToolTip(mPositionXOrNull->toolTip());
    QHBoxLayout* overrideCommands = new QHBoxLayout;
    mApplyOverrideOrNull = new QPushButton(QStringLiteral("Apply Override"), mOverrideOrNull);
    mApplyOverrideOrNull->setObjectName(QStringLiteral("scatterApplyOverride"));
    mApplyOverrideOrNull->setToolTip(QStringLiteral("Lock the selected placement at these values. Stage a candidate "
                                                    "to generate them."));
    mRemoveOverrideOrNull = new QPushButton(QStringLiteral("Remove Override"), mOverrideOrNull);
    mRemoveOverrideOrNull->setObjectName(QStringLiteral("scatterRemoveOverride"));
    mRemoveOverrideOrNull->setToolTip(QStringLiteral("Let generation choose the selected placement's values again."));
    for (QPushButton* button : {mApplyOverrideOrNull, mRemoveOverrideOrNull})
    {
        button->setProperty("density", QStringLiteral("compact"));
        button->setMinimumHeight(button->sizeHint().height());
        overrideCommands->addWidget(button);
    }
    form->addRow(overrideCommands);
    layout->addWidget(mOverrideOrNull);

    // The conflict area stays next to the commands that caused it, so the refusal and its repair are where the
    // author acted (AGENTS.md: report rejected edits in the surface where the user acted).
    mConflictsOrNull = new QFrame(this);
    mConflictsOrNull->setObjectName(QStringLiteral("scatterConflicts"));
    mConflictsOrNull->setFrameShape(QFrame::StyledPanel);
    QVBoxLayout* conflicts = new QVBoxLayout(mConflictsOrNull);
    mConflictMessageOrNull = new QLabel(mConflictsOrNull);
    mConflictMessageOrNull->setObjectName(QStringLiteral("scatterConflictMessage"));
    mConflictMessageOrNull->setTextFormat(Qt::PlainText);
    mConflictMessageOrNull->setWordWrap(true);
    mConflictMessageOrNull->setTextInteractionFlags(Qt::TextSelectableByMouse);
    conflicts->addWidget(mConflictMessageOrNull);
    mConflictListOrNull = new QTreeWidget(mConflictsOrNull);
    mConflictListOrNull->setObjectName(QStringLiteral("scatterConflictList"));
    mConflictListOrNull->setAccessibleName(QStringLiteral("Scatter override conflicts"));
    mConflictListOrNull->setHeaderLabels({QStringLiteral("Placement"),
                                          QStringLiteral("Property"),
                                          QStringLiteral("Authored"),
                                          QStringLiteral("Candidate")});
    mConflictListOrNull->setRootIsDecorated(false);
    mConflictListOrNull->setItemsExpandable(false);
    mConflictListOrNull->setAllColumnsShowFocus(true);
    mConflictListOrNull->setTextElideMode(Qt::ElideMiddle);
    mConflictListOrNull->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    conflicts->addWidget(mConflictListOrNull);
    QHBoxLayout* repairs = new QHBoxLayout;
    mRetryOrNull = new QPushButton(QStringLiteral("Keep Authored Values and Retry"), mConflictsOrNull);
    mRetryOrNull->setObjectName(QStringLiteral("scatterRetry"));
    mRetryOrNull->setToolTip(QStringLiteral("Stage the current overrides and publish them. Only the edited layers "
                                            "run again; every other layer comes from the cache."));
    mRejectProposalOrNull = new QPushButton(QStringLiteral("Reject Proposal"), mConflictsOrNull);
    mRejectProposalOrNull->setObjectName(QStringLiteral("scatterRejectProposal"));
    mRejectProposalOrNull->setToolTip(QStringLiteral("Discard the candidate. The accepted placements and your "
                                                     "overrides stay as they are."));
    for (QPushButton* button : {mRetryOrNull, mRejectProposalOrNull})
    {
        button->setProperty("density", QStringLiteral("compact"));
        button->setMinimumHeight(button->sizeHint().height());
        repairs->addWidget(button);
    }
    conflicts->addLayout(repairs);
    layout->addWidget(mConflictsOrNull);

    mCandidateOrNull = new QLabel(this);
    mCandidateOrNull->setObjectName(QStringLiteral("scatterCandidate"));
    mCandidateOrNull->setTextFormat(Qt::PlainText);
    mCandidateOrNull->setWordWrap(true);
    mCandidateOrNull->setProperty("visualRole", QStringLiteral("secondary"));
    layout->addWidget(mCandidateOrNull);
    mQualityOrNull = new QTreeWidget(this);
    mQualityOrNull->setObjectName(QStringLiteral("scatterQuality"));
    mQualityOrNull->setAccessibleName(QStringLiteral("Scatter layer quality"));
    mQualityOrNull->setHeaderLabels({QStringLiteral("Layer"), QStringLiteral("Accepted"), QStringLiteral("Candidate")});
    mQualityOrNull->setToolTip(QStringLiteral("Each layer's candidates by the rule that decided them, accepted beside "
                                              "the candidate. Expand a layer to see its changed placements; select "
                                              "one to see the rule responsible."));
    mQualityOrNull->setAllColumnsShowFocus(true);
    mQualityOrNull->setTextElideMode(Qt::ElideMiddle);
    mQualityOrNull->setMinimumHeight(MIN_LIST_HEIGHT);
    mQualityOrNull->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    layout->addWidget(mQualityOrNull);
    mQualityDetailOrNull = new QLabel(this);
    mQualityDetailOrNull->setObjectName(QStringLiteral("scatterQualityDetail"));
    mQualityDetailOrNull->setTextFormat(Qt::PlainText);
    mQualityDetailOrNull->setWordWrap(true);
    mQualityDetailOrNull->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mQualityDetailOrNull->setProperty("visualRole", QStringLiteral("secondary"));
    layout->addWidget(mQualityDetailOrNull);
    mTraceOrNull = new QTreeWidget(this);
    mTraceOrNull->setObjectName(QStringLiteral("scatterTrace"));
    mTraceOrNull->setAccessibleName(QStringLiteral("Scatter stage evaluations"));
    mTraceOrNull->setHeaderLabels({QStringLiteral("Room"), QStringLiteral("Layer"), QStringLiteral("Outcome")});
    mTraceOrNull->setRootIsDecorated(false);
    mTraceOrNull->setItemsExpandable(false);
    mTraceOrNull->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    layout->addWidget(mTraceOrNull);

    connect(mStageOrNull, &QPushButton::clicked, this, &WorldScatterPanel::stage);
    connect(mPublishOrNull, &QPushButton::clicked, this, &WorldScatterPanel::publish);
    connect(mRejectOrNull, &QPushButton::clicked, this, &WorldScatterPanel::reject);
    connect(mRetryOrNull, &QPushButton::clicked, this, &WorldScatterPanel::retry);
    connect(mRejectProposalOrNull, &QPushButton::clicked, this, &WorldScatterPanel::reject);
    connect(mApplyOverrideOrNull, &QPushButton::clicked, this, &WorldScatterPanel::applyOverride);
    connect(mRemoveOverrideOrNull, &QPushButton::clicked, this, &WorldScatterPanel::removeOverride);
    connect(mPlacementsOrNull, &QTreeWidget::itemSelectionChanged, this, &WorldScatterPanel::selectionChanged);
    connect(mConflictListOrNull,
            &QTreeWidget::itemSelectionChanged,
            this,
            &WorldScatterPanel::conflictSelectionChanged);
    connect(mQualityOrNull, &QTreeWidget::itemSelectionChanged, this, &WorldScatterPanel::qualitySelectionChanged);
    showStatus(QStringLiteral("Open a World-demo room with scatter to generate it."));
    refresh();
}

bool WorldScatterPanel::SetRooms(const QVector<world_demo::Level>& levels, const QStringList& sources)
{
    usize failed = 0;
    const usize previousRooms = mSession.GetRoomCount();
    const uint64 previousRevision = mSession.GetAcceptedRevision();
    if (mSession.TrySetRooms({levels.constData(), static_cast<usize>(levels.size())}, failed) == false)
    {
        const QString source = failed < static_cast<usize>(sources.size()) ? sources[static_cast<qsizetype>(failed)]
                                                                           : QStringLiteral("a room");
        showStatus(QStringLiteral("The scatter of %1 cannot be generated: its room is not in the World demo's room "
                                  "catalog, repeats another room, or its scatter recipe is out of range. Fix its "
                                  "scatter entities; the previous rooms are still shown.")
                       .arg(source));
        refresh();
        return false;
    }
    if (mSession.GetRoomCount() == 0)
    {
        showStatus(QStringLiteral("No World-demo room with scatter is open."));
    }
    else if (mSession.GetAcceptedRevision() != previousRevision)
    {
        showStatus(QStringLiteral("The saved accepted placements regenerate from the rooms' recipes and overrides, so "
                                  "they are accepted again (revision %1).")
                       .arg(mSession.GetAcceptedRevision()));
    }
    else if (mSession.GetAcceptedRevision() == 0 && previousRooms != mSession.GetRoomCount())
    {
        showStatus(QStringLiteral("%1 room(s) ready. Stage a candidate, then publish it to accept the generated "
                                  "placements.")
                       .arg(mSession.GetRoomCount()));
    }
    refresh();
    return true;
}

void WorldScatterPanel::SetSiblingRooms(QVector<world_demo::Level> levels, QStringList sources)
{
    mSiblingLevels = foundation::Move(levels);
    mSiblingSources = foundation::Move(sources);
}

bool WorldScatterPanel::SetOpenRoom(const world_demo::Level& level, const QString& source)
{
    QVector<world_demo::Level> levels{level};
    QStringList sources{source};
    const uint16 openRoom = world_demo::FindCatalogRoom(level.Document, level.Id.View());
    mOpenRoom = openRoom;
    for (qsizetype index = 0; index < mSiblingLevels.size(); ++index)
    {
        const world_demo::Level& sibling = mSiblingLevels[index];
        if (sibling.HasScatter == true && world_demo::FindCatalogRoom(sibling.Document, sibling.Id.View()) != openRoom)
        {
            levels.append(sibling);
            sources.append(mSiblingSources.value(index));
        }
    }
    return SetRooms(levels, sources);
}

void WorldScatterPanel::ShowRoomsUnavailable(const QString& reason)
{
    showStatus(reason);
}

bool WorldScatterPanel::TryGetOpenRoomRecord(world_demo::RoomScatterGeneration& outRecord) const
{
    for (usize index = 0; index < mSession.GetRoomCount() && mOpenRoom != 0; ++index)
    {
        if (mSession.GetRecipe(index).Room == mOpenRoom)
        {
            return mSession.GetRoomRecord(index, outRecord);
        }
    }
    return false;
}

void WorldScatterPanel::ShowRecordRefused(const QString& reason)
{
    showStatus(reason);
}

bool WorldScatterPanel::canOverrideRoom(uint16 room) const
{
    return mOpenRoom == 0 || room == mOpenRoom;
}

void WorldScatterPanel::refreshSavedState()
{
    QStringList lines;
    for (usize index = 0; index < mSession.GetRoomCount(); ++index)
    {
        const QString room = ToText(mSession.GetLevel(index).Id.View());
        switch (mSession.GetSavedState(index))
        {
            case SavedScatterState::None:
                lines.append(QStringLiteral("%1: the game generates its scatter; publish to save accepted "
                                            "placements with the World.")
                                 .arg(room));
                break;
            case SavedScatterState::Current:
                lines.append(QStringLiteral("%1: the game places the saved accepted placements.").arg(room));
                break;
            case SavedScatterState::Unpublished:
                lines.append(QStringLiteral("%1: the recipe or overrides changed since publication. The game places "
                                            "the saved accepted placements until you stage and publish again.")
                                 .arg(room));
                break;
            case SavedScatterState::OutOfDate:
                lines.append(QStringLiteral("%1: the saved accepted placements no longer regenerate from the room's "
                                            "recipe and overrides. The game still places them; stage and publish to "
                                            "replace them.")
                                 .arg(room));
                break;
            case SavedScatterState::Unloadable:
                lines.append(QStringLiteral("%1: the saved accepted placements no longer fit the room's scatter "
                                            "layers, so the game cannot load the room. Stage and publish to replace "
                                            "them, then save.")
                                 .arg(room));
                break;
        }
    }
    mSavedStateOrNull->setText(lines.join(QLatin1Char('\n')));
    mSavedStateOrNull->setVisible(lines.isEmpty() == false);
}

QString WorldScatterPanel::describeRoom(uint16 room) const
{
    for (usize index = 0; index < mSession.GetRoomCount(); ++index)
    {
        if (mSession.GetRecipe(index).Room == room)
        {
            return ToText(mSession.GetLevel(index).Id.View());
        }
    }
    return QStringLiteral("room %1").arg(static_cast<int32>(room));
}

QString WorldScatterPanel::describeLayer(ScatterLayerKey key) const
{
    for (usize index = 0; index < mSession.GetRoomCount(); ++index)
    {
        if (mSession.GetRecipe(index).Room != key.Room)
        {
            continue;
        }
        const world_demo::RoomScatter& scatter = mSession.GetLevel(index).Scatter;
        for (usize authored = 0; authored < scatter.LayerCount; ++authored)
        {
            if (scatter.Layers[authored].Layer == key.Layer)
            {
                return ToText(scatter.Layers[authored].Id.View());
            }
        }
        // The accepted placements and the overrides keep the layer's authored number after its recipe is gone.
        return QStringLiteral("layer %1 (removed)").arg(static_cast<int32>(key.Layer));
    }
    return QStringLiteral("layer %1").arg(static_cast<int32>(key.Layer));
}

QString WorldScatterPanel::DescribePlacement(ScatterIdentity identity) const
{
    return QStringLiteral("%1 · %2 · cell (%3, %4) · #%5")
        .arg(describeRoom(identity.Room), describeLayer({ .Room = identity.Room, .Layer = identity.Layer }))
        .arg(static_cast<int32>(identity.CellX))
        .arg(static_cast<int32>(identity.CellY))
        .arg(static_cast<int32>(identity.Candidate));
}

void WorldScatterPanel::stage()
{
    mIsStaleRefusal = false;
    const GenerationStatus status = mSession.Stage();
    const TraceCounts counts = CountTrace(mSession.GetTrace());
    if (status == GenerationStatus::Success)
    {
        usize changed = 0;
        usize removed = 0;
        usize added = 0;
        for (const ScatterChange& change : mSession.GetChanges())
        {
            changed += change.Kind == ScatterChangeKind::Changed ? 1 : 0;
            removed += change.Kind == ScatterChangeKind::Removed ? 1 : 0;
            added += change.Kind == ScatterChangeKind::Added ? 1 : 0;
        }
        showStatus(QStringLiteral("Candidate staged: %1 changed, %2 removed and %3 added placement(s). %4 Publish "
                                  "it to accept it.")
                       .arg(changed)
                       .arg(removed)
                       .arg(added)
                       .arg(DescribeTrace(counts)));
    }
    else if (status == GenerationStatus::ConstraintFailed)
    {
        showStatus(QStringLiteral("%1 override(s) cannot be honoured, so this candidate cannot be published. Edit or "
                                  "remove each listed override, then stage again. The accepted placements are "
                                  "unchanged.")
                       .arg(mSession.GetCandidate().Conflicts.GetSize()));
    }
    else
    {
        showStatus(DescribeStageFailure(status));
    }
    refresh();
}

void WorldScatterPanel::publish()
{
    const GenerationStatus status = mSession.Publish();
    mIsStaleRefusal = status == GenerationStatus::StaleCandidate;
    if (status == GenerationStatus::Success)
    {
        showStatus(QStringLiteral("Published revision %1 with %2 placement(s). Save the World to keep them for the "
                                  "game.")
                       .arg(mSession.GetAcceptedRevision())
                       .arg(mSession.GetAccepted().Placements.GetSize()));
        refresh();
        Q_EMIT SavedRecordChanged(QStringLiteral("Scatter published. Undo is available, and Play uses it after you "
                                                 "save."));
        return;
    }
    else if (status == GenerationStatus::StaleCandidate)
    {
        // The conflict area carries the explanation and the repair.
        showStatus(QStringLiteral("Publication refused. The accepted placements (revision %1) are unchanged.")
                       .arg(mSession.GetAcceptedRevision()));
    }
    else if (status == GenerationStatus::NotReady &&
             mSession.GetCandidate().Status == GenerationStatus::ConstraintFailed)
    {
        showStatus(QStringLiteral("This candidate does not honour every override and cannot be published. Edit or "
                                  "remove each listed override, then stage again."));
    }
    else
    {
        showStatus(QStringLiteral("There is no staged candidate to publish. Stage a candidate first."));
    }
    refresh();
}

void WorldScatterPanel::retry()
{
    const GenerationStatus status = mSession.RetryWithAuthoredValues();
    mIsStaleRefusal = status == GenerationStatus::StaleCandidate;
    const TraceCounts counts = CountTrace(mSession.GetTrace());
    if (status == GenerationStatus::Success)
    {
        showStatus(QStringLiteral("Restaged with the authored values and published revision %1. %2")
                       .arg(mSession.GetAcceptedRevision())
                       .arg(DescribeTrace(counts)));
        refresh();
        Q_EMIT SavedRecordChanged(QStringLiteral("Scatter published with the authored values. Undo is available, and "
                                                 "Play uses it after you save."));
        return;
    }
    else if (status == GenerationStatus::ConstraintFailed)
    {
        showStatus(QStringLiteral("Restaged with the authored values, but %1 override(s) cannot be honoured. Edit or "
                                  "remove each listed override, then stage again. The accepted placements are "
                                  "unchanged.")
                       .arg(mSession.GetCandidate().Conflicts.GetSize()));
    }
    else
    {
        showStatus(DescribeStageFailure(status));
    }
    refresh();
}

void WorldScatterPanel::reject()
{
    mSession.Reject();
    mIsStaleRefusal = false;
    showStatus(QStringLiteral("Proposal rejected. The accepted placements (revision %1) and your overrides are "
                              "unchanged.")
                   .arg(mSession.GetAcceptedRevision()));
    refresh();
}

void WorldScatterPanel::applyOverride()
{
    ScatterIdentity identity;
    if (getSelectedIdentity(identity) == false)
    {
        return;
    }
    if (canOverrideRoom(identity.Room) == false)
    {
        showStatus(QStringLiteral("%1 belongs to another World. Open %2's World to override it; each World saves "
                                  "its own room's overrides.")
                       .arg(DescribePlacement(identity), describeRoom(identity.Room)));
        return;
    }
    const ScatterPlacement placement
    {
        .Identity = identity,
        .LatticeX = mPositionXOrNull->value(),
        .LatticeY = mPositionYOrNull->value(),
        .Variant = static_cast<foundation::uint32>(mVariantOrNull->value()),
        .Rotation = static_cast<uint16>(mRotationOrNull->value()),
        .Scale = static_cast<uint16>(mScaleOrNull->value()),
    };
    if (mSession.TrySetOverride(placement) == false)
    {
        showStatus(QStringLiteral("The override of %1 could not be set: its room is no longer generated or already "
                                  "has the most overrides a room may hold. Remove an override of that room first.")
                       .arg(DescribePlacement(identity)));
        return;
    }
    // A later edit makes an earlier refusal's conflict list out of date; publishing again reports the current one.
    mIsStaleRefusal = false;
    if (mSession.HasPendingCandidate() == true)
    {
        showStatus(QStringLiteral("Override of %1 set. The pending candidate was staged before this edit, so "
                                  "publishing it will be refused; stage again or keep the authored values when "
                                  "asked.")
                       .arg(DescribePlacement(identity)));
    }
    else
    {
        showStatus(
            QStringLiteral("Override of %1 set. Stage a candidate to generate it.").arg(DescribePlacement(identity)));
    }
    refresh();
    Q_EMIT SavedRecordChanged(QStringLiteral("Scatter override set. Undo is available."));
}

void WorldScatterPanel::removeOverride()
{
    ScatterIdentity identity;
    if (getSelectedIdentity(identity) == false || canOverrideRoom(identity.Room) == false ||
        mSession.RemoveOverride(identity) == false)
    {
        return;
    }
    mIsStaleRefusal = false;
    showStatus(QStringLiteral("Override of %1 removed. Stage a candidate to let generation choose its values again.")
                   .arg(DescribePlacement(identity)));
    refresh();
    Q_EMIT SavedRecordChanged(QStringLiteral("Scatter override removed. Undo is available."));
}

void WorldScatterPanel::selectionChanged()
{
    updateOverrideEditor();
}

void WorldScatterPanel::conflictSelectionChanged()
{
    const QTreeWidgetItem* conflictOrNull = mConflictListOrNull->currentItem();
    if (conflictOrNull == nullptr || conflictOrNull->isSelected() == false)
    {
        return;
    }
    // A conflict's placement has a row when it is accepted or overridden; a removed lock may have none.
    const qulonglong packed = conflictOrNull->data(CONFLICT_PLACEMENT_COLUMN, Qt::UserRole).toULongLong();
    for (int32 row = 0; row < mPlacementsOrNull->topLevelItemCount(); ++row)
    {
        QTreeWidgetItem* item = mPlacementsOrNull->topLevelItem(row);
        if (item->data(PLACEMENT_COLUMN, Qt::UserRole).toULongLong() == packed)
        {
            mPlacementsOrNull->setCurrentItem(item);
            mPlacementsOrNull->scrollToItem(item);
            return;
        }
    }
}

void WorldScatterPanel::refresh()
{
    refreshPlacements();
    refreshCandidate();
    refreshQuality();
    refreshConflicts();
    const bool hasRooms = mSession.GetRoomCount() > 0;
    const bool hasPending = mSession.HasPendingCandidate();
    mStageOrNull->setEnabled(hasRooms == true);
    mPublishOrNull->setEnabled(hasPending == true && mSession.GetCandidate().Status == GenerationStatus::Success);
    mRejectOrNull->setEnabled(hasPending == true);
    updateOverrideEditor();
    refreshSavedState();
}

const ScatterPlacement* WorldScatterPanel::findShownPlacementOrNull(ScatterIdentity identity) const
{
    const ScatterPlacement* overrideOrNull = mSession.FindOverrideOrNull(identity);
    if (overrideOrNull != nullptr)
    {
        return overrideOrNull;
    }
    return mSession.GetAccepted().FindPlacement(identity);
}

void WorldScatterPanel::refreshPlacements()
{
    ScatterIdentity selected;
    const bool hasSelection = getSelectedIdentity(selected);
    const QSignalBlocker blocker(mPlacementsOrNull);
    mPlacementsOrNull->clear();
    QTreeWidgetItem* selectedItemOrNull = nullptr;
    const auto addRow = [this, &selectedItemOrNull, hasSelection, selected](const ScatterPlacement& accepted) {
        const ScatterPlacement* overrideOrNull = mSession.FindOverrideOrNull(accepted.Identity);
        const ScatterPlacement& shown = overrideOrNull != nullptr ? *overrideOrNull : accepted;
        QTreeWidgetItem* item = new QTreeWidgetItem(mPlacementsOrNull);
        item->setText(PLACEMENT_COLUMN, DescribePlacement(accepted.Identity));
        item->setText(POSITION_COLUMN, DescribePosition(shown));
        item->setText(VARIANT_COLUMN, QString::number(shown.Variant));
        item->setText(ROTATION_COLUMN, DescribeRotation(shown.Rotation));
        item->setText(SCALE_COLUMN, QString::number(static_cast<int32>(shown.Scale)));
        item->setText(OVERRIDE_COLUMN, overrideOrNull != nullptr ? QStringLiteral("Locked") : QString());
        item->setData(PLACEMENT_COLUMN,
                      Qt::UserRole,
                      QVariant::fromValue<qulonglong>(procedural::PackScatterScope(accepted.Identity)));
        item->setToolTip(PLACEMENT_COLUMN, item->text(PLACEMENT_COLUMN));
        if (hasSelection == true && accepted.Identity == selected)
        {
            selectedItemOrNull = item;
        }
    };
    for (const ScatterPlacement& placement : mSession.GetAccepted().Placements)
    {
        addRow(placement);
    }
    // An override of a placement the accepted manifest lacks still has a row, so it can be edited or removed.
    for (const ScatterPlacement& placement : mSession.GetOverrides())
    {
        if (mSession.GetAccepted().FindPlacement(placement.Identity) == nullptr)
        {
            addRow(placement);
        }
    }
    if (selectedItemOrNull != nullptr)
    {
        mPlacementsOrNull->setCurrentItem(selectedItemOrNull);
    }
}

void WorldScatterPanel::refreshCandidate()
{
    mTraceOrNull->clear();
    if (mSession.HasPendingCandidate() == false)
    {
        mCandidateOrNull->setText(mSession.GetAcceptedRevision() == 0
                                      ? QStringLiteral("No candidate is pending and nothing is accepted yet.")
                                      : QStringLiteral("No candidate is pending. Revision %1 is accepted.")
                                            .arg(mSession.GetAcceptedRevision()));
    }
    else
    {
        mCandidateOrNull->setText(QStringLiteral("Candidate pending, staged against revision %1. Layer evaluations "
                                                 "of the last stage:")
                                      .arg(mSession.GetCandidate().BaseRevision));
    }
    for (const GenerationStageRecord& record : mSession.GetTrace())
    {
        const uint16 room = static_cast<uint16>(record.Scope);
        QTreeWidgetItem* item = new QTreeWidgetItem(mTraceOrNull);
        item->setText(TRACE_ROOM_COLUMN, describeRoom(room));
        item->setText(TRACE_LAYER_COLUMN,
                      describeLayer({ .Room = room, .Layer = static_cast<foundation::uint8>(record.Stage) }));
        item->setText(TRACE_OUTCOME_COLUMN,
                      record.Outcome == GenerationStageOutcome::CacheHit
                          ? QStringLiteral("Cache hit")
                          : (record.Outcome == GenerationStageOutcome::Executed ? QStringLiteral("Executed")
                                                                                : QStringLiteral("Failed")));
    }
}

void WorldScatterPanel::refreshQuality()
{
    const QSignalBlocker blocker(mQualityOrNull);
    mQualityOrNull->clear();
    mQualityDetailOrNull->clear();
    const foundation::BorrowedView<const ScatterQualityComparison> quality = mSession.GetQuality();
    mQualityOrNull->setVisible(quality.IsEmpty() == false);
    mQualityDetailOrNull->setVisible(quality.IsEmpty() == false);
    if (quality.IsEmpty() == true)
    {
        return;
    }
    mQualityDetailOrNull->setText(QStringLiteral("Select a changed placement to see the stage and rule responsible."));
    const foundation::BorrowedView<const ScatterChange> changes = mSession.GetChanges();
    for (const ScatterQualityComparison& comparison : quality)
    {
        QTreeWidgetItem* layer = new QTreeWidgetItem(mQualityOrNull);
        layer->setText(
            QUALITY_LAYER_COLUMN,
            QStringLiteral("%1 · %2").arg(describeRoom(comparison.Room),
                                          describeLayer({ .Room = comparison.Room, .Layer = comparison.Layer })));
        layer->setText(QUALITY_ACCEPTED_COLUMN,
                       comparison.HasAccepted == true ? DescribeScatterEvidence(comparison.Accepted)
                                                      : QStringLiteral("Not in the accepted placements"));
        layer->setText(QUALITY_CANDIDATE_COLUMN,
                       comparison.HasCandidate == true ? DescribeScatterEvidence(comparison.Candidate)
                                                       : QStringLiteral("Not in the candidate"));
        for (int32 column : {QUALITY_ACCEPTED_COLUMN, QUALITY_CANDIDATE_COLUMN})
        {
            layer->setToolTip(column, layer->text(column));
        }
        for (usize i = 0; i < comparison.IdentityCount; ++i)
        {
            const ScatterIdentity identity = comparison.Identities[i];
            for (const ScatterChange& change : changes)
            {
                if (change.Identity == identity)
                {
                    QTreeWidgetItem* changed = new QTreeWidgetItem(layer);
                    changed->setText(QUALITY_LAYER_COLUMN, DescribePlacement(identity));
                    changed->setText(QUALITY_ACCEPTED_COLUMN, describeChange(change));
                    changed->setData(QUALITY_LAYER_COLUMN,
                                     Qt::UserRole,
                                     QVariant::fromValue<qulonglong>(procedural::PackScatterScope(identity)));
                    break;
                }
            }
        }
        if (comparison.OmittedIdentityCount > 0)
        {
            QTreeWidgetItem* more = new QTreeWidgetItem(layer);
            more->setText(QUALITY_LAYER_COLUMN,
                          QStringLiteral("%1 more changed placement(s); the placement list shows them all")
                              .arg(comparison.OmittedIdentityCount));
            more->setFlags(more->flags() & ~Qt::ItemIsSelectable);
        }
        layer->setExpanded(comparison.IdentityCount > 0);
    }
}

void WorldScatterPanel::qualitySelectionChanged()
{
    const QTreeWidgetItem* itemOrNull = mQualityOrNull->currentItem();
    if (itemOrNull == nullptr || itemOrNull->parent() == nullptr || itemOrNull->isSelected() == false)
    {
        return;
    }
    mQualityDetailOrNull->setText(QStringLiteral("%1: %2").arg(itemOrNull->text(QUALITY_LAYER_COLUMN),
                                                               itemOrNull->text(QUALITY_ACCEPTED_COLUMN)));
    // A removed or changed placement is accepted and has a row; an added one appears only after publication.
    const qulonglong packed = itemOrNull->data(QUALITY_LAYER_COLUMN, Qt::UserRole).toULongLong();
    for (int32 row = 0; row < mPlacementsOrNull->topLevelItemCount(); ++row)
    {
        QTreeWidgetItem* item = mPlacementsOrNull->topLevelItem(row);
        if (item->data(PLACEMENT_COLUMN, Qt::UserRole).toULongLong() == packed)
        {
            mPlacementsOrNull->setCurrentItem(item);
            mPlacementsOrNull->scrollToItem(item);
            return;
        }
    }
}

QString WorldScatterPanel::describeChange(const ScatterChange& change) const
{
    if (change.Kind == ScatterChangeKind::Added)
    {
        return QStringLiteral("Added: accepted by every stage of the candidate");
    }
    if (change.Kind == ScatterChangeKind::Changed)
    {
        return QStringLiteral("Changed: kept with other values");
    }
    switch (change.Decision.Rule)
    {
        case ScatterDecisionRule::KeepOut:
            return QStringLiteral("Removed at the eligibility stage: inside keep-out %1 (a spawn point, exit or "
                                  "collision box)")
                .arg(change.Decision.KeepOut);
        case ScatterDecisionRule::OutsideRegion:
            return QStringLiteral("Removed at the eligibility stage: outside the scatter region");
        case ScatterDecisionRule::Conflict:
            return QStringLiteral("Removed at the thinning stage: too close to %1%2")
                .arg(DescribePlacement(change.Decision.Outranking),
                     mSession.FindOverrideOrNull(change.Decision.Outranking) != nullptr
                         ? QStringLiteral(", an override, which outranks every generated placement")
                         : QStringLiteral(", which ranks higher"));
        case ScatterDecisionRule::CandidateIndex:
        case ScatterDecisionRule::CellOutsideRegion:
        case ScatterDecisionRule::LockOutsideRecipe:
            return QStringLiteral("Removed at the recipe stage: no longer a candidate of its layer, or its override "
                                  "lies outside the layer");
        case ScatterDecisionRule::ScopeRemoved:
            return QStringLiteral("Removed: its room is no longer generated");
        case ScatterDecisionRule::LayerRemoved:
            return QStringLiteral("Removed: its layer was removed");
        case ScatterDecisionRule::Accepted:
            break;
    }
    return QStringLiteral("Removed");
}

void WorldScatterPanel::refreshConflicts()
{
    mConflictListOrNull->clear();
    const foundation::BorrowedView<const ScatterOverrideConflict> overrides = mSession.GetOverrideConflicts();
    const bool hasLockConflicts =
        mSession.HasPendingCandidate() == true && mSession.GetCandidate().Status == GenerationStatus::ConstraintFailed;
    if (mIsStaleRefusal == true)
    {
        for (const ScatterOverrideConflict& conflict : overrides)
        {
            QTreeWidgetItem* item = new QTreeWidgetItem(mConflictListOrNull);
            item->setText(CONFLICT_PLACEMENT_COLUMN, DescribePlacement(conflict.Identity));
            item->setData(CONFLICT_PLACEMENT_COLUMN,
                          Qt::UserRole,
                          QVariant::fromValue<qulonglong>(procedural::PackScatterScope(conflict.Identity)));
            item->setText(CONFLICT_PROPERTY_COLUMN, GetScatterPropertyLabel(conflict.Property));
            item->setText(CONFLICT_AUTHORED_COLUMN,
                          DescribeScatterValue(conflict.Property, conflict.HasAuthored, conflict.Authored));
            item->setText(CONFLICT_CANDIDATE_COLUMN,
                          DescribeScatterValue(conflict.Property, conflict.HasCandidate, conflict.Candidate));
            item->setToolTip(CONFLICT_PLACEMENT_COLUMN, item->text(CONFLICT_PLACEMENT_COLUMN));
        }
        mConflictMessageOrNull->setText(
            overrides.IsEmpty() == true
                ? QStringLiteral("The rooms' scatter recipes changed after this candidate was staged, so it was not "
                                 "published and the accepted placements are unchanged. Keep the authored values and "
                                 "retry to stage and publish the current recipes, or reject the proposal.")
                : QStringLiteral("%1 override value(s) changed after this candidate was staged, so it was not "
                                 "published and the accepted placements are unchanged. Keep the authored values and "
                                 "retry to stage and publish them, or reject the proposal.")
                      .arg(overrides.GetSize()));
    }
    else if (hasLockConflicts == true)
    {
        for (const ScatterLockConflict& conflict : mSession.GetCandidate().Conflicts)
        {
            QTreeWidgetItem* item = new QTreeWidgetItem(mConflictListOrNull);
            item->setText(CONFLICT_PLACEMENT_COLUMN, DescribePlacement(conflict.Lock.Identity));
            item->setData(CONFLICT_PLACEMENT_COLUMN,
                          Qt::UserRole,
                          QVariant::fromValue<qulonglong>(procedural::PackScatterScope(conflict.Lock.Identity)));
            item->setText(CONFLICT_PROPERTY_COLUMN, QStringLiteral("Override not honoured"));
            item->setText(CONFLICT_AUTHORED_COLUMN,
                          DescribeScatterValue(ScatterOverrideProperty::Presence, true, conflict.Lock));
            item->setText(CONFLICT_CANDIDATE_COLUMN,
                          conflict.IsMissing == true
                              ? DescribeScatterLockConflict(conflict)
                              : DescribeScatterValue(ScatterOverrideProperty::Presence, true, conflict.Generated));
            item->setToolTip(CONFLICT_CANDIDATE_COLUMN, DescribeScatterLockConflict(conflict));
        }
        mConflictMessageOrNull->setText(QStringLiteral("The candidate cannot honour %1 override(s). Select a "
                                                       "conflict to select its placement, then edit or remove its "
                                                       "override and stage again; or reject the proposal.")
                                            .arg(mSession.GetCandidate().Conflicts.GetSize()));
    }
    mRetryOrNull->setVisible(mIsStaleRefusal == true);
    mConflictsOrNull->setVisible(mIsStaleRefusal == true || hasLockConflicts == true);
}

void WorldScatterPanel::updateOverrideEditor()
{
    ScatterIdentity identity;
    const ScatterPlacement* shownOrNull = nullptr;
    const procedural::ScatterLayer* layerOrNull = nullptr;
    if (getSelectedIdentity(identity) == true)
    {
        shownOrNull = findShownPlacementOrNull(identity);
        layerOrNull = mSession.FindLayerOrNull({ .Room = identity.Room, .Layer = identity.Layer });
    }
    const bool canOverride = shownOrNull != nullptr && canOverrideRoom(identity.Room) == true;
    const bool canEdit = canOverride == true && layerOrNull != nullptr;
    // An override whose layer left the recipe cannot be edited, but removing it is the repair.
    const bool canRemove = canOverride == true && mSession.FindOverrideOrNull(identity) != nullptr;
    mOverrideOrNull->setEnabled(canRemove == true || canEdit == true);
    mRemoveOverrideOrNull->setEnabled(canRemove == true);
    mApplyOverrideOrNull->setEnabled(canEdit == true);
    for (QSpinBox* field : {mPositionXOrNull, mPositionYOrNull, mVariantOrNull, mRotationOrNull, mScaleOrNull})
    {
        field->setEnabled(canEdit == true);
    }
    if (canEdit == false)
    {
        if (shownOrNull != nullptr && canOverrideRoom(identity.Room) == false)
        {
            mOverrideOrNull->setTitle(
                QStringLiteral("Override: open %1's World to override it").arg(describeRoom(identity.Room)));
        }
        else if (canRemove == true)
        {
            mOverrideOrNull->setTitle(QStringLiteral("Override: %1 is no longer in the recipe; remove its override")
                                          .arg(DescribePlacement(identity)));
        }
        else
        {
            mOverrideOrNull->setTitle(QStringLiteral("Override"));
        }
        return;
    }
    mOverrideOrNull->setTitle(QStringLiteral("Override: %1").arg(DescribePlacement(identity)));
    // A lock is honoured only inside its identity's cell and the layer's variant and scale ranges.
    const int32 cellSize = layerOrNull->CellSize;
    const int32 cellX = static_cast<int32>(identity.CellX) * cellSize;
    const int32 cellY = static_cast<int32>(identity.CellY) * cellSize;
    mPositionXOrNull->setRange(cellX, cellX + cellSize - 1);
    mPositionYOrNull->setRange(cellY, cellY + cellSize - 1);
    mVariantOrNull->setRange(0, static_cast<int32>(layerOrNull->Variants.GetSize()) - 1);
    mScaleOrNull->setRange(layerOrNull->MinimumScale, layerOrNull->MaximumScale);
    mPositionXOrNull->setValue(shownOrNull->LatticeX);
    mPositionYOrNull->setValue(shownOrNull->LatticeY);
    mVariantOrNull->setValue(static_cast<int32>(shownOrNull->Variant));
    mRotationOrNull->setValue(shownOrNull->Rotation);
    mScaleOrNull->setValue(shownOrNull->Scale);
}

void WorldScatterPanel::showStatus(const QString& message)
{
    mStatusOrNull->setText(message);
}

bool WorldScatterPanel::getSelectedIdentity(ScatterIdentity& outIdentity) const
{
    const QTreeWidgetItem* itemOrNull = mPlacementsOrNull->currentItem();
    if (itemOrNull == nullptr || itemOrNull->isSelected() == false)
    {
        return false;
    }
    outIdentity = procedural::UnpackScatterScope(
        static_cast<uint64>(itemOrNull->data(PLACEMENT_COLUMN, Qt::UserRole).toULongLong()));
    return true;
}
} // namespace ludus::editor
