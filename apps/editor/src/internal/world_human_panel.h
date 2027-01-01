#pragma once

#include "internal/world_human.h"

#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <functional>

class QComboBox;
class QFormLayout;
class QLabel;
class QMessageBox;

namespace ludus::editor
{
/// Explain why a choice cannot be applied as it is, with a button per repair and Cancel as the default.
/// @param apply Receives the recipe of the chosen repair.
/// @return The open question, which deletes itself once answered.
QMessageBox& AskHumanConflict(QWidget& inoutParent,
                              const HumanHairProposal& proposal,
                              const std::function<void(const HumanRecipe&)>& apply);

/// Inspector of one Generated Human: its folder, face and appearance, and the style, dye and lock of each hair
/// region. A style that does not fit names what blocks it, and choosing it asks before anything else changes. Only the
/// workspace commits a choice.
class WorldHumanPanel final : public QWidget
{
    Q_OBJECT
public:
    /// @param person Entity key of the human, which seeds its rerolls.
    WorldHumanPanel(QWidget& inoutParent, const QString& projectRoot, const QString& person, const QJsonObject& human);
    /// The component the panel shows.
    [[nodiscard]] QJsonObject GetHuman() const;
    /// Fill the human from a folder inside the project, or say why the folder cannot be used.
    void ChooseFolder(const QString& folderPath);
    /// Show why the last choice was not applied.
    void ShowError(const QString& message);
    /// Show why the viewport still draws an earlier human; empty hides it.
    void ShowCookError(const QString& message);
Q_SIGNALS:
    /// A component to commit as one undo step. Emitted after the input's own event, so a receiver may delete the panel.
    void HumanRequested(const QJsonObject& human);
    /// Open the pictures of this human's hair styles.
    void PicturesRequested();

private:
    void addFolderRow(QFormLayout& inoutRows);
    void addFileRow(QFormLayout& inoutRows, const QString& label, const QString& kind, QString HumanRecipe::* file);
    void addHairlineRow(QFormLayout& inoutRows);
    void addRegionRow(QFormLayout& inoutRows, content::procedural::HumanHairRegion region);
    void addHairActions(QFormLayout& inoutRows);
    void addStoredProblem(QFormLayout& inoutRows);
    [[nodiscard]] QComboBox* makeDyeChoice(QWidget& inoutParent, content::procedural::HumanHairRegion region);
    void apply(const HumanHairProposal& proposal, QComboBox& inoutChoice, int previousIndex);
    void request(const HumanRecipe& recipe);

    QString mProjectRoot;
    QString mPerson;
    HumanRecipe mRecipe;
    HumanHairLibrary mLibrary;
    QLabel* mMessage;
    QLabel* mCookMessage;
};
} // namespace ludus::editor
