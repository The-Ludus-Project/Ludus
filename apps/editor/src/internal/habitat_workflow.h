#pragma once

// Tools > Wildlife Habitat: author a habitat recipe (*.habitat.json), plan it over a World terrain and read why every
// area, site and corridor is present, limited or absent
// (docs/architecture/environment-generation.md#wildlife-habitat-and-corridors-wb08-implemented).

#include "internal/habitat_map_view.h"
#include "internal/habitat_planning.h"
#include "internal/habitat_report.h"

#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QDialog>
#include <QList>
#include <QString>
#include <QStringList>

#include <functional>

QT_BEGIN_NAMESPACE
class QButtonGroup;
class QComboBox;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
QT_END_NAMESPACE

namespace ludus::editor
{
/// A terrain the author can plan over.
struct HabitatTerrainChoice final
{
    QString Key;  ///< Identity passed back to TryBuildFields.
    QString Name; ///< Name shown in the list.
};

/// The terrains of the open World.
struct HabitatTerrainSource final
{
    /// Terrains in document order.
    std::function<QList<HabitatTerrainChoice>()> ListTerrains;
    /// Read a terrain with its drainage. The error names the repair; outFields is replaced only on success.
    std::function<bool(const QString& key, content::procedural::EnvironmentFieldSet& outFields, QString& outError)>
        TryBuildFields;
};

/// Modeless dialog over the habitat recipes of a project.
///
/// The recipe text is the only authored state: keeping or removing a site and drawing a barrier or no-spawn region edit
/// it as one undoable step and plan again. A plan is derived and never saved. A failed plan keeps the last one visible.
class HabitatWorkflow final : public QDialog
{
    Q_OBJECT

public:
    /// @param parentOrNull Owner window, or nullptr in tests.
    /// @param projectRoot Project folder scanned for habitat recipes, biome recipes and biome definitions.
    /// @param terrains Terrains to plan over; both functions must be set and outlive the dialog's use.
    HabitatWorkflow(QWidget* parentOrNull, const QString& projectRoot, HabitatTerrainSource terrains);

    /// Write a starter recipe to a new file and select it. False when the file exists or cannot be written.
    bool CreateSource(const QString& path);
    /// Show a loaded recipe. False when path is not loaded.
    bool SelectSource(const QString& path);
    /// Replace the recipe text as one undoable edit.
    void ReplaceSourceText(const QString& text);
    /// Plan the recipe over the chosen terrain. On failure the status names the next step and the last plan stays.
    bool Plan();
    /// Select a site or corridor of the plan, in the list and on the map.
    void SelectResult(HabitatReportSubject subject, foundation::usize index);
    /// Author the selected proposed site at its position, so later plans keep it.
    bool KeepSelectedSite();
    /// Remove the selected site: an authored one leaves the recipe, a proposal is not offered again.
    bool RemoveSelectedSite();
    /// Save the recipe in canonical form. False when it cannot be read or changed on disk since it was loaded.
    bool SaveSelectedSource();

    /// The last successful plan, or null before one.
    [[nodiscard]] const HabitatPlanningResult* GetResult() const noexcept;
    /// Recipe text, including unsaved edits.
    [[nodiscard]] QString GetSourceText() const;
    /// Text of the status line: the last outcome and its next step.
    [[nodiscard]] QString GetStatusText() const;

    /// Closing asks first when recipes hold unsaved edits.
    void reject() override;

protected:
    void changeEvent(QEvent* event) override;

private:
    struct Source final
    {
        QString Path;
        QByteArray SavedBytes;
        QString Text;
    };

    void buildLayout();
    void connectControls();
    bool addSource(const QString& path);
    void refreshSourceList();
    void refreshTerrains();
    void storeEditorText();
    void showPlan();
    void showStaleness();
    void inspect(const content::procedural::HabitatPoint& positionMetres);
    void updateSelection();
    void moveThroughHistory(bool isRedo);
    void setStatus(const QString& text);
    /// The recipe to edit, provided it still equals the one the plan came from.
    [[nodiscard]] bool tryBeginEdit(content::procedural::HabitatRecipe& outRecipe);
    bool commitEdit(const content::procedural::HabitatRecipe& recipe, const QString& message);
    void addShape(HabitatMapTool shape,
                  const content::procedural::HabitatPoint& start,
                  const content::procedural::HabitatPoint& end);
    [[nodiscard]] const content::procedural::HabitatSite* findSelectedSite() const;

    QString mProjectRoot;
    HabitatTerrainSource mTerrainSource;
    QList<Source> mSources;
    qsizetype mSelected = -1;
    HabitatPlanningResult mResult;
    bool mHasResult = false;
    QString mPlannedText; ///< Recipe text mResult was made from.
    QList<HabitatReportLine> mLines;
    QString mSpeciesId; ///< Species chosen last, kept across plans.

    QComboBox* mRecipes;
    QPushButton* mNew;
    QComboBox* mTerrains;
    QComboBox* mBiomes;
    QPushButton* mPlan;
    QComboBox* mSpecies;
    QButtonGroup* mTools;
    HabitatMapView* mMap;
    QPlainTextEdit* mInspection;
    QListWidget* mReport;
    QLabel* mStale;
    QPushButton* mKeep;
    QPushButton* mRemove;
    QPlainTextEdit* mEditor;
    QPushButton* mUndo;
    QPushButton* mRedo;
    QPushButton* mSave;
    QPushButton* mClose;
    QLabel* mStatus;
};

/// Open the Wildlife Habitat dialog for a project; it deletes itself on close.
void OpenHabitatWorkflow(QWidget& inoutParent, const QString& projectRoot, HabitatTerrainSource terrains);
} // namespace ludus::editor
