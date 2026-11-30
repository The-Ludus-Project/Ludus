#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/environment/scatter_generation.h>

#include "internal/level.h"
#include "internal/scatter_generation_session.h"

#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QFrame;
class QGroupBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QTreeWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
// The World workspace's Scatter tab: staged generation of the World-demo rooms' scatter
// with author overrides (docs/development/editor-workspace.md#repair-a-stale-scatter-candidate).
// The author locks or overrides a generated placement of the open room, stages a candidate
// and publishes it. The open World saves its room's overrides and accepted placements in its
// `scatter_generation` member, so they are undoable edits that Save writes and the game reads.
// A publication refused because an override changed while the candidate was pending names
// each conflict by placement and property with both values, and offers Keep authored values
// and retry or Reject proposal. The accepted placements change only on a valid publication.
// Offering both decisions at the refusal, instead of resolving the conflict silently, follows
// Holter et al., "Toward Agency in Human-AI Collaboration" (conceptual model of agency and
// attribution, https://www.steffenholter.com/papers/towards-agency.pdf) and Amershi et al.,
// "Guidelines for Human-AI Interaction", CHI 2019, Table 1, G8 (efficient dismissal) and
// G9 (efficient correction).

/// The conflicting property's name, as the conflict list shows it.
[[nodiscard]] QString GetScatterPropertyLabel(content::procedural::ScatterOverrideProperty property);
/// One property of a placement as the conflict list shows it; `isPresent` false reads as the value's absence.
[[nodiscard]] QString DescribeScatterValue(content::procedural::ScatterOverrideProperty property,
                                           bool isPresent,
                                           const content::procedural::ScatterPlacement& placement);
/// Why a lock could not be honoured, from the decision that removed its candidate.
[[nodiscard]] QString DescribeScatterLockConflict(const content::procedural::ScatterLockConflict& conflict);
/// A layer's candidates by deciding rule, as the quality list shows them: "40 accepted (1 locked); excluded: …".
[[nodiscard]] QString DescribeScatterCounts(const content::procedural::ScatterDecisionCounts& counts);
/// @brief A layer's evidence as the quality list shows it: its counts and the staging run that recorded them, or
///        that no run of this session recorded them.
[[nodiscard]] QString DescribeScatterEvidence(const content::procedural::ScatterLayerEvidence& evidence);
/// @brief The World's `scatter_generation` member for a room's record, in the layout world_demo::ReadWorldLevel
///        reads; undefined when the record has neither overrides nor accepted placements.
[[nodiscard]] QJsonValue MakeScatterGenerationJson(const world_demo::RoomScatterGeneration& record);

/// Scatter placements, override editor, candidate trace and conflict repair of the World-demo rooms. GUI thread.
class WorldScatterPanel final : public QWidget
{
    Q_OBJECT

public:
    explicit WorldScatterPanel(QWidget* parentOrNull = nullptr);
    WorldScatterPanel(const WorldScatterPanel&) = delete;
    WorldScatterPanel& operator=(const WorldScatterPanel&) = delete;

    /// @brief Generate these rooms from now on.
    ///
    /// The accepted placements and overrides are kept; a pending candidate staged from other recipes can no longer
    /// publish. A failure keeps the previous rooms and shows the reason in the panel.
    /// @param levels The World-demo rooms; levels without scatter are skipped.
    /// @param sources A label per level for the failure message, such as its file name.
    /// @return Whether every room's recipe was accepted.
    bool SetRooms(const QVector<world_demo::Level>& levels, const QStringList& sources);
    /// @brief Remember the rooms of the other World-demo Worlds beside the open one, for the next SetOpenRoom.
    /// @param levels The sibling Worlds' levels.
    /// @param sources Each level's file name.
    void SetSiblingRooms(QVector<world_demo::Level> levels, QStringList sources);
    /// @brief Generate the open World's room together with the sibling rooms.
    ///
    /// A sibling in the same catalog room as the open World is left out: the open draft is that room's input.
    /// @param level The open World's projected level.
    /// @param source The open World's file name.
    /// @return SetRooms's result.
    bool SetOpenRoom(const world_demo::Level& level, const QString& source);
    /// Show why the open World's room cannot be generated; the previous rooms stay.
    void ShowRoomsUnavailable(const QString& reason);
    /// The session the panel presents; for tests and the World workspace.
    [[nodiscard]] LUDUS_INLINE const ScatterGenerationSession& GetSession() const noexcept
    {
        return mSession;
    }
    /// The room and layer of a placement, as the lists name it: "second-room · shrubs · cell (3, -1) · #0".
    [[nodiscard]] QString DescribePlacement(content::procedural::ScatterIdentity identity) const;
    /// @brief The open room's record as its World should save it.
    /// @param outRecord Replaced on success; unchanged on failure.
    /// @return False without an open room, or when ScatterGenerationSession::GetRoomRecord fails.
    [[nodiscard]] bool TryGetOpenRoomRecord(world_demo::RoomScatterGeneration& outRecord) const;
    /// Show why the open World did not save the latest record; the panel resynchronises from the World next.
    void ShowRecordRefused(const QString& reason);

Q_SIGNALS:
    /// The open room's overrides or accepted placements changed and its World should save TryGetOpenRoomRecord.
    /// @param message What changed, for the World's status.
    void SavedRecordChanged(const QString& message);

private:
    void stage();
    void publish();
    void retry();
    void reject();
    void applyOverride();
    void removeOverride();
    void selectionChanged();
    /// Select the placement of the selected conflict, so its override can be edited or removed.
    void conflictSelectionChanged();
    /// Show the source rule of the selected changed placement, and select its placement row when it has one.
    void qualitySelectionChanged();
    /// Rebuild every list and label from the session, keeping the selected placement.
    void refresh();
    void refreshPlacements();
    void refreshCandidate();
    void refreshConflicts();
    /// Rebuild the layer quality list: accepted beside candidate counts and each layer's changed placements.
    void refreshQuality();
    void updateOverrideEditor();
    void showStatus(const QString& message);
    void refreshSavedState();
    /// Whether the open World may override a placement of this room: only its own room's overrides are saved.
    [[nodiscard]] bool canOverrideRoom(foundation::uint16 room) const;
    [[nodiscard]] QString describeRoom(foundation::uint16 room) const;
    [[nodiscard]] QString describeLayer(foundation::uint16 room, foundation::uint8 layer) const;
    /// How the candidate differs at a placement and the stage and rule responsible, for the quality list.
    [[nodiscard]] QString describeChange(const content::procedural::ScatterChange& change) const;
    [[nodiscard]] bool getSelectedIdentity(content::procedural::ScatterIdentity& outIdentity) const;
    [[nodiscard]] const content::procedural::ScatterPlacement*
    findShownPlacementOrNull(content::procedural::ScatterIdentity identity) const;

    ScatterGenerationSession mSession;
    QVector<world_demo::Level> mSiblingLevels;
    QStringList mSiblingSources;
    /// The open World's room ordinal; zero when the rooms were set without an open World.
    foundation::uint16 mOpenRoom = 0;
    QLabel* mStatusOrNull = nullptr;
    QLabel* mSavedStateOrNull = nullptr;
    QPushButton* mStageOrNull = nullptr;
    QPushButton* mPublishOrNull = nullptr;
    QPushButton* mRejectOrNull = nullptr;
    QTreeWidget* mPlacementsOrNull = nullptr;
    QGroupBox* mOverrideOrNull = nullptr;
    QSpinBox* mPositionXOrNull = nullptr;
    QSpinBox* mPositionYOrNull = nullptr;
    QSpinBox* mVariantOrNull = nullptr;
    QSpinBox* mRotationOrNull = nullptr;
    QSpinBox* mScaleOrNull = nullptr;
    QPushButton* mApplyOverrideOrNull = nullptr;
    QPushButton* mRemoveOverrideOrNull = nullptr;
    QLabel* mCandidateOrNull = nullptr;
    QTreeWidget* mQualityOrNull = nullptr;
    QLabel* mQualityDetailOrNull = nullptr;
    QTreeWidget* mTraceOrNull = nullptr;
    QFrame* mConflictsOrNull = nullptr;
    QLabel* mConflictMessageOrNull = nullptr;
    QTreeWidget* mConflictListOrNull = nullptr;
    QPushButton* mRetryOrNull = nullptr;
    QPushButton* mRejectProposalOrNull = nullptr;
    /// Whether the last publication was refused as stale; the conflict area then explains the refusal.
    bool mIsStaleRefusal = false;
};
} // namespace ludus::editor
