#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/graphics/renderer/scene_participation.hpp>

#include <QString>
#include <QVector>
#include <QWidget>

class QComboBox;
class QLabel;
class QPushButton;
class QTableWidget;

namespace ludus::editor
{
/// Members of one World object that share a role, class, status and pass.
struct RenderGraphParticipationRow final
{
    graphics::renderer::SceneParticipationRecord Record; ///< First such member.
    QString Pass;                                        ///< Operation ID of Record.Pass; empty when it names none.
    foundation::uint32 MemberCount = 1;                  ///< Number of members, such as an object's submeshes.
};

/// Combine member records into rows, in role order and first-seen order within a role.
/// @param passes Operation ID per plan pass; a pass outside the list stays unnamed.
[[nodiscard]] QVector<RenderGraphParticipationRow>
MakeRenderGraphParticipationRows(const QVector<graphics::renderer::SceneParticipationRecord>& records,
                                 const QVector<QString>& passes);

/// What the Scene participation panel shows. Plain values, so a rejected replacement cannot change the drawing part.
struct RenderGraphParticipationSnapshot final
{
    bool HasGraph = false; ///< A generation draws the World.
    QString Plan;          ///< Graph, configuration, build and World revision that draw now.
    QString Replacement;   ///< Why a newer graph or World is not drawing yet; empty when nothing waits or failed.
    QString ObjectId;      ///< Selected World object; empty when none was chosen.
    QString ObjectName;    ///< Its displayed name, or ObjectId.
    QVector<RenderGraphParticipationRow> Drawing; ///< Rows of the drawing extraction.
    QVector<RenderGraphParticipationRow> Latest;  ///< Rows of the latest extraction.
    bool HasNewerExtraction = false;              ///< The latest extraction is not the drawing one.
    bool HasCameraCandidates = false;             ///< At least one raster pass reports receiver selection.
    foundation::uint32 Members = 0;               ///< Members of the drawing extraction.
    foundation::uint32 PendingMembers = 0;        ///< Members whose content still loads.
};

/// Displayed status, such as `Intentionally excluded`.
[[nodiscard]] QString GetSceneParticipationName(graphics::renderer::SceneParticipation status);
/// Why a member has its status in a role and what to do about it. Distinguishes an authored exclusion, camera culling,
/// an approximation, unsupported coverage and unknown use.
/// @param pass Operation ID of the record's pass, or empty when it names none.
[[nodiscard]] QString DescribeSceneParticipation(const graphics::renderer::SceneParticipationRecord& record,
                                                 const QString& pass);

/// Render Preview panel that explains how one World object takes part in each role of the drawing graph, with the way
/// to the pass that uses it, back to the object, and to the Scene's domains. It edits nothing itself. GUI thread only.
class RenderGraphSceneParticipationView final : public QWidget
{
    Q_OBJECT
public:
    explicit RenderGraphSceneParticipationView(QWidget* parentOrNull = nullptr);
    /// Show a new snapshot, keeping the chosen extraction and row where they still exist.
    void SetSnapshot(const RenderGraphParticipationSnapshot& snapshot);
    [[nodiscard]] const RenderGraphParticipationSnapshot& GetSnapshot() const noexcept;
    /// Say in the panel why a link or repair failed. The next snapshot with other content clears it.
    void ShowProblem(const QString& message);

Q_SIGNALS:
    /// Inspect a camera decision in the drawing generation.
    void CameraExampleRequested();
    /// Show the node that authors an operation of the drawing graph.
    void PassRequested(const QString& operation);
    /// Select the object in the World.
    void ObjectRequested(const QString& objectId);
    /// Edit the domains of the Scene node.
    void DomainsRequested();
    /// Include a class in a Scene role, or exclude it, to repair the current row.
    void RepairRequested(ludus::content::render_graph_format::SceneRole role,
                         ludus::content::render_graph_format::SceneClass sceneClass,
                         bool isIncluded);

private:
    /// Rows of the extraction chosen in mExtraction.
    [[nodiscard]] const QVector<RenderGraphParticipationRow>& getRows() const noexcept;
    [[nodiscard]] const RenderGraphParticipationRow* findCurrentRowOrNull() const noexcept;
    void refreshRows();
    void refreshDetail();

    RenderGraphParticipationSnapshot mSnapshot;
    QLabel* mPlan;
    QLabel* mReplacement;
    QLabel* mObject;
    QPushButton* mShowObject;
    QPushButton* mInspectCamera;
    QComboBox* mExtraction;
    QTableWidget* mRows;
    QLabel* mDetail;
    QLabel* mProblem;
    QPushButton* mOpenPass;
    QPushButton* mEditDomains;
    QPushButton* mRepair;
};
} // namespace ludus::editor
