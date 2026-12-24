#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/render_graph_pipeline_node.h"
#include "internal/render_graph_scene_query_budgets.h"
#include "internal/render_graph_shader_entries.h"
#include "internal/render_graph_shader_language.h"
#include "internal/render_graph_shader_usages.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;
class QTabWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Edits read inputs and paired writable resources, program references, state and invocation.
/// Each writable row creates both ports and serializes their target association automatically.
/// Ray pipelines and scene compute passes show Launch size and automatic state; adding or removing a
/// ComputePipeline's Scene input applies that profile's state and invocation defaults.
/// Completed control edits emit a candidate for the document's undoable draft.
/// The document owns acceptance and Save; this widget never builds shaders. GUI thread only.
class RenderGraphPipelineEditor final : public QWidget
{
    Q_OBJECT
public:
    explicit RenderGraphPipelineEditor(const QJsonObject& node, QWidget* parentOrNull = nullptr);

    /// Add shared finite option controls as an authorable pipeline part; ownership transfers to this widget.
    void AddOptionsEditor(QWidget* editor);
    /// Show clickable part cards above the shared controls, keeping selection during edits.
    void ShowParts();

    /// Adopt document-assigned program names without emitting another edit or replacing controls.
    void SetShaderAssignments(const QJsonArray& shaders);
    /// Show the same program, entry point and source as stage navigation for each slot in row order. Offer
    /// `folders` (package-relative, empty for the root) for new programs. Until the author picks a folder, new
    /// programs follow the folder of this pipeline's first assigned source. Emits nothing.
    void SetShaderStages(const QList<RenderGraphNodeStage>& stages, const QStringList& folders);
    /// Refresh the selected slot from the latest draft, including unsaved code edits.
    void SetEntryChoices(const ShaderEntryChoices& choices);
    void ShowEntryError(const QString& error);
    /// Add shared scene-ray budget controls once, after construction, for a ray pipeline.
    /// Commits propose manifest edits separately from node state; the document owns acceptance.
    void AddSceneQueryBudgets(const RenderGraphSceneQueryBudgets& budgets);

Q_SIGNALS:
    /// A completed edit proposes the node and the language and package folder (empty for the root) of new program
    /// sources.
    void Edited(const QJsonObject& node, RenderGraphShaderLanguage newShaderLanguage, const QString& newShaderFolder);
    void EntryChoicesRequested(const RenderGraphNodeStage& stage);
    void EntryEditRequested(const ShaderEntryEdit& edit);
    /// Open the selected entry point by assignment ID without editing the draft.
    void ShaderOpenRequested(const QString& shaderId);
    /// Request the Algorithm Library for this ray pass's query provider; no draft edit is made.
    void QueryProviderChoiceRequested();
    /// Request a package-local include from the owning workspace.
    void SharedShaderFileRequested();
    /// Request renaming or moving the selected row's package-relative source file; no draft edit is made.
    void ShaderSourceMoveRequested(const QString& source);
    /// A completed budget edit proposes the shared technique's limits; no node fields change.
    void SceneQueryBudgetsEdited(const RenderGraphSceneQueryBudgets& budgets);

private:
    bool eventFilter(QObject* watched, QEvent* event) override;
    [[nodiscard]] QTableWidget*
    createTable(const QString& name, const QStringList& fields, const QStringList& defaults);
    /// A one-line summary at the top of the Shaders part, with the full rules behind a Learn more toggle.
    void addShadersHelp();
    void addColorOutputEditor();
    void updateColorOutputAccess(QJsonObject& inoutInvocation, bool isShaderWritable);
    void addDrawSelection(QFormLayout& outForm);
    void addProperties(QFormLayout& outForm, const QString& name);
    void addRayStateProperties(QFormLayout& outForm);
    void addSceneComputeStateProperties(QFormLayout& outForm);
    void publishEdit();
    /// Build the copyable shader details and navigation controls in the Shaders part.
    void addShaderDetails(QTableWidget& inoutTable);
    /// Refresh the selected stage without editing the assignment.
    void showShaderDetails();
    void requestEntryEdit(ShaderEntryAction action);
    void connectChoices(QTableWidget& inoutTable, foundation::int32 row);
    QJsonObject mNode;
    QTabWidget* mTabs;
    QWidget* mPartsOrNull = nullptr;
    QWidget mRetiredParts;
    // Initialized before the tables: creating the Shaders table sets these controls.
    QList<RenderGraphNodeStage> mShaderStages;
    QLineEdit* mProgramNameOrNull = nullptr;
    QComboBox* mEntryPointOrNull = nullptr;
    QPushButton* mAddEntryOrNull = nullptr;
    QPushButton* mDeleteEntryOrNull = nullptr;
    QPushButton* mUnassignOrNull = nullptr;
    QLabel* mEntryErrorOrNull = nullptr;
    QPushButton* mOpenEntryPointOrNull = nullptr;
    QLineEdit* mProgramSourceOrNull = nullptr;
    QPushButton* mMoveSourceOrNull = nullptr;
    QComboBox* mNewShaderFolderOrNull = nullptr;
    bool mHasChosenFolder = false;
    QTableWidget* mInputs;
    QTableWidget* mOutputs;
    QTableWidget* mShaders;
    QLabel* mError;
};
} // namespace ludus::editor
