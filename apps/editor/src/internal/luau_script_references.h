#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include "internal/code_reference_assistance.h"
#include "internal/content_browser.h"
#include "internal/content_world_usages.h"

#include <QByteArray>
#include <QHash>
#include <QImage>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringView>
#include <QVector>

namespace ludus::editor
{
class CodeEditor;

/// Largest Luau source, contract or package file that script reference scanning reads.
inline constexpr qint64 MAX_LUAU_REFERENCE_FILE_BYTES = 131072;

/// One World entity definition discovered across the project's Worlds.
struct WorldEntityLocation final
{
    /// Entity ID (version 1 Worlds) or UUID (version 2 Worlds).
    QString Id;
    /// Optional human-readable entity name.
    QString Name;
    /// Absolute path to the World file declaring this entity.
    QString WorldPath;
    /// Path relative to the project root, as hovers and Used By show it.
    QString WorldName;
    /// UTF-16 offset of the ID value's first character, after the opening quote.
    foundation::int32 Offset = 0;
    /// One-based line and column of that character.
    foundation::int32 Line = 0;
    foundation::int32 Column = 0;
};

/// Whether a behavior contract reference names a content catalog asset or a World entity.
enum class LuauReferenceKind : foundation::uint8
{
    Asset,
    WorldEntity,
};

/// Reference type metadata declared by a behavior contract (`AssetRef`, `<Kind>AssetRef`, or
/// `WorldEntityRef`).
struct LuauContractReferenceType final
{
    LuauReferenceKind Kind = LuauReferenceKind::Asset;
    /// Empty for unrestricted `AssetRef`; otherwise "lighting", "license", "material",
    /// "mesh", "scene" or "texture".
    QString AssetKind;
    /// The Luau type alias exported in `contract.d.luau`, such as "MaterialAssetRef".
    QString Alias;

    [[nodiscard]] bool operator==(const LuauContractReferenceType& other) const = default;
};

/// One operation argument in a behavior contract.
struct LuauContractArgument final
{
    QString Name;
    bool HasReference = false;
    LuauContractReferenceType Reference;
};

/// Parsed reference typing information from a project's `contract.json`.
struct LuauContractSchema final
{
    /// Operation name -> ordered argument specifications.
    QHash<QString, QVector<LuauContractArgument>> Operations;
    /// Luau type alias name -> reference type (e.g. "MaterialAssetRef", "WorldEntityRef").
    QHash<QString, LuauContractReferenceType> Aliases;
    /// True when the contract JSON parsed cleanly and had a valid operations array.
    bool IsValid = false;
};

/// One Luau string literal typed by the active behavior contract as an asset or World entity reference.
struct LuauScriptReference final
{
    /// UTF-16 offset of the value's first character, after the opening quote.
    foundation::int32 Start = 0;
    /// UTF-16 offset after the value's last character (the closing quote or line end).
    foundation::int32 End = 0;
    /// The string's contents.
    QString Value;
    /// Opening quote character ('"' or '\'').
    QChar Quote = QLatin1Char('"');
    /// False while the closing quote is missing during an edit.
    bool IsTerminated = true;
    LuauContractReferenceType Type;
    /// Operation name for an `api.<Operation>(...)` call argument, or empty for a typed local.
    QString Operation;
    /// Argument name (for a call) or variable name (for a typed local).
    QString Argument;
    /// Human-readable label shown in Used By (e.g. "RequestDoorFinish · Finish").
    QString Field;
    /// Zero-based index among identical `(Field, Value)` uses in the same script.
    foundation::int32 Occurrence = 0;
};

/// One Luau source file belonging to a project's behavior package.
struct BehaviorScriptFile final
{
    /// 16-hex program asset ID from `package.json`.
    QString Asset;
    /// Absolute canonical path to the `.luau` file.
    QString Path;
    /// Path relative to the project root, as Used By shows it.
    QString Name;
};

/// Behavior contract and script files discovered from `<project>/ludus.scripts.json`.
struct ProjectBehaviorScripts final
{
    QString ContractPath;
    QString PackagePath;
    QVector<BehaviorScriptFile> Scripts;
    LuauContractSchema Schema;
    bool IsValid = false;
};

/// What Luau script references need from the editor around them. GUI thread only.
class LuauReferenceHost
{
public:
    virtual ~LuauReferenceHost() = default;
    /// The rows of the project's content catalog; empty before the catalog has loaded.
    [[nodiscard]] virtual const QVector<ContentRow>& GetCatalogRows() const = 0;
    /// All entities declared across the project's Worlds, reading open World tabs first.
    [[nodiscard]] virtual QList<WorldEntityLocation> FindWorldEntities() const = 0;
    /// Whether the project has at least one World file (even if empty), so unknown entity IDs
    /// should be reported.
    [[nodiscard]] virtual bool HasProjectWorlds() const = 0;
    /// The thumbnail of catalog row `row`; null when none exists or while it is being made.
    [[nodiscard]] virtual QImage FindPreview(const ContentRow& row) = 0;
    /// Select resource `id` in the Content browser and bring it forward.
    [[nodiscard]] virtual bool RevealContent(const QString& id, QString& outMessage) = 0;
    /// Open the project World that defines entity `id` as text at its ID line and column.
    [[nodiscard]] virtual bool OpenWorldEntity(const QString& id, QString& outMessage) = 0;
    /// Show Used By results for catalog asset `id` (Worlds and scripts).
    [[nodiscard]] virtual bool ShowContentUsages(const QString& id, QString& outMessage) = 0;
    /// Show Used By results for World entity `id` (scripts).
    [[nodiscard]] virtual bool ShowEntityUsages(const QString& id, QString& outMessage) = 0;

protected:
    LuauReferenceHost() = default;
    LuauReferenceHost(const LuauReferenceHost&) = default;
    LuauReferenceHost& operator=(const LuauReferenceHost&) = default;
};

/// Map a scene asset `ContentType` to its catalog kind string ("lighting", "license", "material",
/// "mesh", "scene", "texture"). Returns false for non-scene types (e.g. audio).
[[nodiscard]] bool TryGetSceneAssetKind(ContentType type, QString& outKind) noexcept;

/// Return the Luau alias for an asset reference kind restriction (e.g. "material" -> "MaterialAssetRef").
[[nodiscard]] QString GetLuauAssetReferenceAlias(const QString& assetKind);

/// Parse a behavior `contract.json` into its reference schema.
[[nodiscard]] LuauContractSchema ParseLuauContractSchema(const QByteArray& contractBytes);

/// Read `<projectRoot>/ludus.scripts.json`, its contract and its Luau script files.
[[nodiscard]] ProjectBehaviorScripts ReadProjectBehaviorScripts(const QString& projectRoot);

/// Find every string literal in `text` that `schema` types as an asset or World entity reference,
/// in document order.
[[nodiscard]] QList<LuauScriptReference> FindLuauScriptReferences(const LuauContractSchema& schema, QStringView text);

/// Find every Use of `id` in `script` whose contents are `text`, in document order.
/// Values are matched exactly and case-sensitively across all contract-typed reference positions.
[[nodiscard]] QList<ContentWorldUse> FindLuauScriptUses(const QString& id,
                                                        const LuauContractSchema& schema,
                                                        const BehaviorScriptFile& script,
                                                        QStringView text);

/// Reference assistance provider for one Luau script editor (code editor M7 / #3013):
/// - string literals typed as `AssetRef` / `<Kind>AssetRef` complete from the content catalog,
///   check against the catalog by kind, hover with details (and material thumbnails), and
///   Ctrl+click to reveal the asset in the Content browser;
/// - string literals typed as `WorldEntityRef` complete from the project's Worlds, check against
///   all World entities, hover with the entity and its World(s), and Ctrl+click to open the World
///   JSON at the entity's ID.
/// GUI thread only.
class LuauScriptReferences final : public CodeReferenceProvider
{
public:
    explicit LuauScriptReferences(LuauReferenceHost& inoutHost);

    /// Update the active behavior contract schema parsed from `contractBytes`.
    void SetContract(const QByteArray& contractBytes);
    /// Replace the active schema directly.
    void SetSchema(const LuauContractSchema& schema);
    [[nodiscard]] LUDUS_INLINE const LuauContractSchema& GetSchema() const noexcept
    {
        return mSchema;
    }

    [[nodiscard]] QList<CodeReference> FindReferences(const QString& text) const override;
    [[nodiscard]] QList<CodeReferenceCandidate> ListCandidates(const CodeReference& reference) const override;
    [[nodiscard]] QString DescribeReference(const CodeReference& reference) const override;
    [[nodiscard]] QImage GetReferencePreview(const CodeReference& reference) const override;
    [[nodiscard]] bool OpenReference(const CodeReference& reference, QString& outMessage) override;

    /// Look up the reference kind/asset-kind metadata stored in `reference`.
    [[nodiscard]] static bool IsEntityReference(const CodeReference& reference);
    /// Return the asset kind restriction ("material", "mesh", ...) encoded in `reference`, or empty.
    [[nodiscard]] static QString GetAssetKind(const CodeReference& reference);

private:
    [[nodiscard]] const ContentRow* findCatalogRowOrNull(const QString& id) const;
    [[nodiscard]] QList<WorldEntityLocation> findEntitiesNamed(const QString& id) const;

    LuauReferenceHost& mHost;
    LuauContractSchema mSchema;
};
} // namespace ludus::editor
