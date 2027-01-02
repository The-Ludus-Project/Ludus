#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/math/matrix.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/world_feature.hpp>

#include "internal/automatic_shader_format.h"
#include "internal/code_navigation.h"
#include "internal/controller.h"
#include "internal/external_code_editor.h"
#include "internal/graph_bindings.h"
#include "internal/render_graph_build_settings.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_code_document.h"
#include "internal/render_graph_creation.h"
#include "internal/render_graph_defaults.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_job.h"
#include "internal/render_graph_json_references.h"
#include "internal/render_graph_library_capture.h"
#include "internal/render_graph_light_transport.h"
#include "internal/render_graph_live_build.h"
#include "internal/render_graph_luminaire_coverage.h"
#include "internal/render_graph_preview_sources.h"
#include "internal/render_graph_provider_library_window.h"
#include "internal/render_graph_shader_explorer_window.h"
#include "internal/render_graph_shader_navigation.h"
#include "internal/render_graph_shader_target_window.h"
#include "internal/render_graph_shader_usages_window.h"
#include "internal/render_graph_source.h"
#include "internal/render_graph_source_watch.h"
#include "internal/shader_formatting.h"
#include "internal/viewport_frame_pump.h"
#include "internal/viewport_trace.h"
#include "internal/world_data_render_state.h"
#include "internal/world_lighting_coverage.h"

#include <ludus/content/render_graph_format/scene_domains.h>

#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QScopedPointer>
#include <QSharedPointer>
#include <QString>
#include <QTimer>
#include <QVector>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QAction;
class QComboBox;
class QDialog;
class QFormLayout;
class QLabel;
class QLineEdit;
class QMenu;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QSpinBox;
class QSplitter;
class QStackedWidget;
class QTabWidget;
class QTableWidget;
class QToolButton;
class QTreeWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
class ViewportGraphBinding;
struct WorldSurfaceBake;
struct ViewportRenderRecovery;
class ViewportRenderRecoveryNotice;
class RenderGraphLightTransportEditor;
class RenderGraphSceneDomainsEditor;
class RenderGraphSceneParticipationView;
class RenderGraphQuickAdd;
class RenderGraphRecovery;
struct RenderGraphTemplate;
struct RenderGraphResolutionSelection;
class CodeEditor;
class CodeEditorArea;
class CodeReferencesWindow;
class CodeDocumentTab;
class CodeDocumentController;
class GraphBindingsDocument;
class RenderGraphShaderAssistance;
class RenderGraphPassBindings;
struct ErrorListEntry;
class RayPathInspection;
class ViewportDebugPanel;
class RenderGraphCaptureProfile;
class RenderGraphLibraryCapture;
class RenderGraphPreview;
struct RenderGraphUniformRepair;
struct DeviceDemoGraphState;
struct RenderScene;
class RenderGraphWorker;
class RenderPreview;
class TextureViewer;
class RenderGraphResourceInspector;
class RenderLogicActions;
class RenderLogicPanel;
class RenderScriptActions;
class RenderScriptController;
class RenderScriptPanel;
class RenderScriptPreview;
class WorldDataDocument;
class WorldDataEditor;
class WorldDataGraphHost;
class WorldDataLiveSet;
class WorldDataWorld;
// RG3 Renderer workspace: edits one render-graph package through the typed
// RenderGraphDocument, and runs validation, builds and runtime cooking through
// the shared `ludus render-graph` backend on explicit immutable draft snapshots.
// Saved sources change only on Save. Diagnostics map to authored nodes and source
// lines. RG3b adds a node canvas over the same document operations and an explicit
// trusted preview of the cooked runtime generation on the World viewport device.
// A project without graphs/Main/main.lurender.json shows the engine default read-only;
// the first edit turns it into a project draft that Save creates under graphs/Main/.
//
// In the editor shell this is the render-graph canvas document: a source tree beside
// the Canvas, Source and Plan views. It owns no command buttons; the shell's renderGraph.*
// commands call its operations. Its node inspector and preview are panels the shell
// moves into the Properties and Render Preview tool windows (TakeInspectorPanel and
// TakePreviewPanel), and Tools > Options edits its build settings.
// See docs/development/render-graph-shader-editing.md#edit-and-reload-graphs-rg3,
// docs/development/render-graph-canvas.md#node-canvas-and-preview-rg3b,
// docs/development/render-graph-authoring.md#start-customizing-the-renderer and
// docs/development/editor-workspace.md#workspace-layout.
class RendererWorkspace final : public QWidget,
                                private CodeNavigationViewHost,
                                private RenderGraphShaderUsageHost,
                                private RenderGraphShaderExplorerHost,
                                private RenderGraphProviderLibraryHost,
                                private RenderGraphPreviewSourceHost,
                                private RenderGraphReferenceHost,
                                private ShaderFormatHost
{
    Q_OBJECT
public:
    explicit RendererWorkspace(const ToolingPaths& tooling, QWidget* parentOrNull = nullptr);
    ~RendererWorkspace() override;
    RendererWorkspace(const RendererWorkspace&) = delete;
    RendererWorkspace& operator=(const RendererWorkspace&) = delete;

    /// Hide the document header, sources and status while the shell focuses the active
    /// Source view or graph canvas. The API panel hides temporarily in Source focus.
    /// Canvas breadcrumbs and Back/Forward remain available. Restoring chrome preserves
    /// the user's source-tree visibility preference and selection.
    void SetChromeVisible(bool isVisible);
    /// Compact the existing views while Graph, Code and World share the well.
    void SetRenderingWorkspaceVisible(bool isVisible);
    /// Focus the active Source editor or graph canvas, preserving the selected view.
    void FocusActiveView();
    /// Select Source without changing its accepted text/history, preferring a selected shader
    /// when opening from the canvas. False when no source is available. GUI thread only.
    [[nodiscard]] bool ShowSourceView();
    /// Reveal the canvas and an editable package shader, keeping an existing shader visit intact.
    [[nodiscard]] bool ShowCanvasAndShader();
    /// Local view preferences only: project-relative graph, source selection and selected view.
    /// Never serializes draft bytes. Empty when no graph is loaded.
    [[nodiscard]] QJsonObject GetSourceViewState() const;
    /// Restore matching project-local view preferences through the existing graph owner.
    /// Invalid/missing graphs and attempts to replace a dirty graph preserve the current draft.
    /// No Save, setup repair or modal discard prompt. GUI thread only.
    [[nodiscard]] bool RestoreSourceViewState(const QJsonObject& state);

    /// Bind a project root and epoch; a different root closes the document and cancels jobs.
    /// The root is canonicalized, so a symlinked path binds the same project and its build
    /// tree; an empty or missing root closes the project. A bound project then shows its
    /// graphs/Main/main.lurender.json, or the engine default when it has none (or it cannot
    /// be loaded; the status line says why). Binding writes nothing.
    void SetProject(const QString& root, foundation::uint64 epoch);
    /// Attach the application's document tabs for shader editing and navigation.
    void SetCodeEditorArea(CodeEditorArea& inoutArea);
    /// Show Find References results from package shaders in `windowOrNull` (the
    /// References tool window, code editor M4) instead of the chooser beside the
    /// editor. The window may be destroyed first; null restores the chooser.
    void SetReferencesWindow(CodeReferencesWindow* windowOrNull);
    /// Show Used By results from package shaders in `windowOrNull` (the Used By tool
    /// window, code editor M7). The window may be destroyed first; null disables Used By.
    void SetShaderUsagesWindow(RenderGraphShaderUsagesWindow* windowOrNull);
    /// Run Used By for package shader `file` from its open code tab (opening the tab when it
    /// is closed): list the draft's graphs, nodes, programs and variants that compile it in
    /// the Used By window. False, showing nothing, when no window is attached or `file` is not
    /// a shader of the loaded package. Reads only the draft. GUI thread only.
    [[nodiscard]] bool ShowShaderUsages(const QString& file);
    /// Show generated target code for package shaders in `windowOrNull` (the Target Code tool
    /// window, code editor M7). The window may be destroyed first; null disables Target Code.
    void SetShaderTargetWindow(RenderGraphShaderTargetWindow* windowOrNull);
    /// Run Target Code for package Slang shader `file` from its open code tab (opening the tab
    /// when it is closed): compile the draft's selected context to Metal and link it to the
    /// source in the Target Code window. False, showing nothing, when no window is attached or
    /// `file` is not a shader of the loaded package. Writes no package file. GUI thread only.
    [[nodiscard]] bool ShowShaderTargetCode(const QString& file);
    /// Open package shader `file` at the line that declares entry function `function`
    /// (FindRenderGraphEntryFunctionLine in the draft), or at its first line when none does.
    /// outHasEntryLine says which. False, opening nothing, when `file` is not a package source.
    /// GUI thread only.
    [[nodiscard]] bool OpenShaderEntry(const QString& file, const QString& function, bool& outHasEntryLine);
    /// Open the source of stage `slot` of node `node` in `file`/`configuration` at its entry function
    /// and prefer its program context (rendering workspace RW2). When the canvas shows that
    /// configuration, the target keeps the canvas caller path, so nested passes stay distinct.
    /// Records the current location for the code header's Back. False, changing nothing, with the
    /// reason in outReason, when the slot has no registered program or source. GUI thread only.
    [[nodiscard]] bool OpenShaderStage(const QString& file,
                                       const QString& configuration,
                                       const QString& node,
                                       const QString& slot,
                                       QString& outReason);
    /// Show Shader Explorer results in `windowOrNull` (the Shader Explorer tool window, RW2). The
    /// window may be destroyed first; null detaches it.
    void SetShaderExplorerWindow(RenderGraphShaderExplorerWindow* windowOrNull);
    /// Reveal package source `file` in the attached Shader Explorer. False when no window is
    /// attached or the explorer lists no such source.
    [[nodiscard]] bool ShowInShaderExplorer(const QString& file);
    /// Show the draft's query providers in `windowOrNull` (the Algorithm Library tool window, #3695). The window may
    /// be destroyed first; null detaches it.
    void SetProviderLibraryWindow(RenderGraphProviderLibraryWindow* windowOrNull);
    /// Show the providers package source `file` declares in the attached Algorithm Library. False when no window is
    /// attached or `file` is not in the package.
    [[nodiscard]] bool ShowInProviderLibrary(const QString& file);
    /// Choose the query provider of the selected scene ray pass in a modal Algorithm Library over parentOrNull (this
    /// workspace when null). Needs no visible Properties. Reports in the status line when no such pass is selected.
    void ChooseQueryProvider(QWidget* parentOrNull = nullptr);
    /// Pin the active shader tab and its pass (true), or release the pin (false). A pin keeps the tab,
    /// stops canvas selection from following into it and is the code header's Back target after the
    /// canvas leaves it. False when no package shader tab is active. GUI thread only.
    bool SetShaderPinned(bool isPinned);
    [[nodiscard]] bool IsShaderPinned() const;
    /// The pinned location, valid while IsShaderPinned.
    [[nodiscard]] LUDUS_INLINE const RenderGraphShaderLocation& GetShaderPin() const noexcept
    {
        return mShaderPin;
    }
    /// The stage the code header shows, or empty.
    [[nodiscard]] LUDUS_INLINE const RenderGraphShaderTarget& GetShaderTarget() const noexcept
    {
        return mShaderTarget;
    }
    /// Restore the previous (or next) shader location: its canvas path, node, framing, code caret and
    /// context. A location whose pass, node, program or file no longer exists is dropped and reported
    /// in the code header, without moving focus. GUI thread only.
    bool StepShaderLocation(bool isForward);
    /// Pin the program the pinned pass compiles now, after it was rebound. False when nothing is pinned
    /// or the pass no longer exists.
    bool ReselectShaderPin();
    /// The code header row, or null before SetCodeEditorArea.
    [[nodiscard]] LUDUS_INLINE RenderGraphShaderNavigationBar* GetShaderNavigationOrNull() const noexcept
    {
        return mShaderNavigation.data();
    }
    /// The Shader sources list of the Render Preview panel (code editor M7): the programs the
    /// presented preview runs, linked to their sources and nodes. Owned by the preview panel.
    [[nodiscard]] LUDUS_INLINE RenderGraphPreviewSources& GetPreviewSources() noexcept
    {
        return *mPreviewSources;
    }
    /// Open an exact package-relative source in Code, retaining the current canvas location.
    [[nodiscard]] bool OpenGraphSource(const QString& file, bool isPreview = false);
    /// Ask for a new package-relative path for shader file `file` of the loaded package and rename or move it as one
    /// undoable edit (RenderGraphDocument::MoveShaderSource). The dialog keeps a rejected path and its repair visible.
    /// An open Code tab of the file follows it. False when the file is not a shader of the package or the author
    /// cancels. GUI thread only.
    bool RequestMoveShaderSource(const QString& file);
    [[nodiscard]] bool IsGraphCodeActive() const;
    void SetCodeFocused(bool isFocused);
    /// Open a root .lurender.json inside the project; its directory is the package root.
    [[nodiscard]] bool OpenGraph(const QString& path);
    /// Create and open a built-in raster, ReSTIR DI or visibility offscreen Renderer template in the selected project's
    /// graphs/name directory. Completion is asynchronous through JobFinished.
    /// Existing files and the current draft are retained if creation fails.
    [[nodiscard]] bool CreateGraph(const QString& name, const QString& templateIdentity = QStringLiteral("raster"));
    /// Create an empty library and reference in the selected configuration, or rebind the
    /// selected Subgraph. Opens its Default configuration; Save publishes the draft.
    /// Failure/cancellation preserves sources. GUI thread only.
    [[nodiscard]] bool CreateSubgraph(const QString& name);
    /// Prompt for an asset name and create/open the library in the current package.
    [[nodiscard]] bool PromptCreateSubgraph();
    /// True when a configuration is selected and no external source conflict exists.
    [[nodiscard]] bool CanCreateSubgraph() const;
    /// Create/select an empty configuration in the selected graph file. One undo step;
    /// Save publishes it. Invalid/duplicate names or external source conflicts preserve the draft.
    [[nodiscard]] bool CreateConfiguration(const QString& name);
    /// Copy the selected configuration, with its interface, nodes, edges and layout, as name in
    /// the same graph file and select the copy. One undo step; Save publishes. Invalid or
    /// duplicate names, a full file or external source conflicts preserve the draft and report
    /// the repair in the status line. GUI thread only.
    [[nodiscard]] bool DuplicateSelectedConfiguration(const QString& name);
    /// Rename the selected configuration to name and keep it selected
    /// (RenderGraphDocument::RenameConfiguration): its file's default and render modes and every
    /// Subgraph caller follow in the same undo step. When it is the configuration the World
    /// viewport builds, GetConfiguration follows the new name, and Undo/Redo follow it back.
    /// Invalid or duplicate names and external source conflicts preserve the draft and report the
    /// repair in the status line. Save publishes; GUI thread only.
    [[nodiscard]] bool RenameSelectedConfiguration(const QString& name);
    /// Copy the selected graph file, with every configuration, as a new `<name>.lurender.json`
    /// in this package and open its default configuration. Quick Add then lists it for Subgraph
    /// nodes. One undo step; Save publishes. Name or file conflicts, package limits or external
    /// source conflicts preserve the draft and report the repair. GUI thread only.
    [[nodiscard]] bool DuplicateSelectedGraph(const QString& name);
    /// Add or fill an empty reusable ReSTIR DI configuration in the selected graph file.
    /// Includes settings, shaders and automatically sized reservoirs in one undoable draft;
    /// Save publishes. Failures preserve sources and display a repair. GUI thread only.
    [[nodiscard]] bool ApplyRestirTemplate(const QString& configuration);
    /// Apply one built-in library template through the same undo/save path as the canvas picker.
    /// templateIdentity selects restir-di, visibility-buffer, visibility-secondary-rays, tiled-vbuffer-nee
    /// or compute-ray-tracing.
    /// Failure preserves sources and reports a repair. The optional budget request reports a
    /// required increase or supplies explicit approval; GUI thread only; Save publishes.
    [[nodiscard]] bool ApplyConfigurationTemplate(const QString& configuration,
                                                  const QString& templateIdentity,
                                                  RenderGraphTemplateBudgetIncrease* inoutBudgetOrNull = nullptr);
    /// The Apply Configuration Template dialog's proposed configuration name: proposed when applying it to the
    /// selected file creates no collision, else proposed with 2, 3, ... appended. On the root graph
    /// a name is used by an existing library file or a node of the selected configuration; in a
    /// library, by a nonempty configuration. Returns proposed when every candidate is used.
    [[nodiscard]] QString MakeTemplateConfigurationName(const QString& proposed) const;
    /// Delete the selected configuration in one undo step and select the asset default.
    /// Last configurations, referenced configurations and source conflicts preserve the
    /// draft and report the repair in the status line. Save publishes; GUI thread only.
    [[nodiscard]] bool RemoveSelectedConfiguration();
    /// Map the root graph's World viewport render modes to two of its configurations, or clear
    /// them when both names are empty. Properties, the canvas Render Modes dialog and the
    /// configuration menu share this edit (RenderGraphDocument::SetLightTransport). One undo step;
    /// Save publishes. A rejected request preserves the draft and reports the repair in the
    /// status line. The World viewport's Render mode menu follows DocumentChanged. GUI thread only.
    [[nodiscard]] bool SetLightTransport(const RenderGraphLightTransport& transport);
    /// Assign the selected root-graph configuration to mode, swapping the modes when the other one
    /// already uses it (AssignRenderGraphLightTransport). When the other mode has no configuration,
    /// opens the Render Modes dialog with this choice made instead, and returns false. Library
    /// files, single-configuration graphs and source conflicts are reported in the status line.
    /// GUI thread only.
    bool UseSelectedConfigurationAs(RenderGraphLightTransportMode mode);
    /// Copy the selected authored-node group to the system clipboard; writes no project files.
    /// Requires one configuration and no external source conflict. Failure retains clipboard data.
    [[nodiscard]] bool CopySelectedNodes();
    /// Paste the clipboard group into the displayed configuration at a scene position.
    /// Unique IDs, internal connections and layout are one undo step. Failure preserves the draft.
    [[nodiscard]] bool PasteNodes(QPointF position);
    /// Remove selected authored nodes and their incident connections in one undo step.
    void RemoveSelectedNodes();
    /// True with a loaded document, no job and no external source conflict. GUI thread only.
    [[nodiscard]] bool CanRemoveUnusedShaders() const;
    /// Remove unused shader registrations and exclusive sources in one undoable draft edit.
    /// Checks the whole loaded package; reports counts or repair details. Save publishes deletions.
    [[nodiscard]] bool RemoveUnusedShaders();
    /// Delete the selected Subgraph node with its library graph, the programs only that library
    /// names and the sources they free, in one undoable draft edit (RenderGraphDocument::
    /// RemoveSubgraphLibrary). Reports what was removed, or why nothing was, in the status line.
    /// Requires one selected Subgraph node, no job and no external source conflict. GUI thread only.
    [[nodiscard]] bool RemoveSelectedSubgraphLibrary();
    /// Shader sources mapped by the root manifest to the selected pipeline's program references
    /// or a legacy Raster's technique.
    /// Empty for resource/scene nodes or missing mappings. Never guesses from filenames.
    [[nodiscard]] QStringList GetSelectedShaderSources() const;
    /// True when a project is bound and no job or creation is running, so New Graph and
    /// Open Graph can start.
    [[nodiscard]] bool CanCreateGraph() const;
    /// Ask to save a dirty draft, then choose a graph name/template and start CreateGraph. False
    /// when CanCreateGraph() is false, a prompt is cancelled or creation cannot start.
    /// templateIdentity preselects a catalog graph; empty or unknown keeps the first template.
    [[nodiscard]] bool PromptNewGraph(const QString& templateIdentity = {});
    /// Open the Quick Add palette for the canvas configuration. A chosen node is added at
    /// scenePosition in one undoable edit; a chosen snippet opens Apply Configuration Template
    /// with it selected. False, with a status message, when no configuration is editable.
    [[nodiscard]] bool ShowQuickAdd(QPointF scenePosition);
    /// Open Quick Add listing only nodes with an input that accepts from, an output shown on the
    /// canvas (checked with CheckRenderGraphLinkToNewNode). A chosen node is added with that input's
    /// connector at inputPosition and connected from `from`, with its layout position, in one
    /// undoable edit. Snippets are not offered; clearing the filter in the palette inserts an
    /// unconnected node at inputPosition. False, with a status message, when no configuration is
    /// editable or from is not a displayed output.
    [[nodiscard]] bool ShowConnectQuickAdd(const QString& from, QPointF inputPosition);
    /// Ask to save a dirty draft, then choose a root .lurender.json in the project and open
    /// it. False when CanCreateGraph() is false, a prompt is cancelled or the graph cannot open.
    [[nodiscard]] bool PromptOpenGraph();
    /// Commit the focused Properties or pipeline field, docked or floating, then ask to save a dirty draft.
    /// True when the draft is clean, was saved or may be discarded; false keeps it after Cancel or a failed
    /// save. GUI thread only.
    [[nodiscard]] bool ConfirmDiscard();
    [[nodiscard]] bool IsDirty() const;
    [[nodiscard]] bool CanSave() const;
    /// Save the draft. An unedited engine default is not project content: nothing is written
    /// and the result is true. An edited default creates its package under graphs/Main/.
    /// Finishes the active inspector edit. Successful saves schedule a saved-source preview
    /// when Live Preview is enabled; validation/build failures preserve the working view.
    [[nodiscard]] bool Save();
    /// Milliseconds one Save may spend formatting all of its shaders before it writes them as typed.
    void SetShaderSaveTimeout(foundation::int32 milliseconds) noexcept
    {
        mShaderSaveMilliseconds = milliseconds;
    }
    /// Open the selected saved project source in the chosen native code editor.
    /// Pending edits require an explicit save; cancellation preserves all source text.
    [[nodiscard]] bool OpenSourceInCodeEditor();
    /// Adopt external saves if there are no conflicting local edits; writes nothing.
    [[nodiscard]] bool ReloadSourcesFromDisk();
    /// Reopen the saved package after Project Explorer removes files from it, or load the
    /// current project default when the root was removed. The caller has saved any edits.
    void ReloadAfterGraphRemoval();
    /// Stop watching the authored package before Project Explorer moves its whole folder: Windows cannot rename a
    /// directory while a file-system watcher holds it. RestoreSourceWatch watches the current document again.
    void ReleaseSourceWatch();
    /// Watch the current document's sources again after ReleaseSourceWatch; never writes files.
    void RestoreSourceWatch();
    /// True while the engine default is shown and Save has not created a project copy yet.
    [[nodiscard]] bool IsBuiltIn() const;
    /// Explicitly copy the shown engine default, with any draft edits, into graphs/Main/ in
    /// the project and continue editing it there. False when the default is not shown or the
    /// copy fails; an existing file at the destination is never replaced.
    [[nodiscard]] bool CustomizeBuiltIn();
    /// True with a loaded graph, no running renderer job and no external source conflict.
    [[nodiscard]] bool CanEditResolutionSettings() const;
    /// Update an exposed provider pair in one graph undo step; does not save files.
    [[nodiscard]] bool SetResolutionSettings(const RenderGraphResolutionSelection& selection,
                                             const QJsonValue& extent,
                                             const QJsonArray& scale,
                                             QString& outError);
    /// Add providers to an ordinary root configuration, preserving existing dimensions.
    /// Rejects ambiguous layouts without mutation. GUI thread only; Save remains explicit.
    [[nodiscard]] bool EnableResolutionSettings(QString& outError);
    [[nodiscard]] bool CanUndo() const;
    [[nodiscard]] bool CanRedo() const;
    void Undo();
    void Redo();
    /// Undo or redo to render-graph history position `cursor` in one step, restoring the selection and source
    /// view as Undo does. False leaves the draft unchanged.
    [[nodiscard]] bool JumpToHistory(foundation::int32 cursor);

    /// True when a document is open and no job or creation is running, so Validate, Build,
    /// Build & Preview and Cook Runtime can start.
    [[nodiscard]] bool CanBuild() const;
    /// Validate and dump the current draft snapshot. False when a job is active or nothing is open.
    [[nodiscard]] bool Validate();
    /// Build the draft snapshot's sibling .lushader.json into the project's render-graph build tree.
    [[nodiscard]] bool Build();
    /// Recompile/cook the immutable draft and preview only a current successful result. An
    /// unedited engine default previews the editor's prebuilt generation without a build.
    [[nodiscard]] bool BuildAndPreview();
    /// Authored configurations of the active root graph.
    [[nodiscard]] QStringList GetConfigurations() const;
    /// Effective authored configuration, resolving the asset default.
    [[nodiscard]] QString GetConfiguration() const;
    /// Choose an authored root configuration; unknown names are ignored.
    void SetConfiguration(const QString& configuration);
    /// Keep the project graph live in the World viewport, including external shader saves.
    void EnableWorldRendering();
    /// Use an existing shared native worker endpoint; empty retains the offline compiler path.
    void SetWorkerSocket(const QString& endpoint);
    /// Cook the last published build into a runtime generation for atomic activation.
    [[nodiscard]] bool CookRuntime();
    /// Cancel the running job or graph creation, and turn Live Preview off.
    void CancelJob();
    [[nodiscard]] bool IsJobActive() const;
    /// Includes waiting for the shader worker to start.
    [[nodiscard]] bool IsBuildPending() const;
    /// Turn background rebuilds of saved sources on or off. Turning it on schedules the
    /// saved version; successful saves and external refreshes coalesce into the newest
    /// saved build. Unsaved edits never trigger a build. Failures keep the working view.
    /// CancelJob and a project change turn it off. Emits
    /// LivePreviewChanged when the state changes.
    void SetLivePreview(bool isEnabled);
    [[nodiscard]] bool IsLivePreviewEnabled() const;
    /// Explicitly opt into advanced shader path overrides; two empty paths restore project
    /// detection. The validator and SPIRV-Cross overrides are kept.
    void SetBuildTools(const QString& helper, const QString& compiler);
    /// Replace the build settings that later builds use (Tools > Options). The worker socket
    /// is stored as an editor preference; tool overrides last until the project changes.
    void SetBuildSettings(const RenderGraphBuildSettings& settings);
    [[nodiscard]] const RenderGraphBuildSettings& GetBuildSettings() const noexcept
    {
        return mBuildSettings;
    }
    /// Shader tools the last successful build without overrides resolved from the project's
    /// SDK, or empty paths before such a build. Cleared when the project changes.
    [[nodiscard]] const RenderGraphBuildTools& GetResolvedBuildTools() const noexcept
    {
        return mResolvedTools;
    }
    /// SDK prefix of the last successful build without overrides, or empty.
    [[nodiscard]] const QString& GetResolvedSdk() const noexcept
    {
        return mResolvedSdk;
    }
    /// Publish a finished job result. Results for another request, project epoch or a
    /// closed document are ignored, so stale jobs never replace current diagnostics.
    void AcceptResult(const RenderGraphJobResult& result);

    [[nodiscard]] RenderGraphDocument& GetDocument() noexcept
    {
        return mDocument;
    }
    [[nodiscard]] const RenderGraphJobResult& GetLastResult() const noexcept
    {
        return mLastResult;
    }
    [[nodiscard]] bool SelectNode(const QString& file, const QString& configuration, const QString& node);
    /// Selected node as `file#configuration/node`, or empty.
    [[nodiscard]] QString GetSelection() const;
    /// Rows of the last published result, with structured validation batches shown once.
    /// Zero before any result. The shell's Error List shows
    /// the same rows in the same order (MakeRenderGraphErrorEntries).
    [[nodiscard]] foundation::int32 GetDiagnosticCount() const;
    /// Navigate to a diagnostic row's authored node (selecting it on the Canvas) or source
    /// line and column (showing it in the Source view). Graph jumps record a view visit even within
    /// the same configuration, reveal warning/error ports and open shared field controls. Invalid
    /// graph targets preserve selection/view/history and return false. Never changes document undo.
    [[nodiscard]] bool ActivateDiagnostic(foundation::int32 row);
    /// Open an exact JSON value from the named accepted report. A changed revision or digest
    /// returns false and preserves the current selection.
    [[nodiscard]] bool
    ActivateDiagnosticSite(foundation::uint64 request, foundation::int32 row, foundation::int32 index);
    /// Error List rows for the live analysis of every open package shader (code
    /// editor M4, CE10): each shader Code tab, or the Source pane when this
    /// workspace has no Code area. One row per marker, File is the package file
    /// and SourceIndex the marker's index in that file's editor.
    [[nodiscard]] QList<ErrorListEntry> GetAnalysisEntries() const;
    /// Show `file`'s editor and select its analysis marker `index`; false when the
    /// file is no longer open or the marker was replaced.
    [[nodiscard]] bool ActivateAnalysisDiagnostic(const QString& file, foundation::int32 index);
    [[nodiscard]] QString GetSourceFile() const;
    [[nodiscard]] foundation::int32 GetSourceLine() const;
    /// One-based Unicode scalar column of the Source view caret.
    [[nodiscard]] foundation::int32 GetSourceColumn() const;
    /// Canonical `<project>/out/render-graph/<package>/<graph>.lurgrt` path that Build and
    /// Cook Runtime write. Empty when nothing is open or the package lies outside the project.
    [[nodiscard]] QString GetRuntimePackagePath() const;
    /// Generation Preview Runtime loads: the editor's prebuilt engine default while the
    /// unedited default is shown (when this build has one), otherwise GetRuntimePackagePath().
    [[nodiscard]] QString GetPreviewPackagePath() const;
    [[nodiscard]] QString GetStatusText() const;
    /// Report the outcome of a command that started on this graph (for example binding it to Worlds) in the
    /// Renderer's own status line.
    void ShowStatus(const QString& message);
    /// The project's graph bindings draft, borrowed for the window's lifetime: configuration renames and
    /// deletions it names as a starting choice are refused here with their repair. Null disables the check.
    void SetGraphBindings(const GraphBindingsDocument* bindingsOrNull);
    /// Connect the project's World Data declarations, borrowed for the window's lifetime. The canvas then edits them,
    /// and the graph preview draws their packed records. Call once.
    void SetWorldData(WorldDataDocument& inoutDocument);
    /// Follow the World draft and selection that World Data reads, after every change. The document is borrowed until
    /// the next call; null closes the World.
    /// @param isShown Whether the scene of the preview source shows this World state. The preview takes new records
    /// only then, together with that scene.
    void SetWorldDataWorld(const WorldDataWorld* worldOrNull,
                           const QString& key,
                           const QStringList& selection,
                           bool isShown = true);
    /// Services behind the World Data window, or null before SetWorldData. Element providers connect here.
    [[nodiscard]] LUDUS_INLINE WorldDataGraphHost* GetWorldDataHostOrNull() const noexcept
    {
        return mWorldDataHostOrNull;
    }
    /// The World Data window, or null before it first opens.
    [[nodiscard]] LUDUS_INLINE WorldDataEditor* GetWorldDataEditorOrNull() const noexcept
    {
        return mWorldDataEditorOrNull;
    }
    /// Open the World Data window on a new declaration, for an existing input or, when input is empty, for a new one.
    /// @return False, with the reason in the status line, when the open graph cannot hold World Data.
    bool NewWorldData(const QString& input = {});
    /// Open the World Data window on a saved or draft declaration. False when it does not exist or the author keeps
    /// the edits the window holds.
    bool EditWorldData(const QString& entry);
    /// Ask about edits that the World Data window has not applied. False keeps them.
    [[nodiscard]] bool ConfirmLeaveWorldData();
    /// Add New World Data and the declarations of the open graph.
    void PopulateWorldDataMenu(QMenu& inoutMenu);
    /// The open graph's project-relative main.lurender.json when it is a project package root; empty for the
    /// built-in graph, a library file or a graph outside the project.
    [[nodiscard]] QString GetProjectRootGraphPath() const;
    /// Active graph state, manifest, configuration, preview currency and settings for Play on Device.
    [[nodiscard]] DeviceDemoGraphState GetDeviceDemoGraphState() const;
    /// Current source, activation, build or extraction diagnostic, even while another graph keeps rendering.
    [[nodiscard]] QString GetRenderProblem() const;
    /// Whether GetRenderProblem is the activation failure the shell's Error List shows, so the workspace's own status
    /// line becomes a compact link to it instead of repeating it.
    [[nodiscard]] bool IsRenderProblemInErrorList() const;
    /// Ask the shell to show its Error List, selecting the first problem (the viewport's problem chip uses it).
    void RequestErrorList()
    {
        Q_EMIT ErrorListRequested();
    }
    /// Ask the shell to show its Error List with the row of the given code selected, such as the viewport's
    /// World features line asking for graphics::renderer::WORLD_FEATURE_WARNING_CODE.
    void RequestErrorListEntry(const QString& code)
    {
        Q_EMIT ErrorListEntryRequested(code);
    }
    /// Last current activation failure, including the runtime status and candidate generation.
    /// Cleared by a replacement candidate or document change, independently of compiler results.
    [[nodiscard]] LUDUS_INLINE const QString& GetActivationProblem() const noexcept
    {
        return mActivationProblem;
    }
    /// Missing per-draw values problem (RenderGraphPreview::GetUniformRepair); empty when every drawn World object
    /// has the values its graph reads. MainWindow lists it as a RenderPreview error while no activation failure is.
    [[nodiscard]] LUDUS_INLINE const QString& GetUniformValuesProblem() const noexcept
    {
        return mUniformProblem;
    }
    /// Failure that prevents scene preparation. A decoded, preparing or active runtime may
    /// render even when a newer source build has failed.
    [[nodiscard]] QString GetScenePreparationProblem() const;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    /// Current viewport failure and its available recovery actions. Empty when the viewport has no error.
    [[nodiscard]] ViewportRenderRecovery GetViewportRenderRecovery() const;
    /// Open the diagnostic if it still belongs to the current renderer build and draft.
    [[nodiscard]] bool OpenViewportRenderDiagnostic(foundation::uint64 request, foundation::int32 row);
    /// Restart the current World's graphics session, optionally selecting the engine raster renderer.
    /// False when the World has no preview source or starting the replacement was rejected.
    [[nodiscard]] bool RestoreViewportPreview(bool shouldUseRaster);
#endif
    /// Advisory about how the displayed route lights the viewport's World, such as a slice-sampling luminaire panel
    /// placed for another scene. It never blocks preparation or rendering and is empty without one. Refreshed while
    /// the viewport is serviced, when the World, draft or configuration changes; RenderProblemChanged reports it.
    [[nodiscard]] LUDUS_INLINE const QString& GetRenderWarning() const noexcept
    {
        return mRenderWarning;
    }
    /// Advisory naming the World features the drawing graph does not render, such as an Atmosphere's sky under a graph
    /// whose ray kernel never calls EvaluateEnvironment (DescribeUnrenderedWorldFeatures). The graph still draws the
    /// rest of the World; empty when it renders every feature the World uses. Refreshed with GetRenderWarning, together
    /// with the World features table in Render Preview; RenderProblemChanged reports it.
    [[nodiscard]] LUDUS_INLINE const QString& GetOmittedFeatureWarning() const noexcept
    {
        return mOmittedFeatureWarning;
    }
    /// GetOmittedFeatureWarning as one short line for the viewport (SummarizeUnrenderedWorldFeatures); empty with it.
    [[nodiscard]] LUDUS_INLINE const QString& GetOmittedFeatureSummary() const noexcept
    {
        return mOmittedFeatureSummary;
    }
    /// Select and focus the World features table row of the first feature the drawing graph does not render, or its
    /// first row, so an author activating the RenderGraphFeatureNotRendered warning lands on the function to call.
    /// The caller shows the Render Preview tool window that hosts the table. GUI thread only.
    void RevealWorldFeatures();
    /// Explain in Render Preview's Scene participation panel how one World object takes part in each role of the
    /// drawing graph. The caller shows the Render Preview tool window that hosts the panel. GUI thread only.
    /// @param objectId World entity key; an entity without drawable content is reported as such.
    /// @param name Displayed name; empty shows objectId.
    void ShowObjectParticipation(const QString& objectId, const QString& name);
    /// Show the node that authors an operation of the drawing graph on the canvas, inside its nested graph, as one
    /// browser-history visit. @return False with the reason in the panel and status line when the draft no longer has
    /// it or a graph of another package draws.
    [[nodiscard]] bool RevealDrawingOperation(const QString& operation);
    /// The World edit that resolves GetRenderWarning, fitted around the viewport's current camera; Repair is None
    /// when the warning offers none. The caller confirms it with the user and applies it to the World as one
    /// undoable edit (WorldWorkspace::ApplyLuminaireRepair). GUI thread only.
    [[nodiscard]] RenderGraphLuminaireCoverage MakeRenderWarningRepair() const;
    /// The sun that resolves GetRenderWarning when the warning says the World renders almost black
    /// (DescribeWorldLighting); Repair is None otherwise. The caller confirms it with the user and applies it to the
    /// World as one undoable edit (WorldWorkspace::ApplySunRepair). GUI thread only.
    [[nodiscard]] WorldLightingCoverage MakeWorldLightingRepair() const;
    /// The World objects that lack per-draw values the drawing graph, or a replacement that failed for them, reads.
    /// The caller confirms the repair with the user, applies it to the World as one undoable edit
    /// (WorldWorkspace::ApplyUniformRepair) and then calls RestageAfterUniformRepair. Unavailable without the native
    /// preview. GUI thread only.
    [[nodiscard]] RenderGraphUniformRepair MakeUniformRepair() const;
    /// Stage the requested graph again after an applied repair whose ShouldRestage is set, since the activation
    /// discarded that replacement when it failed.
    /// @return False when the repair needs no restage or the graph cannot be staged; PreviewRuntime reports why.
    [[nodiscard]] bool RestageAfterUniformRepair(const RenderGraphUniformRepair& repair);
    /// Ask the shell to offer the Add values repair, as the viewport's recovery action does.
    void RequestUniformRepair()
    {
        Q_EMIT UniformRepairRequested();
    }
    /// True while the viewport requests the engine default, including its pending first frame.
    [[nodiscard]] LUDUS_INLINE bool IsUsingDefaultRenderer() const noexcept
    {
        return mIsDefaultPreview;
    }

    /// Node canvas over the selected configuration (RG3b).
    [[nodiscard]] RenderGraphCanvas& GetCanvas() noexcept
    {
        return *mCanvas;
    }
    /// Render scripts of the shown graph: their live state, drafts and stable identities (RS5).
    [[nodiscard]] RenderScriptController& GetRenderScripts() noexcept
    {
        return *mScriptsOrNull;
    }
    /// The one authoring transaction for scripts; the canvas, Details and the Scripts view share it.
    [[nodiscard]] RenderScriptActions& GetRenderScriptActions() noexcept
    {
        return *mScriptActionsOrNull;
    }
    /// The viewport opened a World or scene, possibly the same one again. Scripts limited to other targets stop and the
    /// rest start a new activation. An empty path means none is open.
    void EnterScriptTarget(const GraphBindingScope& target);
    /// Every edit of variables and events; the Variables view, the canvas, Details and World fields share it.
    [[nodiscard]] RenderLogicActions& GetRenderLogicActions() noexcept
    {
        return *mLogicActionsOrNull;
    }
    /// Follow the outer World's draft, which events watch and variables read. Empty for a scene.
    void SetScriptWorld(const QJsonObject& world);
    /// Show the Variables view, optionally at one variable or event.
    void ShowVariablesView(const QString& id = {}, bool isEvent = false);
    /// Open New Variable over inoutSurface for one World field.
    /// @return Why no variable can follow it now, with the repair; empty when the form opened.
    [[nodiscard]] QString CreateVariableFromField(QWidget& inoutSurface,
                                                  const QString& entity,
                                                  const QString& component,
                                                  const QString& field);
    /// Offer to supply a node's input from a variable, or to save its result to it, as a drop on the node does.
    void UseVariableOnNode(const QString& variable, const QString& node);
    /// Show the Scripts view, optionally at one script and a one-based line of its callback.
    void ShowScriptsView(const QString& script = {}, foundation::int32 line = 0, foundation::int32 column = 0);
    /// Move the selected node's inspector (fields, layout position, node creation and
    /// connections) into a shell tool window. Call once; the panel then lives under
    /// newParent but stays driven by this document's selection and edits.
    [[nodiscard]] QWidget* TakeInspectorPanel(QWidget* newParent);
    /// Move the runtime preview panel (Preview Runtime, status and image) into a shell tool
    /// window. Call once; the panel then lives under newParent.
    [[nodiscard]] QWidget* TakePreviewPanel(QWidget* newParent);
    /// Borrow the World viewport whose device and extraction feed the preview; null detaches.
    /// The source must outlive this workspace or be cleared first.
    void SetPreviewSource(RenderPreview* sourceOrNull);
    /// Native viewport policy, independent of the open source document.
    [[nodiscard]] LUDUS_INLINE ViewportGraphBinding* GetViewportBindingOrNull() const noexcept
    {
        return mBindingOrNull;
    }
    /// The borrowed World viewport renderer feeding the preview, or null.
    [[nodiscard]] LUDUS_INLINE RenderPreview* GetPreviewSourceOrNull() const noexcept
    {
        return mPreviewSourceOrNull;
    }
    /// Explicitly preview the last cooked runtime generation. False when the editor was built
    /// without the native GPU preview or the generation cannot be staged. Saved source
    /// requests keep using the built-in generation while its draft has unsaved edits.
    [[nodiscard]] bool PreviewRuntime(RenderGraphSource source = RenderGraphSource::Draft);
    /// Trusted preview, or null in builds without the native GPU preview.
    [[nodiscard]] RenderGraphPreview* GetPreviewOrNull() noexcept
    {
        return mPreviewOrNull;
    }
    /// Select only the shader helper and compiler. A CPU build never requires a GPU profile or worker.
    [[nodiscard]] LUDUS_INLINE const ToolingPaths& GetCpuBuildTools(QStringList& inoutArguments) const
    {
        appendShaderToolArguments(inoutArguments);
        return mTooling;
    }
    /// Session-only controls shared by the World inspector and Reference capture.
    [[nodiscard]] LUDUS_INLINE const QJsonObject& GetCaptureExecution() const noexcept
    {
        return mCaptureExecution;
    }
    LUDUS_INLINE void SetCaptureExecution(const QJsonObject& request)
    {
        mCaptureExecution = request;
    }
    /// Shared World graph controls in native GPU builds.
    [[nodiscard]] LUDUS_INLINE ViewportDebugPanel* GetDebugPanelOrNull() const noexcept
    {
        return mDebugPanelOrNull;
    }
    /// Renderer tab texture viewer, or null in builds without the native GPU preview.
    [[nodiscard]] TextureViewer* GetTextureViewerOrNull() noexcept
    {
        return mTextureViewerOrNull;
    }
    /// Ray path inspection of the World viewport's graph, or null in builds without the native
    /// GPU preview. The World viewport presents it; the shell's Ray Paths panel inspects it.
    [[nodiscard]] RayPathInspection* GetRayPathInspectionOrNull() noexcept
    {
        return mRayPathsOrNull;
    }
    /// Frame capture profile of the World viewport's drawing generation, which the Reference window
    /// requests before a graph capture; the workspace compiles it. Null without the native GPU preview.
    [[nodiscard]] RenderGraphCaptureProfile* GetCaptureProfileOrNull() noexcept
    {
        return mCaptureProfileOrNull;
    }
    /// Frame capture package of one library output of the World viewport's drawing generation, which the
    /// Reference window requests to capture a library the viewport does not show; the workspace compiles it
    /// from that generation's saved sources. Null without the native GPU preview.
    [[nodiscard]] RenderGraphLibraryCapture* GetLibraryCaptureOrNull() noexcept
    {
        return mLibraryCaptureOrNull;
    }
    /// Library configuration outputs of the loaded package that a frame capture can render, read from its
    /// saved graphs, since library captures are built from a generation's saved sources. Empty without a package.
    [[nodiscard]] QVector<RenderGraphCaptureTarget> GetCaptureTargets() const;
    /// Saved project roots and exports plus the viewport generation's library outputs.
    [[nodiscard]] QVector<RenderGraphCaptureTarget> GetComparisonTargets() const;
    /// Pin the saved package inputs before rendering a comparison.
    [[nodiscard]] QByteArray GetSavedCaptureIdentity(const RenderGraphCaptureTarget& target) const;
    /// Capture the rays a canvas node traces: a RayTracingPipeline or scene ComputePipeline node of
    /// the canvas document, or every ray pass of the drawing configuration for an empty node. The
    /// next click on the World viewport's graph output picks the pixel; the capture variant of the
    /// drawing generation is then compiled from that generation's saved sources and traced.
    /// @return False when capture is unavailable; the inspection reports why.
    [[nodiscard]] bool BeginRayPathCapture(const QString& node);
    /// Advance the preview from its source once (the timer calls this every display refresh).
    void ServicePreview();

Q_SIGNALS:
    void RenderingWorkspaceVisibilityChanged(bool isVisible);
    /// The scene of the preview source shows another World state, or another source was set.
    void PreviewWorldChanged();
    void ShaderCodeWorkspaceRequested();
    void GraphWorkspaceRequested();
    /// The canvas's Bind to World or Scene… asks to bind rootPath (project-relative main.lurender.json), starting
    /// from the displayed configuration.
    void BindToTargetsRequested(const QString& rootPath, const QString& configuration);
    /// Ask the shell to show this Source editor beside the existing World document.
    void CodeViewportRequested();
    /// Request that the shell toggle its reversible focus layout for this document.
    void FocusViewRequested();
    /// The Scene participation panel asks the shell to select this object in the World.
    void WorldObjectRequested(const QString& objectId);
    /// A viewport asked to see the problems listed for this graph; the shell shows its Error List.
    void ErrorListRequested();
    /// A viewport asked for the Add values repair (MakeUniformRepair); the shell confirms and applies it.
    void UniformRepairRequested();
    /// A viewport asked to see one listed problem, by its code; the shell shows the Error List with that row selected.
    void ErrorListEntryRequested(const QString& code);
    /// A shader editor's analysis markers changed or one closed; GetAnalysisEntries has the new rows.
    void AnalysisDiagnosticsChanged();
    void DocumentChanged();
    /// Node fields changed; the originating surface may retain its active controls.
    /// editOriginOrNull is borrowed during synchronous notification, or null for a full refresh.
    void NodeFieldsChanged(QWidget* editOriginOrNull);
    /// A node edit or shader navigation failed; includes the cause and repair instruction.
    void NodeOperationFailed(const QString& message);
    /// Select World entities that a World Data input reads.
    void WorldEntitiesRequested(const QStringList& entities);
    void JobFinished();
    /// What CanBuild, CanCreateGraph, IsJobActive or IsDirty report may have changed.
    void CommandsChanged();
    /// Live Preview was turned on or off (SetLivePreview, CancelJob or a project change).
    void LivePreviewChanged(bool isEnabled);
    /// A source/setup/extraction/activation diagnostic changed independently of a compiler job.
    void RenderProblemChanged();
    void CapturePlanReady(const QJsonObject& report);

private:
    QJsonObject mCaptureExecution;
    /// Why renaming or deleting configuration of the root graph would leave ludus.rendering.json naming a
    /// configuration that no longer exists, with the repair; empty when no binding starts with it.
    [[nodiscard]] QString getConfigurationBindingBlock(const QString& configuration) const;
    [[nodiscard]] bool startJob(const QString& action,
                                const QStringList& arguments,
                                bool shouldCaptureSnapshot,
                                bool shouldPreview = false,
                                RenderGraphSource source = RenderGraphSource::Draft,
                                const RenderGraphDocument* snapshotOrNull = nullptr);
    [[nodiscard]] bool startBuild(bool shouldPreview, RenderGraphSource source = RenderGraphSource::Draft);
    enum class PreviewTrigger : foundation::uint8
    {
        /// The user asked for a preview: always load it.
        Explicit,
        /// Live Preview asks after an open, a save or an edit: keep a generation that already shows this input.
        Automatic,
    };
    [[nodiscard]] bool buildAndPreview(RenderGraphSource source, PreviewTrigger trigger);
    /// Adopt the engine default generation that already loads or draws as the preview of source. False when it must be
    /// loaded; nothing changes then.
    [[nodiscard]] bool keepDefaultPreview(RenderGraphSource source);
    [[nodiscard]] bool isUneditedBuiltIn() const;
    /// Clear focus from a Properties or pipeline field: those fields enter the draft on focus loss.
    void commitFocusedField();
    [[nodiscard]] QString prepareShaderSave();
    [[nodiscard]] bool writeDocument();
    [[nodiscard]] bool openProjectGraph();
    void showDocument(const RenderGraphDocument& document);
    [[nodiscard]] QByteArray getBuildIdentity(RenderGraphSource source = RenderGraphSource::Draft) const;
    void scheduleLiveBuild(bool hasDebouncedSource = false);
    /// Build the current draft for Live Preview after shader typing paused (code editor M7), unless
    /// the same bytes were already submitted.
    void buildLiveDraft();
    [[nodiscard]] bool hasUnsavedShaderDraft() const;
    void refreshWatchedSources();
    void enableSceneMaterials();
    void makeSceneCompute();
    /// Re-probe the preview device's render-graph capabilities after it starts, stops or changes,
    /// and grey out the nodes and configurations it cannot run. No document or history change.
    void refreshDeviceProfile();
    /// Confirm, then switch the selected unavailable ray node to Compute BVH traversal in one
    /// undoable edit. Cancel (the default) leaves the draft unchanged.
    void useComputeBvhTraversal();
    /// Add the selected node's unavailability cause and repair to its context menu; none when it can run.
    void addAvailabilityActions(QMenu& inoutMenu, const QJsonObject& node);
    /// Create the script controller, its actions and the Scripts view over the native preview when there is one.
    void setupScripts();
    /// Create the variable operations and the Variables view, and accept variables on the canvas.
    void setupLogic();
    void refreshLogicSources();
    void showScriptProblem(const QString& message);
    class VariableDrop;
    class ScriptPreview;
    void createScriptPreview();
    /// Route renders and completed results between the native preview and the scripts.
    void connectScriptPreview();
    /// Follow the shown graph, configuration and binding; cheap when nothing changed.
    void refreshScriptContext();
    void refreshScriptNotes();
    /// Expanded operation path of a node on the shown canvas, for example "Main/map".
    [[nodiscard]] QString getScriptProducer(const QString& node) const;
    void addScriptActions(QMenu& inoutMenu, const QString& node);
    void populateScriptFields(const QString& node, QFormLayout& outFields, QWidget& inoutParent);
    /// True while the World viewport draws the shown graph and active configuration.
    [[nodiscard]] bool isDrawingShownGraph() const;
    void openScriptCode(const QString& id, foundation::int32 line, foundation::int32 column);
    void expandSceneBundle(bool isExpanded);
    void applySourceEdit();
    void setProblem(QString& inoutProblem, const QString& text);
    /// Set mExtractionProblem for the preview source's current scene; empty text clears it.
    void setExtractionProblem(const QString& text);
    void refreshRenderWarning(const RenderScene& scene);
    /// Declaration that the drawing graph's passes satisfy, or zero when it was not built from the selected Scene.
    [[nodiscard]] foundation::uint32 findSuggestedSceneIntent() const;
    /// Declare intent on the selected Scene node as one undoable edit shared by Properties, Details and the canvas
    /// menu. A failure is reported to editOriginOrNull, the status line and an open Details dialog.
    bool applySceneIntent(foundation::uint32 intent, RenderGraphSceneDomainsEditor* editOriginOrNull);
    void populateSceneDomains(const QJsonObject& node, QFormLayout& outFields, QWidget& inoutParent);
    void addSceneDomainActions(QMenu& inoutMenu, const QJsonObject& node);
    void refreshWorldDataContext();
    [[nodiscard]] WorldDataEditor& getWorldDataEditor();
    /// Canvas actions for the background when node is empty, or for an external Buffer node.
    void addWorldDataActions(QMenu& inoutMenu, const QJsonObject& node);
    void addWorldDataEntryAction(QMenu& inoutMenu, const QString& entry, const QString& text);
    /// Mark the canvas nodes whose input starts with prefix.
    void addWorldDataNotes(const QString& prefix, QMap<QString, RenderGraphScriptNote>& inoutNotes) const;
    void publishWorldData();
    void syncWorldDataPoses(const RenderScene& scene);
    /// Packed records of the shown World.
    /// @param outHasFailedReplacement Whether a problem left an input at the records of an earlier World.
    [[nodiscard]] QVector<WorldDataRecordSet> makeWorldDataRecords(bool& outHasFailedReplacement);
    /// Hand the records of the shown World to the preview, when they changed.
    void sendWorldData();
    void refreshWorldDataStates();
    void setupSceneParticipation();
    /// Select the Scene node that feeds the drawing graph; false with the reason in the panel.
    [[nodiscard]] bool revealDrawingScene();
    /// Include or, after confirmation, exclude one class in a role of the drawing graph's Scene.
    void repairSceneRole(content::render_graph_format::SceneRole role,
                         content::render_graph_format::SceneClass sceneClass,
                         bool isIncluded);
    /// Refill the Scene participation panel when the drawing or latest extraction, or the generation, changed.
    void refreshSceneParticipation();
    /// Fill the World features table from the drawing graph's support and mUnrenderedWorldFeatures.
    void refreshWorldFeatures();
    /// Show the current World features row's scene function and where to call it under the list.
    void refreshWorldFeatureDetail();
    void prepareDefaultPreview();
    void cancelDocumentJob();
    [[nodiscard]] bool canPreviewDocument();
    void renderTree(bool shouldRefreshInspector = true, QWidget* editOriginOrNull = nullptr);
    void renderInspector();
    void populateNodeFields(QFormLayout& outFields, QWidget& inoutParent);
    struct BufferSizingDraft final
    {
        QString File;
        QString Configuration;
        QString Node;
        QString Source;
        QString Type;
        foundation::int32 Mode = 1;
        foundation::int32 Count = 1;
        foundation::int32 Bytes = 0;
    };
    void editBufferSizing(QWidget& inoutParent, const BufferSizingDraft* pendingOrNull = nullptr);
    void returnToBufferSizing();
    void clearBufferSizingReturn();
    [[nodiscard]] CodeDocumentTab* openShaderCodeTab(const QString& file, bool isPreview);
    [[nodiscard]] CodeNavigation* OpenNavigationTarget(const CodeNavigationTarget& target) override;
    [[nodiscard]] CodeNavigation* ActivateNavigationView(CodeNavigation* viewOrNull, const QString& file) override;
    [[nodiscard]] bool ShowReferences(CodeNavigation& inoutOrigin, const CodeReferenceResults& results) override;
    [[nodiscard]] RenderGraphShaderUsages FindShaderUsages(const QString& source) const override;
    [[nodiscard]] bool IsShaderUseCurrent(const RenderGraphShaderUsages& usages,
                                          const RenderGraphShaderUse& use) const override;
    [[nodiscard]] bool OpenShaderUse(const RenderGraphShaderUse& use) override;
    [[nodiscard]] RenderGraphPreviewIdentity GetPresentedPreview() const override;
    [[nodiscard]] foundation::uint64 GetDraftRevision() const override;
    [[nodiscard]] bool IsPreviewCurrent(const RenderGraphPreviewIdentity& preview) const override;
    [[nodiscard]] RenderGraphPreviewPrograms
    FindPreviewPrograms(const RenderGraphPreviewIdentity& preview) const override;
    [[nodiscard]] bool IsPreviewProgramCurrent(const RenderGraphPreviewPrograms& programs,
                                               const RenderGraphPreviewProgram& program) const override;
    [[nodiscard]] bool OpenPreviewSource(const RenderGraphPreviewProgram& program, bool& outHasEntryLine) override;
    [[nodiscard]] bool ShowPreviewNode(const RenderGraphPreviewProgram& program) override;
    void RequestPreviewBuild() override;
    [[nodiscard]] bool OpenReferencedFile(const QString& file, foundation::int32 line) override;
    [[nodiscard]] RenderGraphShaderExplorer BuildShaderExplorer() const override;
    [[nodiscard]] bool OpenShaderExplorerStage(const RenderGraphShaderTarget& target, QString& outReason) override;
    [[nodiscard]] bool OpenShaderExplorerSource(const QString& file, QString& outReason) override;
    [[nodiscard]] bool ShowShaderExplorerNode(const RenderGraphShaderTarget& target, QString& outReason) override;
    [[nodiscard]] bool CaptureProviderRequest(const QString& draftDirectory,
                                              RenderGraphJobRequest& outRequest,
                                              QString& outReason) override;
    [[nodiscard]] ToolingPaths GetProviderTooling() const override;
    [[nodiscard]] foundation::uint64 GetProviderDraftRevision() const override;
    [[nodiscard]] RenderGraphNodeSelection GetProviderCaller() const override;
    [[nodiscard]] QStringList GetProviderPackageFiles() const override;
    [[nodiscard]] QByteArray GetProviderSource(const QString& file) const override;
    [[nodiscard]] QString DescribeProviderPreview() const override;
    [[nodiscard]] QStringList ListProviderRemovals(const RenderGraphNodeSelection& caller,
                                                   const QueryProviderChoice& choice) const override;
    [[nodiscard]] bool BindProvider(const RenderGraphNodeSelection& caller,
                                    const QueryProviderChoice& choice,
                                    QString& outReason) override;
    [[nodiscard]] bool CreateProviderDraft(const QueryProviderDraft& draft,
                                           const RenderGraphNodeSelection& caller,
                                           QString& outReason) override;
    [[nodiscard]] bool SetProviderDefault(const QString& slot, const QString& provider, QString& outReason) override;
    [[nodiscard]] bool OpenProviderSource(const QString& file, QString& outReason) override;
    [[nodiscard]] bool ShowProviderCaller(const RenderGraphNodeSelection& caller, QString& outReason) override;
    /// Render an accepted provider edit on every surface, or report the refusal to an open Details dialog.
    bool finishProviderEdit(RenderGraphDocumentStatus status, const QString& reason);
    void addProviderActions(QMenu& inoutMenu, const QJsonObject& node);
    /// Connect the canvas stage requests and selection to shader navigation; constructor only.
    void setUpShaderNavigation();
    /// Put the code header row at the top of the Code session header.
    void installShaderNavigation(QWidget& inoutHeader);
    [[nodiscard]] bool openShaderTarget(const RenderGraphShaderTarget& target, QString& outReason);
    [[nodiscard]] RenderGraphShaderLocation captureShaderLocation() const;
    [[nodiscard]] bool restoreShaderLocation(const RenderGraphShaderLocation& location, QString& outReason);
    /// Follow a canvas selection into the unpinned code tab without taking focus.
    void followShaderSelection(const QStringList& nodes);
    /// Refresh the pin's framing, caret and context while the canvas still shows its node.
    void refreshShaderPinLocation();
    /// Re-resolve the pin and the header target against the draft after an edit.
    void validateShaderNavigation();
    void releaseShaderPin();
    void resetShaderNavigation();
    void refreshShaderNavigation();
    /// Prefer `program`'s context in the open tab of `file`.
    void preferShaderContext(const QString& file, const QString& program);
    [[nodiscard]] CodeDocumentTab* findShaderTabOrNull(const QString& file) const;
    /// Coalesce Shader sources refreshes from preview and document signals into one per event loop turn.
    void schedulePreviewSourcesRefresh();
    void revealShaderCodeTab(CodeDocumentTab& inoutTab);
    void updateGraphCodeContext();
    void rememberGraphCodeOrigin();
    void returnToGraph();
    [[nodiscard]] CodeDocumentTab* activeGraphCodeTab() const;
    [[nodiscard]] const CodeEditor& activeGraphSourceEditor() const;
    /// The editor showing package `file` with live analysis, or null when it is not open.
    [[nodiscard]] CodeEditor* findAnalysisEditorOrNull(const QString& file) const;
    /// Every package file with an editor that can hold live analysis, in tab order.
    [[nodiscard]] QStringList getAnalysisFiles() const;
    [[nodiscard]] RenderGraphShaderAssistance* activeShaderAssistance() const;
    [[nodiscard]] QString shaderInterfaceFile() const;
    void setUpGraphCodeFormatting(CodeDocumentTab& inoutTab);
    void applySourceDiagnostics(CodeEditor& inoutEditor, const QString& file);
    void refreshGraphCodeDiagnostics();
    void openGraphCodeLine(const QString& file, foundation::int32 line, foundation::int32 column);
    void refreshShaderCodeTabs();
    void resetShaderCodeTabs();
    /// A draft edit of `file`; `isAdjustingLiteral` marks a scrub or color-picker step, which
    /// Live Preview follows without waiting for a pause.
    void sourceTextEdited(const QString& file, bool isAdjustingLiteral = false);
    void restoreShaderTabHistory(bool shouldRedo);
    void restoreGraphCodeSelection(const RenderGraphTextState& state);
    enum class SharedShaderFilePurpose : foundation::uint8
    {
        Include,
        BufferLayout,
    };
    [[nodiscard]] QString
    stageSharedShaderSource(QWidget& inoutParent, const QString& nearbyFile, SharedShaderFilePurpose purpose);
    void openNewSharedShaderSource(QWidget& inoutParent, const QString& nearbyFile);
    /// The rename or move dialog behind RequestMoveShaderSource, parented to the surface that asked.
    bool openMoveShaderSource(QWidget& inoutParent, const QString& file);
    /// Package folders that hold shader files, sorted; the root is not listed.
    [[nodiscard]] QStringList getShaderFolders() const;
    [[nodiscard]] QString insertSharedShaderInclude(QWidget& inoutParent, const QString& target);
    void addShaderBufferAccess();
    void populateBufferSizing(const QJsonObject& node, QFormLayout& outFields, QWidget& inoutParent);
    void populateNodeNameFields(QFormLayout& outFields, QWidget& inoutParent, QDialog* closeOnRenameOrNull = nullptr);
    /// Why the selected node cannot be renamed now, with the next step; empty when it can.
    [[nodiscard]] QString getRenameProblem() const;
    [[nodiscard]] bool renameSelectedNode(const QString& name, QString& outError);
    void promptRenameNode();
    void editGraphSettingsOnCanvas();
    void populateGraphSettings(QFormLayout& outFields, QWidget& inoutParent);
    void setGraphSetting(const QString& identity, const QJsonValue& value, QWidget* editOrigin);
    /// True when the selected file is the root graph, it has two configurations to map and no
    /// external source conflict blocks edits. outReason says why not.
    [[nodiscard]] bool canEditLightTransport(QString& outReason) const;
    void populateLightTransport(QFormLayout& outFields, QWidget& inoutParent);
    void addLightTransportActions(QMenu& inoutMenu);
    void editLightTransportOnCanvas(RenderGraphLightTransportMode mode = RenderGraphLightTransportMode::Rgb,
                                    const QString& configuration = {});
    bool setLightTransport(const RenderGraphLightTransport& transport,
                           RenderGraphLightTransportEditor* editOriginOrNull);
    [[nodiscard]] QWidget* createNodeOptionsEditor(QWidget& inoutParent);
    void editExposedOptionsOnCanvas();
    /// Open the selected node's modal Details.
    /// @param diagnosticField Field that a diagnostic names; it is outlined and the status text is shown as the error.
    /// @param requestedField Field that the user asked to edit; it is focused without an error.
    void editNodeOnCanvas(const QString& diagnosticField = {}, const QString& requestedField = {});
    void openNodeShader(const QString& shaderId, QWidget* editor);
    void renderEdges();
    void renderSource();
    // ShaderFormatHost: a file of the open package, from its tab or from the Source view.
    [[nodiscard]] ShaderFormatContext GetShaderFormatContext(const CodeDocumentTab* tabOrNull) const override;
    void restoreSourceHistory(bool shouldFocusSource = true);
    void renderStatus();
    void updateActions();
    void documentEdited(RenderGraphDocumentStatus status,
                        bool shouldRefreshInspector = true,
                        QWidget* editOriginOrNull = nullptr);
    void replaceSelectedField(const QString& field, const QJsonValue& value);
    void setSelectedNodeEnabled(bool isEnabled);
    void replaceSelectedNode(const QJsonObject& node);
    void editConfigurationInterface();
    void addNode();
    void showNodeContextMenu(const QPoint& globalPosition, bool isNodeContext, bool isConfigurationContext = false);
    void setupGraphSelection();
    void syncTreeSelection();
    void syncCanvasSelection(const QStringList& nodes);
    void promptCreateConfiguration();
    void promptDuplicateConfiguration();
    void promptRenameConfiguration();
    void promptDuplicateGraph();
    void promptConfigurationTemplate(const QString& templateIdentity = {});
    /// The edit whose capacity repair confirmTemplateRepair offers.
    enum class RepairOrigin : foundation::uint8
    {
        Template,
        Paste,
    };
    /// Ask in a message box over parent whether to apply the repair a failed template or
    /// cross-package paste attempt requested: a program-budget increase or removal of unused
    /// settings. Returns true and records the approval in inoutBudget when accepted; false when
    /// declined or nothing new was requested.
    [[nodiscard]] bool confirmTemplateRepair(RenderGraphTemplateBudgetIncrease& inoutBudget,
                                             QWidget* parent,
                                             RepairOrigin origin = RepairOrigin::Template);
    /// Add one catalog node to the canvas configuration, optionally at a layout position.
    /// With from and input, the node's input is connected from `from` in the same edit, and
    /// positionOrNull is where that input's connector goes instead of the node's corner.
    void addNodeTemplate(const RenderGraphTemplate& entry,
                         const QPoint* positionOrNull,
                         const QString& from = {},
                         const QString& input = {});
    void insertQuickAddTemplate(const RenderGraphTemplate& entry, const QString& input);
    void activateSelectedNode();
    void openSourceLine(const QString& file, foundation::int32 line, foundation::int32 column = 0);
    /// Mark the shown source's messages from the last result. A new result always replaces
    /// them; otherwise an unchanged result/project/file keeps the editor's anchored markers.
    void updateSourceDiagnostics(bool isNewResult);
    /// Refresh canvas report availability and currency after edits, saves and configuration changes.
    [[nodiscard]] bool isCurrentDiagnosticRevision(const RenderGraphJobRequest& request) const;
    void updateCanvasDiagnostics();
    [[nodiscard]] QJsonObject getDiagnosticLocation(foundation::int32 row) const;
    [[nodiscard]] QJsonObject selectedConfiguration() const;
    [[nodiscard]] QJsonObject selectedNode() const;
    /// The selected node's stored canvas position, or the origin when its graph stores none.
    [[nodiscard]] QPoint getSelectedNodePosition() const;
    [[nodiscard]] QString buildDirectory() const;
    [[nodiscard]] QString captureBuildDirectory() const;
    [[nodiscard]] QString manifestFile() const;
    void renderCanvas();
    void setupResourceInspection();
    void updateResourceInspection();
    void renderPreview();
    void renderSourceStatus();
    void rememberSourceSplitter();
    [[nodiscard]] bool isGraphCodeVisible() const;
    void updateSourceInterfaceVisibility();
    void updateSourceInterfaceContents();
    [[nodiscard]] RenderGraphShaderTarget getBindingTarget() const;
    void updateChromeVisibility();
    void openSubgraph(const QString& asset, const QString& configuration, const QString& instance);

    static constexpr foundation::int32 FILE_ROLE = Qt::UserRole;
    static constexpr foundation::int32 CONFIGURATION_ROLE = Qt::UserRole + 1;
    static constexpr foundation::int32 NODE_ROLE = Qt::UserRole + 2;
    ToolingPaths mTooling;
    QString mProjectRoot;
    const GraphBindingsDocument* mGraphBindingsOrNull = nullptr;
    foundation::uint64 mEpoch = 0;
    foundation::uint64 mNextRequest = 0;
    foundation::uint64 mActiveRequest = 0;
    foundation::uint64 mValidatedRevision = 0;
    bool mIsValidated = false;
    bool mIsRendering = false;
    bool mIsGraphSettingsSectionExpanded = false;
    bool mIsRenderModesSectionExpanded = true;
    bool mIsChromeVisible = true;
    bool mIsRenderingWorkspaceVisible = false;
    /// The outline was open when the Source view hid it, and comes back with the next view.
    bool mIsOutlineRestoredAfterSource = false;
    foundation::int32 mFocusRestoreView = 0;
    foundation::int32 mShaderSaveMilliseconds = SHADER_SAVE_MILLISECONDS;
    bool mHasResult = false;
    bool mIsLivePreviewEnabled = false;
    RenderGraphDocument mDocument;
    RenderGraphRecovery* mRecovery;
    QScopedPointer<RenderScriptPreview> mScriptPreview;
    /// Owned children, created after the preview and destroyed before it.
    RenderScriptController* mScriptsOrNull = nullptr;
    RenderScriptActions* mScriptActionsOrNull = nullptr;
    RenderScriptPanel* mScriptPanelOrNull = nullptr;
    RenderLogicActions* mLogicActionsOrNull = nullptr;
    RenderLogicPanel* mLogicPanelOrNull = nullptr;
    /// Borrowed project declarations and the owned children that read them; null before SetWorldData.
    WorldDataDocument* mWorldDataOrNull = nullptr;
    WorldDataGraphHost* mWorldDataHostOrNull = nullptr;
    WorldDataLiveSet* mWorldDataLiveOrNull = nullptr;
    WorldDataEditor* mWorldDataEditorOrNull = nullptr;
    QJsonObject mScriptWorld;
    GraphBindingScope mScriptTarget;
    /// Document revision the scripts were last checked for.
    foundation::uint64 mScriptRevision = 0;
    bool mHasUncheckedScripts = true;
    /// Drawing generation that new script values join.
    foundation::uint64 mScriptGeneration = 0;
    /// Last view handed to the preview, so a script value can redraw it.
    graphics::renderer::ViewDescription mScriptView;
    RenderGraphCodeDocument mSourceDocument;
    QPointer<CodeEditorArea> mShaderCodeArea;
    QPointer<CodeReferencesWindow> mReferencesWindow;
    QPointer<RenderGraphShaderUsagesWindow> mShaderUsagesWindow;
    QPointer<RenderGraphShaderTargetWindow> mShaderTargetWindow;
    QPointer<RenderGraphShaderExplorerWindow> mShaderExplorerWindow;
    QPointer<RenderGraphProviderLibraryWindow> mProviderLibraryWindow;
    /// Code header row (RW2); owned by the Code session header once installed, which can be
    /// destroyed before this workspace.
    QPointer<RenderGraphShaderNavigationBar> mShaderNavigation;
    RenderGraphShaderVisits mShaderVisits;
    /// Stage the code header shows, and the source it applies to.
    RenderGraphShaderTarget mShaderTarget;
    QString mShaderTargetFile;
    /// The pinned tab and location; the tab may close first, which releases the pin.
    QPointer<CodeDocumentTab> mShaderPinTab;
    RenderGraphShaderLocation mShaderPin;
    /// True while following a canvas selection: tabs open without focus or a workspace switch.
    bool mIsFollowingShaderSelection = false;
    /// True while a shader location is restored; its own selection changes are not followed.
    bool mIsRestoringShaderLocation = false;
    /// The canvas caller path as of the last completed visit (RenderGraphHistory::Changed).
    QVector<RenderGraphHistoryLocation> mShownCanvasPath;
    RenderGraphNodeSelection mGraphCodeOrigin;
    bool mIsCodeFocused = false;
    BufferSizingDraft mPendingBufferSizing;
    ExternalCodeEditor mCodeEditor;
    RenderGraphJob mJob;
    RenderGraphCreation mCreation;
    RenderGraphJobResult mLastResult;
    QString mSelectedFile;
    QString mSelectedConfiguration;
    QString mSelectedNode;
    QStringList mSelectedNodes;
    QLabel* mPath;
    QStackedWidget* mContent;
    QLabel* mEmptyMessage;
    QPushButton* mCreateFirst;
    QComboBox* mConfiguration;
    QTreeWidget* mTree;
    QWidget* mNavigation;
    QScrollArea* mStatusPanel;
    /// Status panel and the problem chip that replaces it while the Error List shows the problem.
    QWidget* mStatusRow;
    QToolButton* mProblemChip;
    // Keep the layout shared with the graph authoring library, which is compiled independently of GPU preview.
    ViewportRenderRecoveryNotice* mPreviewRecoveryOrNull = nullptr;
    QPushButton* mSourcesToggle;
    QTabWidget* mViews;
    QScrollArea* mInspectorPanel;
    QWidget* mInspector;
    QFormLayout* mFields;
    QSpinBox* mLayoutX;
    QSpinBox* mLayoutY;
    QComboBox* mNewKind;
    QLabel* mNodeCreationMessage;
    QTableWidget* mEdges;
    QComboBox* mEdgeFrom;
    QComboBox* mEdgeTo;
    /// Counts and outputs of the configuration, shown in Properties while no node is selected.
    QLabel* mGraphSummary;
    /// Layout position and Remove; shown only with a selection.
    QWidget* mNodeTools;
    /// The selection's connections, endpoint pickers and Connect/Disconnect; shown only with a selection.
    QWidget* mConnections;
    QLabel* mConnectionsHeading;
    QWidget* mGraphSourceHeader;
    QPushButton* mReturnToGraph;
    QComboBox* mSourceFile;
    CodeEditor* mSource;
    CodeDocumentController* mSourceController;
    ShaderFormatting* mSourceFormatting;
    LuslFormatCache mShaderFormatStyle;
    RenderGraphShaderAssistance* mSourceAssistance;
    QPlainTextEdit* mSourceInterface;
    /// On the interface page, which a code area adopts and may destroy before this workspace.
    QPointer<RenderGraphPassBindings> mPassBindings;
    QSplitter* mSourceSplit;
    QPushButton* mSourceInterfaceToggle;
    QPushButton* mAddShaderBufferAccess;
    QPushButton* mSourceFocusToggle;
    QLabel* mSourceStatus;
    foundation::uint64 mSourcePresentedGeneration = 0;
    bool mHasSourcePresentedCatalogue = false;
    bool mIsSourcePreviewPreparing = false;
    RenderGraphBuildSettings mBuildSettings;
    RenderGraphBuildTools mResolvedTools;
    QString mResolvedSdk;
    QAction* mCustomize;
    RenderGraphLiveBuild mLiveBuild;
    RenderGraphSourceWatch mSourceWatch;
    RenderGraphWorker* mWorkerOrNull = nullptr;
    bool mHasPendingWorkerBuild = false;
    bool mShouldPreviewAfterWorker = false;
    RenderGraphSource mSourceAfterWorker = RenderGraphSource::Draft;
    bool mIsWorldRenderingEnabled = false;
    bool mIsDefaultPreview = false;
    bool mHasPendingSourceChange = false;
    QString mBuildProblem;
    QString mSourceProblem;
    QString mExtractionProblem;
    QString mActivationProblem;
    QString mUniformProblem;
    QString mRenderWarning;
    QString mOmittedFeatureWarning;
    QString mOmittedFeatureSummary;
    /// Whether mRenderWarning is the slice-sampling-luminaire coverage warning, which offers a repair.
    bool mIsLuminaireWarning = false;
    /// The World lighting check mRenderWarning reports when it is not the luminaire warning.
    WorldLightingCoverage mWorldLighting;
    /// World, document and configuration the warning was computed for.
    QByteArray mRenderWarningIdentity;
    QLabel* mStatus;
    RenderGraphCanvas* mCanvas;
    RenderGraphResourceInspector* mResourceInspectorOrNull = nullptr;
    RenderGraphQuickAdd* mQuickAdd;
    /// Canvas scene position where Quick Add last opened; chosen nodes are placed there.
    QPointF mQuickAddPosition;
    /// Output a filtered Quick Add connects from; empty for an unfiltered palette.
    QString mQuickAddSource;
    QWidget* mPreviewPage;
    QWidget* mPreviewImage;
    QLabel* mPreviewStatus;
    QPushButton* mPreviewButton;
    /// World features table in Render Preview: one row per graphics::renderer::WorldFeature with the drawing graph's
    /// support, the scene function that draws the feature and where to call it. Only the feature and support columns
    /// show; mWorldFeatureDetail shows the other two for the current row.
    QTableWidget* mWorldFeatures;
    /// Under the World features list: the current row's scene function and where to call it.
    QLabel* mWorldFeatureDetail;
    /// Under the World features: the programs the presented preview runs, linked to source (code editor M7).
    RenderGraphPreviewSources* mPreviewSources;
    RenderGraphSceneParticipationView* mSceneParticipation;
    QString mParticipationObject;
    QString mParticipationName;
    QByteArray mParticipationIdentity;
    QElapsedTimer mParticipationTimer;
    QTimer mPreviewSourcesRefresh;
    /// Features of the latest World extraction the drawing graph does not render; refreshed with the warning.
    graphics::renderer::WorldFeatureMask mUnrenderedWorldFeatures = 0;
    RenderPreview* mPreviewSourceOrNull = nullptr;
    ViewportGraphBinding* mBindingOrNull = nullptr;
    RenderGraphPreview* mPreviewOrNull = nullptr;
    ViewportDebugPanel* mDebugPanelOrNull = nullptr;
    /// Renderer tab texture viewer; null in builds without the native GPU preview.
    TextureViewer* mTextureViewerOrNull = nullptr;
    /// Ray path inspection of mPreviewOrNull; null in builds without the native GPU preview.
    RayPathInspection* mRayPathsOrNull = nullptr;
    /// Diagnostic package the running ray-path-capture job writes.
    QString mRayPathPackage;
    /// Capture profile of mPreviewOrNull's drawing generation; null without the native GPU preview.
    RenderGraphCaptureProfile* mCaptureProfileOrNull = nullptr;
    /// Generation and `.lurgcp` destination of the running capture-profile job.
    QByteArray mCaptureProfileIdentity;
    QString mCaptureProfilePackage;
    /// Library capture of a library output of mPreviewOrNull's drawing generation; null without the native
    /// GPU preview.
    RenderGraphLibraryCapture* mLibraryCaptureOrNull = nullptr;
    /// Generation, target and `.lurgrt` destination of the running capture-library job.
    QByteArray mLibraryCaptureIdentity;
    RenderGraphCaptureTarget mLibraryCaptureTarget;
    QString mLibraryCapturePackage;
    /// Compile the capture variant of the frozen generation from its saved source snapshot.
    void startRayPathBuild();
    /// Compile, or reuse, the capture profile of a generation from its saved source snapshot.
    void startCaptureProfileBuild(const QByteArray& generationIdentity);
    /// Report the capture-profile job's outcome to mCaptureProfileOrNull and drop superseded profiles.
    void finishCaptureProfileBuild(const RenderGraphJobResult& result);
    /// Compile, or reuse, the library capture of a library output of a generation from its saved sources.
    void startLibraryCaptureBuild(const QByteArray& generationIdentity, const RenderGraphCaptureTarget& target);
    /// Report the capture-library job's outcome to mLibraryCaptureOrNull.
    void finishLibraryCaptureBuild(const RenderGraphJobResult& result);
    /// Append the shader worker endpoint a capture build shares with graph builds, when one is available.
    QByteArray mQueuedGraphEditInput;
    GraphEditTrace mQueuedGraphEdit;
    ViewportTraceToken mQueuedGraphEditStage;
    ViewportTraceToken mWorkerStartupTrace;
    void queueGraphEditTrace(RenderGraphSource source);
    void appendWorkerSocketArgument(QStringList& inoutArguments);
    /// Shader tool selection shared by graph builds and capture builds.
    void appendShaderToolArguments(QStringList& inoutArguments) const;
    void appendBuildToolArguments(QStringList& inoutArguments) const;
    QTimer mSourceEditDebounce;
    /// Result, project and file whose diagnostics the Source view marks.
    foundation::uint64 mSourceDiagnosticsRequest = 0;
    foundation::uint64 mSourceDiagnosticsEpoch = 0;
    QString mSourceDiagnosticsFile;
    ViewportFramePump mPreviewPump;
    foundation::uint64 mPreviewDeviceSerial = 0;
    /// Device serial the canvas's device profile was probed from; 0 for none.
    foundation::uint64 mProfiledDeviceSerial = 0;
    foundation::uint64 mPreviewRevision = 0;
    bool mArePreviewInputsDirty = true;
    /// Uploaded World Data waits for a view revision that binds it.
    bool mHasNewWorldData = false;
    bool mIsWorldDataShown = true;
    /// Counts the World states that SetWorldDataWorld supplied.
    foundation::uint64 mWorldDataState = 0;
    QJsonObject mWorldDataDraft;
    /// World state of the last valid records of each input.
    QHash<QString, foundation::uint64> mWorldDataStates;
    QVector<WorldDataRecordSet> mSentWorldData;
    bool mHasSentFailedWorldData = false;
    QSize mPreviewTargetSize;
    QByteArray mPreviewSceneIdentity;
    /// World revision whose extraction reported mExtractionProblem.
    foundation::uint64 mExtractionProblemWorldRevision = 0;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    foundation::uint64 mPreviewWorldRevision = 0;
    /// World revision of the extraction behind mPreviewRevision. An empty World updates
    /// mPreviewWorldRevision without extracting, so frames still show this one.
    foundation::uint64 mExtractedWorldRevision = 0;
    foundation::uint64 mPreviewValidationRequest = 0;
    foundation::uint64 mSequencePreviewRevision = 0;
#endif
    QSharedPointer<const WorldSurfaceBake> mPreviewSurfaceBake;
    /// Semantic graph inputs of the runtime request; older activation errors cannot fail a new draft.
    QByteArray mPreviewInputIdentity;
    RenderGraphSource mPreviewSourceVersion = RenderGraphSource::Draft;
    foundation::math::Matrix4 mPreviewWorldToClip = foundation::math::Matrix4::Identity();
    foundation::float32 mPreviewExposureStops = 0;
    foundation::float32 mPreviewGlassThicknessMetres = 0;
    graphics::renderer::ScreenSpaceDiffuse mPreviewDiffuseBounce = graphics::renderer::ScreenSpaceDiffuse::Off;
    graphics::renderer::ExposureMode mPreviewExposureMode = graphics::renderer::ExposureMode::Graph;
    foundation::float32 mPreviewExposureValue100 = 0;
    bool mShouldShowPreviewWorkLight = false;
    graphics::renderer::DeferredLightingView mPreviewLightingView = graphics::renderer::DeferredLightingView::Final;
    foundation::uint64 mPreviewLightingViewSourceId = 0;
};
} // namespace ludus::editor
