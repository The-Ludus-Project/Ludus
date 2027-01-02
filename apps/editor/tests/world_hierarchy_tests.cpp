#include "design_tokens.h"
#include "internal/builtin_world.h"
#include "internal/editor_style.h"
#include "internal/theme_preferences.h"
#include "internal/world_document.h"
#include "internal/world_entity_search.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/types.h>
#include <ludus/platform/entropy.h>

#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QContextMenuEvent>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPalette>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QWidget>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;

/// Logical window sizes the hierarchy is checked and captured at.
struct WindowSize
{
    int32 Width;
    int32 Height;
};
constexpr WindowSize WINDOW_SIZES[] = {
    {1280, 720},
    {1440, 900},
    {1920, 1080},
    {2560, 1440},
};
/// Repeated "Prefix · descriptor" names like those of a hand-dressed trail World, with how many of each it has.
struct TrailName
{
    const char* Stem;
    int32 Count;
};
constexpr TrailName TRAIL_NAMES[] = {
    {"Shelf · timber blocker", 14},
    {"Stove · dark stone blocker", 12},
    {"Fork signs · orange decoration", 20},
    {"Companion · dark stone companion", 10},
    {"Refuge · timber support", 18},
    {"Bag · canvas bag", 8},
    {"Bench · weathered larch bench with a long descriptive name", 9},
    {"Cairn · grey stone marker", 15},
    {"Rope · hemp railing", 15},
};
/// Every entity a default World may author: the props above, the walkway, two lights, the Sun, the Moon, the
/// Atmosphere and the player.
constexpr int32 TRAIL_ENTITY_COUNT = 128;
/// The meshes among them: everything but the two directional lights, the two other lights, the Atmosphere and the
/// player.
constexpr int32 TRAIL_MESH_COUNT = TRAIL_ENTITY_COUNT - 6;
/// A synthetic World near the entity limit: imported objects, every tenth of which parents the next nine.
constexpr int32 LARGE_IMPORT_COUNT = 1000;
constexpr int32 LARGE_GROUP_SIZE = 10;
constexpr int32 UUID_SUFFIX_DIGITS = 12;
constexpr int32 DECIMAL_BASE = 10;

void Write(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

QByteArray Read(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

QString MakeObjectId(int32 index)
{
    return QStringLiteral("c0000000-0000-4000-8000-") +
           QStringLiteral("%1").arg(index, UUID_SUFFIX_DIGITS, DECIMAL_BASE, QLatin1Char('0'));
}

QJsonObject MakeImportedObject(int32 index, const QString& name, const QString& parent)
{
    const QString suffix = QStringLiteral("%1").arg(index, UUID_SUFFIX_DIGITS, DECIMAL_BASE, QLatin1Char('0'));
    return QJsonObject{
        {QStringLiteral("id"), MakeObjectId(index)},
        {QStringLiteral("name"), name},
        {QStringLiteral("parent"), parent},
        {QStringLiteral("mesh"), QStringLiteral("mesh/00000000-0000-4000-8000-") + suffix},
        {QStringLiteral("material"), QStringLiteral("material/00000000-0000-4000-8000-") + suffix},
        {QStringLiteral("transform"), QJsonArray{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}},
    };
}

QJsonObject MakeImportedLevel(const QJsonArray& objects)
{
    return QJsonObject{
        {QStringLiteral("version"), 1},
        {QStringLiteral("id"), QStringLiteral("a8517f65-8127-4bf4-99c2-e53b1a6d9700")},
        {QStringLiteral("name"), QStringLiteral("Trail")},
        {QStringLiteral("profile"), QStringLiteral("resident-reference-v1")},
        {QStringLiteral("imports"), QJsonArray{}},
        {QStringLiteral("camera"),
         QJsonObject{{QStringLiteral("eye"), QJsonArray{0, 0, 3}},
                     {QStringLiteral("target"), QJsonArray{0, 0, 0}},
                     {QStringLiteral("up"), QJsonArray{0, 1, 0}},
                     {QStringLiteral("fov"), 1.0}}},
        {QStringLiteral("objects"), objects},
    };
}

void CreateNamed(WorldDocument& inoutDocument, const QString& preset, const QString& name)
{
    QString id;
    QString error;
    INFO(preset.toStdString() << ": " << error.toStdString());
    REQUIRE(CreateWorldObject(inoutDocument, ludus::platform::GetSystemEntropySource(), preset, id, error) == true);
    if (name.isEmpty() == false)
    {
        REQUIRE(inoutDocument.RenameEntity(id, error, name) == true);
    }
}

/// A default World dressed like a hiking trail: lights, a player, an Atmosphere and many repeated props.
QByteArray MakeTrailWorld()
{
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument document;
    REQUIRE(document.LoadSchema(schema, error) == true);
    REQUIRE(document.New(error) == true);
    CreateNamed(document, QStringLiteral("Plane"), QStringLiteral("Long trail walkway"));
    CreateNamed(document, QStringLiteral("Directional Light"), QStringLiteral("Sun"));
    CreateNamed(document, QStringLiteral("Directional Light"), QStringLiteral("Moon"));
    CreateNamed(document, QStringLiteral("Atmosphere"), QString());
    CreateNamed(document, QStringLiteral("First Person Player"), QStringLiteral("Hiker"));
    CreateNamed(document, QStringLiteral("Point Light"), QStringLiteral("Refuge · lantern 1"));
    CreateNamed(document, QStringLiteral("Spot Light"), QStringLiteral("Refuge · reading lamp 1"));
    const QStringList presets = {QStringLiteral("Cube"), QStringLiteral("Sphere"), QStringLiteral("Cube")};
    int32 created = 0;
    for (const TrailName& name : TRAIL_NAMES)
    {
        for (int32 i = 0; i < name.Count; ++i)
        {
            CreateNamed(document,
                        presets.at(created % presets.size()),
                        QStringLiteral("%1 %2").arg(QString::fromUtf8(name.Stem)).arg(i + 1));
            ++created;
        }
    }
    REQUIRE(document.Draft().value(QStringLiteral("entities")).toArray().size() == TRAIL_ENTITY_COUNT);
    return document.Encode();
}

/// The live-edit project World with LARGE_IMPORT_COUNT imported objects in parent groups.
QByteArray MakeLargeWorld()
{
    WorldDocument document;
    QString error;
    REQUIRE(document.LoadSchema(
                Read(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/examples/live-edit-game/authoring/world.schema.json")),
                error) == true);
    REQUIRE(document.Load(
                Read(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/examples/live-edit-game/authoring/starter.world.json")),
                error) == true);
    QJsonArray objects;
    QString parent;
    for (int32 i = 0; i < LARGE_IMPORT_COUNT; ++i)
    {
        const bool isGroup = i % LARGE_GROUP_SIZE == 0;
        objects.append(MakeImportedObject(i,
                                          isGroup == true ? QStringLiteral("Forest block %1").arg(i / LARGE_GROUP_SIZE)
                                                          : QStringLiteral("Pine · tall pine %1").arg(i),
                                          isGroup == true ? QString() : parent));
        if (isGroup == true)
        {
            parent = MakeObjectId(i);
        }
    }
    REQUIRE(document.ImportScene(MakeImportedLevel(objects), error) == true);
    return document.Encode();
}

QTreeWidgetItem* FindRowOrNull(QTreeWidget& inoutTree, const QString& name)
{
    for (QTreeWidgetItemIterator iterator(&inoutTree); *iterator != nullptr; ++iterator)
    {
        if ((*iterator)->text(WORLD_ENTITY_NAME_COLUMN) == name)
        {
            return *iterator;
        }
    }
    return nullptr;
}

/// A World opened from bytes in a temporary project, shown as its own window.
struct OpenedWorld final
{
    QTemporaryDir Directory;
    WorldWorkspace Workspace;
    QTreeWidget* EntitiesOrNull = nullptr;
    QLineEdit* SearchOrNull = nullptr;
};

void OpenWorld(OpenedWorld& outWorld, const QByteArray& bytes, const QString& relativePath)
{
    REQUIRE(outWorld.Directory.isValid() == true);
    const QString root = QFileInfo(outWorld.Directory.path()).canonicalFilePath();
    const QString path = QDir(root).filePath(relativePath);
    if (relativePath.startsWith(QStringLiteral("authoring/")) == true)
    {
        Write(QDir(root).filePath(QStringLiteral("authoring/world.schema.json")),
              Read(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/examples/live-edit-game/authoring/world.schema.json")));
    }
    Write(path, bytes);
    outWorld.Workspace.SetProject(root, 1);
    REQUIRE(outWorld.Workspace.Open(path) == true);
    outWorld.EntitiesOrNull = outWorld.Workspace.findChild<QTreeWidget*>(QStringLiteral("worldEntities"));
    outWorld.SearchOrNull = outWorld.Workspace.findChild<QLineEdit*>(QStringLiteral("worldEntitySearch"));
    REQUIRE(outWorld.EntitiesOrNull != nullptr);
    REQUIRE(outWorld.SearchOrNull != nullptr);
}

void TriggerAction(QWidget& inoutOwner, const QString& name)
{
    QAction* actionOrNull = inoutOwner.findChild<QAction*>(name);
    REQUIRE(actionOrNull != nullptr);
    REQUIRE(actionOrNull->isEnabled() == true);
    actionOrNull->trigger();
    QApplication::processEvents();
}

int32 CountShownEntityRows(QTreeWidget& inoutTree)
{
    int32 count = 0;
    for (QTreeWidgetItemIterator iterator(&inoutTree); *iterator != nullptr; ++iterator)
    {
        if ((*iterator)->isHidden() == false &&
            (*iterator)->data(WORLD_ENTITY_NAME_COLUMN, WORLD_ENTITY_GROUP_ROLE).toString().isEmpty() == true)
        {
            ++count;
        }
    }
    return count;
}

QJsonObject MakeEntity(const QJsonObject& components)
{
    return QJsonObject{{QStringLiteral("name"), QStringLiteral("Entity")}, {QStringLiteral("components"), components}};
}

void Capture(const QString& captures, const QString& name, QWidget& inoutWidget)
{
    if (captures.isEmpty() == false)
    {
        QApplication::processEvents();
        REQUIRE(inoutWidget.grab().save(captures + name + QStringLiteral(".png")) == true);
    }
}

void CaptureHierarchy(const QString& captures, const QString& name, WorldWorkspace& inoutWorkspace)
{
    QWidget* hierarchyOrNull = inoutWorkspace.findChild<QWidget*>(QStringLiteral("worldHierarchy"));
    REQUIRE(hierarchyOrNull != nullptr);
    Capture(captures, name, *hierarchyOrNull);
}
} // namespace

TEST_CASE("World entity kinds, type filters, name prefixes and eye rules", "[editor][world][hierarchy]")
{
    const QJsonObject empty;
    CHECK(GetWorldEntityKind(MakeEntity({{QStringLiteral("transform"), empty}})) == WorldEntityKind::Empty);
    CHECK(GetWorldEntityKind(MakeEntity({{QStringLiteral("renderable"), empty}})) == WorldEntityKind::Mesh);
    CHECK(GetWorldEntityKind(MakeEntity({{QStringLiteral("terrain"), empty}})) == WorldEntityKind::Terrain);
    CHECK(GetWorldEntityKind(MakeEntity({{QStringLiteral("camera"), empty}})) == WorldEntityKind::Camera);
    CHECK(GetWorldEntityKind(MakeEntity({{QStringLiteral("firstPersonPlayer"), empty}})) == WorldEntityKind::Player);
    CHECK(GetWorldEntityKind(MakeEntity({{QStringLiteral("atmosphere"), empty}})) == WorldEntityKind::Atmosphere);
    CHECK(GetWorldEntityKind(MakeEntity({{QStringLiteral("luminaire"), empty}})) == WorldEntityKind::Light);
    CHECK(GetWorldEntityKind(MakeEntity(
              {{QStringLiteral("light"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("point")}}}})) ==
          WorldEntityKind::Light);
    CHECK(GetWorldEntityKind(MakeEntity(
              {{QStringLiteral("light"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("directional")}}}})) ==
          WorldEntityKind::Sun);

    CHECK(IsWorldEntityInFilter(WorldEntityFilter::Meshes, WorldEntityKind::SceneMesh, WorldEntityVisibility::Visible));
    CHECK(IsWorldEntityInFilter(WorldEntityFilter::Meshes,
                                WorldEntityKind::Sun,
                                WorldEntityVisibility::NotApplicable) == false);
    CHECK(IsWorldEntityInFilter(WorldEntityFilter::Lights, WorldEntityKind::Sun, WorldEntityVisibility::NotApplicable));
    CHECK(IsWorldEntityInFilter(WorldEntityFilter::CamerasAndPlayers,
                                WorldEntityKind::Player,
                                WorldEntityVisibility::NotApplicable));
    CHECK(IsWorldEntityInFilter(WorldEntityFilter::Environment,
                                WorldEntityKind::Atmosphere,
                                WorldEntityVisibility::NotApplicable));
    CHECK(
        IsWorldEntityInFilter(WorldEntityFilter::Hidden, WorldEntityKind::Mesh, WorldEntityVisibility::HiddenByParent));
    CHECK(IsWorldEntityInFilter(WorldEntityFilter::Hidden, WorldEntityKind::Mesh, WorldEntityVisibility::Visible) ==
          false);

    CHECK(GetWorldEntityNamePrefix(QStringLiteral("Shelf · timber blocker 1")) == QStringLiteral("Shelf"));
    CHECK(GetWorldEntityNamePrefix(QStringLiteral("Fork signs · orange · decoration")) == QStringLiteral("Fork signs"));
    CHECK(GetWorldEntityNamePrefix(QStringLiteral("Long trail walkway")).isEmpty() == true);
    CHECK(GetWorldEntityNamePrefix(QStringLiteral(" · unnamed")).isEmpty() == true);

    // A visible mesh shows its eye on hover or selection only; a hidden one always shows the closed eye.
    CHECK(ShouldShowWorldEntityVisibility(WorldEntityVisibility::Visible, false, false) == false);
    CHECK(ShouldShowWorldEntityVisibility(WorldEntityVisibility::Visible, true, false) == true);
    CHECK(ShouldShowWorldEntityVisibility(WorldEntityVisibility::Visible, false, true) == true);
    CHECK(ShouldShowWorldEntityVisibility(WorldEntityVisibility::Hidden, false, false) == true);
    CHECK(ShouldShowWorldEntityVisibility(WorldEntityVisibility::HiddenByParent, false, false) == true);
    CHECK(ShouldShowWorldEntityVisibility(WorldEntityVisibility::NotApplicable, true, true) == false);

    for (const bool isDark : {true, false})
    {
        const QPalette palette = MakeEditorPalette(QApplication::palette(), isDark, false);
        const QColor inactive = GetInactiveSelectionColour(palette, false);
        CHECK(inactive != palette.color(QPalette::Active, QPalette::Highlight));
        CHECK(inactive != palette.color(QPalette::Active, QPalette::Base));
        CHECK(GetInactiveSelectionColour(palette, true) == palette.color(QPalette::Active, QPalette::Highlight));
    }
}

TEST_CASE("The World hierarchy reads at every window size with a dressed trail World",
          "[editor][world][hierarchy][layout]")
{
    const QString captures = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    OpenedWorld world;
    OpenWorld(world, MakeTrailWorld(), QStringLiteral("trail.world.json"));
    WorldWorkspace& workspace = world.Workspace;
    QTreeWidget& entities = *world.EntitiesOrNull;
    const QByteArray authored = workspace.Document().Encode();
    WorldEntityTree* treeOrNull = qobject_cast<WorldEntityTree*>(&entities);
    REQUIRE(treeOrNull != nullptr);
    // A flat World spends no indent on disclosure arrows, and every row has the same compact height.
    CHECK(entities.rootIsDecorated() == false);
    CHECK(entities.uniformRowHeights() == true);
    CHECK(treeOrNull->GetRowHeight() >= entities.iconSize().height() + design::SPACING_EXTRA_SMALL);
    CHECK(entities.sizeHintForRow(0) == treeOrNull->GetRowHeight());
    // Kinds read from the icons: the Sun, the player and the lights do not share the meshes' icon.
    QTreeWidgetItem* bagOrNull = FindRowOrNull(entities, QStringLiteral("Bag · canvas bag 1"));
    REQUIRE(bagOrNull != nullptr);
    const qint64 meshIcon = bagOrNull->icon(WORLD_ENTITY_NAME_COLUMN).cacheKey();
    for (const QString& name : {QStringLiteral("Sun"), QStringLiteral("Hiker"), QStringLiteral("Refuge · lantern 1")})
    {
        INFO(name.toStdString());
        const QTreeWidgetItem* rowOrNull = FindRowOrNull(entities, name);
        REQUIRE(rowOrNull != nullptr);
        CHECK(rowOrNull->icon(WORLD_ENTITY_NAME_COLUMN).cacheKey() != meshIcon);
    }
    // A long name elides in the row and reads in full at the head of its tip, with the framing gesture.
    const QString benchName = QStringLiteral("Bench · weathered larch bench with a long descriptive name 1");
    const QTreeWidgetItem* benchOrNull = FindRowOrNull(entities, benchName);
    REQUIRE(benchOrNull != nullptr);
    CHECK(benchOrNull->toolTip(WORLD_ENTITY_NAME_COLUMN).startsWith(benchName + QLatin1Char('\n')) == true);
    CHECK(benchOrNull->toolTip(WORLD_ENTITY_NAME_COLUMN).contains(QStringLiteral("press F")) == true);
    CHECK(entities.textElideMode() == Qt::ElideRight);
    // Two props hidden, so the list has to show what is not drawn.
    for (const QString& name : {QStringLiteral("Cairn · grey stone marker 2"), QStringLiteral("Rope · hemp railing 3")})
    {
        QTreeWidgetItem* rowOrNull = FindRowOrNull(entities, name);
        REQUIRE(rowOrNull != nullptr);
        REQUIRE(workspace.SelectEntity(rowOrNull->data(WORLD_ENTITY_NAME_COLUMN, Qt::UserRole).toString()) == true);
        QAction* toggleOrNull = workspace.findChild<QAction*>(QStringLiteral("worldToggleVisibility"));
        REQUIRE(toggleOrNull != nullptr);
        toggleOrNull->trigger();
    }
    const QTreeWidgetItem* hiddenOrNull = FindRowOrNull(entities, QStringLiteral("Cairn · grey stone marker 2"));
    REQUIRE(hiddenOrNull != nullptr);
    CHECK(
        static_cast<WorldEntityVisibility>(hiddenOrNull->data(WORLD_ENTITY_VISIBILITY_COLUMN, Qt::UserRole).toInt()) ==
        WorldEntityVisibility::Hidden);
    CHECK(hiddenOrNull->toolTip(WORLD_ENTITY_NAME_COLUMN).contains(QStringLiteral("Hidden")) == true);
    const QByteArray withHidden = workspace.Document().Encode();
    CHECK(withHidden != authored);
    bagOrNull = FindRowOrNull(entities, QStringLiteral("Bag · canvas bag 1"));
    REQUIRE(bagOrNull != nullptr);
    REQUIRE(workspace.SelectEntity(bagOrNull->data(WORLD_ENTITY_NAME_COLUMN, Qt::UserRole).toString()) == true);
    InstallEditorStyle();
    const QPalette original = QApplication::palette();
    for (const bool isDark : {false, true})
    {
        QApplication::setPalette(MakeEditorPalette(original, isDark, false));
        GetEditorStyleOrNull()->Refresh();
        const QString theme = isDark == true ? QStringLiteral("dark-") : QStringLiteral("light-");
        for (const WindowSize& size : WINDOW_SIZES)
        {
            INFO("Window " << size.Width << "x" << size.Height);
            workspace.resize(size.Width, size.Height);
            workspace.show();
            REQUIRE(QTest::qWaitForWindowExposed(&workspace) == true);
            entities.setFocus();
            QApplication::processEvents();
            CHECK(entities.palette().color(QPalette::Highlight) ==
                  QApplication::palette().color(QPalette::Active, QPalette::Highlight));
            const QString suffix = theme + QStringLiteral("%1x%2").arg(size.Width).arg(size.Height);
            Capture(captures, QStringLiteral("trail-window-") + suffix, workspace);
            CaptureHierarchy(captures, QStringLiteral("trail-hierarchy-focused-") + suffix, workspace);
            world.SearchOrNull->setFocus();
            QApplication::processEvents();
            // Another control has focus: the selection steps back but stays visible.
            CHECK(entities.palette().color(QPalette::Highlight) ==
                  GetInactiveSelectionColour(QApplication::palette(), GetThemePreferences().IsHighContrast));
            CaptureHierarchy(captures, QStringLiteral("trail-hierarchy-unfocused-") + suffix, workspace);
        }
    }
    workspace.resize(WINDOW_SIZES[1].Width, WINDOW_SIZES[1].Height);
    QApplication::processEvents();
    entities.setFocus();
    entities.scrollToTop();
    QTreeWidgetItem* hoveredOrNull = entities.topLevelItem(2);
    REQUIRE(hoveredOrNull != nullptr);
    QTest::mouseMove(entities.viewport(), entities.visualItemRect(hoveredOrNull).center());
    QApplication::processEvents();
    CaptureHierarchy(captures, QStringLiteral("trail-hierarchy-hover"), workspace);
    world.SearchOrNull->setText(QStringLiteral("stove"));
    CaptureHierarchy(captures, QStringLiteral("trail-hierarchy-search"), workspace);
    world.SearchOrNull->setText(QStringLiteral("no such entity"));
    CHECK(treeOrNull->GetEmptyText().contains(QStringLiteral("no such entity")) == true);
    CHECK(treeOrNull->GetEmptyLabel().isVisible() == true);
    CaptureHierarchy(captures, QStringLiteral("trail-hierarchy-no-results"), workspace);
    world.SearchOrNull->clear();
    CHECK(treeOrNull->GetEmptyText().isEmpty() == true);

    // The type filter narrows the list without touching the World, and the count and button say so.
    const QLabel* countOrNull = workspace.findChild<QLabel*>(QStringLiteral("worldEntityCount"));
    const QToolButton* filterOrNull = workspace.findChild<QToolButton*>(QStringLiteral("worldEntityFilter"));
    WorldEntitySearch* searchControlsOrNull = workspace.findChild<WorldEntitySearch*>();
    REQUIRE(countOrNull != nullptr);
    REQUIRE(filterOrNull != nullptr);
    REQUIRE(searchControlsOrNull != nullptr);
    CHECK(filterOrNull->isChecked() == false);
    bagOrNull = FindRowOrNull(entities, QStringLiteral("Bag · canvas bag 1"));
    REQUIRE(bagOrNull != nullptr);
    REQUIRE(workspace.SelectEntity(bagOrNull->data(WORLD_ENTITY_NAME_COLUMN, Qt::UserRole).toString()) == true);
    QApplication::processEvents();
    REQUIRE(entities.selectedItems().size() == 1);
    QSignalSpy selectionChanges(searchControlsOrNull, &WorldEntitySearch::SelectionChanged);
    TriggerAction(workspace, QStringLiteral("worldEntityFilterLights"));
    CHECK(searchControlsOrNull->GetFilter() == WorldEntityFilter::Lights);
    CHECK(filterOrNull->isChecked() == true);
    CHECK(countOrNull->text() == QStringLiteral("4 of %1").arg(TRAIL_ENTITY_COUNT));
    CHECK(CountShownEntityRows(entities) == 4);
    // The selected bag is not a light: filtering it out deselects it, as the search does.
    CHECK(selectionChanges.count() >= 1);
    CHECK(entities.selectedItems().isEmpty() == true);
    CaptureHierarchy(captures, QStringLiteral("trail-hierarchy-filter-lights"), workspace);
    TriggerAction(workspace, QStringLiteral("worldEntityFilterCameras"));
    CHECK(countOrNull->text() == QStringLiteral("1 of %1").arg(TRAIL_ENTITY_COUNT));
    TriggerAction(workspace, QStringLiteral("worldEntityFilterEnvironment"));
    CHECK(countOrNull->text() == QStringLiteral("1 of %1").arg(TRAIL_ENTITY_COUNT));
    TriggerAction(workspace, QStringLiteral("worldEntityFilterHidden"));
    CHECK(countOrNull->text() == QStringLiteral("2 of %1").arg(TRAIL_ENTITY_COUNT));
    CaptureHierarchy(captures, QStringLiteral("trail-hierarchy-filter-hidden"), workspace);
    world.SearchOrNull->setText(QStringLiteral("shelf"));
    CHECK(treeOrNull->GetEmptyText().contains(QStringLiteral("hidden entities")) == true);
    CHECK(treeOrNull->GetEmptyText().contains(QStringLiteral("All Entities")) == true);
    world.SearchOrNull->clear();
    TriggerAction(workspace, QStringLiteral("worldEntityFilterMeshes"));
    CHECK(countOrNull->text() == QStringLiteral("%1 of %2").arg(TRAIL_MESH_COUNT).arg(TRAIL_ENTITY_COUNT));
    TriggerAction(workspace, QStringLiteral("worldEntityFilterAll"));
    CHECK(filterOrNull->isChecked() == false);
    CHECK(countOrNull->text() == QString::number(TRAIL_ENTITY_COUNT));
    CHECK(workspace.Document().Encode() == withHidden);

    // Grouping by name prefix is a view: the groups are not entities and the World does not change.
    TriggerAction(workspace, QStringLiteral("worldEntityGroupByPrefix"));
    CHECK(searchControlsOrNull->IsGroupedByPrefix() == true);
    CHECK(entities.rootIsDecorated() == true);
    QTreeWidgetItem* shelfGroupOrNull = nullptr;
    for (int32 index = 0; index < entities.topLevelItemCount(); ++index)
    {
        QTreeWidgetItem* rowOrNull = entities.topLevelItem(index);
        if (rowOrNull->data(WORLD_ENTITY_NAME_COLUMN, WORLD_ENTITY_GROUP_ROLE).toString() == QStringLiteral("Shelf"))
        {
            shelfGroupOrNull = rowOrNull;
        }
    }
    REQUIRE(shelfGroupOrNull != nullptr);
    CHECK(shelfGroupOrNull->childCount() == TRAIL_NAMES[0].Count);
    CHECK(shelfGroupOrNull->flags().testFlag(Qt::ItemIsSelectable) == false);
    CHECK(shelfGroupOrNull->text(WORLD_ENTITY_NAME_COLUMN) == QStringLiteral("Shelf (%1)").arg(TRAIL_NAMES[0].Count));
    // The walkway and the Sun have no shared prefix and stay at the top level.
    const QTreeWidgetItem* walkwayOrNull = FindRowOrNull(entities, QStringLiteral("Long trail walkway"));
    REQUIRE(walkwayOrNull != nullptr);
    CHECK(walkwayOrNull->parent() == nullptr);
    CHECK(countOrNull->text() == QString::number(TRAIL_ENTITY_COUNT));
    entities.selectAll();
    CHECK(entities.selectedItems().size() == TRAIL_ENTITY_COUNT);
    entities.clearSelection();
    shelfGroupOrNull->setExpanded(false);
    // Select All takes the rows the list shows: a closed group's members stay out of it.
    entities.selectAll();
    CHECK(entities.selectedItems().size() == TRAIL_ENTITY_COUNT - TRAIL_NAMES[0].Count);
    CHECK(shelfGroupOrNull->isExpanded() == false);
    entities.clearSelection();
    CaptureHierarchy(captures, QStringLiteral("trail-hierarchy-grouped"), workspace);
    // Selecting a member of a closed group opens it.
    REQUIRE(workspace.SelectEntity(
                shelfGroupOrNull->child(0)->data(WORLD_ENTITY_NAME_COLUMN, Qt::UserRole).toString()) == true);
    REQUIRE(entities.currentItem() != nullptr);
    REQUIRE(entities.currentItem()->parent() != nullptr);
    CHECK(entities.currentItem()->parent()->isExpanded() == true);
    CHECK(workspace.Document().Encode() == withHidden);
    TriggerAction(workspace, QStringLiteral("worldEntityGroupByPrefix"));
    CHECK(searchControlsOrNull->IsGroupedByPrefix() == false);
    CHECK(entities.topLevelItemCount() == TRAIL_ENTITY_COUNT);
    CHECK(entities.rootIsDecorated() == false);
    REQUIRE(entities.currentItem() != nullptr);
    CHECK(entities.currentItem()->text(WORLD_ENTITY_NAME_COLUMN) == QStringLiteral("Shelf · timber blocker 1"));
    QMenu* menuOrNull = workspace.findChild<QMenu*>(QStringLiteral("worldEntityContextMenu"));
    REQUIRE(menuOrNull != nullptr);
    bagOrNull = FindRowOrNull(entities, QStringLiteral("Bag · canvas bag 1"));
    REQUIRE(bagOrNull != nullptr);
    entities.scrollToItem(bagOrNull);
    QApplication::processEvents();
    bagOrNull = FindRowOrNull(entities, QStringLiteral("Bag · canvas bag 1"));
    REQUIRE(bagOrNull != nullptr);
    const QPoint bagPoint = entities.visualItemRect(bagOrNull).center();
    QContextMenuEvent menuEvent(QContextMenuEvent::Mouse, bagPoint, entities.viewport()->mapToGlobal(bagPoint));
    QApplication::sendEvent(entities.viewport(), &menuEvent);
    QApplication::processEvents();
    REQUIRE(menuOrNull->isVisible() == true);
    // Framing leads the menu with its key, and the list's own button runs the same command.
    QAction* frameOrNull = workspace.findChild<QAction*>(QStringLiteral("worldFrameSelected"));
    REQUIRE(frameOrNull != nullptr);
    CHECK(menuOrNull->actions().value(0) == frameOrNull);
    CHECK(frameOrNull->isEnabled() == true);
    CHECK(frameOrNull->shortcut() == QKeySequence(Qt::Key_F));
    CHECK(frameOrNull->shortcutContext() == Qt::WidgetShortcut);
    const QAction* renameOrNull = workspace.findChild<QAction*>(QStringLiteral("worldRename"));
    REQUIRE(renameOrNull != nullptr);
    CHECK(renameOrNull->shortcut() == QKeySequence(Qt::Key_F2));
    const QToolButton* frameButtonOrNull =
        workspace.findChild<QToolButton*>(QStringLiteral("worldFrameSelectedButton"));
    REQUIRE(frameButtonOrNull != nullptr);
    CHECK(frameButtonOrNull->defaultAction() == frameOrNull);
    CHECK(frameButtonOrNull->toolTip().contains(QStringLiteral("(F)")) == true);
    Capture(captures, QStringLiteral("trail-context-menu"), *menuOrNull);
    // Selecting everything is offered in the menu with its key, and takes the same rows as the list's own key.
    QAction* selectAllOrNull = workspace.findChild<QAction*>(QStringLiteral("worldSelectAll"));
    REQUIRE(selectAllOrNull != nullptr);
    CHECK(menuOrNull->actions().contains(selectAllOrNull) == true);
    CHECK(selectAllOrNull->isEnabled() == true);
    CHECK(selectAllOrNull->shortcut() == QKeySequence(QKeySequence::SelectAll));
    menuOrNull->close();
    selectAllOrNull->trigger();
    QApplication::processEvents();
    CHECK(entities.selectedItems().size() == TRAIL_ENTITY_COUNT);
    CHECK(frameOrNull->isEnabled() == false);
    entities.clearSelection();
    QTest::keySequence(&entities, QKeySequence(QKeySequence::SelectAll));
    CHECK(entities.selectedItems().size() == TRAIL_ENTITY_COUNT);
    QApplication::setPalette(original);
    GetEditorStyleOrNull()->Refresh();
    workspace.StopPreview();
    workspace.close();
}

TEST_CASE("The World hierarchy shows an empty World and a large nested one", "[editor][world][hierarchy][layout]")
{
    const QString captures = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    InstallEditorStyle();
    const QPalette original = QApplication::palette();
    QApplication::setPalette(MakeEditorPalette(original, true, false));
    GetEditorStyleOrNull()->Refresh();
    {
        OpenedWorld world;
        QTemporaryDir scratch;
        REQUIRE(scratch.isValid() == true);
        QByteArray schema;
        QString error;
        REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
        WorldDocument document;
        REQUIRE(document.LoadSchema(schema, error) == true);
        REQUIRE(document.New(error) == true);
        OpenWorld(world, document.Encode(), QStringLiteral("empty.world.json"));
        world.Workspace.resize(WINDOW_SIZES[1].Width, WINDOW_SIZES[1].Height);
        world.Workspace.show();
        REQUIRE(QTest::qWaitForWindowExposed(&world.Workspace) == true);
        CHECK(world.EntitiesOrNull->topLevelItemCount() == 0);
        const WorldEntityTree* emptyTreeOrNull = qobject_cast<WorldEntityTree*>(world.EntitiesOrNull);
        REQUIRE(emptyTreeOrNull != nullptr);
        CHECK(emptyTreeOrNull->GetEmptyText().contains(QStringLiteral("Right-click")) == true);
        CHECK(emptyTreeOrNull->GetEmptyLabel().isVisible() == true);
        // The message never takes the click, so a right click on it still opens the entity menu.
        CHECK(world.EntitiesOrNull->viewport()->childAt(emptyTreeOrNull->GetEmptyLabel().geometry().center()) ==
              nullptr);
        CaptureHierarchy(captures, QStringLiteral("empty-hierarchy"), world.Workspace);
        world.Workspace.StopPreview();
        world.Workspace.close();
    }
    OpenedWorld world;
    OpenWorld(world, MakeLargeWorld(), QStringLiteral("authoring/large.world.json"));
    world.Workspace.resize(WINDOW_SIZES[1].Width, WINDOW_SIZES[1].Height);
    world.Workspace.show();
    REQUIRE(QTest::qWaitForWindowExposed(&world.Workspace) == true);
    CHECK(world.EntitiesOrNull->rootIsDecorated() == true);
    const QLabel* largeCountOrNull = world.Workspace.findChild<QLabel*>(QStringLiteral("worldEntityCount"));
    REQUIRE(largeCountOrNull != nullptr);
    const int32 largeCount = largeCountOrNull->text().toInt();
    CHECK(largeCount > LARGE_IMPORT_COUNT);
    QTreeWidgetItem* pineOrNull = FindRowOrNull(*world.EntitiesOrNull, QStringLiteral("Pine · tall pine 12"));
    REQUIRE(pineOrNull != nullptr);
    REQUIRE(pineOrNull->parent() != nullptr);
    REQUIRE(world.Workspace.SelectEntity(pineOrNull->data(WORLD_ENTITY_NAME_COLUMN, Qt::UserRole).toString()) == true);
    // A scene update may rebuild the rows, so the selected row is found again rather than kept.
    QApplication::processEvents();
    world.EntitiesOrNull->setFocus();
    REQUIRE(world.EntitiesOrNull->currentItem() != nullptr);
    world.EntitiesOrNull->scrollToItem(world.EntitiesOrNull->currentItem());
    CaptureHierarchy(captures, QStringLiteral("large-hierarchy"), world.Workspace);
    world.SearchOrNull->setText(QStringLiteral("forest block 4"));
    CaptureHierarchy(captures, QStringLiteral("large-hierarchy-search"), world.Workspace);
    world.SearchOrNull->clear();
    // Grouping keeps imported parents and children as they are and gathers only top-level rows.
    TriggerAction(world.Workspace, QStringLiteral("worldEntityGroupByPrefix"));
    CHECK(largeCountOrNull->text() == QString::number(largeCount));
    const QTreeWidgetItem* groupedPineOrNull =
        FindRowOrNull(*world.EntitiesOrNull, QStringLiteral("Pine · tall pine 12"));
    REQUIRE(groupedPineOrNull != nullptr);
    REQUIRE(groupedPineOrNull->parent() != nullptr);
    CHECK(groupedPineOrNull->parent()->text(WORLD_ENTITY_NAME_COLUMN) == QStringLiteral("Forest block 1"));
    TriggerAction(world.Workspace, QStringLiteral("worldEntityGroupByPrefix"));
    QApplication::setPalette(original);
    GetEditorStyleOrNull()->Refresh();
    world.Workspace.StopPreview();
    world.Workspace.close();
}

TEST_CASE("An unmatched Add Component search explains itself and Return keeps the menu open",
          "[editor][world][inspector][empty-search]")
{
    const QString captures = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    InstallEditorStyle();
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument document;
    REQUIRE(document.LoadSchema(schema, error) == true);
    REQUIRE(document.New(error) == true);
    QString rig;
    REQUIRE(document.CreateEntity(ludus::platform::GetSystemEntropySource(), error, QStringLiteral("Rig"), rig) ==
            true);
    OpenedWorld world;
    OpenWorld(world, document.Encode(), QStringLiteral("components.world.json"));
    WorldWorkspace& workspace = world.Workspace;
    // A dotted tag sits in a submenu, whose entries the search also covers.
    REQUIRE(workspace.CreateProjectTag(QStringLiteral("Optics.KnifeEdge"), error) == true);
    workspace.resize(WINDOW_SIZES[1].Width, WINDOW_SIZES[1].Height);
    workspace.show();
    REQUIRE(workspace.SelectEntity(rig) == true);
    QMenu* menuOrNull = workspace.findChild<QMenu*>(QStringLiteral("worldComponentMenu"));
    REQUIRE(menuOrNull != nullptr);
    menuOrNull->popup(workspace.mapToGlobal(QPoint()));
    REQUIRE(menuOrNull->isVisible() == true);
    QLineEdit* searchOrNull = menuOrNull->findChild<QLineEdit*>(QStringLiteral("worldComponentSearch"));
    const QLabel* noMatchesOrNull = menuOrNull->findChild<QLabel*>(QStringLiteral("worldComponentNoMatches"));
    REQUIRE(searchOrNull != nullptr);
    REQUIRE(noMatchesOrNull != nullptr);
    CHECK(noMatchesOrNull->isVisible() == false);
    const QSize whole = menuOrNull->size();

    searchOrNull->setText(QStringLiteral("<b>&absent</b>"));
    QApplication::processEvents();
    CHECK(noMatchesOrNull->isVisible() == true);
    CHECK(noMatchesOrNull->textFormat() == Qt::PlainText);
    CHECK(noMatchesOrNull->text() ==
          QStringLiteral("No components match “<b>&absent</b>”. Clear the search to show every component."));
    CHECK(noMatchesOrNull->height() >= noMatchesOrNull->heightForWidth(noMatchesOrNull->width()));
    Capture(captures, QStringLiteral("component-menu-unmatched"), *menuOrNull);
    // Neither Return adds a component or closes the menu.
    const QByteArray before = workspace.Document().Encode();
    QTest::keyClick(searchOrNull, Qt::Key_Return);
    QTest::keyClick(searchOrNull, Qt::Key_Return);
    CHECK(menuOrNull->isVisible() == true);
    CHECK(searchOrNull->hasFocus() == true);
    CHECK(workspace.Document().Encode() == before);

    for (const QString& match : {QStringLiteral("light"), QStringLiteral(" knifeedge ")})
    {
        INFO(match.toStdString());
        searchOrNull->setText(match);
        CHECK(noMatchesOrNull->isVisible() == false);
        searchOrNull->setText(QStringLiteral("absent"));
        CHECK(noMatchesOrNull->isVisible() == true);
    }
    searchOrNull->clear();
    QApplication::processEvents();
    CHECK(noMatchesOrNull->isVisible() == false);
    CHECK(menuOrNull->size() == whole);

    // Opening the menu again starts from an empty search.
    searchOrNull->setText(QStringLiteral("absent"));
    menuOrNull->close();
    menuOrNull->popup(workspace.mapToGlobal(QPoint()));
    CHECK(searchOrNull->text().isEmpty() == true);
    CHECK(noMatchesOrNull->isVisible() == false);
    menuOrNull->close();
    workspace.StopPreview();
}

TEST_CASE("Searching a project tag lists and selects the entities that carry it",
          "[editor][world][world-query][hierarchy]")
{
    const QString captures = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    InstallEditorStyle();
    const QString tag = QStringLiteral("Optics.KnifeEdge");
    const QString attachTag = QStringLiteral("worldAttach:") + tag;
    const QStringList blades = {QStringLiteral("Blade left"), QStringLiteral("Blade right")};

    // A Transform-only hinge parents two cubes, so matches have an ancestor that does not match.
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument document;
    REQUIRE(document.LoadSchema(schema, error) == true);
    REQUIRE(document.New(error) == true);
    QString rig;
    REQUIRE(document.CreateEntity(ludus::platform::GetSystemEntropySource(), error, QStringLiteral("Rig"), rig) ==
            true);
    REQUIRE(document.Attach(rig, error, QStringLiteral("transform")) == true);
    for (const QString& name : blades)
    {
        QString id;
        REQUIRE(
            CreateWorldObject(document, ludus::platform::GetSystemEntropySource(), QStringLiteral("Cube"), id, error) ==
            true);
        QJsonObject components = document.Entity(id).value(QStringLiteral("components")).toObject();
        components.insert(WORLD_TRANSFORM_PARENT, QJsonObject{{QStringLiteral("entity"), rig}});
        const bool isParented = document.Edit(id, components, name, error);
        INFO(error.toStdString());
        REQUIRE(isParented == true);
    }

    OpenedWorld world;
    OpenWorld(world, document.Encode(), QStringLiteral("optics.world.json"));
    WorldWorkspace& workspace = world.Workspace;
    QTreeWidget& entities = *world.EntitiesOrNull;
    REQUIRE(workspace.CreateProjectTag(tag, error) == true);
    workspace.resize(WINDOW_SIZES[1].Width, WINDOW_SIZES[1].Height);
    workspace.show();
    REQUIRE(QTest::qWaitForWindowExposed(&workspace) == true);
    const QLabel* countOrNull = workspace.findChild<QLabel*>(QStringLiteral("worldEntityCount"));
    REQUIRE(countOrNull != nullptr);
    CHECK(world.SearchOrNull->toolTip().contains(QStringLiteral("project tag")) == true);
    const auto listSelectedNames = [&entities]() {
        QStringList names;
        for (const QTreeWidgetItem* item : entities.selectedItems())
        {
            names.append(item->text(WORLD_ENTITY_NAME_COLUMN));
        }
        names.sort();
        return names;
    };

    // A defined tag that nothing carries matches nothing.
    world.SearchOrNull->setText(tag);
    CHECK(countOrNull->text() == QStringLiteral("0 of 3"));
    world.SearchOrNull->setText(QStringLiteral("blade"));
    entities.selectAll();
    REQUIRE(listSelectedNames() == blades);
    TriggerAction(workspace, attachTag);

    // The whole ID and any part of it match in any case; the parent is shown for context and stays unselected.
    for (const QString& query : {tag, tag.toUpper(), QStringLiteral("optics."), QStringLiteral(" knifeedge ")})
    {
        INFO(query.toStdString());
        world.SearchOrNull->setText(query);
        CHECK(countOrNull->text() == QStringLiteral("2 of 3"));
        CHECK(CountShownEntityRows(entities) == 3);
        entities.clearSelection();
        entities.selectAll();
        CHECK(listSelectedNames() == blades);
    }
    world.SearchOrNull->setText(tag);
    CaptureHierarchy(captures, QStringLiteral("tag-hierarchy-search"), workspace);
    const QString tagLine = QStringLiteral("\nTags: ") + tag + QLatin1Char('\n');
    const QTreeWidgetItem* bladeOrNull = FindRowOrNull(entities, blades.front());
    const QTreeWidgetItem* rigOrNull = FindRowOrNull(entities, QStringLiteral("Rig"));
    REQUIRE(bladeOrNull != nullptr);
    REQUIRE(rigOrNull != nullptr);
    CHECK(bladeOrNull->toolTip(WORLD_ENTITY_NAME_COLUMN).contains(tagLine) == true);
    CHECK(rigOrNull->toolTip(WORLD_ENTITY_NAME_COLUMN).contains(QStringLiteral("Tags:")) == false);

    // Membership changes reach the active search through Undo, Redo and removing the tag.
    workspace.Undo();
    CHECK(countOrNull->text() == QStringLiteral("0 of 3"));
    workspace.Redo();
    CHECK(countOrNull->text() == QStringLiteral("2 of 3"));
    bladeOrNull = FindRowOrNull(entities, blades.front());
    REQUIRE(bladeOrNull != nullptr);
    REQUIRE(workspace.SelectEntity(bladeOrNull->data(WORLD_ENTITY_NAME_COLUMN, Qt::UserRole).toString()) == true);
    CHECK(world.SearchOrNull->text() == tag);
    TriggerAction(workspace, QStringLiteral("worldDetach:") + tag);
    CHECK(countOrNull->text() == QStringLiteral("1 of 3"));
    CHECK(listSelectedNames().contains(blades.front()) == false);
    workspace.Undo();
    CHECK(countOrNull->text() == QStringLiteral("2 of 3"));

    // Built-in components stay out of the search, so their IDs match only names that hold them.
    for (const QString& component : {QStringLiteral("transform"), WORLD_TRANSFORM_PARENT.toString()})
    {
        world.SearchOrNull->setText(component);
        CHECK(countOrNull->text() == QStringLiteral("0 of 3"));
    }
    workspace.StopPreview();
    workspace.close();
}
