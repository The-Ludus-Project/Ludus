#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <QList>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QWidget>

class QLabel;
class QObject;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace ludus::editor
{
/// Most uses one Used By query lists; the summary says when a project has more.
inline constexpr foundation::int32 MAX_CONTENT_WORLD_USES = 2048;

/// One World JSON value that names a content catalog asset (code editor M7, CE14): an
/// instance's `scene/mesh`, `scene/material` or `scene/project_brdf/material`, a
/// `scene/material_mappings` value or a `scene/imports` entry.
struct ContentWorldUse final
{
    /// Absolute path of the World file.
    QString World;
    /// The World's path relative to the project, as the results show it.
    QString WorldName;
    /// JSON Pointer of the value, such as "/entities/3/scene/mesh".
    QString Pointer;
    /// Where the value sits below its entity, or below the World for World-level values, with
    /// pointer escapes decoded: "scene/mesh", "scene/material_mappings/Brick".
    QString Field;
    /// The ID (version 1) or UUID (version 2) of the entity that holds the value; empty for a
    /// World-level value.
    QString EntityId;
    /// That entity's name; empty when it has none.
    QString EntityName;
    /// UTF-16 offset of the value's first character, after the opening quote.
    foundation::int32 Offset = 0;
    /// One-based line and column of that character.
    foundation::int32 Line = 0;
    foundation::int32 Column = 0;
    /// True for a Luau script reference use; false for a World JSON use.
    bool IsScript = false;
    /// 16-hex program asset ID from `package.json` when IsScript is true.
    QString ScriptAsset;
    /// Zero-based ordinal among identical `(Field, value)` uses in the same script.
    foundation::int32 Occurrence = 0;
};

/// The result of one Used By query for a catalog asset.
struct ContentWorldUsages final
{
    /// The catalog resource ID the query searched for.
    QString Id;
    /// What the asset is, for the summary ("material \"Red brick\""); the ID when the catalog
    /// does not list it.
    QString Description;
    /// The uses in World order, then document order; at most MAX_CONTENT_WORLD_USES.
    QList<ContentWorldUse> Uses;
    /// How many World files the query read.
    foundation::int32 WorldCount = 0;
    /// How many Luau behavior script files the query read.
    foundation::int32 ScriptCount = 0;
    /// True when the query searched for a World entity rather than a catalog asset.
    bool IsEntity = false;
    /// Worlds the query could not read, each with its repair.
    QStringList Problems;
    /// Whether more uses exist than Uses holds.
    bool IsTruncated = false;
};

/// A World file that Used By searches.
struct ContentWorldFile final
{
    /// Absolute path of the file.
    QString Path;
    /// The path relative to the project, as the results show it.
    QString Name;
};

/// The uses of catalog resource `id` in `text`, the contents of `world`, in document order.
/// Values are matched exactly and case-sensitively, whatever kind of asset they should name,
/// so a mistyped reference to a mesh as a material is still listed.
[[nodiscard]] QList<ContentWorldUse>
FindContentWorldUses(const QString& id, const ContentWorldFile& world, QStringView text);

/// The use of `uses` that is the same use as `use`: the same World and the same field of the
/// same entity, or the same pointer for a World-level value. Null when there is none, as after
/// the value or its entity was removed or the field now names another asset.
[[nodiscard]] const ContentWorldUse* FindSameContentWorldUseOrNull(const QList<ContentWorldUse>& uses,
                                                                   const ContentWorldUse& use);

/// What the Used By window needs from the owner of the project's Worlds. GUI thread only.
class ContentWorldUsageHost
{
public:
    virtual ~ContentWorldUsageHost() = default;
    /// List the current uses of catalog resource `id` in the project's Worlds.
    [[nodiscard]] virtual ContentWorldUsages FindContentWorldUsages(const QString& id) = 0;
    /// Open `use` as text at its current value, after checking that its World still uses
    /// `id` in the same field of the same entity.
    /// @return False, with the reason and its repair in outMessage, when it cannot be opened.
    [[nodiscard]] virtual bool
    OpenContentWorldUse(const QString& id, const ContentWorldUse& use, QString& outMessage) = 0;
    /// Select resource `id` in the Content browser and bring the browser forward.
    /// @return False, with the reason and its repair in outMessage, when it cannot be shown.
    [[nodiscard]] virtual bool ShowContentAsset(const QString& id, QString& outMessage) = 0;

protected:
    ContentWorldUsageHost() = default;
    ContentWorldUsageHost(const ContentWorldUsageHost&) = default;
    ContentWorldUsageHost& operator=(const ContentWorldUsageHost&) = default;
};

/// The Used By results of a catalog asset (code editor M7, CE14): the Worlds, entities and
/// fields that name it, grouped by World and kept while the author follows them. A row opens
/// its World as text at the value, after the host checks that the use is still current; Show
/// Asset selects the asset in the Content browser and Find Again repeats the query. The window
/// never edits a document. GUI thread only.
class ContentWorldUsagesWindow final : public QWidget
{
    Q_OBJECT
public:
    explicit ContentWorldUsagesWindow(QWidget* parentOrNull = nullptr);
    /// Replace the shown result. The window keeps a guarded pointer to `inoutHostLifetime`, the
    /// QObject whose destruction ends `inoutHost`, so the host may be destroyed first.
    void Show(ContentWorldUsageHost& inoutHost, QObject& inoutHostLifetime, const ContentWorldUsages& usages);
    /// Open the use at `index` in result order. False, with the reason and its repair in the
    /// window, when the project closed or the use changed after the query.
    bool ActivateResult(foundation::int32 index);
    /// Select the asset in the Content browser. False, with the reason in the window, when it
    /// cannot be shown.
    bool ShowAsset();
    /// List the current uses of the same asset again. False when the project has closed.
    bool FindAgain();
    [[nodiscard]] LUDUS_INLINE foundation::int32 GetResultCount() const noexcept
    {
        return static_cast<foundation::int32>(mUsages.Uses.size());
    }
    /// The shown result, for tests and hosts.
    [[nodiscard]] LUDUS_INLINE const ContentWorldUsages& GetUsages() const noexcept
    {
        return mUsages;
    }
    /// The summary and any failure message, for tests and accessibility.
    [[nodiscard]] QString GetSummary() const;
    [[nodiscard]] QString GetStatus() const;

Q_SIGNALS:
    /// A new result replaced the previous one; the owner raises the window.
    void ResultsShown();

private:
    void report(const QString& message);
    void showUsages(const ContentWorldUsages& usages);
    void activateItem(const QTreeWidgetItem* itemOrNull);
    [[nodiscard]] bool hasHost() const;
    QLabel* mSummary;
    QLabel* mStatus;
    QPushButton* mShowAsset;
    QPushButton* mFindAgain;
    QTreeWidget* mResults;
    ContentWorldUsageHost* mHostOrNull = nullptr;
    QPointer<QObject> mHostLifetime;
    ContentWorldUsages mUsages;
};
} // namespace ludus::editor
