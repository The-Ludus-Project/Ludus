#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>

#include "render_graph_layout_policy.h"
#include "render_graph_package_policy.h"

#include "internal/code_document.h"
#include "internal/document_history.h"
#include "internal/render_graph_light_transport.h"
#include "internal/render_graph_scene_query_budgets.h"
#include "internal/render_graph_script_files.h"
#include "internal/render_graph_shader_language.h"
#include "internal/render_graph_source.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QMap>
#include <QPoint>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

namespace ludus::editor
{
struct QueryProviderChoice;
struct QueryProviderDraft;
struct ShaderEntryEdit;
struct ShaderResourceEdit;

/// Non-authoring cursor hint for the source transaction restored by Undo/Redo.
struct RenderGraphTextState final
{
    QString File;
    CodeTextSelection Selection;
};

/// Non-authoring selection restored by a structural edit's Undo/Redo on the GUI thread.
struct RenderGraphNodeSelection final
{
    QString File;
    QString Configuration;
    QString Node;

    [[nodiscard]] bool operator==(const RenderGraphNodeSelection& other) const = default;
};

/// Complete authored render-graph package content: package-relative path to bytes.
struct RenderGraphSnapshot final
{
    QMap<QString, QByteArray> Files;
    /// Project render scripts, published by the same undo step and Save as the endpoints they request.
    RenderGraphScriptFiles Scripts;
    RenderGraphTextState TextState;
    RenderGraphNodeSelection NodeSelection;
    /// History cursor hints do not participate in authored equality or serialization.
    [[nodiscard]] LUDUS_INLINE bool operator==(const RenderGraphSnapshot& other) const
    {
        return Files == other.Files && Scripts == other.Scripts;
    }
};

/// Layout position of one node, in canvas units (presentation only; never compiled).
struct RenderGraphNodePosition final
{
    QString Node;
    foundation::int32 X = 0;
    foundation::int32 Y = 0;
};

/// Edge added together with a new node: From is an existing `node.port` output and To is an
/// input of the added node, such as `tonemap.color`.
struct RenderGraphNodeConnection final
{
    QString From;
    QString To;
};

/// Per-attempt capacity request and explicit approval for a template import: a program-budget
/// increase, or removal of authored settings that no shader references when the merged settings
/// exceed the editor limit. Document application clears the reported fields; approval covers at
/// most ApprovedPrograms and only the settings named in ApprovedSettingRemovals.
struct RenderGraphTemplateBudgetIncrease final
{
    /// Maximum program count approved by the caller; zero retains the authored limit.
    foundation::int32 ApprovedPrograms = 0;
    /// Effective manifest limit when an unapproved increase blocks application.
    foundation::int32 CurrentPrograms = 0;
    /// Required merged program count; zero when no increase was requested.
    foundation::int32 RequiredPrograms = 0;
    /// Setting identities the caller approved for removal; other settings are always kept.
    QStringList ApprovedSettingRemovals;
    /// Merged setting count when it exceeds the editor limit; zero otherwise.
    foundation::int32 RequiredSettings = 0;
    /// Unreferenced settings whose removal lets the template's settings fit; empty when removal
    /// was not requested or cannot make them fit.
    QStringList UnusedSettings;
};

/// What RemoveSubgraphLibrary removed from the draft. Paths are package-relative.
struct RenderGraphLibraryRemoval final
{
    /// Library graph files removed: the node's library and any library only it imported.
    QStringList Graphs;
    /// Removed program registrations as manifest#program identities.
    QStringList Programs;
    /// Removed shader sources: the programs' sources and the helpers only they include.
    QStringList Sources;
    /// The graph file that still names the node's library when Graphs is empty.
    QString RetainedBy;
};

/// What a cross-package PasteNodes added to the destination package. Identities and paths name
/// the destination: renamed copies appear under their new names. Shared (identical) items are omitted.
struct RenderGraphShaderImport final
{
    /// Program IDs added to the destination manifest.
    QStringList Programs;
    /// Package-relative shader sources added to the destination.
    QStringList Sources;
    /// Schema and Graph setting IDs added to the destination manifest.
    QStringList Declarations;
    /// "old → new" for each program, source, schema or setting imported under a numbered name.
    QStringList Renamed;
};

enum class RenderGraphDocumentStatus : foundation::uint8
{
    Ok,
    NotFound,
    Capacity,
    Malformed,
    InvalidEdit,
    Conflict,
    Locked,
    WriteFailed,
};

/// Recovery source paths use the authored package namespace: portable relative names,
/// no hidden/output directories, traversal or drive prefixes. Does not access disk.
[[nodiscard]] bool IsRecoverySourcePath(const QString& path);

/// The build manifest beside a root graph: `main.lushader.json` for `main.lurender.json`. Empty when
/// rootGraph does not name a graph file, as for a document without a loaded package. Does not access disk.
[[nodiscard]] QString GetRenderGraphManifestFile(const QString& rootGraph);

/// Serialize a JSON object exactly like ludus_tools.render_graph.canonical_asset:
/// sorted keys, two-space indentation, ASCII escapes and a trailing newline. Saving
/// an editor draft therefore produces the same bytes as the shared CLI backend.
[[nodiscard]] QByteArray EncodeCanonicalJson(const QJsonObject& value);

/// Remove node from one configuration record together with its edges, configuration-output
/// sources (cleared, declarations kept) and layout position. False when node is absent.
[[nodiscard]] bool RemoveRenderGraphNodeRecord(QJsonObject& inoutConfiguration, const QString& node);

/// The package source limits and how to free space, for a load or edit that reports Capacity.
[[nodiscard]] QString DescribePackageCapacity();
/// Why templateName cannot copy newFiles more sources into a package that already holds
/// existingFiles, with the limit and the canvas actions that free space.
[[nodiscard]] QString
DescribeTemplateFileCapacity(const QString& templateName, foundation::usize existingFiles, foundation::usize newFiles);
/// Why templateName cannot add a configuration to file, which already holds the most a graph
/// file can, with the canvas actions that make room.
[[nodiscard]] QString DescribeConfigurationCapacity(const QString& templateName, const QString& file);

// RG3 render-graph authoring document. It owns one package's saved and draft
// sources (graph documents, build manifests and shader functions), a bounded
// undo history and explicit save. Validation, lowering and builds stay in the
// shared CLI backend; this class only applies typed edits by stable IDs and
// writes immutable draft snapshots for those jobs. No Qt widgets; GUI thread.
// See docs/architecture/render-graph-authoring.md, "Editor interaction".
class RenderGraphDocument final
{
public:
    /// Package limits are what the CLI admits: graph documents (render_graph.py) plus the
    /// manifest and shader sources of one build snapshot (render_graph_build.py). The editor
    /// therefore opens every package the CLI can build and never refuses a template the
    /// builder would accept.
    static constexpr foundation::usize MAX_FILES =
        package_policy::MAX_GRAPH_DOCUMENTS + package_policy::MAX_BUILD_SOURCE_FILES;
    static constexpr qsizetype MAX_FILE_BYTES =
        static_cast<qsizetype>(package_policy::MAX_GRAPH_DOCUMENT_BYTES > package_policy::MAX_BUILD_SOURCE_FILE_BYTES
                                   ? package_policy::MAX_GRAPH_DOCUMENT_BYTES
                                   : package_policy::MAX_BUILD_SOURCE_FILE_BYTES);
    static constexpr qsizetype MAX_TOTAL_BYTES = static_cast<qsizetype>(package_policy::MAX_GRAPH_BYTES) +
                                                 static_cast<qsizetype>(package_policy::MAX_BUILD_SOURCE_BYTES);
    /// Node clipboard payload limit: the copied group plus the shader sources a cross-package
    /// paste imports, which can be at most one package's worth of graph and build sources.
    static constexpr qsizetype MAX_NODE_TRANSFER_BYTES = MAX_TOTAL_BYTES;
    static constexpr foundation::usize HISTORY_CAPACITY = 64;
    /// Authoring limits mirrored from the shared render_graph.py format validator.
    static constexpr foundation::int32 MAX_CONFIGURATIONS = 8;
    static constexpr foundation::int32 MAX_NODES = 128;
    static constexpr foundation::int32 MAX_EDGES = 512;
    static constexpr foundation::int32 MAX_IDENTIFIER_LENGTH = 63;
    static constexpr foundation::int32 MAX_COORDINATE = layout_policy::MAX_COORDINATE;

    /// Read every authored source below packageRoot (bounded, no symlinks, no
    /// hidden or `out` directories). rootGraph is package-relative. Failure keeps
    /// the previous document.
    [[nodiscard]] RenderGraphDocumentStatus Load(const QString& packageRoot, const QString& rootGraph);
    /// Load a read-only package that is not part of the project yet, such as the editor's
    /// built-in default graph. sourceRoot may be a Qt resource directory and is never
    /// written. destinationRoot (absolute) is where Save creates the package; the package
    /// root reports it from the start, so builds and messages name the future location.
    /// Edits are ordinary undoable drafts; undoing them returns to the clean built-in.
    /// Failure keeps the previous document.
    [[nodiscard]] RenderGraphDocumentStatus
    LoadBuiltIn(const QString& sourceRoot, const QString& rootGraph, const QString& destinationRoot);
    /// True while the saved state is a built-in package that Save has not created yet.
    [[nodiscard]] LUDUS_INLINE bool IsBuiltIn() const noexcept
    {
        return mIsBuiltIn;
    }
    void Reset();
    /// Attach the project whose ludus.render-scripts.json this package's script edits belong to. Call once after a
    /// Load, before the first edit; an absent sidecar is an empty one. Capacity (an oversized, linked or unreadable
    /// sidecar) leaves the document without scripts.
    [[nodiscard]] RenderGraphDocumentStatus SetScriptProject(const QString& projectRoot);
    /// Draft render scripts of the project; empty before SetScriptProject.
    [[nodiscard]] LUDUS_INLINE const RenderGraphScriptFiles& GetScripts() const noexcept
    {
        return mDraft.Scripts;
    }
    /// Project-relative root graph path, as attachments and bindings name it; empty before SetScriptProject.
    [[nodiscard]] QString GetScriptRootPath() const;
    /// Commit a snapshot edited with render_graph_scripts.h as one undoable step.
    [[nodiscard]] RenderGraphDocumentStatus CommitScripts(const RenderGraphSnapshot& candidate, const char* name);
    [[nodiscard]] bool IsLoaded() const noexcept
    {
        return mPackageRoot.isEmpty() == false;
    }
    [[nodiscard]] const QString& GetPackageRoot() const noexcept
    {
        return mPackageRoot;
    }
    [[nodiscard]] const QString& GetRootGraph() const noexcept
    {
        return mRootGraph;
    }
    /// Change a single pipeline slot and its entry registration as one undoable draft edit.
    /// Unassign keeps the source and program. Delete checks references before removing a definition.
    [[nodiscard]] RenderGraphDocumentStatus
    EditShaderEntry(const RenderGraphNodeSelection& selection, const ShaderEntryEdit& edit, QString& outError);
    /// Package-relative files in the requested source version.
    [[nodiscard]] QStringList GetFiles(RenderGraphSource source = RenderGraphSource::Draft) const;
    [[nodiscard]] QByteArray GetDraft(const QString& file) const;
    /// Borrow source bytes until the next document mutation; empty for missing files.
    [[nodiscard]] foundation::BorrowedView<const char> GetDraftView(const QString& file) const noexcept;
    [[nodiscard]] QByteArray GetSaved(const QString& file) const;
    [[nodiscard]] bool IsFileDirty(const QString& file) const;
    [[nodiscard]] bool IsDirty() const;
    /// Revision of the selected source version. Draft revisions increase with edits,
    /// undo and redo; Saved advances only after a complete save or external refresh.
    [[nodiscard]] LUDUS_INLINE foundation::uint64
    GetRevision(RenderGraphSource source = RenderGraphSource::Draft) const noexcept
    {
        return source == RenderGraphSource::Saved ? mSavedRevision : mHistory.Revision();
    }
    /// Stage a package-local shader include with the selected language's suffix as one undoable edit.
    /// Null initialSource selects the default include template. A nonempty includeTarget links the new file
    /// from that source in the same undo step.
    /// Save publishes it. Existing files are preserved; outError describes any failure and its repair.
    [[nodiscard]] RenderGraphDocumentStatus CreateSharedShaderSource(const QString& file,
                                                                     RenderGraphShaderLanguage language,
                                                                     QString& outError,
                                                                     const QByteArray& initialSource = {},
                                                                     const QString& includeTarget = {});
    /// Bind a pass to a query provider, declaring a missing slot or provider, as one undoable edit across the
    /// manifest and graph (see render_graph_provider_binding.h). Failure keeps the draft and history; outError
    /// names the repair. GUI thread only; Save publishes the edit.
    [[nodiscard]] RenderGraphDocumentStatus
    BindQueryProvider(const RenderGraphNodeSelection& caller, const QueryProviderChoice& choice, QString& outError);
    /// What BindQueryProvider would remove for this choice; see render_graph_provider_binding.h.
    [[nodiscard]] QStringList ListProviderBindingRemovals(const RenderGraphNodeSelection& caller,
                                                          const QueryProviderChoice& choice) const;
    /// Copy an example into a new project-owned provider and bind caller to it (or only declare it when
    /// caller.Node is empty) as one undoable edit. Failure keeps the draft and history; outError names the repair.
    [[nodiscard]] RenderGraphDocumentStatus CreateQueryProviderDraft(const QueryProviderDraft& draft,
                                                                     const RenderGraphNodeSelection& caller,
                                                                     QString& outError);
    /// Change which declared provider a slot binds for passes that name none, as one undoable edit.
    [[nodiscard]] RenderGraphDocumentStatus
    SetQuerySlotDefault(const QString& slot, const QString& provider, QString& outError);
    /// Rename or move package shader file `source` to package-relative `destination` as one undoable edit: the
    /// file, every manifest program, query slot and provider source and Buffer `shader_struct.source` naming it, and
    /// every literal include that reaches it or that it makes (see MoveRenderGraphShaderSource). Save writes the new
    /// file and removes the old one; missing folders are created. The suffix must not change, and includes may not
    /// climb with `..`. An equal destination succeeds without history. On failure the draft and history are unchanged
    /// and outError names the file to change and the repair. Undo/Redo carry the source and destination as text hints.
    [[nodiscard]] RenderGraphDocumentStatus
    MoveShaderSource(const QString& source, const QString& destination, QString& outError);
    /// Add named Buffer access for one scene function and lift any explicit legacy opt-out for its
    /// programs. Applies the source and manifest edits as one undo step; Save publishes them.
    [[nodiscard]] RenderGraphDocumentStatus
    AddShaderBufferAccess(const QString& manifest, const QString& file, const QString& function, QString& outError);
    /// Parse a draft graph document; returns false for missing or non-object JSON.
    [[nodiscard]] bool GetGraph(const QString& file, QJsonObject& outGraph) const;

    /// Toggle only the node's enabled flag in one undo step. Keep even incomplete wires,
    /// shader records and subgraph overrides intact. A missing node leaves history unchanged.
    [[nodiscard]] RenderGraphDocumentStatus
    ToggleNodeEnabled(const QString& file, const QString& configuration, const QString& node);

    /// Replace a node atomically, preserving connected port identities and types.
    /// Subgraph replacements automatically disconnect missing/incompatible ports and clear
    /// affected configuration-output sources while retaining their declarations, in the same undo step.
    /// For pipeline nodes, newShaderLanguage selects the source language for newly created programs and
    /// newShaderFolder the package folder they go to (empty for the package root).
    /// On failure the draft/history is preserved; optional error names the affected endpoint and repair.
    [[nodiscard]] RenderGraphDocumentStatus
    ReplaceNode(const QString& file,
                const QString& configuration,
                const QJsonObject& node,
                QString* outErrorOrNull = nullptr,
                RenderGraphShaderLanguage newShaderLanguage = RenderGraphShaderLanguage::Lusl,
                const QString& newShaderFolder = {});
    /// Replace a configuration's public finite choices in one undo step. Targets forward to
    /// node.OptionId; incompatible bindings or existing caller overrides reject the edit.
    /// Failure preserves the complete draft and history. Save remains explicit. GUI thread only.
    [[nodiscard]] RenderGraphDocumentStatus SetConfigurationOptions(const QString& file,
                                                                    const QString& configuration,
                                                                    const QJsonArray& options,
                                                                    QString& outError);
    /// Rename one node and its edge endpoints, configuration output sources and layout
    /// references in the owning configuration as one undoable draft edit. Names are unique
    /// ASCII graph identifiers; "input" is reserved. Equal names succeed without history.
    /// Failure preserves every source and history entry and describes the repair in outError.
    /// Other configurations, shader/program IDs and source files are retained. GUI thread only;
    /// Save publishes the edit. History carries before/after node selection hints.
    [[nodiscard]] RenderGraphDocumentStatus RenameNode(const QString& file,
                                                       const QString& configuration,
                                                       const QString& node,
                                                       const QString& name,
                                                       QString& outError);
    /// Apply a pipeline and create missing shader programs and source templates as one
    /// undoable draft edit, including the selected technique and recipe. Program placeholders receive generated names.
    /// New programs use newShaderLanguage, go to package folder newShaderFolder (empty for the package root; Save
    /// creates it) and grow budgets.programs within supported build limits.
    /// A larger authored budget is retained. Existing sources keep their language and folder.
    /// Existing programs must match stage and source. Failure preserves all draft files; Save publishes new files
    /// without replacement. A confirmed resource upgrade shares this transaction.
    [[nodiscard]] RenderGraphDocumentStatus
    ApplyPipeline(const QString& file,
                  const QString& configuration,
                  const QJsonObject& node,
                  QString* outErrorOrNull = nullptr,
                  RenderGraphShaderLanguage newShaderLanguage = RenderGraphShaderLanguage::Lusl,
                  const QString& newShaderFolder = {},
                  const ShaderResourceEdit* confirmedRepairOrNull = nullptr);
    /// Unpack full Scene wires touching a node into typed members as one undoable edit.
    /// Preserves the selected scene/data. Failure preserves all draft files. No disk writes.
    [[nodiscard]] RenderGraphDocumentStatus
    ExpandSceneBundle(const QString& file, const QString& configuration, const QString& node);
    /// Upgrade the package's shared ray technique to scene materials in one undoable edit.
    /// Preserves original sources/signatures, program IDs and admission budgets.
    /// The builder supplies compatibility adapters and the default payload without project helper files.
    /// Failure preserves draft/history and reports the required repair. No disk writes.
    [[nodiscard]] RenderGraphDocumentStatus EnableSceneMaterials(QString& outError);
    /// Read the shared scene-ray query budgets. Missing/ambiguous techniques, unsupported
    /// versions or invalid budget fields preserve outBudgets and return false. GUI thread only.
    [[nodiscard]] bool GetSceneQueryBudgets(RenderGraphSceneQueryBudgets& outBudgets) const;
    /// Update only the shared scene interface's query budgets in one undoable draft edit.
    /// All ray pipelines using that technique share the values. Save publishes the manifest.
    /// Out-of-range values, absent/ambiguous techniques and unsupported versions preserve
    /// all sources/history and describe the repair. Other interface metadata is retained.
    [[nodiscard]] RenderGraphDocumentStatus SetSceneQueryBudgets(const RenderGraphSceneQueryBudgets& budgets,
                                                                 QString& outError);
    /// Register complete pipelines from the root import closure in one undoable draft edit.
    /// Repairs older packages without changing shaders. Conflict/capacity failures preserve the draft.
    [[nodiscard]] RenderGraphDocumentStatus PrepareTechniques(QString& outError);
    /// Remove programs unused by every loaded graph/configuration/subgraph and manifest technique.
    /// Removes their sources that no retained program uses, and the helpers that only removed
    /// sources include. A source survives while a retained program, a remaining JSON field or a
    /// surviving source could reach it (literal includes, and conservative filename/module-name
    /// mentions in the surviving source's directory tree), checked to a fixed point. Loose files
    /// and techniques are retained; an untracked or computed include in a survivor retains all files.
    /// One undo step; Save publishes removals with disk conflict checks. Malformed reference
    /// documents or missing subgraphs preserve draft/history and output lists; outError explains why.
    /// Success reports manifest#program identities and package-relative removed sources; no-op
    /// success creates no history entry. GUI thread only; no disk writes.
    [[nodiscard]] RenderGraphDocumentStatus
    RemoveUnusedShaders(QStringList& outPrograms, QStringList& outSources, QString& outError);
    /// Remove a Subgraph node and what only it used, as one undoable draft edit: its edges and
    /// output sources, its library graph unless another graph still names it, libraries only that
    /// library imported, their programs that no remaining graph or technique names, and the
    /// sources those programs free (see RemoveUnusedShaders; helpers only removed sources include
    /// are removed with them, files a remaining source could include survive). The root graph,
    /// loose graphs and loose sources are never removed. Unknown or non-Subgraph nodes, malformed
    /// reference documents or missing subgraphs preserve draft/history and outRemoval; outError
    /// says why. Save publishes the removals with disk conflict checks. GUI thread; no disk writes.
    [[nodiscard]] RenderGraphDocumentStatus RemoveSubgraphLibrary(const QString& file,
                                                                  const QString& configuration,
                                                                  const QString& node,
                                                                  RenderGraphLibraryRemoval& outRemoval,
                                                                  QString& outError);
    /// Add one node. With a position, also record its canvas layout position, clamped to
    /// ±MAX_COORDINATE, in the same undoable edit. With a connection, also add that edge in the
    /// same edit; its To must be an input of node. Like Connect, the caller checks the edge first
    /// (CheckRenderGraphLinkToNewNode). Failure preserves the draft.
    [[nodiscard]] RenderGraphDocumentStatus AddNode(const QString& file,
                                                    const QString& configuration,
                                                    const QJsonObject& node,
                                                    const QPoint* positionOrNull = nullptr,
                                                    const RenderGraphNodeConnection* connectionOrNull = nullptr);
    /// Add an unused upscaling preset and its size providers/targets in one undoable edit.
    /// With a position, the Upscale node is placed there; its helpers keep automatic placement.
    /// With a connection to one of the Upscale node's inputs, that input gets no helper target and
    /// is connected in the same edit instead; the caller checks the edge first.
    /// Failure preserves the draft; Save publishes graph-owned output and render settings.
    [[nodiscard]] RenderGraphDocumentStatus
    AddUpscalePreset(const QString& file,
                     const QString& configuration,
                     const QString& algorithm,
                     const QString& identity,
                     const QPoint* positionOrNull = nullptr,
                     const RenderGraphNodeConnection* connectionOrNull = nullptr);
    /// Add or fill an empty library configuration from ReSTIR DI, including shaders/settings.
    /// For the root graph, create a new library and Subgraph node in parentConfiguration instead;
    /// an empty parent identity selects the root default. Existing files/nodes are never replaced.
    /// Unchanged Raster admission defaults adopt the larger ReSTIR template capacities;
    /// custom limits are preserved. Authored sources, programs and settings that collide with the
    /// template's names are kept, and the import uses numbered names instead (TemplateInstance).
    /// One undo step, no disk writes. Incompatible inputs/capacities preserve the complete draft.
    [[nodiscard]] RenderGraphDocumentStatus ApplyRestirTemplate(const QString& file,
                                                                const QString& configuration,
                                                                QString& outError,
                                                                const QString& parentConfiguration = {});
    /// Apply restir-di, visibility-buffer, visibility-secondary-rays, tiled-vbuffer-nee or compute-ray-tracing
    /// to a library configuration, inserting a new library/Subgraph when file is the root. One undo step; no disk
    /// writes. Existing nonempty configurations, shader sources and incompatible ABIs are preserved on failure. An
    /// optional budget request reports a blocked program increase. Explicitly approved increases change only
    /// budgets.programs to the required count, in the same undo step as the template; target artifacts are
    /// derived from programs and profiles, and the legacy budgets.artifacts/pipelines fields are removed.
    /// When the template's own names already hold different content, the import uses the first free numbered
    /// names instead of failing; on success the optional notice describes them, and is empty otherwise.
    [[nodiscard]] RenderGraphDocumentStatus
    ApplyConfigurationTemplate(const QString& file,
                               const QString& configuration,
                               const QString& templateIdentity,
                               QString& outError,
                               const QString& parentConfiguration = {},
                               RenderGraphTemplateBudgetIncrease* inoutBudgetOrNull = nullptr,
                               QString* outNoticeOrNull = nullptr);
    /// Add an empty named configuration to an existing file without changing its default.
    /// Unique ASCII identifiers are required. One undo step; failure preserves the draft.
    [[nodiscard]] RenderGraphDocumentStatus AddConfiguration(const QString& file, const QString& name);
    /// Remove a configuration and all its contents as one undoable draft edit. Rejects
    /// the last configuration and references from surviving loaded Subgraph nodes,
    /// naming the required repair in outError. Removing the default selects the first
    /// remaining configuration. Failure preserves sources/history; Save publishes.
    /// GUI thread only. History restores the removed/surviving configuration selection.
    [[nodiscard]] RenderGraphDocumentStatus
    RemoveConfiguration(const QString& file, const QString& configuration, QString& outError);
    /// Copy an existing configuration, including its interface, nodes, edges, options and layout,
    /// as a new configuration named name in the same file. The default is unchanged. Unique ASCII
    /// identifiers and the per-file configuration limit apply; outError names the repair. One undo
    /// step; failure preserves the draft and history. GUI thread only; Save publishes.
    [[nodiscard]] RenderGraphDocumentStatus
    DuplicateConfiguration(const QString& file, const QString& configuration, const QString& name, QString& outError);
    /// Rename a configuration of file to name as one undoable draft edit. The same edit updates
    /// file's `default` and `light_transport` names and every Subgraph node in the package whose
    /// asset is file and whose configuration is the old name, so callers and the World viewport's
    /// render modes keep resolving. Unique ASCII identifiers apply as for DuplicateConfiguration.
    /// An unchanged name succeeds without history. Failure preserves the draft and history, and
    /// outError names the repair. Undo/Redo reselect the configuration under its old/new name.
    /// GUI thread only; Save publishes.
    [[nodiscard]] RenderGraphDocumentStatus
    RenameConfiguration(const QString& file, const QString& configuration, const QString& name, QString& outError);
    /// Copy a whole graph file, with every configuration, as a new package-root `<name>.lurender.json`
    /// whose graph id is name. Subgraph references to the copied file itself are retargeted to the
    /// copy; references to other files are kept. Existing files are never replaced, and the copy
    /// is not referenced until a Subgraph node uses it. One undo step; failure preserves the draft
    /// and history and outError names the repair. outAsset receives the new path only on success.
    /// GUI thread only; Save publishes.
    [[nodiscard]] RenderGraphDocumentStatus
    DuplicateGraph(const QString& file, const QString& name, QString& outAsset, QString& outError);
    /// Map file's World viewport render modes to two of its configurations, or clear the mapping
    /// when both names are empty, as one undoable draft edit of the `light_transport` field.
    /// Both names must be set together, differ and name configurations of file; otherwise the
    /// draft and history are preserved and outError names the repair. An unchanged mapping
    /// succeeds without history. Only the root graph's mapping drives the World viewport's
    /// Render mode menu. GUI thread only; Save publishes.
    [[nodiscard]] RenderGraphDocumentStatus
    SetLightTransport(const QString& file, const RenderGraphLightTransport& transport, QString& outError);
    /// Copy authored nodes, their internal edges and displayed layout into a bounded payload.
    /// External connections and configuration interfaces are excluded. outPayload survives failure;
    /// outError describes a failure. GUI thread only.
    [[nodiscard]] RenderGraphDocumentStatus CopyNodes(const QString& file,
                                                      const QString& configuration,
                                                      const QStringList& nodes,
                                                      const QVector<RenderGraphNodePosition>& positions,
                                                      QJsonObject& outPayload,
                                                      QString& outError) const;
    /// Paste nodes with unique IDs and remapped internal edges at a canvas position.
    /// Within the copying package, nodes keep naming its shader programs. In another package, the
    /// programs pipeline nodes use arrive with their sources, include closure, schemas and Graph
    /// settings (ImportRenderGraphShaderTransfer): identical ones are shared and different ones are
    /// imported under numbered names, never replacing authored content; outImportOrNull reports
    /// what was added. A needed budgets.programs increase or unused-settings removal reports
    /// Capacity through inoutBudgetOrNull until approved. Subgraph assets and Raster techniques
    /// are not imported and must match. One undo step, no disk writes. Failure preserves the
    /// draft, outNodes and outImportOrNull; outError names the repair.
    [[nodiscard]] RenderGraphDocumentStatus PasteNodes(const QString& file,
                                                       const QString& configuration,
                                                       const QJsonObject& payload,
                                                       foundation::int32 x,
                                                       foundation::int32 y,
                                                       QStringList& outNodes,
                                                       QString& outError,
                                                       RenderGraphShaderImport* outImportOrNull = nullptr,
                                                       RenderGraphTemplateBudgetIncrease* inoutBudgetOrNull = nullptr);
    /// Remove a group and its incident edges/output sources as one undo step.
    /// All IDs must exist; failure preserves the complete draft.
    [[nodiscard]] RenderGraphDocumentStatus
    RemoveNodes(const QString& file, const QString& configuration, const QStringList& nodes);
    /// Create name.lurender.json with an empty Default configuration and bind the named
    /// Subgraph node (or add it when absent). One undoable draft edit; Save publishes it.
    /// Names must be ASCII graph identifiers. Existing assets/files are never replaced.
    /// Failure preserves the draft. GUI thread only; package limits still apply.
    [[nodiscard]] RenderGraphDocumentStatus
    CreateSubgraph(const QString& file, const QString& configuration, const QString& node, const QString& name);
    /// Preview the same repair that ReplaceConfigurationInterface commits, without edits or writes.
    /// Explicit rename maps carry old ID -> new ID, independently in each direction; omitted
    /// maps treat names as identities and never guess renames from row order. Reports rewired
    /// links and cleared incompatible/missing uses across the loaded package. Failure preserves
    /// outRepairs and all draft/history bytes, and describes the reason in outError.
    [[nodiscard]] RenderGraphDocumentStatus
    PreviewConfigurationInterface(const QString& file,
                                  const QString& configuration,
                                  const QJsonArray& inputs,
                                  const QJsonArray& outputs,
                                  QStringList& outRepairs,
                                  QString& outError,
                                  const QMap<QString, QString>& inputRenames = {},
                                  const QMap<QString, QString>& outputRenames = {}) const;
    /// Replace a configuration interface and repair its internal links and every loaded caller
    /// atomically in one undo step. Renames preserve compatible uses; removed/type-changed ports
    /// disconnect only incompatible uses and clear affected configuration output sources while
    /// retaining their declarations. Candidate sources use original input identities when renamed.
    /// Invalid names/maps or explicitly incompatible new output sources reject without mutation.
    /// Empty output sources are incomplete drafts. Save publishes; GUI thread only.
    [[nodiscard]] RenderGraphDocumentStatus
    ReplaceConfigurationInterface(const QString& file,
                                  const QString& configuration,
                                  const QJsonArray& inputs,
                                  const QJsonArray& outputs,
                                  QString& outError,
                                  const QMap<QString, QString>& inputRenames = {},
                                  const QMap<QString, QString>& outputRenames = {});
    [[nodiscard]] RenderGraphDocumentStatus
    RemoveNode(const QString& file, const QString& configuration, const QString& node);
    /// Add an edge, or set the declared configuration output's source for a #outputs.port
    /// destination. Existing output sources must be disconnected first. One undoable edit;
    /// the canvas checks endpoint types before requesting it. Save publishes the draft.
    [[nodiscard]] RenderGraphDocumentStatus
    Connect(const QString& file, const QString& configuration, const QString& from, const QString& to);
    /// Connect an input (including #outputs.port), replacing its previous source in one
    /// undo step. The caller checks types/cycles first. Failure preserves draft/history;
    /// Save publishes. GUI thread only, with the same package limits as Connect.
    [[nodiscard]] RenderGraphDocumentStatus
    ReplaceConnection(const QString& file, const QString& configuration, const QString& from, const QString& to);
    /// Give node a new port named port of type, and connect `from` to it, in one undo step. A pipeline node gains a
    /// required Read Input. A Subgraph node's referenced configuration gains an interface input, which its other
    /// callers would then have to connect. `#outputs` adds an optional configuration output whose source is `from`.
    /// The caller plans and checks the port first (PlanRenderGraphNewInput). Other kinds, a taken port name and
    /// interface validation failures preserve the draft and history, and outError says why. GUI thread only; Save
    /// publishes the edit.
    [[nodiscard]] RenderGraphDocumentStatus ConnectToNewInput(const QString& file,
                                                              const QString& configuration,
                                                              const QString& from,
                                                              const QString& node,
                                                              const QString& port,
                                                              const QString& type,
                                                              QString& outError);
    /// Remove the exact edge, or clear a matching #outputs.port source while preserving
    /// the output declaration. Failure preserves the draft; success is one undoable edit.
    [[nodiscard]] RenderGraphDocumentStatus
    Disconnect(const QString& file, const QString& configuration, const QString& from, const QString& to);
    /// Layout-only edit. Consecutive moves of the same node coalesce into one undo step.
    [[nodiscard]] RenderGraphDocumentStatus MoveNode(const QString& file,
                                                     const QString& configuration,
                                                     const QString& node,
                                                     foundation::int32 x,
                                                     foundation::int32 y);
    /// Layout-only edit of several nodes as one undo step, for one canvas drag gesture.
    /// Every node must exist; otherwise nothing changes. Never merges with another edit.
    [[nodiscard]] RenderGraphDocumentStatus
    MoveNodes(const QString& file, const QString& configuration, const QVector<RenderGraphNodePosition>& positions);
    /// Replace editor-only comment frames and optional grouped node positions atomically.
    /// Validates the complete frame array and each node position; failure preserves draft/history.
    /// One undo step, with no merge into adjacent moves. Save publishes metadata; GUI thread only.
    [[nodiscard]] RenderGraphDocumentStatus
    ReplaceCommentFrames(const QString& file,
                         const QString& configuration,
                         const QJsonArray& frames,
                         const QVector<RenderGraphNodePosition>& positions = {});
    /// Replace the complete editor-only wire routes as one undo step. Each route must name
    /// a current connection and contain bounded integer points. Failure preserves draft/history;
    /// Save publishes metadata. Does not affect graph execution. GUI thread only.
    [[nodiscard]] RenderGraphDocumentStatus
    ReplaceWireRoutes(const QString& file, const QString& configuration, const QJsonArray& routes);
    /// Replace an existing source's draft bytes (shader function, build manifest or graph text).
    [[nodiscard]] RenderGraphDocumentStatus SetText(const QString& file, const QByteArray& bytes);
    /// Apply a UTF-8 replacement against the exact draft revision. Preserves draft,
    /// history and cursor hints on rejection. Only adjacent text groups on the same
    /// file may merge; structural edits, Save and history navigation end a group.
    [[nodiscard]] CodeEditStatus ApplyTextEdit(const QString& file,
                                               foundation::uint64 expectedRevision,
                                               const CodeTextEdit& edit,
                                               CodeTextSelection before,
                                               CodeTextSelection after,
                                               bool shouldMerge);
    /// Replace several existing sources' drafts as one undo step named `name` (a
    /// workspace edit, code editor M4 CE11): Undo restores every file together.
    /// `file` is the source being edited, with its selection before and after.
    /// Rejects a stale revision, an unknown file, invalid UTF-8 or a size limit
    /// without changing the draft or history.
    [[nodiscard]] CodeEditStatus ReplaceTexts(foundation::uint64 expectedRevision,
                                              const QMap<QString, QByteArray>& files,
                                              const char* name,
                                              const RenderGraphTextState& before,
                                              const RenderGraphTextState& after);
    void BreakTextGroup() noexcept;
    [[nodiscard]] LUDUS_INLINE const RenderGraphTextState& GetHistoryTextState() const noexcept
    {
        return mDraft.TextState;
    }

    /// Selection hint from the current structural transaction; empty for other edits.
    /// The document owns the returned reference until its next mutation.
    [[nodiscard]] LUDUS_INLINE const RenderGraphNodeSelection& GetHistoryNodeSelection() const noexcept
    {
        return mDraft.NodeSelection;
    }

    [[nodiscard]] bool CanUndo() const noexcept
    {
        return mHistory.CanUndo();
    }
    [[nodiscard]] bool CanRedo() const noexcept
    {
        return mHistory.CanRedo();
    }
    [[nodiscard]] bool Undo();
    [[nodiscard]] bool Redo();
    /// Undo or redo every edit between the current draft and history position `cursor` as one step.
    /// All-or-nothing; see DocumentHistory::JumpTo. Ends any text or move group, as Undo does.
    [[nodiscard]] bool JumpToHistory(foundation::usize cursor);
    /// The undo history with its command names, for presentation.
    [[nodiscard]] LUDUS_INLINE const DocumentHistory<RenderGraphSnapshot, HISTORY_CAPACITY>& GetHistory() const noexcept
    {
        return mHistory;
    }

    /// Write the selected source version into an empty directory for a validation or build job.
    /// Saved snapshots never include unsaved edits. Failure may leave a partial snapshot;
    /// callers own its directory and must discard it on failure. GUI thread only.
    [[nodiscard]] RenderGraphDocumentStatus WriteSnapshot(const QString& directory,
                                                          RenderGraphSource source = RenderGraphSource::Draft) const;
    /// Replace existing dirty files atomically, create new files without replacement, and
    /// remove saved files absent from the draft (Undo), after checking saved disk bytes.
    /// Conflict or Locked writes nothing. Existing packages prepare nested source directories
    /// before writing any files; blocked/linked parents preserve every saved file and the draft.
    /// Other write failures keep remaining files dirty; outSavedFiles names completed
    /// writes/removals. New files use exclusive creation.
    /// For a built-in document, Save creates every file below the destination, even when
    /// nothing was edited, and then becomes an ordinary project package. Any existing file
    /// there is a Conflict; a failed creation removes the files it wrote and stays built-in.
    /// Optional error identifies an existing file that could not be atomically replaced.
    [[nodiscard]] RenderGraphDocumentStatus Save(QStringList& outSavedFiles, QString* outErrorOrNull = nullptr);
    /// Read external saves using the package admission limits. Changed disk content is
    /// adopted only when the draft is clean, as one undoable revision. Conflict, read
    /// failure or capacity failure preserves the draft/history. Built-ins are unchanged.
    [[nodiscard]] RenderGraphDocumentStatus RefreshFromDisk(bool& outHasChanged);
    /// Copy the selected package snapshot for a bounded local recovery checkpoint. No disk writes.
    [[nodiscard]] RenderGraphSnapshot CaptureRecoverySnapshot(RenderGraphSource source) const;
    /// Restore a checkpoint against the exact saved baseline as one undoable source edit.
    /// savedScriptsHash is the SHA-256 of the saved sidecar and is required when the checkpoint changes scripts.
    /// Invalid paths, capacity, changed disk/baseline or an already dirty draft preserve all
    /// document/history state. Incomplete JSON/shader text is retained verbatim. GUI thread only.
    [[nodiscard]] RenderGraphDocumentStatus RestoreRecoverySnapshot(const RenderGraphSnapshot& snapshot,
                                                                    const QMap<QString, QByteArray>& savedHashes,
                                                                    bool isBuiltIn,
                                                                    const QByteArray& savedScriptsHash = {});

private:
    /// Check that name can create a new package-root `<name>.lurender.json` graph whose id is
    /// unused and whose path is unused in the draft, saved sources, disk and case-insensitively.
    [[nodiscard]] RenderGraphDocumentStatus checkNewGraphAsset(const QString& name) const;
    /// Replace a Subgraph and repair its direct uses in an unpublished snapshot; no disk writes.
    [[nodiscard]] RenderGraphDocumentStatus prepareSubgraphReplacement(RenderGraphSnapshot& inoutSnapshot,
                                                                       const QString& file,
                                                                       const QString& configuration,
                                                                       const QJsonObject& node,
                                                                       QString& outError) const;
    [[nodiscard]] RenderGraphDocumentStatus prepareConfigurationInterface(const QString& file,
                                                                          const QString& configuration,
                                                                          const QJsonArray& inputs,
                                                                          const QJsonArray& outputs,
                                                                          const QMap<QString, QString>& inputRenames,
                                                                          const QMap<QString, QString>& outputRenames,
                                                                          RenderGraphSnapshot& outSnapshot,
                                                                          QStringList& outRepairs,
                                                                          QString& outError) const;
    using EditFunction = bool (*)(QJsonObject& inoutConfiguration, const QStringList& arguments);
    [[nodiscard]] RenderGraphDocumentStatus editConfiguration(const QString& file,
                                                              const QString& configuration,
                                                              const QStringList& arguments,
                                                              EditFunction edit,
                                                              bool shouldMerge,
                                                              const char* name);
    enum class CommitKind : foundation::uint8
    {
        Authoring,
        Source
    };
    /// @param name Readable command name with static storage duration, shown in Undo/Redo and History.
    [[nodiscard]] RenderGraphDocumentStatus commit(const RenderGraphSnapshot& candidate,
                                                   const char* name,
                                                   bool shouldMerge,
                                                   const RenderGraphTextState& beforeText = {},
                                                   const RenderGraphTextState& afterText = {},
                                                   const RenderGraphNodeSelection& beforeSelection = {},
                                                   const RenderGraphNodeSelection& afterSelection = {},
                                                   CommitKind kind = CommitKind::Authoring);
    /// Commit a query provider edit that selects caller before and after, and explain a refused commit.
    [[nodiscard]] RenderGraphDocumentStatus commitProviderEdit(const RenderGraphSnapshot& candidate,
                                                               const char* name,
                                                               const RenderGraphNodeSelection& caller,
                                                               QString& outError);
    [[nodiscard]] RenderGraphDocumentStatus createPackage(QStringList& outSavedFiles);
    /// Publish changed render scripts after the package files.
    [[nodiscard]] RenderGraphDocumentStatus saveScripts(QStringList& outSavedFiles, QString* outErrorOrNull);
    void
    adopt(const QString& packageRoot, const QString& rootGraph, const RenderGraphSnapshot& snapshot, bool isBuiltIn);
    QString mPackageRoot;
    QString mRootGraph;
    QString mScriptProject;
    /// Callbacks this document created, which a redo after Undo and Save may name again.
    QSet<QString> mCreatedScripts;
    RenderGraphSnapshot mSaved;
    foundation::uint64 mSavedRevision = 0;
    RenderGraphSnapshot mDraft;
    QString mLastMove;
    QString mLastTextFile;
    bool mIsBuiltIn = false;
    DocumentHistory<RenderGraphSnapshot, HISTORY_CAPACITY> mHistory;
};
} // namespace ludus::editor
