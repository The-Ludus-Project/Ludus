#include "internal/content_world_usages.h"

#include <ludus/foundation/base/core.h>

#include "internal/code_json_strings.h"
#include "internal/world_json_references.h"

#include <QHBoxLayout>
#include <QHash>
#include <QLabel>
#include <QPushButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

// Code editor M7 (CE14), Used By for content assets: docs/architecture/code-editor-decision-log.md,
// "M7 batch 10".

namespace ludus::editor
{
namespace
{
using namespace foundation;
constexpr int32 RESULT_ROLE = Qt::UserRole;
constexpr int32 NO_RESULT = -1;
/// The first segment of an entity's values: "/entities/N/...".
constexpr QStringView ENTITIES_PREFIX = u"/entities/";
/// Segments of an entity pointer "/entities/N", counting the empty segment before the first slash.
constexpr qsizetype ENTITY_POINTER_SEGMENTS = 3;

[[nodiscard]] QString DescribeCount(qsizetype count, const QString& singular, const QString& plural)
{
    return QStringLiteral("%1 %2").arg(count).arg(count == 1 ? singular : plural);
}

/// `segments` joined with "/", with RFC 6901 escapes decoded.
[[nodiscard]] QString DecodePointerSegments(const QList<QStringView>& segments)
{
    QStringList decoded;
    decoded.reserve(segments.size());
    for (const QStringView segment : segments)
    {
        QString value = segment.toString();
        value.replace(QStringLiteral("~1"), QStringLiteral("/"));
        value.replace(QStringLiteral("~0"), QStringLiteral("~"));
        decoded.append(value);
    }
    return decoded.join(QLatin1Char('/'));
}

/// One result row: the entity and field, or the World-level field, or the script reference, and the line.
[[nodiscard]] QString DescribeUse(const ContentWorldUse& use)
{
    if (use.IsScript == true)
    {
        return QStringLiteral("%1 · line %2").arg(use.Field).arg(use.Line);
    }
    if (use.EntityId.isEmpty() == true)
    {
        return QStringLiteral("%1 · line %2").arg(use.Field).arg(use.Line);
    }
    const QString entity =
        use.EntityName.isEmpty() == true ? use.EntityId : QStringLiteral("%1 (%2)").arg(use.EntityName, use.EntityId);
    return QStringLiteral("%1 · %2 · line %3").arg(entity, use.Field).arg(use.Line);
}
} // namespace

QList<ContentWorldUse> FindContentWorldUses(const QString& id, const ContentWorldFile& world, QStringView text)
{
    QList<ContentWorldUse> uses;
    if (id.isEmpty() == true)
    {
        return uses;
    }
    const QList<CodeJsonString> strings = FindCodeJsonStrings(text);
    QHash<QString, QString> values;
    for (const CodeJsonString& string : strings)
    {
        values.insert(string.Pointer, string.Value);
    }
    // Strings arrive in document order, so lines are counted once across the text.
    int32 line = 1;
    int32 lineStart = 0;
    int32 scanned = 0;
    for (const CodeJsonString& string : strings)
    {
        WorldReferenceKind kind = WorldReferenceKind::Mesh;
        if (string.Value != id || FindWorldCatalogReferenceKind(string.Pointer, string.Value, kind) == false)
        {
            continue;
        }
        for (; scanned < string.Start; ++scanned)
        {
            if (text.at(scanned) == u'\n')
            {
                ++line;
                lineStart = scanned + 1;
            }
        }
        ContentWorldUse use;
        use.World = world.Path;
        use.WorldName = world.Name;
        use.Pointer = string.Pointer;
        use.Offset = string.Start;
        use.Line = line;
        use.Column = string.Start - lineStart + 1;
        const QList<QStringView> segments = QStringView(string.Pointer).split(QLatin1Char('/'));
        if (string.Pointer.startsWith(ENTITIES_PREFIX) == true && segments.size() > ENTITY_POINTER_SEGMENTS)
        {
            const QString entity = ENTITIES_PREFIX.toString() + segments.at(ENTITY_POINTER_SEGMENTS - 1).toString();
            use.Field = DecodePointerSegments(segments.sliced(ENTITY_POINTER_SEGMENTS));
            // Version 1 Worlds key entities by `id`, version 2 by `uuid` (WorldDocument::GetEntityKey).
            use.EntityId = values.value(entity + QStringLiteral("/id"), values.value(entity + QStringLiteral("/uuid")));
            use.EntityName = values.value(entity + QStringLiteral("/name"));
        }
        else
        {
            use.Field = DecodePointerSegments(segments.sliced(1));
        }
        uses.append(use);
    }
    return uses;
}

const ContentWorldUse* FindSameContentWorldUseOrNull(const QList<ContentWorldUse>& uses, const ContentWorldUse& use)
{
    for (const ContentWorldUse& candidate : uses)
    {
        if (candidate.World != use.World || candidate.IsScript != use.IsScript)
        {
            continue;
        }
        if (use.IsScript == true)
        {
            if (candidate.Field == use.Field && candidate.Occurrence == use.Occurrence)
            {
                return &candidate;
            }
            continue;
        }
        // An entity's use follows the entity when entities are reordered; a World-level value
        // has only its pointer.
        const bool isSame = use.EntityId.isEmpty() == false
                                ? candidate.EntityId == use.EntityId && candidate.Field == use.Field
                                : candidate.EntityId.isEmpty() == true && candidate.Pointer == use.Pointer;
        if (isSame == true)
        {
            return &candidate;
        }
    }
    return nullptr;
}

ContentWorldUsagesWindow::ContentWorldUsagesWindow(QWidget* parentOrNull)
    : QWidget(parentOrNull), mSummary(new QLabel(this)), mStatus(new QLabel(this)),
      mShowAsset(new QPushButton(QStringLiteral("Show Asset"), this)),
      mFindAgain(new QPushButton(QStringLiteral("Find Again"), this)), mResults(new QTreeWidget(this))
{
    setObjectName(QStringLiteral("contentUsagesWindow"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    QHBoxLayout* header = new QHBoxLayout;
    mSummary->setObjectName(QStringLiteral("contentUsagesSummary"));
    mSummary->setText(QStringLiteral("Choose Find World users in the Content browser, or Used By on a World "
                                     "reference, to list the Worlds that use an asset here."));
    mSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mSummary->setWordWrap(true);
    header->addWidget(mSummary, 1);
    mShowAsset->setObjectName(QStringLiteral("contentUsagesShowAsset"));
    mShowAsset->setToolTip(QStringLiteral("Select the asset in the Content browser."));
    mShowAsset->setEnabled(false);
    header->addWidget(mShowAsset);
    mFindAgain->setObjectName(QStringLiteral("contentUsagesFindAgain"));
    mFindAgain->setToolTip(QStringLiteral("List the current uses of the same asset again."));
    mFindAgain->setEnabled(false);
    header->addWidget(mFindAgain);
    layout->addLayout(header);
    mStatus->setObjectName(QStringLiteral("contentUsagesStatus"));
    mStatus->setWordWrap(true);
    mStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mStatus->hide();
    layout->addWidget(mStatus);
    mResults->setObjectName(QStringLiteral("contentUsagesResults"));
    mResults->setHeaderHidden(true);
    mResults->setRootIsDecorated(true);
    mResults->setUniformRowHeights(true);
    mResults->setAccessibleName(QStringLiteral("Worlds that use the asset"));
    layout->addWidget(mResults, 1);
    connect(mShowAsset, &QPushButton::clicked, this, [this]() { static_cast<void>(ShowAsset()); });
    connect(mFindAgain, &QPushButton::clicked, this, [this]() { static_cast<void>(FindAgain()); });
    connect(mResults, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item, int32) { activateItem(item); });
}

void ContentWorldUsagesWindow::Show(ContentWorldUsageHost& inoutHost,
                                    QObject& inoutHostLifetime,
                                    const ContentWorldUsages& usages)
{
    mHostOrNull = &inoutHost;
    mHostLifetime = &inoutHostLifetime;
    showUsages(usages);
    Q_EMIT ResultsShown();
}

void ContentWorldUsagesWindow::showUsages(const ContentWorldUsages& usages)
{
    mUsages = usages;
    mStatus->clear();
    mStatus->hide();
    mResults->clear();
    QTreeWidgetItem* groupOrNull = nullptr;
    QString group;
    qsizetype worlds = 0;
    qsizetype scripts = 0;
    for (qsizetype index = 0; index < usages.Uses.size(); ++index)
    {
        const ContentWorldUse& use = usages.Uses.at(index);
        if (groupOrNull == nullptr || use.World != group)
        {
            group = use.World;
            groupOrNull = new QTreeWidgetItem(mResults, {use.WorldName});
            groupOrNull->setData(0, RESULT_ROLE, NO_RESULT);
            groupOrNull->setToolTip(0, use.World);
            groupOrNull->setExpanded(true);
            if (use.IsScript == true)
            {
                ++scripts;
            }
            else
            {
                ++worlds;
            }
        }
        QTreeWidgetItem* row = new QTreeWidgetItem(groupOrNull, {DescribeUse(use)});
        row->setData(0, RESULT_ROLE, static_cast<int32>(index));
        const QString actionHint = use.IsScript == true
                                       ? QStringLiteral("Activate to open the script in Scripts at this literal.")
                                       : QStringLiteral("Activate to open the World as text at this value.");
        row->setToolTip(0,
                        QStringLiteral("%1 at line %2, column %3\n%4")
                            .arg(use.IsScript == true ? use.Field : use.Pointer)
                            .arg(use.Line)
                            .arg(use.Column)
                            .arg(actionHint));
    }
    const QString searchedWorlds =
        DescribeCount(usages.WorldCount, QStringLiteral("project World"), QStringLiteral("project Worlds"));
    const QString searchedScripts =
        DescribeCount(usages.ScriptCount, QStringLiteral("project script"), QStringLiteral("project scripts"));
    if (usages.IsEntity == true)
    {
        if (usages.Uses.isEmpty() == true)
        {
            mSummary->setText(
                QStringLiteral("No script names %1 (%2 searched).").arg(usages.Description, searchedScripts));
        }
        else
        {
            mSummary->setText(QStringLiteral("%1 of %2 in %3 of %4")
                                  .arg(DescribeCount(usages.Uses.size(), QStringLiteral("use"), QStringLiteral("uses")),
                                       usages.Description,
                                       DescribeCount(scripts, QStringLiteral("script"), QStringLiteral("scripts")),
                                       searchedScripts));
        }
    }
    else if (usages.ScriptCount > 0)
    {
        if (usages.Uses.isEmpty() == true)
        {
            mSummary->setText(QStringLiteral("No World or script uses %1 (%2 and %3 searched).")
                                  .arg(usages.Description, searchedWorlds, searchedScripts));
        }
        else
        {
            mSummary->setText(QStringLiteral("%1 of %2 in %3 and %4 (%5 and %6 searched)")
                                  .arg(DescribeCount(usages.Uses.size(), QStringLiteral("use"), QStringLiteral("uses")),
                                       usages.Description,
                                       DescribeCount(worlds, QStringLiteral("World"), QStringLiteral("Worlds")),
                                       DescribeCount(scripts, QStringLiteral("script"), QStringLiteral("scripts")),
                                       searchedWorlds,
                                       searchedScripts));
        }
    }
    else if (usages.Uses.isEmpty() == true)
    {
        mSummary->setText(QStringLiteral("No World uses %1 (%2 searched).").arg(usages.Description, searchedWorlds));
    }
    else
    {
        mSummary->setText(QStringLiteral("%1 of %2 in %3 of %4")
                              .arg(DescribeCount(usages.Uses.size(), QStringLiteral("use"), QStringLiteral("uses")),
                                   usages.Description,
                                   DescribeCount(worlds, QStringLiteral("World"), QStringLiteral("Worlds")),
                                   searchedWorlds));
    }
    mShowAsset->setText(usages.IsEntity == true ? QStringLiteral("Show Entity") : QStringLiteral("Show Asset"));
    mShowAsset->setToolTip(usages.IsEntity == true ? QStringLiteral("Open the entity in its World.")
                                                   : QStringLiteral("Select the asset in the Content browser."));
    mResults->setAccessibleName(usages.IsEntity == true ? QStringLiteral("Scripts that name the entity")
                                                        : QStringLiteral("Worlds and scripts that use the asset"));
    const bool isAvailable = hasHost();
    mShowAsset->setEnabled(isAvailable);
    mFindAgain->setEnabled(isAvailable);
    QStringList messages = usages.Problems;
    if (usages.IsTruncated == true)
    {
        messages.prepend(QStringLiteral("Only the first %1 uses are listed. Open a World as text and search it for "
                                        "the rest.")
                             .arg(MAX_CONTENT_WORLD_USES));
    }
    if (messages.isEmpty() == false)
    {
        report(messages.join(QLatin1Char('\n')));
    }
    if (mResults->topLevelItemCount() > 0 && mResults->topLevelItem(0)->childCount() > 0)
    {
        mResults->setCurrentItem(mResults->topLevelItem(0)->child(0));
    }
}

bool ContentWorldUsagesWindow::ActivateResult(int32 index)
{
    if (index < 0 || index >= GetResultCount())
    {
        return false;
    }
    if (hasHost() == false)
    {
        report(QStringLiteral("The project of this result has closed. Open it and run Used By again."));
        return false;
    }
    QString message;
    if (mHostOrNull->OpenContentWorldUse(mUsages.Id, mUsages.Uses.at(index), message) == false)
    {
        report(message);
        return false;
    }
    mStatus->clear();
    mStatus->hide();
    return true;
}

bool ContentWorldUsagesWindow::ShowAsset()
{
    if (hasHost() == false)
    {
        report(QStringLiteral("The project of this result has closed. Open it and run Used By again."));
        return false;
    }
    QString message;
    if (mHostOrNull->ShowContentAsset(mUsages.Id, message) == false)
    {
        report(message);
        return false;
    }
    mStatus->clear();
    mStatus->hide();
    return true;
}

bool ContentWorldUsagesWindow::FindAgain()
{
    if (hasHost() == false)
    {
        report(QStringLiteral("The project of this result has closed. Open it and run Used By again."));
        return false;
    }
    showUsages(mHostOrNull->FindContentWorldUsages(mUsages.Id));
    return true;
}

QString ContentWorldUsagesWindow::GetSummary() const
{
    return mSummary->text();
}

QString ContentWorldUsagesWindow::GetStatus() const
{
    return mStatus->text();
}

void ContentWorldUsagesWindow::report(const QString& message)
{
    mStatus->setText(message);
    mStatus->show();
}

void ContentWorldUsagesWindow::activateItem(const QTreeWidgetItem* itemOrNull)
{
    const int32 index = itemOrNull == nullptr ? NO_RESULT : itemOrNull->data(0, RESULT_ROLE).toInt();
    if (index != NO_RESULT)
    {
        static_cast<void>(ActivateResult(index));
    }
}

bool ContentWorldUsagesWindow::hasHost() const
{
    return mHostOrNull != nullptr && mHostLifetime.isNull() == false;
}
} // namespace ludus::editor
