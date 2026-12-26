#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include "internal/code_reference_assistance.h"
#include "internal/content_browser.h"
#include "internal/content_world_usages.h"
#include "internal/luau_script_references.h"

#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVector>

namespace ludus::editor
{
class CodeDocumentTab;
class CodeEditor;
class ContentThumbnailCache;
class ContentWorkspace;
class ProjectExplorer;
class ScriptWorkspace;

/// Logical side, in pixels, of the thumbnail a World reference hover shows.
inline constexpr int WORLD_REFERENCE_PREVIEW_SIZE = 96;

/// What World references need from the editor around them. GUI thread only.
class WorldReferenceHost
{
public:
    virtual ~WorldReferenceHost() = default;
    /// The rows of the project's content catalog, audio and scene assets together; empty
    /// before the catalog has loaded.
    [[nodiscard]] virtual const QVector<ContentRow>& GetCatalogRows() const = 0;
    /// The World schema in effect for the project (its authoring/world.schema.json, or the
    /// built-in schema), as WorldDocument::Schema gives it; empty when none loads.
    [[nodiscard]] virtual const QJsonObject& GetWorldSchema() const = 0;
    /// The thumbnail of catalog row `row`; null when its type has none or while it is still
    /// being made, in which case the host calls CodeReferenceAssistance::RefreshHover later.
    [[nodiscard]] virtual QImage FindPreview(const ContentRow& row) = 0;
    /// Select resource `id` in the Content browser and bring the browser forward.
    /// @return False, with the reason and its repair in outMessage, when it cannot be shown.
    [[nodiscard]] virtual bool RevealContent(const QString& id, QString& outMessage) = 0;
    /// Open the project's World schema as text at the declaration of asset `id`.
    /// @return False, with the reason in outMessage, when the schema is built in or the asset
    /// is not declared in its file.
    [[nodiscard]] virtual bool OpenSchemaAsset(const QString& id, QString& outMessage) = 0;

protected:
    WorldReferenceHost() = default;
    WorldReferenceHost(const WorldReferenceHost&) = default;
    WorldReferenceHost& operator=(const WorldReferenceHost&) = default;
};

/// What a World reference names.
enum class WorldReferenceKind : foundation::uint8
{
    Mesh,     ///< An instance's `scene/mesh` or canonical Renderable `mesh`: a catalog mesh.
    Material, ///< An instance's `scene/material` or project BRDF material, or a material mapping.
    Scene,    ///< One of `scene/imports`: a catalog scene.
    Entity,   ///< An instance's `scene/parent` or canonical Renderable `parent`, or a schema `entity` property.
    Asset,    ///< A component property of schema type `asset`: an asset the World schema declares.
};

/// Whether `file` is a World whose references WorldJsonReferences checks: a `.world.json`.
[[nodiscard]] bool IsWorldReferenceDocument(const QString& file);

/// The catalog kind of the World JSON string at `pointer`: Mesh for an instance's `scene/mesh`;
/// Material for its `scene/material` or `scene/project_brdf/material` and for a
/// `scene/material_mappings` value; Scene for a `scene/imports` entry. A canonical imported slot's
/// `components/renderable/mesh`, `material` and `project_brdf/material` count when `value` is an
/// imported resource ID (`mesh/...` or `material/...`); there a World asset ID is a schema asset.
/// WorldJsonReferences and Used By share this list.
/// @param pointer The JSON Pointer of the string.
/// @param value The string's decoded value.
/// @return False, leaving `outKind` unchanged, when the value names no catalog asset.
[[nodiscard]] bool FindWorldCatalogReferenceKind(QStringView pointer, QStringView value, WorldReferenceKind& outKind);

/// The references of one World JSON file (code editor M7, CE14):
/// - each instance's `scene/mesh`, `scene/material` and `scene/project_brdf/material`, each
///   `scene/imports` entry and each `scene/material_mappings` value, checked against the
///   project's content catalog by kind;
/// - each instance's `scene/parent` and each component property the World schema types as
///   `entity`, checked against the entities of the text itself (empty means none);
/// - each component property the schema types as `asset`, checked against the schema's
///   declared assets of its `asset_kind` (empty means none).
/// Component properties are checked only while the World's `schema` names the schema in
/// effect, and catalog references only once the catalog lists scene assets. A missing target
/// is reported with its repair; suggestions list the catalog rows, entities or declared
/// assets of the right kind. Hover describes the target and shows a material's thumbnail.
/// Opening selects a catalog asset in the Content browser, moves the caret to an entity's
/// `id`, or opens the project schema at a declared asset. The editor and host must outlive
/// this provider's use of them; GUI thread only.
class WorldJsonReferences final : public CodeReferenceProvider
{
public:
    WorldJsonReferences(CodeEditor& inoutEditor, WorldReferenceHost& inoutHost);

    [[nodiscard]] QList<CodeReference> FindReferences(const QString& text) const override;
    [[nodiscard]] QList<CodeReferenceCandidate> ListCandidates(const CodeReference& reference) const override;
    [[nodiscard]] QString DescribeReference(const CodeReference& reference) const override;
    [[nodiscard]] QImage GetReferencePreview(const CodeReference& reference) const override;
    [[nodiscard]] bool OpenReference(const CodeReference& reference, QString& outMessage) override;

    /// The kind of `reference`, which this provider found.
    [[nodiscard]] static WorldReferenceKind GetKind(const CodeReference& reference);

private:
    /// One entity of the text, as the last FindReferences read it.
    struct Entity final
    {
        QString Id;
        QString Name;
        /// UTF-16 offset of the first character of its ID.
        foundation::int32 Offset = 0;
    };

    [[nodiscard]] const ContentRow* findRowOrNull(const QString& id) const;
    [[nodiscard]] const Entity* findEntityOrNull(const QString& id) const;

    QPointer<CodeEditor> mEditor;
    WorldReferenceHost& mHost;
    /// Entities of the text the references were last found in. Every other call follows a
    /// FindReferences of the current text (CodeReferenceAssistance refreshes first).
    mutable QList<Entity> mEntities;
};

/// Serves World references to code tabs of `.world.json` files (code editor M7, CE14): the
/// Content browser's catalog, the project's World schema and a thumbnail cache of hover size.
/// It also answers Used By for catalog assets over the Worlds the Project Explorer lists, reading
/// each from its open code tab, or from its saved file when no tab has it open; unsaved changes
/// in the World editor are not read. The content workspace must outlive this object. GUI thread
/// only.
class WorldReferenceService final : public QObject,
                                    public WorldReferenceHost,
                                    public LuauReferenceHost,
                                    public ContentWorldUsageHost
{
    Q_OBJECT
public:
    explicit WorldReferenceService(ContentWorkspace& inoutContent, QObject* parentOrNull = nullptr);
    ~WorldReferenceService() override;
    WorldReferenceService(const WorldReferenceService&) = delete;
    WorldReferenceService& operator=(const WorldReferenceService&) = delete;

    /// Use the project at `root`: its authoring/world.schema.json, or the built-in schema when
    /// it has none. An empty root closes the project. Open World tabs are checked again.
    void SetProjectRoot(const QString& root);
    /// Attach World references, and the Used By command for the catalog reference at the caret,
    /// to `inoutTab` when its file is a World; otherwise do nothing. Both live and die with the tab.
    void Attach(CodeDocumentTab& inoutTab);
    /// List Worlds for Used By from `inoutExplorer`, which may be destroyed first.
    void SetProjectExplorer(ProjectExplorer& inoutExplorer);
    /// Show Used By results in `windowOrNull`, which may be destroyed first; null disables Used By.
    void SetUsagesWindow(ContentWorldUsagesWindow* windowOrNull);
    /// Read unsaved text of the active Luau script from `workspaceOrNull`, which may be destroyed first.
    void SetScriptWorkspace(ScriptWorkspace* workspaceOrNull);
    /// Register a Luau script's reference assistance so catalog and World updates refresh it.
    void AttachScriptAssistance(CodeReferenceAssistance& inoutAssistance);
    /// List the Worlds and scripts that use catalog resource `id` in the Used By window.
    /// @return False, with the reason in outMessage, when no window is attached or `id` is empty.
    [[nodiscard]] bool ShowContentUsages(const QString& id, QString& outMessage) override;
    /// List the scripts that name World entity `id` in the Used By window.
    /// @return False, with the reason in outMessage, when no window is attached or `id` is empty.
    [[nodiscard]] bool ShowEntityUsages(const QString& id, QString& outMessage) override;
    /// List the scripts that name World entity `id`.
    [[nodiscard]] ContentWorldUsages FindEntityUsages(const QString& id) const;
    /// Why the schema in effect could not be loaded, or empty.
    [[nodiscard]] LUDUS_INLINE const QString& GetSchemaProblem() const noexcept
    {
        return mSchemaProblem;
    }

    [[nodiscard]] const QVector<ContentRow>& GetCatalogRows() const override;
    [[nodiscard]] const QJsonObject& GetWorldSchema() const override;
    [[nodiscard]] QList<WorldEntityLocation> FindWorldEntities() const override;
    [[nodiscard]] bool HasProjectWorlds() const override;
    [[nodiscard]] QImage FindPreview(const ContentRow& row) override;
    [[nodiscard]] bool RevealContent(const QString& id, QString& outMessage) override;
    [[nodiscard]] bool OpenWorldEntity(const QString& id, QString& outMessage) override;
    [[nodiscard]] bool OpenSchemaAsset(const QString& id, QString& outMessage) override;

    [[nodiscard]] ContentWorldUsages FindContentWorldUsages(const QString& id) override;
    [[nodiscard]] bool OpenContentWorldUse(const QString& id, const ContentWorldUse& use, QString& outMessage) override;
    [[nodiscard]] bool ShowContentAsset(const QString& id, QString& outMessage) override;

Q_SIGNALS:
    /// The Content browser selected a revealed resource; its owner brings it forward.
    void ContentRevealed();
    /// Open project file `path` as text at one-based `line` and `column`.
    void FileOpenRequested(const QString& path, foundation::int32 line, foundation::int32 column);
    /// Open behavior script `path` (program `asset`) in Scripts at one-based `line` and `column`.
    void
    ScriptOpenRequested(const QString& path, const QString& asset, foundation::int32 line, foundation::int32 column);

private:
    void loadSchema();
    void refreshAll();
    /// The current text of World `path`: its open code tab's, else its saved file's.
    /// @return False, with the reason and its repair in outMessage, when it cannot be read.
    [[nodiscard]] bool readWorld(const QString& path, QString& outText, QString& outMessage) const;
    /// The current text of script `path`: its open Scripts draft's, else its saved file's.
    [[nodiscard]] bool readScript(const QString& path, QString& outText, QString& outMessage) const;
    /// `path` relative to the project, as Used By shows it.
    [[nodiscard]] QString getWorldName(const QString& path) const;

    ContentWorkspace& mContent;
    ContentThumbnailCache* mPreviews;
    QString mRoot;
    QJsonObject mSchema;
    /// The project schema file, or empty for the built-in schema.
    QString mSchemaPath;
    QString mSchemaProblem;
    QList<QPointer<CodeReferenceAssistance>> mAssistances;
    /// Open code tabs of World files, whose text Used By reads in place of the saved file.
    QList<QPointer<CodeDocumentTab>> mWorldTabs;
    QPointer<ProjectExplorer> mExplorer;
    QPointer<ScriptWorkspace> mScriptWorkspace;
    QPointer<ContentWorldUsagesWindow> mUsagesWindow;
};
} // namespace ludus::editor
