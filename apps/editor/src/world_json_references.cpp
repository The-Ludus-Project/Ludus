#include "internal/world_json_references.h"

#include "internal/builtin_world.h"
#include "internal/code_conflict_banner.h"
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_json_strings.h"
#include "internal/content_thumbnails.h"
#include "internal/content_types.h"
#include "internal/project_explorer.h"
#include "internal/script_workspace.h"
#include "internal/world_document.h"

#include <QAction>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QJsonArray>
#include <QPixmap>
#include <QSet>
#include <QStringList>
#include <QTextCursor>

// Code editor M7 (CE14), World JSON references: docs/architecture/code-editor-decision-log.md,
// "M7 batch 9"; Used By for catalog assets, "M7 batch 10".

namespace ludus::editor
{
using foundation::int32;

namespace
{
/// The project file that replaces the built-in World schema.
constexpr char PROJECT_SCHEMA_PATH[] = "authoring/world.schema.json";
/// The bundled World schema WorldWorkspace loads when a project has none.
constexpr char BUILT_IN_SCHEMA_NAME[] = "world.schema.json";
/// Segments of "/entities/N/components/<component>/<property>".
constexpr qsizetype COMPONENT_POINTER_SEGMENTS = 6;
/// Index of the component segment in such a pointer, counting the empty segment before the first slash.
constexpr qsizetype COMPONENT_SEGMENT = 4;
/// Index of the property segment.
constexpr qsizetype PROPERTY_SEGMENT = 5;

/// The CodeReference::Kind text of each kind, as hover and messages say it.
[[nodiscard]] QString GetKindName(WorldReferenceKind kind)
{
    switch (kind)
    {
        case WorldReferenceKind::Mesh:
            return QStringLiteral("mesh");
        case WorldReferenceKind::Material:
            return QStringLiteral("material");
        case WorldReferenceKind::Scene:
            return QStringLiteral("scene");
        case WorldReferenceKind::Entity:
            return QStringLiteral("entity");
        case WorldReferenceKind::Asset:
            return QStringLiteral("World asset");
    }
    return {};
}

/// The catalog type a catalog reference kind names.
[[nodiscard]] ContentType GetContentType(WorldReferenceKind kind) noexcept
{
    switch (kind)
    {
        case WorldReferenceKind::Mesh:
            return ContentType::Mesh;
        case WorldReferenceKind::Scene:
            return ContentType::Scene;
        default:
            return ContentType::Material;
    }
}

[[nodiscard]] bool IsCatalogKind(WorldReferenceKind kind) noexcept
{
    return kind == WorldReferenceKind::Mesh || kind == WorldReferenceKind::Material ||
           kind == WorldReferenceKind::Scene;
}

/// The type of every listed catalog row by ID; empty when the catalog lists no scene asset, so
/// catalog references cannot be checked yet.
[[nodiscard]] QHash<QString, ContentType> ReadCatalogTypes(const QVector<ContentRow>& rows)
{
    QHash<QString, ContentType> types;
    bool hasSceneAsset = false;
    for (const ContentRow& row : rows)
    {
        if (row.IsPending == false)
        {
            types.insert(row.Id, row.Type);
            hasSceneAsset = hasSceneAsset == true || row.Type == ContentType::Mesh ||
                            row.Type == ContentType::Material || row.Type == ContentType::Scene;
        }
    }
    return hasSceneAsset == true ? types : QHash<QString, ContentType>();
}

/// One pointer segment with its RFC 6901 escapes decoded.
[[nodiscard]] QString DecodePointerSegment(QStringView segment)
{
    QString decoded = segment.toString();
    decoded.replace(QStringLiteral("~1"), QStringLiteral("/"));
    decoded.replace(QStringLiteral("~0"), QStringLiteral("~"));
    return decoded;
}

/// The schema type and asset kind of one component property.
struct SchemaProperty final
{
    QString Type;
    QString AssetKind;
};

/// Every component property of `schema`, keyed "component/property".
[[nodiscard]] QHash<QString, SchemaProperty> ReadSchemaProperties(const QJsonObject& schema)
{
    QHash<QString, SchemaProperty> properties;
    for (const QJsonValue component : schema.value(QStringLiteral("components")).toArray())
    {
        const QJsonObject definition = component.toObject();
        const QString componentId = definition.value(QStringLiteral("id")).toString();
        for (const QJsonValue property : definition.value(QStringLiteral("properties")).toArray())
        {
            const QJsonObject field = property.toObject();
            SchemaProperty entry;
            entry.Type = field.value(QStringLiteral("type")).toString();
            entry.AssetKind = field.value(QStringLiteral("asset_kind")).toString();
            properties.insert(componentId + QLatin1Char('/') + field.value(QStringLiteral("id")).toString(), entry);
        }
    }
    return properties;
}

/// The declared asset `id` of `schema`, or an empty object.
[[nodiscard]] QJsonObject FindSchemaAsset(const QJsonObject& schema, const QString& id)
{
    for (const QJsonValue asset : schema.value(QStringLiteral("assets")).toArray())
    {
        if (asset.toObject().value(QStringLiteral("id")).toString() == id)
        {
            return asset.toObject();
        }
    }
    return {};
}

/// The one-based line of UTF-16 offset `offset` in `text`.
[[nodiscard]] int32 GetLineAt(QStringView text, int32 offset)
{
    return static_cast<int32>(text.first(qBound(0, offset, static_cast<int32>(text.size()))).count(u'\n')) + 1;
}

/// `path` in one spelling: canonical when the file exists, so a symbolic link in the project's
/// path (such as macOS's /var) matches the Project Explorer's paths; else absolute and clean.
[[nodiscard]] QString GetComparablePath(const QString& path)
{
    const QFileInfo info(path);
    const QString canonical = info.canonicalFilePath();
    return canonical.isEmpty() == false ? canonical : QDir::cleanPath(info.absoluteFilePath());
}

/// The one-based column of UTF-16 offset `offset` in `text`.
[[nodiscard]] int32 GetColumnAt(QStringView text, int32 offset)
{
    const int32 bounded = qBound(0, offset, static_cast<int32>(text.size()));
    return bounded - static_cast<int32>(text.first(bounded).lastIndexOf(u'\n'));
}

/// Name and path of a catalog row on one line, as a suggestion's detail.
[[nodiscard]] QString DescribeRowBriefly(const ContentRow& row)
{
    return row.Label.isEmpty() == true ? row.Path : row.Label + QStringLiteral(" · ") + row.Path;
}

/// The problem of a catalog reference to `value`, checked against the catalog's `types` by ID.
[[nodiscard]] QString
CheckCatalogReference(const QString& value, WorldReferenceKind kind, const QHash<QString, ContentType>& types)
{
    const QString kindName = GetKindName(kind);
    if (value.isEmpty() == true)
    {
        return QStringLiteral("Name a %1 from the content catalog. Press Ctrl+Space inside the quotes to choose "
                              "one.")
            .arg(kindName);
    }
    // Before the catalog lists scene assets there is nothing to check against.
    if (types.isEmpty() == true)
    {
        return {};
    }
    const QHash<QString, ContentType>::const_iterator found = types.constFind(value);
    if (found != types.constEnd() && found.value() == GetContentType(kind))
    {
        return {};
    }
    if (found != types.constEnd())
    {
        return QStringLiteral("\"%1\" is a %2, not a %3. Choose a %3 with Ctrl+Space.")
            .arg(value, GetContentTypeName(found.value()).toLower(), kindName);
    }
    return QStringLiteral("\"%1\" is not in the project's content catalog. Choose a %2 with Ctrl+Space, or "
                          "import the asset in the Content browser.")
        .arg(value, kindName);
}
} // namespace

bool IsWorldReferenceDocument(const QString& file)
{
    return file.endsWith(QStringLiteral(".world.json"));
}

bool FindWorldCatalogReferenceKind(QStringView pointer, QStringView value, WorldReferenceKind& outKind)
{
    // A canonical imported slot keeps the same fields in the built-in Renderable component. World asset IDs cannot
    // contain a slash, so only an imported resource ID there names a catalog asset.
    if (IsCodeJsonPointerMatch(pointer, u"/entities/*/scene/mesh") == true ||
        (IsCodeJsonPointerMatch(pointer, u"/entities/*/components/renderable/mesh") == true &&
         value.startsWith(u"mesh/") == true))
    {
        outKind = WorldReferenceKind::Mesh;
        return true;
    }
    if (IsCodeJsonPointerMatch(pointer, u"/entities/*/scene/material") == true ||
        IsCodeJsonPointerMatch(pointer, u"/entities/*/scene/project_brdf/material") == true ||
        ((IsCodeJsonPointerMatch(pointer, u"/entities/*/components/renderable/material") == true ||
          IsCodeJsonPointerMatch(pointer, u"/entities/*/components/renderable/project_brdf/material") == true) &&
         value.startsWith(u"material/") == true) ||
        IsCodeJsonPointerMatch(pointer, u"/scene/material_mappings/*") == true)
    {
        outKind = WorldReferenceKind::Material;
        return true;
    }
    if (IsCodeJsonPointerMatch(pointer, u"/scene/imports/*") == true)
    {
        outKind = WorldReferenceKind::Scene;
        return true;
    }
    return false;
}

WorldJsonReferences::WorldJsonReferences(CodeEditor& inoutEditor, WorldReferenceHost& inoutHost)
    : mEditor(&inoutEditor), mHost(inoutHost)
{
}

WorldReferenceKind WorldJsonReferences::GetKind(const CodeReference& reference)
{
    for (const WorldReferenceKind kind : {WorldReferenceKind::Mesh,
                                          WorldReferenceKind::Material,
                                          WorldReferenceKind::Scene,
                                          WorldReferenceKind::Entity})
    {
        if (reference.Kind == GetKindName(kind))
        {
            return kind;
        }
    }
    return WorldReferenceKind::Asset;
}

QList<CodeReference> WorldJsonReferences::FindReferences(const QString& text) const
{
    const QList<CodeJsonString> strings = FindCodeJsonStrings(text);
    mEntities.clear();
    QHash<QString, QString> values;
    QStringList entityPointers;
    QSet<QString> entityIds;
    for (const CodeJsonString& string : strings)
    {
        values.insert(string.Pointer, string.Value);
        // Version 1 Worlds key entities by `id`, version 2 by `uuid` (WorldDocument::GetEntityKey).
        if (IsCodeJsonPointerMatch(string.Pointer, u"/entities/*/id") == true ||
            IsCodeJsonPointerMatch(string.Pointer, u"/entities/*/uuid") == true)
        {
            Entity entity;
            entity.Id = string.Value;
            entity.Offset = string.Start;
            mEntities.append(entity);
            entityPointers.append(GetCodeJsonParentPointer(string.Pointer));
            entityIds.insert(string.Value);
        }
    }
    for (qsizetype index = 0; index < mEntities.size(); ++index)
    {
        mEntities[index].Name = values.value(entityPointers.at(index) + QStringLiteral("/name"));
    }

    const QHash<QString, ContentType> catalogTypes = ReadCatalogTypes(mHost.GetCatalogRows());
    const QJsonObject& schema = mHost.GetWorldSchema();
    // Component types come from the schema only while the World names it.
    const bool hasSchema = schema.isEmpty() == false &&
                           values.value(QStringLiteral("/schema")) == schema.value(QStringLiteral("id")).toString();
    const QHash<QString, SchemaProperty> properties =
        hasSchema == true ? ReadSchemaProperties(schema) : QHash<QString, SchemaProperty>();

    QList<CodeReference> references;
    for (const CodeJsonString& string : strings)
    {
        CodeReference reference;
        reference.Start = string.Start;
        reference.End = string.End;
        reference.Value = string.Value;
        reference.IsTerminated = string.IsTerminated;
        bool isReference = true;
        WorldReferenceKind catalogKind = WorldReferenceKind::Mesh;
        if (FindWorldCatalogReferenceKind(string.Pointer, string.Value, catalogKind) == true)
        {
            reference.Kind = GetKindName(catalogKind);
            reference.Problem = CheckCatalogReference(string.Value, catalogKind, catalogTypes);
        }
        else if (IsCodeJsonPointerMatch(string.Pointer, u"/entities/*/scene/parent") == true ||
                 (IsCodeJsonPointerMatch(string.Pointer, u"/entities/*/components/renderable/parent") == true &&
                  values.value(GetCodeJsonParentPointer(string.Pointer) + QStringLiteral("/mesh"))
                          .startsWith(QStringLiteral("mesh/")) == true))
        {
            reference.Kind = GetKindName(WorldReferenceKind::Entity);
            const bool isComponent = string.Pointer.contains(QStringLiteral("/components/"));
            QString entityPointer = GetCodeJsonParentPointer(GetCodeJsonParentPointer(string.Pointer));
            if (isComponent == true)
            {
                entityPointer = GetCodeJsonParentPointer(entityPointer);
            }
            reference.Scope = values.value(entityPointer + QStringLiteral("/id"),
                                           values.value(entityPointer + QStringLiteral("/uuid")));
            if (string.Value.isEmpty() == false && string.Value == reference.Scope)
            {
                reference.Problem = QStringLiteral("An entity cannot be its own parent. Choose another entity with "
                                                   "Ctrl+Space, or clear the value to place it at the World root.");
            }
            else if (string.Value.isEmpty() == false && entityIds.contains(string.Value) == false)
            {
                reference.Problem =
                    QStringLiteral("\"%1\" is not an entity in this World. Choose a parent with Ctrl+Space, or "
                                   "clear the value to place it at the World root.")
                        .arg(string.Value);
            }
        }
        else if (IsCodeJsonPointerMatch(string.Pointer, u"/entities/*/components/*/*") == true)
        {
            const QList<QStringView> segments = QStringView(string.Pointer).split(QLatin1Char('/'));
            isReference = segments.size() == COMPONENT_POINTER_SEGMENTS;
            const QString component =
                isReference == true ? DecodePointerSegment(segments.at(COMPONENT_SEGMENT)) : QString();
            const QString property =
                isReference == true ? DecodePointerSegment(segments.at(PROPERTY_SEGMENT)) : QString();
            const SchemaProperty field = properties.value(component + QLatin1Char('/') + property);
            if (field.Type == QStringLiteral("entity"))
            {
                reference.Kind = GetKindName(WorldReferenceKind::Entity);
                // An atmosphere keeps its Sun and Moon links when the light is deleted (WorldDocument).
                if (string.Value.isEmpty() == false && entityIds.contains(string.Value) == false &&
                    IsWorldAtmosphereLightField(component, property) == false)
                {
                    reference.Problem = QStringLiteral("\"%1\" is not an entity in this World. Choose one with "
                                                       "Ctrl+Space, or clear the value.")
                                            .arg(string.Value);
                }
            }
            else if (field.Type == QStringLiteral("asset"))
            {
                reference.Kind = GetKindName(WorldReferenceKind::Asset);
                reference.Scope = field.AssetKind;
                const QJsonObject asset = FindSchemaAsset(schema, string.Value);
                if (string.Value.isEmpty() == false && asset.isEmpty() == true)
                {
                    reference.Problem = QStringLiteral("\"%1\" is not an asset the World schema declares. Choose a "
                                                       "%2 with Ctrl+Space, or clear the value.")
                                            .arg(string.Value, field.AssetKind);
                }
                else if (string.Value.isEmpty() == false &&
                         asset.value(QStringLiteral("kind")).toString() != field.AssetKind)
                {
                    reference.Problem =
                        QStringLiteral("\"%1\" is a %2 asset, not a %3. Choose a %3 with Ctrl+Space.")
                            .arg(string.Value, asset.value(QStringLiteral("kind")).toString(), field.AssetKind);
                }
            }
            else
            {
                isReference = false;
            }
        }
        else
        {
            isReference = false;
        }
        if (isReference == true)
        {
            references.append(reference);
        }
    }
    return references;
}

QList<CodeReferenceCandidate> WorldJsonReferences::ListCandidates(const CodeReference& reference) const
{
    QList<CodeReferenceCandidate> candidates;
    const WorldReferenceKind kind = GetKind(reference);
    if (IsCatalogKind(kind) == true)
    {
        for (const ContentRow& row : mHost.GetCatalogRows())
        {
            if (row.Type == GetContentType(kind) && row.IsPending == false)
            {
                candidates.append({row.Id, DescribeRowBriefly(row)});
            }
        }
    }
    else if (kind == WorldReferenceKind::Entity)
    {
        for (const Entity& entity : mEntities)
        {
            // Scope holds the entity a parent belongs to; it cannot be its own parent.
            if (entity.Id.isEmpty() == false && entity.Id != reference.Scope)
            {
                candidates.append({entity.Id, entity.Name});
            }
        }
    }
    else
    {
        for (const QJsonValue value : mHost.GetWorldSchema().value(QStringLiteral("assets")).toArray())
        {
            const QJsonObject asset = value.toObject();
            if (asset.value(QStringLiteral("kind")).toString() == reference.Scope)
            {
                candidates.append(
                    {asset.value(QStringLiteral("id")).toString(), asset.value(QStringLiteral("label")).toString()});
            }
        }
    }
    return candidates;
}

QString WorldJsonReferences::DescribeReference(const CodeReference& reference) const
{
    if (reference.Problem.isEmpty() == false || reference.Value.isEmpty() == true)
    {
        return {};
    }
    const WorldReferenceKind kind = GetKind(reference);
    if (IsCatalogKind(kind) == true)
    {
        const ContentRow* rowOrNull = findRowOrNull(reference.Value);
        if (rowOrNull == nullptr)
        {
            return QStringLiteral("The content catalog lists no scene assets yet, so this %1 is not checked. "
                                  "Import or cook the project's assets in the Content browser.")
                .arg(reference.Kind);
        }
        QString description = GetContentTypeName(rowOrNull->Type);
        if (rowOrNull->Label.isEmpty() == false)
        {
            description += QStringLiteral(" \"%1\"").arg(rowOrNull->Label);
        }
        description += QLatin1Char('\n') + rowOrNull->Path;
        qsizetype textureCount = 0;
        for (const QString& dependency : rowOrNull->Dependencies)
        {
            const ContentRow* dependencyOrNull = findRowOrNull(dependency);
            textureCount += dependencyOrNull != nullptr && dependencyOrNull->Type == ContentType::Texture ? 1 : 0;
        }
        if (textureCount == 1)
        {
            description += QStringLiteral("\nUses 1 texture.");
        }
        else if (textureCount > 1)
        {
            description += QStringLiteral("\nUses %1 textures.").arg(textureCount);
        }
        return description + QStringLiteral("\nCtrl+click to show it in the Content browser.");
    }
    if (kind == WorldReferenceKind::Entity)
    {
        const Entity* entityOrNull = findEntityOrNull(reference.Value);
        if (entityOrNull == nullptr)
        {
            return QStringLiteral("No entity in this World has this ID. The atmosphere keeps the link.");
        }
        const QString name = entityOrNull->Name.isEmpty() == true
                                 ? QStringLiteral("Entity")
                                 : QStringLiteral("Entity \"%1\"").arg(entityOrNull->Name);
        return name + QStringLiteral("\nCtrl+click to go to it.");
    }
    const QJsonObject asset = FindSchemaAsset(mHost.GetWorldSchema(), reference.Value);
    return QStringLiteral("%1: a %2 the World schema declares.")
        .arg(asset.value(QStringLiteral("label")).toString(), asset.value(QStringLiteral("kind")).toString());
}

QImage WorldJsonReferences::GetReferencePreview(const CodeReference& reference) const
{
    if (IsCatalogKind(GetKind(reference)) == false)
    {
        return {};
    }
    const ContentRow* rowOrNull = findRowOrNull(reference.Value);
    return rowOrNull == nullptr || HasContentThumbnail(rowOrNull->Type) == false ? QImage()
                                                                                 : mHost.FindPreview(*rowOrNull);
}

bool WorldJsonReferences::OpenReference(const CodeReference& reference, QString& outMessage)
{
    const WorldReferenceKind kind = GetKind(reference);
    if (IsCatalogKind(kind) == true)
    {
        if (findRowOrNull(reference.Value) == nullptr)
        {
            outMessage = QStringLiteral("The content catalog has no \"%1\" to show. Import or cook the project's "
                                        "assets in the Content browser, then try again.")
                             .arg(reference.Value);
            return false;
        }
        return mHost.RevealContent(reference.Value, outMessage);
    }
    if (kind == WorldReferenceKind::Entity)
    {
        const Entity* entityOrNull = findEntityOrNull(reference.Value);
        if (entityOrNull == nullptr || mEditor.isNull() == true)
        {
            outMessage = QStringLiteral("No entity in this World has the ID \"%1\".").arg(reference.Value);
            return false;
        }
        QTextCursor cursor(mEditor->document());
        cursor.setPosition(entityOrNull->Offset);
        mEditor->setTextCursor(cursor);
        mEditor->centerCursor();
        return true;
    }
    return mHost.OpenSchemaAsset(reference.Value, outMessage);
}

const ContentRow* WorldJsonReferences::findRowOrNull(const QString& id) const
{
    for (const ContentRow& row : mHost.GetCatalogRows())
    {
        if (row.Id == id)
        {
            return &row;
        }
    }
    return nullptr;
}

const WorldJsonReferences::Entity* WorldJsonReferences::findEntityOrNull(const QString& id) const
{
    for (const Entity& entity : mEntities)
    {
        if (entity.Id == id)
        {
            return &entity;
        }
    }
    return nullptr;
}

namespace
{
/// World references of one tab: the provider and the editor assistance that uses it, which
/// live and die with the tab.
class WorldReferenceBinding final : public QObject
{
public:
    WorldReferenceBinding(WorldReferenceHost& inoutHost, CodeDocumentTab& inoutTab)
        : QObject(&inoutTab), Provider(inoutTab.GetEditor(), inoutHost),
          Assistance(inoutTab.GetEditor(), inoutTab.GetController(), Provider)
    {
        setObjectName(QStringLiteral("worldReferences"));
    }

    WorldJsonReferences Provider;
    CodeReferenceAssistance Assistance;
};
} // namespace

WorldReferenceService::WorldReferenceService(ContentWorkspace& inoutContent, QObject* parentOrNull)
    : QObject(parentOrNull), mContent(inoutContent), mPreviews(new ContentThumbnailCache(this))
{
    connect(mPreviews, &ContentThumbnailCache::ThumbnailReady, this, [this]() {
        for (const QPointer<CodeReferenceAssistance>& assistance : mAssistances)
        {
            if (assistance.isNull() == false)
            {
                assistance->RefreshHover();
            }
        }
    });
    connect(&mContent, &ContentWorkspace::CatalogChanged, this, &WorldReferenceService::refreshAll);
    loadSchema();
}

WorldReferenceService::~WorldReferenceService() = default;

void WorldReferenceService::SetProjectRoot(const QString& root)
{
    if (root == mRoot)
    {
        return;
    }
    mRoot = root;
    mPreviews->Clear();
    loadSchema();
    refreshAll();
}

void WorldReferenceService::Attach(CodeDocumentTab& inoutTab)
{
    if (IsWorldReferenceDocument(inoutTab.GetPath()) == false)
    {
        return;
    }
    // A project schema edited since the last load applies to the World opened now.
    loadSchema();
    WorldReferenceBinding* binding = new WorldReferenceBinding(*this, inoutTab);
    mAssistances.removeAll(QPointer<CodeReferenceAssistance>());
    mAssistances.append(&binding->Assistance);
    mWorldTabs.removeAll(QPointer<CodeDocumentTab>());
    mWorldTabs.append(&inoutTab);
    // Used By (code editor M7): the Worlds and scripts that use the catalog asset, or the
    // scripts that name the World entity, at the caret.
    CodeEditor& editor = inoutTab.GetEditor();
    QAction* usedBy = new QAction(QStringLiteral("Used By"), &editor);
    usedBy->setObjectName(QStringLiteral("codeEditor.worldUsedBy"));
    usedBy->setToolTip(QStringLiteral("List the Worlds and scripts that use the asset or entity at the caret."));
    usedBy->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    editor.addAction(usedBy);
    const QPointer<WorldReferenceService> service(this);
    connect(usedBy, &QAction::triggered, binding, [service, binding, &inoutTab]() {
        binding->Assistance.Refresh();
        const int32 position = inoutTab.GetEditor().textCursor().position();
        QString id;
        bool isEntity = false;
        for (const CodeReference& reference : binding->Assistance.GetReferences())
        {
            if (position >= reference.Start && position <= reference.End)
            {
                const WorldReferenceKind kind = WorldJsonReferences::GetKind(reference);
                if (IsCatalogKind(kind) == true)
                {
                    id = reference.Value;
                    isEntity = false;
                }
                else if (kind == WorldReferenceKind::Entity)
                {
                    id = reference.Value;
                    isEntity = true;
                }
            }
        }
        if (id.isEmpty() == true)
        {
            const QString text = inoutTab.GetEditor().toPlainText();
            for (const CodeJsonString& string : FindCodeJsonStrings(text))
            {
                if (position >= string.Start && position <= string.End &&
                    (IsCodeJsonPointerMatch(string.Pointer, u"/entities/*/id") == true ||
                     IsCodeJsonPointerMatch(string.Pointer, u"/entities/*/uuid") == true))
                {
                    id = string.Value;
                    isEntity = true;
                    break;
                }
            }
        }
        QString message =
            QStringLiteral("Used By lists the Worlds that use a catalog asset. Place the caret in a mesh, material, "
                           "scene or entity reference, then run Used By again.");
        if (id.isEmpty() == false && service.isNull() == false)
        {
            const bool didShow =
                isEntity == true ? service->ShowEntityUsages(id, message) : service->ShowContentUsages(id, message);
            if (didShow == true)
            {
                return;
            }
        }
        inoutTab.GetBanner().ShowExplanation(message);
    });
    connect(&binding->Assistance,
            &CodeReferenceAssistance::StatusChanged,
            &inoutTab,
            [&inoutTab](const QString& message) {
                if (message.isEmpty() == false)
                {
                    inoutTab.GetBanner().ShowExplanation(message);
                }
                else if (inoutTab.GetBanner().IsShowingConflict() == false)
                {
                    inoutTab.GetBanner().Dismiss();
                }
            });
}

const QVector<ContentRow>& WorldReferenceService::GetCatalogRows() const
{
    return mContent.GetRows();
}

const QJsonObject& WorldReferenceService::GetWorldSchema() const
{
    return mSchema;
}

bool WorldReferenceService::HasProjectWorlds() const
{
    return mExplorer.isNull() == false && mRoot.isEmpty() == false &&
           mExplorer->GetFiles(ProjectItemKind::World).isEmpty() == false;
}

QList<WorldEntityLocation> WorldReferenceService::FindWorldEntities() const
{
    QList<WorldEntityLocation> entities;
    if (mExplorer.isNull() == true || mRoot.isEmpty() == true)
    {
        return entities;
    }
    for (const QString& path : mExplorer->GetFiles(ProjectItemKind::World))
    {
        QString text;
        QString message;
        if (readWorld(path, text, message) == false)
        {
            continue;
        }
        const QString worldName = getWorldName(path);
        const QList<CodeJsonString> strings = FindCodeJsonStrings(text);
        QHash<QString, QString> values;
        for (const CodeJsonString& string : strings)
        {
            values.insert(string.Pointer, string.Value);
        }
        for (const CodeJsonString& string : strings)
        {
            if (string.Value.isEmpty() == true ||
                (IsCodeJsonPointerMatch(string.Pointer, u"/entities/*/id") == false &&
                 IsCodeJsonPointerMatch(string.Pointer, u"/entities/*/uuid") == false))
            {
                continue;
            }
            const QString parent = GetCodeJsonParentPointer(string.Pointer);
            entities.append(
            {
                .Id = string.Value,
                .Name = values.value(parent + QStringLiteral("/name")),
                .WorldPath = path,
                .WorldName = worldName,
                .Offset = string.Start,
                .Line = GetLineAt(text, string.Start),
                .Column = GetColumnAt(text, string.Start),
            });
        }
    }
    return entities;
}

bool WorldReferenceService::OpenWorldEntity(const QString& id, QString& outMessage)
{
    for (const WorldEntityLocation& entity : FindWorldEntities())
    {
        if (entity.Id == id)
        {
            Q_EMIT FileOpenRequested(entity.WorldPath, entity.Line, entity.Column);
            return true;
        }
    }
    outMessage = QStringLiteral("No project World defines entity \"%1\". Add it to a World, then try again.").arg(id);
    return false;
}

QImage WorldReferenceService::FindPreview(const ContentRow& row)
{
    const qreal ratio = qGuiApp != nullptr ? qGuiApp->devicePixelRatio() : 1.0;
    ContentThumbnailRequest request;
    if (MakeContentThumbnailRequest(row,
                                    mContent.GetRows(),
                                    mContent.GetAssetRoot(),
                                    WORLD_REFERENCE_PREVIEW_SIZE,
                                    ratio,
                                    request) == false)
    {
        return {};
    }
    const QPixmap thumbnail = mPreviews->Find(row.Id, row.Key);
    if (thumbnail.isNull() == false)
    {
        return thumbnail.toImage();
    }
    if (mPreviews->HasFailed(row.Id, row.Key) == false)
    {
        mPreviews->Request(request);
    }
    return {};
}

bool WorldReferenceService::RevealContent(const QString& id, QString& outMessage)
{
    if (mContent.RevealResource(id) == false)
    {
        outMessage = QStringLiteral("The Content browser has no \"%1\". Refresh the catalog in the Content browser, "
                                    "then try again.")
                         .arg(id);
        return false;
    }
    Q_EMIT ContentRevealed();
    return true;
}

void WorldReferenceService::SetProjectExplorer(ProjectExplorer& inoutExplorer)
{
    mExplorer = &inoutExplorer;
}

void WorldReferenceService::SetUsagesWindow(ContentWorldUsagesWindow* windowOrNull)
{
    mUsagesWindow = windowOrNull;
}

void WorldReferenceService::SetScriptWorkspace(ScriptWorkspace* workspaceOrNull)
{
    mScriptWorkspace = workspaceOrNull;
}

void WorldReferenceService::AttachScriptAssistance(CodeReferenceAssistance& inoutAssistance)
{
    mAssistances.removeAll(QPointer<CodeReferenceAssistance>());
    mAssistances.append(&inoutAssistance);
}

bool WorldReferenceService::ShowContentUsages(const QString& id, QString& outMessage)
{
    if (mUsagesWindow.isNull() == true)
    {
        outMessage = QStringLiteral("Used By needs its tool window. Restart the editor to restore it.");
        return false;
    }
    if (id.isEmpty() == true)
    {
        outMessage = QStringLiteral("Select a mesh, material or scene in the Content browser, then run Used By.");
        return false;
    }
    mUsagesWindow->Show(*this, *this, FindContentWorldUsages(id));
    return true;
}

bool WorldReferenceService::ShowEntityUsages(const QString& id, QString& outMessage)
{
    if (mUsagesWindow.isNull() == true)
    {
        outMessage = QStringLiteral("Used By needs its tool window. Restart the editor to restore it.");
        return false;
    }
    if (id.isEmpty() == true)
    {
        outMessage = QStringLiteral("Place the caret in an entity reference or ID, then run Used By.");
        return false;
    }
    mUsagesWindow->Show(*this, *this, FindEntityUsages(id));
    return true;
}

ContentWorldUsages WorldReferenceService::FindEntityUsages(const QString& id) const
{
    ContentWorldUsages usages;
    usages.Id = id;
    usages.IsEntity = true;
    usages.Description = QStringLiteral("entity \"%1\"").arg(id);
    for (const WorldEntityLocation& entity : FindWorldEntities())
    {
        if (entity.Id == id && entity.Name.isEmpty() == false)
        {
            usages.Description = QStringLiteral("entity \"%1\" (%2)").arg(entity.Name, entity.Id);
            break;
        }
    }
    const ProjectBehaviorScripts projectScripts = ReadProjectBehaviorScripts(mRoot);
    if (projectScripts.IsValid == false)
    {
        return usages;
    }
    for (const BehaviorScriptFile& script : projectScripts.Scripts)
    {
        ++usages.ScriptCount;
        QString text;
        QString message;
        if (readScript(script.Path, text, message) == false)
        {
            usages.Problems.append(message);
            continue;
        }
        for (const ContentWorldUse& use : FindLuauScriptUses(id, projectScripts.Schema, script, text))
        {
            if (usages.Uses.size() == MAX_CONTENT_WORLD_USES)
            {
                usages.IsTruncated = true;
                return usages;
            }
            usages.Uses.append(use);
        }
    }
    return usages;
}

ContentWorldUsages WorldReferenceService::FindContentWorldUsages(const QString& id)
{
    if (mUsagesWindow.isNull() == false && mUsagesWindow->GetUsages().IsEntity == true &&
        mUsagesWindow->GetUsages().Id == id)
    {
        return FindEntityUsages(id);
    }
    ContentWorldUsages usages;
    usages.Id = id;
    usages.Description = QStringLiteral("\"%1\"").arg(id);
    for (const ContentRow& row : mContent.GetRows())
    {
        if (row.Id == id)
        {
            usages.Description =
                QStringLiteral("%1 \"%2\"")
                    .arg(GetContentTypeName(row.Type).toLower(), row.Label.isEmpty() == true ? row.Id : row.Label);
            break;
        }
    }
    if (mExplorer.isNull() == true || mRoot.isEmpty() == true)
    {
        usages.Problems.append(QStringLiteral("Open a project to list the Worlds that use an asset."));
        return usages;
    }
    for (const QString& path : mExplorer->GetFiles(ProjectItemKind::World))
    {
        ++usages.WorldCount;
        QString text;
        QString message;
        if (readWorld(path, text, message) == false)
        {
            usages.Problems.append(message);
            continue;
        }
        for (const ContentWorldUse& use : FindContentWorldUses(id, { .Path = path, .Name = getWorldName(path) }, text))
        {
            if (usages.Uses.size() == MAX_CONTENT_WORLD_USES)
            {
                usages.IsTruncated = true;
                return usages;
            }
            usages.Uses.append(use);
        }
    }
    const ProjectBehaviorScripts projectScripts = ReadProjectBehaviorScripts(mRoot);
    if (projectScripts.IsValid == true)
    {
        for (const BehaviorScriptFile& script : projectScripts.Scripts)
        {
            ++usages.ScriptCount;
            QString text;
            QString message;
            if (readScript(script.Path, text, message) == false)
            {
                usages.Problems.append(message);
                continue;
            }
            for (const ContentWorldUse& use : FindLuauScriptUses(id, projectScripts.Schema, script, text))
            {
                if (usages.Uses.size() == MAX_CONTENT_WORLD_USES)
                {
                    usages.IsTruncated = true;
                    return usages;
                }
                usages.Uses.append(use);
            }
        }
    }
    return usages;
}

bool WorldReferenceService::OpenContentWorldUse(const QString& id, const ContentWorldUse& use, QString& outMessage)
{
    if (use.IsScript == true)
    {
        const ProjectBehaviorScripts projectScripts = ReadProjectBehaviorScripts(mRoot);
        if (projectScripts.IsValid == false)
        {
            outMessage = QStringLiteral("The behavior contract for %1 could not be read. Restore ludus.scripts.json "
                                        "and try again.")
                             .arg(use.WorldName);
            return false;
        }
        QString text;
        if (readScript(use.World, text, outMessage) == false)
        {
            return false;
        }
        const BehaviorScriptFile script{ .Asset = use.ScriptAsset, .Path = use.World, .Name = use.WorldName };
        const QList<ContentWorldUse> current = FindLuauScriptUses(id, projectScripts.Schema, script, text);
        const ContentWorldUse* sameOrNull = FindSameContentWorldUseOrNull(current, use);
        if (sameOrNull == nullptr)
        {
            outMessage = QStringLiteral("This use changed after Used By ran: %1 in %2 no longer names \"%3\". Find "
                                        "Again lists the current uses.")
                             .arg(use.Field, use.WorldName, id);
            return false;
        }
        Q_EMIT ScriptOpenRequested(use.World, use.ScriptAsset, sameOrNull->Line, sameOrNull->Column);
        return true;
    }
    QString text;
    if (readWorld(use.World, text, outMessage) == false)
    {
        return false;
    }
    const QList<ContentWorldUse> current = FindContentWorldUses(id, { .Path = use.World, .Name = use.WorldName }, text);
    const ContentWorldUse* sameOrNull = FindSameContentWorldUseOrNull(current, use);
    if (sameOrNull == nullptr)
    {
        outMessage = QStringLiteral("This use changed after Used By ran: %1 in %2 no longer names \"%3\". Find "
                                    "Again lists the current uses.")
                         .arg(use.Field, use.WorldName, id);
        return false;
    }
    Q_EMIT FileOpenRequested(use.World, sameOrNull->Line, sameOrNull->Column);
    return true;
}

bool WorldReferenceService::ShowContentAsset(const QString& id, QString& outMessage)
{
    if (mUsagesWindow.isNull() == false && mUsagesWindow->GetUsages().IsEntity == true &&
        mUsagesWindow->GetUsages().Id == id)
    {
        return OpenWorldEntity(id, outMessage);
    }
    return RevealContent(id, outMessage);
}

bool WorldReferenceService::OpenSchemaAsset(const QString& id, QString& outMessage)
{
    if (mSchemaPath.isEmpty() == true)
    {
        outMessage = QStringLiteral("\"%1\" is declared by the built-in World schema, which has no project file to "
                                    "open. Add %2 to declare project assets.")
                         .arg(id, QString::fromLatin1(PROJECT_SCHEMA_PATH));
        return false;
    }
    QFile file(mSchemaPath);
    if (file.open(QIODevice::ReadOnly) == false)
    {
        outMessage = QStringLiteral("%1 cannot be read. Restore a readable project schema and try again.")
                         .arg(QString::fromLatin1(PROJECT_SCHEMA_PATH));
        return false;
    }
    const QString text = QString::fromUtf8(file.read(WorldDocument::MAX_SCHEMA_BYTES));
    for (const CodeJsonString& string : FindCodeJsonStrings(text))
    {
        if (string.Value == id && IsCodeJsonPointerMatch(string.Pointer, u"/assets/*/id") == true)
        {
            Q_EMIT FileOpenRequested(mSchemaPath, GetLineAt(text, string.Start), GetColumnAt(text, string.Start));
            return true;
        }
    }
    outMessage = QStringLiteral("%1 does not declare \"%2\". Declare the asset there, or choose a declared one with "
                                "Ctrl+Space.")
                     .arg(QString::fromLatin1(PROJECT_SCHEMA_PATH), id);
    return false;
}

void WorldReferenceService::loadSchema()
{
    mSchema = {};
    mSchemaPath.clear();
    mSchemaProblem.clear();
    QByteArray bytes;
    const QString path =
        mRoot.isEmpty() == true ? QString() : QDir(mRoot).filePath(QString::fromLatin1(PROJECT_SCHEMA_PATH));
    if (path.isEmpty() == false && QFileInfo::exists(path) == true)
    {
        QFile file(path);
        if (file.open(QIODevice::ReadOnly) == false || file.size() > WorldDocument::MAX_SCHEMA_BYTES)
        {
            mSchemaProblem = QStringLiteral("%1 is unreadable or too large; component references are not checked.")
                                 .arg(QString::fromLatin1(PROJECT_SCHEMA_PATH));
            return;
        }
        bytes = file.readAll();
        mSchemaPath = path;
    }
    else if (ReadBuiltInWorldAsset(QString::fromLatin1(BUILT_IN_SCHEMA_NAME), bytes, mSchemaProblem) == false)
    {
        return;
    }
    WorldDocument document;
    if (document.LoadSchema(bytes, mSchemaProblem) == false)
    {
        mSchemaPath.clear();
        return;
    }
    mSchema = document.Schema();
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the World's text and the failure message are distinct outputs.
bool WorldReferenceService::readWorld(const QString& path, QString& outText, QString& outMessage) const
{
    const QString file = GetComparablePath(path);
    for (const QPointer<CodeDocumentTab>& tab : mWorldTabs)
    {
        if (tab.isNull() == false && GetComparablePath(tab->GetPath()) == file)
        {
            outText = tab->GetEditor().toPlainText();
            return true;
        }
    }
    QFile world(file);
    if (world.open(QIODevice::ReadOnly) == false)
    {
        outMessage = QStringLiteral("%1 cannot be read, so it was not searched. Restore a readable file, then choose "
                                    "Find Again.")
                         .arg(getWorldName(path));
        return false;
    }
    if (world.size() > WorldDocument::MAX_BYTES)
    {
        outMessage = QStringLiteral("%1 is larger than a World may be (%2 bytes), so it was not searched. Reduce it "
                                    "below that size so the World editor can load it.")
                         .arg(getWorldName(path))
                         .arg(WorldDocument::MAX_BYTES);
        return false;
    }
    outText = QString::fromUtf8(world.readAll());
    return true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the script's text and the failure message are distinct outputs.
bool WorldReferenceService::readScript(const QString& path, QString& outText, QString& outMessage) const
{
    const QString file = GetComparablePath(path);
    if (mScriptWorkspace.isNull() == false && GetComparablePath(mScriptWorkspace->GetPath()) == file)
    {
        outText = mScriptWorkspace->GetCurrentText();
        return true;
    }
    QFile script(file);
    const QFileInfo info(file);
    if (info.isFile() == false || info.isSymLink() == true || script.open(QIODevice::ReadOnly) == false)
    {
        outMessage = QStringLiteral("%1 cannot be read, so it was not searched. Restore a readable file, then choose "
                                    "Find Again.")
                         .arg(getWorldName(path));
        return false;
    }
    if (script.size() > MAX_LUAU_REFERENCE_FILE_BYTES)
    {
        outMessage = QStringLiteral("%1 is larger than a behavior script may be (%2 bytes), so it was not searched.")
                         .arg(getWorldName(path))
                         .arg(MAX_LUAU_REFERENCE_FILE_BYTES);
        return false;
    }
    outText = QString::fromUtf8(script.readAll());
    return true;
}

QString WorldReferenceService::getWorldName(const QString& path) const
{
    return mRoot.isEmpty() == true ? path : QDir(GetComparablePath(mRoot)).relativeFilePath(GetComparablePath(path));
}

void WorldReferenceService::refreshAll()
{
    mAssistances.removeAll(QPointer<CodeReferenceAssistance>());
    for (const QPointer<CodeReferenceAssistance>& assistance : mAssistances)
    {
        assistance->Refresh();
    }
}
} // namespace ludus::editor
