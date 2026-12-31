#include "internal/project_explorer.h"
#include "design_tokens.h"
#include "internal/editor_icons.h"
#include "internal/item_selection.h"
#include "internal/path_text.h"
#include "internal/project_files.h"

#include <QAbstractItemView>
#include <QAction>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHash>
#include <QItemSelectionModel>
#include <QKeySequence>
#include <QLabel>
#include <QLatin1StringView>
#include <QLineEdit>
#include <QList>
#include <QMenu>
#include <QPoint>
#include <QScrollBar>
#include <QSet>
#include <QSize>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>
#include <QVariant>

#include <algorithm>
#include <utility>

namespace ludus::editor
{
namespace
{
constexpr foundation::int32 KIND_ROLE = Qt::UserRole;
constexpr foundation::int32 PATH_ROLE = Qt::UserRole + 1;
/// The file's path relative to the project root, as the search matches and the tooltip shows it.
constexpr foundation::int32 RELATIVE_PATH_ROLE = Qt::UserRole + 2;
/// The short file-type name ("Slang", "manifest") that tells apart two rows that share a name and a folder.
constexpr foundation::int32 FILE_TYPE_ROLE = Qt::UserRole + 3;
/// Valid only while search temporarily expands a graph directory.
constexpr foundation::int32 EXPANDED_BEFORE_SEARCH_ROLE = Qt::UserRole + 4;
/// Side of the icon-only Add and Refresh buttons beside the search field, in pixels.
constexpr int TOP_ROW_BUTTON_PIXELS = design::SPACING_EXTRA_LARGE;
/// Side of the icons on those buttons, in pixels.
constexpr int TOP_ROW_ICON_PIXELS = design::SPACING_LARGE;
constexpr QLatin1StringView WORLD_SUFFIX{".world.json"};
constexpr QLatin1StringView RENDER_GRAPH_SUFFIX{".lurender.json"};
constexpr QLatin1StringView SHADER_MANIFEST_SUFFIX{".lushader.json"};
constexpr QLatin1StringView SHADER_SOURCE_SUFFIX{".slang"};
constexpr QLatin1StringView LUAU_SCRIPT_SUFFIX{".luau"};
constexpr QLatin1StringView LUA_SCRIPT_SUFFIX{".lua"};
constexpr QLatin1StringView SEQUENCE_SUFFIX{".luseq.json"};

/// A file suffix every explorer row leaves out, and the type name that replaces it where two rows need telling
/// apart.
struct KnownSuffix final
{
    QLatin1StringView Suffix;
    QLatin1StringView TypeName;
};

/// Every document suffix the explorer lists. Rows show only the name: the group and the icon already say what kind
/// of file a row is, and the tooltip keeps the whole file name.
constexpr KnownSuffix KNOWN_SUFFIXES[]{
    { .Suffix = WORLD_SUFFIX, .TypeName = QLatin1StringView("World") },
    { .Suffix = RENDER_GRAPH_SUFFIX, .TypeName = QLatin1StringView("render graph") },
    { .Suffix = SHADER_MANIFEST_SUFFIX, .TypeName = QLatin1StringView("manifest") },
    { .Suffix = SHADER_SOURCE_SUFFIX, .TypeName = QLatin1StringView("Slang") },
    { .Suffix = SEQUENCE_SUFFIX, .TypeName = QLatin1StringView("sequence") },
    { .Suffix = LUAU_SCRIPT_SUFFIX, .TypeName = QLatin1StringView("Luau") },
    { .Suffix = LUA_SCRIPT_SUFFIX, .TypeName = QLatin1StringView("Lua") },
};

/// What identifies a row across a rescan: a file's or graph folder's relative path, or a category's label, which has
/// no path. The project root has neither, so a project named like a category stays distinct from it. A file's label
/// is left out because it can gain a folder or type name when another file appears.
struct RowIdentity final
{
    QString RelativePath;
    QString CategoryLabel;

    [[nodiscard]] bool operator==(const RowIdentity& other) const = default;
};

[[nodiscard]] RowIdentity GetRowIdentity(const QTreeWidgetItem& item)
{
    if (item.parent() == nullptr)
    {
        return {};
    }
    const QString path = item.data(0, RELATIVE_PATH_ROLE).toString();
    return { .RelativePath = path, .CategoryLabel = path.isEmpty() == true ? item.text(0) : QString() };
}

[[nodiscard]] QTreeWidgetItem* FindRow(QTreeWidget& inoutTree, const RowIdentity& identity)
{
    for (QTreeWidgetItemIterator iterator(&inoutTree); *iterator != nullptr; ++iterator)
    {
        if (GetRowIdentity(**iterator) == identity)
        {
            return *iterator;
        }
    }
    return nullptr;
}

/// Where the user is in the tree. Rows are remembered by identity, not by pixel offset, so files that appear or
/// disappear above the visible rows do not move them.
struct TreePlace final
{
    /// The rows in view, top first. The first one that survives the rescan returns to the top.
    QList<RowIdentity> VisibleRows;
    /// Meaningful only when HasCurrentRow is true.
    RowIdentity CurrentRow;
    bool HasCurrentRow = false;
    int HorizontalOffset = 0;
};

[[nodiscard]] TreePlace CapturePlace(const QTreeWidget& tree)
{
    TreePlace place;
    place.HorizontalOffset = tree.horizontalScrollBar()->value();
    if (tree.currentItem() != nullptr)
    {
        place.CurrentRow = GetRowIdentity(*tree.currentItem());
        place.HasCurrentRow = true;
    }
    const int bottom = tree.viewport()->height();
    for (const QTreeWidgetItem* rowOrNull = tree.itemAt(QPoint(0, 0));
         rowOrNull != nullptr && tree.visualItemRect(rowOrNull).top() < bottom;
         rowOrNull = tree.itemBelow(rowOrNull))
    {
        place.VisibleRows.append(GetRowIdentity(*rowOrNull));
    }
    return place;
}

void RestorePlace(QTreeWidget& inoutTree, const TreePlace& place)
{
    // Automatic scrolling would bring the current row into view, expanding a category the user collapsed.
    const bool hasAutoScroll = inoutTree.hasAutoScroll();
    inoutTree.setAutoScroll(false);
    if (place.HasCurrentRow == true)
    {
        QTreeWidgetItem* currentOrNull = FindRow(inoutTree, place.CurrentRow);
        if (currentOrNull != nullptr)
        {
            inoutTree.setCurrentItem(currentOrNull, 0, QItemSelectionModel::NoUpdate);
        }
    }
    if (place.VisibleRows.isEmpty() == true)
    {
        // Nothing was listed before, as after a project change, so the previous project's offset means nothing here.
        inoutTree.scrollToTop();
    }
    for (const RowIdentity& row : place.VisibleRows)
    {
        const QTreeWidgetItem* topOrNull = FindRow(inoutTree, row);
        if (topOrNull != nullptr)
        {
            inoutTree.scrollToItem(topOrNull, QAbstractItemView::PositionAtTop);
            inoutTree.horizontalScrollBar()->setValue(place.HorizontalOffset);
            break;
        }
    }
    inoutTree.setAutoScroll(hasAutoScroll);
}

[[nodiscard]] EditorIcon GetKindIcon(ProjectItemKind kind)
{
    switch (kind)
    {
        case ProjectItemKind::Folder:
            return EditorIcon::Folder;
        case ProjectItemKind::ProjectSettings:
            return EditorIcon::ProjectSettings;
        case ProjectItemKind::World:
            return EditorIcon::World;
        case ProjectItemKind::RenderGraph:
            return EditorIcon::RenderGraph;
        case ProjectItemKind::Shader:
        case ProjectItemKind::Scripts:
            return EditorIcon::Code;
        case ProjectItemKind::Sequence:
            return EditorIcon::Content;
        case ProjectItemKind::Audio:
            return EditorIcon::Audio;
        case ProjectItemKind::Content:
            return EditorIcon::Content;
        case ProjectItemKind::Configuration:
            break;
    }
    return EditorIcon::Configuration;
}

/// Folders that hold generated output, dependencies or tool state rather than authored documents.
[[nodiscard]] bool IsSkippedFolder(const QString& name)
{
    return name.startsWith(QLatin1Char('.')) == true || name == QLatin1StringView("out") ||
           name == QLatin1StringView("build") || name == QLatin1StringView("node_modules");
}

struct PendingFolder final
{
    QString Path;
    foundation::int32 Depth;
};

/// What a file's group and icon already say about it, so its row can leave it out.
[[nodiscard]] KnownSuffix GetKnownSuffix(const QString& fileName)
{
    for (const KnownSuffix& known : KNOWN_SUFFIXES)
    {
        if (fileName.endsWith(known.Suffix, Qt::CaseInsensitive) == true)
        {
            return known;
        }
    }
    return {};
}

/// The folder a relative path sits in, or empty for the project folder itself.
[[nodiscard]] QString GetRelativeFolder(const QString& relativePath)
{
    const QString folder = QFileInfo(relativePath).path();
    return folder == QLatin1StringView(".") ? QString() : folder;
}

/// File and directory rows share the same search, refresh and tooltip identity.
void SetPathDetails(QTreeWidgetItem& inoutItem, const QString& relativePath, QLatin1StringView type)
{
    const QString displayPath = QDir::toNativeSeparators(relativePath);
    inoutItem.setData(0, RELATIVE_PATH_ROLE, relativePath);
    inoutItem.setData(0, FILE_TYPE_ROLE, QString(type));
    inoutItem.setToolTip(0, displayPath);
    inoutItem.setData(0, Qt::AccessibleDescriptionRole, displayPath);
}

/// Only graph directories have a relative path and no document path. Never treat a folder as a file.
[[nodiscard]] bool IsGraphFolder(const QTreeWidgetItem& item)
{
    return item.data(0, KIND_ROLE).toInt() == static_cast<foundation::int32>(ProjectItemKind::Folder) &&
           item.data(0, RELATIVE_PATH_ROLE).isValid() == true;
}

[[nodiscard]] bool IsNormallyExpanded(const QTreeWidgetItem& item)
{
    const QVariant beforeSearch = item.data(0, EXPANDED_BEFORE_SEARCH_ROLE);
    return beforeSearch.isValid() == true ? beforeSearch.toBool() : item.isExpanded();
}

/// Order group's rows by their shown name, so rows that share a name sit together; rows with equal names keep
/// their scan order.
void SortRowsByName(QTreeWidgetItem& inoutGroup)
{
    QList<QTreeWidgetItem*> rows = inoutGroup.takeChildren();
    std::stable_sort(rows.begin(), rows.end(), [](const QTreeWidgetItem* left, const QTreeWidgetItem* right) {
        return QString::compare(left->text(0), right->text(0), Qt::CaseInsensitive) < 0;
    });
    inoutGroup.addChildren(rows);
}

/// Give every row of group whose name another row shares the folder that tells them apart: the folder's own name
/// when that is enough, else its whole path from the project folder. Rows in the same folder ("sky.slang" beside
/// "sky.lushader.json") are told apart by their file type instead.
void QualifySharedNames(QTreeWidgetItem& inoutGroup)
{
    QHash<QString, QList<QTreeWidgetItem*>> rowsByName;
    for (foundation::int32 index = 0; index < inoutGroup.childCount(); ++index)
    {
        QTreeWidgetItem* row = inoutGroup.child(index);
        rowsByName[row->text(0).toCaseFolded()].append(row);
    }
    for (const QList<QTreeWidgetItem*>& rows : std::as_const(rowsByName))
    {
        if (rows.size() < 2)
        {
            continue;
        }
        QStringList folderNames;
        for (const QTreeWidgetItem* row : rows)
        {
            folderNames.append(QFileInfo(GetRelativeFolder(row->data(0, RELATIVE_PATH_ROLE).toString())).fileName());
        }
        const bool isFolderNameEnough = QSet<QString>(folderNames.cbegin(), folderNames.cend()).size() == rows.size();
        QStringList qualifiers;
        for (qsizetype index = 0; index < rows.size(); ++index)
        {
            const QString folder = GetRelativeFolder(rows.at(index)->data(0, RELATIVE_PATH_ROLE).toString());
            qualifiers.append(folder.isEmpty() == true     ? QStringLiteral("project folder")
                              : isFolderNameEnough == true ? folderNames.at(index)
                                                           : QDir::toNativeSeparators(folder));
        }
        const QSet<QString> distinctFolders(qualifiers.cbegin(), qualifiers.cend());
        const bool isFolderEnough = distinctFolders.size() == rows.size();
        const bool isOneFolder = distinctFolders.size() == 1;
        for (qsizetype index = 0; index < rows.size(); ++index)
        {
            QString qualifier = qualifiers.at(index);
            if (isFolderEnough == false)
            {
                const QString type = rows.at(index)->data(0, FILE_TYPE_ROLE).toString();
                qualifier = isOneFolder == true ? type : qualifier + QStringLiteral(", ") + type;
            }
            rows.at(index)->setData(0, DOCUMENT_QUALIFIER_ROLE, qualifier);
        }
    }
}
} // namespace

ProjectExplorer::ProjectExplorer(QWidget* parentOrNull)
    : QWidget(parentOrNull), mFilter(new QLineEdit(this)), mTree(new QTreeWidget(this)), mStatus(new QLabel(this))
{
    setObjectName(QStringLiteral("projectExplorer"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(design::SPACING_EXTRA_SMALL,
                               design::SPACING_EXTRA_SMALL,
                               design::SPACING_EXTRA_SMALL,
                               design::SPACING_EXTRA_SMALL);
    QHBoxLayout* top = new QHBoxLayout;
    mFilter->setObjectName(QStringLiteral("projectExplorerFilter"));
    // The dock title already names what is searched.
    mFilter->setPlaceholderText(QStringLiteral("Search"));
    mFilter->setClearButtonEnabled(true);
    mFilter->setAccessibleName(QStringLiteral("Search Project Explorer"));
    QToolButton* refresh = new QToolButton(this);
    refresh->setObjectName(QStringLiteral("projectExplorerRefresh"));
    refresh->setText(QStringLiteral("Refresh"));
    refresh->setAccessibleName(QStringLiteral("Refresh"));
    refresh->setToolTip(QStringLiteral("Refresh: rescan the project folder."));
    refresh->setIcon(GetEditorIcon(EditorIcon::Refresh));
    top->addWidget(mFilter, 1);
    QToolButton* add = new QToolButton(this);
    add->setObjectName(QStringLiteral("projectExplorerAdd"));
    add->setText(QStringLiteral("Add"));
    add->setAccessibleName(QStringLiteral("Add project item"));
    add->setToolTip(QStringLiteral("Create or import project resources."));
    add->setIcon(GetEditorIcon(EditorIcon::Add));
    add->setPopupMode(QToolButton::InstantPopup);
    QMenu* addMenu = new QMenu(add);
    add->setMenu(addMenu);
    connect(addMenu, &QMenu::aboutToShow, this, [this, addMenu]() {
        addMenu->clear();
        populateAddMenu(addMenu, ProjectItemKind::Folder);
    });
    for (QToolButton* button : {add, refresh})
    {
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);
        button->setIconSize(QSize(TOP_ROW_ICON_PIXELS, TOP_ROW_ICON_PIXELS));
        button->setAutoRaise(true);
        button->setMinimumSize(TOP_ROW_BUTTON_PIXELS, TOP_ROW_BUTTON_PIXELS);
        top->addWidget(button);
    }
    top->setSpacing(design::SPACING_EXTRA_SMALL);
    layout->addLayout(top);
    mTree->setObjectName(QStringLiteral("projectExplorerTree"));
    mTree->setAccessibleName(QStringLiteral("Project documents"));
    mTree->setHeaderHidden(true);
    mTree->setItemDelegate(new PathItemDelegate(mTree));
    ConfigureItemSelection(*mTree);
    mTree->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(mTree, &QTreeWidget::customContextMenuRequested, this, &ProjectExplorer::showContextMenu);
    const auto addShortcut = [this](const QKeySequence& shortcut, ProjectItemAction action) {
        QAction* command = new QAction(mTree);
        command->setShortcut(shortcut);
        command->setShortcutContext(Qt::WidgetShortcut);
        mTree->addAction(command);
        connect(command, &QAction::triggered, this, [this, action]() { requestSelectedAction(action); });
    };
    addShortcut(QKeySequence(QStringLiteral("Ctrl+D")), ProjectItemAction::Duplicate);
    addShortcut(QKeySequence(Qt::Key_Delete), ProjectItemAction::Remove);
#if defined(Q_OS_MACOS)
    addShortcut(QKeySequence(Qt::Key_Backspace), ProjectItemAction::Remove);
#endif
    mTree->setUniformRowHeights(true);
    mTree->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    layout->addWidget(mTree, 1);
    mStatus->setObjectName(QStringLiteral("projectExplorerStatus"));
    // The status can quote the search text, which is never markup.
    mStatus->setTextFormat(Qt::PlainText);
    mStatus->setWordWrap(true);
    mStatus->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    mStatus->hide();
    layout->addWidget(mStatus);
    connect(refresh, &QToolButton::clicked, this, &ProjectExplorer::Refresh);
    connect(mFilter, &QLineEdit::textChanged, this, &ProjectExplorer::applyFilter);
    connect(mTree, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item) { activate(item); });
    Refresh();
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the root path and display name are distinct.
void ProjectExplorer::SetProject(const QString& root, const QString& name)
{
    // Canonical, so listed paths compare equal to the paths documents report.
    const QString canonical = root.isEmpty() == true ? QString() : QFileInfo(root).canonicalFilePath();
    const QString nextRoot = canonical.isEmpty() == true && root.isEmpty() == false ? QDir::cleanPath(root) : canonical;
    if (nextRoot != mRoot)
    {
        mTree->clear();
    }
    mRoot = nextRoot;
    mName = name;
    Refresh();
}

QTreeWidgetItem*
ProjectExplorer::addItem(QTreeWidgetItem* parentOrNull, const QString& text, ProjectItemKind kind, const QString& path)
{
    QTreeWidgetItem* item = parentOrNull != nullptr ? new QTreeWidgetItem(parentOrNull) : new QTreeWidgetItem(mTree);
    item->setText(0, text);
    item->setIcon(0, GetEditorIcon(GetKindIcon(kind)));
    item->setData(0, KIND_ROLE, static_cast<foundation::int32>(kind));
    item->setData(0, PATH_ROLE, path);
    item->setToolTip(0, path.isEmpty() == true ? text : QDir::toNativeSeparators(path));
    // Every row holds a name, not a path (documents leave out their folder, which the tooltip has), so every row
    // elides at its end and reads from its start, with a qualifier only where a shared name needs one.
    item->setData(0, DOCUMENT_QUALIFIER_ROLE, QString());
    return item;
}

void ProjectExplorer::Refresh()
{
    QSet<QString> selectedPaths;
    QSet<QString> expandedFolders;
    QStringList expandedCategories;
    const bool hasPreviousTree = mTree->topLevelItemCount() != 0;
    const TreePlace place = CapturePlace(*mTree);
    for (QTreeWidgetItemIterator iterator(mTree); *iterator != nullptr; ++iterator)
    {
        const QTreeWidgetItem* item = *iterator;
        const QString path = item->data(0, RELATIVE_PATH_ROLE).toString();
        if (item->isSelected() == true && path.isEmpty() == false)
        {
            selectedPaths.insert(path);
        }
        if (IsGraphFolder(*item) == true && IsNormallyExpanded(*item) == true)
        {
            expandedFolders.insert(path);
        }
        if (path.isEmpty() == true && item->isExpanded() == true)
        {
            expandedCategories.append(item->text(0));
        }
    }
    mTree->clear();
    mScanNotice.clear();
    if (mRoot.isEmpty() == false)
    {
        QTreeWidgetItem* project = addItem(nullptr, mName, ProjectItemKind::Folder, {});
        project->setToolTip(0, QDir::toNativeSeparators(mRoot));
        static_cast<void>(addItem(project, QStringLiteral("Project Settings"), ProjectItemKind::ProjectSettings, {}));
        QTreeWidgetItem* worlds = addItem(project, QStringLiteral("Worlds"), ProjectItemKind::World, {});
        QTreeWidgetItem* graphs = addItem(project, QStringLiteral("Render Graphs"), ProjectItemKind::RenderGraph, {});
        QTreeWidgetItem* shaders = addItem(project, QStringLiteral("Shaders"), ProjectItemKind::Shader, {});
        QTreeWidgetItem* scripts = addItem(project, QStringLiteral("Scripts"), ProjectItemKind::Scripts, {});
        QTreeWidgetItem* sequences = addItem(project, QStringLiteral("Sequences"), ProjectItemKind::Sequence, {});
        static_cast<void>(addItem(project, QStringLiteral("Audio"), ProjectItemKind::Audio, {}));
        static_cast<void>(addItem(project, QStringLiteral("Content"), ProjectItemKind::Content, {}));
        scan(
        {
            .Worlds = worlds,
            .RenderGraphs = graphs,
            .Shaders = shaders,
            .Scripts = scripts,
            .Sequences = sequences,
        });
        project->setExpanded(true);
        worlds->setExpanded(true);
        graphs->setExpanded(true);
    }
    else
    {
        mScanNotice = QStringLiteral("No project is open. Open or create a project to browse its documents.");
    }
    if (mRoot.isEmpty() == false)
    {
        static_cast<void>(addItem(nullptr, QStringLiteral("Configuration"), ProjectItemKind::Configuration, {}));
    }
    for (QTreeWidgetItemIterator iterator(mTree); *iterator != nullptr; ++iterator)
    {
        QTreeWidgetItem* item = *iterator;
        const QString path = item->data(0, RELATIVE_PATH_ROLE).toString();
        if (path.isEmpty() == true && hasPreviousTree == true)
        {
            item->setExpanded(expandedCategories.contains(item->text(0)));
        }
        if (IsGraphFolder(*item) == true)
        {
            item->setExpanded(expandedFolders.contains(path));
        }
        if (path.isEmpty() == false && selectedPaths.contains(path) == true)
        {
            item->setSelected(true);
        }
    }
    applyFilter();
    RestorePlace(*mTree, place);
}

void ProjectExplorer::scan(const ScanFolders& folders)
{
    const QDir root(mRoot);
    QList<PendingFolder> pending{{ .Path = mRoot, .Depth = 0 }};
    foundation::int32 files = 0;
    bool isTruncated = false;
    // Breadth-first, sorted per folder, so a truncated listing keeps shallow documents.
    while (pending.isEmpty() == false && isTruncated == false)
    {
        const PendingFolder folder = pending.takeFirst();
        QTreeWidgetItem* graphFolderOrNull = nullptr;
        const QFileInfoList entries =
            QDir(folder.Path)
                .entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks,
                               QDir::Name | QDir::DirsLast);
        for (const QFileInfo& entry : entries)
        {
            if (entry.isDir() == true)
            {
                if (folder.Depth + 1 < MAX_PROJECT_EXPLORER_DEPTH && IsSkippedFolder(entry.fileName()) == false)
                {
                    pending.append({ .Path = entry.filePath(), .Depth = folder.Depth + 1 });
                }
                continue;
            }
            const QString name = entry.fileName();
            QTreeWidgetItem* parentOrNull = nullptr;
            ProjectItemKind kind = ProjectItemKind::Folder;
            if (name.endsWith(WORLD_SUFFIX) == true)
            {
                parentOrNull = folders.Worlds;
                kind = ProjectItemKind::World;
            }
            else if (name.endsWith(RENDER_GRAPH_SUFFIX) == true)
            {
                parentOrNull = folders.RenderGraphs;
                kind = ProjectItemKind::RenderGraph;
            }
            else if (name.endsWith(SHADER_MANIFEST_SUFFIX) == true || name.endsWith(SHADER_SOURCE_SUFFIX) == true)
            {
                parentOrNull = folders.Shaders;
                kind = ProjectItemKind::Shader;
            }
            else if (name.endsWith(SEQUENCE_SUFFIX, Qt::CaseInsensitive) == true)
            {
                parentOrNull = folders.Sequences;
                kind = ProjectItemKind::Sequence;
            }
            else if (name.endsWith(LUAU_SCRIPT_SUFFIX) == true || name.endsWith(LUA_SCRIPT_SUFFIX) == true)
            {
                parentOrNull = folders.Scripts;
                kind = ProjectItemKind::Scripts;
            }
            if (parentOrNull == nullptr)
            {
                continue;
            }
            if (files == MAX_PROJECT_EXPLORER_FILES)
            {
                isTruncated = true;
                break;
            }
            ++files;
            // The group and the icon already say what kind of file it is, so every row shows only its name.
            const QString relativePath = root.relativeFilePath(entry.filePath());
            if (kind == ProjectItemKind::RenderGraph && folder.Depth > 0)
            {
                // Each scan iteration owns one directory. Create its row only for the first admitted graph.
                if (graphFolderOrNull == nullptr)
                {
                    const QString relativeFolder = GetRelativeFolder(relativePath);
                    graphFolderOrNull =
                        addItem(folders.RenderGraphs, QFileInfo(folder.Path).fileName(), ProjectItemKind::Folder, {});
                    SetPathDetails(*graphFolderOrNull, relativeFolder, QLatin1StringView("folder"));
                }
                parentOrNull = graphFolderOrNull;
            }
            const KnownSuffix known = GetKnownSuffix(name);
            QTreeWidgetItem* item =
                addItem(parentOrNull, RemoveKnownSuffix(name, QString(known.Suffix)), kind, entry.filePath());
            SetPathDetails(*item, relativePath, known.TypeName);
        }
        if (graphFolderOrNull != nullptr)
        {
            SortRowsByName(*graphFolderOrNull);
        }
    }
    for (QTreeWidgetItem* group :
         {folders.Worlds, folders.RenderGraphs, folders.Shaders, folders.Scripts, folders.Sequences})
    {
        SortRowsByName(*group);
        QualifySharedNames(*group);
    }
    if (isTruncated == true)
    {
        mScanNotice = QStringLiteral("Showing the first %1 project documents.").arg(MAX_PROJECT_EXPLORER_FILES);
    }
}

void ProjectExplorer::applyFilter()
{
    const QString filter = mFilter->text().trimmed();
    const bool isSearching = filter.isEmpty() == false;
    bool hasMatch = false;
    for (QTreeWidgetItemIterator iterator(mTree); *iterator != nullptr; ++iterator)
    {
        QTreeWidgetItem* item = *iterator;
        if (IsGraphFolder(*item) == true)
        {
            // Parents precede their files. A matching child reveals its directory below.
            if (isSearching == true && item->data(0, EXPANDED_BEFORE_SEARCH_ROLE).isValid() == false)
            {
                item->setData(0, EXPANDED_BEFORE_SEARCH_ROLE, item->isExpanded());
            }
            if (isSearching == false)
            {
                item->setExpanded(IsNormallyExpanded(*item));
                item->setData(0, EXPANDED_BEFORE_SEARCH_ROLE, QVariant());
            }
            item->setHidden(isSearching);
            continue;
        }
        if (item->data(0, PATH_ROLE).toString().isEmpty() == true)
        {
            continue;
        }
        const bool isMatch = item->text(0).contains(filter, Qt::CaseInsensitive) == true ||
                             item->data(0, RELATIVE_PATH_ROLE).toString().contains(filter, Qt::CaseInsensitive) == true;
        hasMatch = hasMatch == true || isMatch == true;
        item->setHidden(isSearching == true && isMatch == false);
        QTreeWidgetItem* parentOrNull = item->parent();
        if (isSearching == true && isMatch == true && parentOrNull != nullptr && IsGraphFolder(*parentOrNull) == true)
        {
            parentOrNull->setHidden(false);
            parentOrNull->setExpanded(true);
        }
    }
    // The category rows stay visible during a search, so without this an unmatched search reads as an empty project.
    QStringList status;
    if (isSearching == true && hasMatch == false && mRoot.isEmpty() == false)
    {
        status.append(
            QStringLiteral("No project documents match “%1”. Clear the search to show every document.").arg(filter));
    }
    if (mScanNotice.isEmpty() == false)
    {
        status.append(mScanNotice);
    }
    mStatus->setText(status.join(QLatin1Char('\n')));
    mStatus->setVisible(status.isEmpty() == false);
}

void ProjectExplorer::RevealCategory(ProjectItemKind kind)
{
    for (QTreeWidgetItemIterator iterator(mTree); *iterator != nullptr; ++iterator)
    {
        QTreeWidgetItem* item = *iterator;
        if (item->data(0, KIND_ROLE).toInt() == static_cast<foundation::int32>(kind) &&
            item->data(0, PATH_ROLE).toString().isEmpty() == true)
        {
            mFilter->clear();
            mTree->setCurrentItem(item);
            mTree->scrollToItem(item);
            item->setExpanded(true);
            mFilter->setFocus();
            return;
        }
    }
}

QStringList ProjectExplorer::GetFiles(ProjectItemKind kind) const
{
    QStringList files;
    for (QTreeWidgetItemIterator iterator(mTree); *iterator != nullptr; ++iterator)
    {
        const QTreeWidgetItem* item = *iterator;
        const QString path = item->data(0, PATH_ROLE).toString();
        if (path.isEmpty() == false && item->data(0, KIND_ROLE).toInt() == static_cast<foundation::int32>(kind))
        {
            files.append(path);
        }
    }
    return files;
}

bool ProjectExplorer::ActivateItem(ProjectItemKind kind, const QString& path)
{
    for (QTreeWidgetItemIterator iterator(mTree); *iterator != nullptr; ++iterator)
    {
        const QTreeWidgetItem* item = *iterator;
        if (item->data(0, KIND_ROLE).toInt() == static_cast<foundation::int32>(kind) &&
            item->data(0, PATH_ROLE).toString() == path)
        {
            activate(item);
            return true;
        }
    }
    return false;
}

void ProjectExplorer::activate(const QTreeWidgetItem* item)
{
    const ProjectItemKind kind = static_cast<ProjectItemKind>(item->data(0, KIND_ROLE).toInt());
    if (kind != ProjectItemKind::Folder && (item->data(0, PATH_ROLE).toString().isEmpty() == false ||
                                            (kind != ProjectItemKind::World && kind != ProjectItemKind::RenderGraph &&
                                             kind != ProjectItemKind::Shader && kind != ProjectItemKind::Sequence)))
    {
        Q_EMIT OpenRequested(kind, item->data(0, PATH_ROLE).toString());
    }
}
void ProjectExplorer::populateAddMenu(QMenu* menu, ProjectItemKind kind)
{
    const auto add =
        [this, menu](const QString& text, ProjectItemAction action, const QString& name, ProjectItemKind target) {
            QAction* command = menu->addAction(text);
            command->setObjectName(name);
            command->setEnabled(mRoot.isEmpty() == false);
            const QString root = mRoot;
            connect(command, &QAction::triggered, this, [this, action, target, root]() {
                if (root == mRoot && root.isEmpty() == false)
                {
                    Q_EMIT ActionRequested(action, target, {});
                }
            });
        };
    if (kind == ProjectItemKind::Folder || kind == ProjectItemKind::World)
    {
        add(QStringLiteral("New World..."),
            ProjectItemAction::Create,
            QStringLiteral("projectExplorerNewWorld"),
            ProjectItemKind::World);
    }
    if (kind == ProjectItemKind::Folder || kind == ProjectItemKind::RenderGraph)
    {
        add(QStringLiteral("New Render Graph..."),
            ProjectItemAction::Create,
            QStringLiteral("projectExplorerNewRenderGraph"),
            ProjectItemKind::RenderGraph);
    }
    if (kind == ProjectItemKind::Folder || kind == ProjectItemKind::Shader)
    {
        add(QStringLiteral("New Shader..."),
            ProjectItemAction::Create,
            QStringLiteral("projectExplorerNewShader"),
            ProjectItemKind::Shader);
    }
    if (kind == ProjectItemKind::Folder || kind == ProjectItemKind::Scripts)
    {
        add(QStringLiteral("New Script..."),
            ProjectItemAction::Create,
            QStringLiteral("projectExplorerNewScript"),
            ProjectItemKind::Scripts);
    }
    if (kind == ProjectItemKind::Folder || kind == ProjectItemKind::Sequence)
    {
        add(QStringLiteral("New Sequence"),
            ProjectItemAction::Create,
            QStringLiteral("projectExplorerNewSequence"),
            ProjectItemKind::Sequence);
    }
    if (kind == ProjectItemKind::Folder || kind == ProjectItemKind::Audio)
    {
        add(QStringLiteral("New Sound..."),
            ProjectItemAction::CreateSound,
            QStringLiteral("projectExplorerNewSound"),
            ProjectItemKind::Audio);
        add(QStringLiteral("New Music..."),
            ProjectItemAction::CreateMusic,
            QStringLiteral("projectExplorerNewMusic"),
            ProjectItemKind::Audio);
        add(QStringLiteral("Import Audio..."),
            ProjectItemAction::AddExisting,
            QStringLiteral("projectExplorerImportAudio"),
            ProjectItemKind::Audio);
    }
    if (kind == ProjectItemKind::Folder || kind == ProjectItemKind::Content)
    {
        add(QStringLiteral("Import Content..."),
            ProjectItemAction::AddExisting,
            QStringLiteral("projectExplorerImportContent"),
            ProjectItemKind::Content);
    }
    if (kind == ProjectItemKind::World || kind == ProjectItemKind::RenderGraph || kind == ProjectItemKind::Shader ||
        kind == ProjectItemKind::Scripts || kind == ProjectItemKind::Sequence)
    {
        add(QStringLiteral("Add Existing File..."),
            ProjectItemAction::AddExisting,
            QStringLiteral("projectExplorerAddExisting"),
            kind);
    }
}

void ProjectExplorer::showContextMenu(const QPoint& position)
{
    QTreeWidgetItem* itemOrNull = mTree->itemAt(position);
    if (itemOrNull != nullptr && itemOrNull->isSelected() == false)
    {
        mTree->clearSelection();
        mTree->setCurrentItem(itemOrNull);
    }
    const ProjectItemKind kind = itemOrNull == nullptr
                                     ? ProjectItemKind::Folder
                                     : static_cast<ProjectItemKind>(itemOrNull->data(0, KIND_ROLE).toInt());
    const QString path = itemOrNull == nullptr ? QString() : itemOrNull->data(0, PATH_ROLE).toString();
    QMenu* menu = new QMenu(mTree);
    menu->setObjectName(QStringLiteral("projectExplorerContextMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    if (itemOrNull != nullptr && kind != ProjectItemKind::Folder &&
        (path.isEmpty() == false || kind == ProjectItemKind::ProjectSettings || kind == ProjectItemKind::Scripts ||
         kind == ProjectItemKind::Audio || kind == ProjectItemKind::Content || kind == ProjectItemKind::Configuration))
    {
        QAction* open = menu->addAction(QStringLiteral("Open"));
        open->setObjectName(QStringLiteral("projectExplorerOpen"));
        connect(open, &QAction::triggered, this, [this, kind, path]() { static_cast<void>(ActivateItem(kind, path)); });
        if ((kind == ProjectItemKind::World || kind == ProjectItemKind::Sequence) && path.isEmpty() == false)
        {
            QAction* openAsText = menu->addAction(QStringLiteral("Open as Text"));
            openAsText->setObjectName(QStringLiteral("projectExplorerOpenAsText"));
            openAsText->setToolTip(kind == ProjectItemKind::World
                                       ? QStringLiteral("Edit the World source with asset and entity references.")
                                       : QStringLiteral("Open the sequence source in a code tab."));
            connect(openAsText, &QAction::triggered, this, [this, path]() { Q_EMIT OpenAsTextRequested(path); });
        }
        menu->addSeparator();
    }
    QString graphForFolderRemoval;
    if (itemOrNull != nullptr && IsGraphFolder(*itemOrNull) == true)
    {
        // Use a direct child so the existing package command revalidates the graph and its owning folder.
        if (mTree->selectedItems().size() == 1 && itemOrNull->childCount() > 0)
        {
            graphForFolderRemoval = itemOrNull->child(0)->data(0, PATH_ROLE).toString();
        }
    }
    else
    {
        populateAddMenu(menu, kind);
    }
    if (path.isEmpty() == false)
    {
        menu->addSeparator();
        const auto addFileAction =
            [this, menu, kind, path](const QString& text, ProjectItemAction action, const QString& name) {
                QAction* command = menu->addAction(text);
                command->setObjectName(name);
                command->setEnabled(mTree->selectedItems().size() == 1);
                const QString root = mRoot;
                connect(command, &QAction::triggered, this, [this, action, kind, path, root]() {
                    if (root == mRoot)
                    {
                        Q_EMIT ActionRequested(action, kind, path);
                    }
                });
            };
        addFileAction(QStringLiteral("Duplicate..."),
                      ProjectItemAction::Duplicate,
                      QStringLiteral("projectExplorerDuplicate"));
        if (kind == ProjectItemKind::Shader)
        {
            addFileAction(QStringLiteral("Rename or Move..."),
                          ProjectItemAction::RenameOrMove,
                          QStringLiteral("projectExplorerRenameOrMove"));
        }
        const QStringList removalPaths = getRemovalPaths(kind);
        QAction* remove = menu->addAction(QStringLiteral("Remove..."));
        remove->setObjectName(QStringLiteral("projectExplorerRemove"));
        remove->setEnabled(removalPaths.isEmpty() == false);
        const QString root = mRoot;
        connect(remove, &QAction::triggered, this, [this, kind, removalPaths, root]() {
            if (root == mRoot)
            {
                Q_EMIT RemoveRequested(kind, removalPaths);
            }
        });
        if (kind == ProjectItemKind::RenderGraph && removalPaths.size() == 1)
        {
            graphForFolderRemoval = path;
        }
    }
    if (graphForFolderRemoval.isEmpty() == false &&
        ProjectFiles::GetRenderGraphFolder(mRoot, graphForFolderRemoval).isEmpty() == false)
    {
        QAction* removeFolder = menu->addAction(QStringLiteral("Remove Render Graph Folder..."));
        removeFolder->setObjectName(QStringLiteral("projectExplorerRemoveGraphFolder"));
        const QString root = mRoot;
        connect(removeFolder, &QAction::triggered, this, [this, root, graphForFolderRemoval]() {
            if (root == mRoot)
            {
                Q_EMIT RemoveRequested(ProjectItemKind::RenderGraph, {graphForFolderRemoval}, true);
            }
        });
    }
    menu->addSeparator();
    QAction* restore = menu->addAction(QStringLiteral("Restore Removed Files..."));
    restore->setObjectName(QStringLiteral("projectExplorerRestore"));
    restore->setEnabled(mRoot.isEmpty() == false);
    connect(restore, &QAction::triggered, this, [this, root = mRoot]() {
        if (root == mRoot)
        {
            Q_EMIT ActionRequested(ProjectItemAction::Restore, ProjectItemKind::Folder, {});
        }
    });
    connect(menu->addAction(QStringLiteral("Refresh")), &QAction::triggered, this, &ProjectExplorer::Refresh);
    menu->popup(mTree->viewport()->mapToGlobal(position));
}

void ProjectExplorer::requestSelectedAction(ProjectItemAction action)
{
    const QList<QTreeWidgetItem*> selection = mTree->selectedItems();
    if (selection.isEmpty() == true)
    {
        return;
    }
    const QTreeWidgetItem* item = selection.first();
    const ProjectItemKind kind = static_cast<ProjectItemKind>(item->data(0, KIND_ROLE).toInt());
    if (action == ProjectItemAction::Remove)
    {
        const QStringList paths = getRemovalPaths(kind);
        if (paths.isEmpty() == false)
        {
            Q_EMIT RemoveRequested(kind, paths);
        }
        return;
    }
    const QString path = item->data(0, PATH_ROLE).toString();
    if (selection.size() == 1 && path.isEmpty() == false)
    {
        Q_EMIT ActionRequested(action, kind, path);
    }
}

QStringList ProjectExplorer::getRemovalPaths(ProjectItemKind kind) const
{
    const QList<QTreeWidgetItem*> selection = mTree->selectedItems();
    if (selection.size() > 1 && kind != ProjectItemKind::RenderGraph)
    {
        return {};
    }
    QStringList paths;
    for (const QTreeWidgetItem* item : selection)
    {
        const QString path = item->data(0, PATH_ROLE).toString();
        if (path.isEmpty() == true || item->isHidden() == true ||
            static_cast<ProjectItemKind>(item->data(0, KIND_ROLE).toInt()) != kind)
        {
            return {};
        }
        paths.append(path);
    }
    paths.sort();
    return paths;
}
} // namespace ludus::editor
