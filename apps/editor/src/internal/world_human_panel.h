#pragma once

#include "internal/world_human.h"
#include "internal/world_human_roster.h"
#include "internal/world_human_shape.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <functional>

class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QMessageBox;
class QPushButton;

namespace ludus::editor
{
/// Explain why a choice cannot be applied as it is, with a button per repair and Cancel as the default.
/// @param apply Receives the recipe of the chosen repair.
/// @return The open question, which deletes itself once answered.
QMessageBox& AskHumanConflict(QWidget& inoutParent,
                              const HumanProposal& proposal,
                              const std::function<void(const HumanRecipe&)>& apply);

/// Inspector of one Generated Human: its folder and roster member, the recipe and controls of its body and face, its
/// appearance, and the style, dye and lock of each hair region. A choice that does not fit names what blocks it, and
/// asks before anything else changes. Only the workspace commits a choice.
class WorldHumanPanel final : public QWidget
{
    Q_OBJECT
public:
    /// @param person Entity key of the human, which seeds its rerolls.
    WorldHumanPanel(QWidget& inoutParent, const QString& projectRoot, const QString& person, const QJsonObject& human);
    /// The component the panel shows.
    [[nodiscard]] QJsonObject GetHuman() const;
    /// Build the next request on this component: the stored one after a refusal, or one that is about to be committed.
    void SetHuman(const QJsonObject& human);
    /// Whether the person is in the middle of a change that no request holds yet: a number that is typed but not
    /// entered, a slider that the keyboard moves, or an open question.
    [[nodiscard]] bool HasDraft() const;
    /// Fill the human from a folder inside the project, or say why the folder cannot be used.
    void ChooseFolder(const QString& folderPath);
    /// Show why the last choice was not applied.
    void ShowError(const QString& message);
    /// Show why the viewport still draws an earlier human; empty hides it.
    /// @param isSearching Whether repairs are being looked for, which ShowCookRepairs reports.
    void ShowCookError(const QString& message, bool isSearching);
    /// Show a button for each way to cook the human again.
    void ShowCookRepairs(const HumanProposal& failed);
    /// Whether the stored choices already name their own repairs, without a cook.
    [[nodiscard]] LUDUS_INLINE bool HasStoredProblem() const noexcept
    {
        return mHasStoredProblem;
    }
    /// Show that a roster member is being resolved, with a way to cancel it; an empty name hides it.
    void ShowMemberPending(const QString& name);
Q_SIGNALS:
    /// A component to commit as one undo step. It includes every earlier request. Emitted inside the input's own event,
    /// possibly between the press and the release of a click elsewhere: commit it after that, because the commit
    /// replaces the panel.
    void HumanRequested(const QJsonObject& human);
    /// A person to resolve from their roster.
    void MemberRequested(const HumanRosterMember& member);
    /// The pending person is no longer wanted.
    void MemberCancelled();
    /// Open the pictures of this human's hair styles.
    void PicturesRequested();

private:
    void addFolderRow(QFormLayout& inoutRows);
    /// The row of the roster member and, below it, of the pending one.
    void addRosterRow(QFormLayout& inoutRows);
    void addAppearanceRow(QFormLayout& inoutRows);
    /// The recipe of the body or face, with a way back from its changes and, for the face, its lock.
    void addShapeRow(QFormLayout& inoutRows, HumanShapePart part);
    /// A foldable list with a slider per control of the body or face.
    void addShapeControls(QFormLayout& inoutRows, HumanShapePart part);
    /// Fill a list with the folder's files of one kind and select the stored one.
    void fillFiles(QComboBox& inoutChoice, const QString& kind, const QString& stored, bool isChanged);
    /// Ask for the number in a control's field. A refused number leaves the field as it was.
    void applyControl(HumanShapePart part,
                      const content::procedural::HumanShapeControl& control,
                      QLineEdit& inoutField,
                      const QString& shown);
    void addHairlineRow(QFormLayout& inoutRows);
    void addRegionRow(QFormLayout& inoutRows, content::procedural::HumanHairRegion region);
    void addHairActions(QFormLayout& inoutRows);
    void addStoredProblems(QFormLayout& inoutRows);
    void addStoredRepairs(QFormLayout& inoutRows, const HumanProposal& stored);
    [[nodiscard]] QWidget* makeLock(QWidget& inoutParent,
                                    const QString& part,
                                    const QString& name,
                                    bool isLocked,
                                    const std::function<void(HumanRecipe&, bool)>& store);
    [[nodiscard]] QComboBox* makeDyeChoice(QWidget& inoutParent, content::procedural::HumanHairRegion region);
    void apply(const HumanProposal& proposal, QComboBox& inoutChoice, int previousIndex);
    /// A button that applies a repair of the base recipe once the person agrees to what it replaces.
    [[nodiscard]] QPushButton*
    makeRepair(QWidget& inoutParent, const QString& name, const HumanRecipe& base, const HumanRepair& repair);
    /// Show a recipe's choices as the panel's own, so that the next request builds on them, and ask to commit them.
    void request(const HumanRecipe& recipe);

    QString mProjectRoot;
    QString mPerson;
    HumanRecipe mRecipe;
    HumanHairLibrary mLibrary;
    HumanShapeLibrary mShape;
    /// Why the folder's body and face controls cannot be listed; empty when they can.
    QString mShapeProblem;
    /// Why a roster of the folder cannot be used; empty when all can.
    QString mRosterProblem;
    bool mHasStoredProblem = false;
    foundation::int32 mStoredRepairCount = 0;
    QLabel* mMessage;
    QLabel* mCookMessage;
    QWidget* mCookRepairs;
    QWidget* mPending;
    QLabel* mPendingMessage;
};
} // namespace ludus::editor
