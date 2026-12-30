// The World workspace's Scatter tab (Generation P1): an override edited while a candidate is pending is refused as
// stale, named by placement and property, and repaired by keeping the authored value or rejecting the proposal
// (docs/development/editor-workspace.md#repair-a-stale-scatter-candidate). A saved override follows its
// placement's persistent identity, not its position in the output, and an override whose identity is no longer
// generated is named and removed from the tab; the lineage check follows Cascaval et al., "A Lineage-Based
// Referencing DSL for Computer-Aided Design", PLDI 2023, sections 1-2
// (https://dcascaval.github.io/lineage-based-cad-referencing-pldi23.pdf).

#include "internal/building_preview.h"
#include "internal/region_preview.h"
#include "internal/world.h"
#include "internal/world_demo_adapter.h"
#include "internal/world_demo_support.h"
#include "internal/world_scatter_panel.h"
#include "internal/world_workspace.h"

#include <ludus/content/procedural/environment/scatter_generation.h>

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>

#include <catch2/catch_test_macros.hpp>

#include <memory>

using namespace ludus::editor;
namespace
{
namespace procedural = ludus::content::procedural;
using ludus::foundation::int32;
using ludus::foundation::uint16;
using ludus::foundation::usize;
using procedural::ScatterIdentity;
using procedural::ScatterManifest;
using procedural::ScatterPlacement;

/// Rotation edits: a quarter turn for the staged override, then an eighth turn while it is pending.
constexpr int32 QUARTER_TURN = 0x4000;
constexpr int32 EIGHTH_TURN = 0x2000;
constexpr int32 ROTATION_UNITS = 0x10000;
constexpr uint16 FIRST_ROOM = 1;
constexpr uint16 SECOND_ROOM = 2;

void Write(const QString& path, std::string_view bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    REQUIRE(file.write(bytes.data(), static_cast<qint64>(bytes.size())) == static_cast<qint64>(bytes.size()));
}

/// Both built-in World-demo rooms in one folder; returns the first room's path.
QString WriteRooms(const QTemporaryDir& directory)
{
    REQUIRE(directory.isValid());
    const QDir folder(QFileInfo(directory.path()).canonicalFilePath());
    Write(folder.filePath(QStringLiteral("second-room.world.json")), ludus::world_demo::BuiltinLevel("second-room"));
    const QString first = folder.filePath(QStringLiteral("first-room.world.json"));
    Write(first, ludus::world_demo::BuiltinLevel("first-room"));
    return first;
}

template <typename Widget>
Widget* Find(const QWidget& parent, const QString& name)
{
    Widget* widgetOrNull = parent.findChild<Widget*>(name);
    REQUIRE(widgetOrNull != nullptr);
    return widgetOrNull;
}

void Click(const QWidget& parent, const QString& name)
{
    QPushButton* button = Find<QPushButton>(parent, name);
    REQUIRE(button->isEnabled() == true);
    QTest::mouseClick(button, Qt::LeftButton);
}

void SelectPlacement(const WorldScatterPanel& panel, ScatterIdentity identity)
{
    QTreeWidget* list = Find<QTreeWidget>(panel, QStringLiteral("scatterPlacements"));
    const qulonglong packed = procedural::PackScatterScope(identity);
    for (int32 row = 0; row < list->topLevelItemCount(); ++row)
    {
        if (list->topLevelItem(row)->data(0, Qt::UserRole).toULongLong() == packed)
        {
            list->setCurrentItem(list->topLevelItem(row));
            return;
        }
    }
    FAIL("Missing scatter placement");
}

bool AreEqual(const ScatterPlacement& a, const ScatterPlacement& b)
{
    return a.Identity == b.Identity && a.LatticeX == b.LatticeX && a.LatticeY == b.LatticeY && a.Variant == b.Variant &&
           a.Rotation == b.Rotation && a.Scale == b.Scale;
}

void RequireSameManifest(const ScatterManifest& expected, const ScatterManifest& actual)
{
    REQUIRE(actual.Digest == expected.Digest);
    REQUIRE(actual.Placements.GetSize() == expected.Placements.GetSize());
    for (usize i = 0; i < expected.Placements.GetSize(); ++i)
    {
        REQUIRE(AreEqual(actual.Placements[i], expected.Placements[i]) == true);
    }
}

/// The outcome the trace list shows for one room's layers: every row of the room, in order.
QStringList GetTraceOutcomes(const WorldScatterPanel& panel, const QString& room)
{
    QTreeWidget* trace = Find<QTreeWidget>(panel, QStringLiteral("scatterTrace"));
    QStringList outcomes;
    for (int32 row = 0; row < trace->topLevelItemCount(); ++row)
    {
        if (trace->topLevelItem(row)->text(0) == room)
        {
            outcomes.append(trace->topLevelItem(row)->text(1) + QStringLiteral(": ") +
                            trace->topLevelItem(row)->text(2));
        }
    }
    return outcomes;
}
} // namespace

TEST_CASE("Scatter tab refuses a stale override, names the conflict and repairs it",
          "[editor][world][world-demo][scatter]")
{
    QTemporaryDir directory;
    const QString path = WriteRooms(directory);
    WorldWorkspace view;
    view.SetProject(directory.path(), 1);
    REQUIRE(view.Open(path));
    REQUIRE(HasWorldDemoSchema(view.Document()));
    WorldScatterPanel* panelOrNull = view.findChild<WorldScatterPanel*>();
    REQUIRE(panelOrNull != nullptr);
    WorldScatterPanel& panel = *panelOrNull;
    QTabWidget* lists = Find<QTabWidget>(view, QStringLiteral("worldSidebarLists"));
    // The panel is the content of the sample's Scatter tab page.
    WorldDemoScatterTab* tabOrNull = view.findChild<WorldDemoScatterTab*>();
    REQUIRE(tabOrNull != nullptr);
    CHECK(panel.parentWidget() == tabOrNull);
    CHECK(lists->isTabVisible(lists->indexOf(tabOrNull)) == true);
    // The open room comes from the draft and the sibling room from its file, in ascending room order.
    const ScatterGenerationSession& session = panel.GetSession();
    REQUIRE(session.GetRoomCount() == 2);
    REQUIRE(session.GetRecipe(0).Room == FIRST_ROOM);
    REQUIRE(session.GetRecipe(1).Room == SECOND_ROOM);

    // Stage and publish the generated placements as the accepted baseline.
    CHECK(Find<QPushButton>(panel, QStringLiteral("scatterPublish"))->isEnabled() == false);
    Click(panel, QStringLiteral("scatterStage"));
    REQUIRE(session.HasPendingCandidate() == true);
    Click(panel, QStringLiteral("scatterPublish"));
    REQUIRE(session.GetAcceptedRevision() == 1);
    const ScatterManifest accepted = session.GetAccepted();
    REQUIRE(accepted.Placements.IsEmpty() == false);
    QTreeWidget* placements = Find<QTreeWidget>(panel, QStringLiteral("scatterPlacements"));
    REQUIRE(placements->topLevelItemCount() == static_cast<int32>(accepted.Placements.GetSize()));

    // Override the rotation of one placement of the open room and stage a candidate with it.
    const ScatterPlacement target = accepted.Placements[0];
    REQUIRE(target.Identity.Room == FIRST_ROOM);
    SelectPlacement(panel, target.Identity);
    QSpinBox* rotation = Find<QSpinBox>(panel, QStringLiteral("scatterOverride:rotation"));
    REQUIRE(rotation->isEnabled() == true);
    REQUIRE(rotation->value() == target.Rotation);
    const uint16 staged = static_cast<uint16>((target.Rotation + QUARTER_TURN) % ROTATION_UNITS);
    rotation->setValue(staged);
    Click(panel, QStringLiteral("scatterApplyOverride"));
    REQUIRE(session.FindOverrideOrNull(target.Identity) != nullptr);
    Click(panel, QStringLiteral("scatterStage"));
    REQUIRE(session.GetCandidate().Status == procedural::GenerationStatus::Success);
    REQUIRE(session.GetCandidate().Manifest.FindPlacement(target.Identity)->Rotation == staged);

    // Edit the override while the candidate is pending: publishing is refused and the accepted World is unchanged.
    const uint16 authored = static_cast<uint16>((staged + EIGHTH_TURN) % ROTATION_UNITS);
    SelectPlacement(panel, target.Identity);
    rotation->setValue(authored);
    Click(panel, QStringLiteral("scatterApplyOverride"));
    Click(panel, QStringLiteral("scatterPublish"));
    REQUIRE(session.GetAcceptedRevision() == 1);
    RequireSameManifest(accepted, session.GetAccepted());
    REQUIRE(session.HasPendingCandidate() == true);
    CHECK(Find<QLabel>(panel, QStringLiteral("scatterStatus"))->text().contains(QStringLiteral("Publication refused")));

    // The conflict names the placement and its rotation, with the authored and the candidate values.
    QWidget* conflicts = Find<QWidget>(panel, QStringLiteral("scatterConflicts"));
    REQUIRE(conflicts->isHidden() == false);
    QTreeWidget* conflictList = Find<QTreeWidget>(panel, QStringLiteral("scatterConflictList"));
    REQUIRE(conflictList->topLevelItemCount() == 1);
    const QTreeWidgetItem* conflict = conflictList->topLevelItem(0);
    CHECK(conflict->text(0) == panel.DescribePlacement(target.Identity));
    CHECK(conflict->text(0).startsWith(QStringLiteral("first-room · ")));
    CHECK(conflict->text(1) == QStringLiteral("Rotation"));
    ScatterPlacement authoredPlacement = target;
    authoredPlacement.Rotation = authored;
    ScatterPlacement stagedPlacement = target;
    stagedPlacement.Rotation = staged;
    CHECK(conflict->text(2) ==
          DescribeScatterValue(procedural::ScatterOverrideProperty::Rotation, true, authoredPlacement));
    CHECK(conflict->text(3) ==
          DescribeScatterValue(procedural::ScatterOverrideProperty::Rotation, true, stagedPlacement));
    CHECK(conflict->text(2).startsWith(QString::number(authored) + QStringLiteral(" (")));
    CHECK(Find<QPushButton>(panel, QStringLiteral("scatterRetry"))->isHidden() == false);

    SECTION("keeping the authored value restages only the edited room's layer and publishes it")
    {
        Click(panel, QStringLiteral("scatterRetry"));
        REQUIRE(session.GetAcceptedRevision() == 2);
        REQUIRE(session.GetAccepted().FindPlacement(target.Identity)->Rotation == authored);
        REQUIRE(session.HasPendingCandidate() == false);
        CHECK(conflicts->isHidden() == true);
        // The second room is all cache hits; in the first room only the overridden layer ran.
        const QStringList second = GetTraceOutcomes(panel, QStringLiteral("second-room"));
        REQUIRE(second.isEmpty() == false);
        for (const QString& outcome : second)
        {
            CHECK(outcome.endsWith(QStringLiteral(": Cache hit")));
        }
        const QStringList first = GetTraceOutcomes(panel, QStringLiteral("first-room"));
        REQUIRE(first.size() == 2);
        CHECK(first.filter(QStringLiteral(": Executed")).size() == 1);
        CHECK(first.filter(QStringLiteral(": Cache hit")).size() == 1);
        for (const ScatterPlacement& placement : accepted.Placements)
        {
            const ScatterPlacement* publishedOrNull = session.GetAccepted().FindPlacement(placement.Identity);
            if (placement.Identity.Room == SECOND_ROOM)
            {
                REQUIRE(publishedOrNull != nullptr);
                CHECK(AreEqual(*publishedOrNull, placement) == true);
            }
        }
        CHECK(Find<QLabel>(panel, QStringLiteral("scatterStatus"))->text().contains(QStringLiteral("revision 2")));
    }
    SECTION("rejecting the proposal keeps the accepted state and the override until a valid publication")
    {
        Click(panel, QStringLiteral("scatterRejectProposal"));
        REQUIRE(session.HasPendingCandidate() == false);
        REQUIRE(session.GetAcceptedRevision() == 1);
        RequireSameManifest(accepted, session.GetAccepted());
        CHECK(conflicts->isHidden() == true);
        CHECK(Find<QPushButton>(panel, QStringLiteral("scatterPublish"))->isEnabled() == false);
        REQUIRE(session.FindOverrideOrNull(target.Identity) != nullptr);
        REQUIRE(session.FindOverrideOrNull(target.Identity)->Rotation == authored);
        // A fresh candidate of the current input publishes the authored value.
        Click(panel, QStringLiteral("scatterStage"));
        Click(panel, QStringLiteral("scatterPublish"));
        REQUIRE(session.GetAcceptedRevision() == 2);
        REQUIRE(session.GetAccepted().FindPlacement(target.Identity)->Rotation == authored);
    }
}

TEST_CASE("Scatter tab names an override it cannot honour and offers the edit", "[editor][world][world-demo][scatter]")
{
    QTemporaryDir directory;
    const QString path = WriteRooms(directory);
    WorldWorkspace view;
    view.SetProject(directory.path(), 1);
    REQUIRE(view.Open(path));
    WorldScatterPanel* panelOrNull = view.findChild<WorldScatterPanel*>();
    REQUIRE(panelOrNull != nullptr);
    WorldScatterPanel& panel = *panelOrNull;
    const ScatterGenerationSession& session = panel.GetSession();
    Click(panel, QStringLiteral("scatterStage"));
    Click(panel, QStringLiteral("scatterPublish"));
    const ScatterManifest accepted = session.GetAccepted();

    // Lock a first-room placement inside the keep-out around the room's first collision box, which lies in the
    // placement's cell: the candidate cannot honour it and cannot publish.
    const ludus::world_demo::Level& level = session.GetLevel(0);
    const procedural::ScatterRecipe& recipe = session.GetRecipe(0);
    REQUIRE(recipe.KeepOuts.IsEmpty() == false);
    const ScatterPlacement* targetOrNull = nullptr;
    procedural::ScatterRectangle keepOut;
    for (const ScatterPlacement& placement : accepted.Placements)
    {
        const procedural::ScatterLayer* layerOrNull =
            session.FindLayerOrNull({ .Room = placement.Identity.Room, .Layer = placement.Identity.Layer });
        REQUIRE(layerOrNull != nullptr);
        const int32 cellX = static_cast<int32>(placement.Identity.CellX) * layerOrNull->CellSize;
        const int32 cellY = static_cast<int32>(placement.Identity.CellY) * layerOrNull->CellSize;
        for (const procedural::ScatterRectangle& rectangle : recipe.KeepOuts)
        {
            if (placement.Identity.Room == FIRST_ROOM && rectangle.MinimumX >= recipe.Region.MinimumX &&
                rectangle.MinimumY >= recipe.Region.MinimumY && rectangle.MinimumX < recipe.Region.MaximumX &&
                rectangle.MinimumY < recipe.Region.MaximumY && rectangle.MinimumX >= cellX &&
                rectangle.MinimumX < cellX + layerOrNull->CellSize && rectangle.MinimumY >= cellY &&
                rectangle.MinimumY < cellY + layerOrNull->CellSize)
            {
                targetOrNull = &placement;
                keepOut = rectangle;
                break;
            }
        }
        if (targetOrNull != nullptr)
        {
            break;
        }
    }
    REQUIRE(level.HasScatter == true);
    REQUIRE(targetOrNull != nullptr);
    SelectPlacement(panel, targetOrNull->Identity);
    Find<QSpinBox>(panel, QStringLiteral("scatterOverride:x"))->setValue(keepOut.MinimumX);
    Find<QSpinBox>(panel, QStringLiteral("scatterOverride:y"))->setValue(keepOut.MinimumY);
    Click(panel, QStringLiteral("scatterApplyOverride"));
    Click(panel, QStringLiteral("scatterStage"));
    REQUIRE(session.GetCandidate().Status == procedural::GenerationStatus::ConstraintFailed);
    CHECK(Find<QPushButton>(panel, QStringLiteral("scatterPublish"))->isEnabled() == false);
    QWidget* conflicts = Find<QWidget>(panel, QStringLiteral("scatterConflicts"));
    REQUIRE(conflicts->isHidden() == false);
    CHECK(Find<QPushButton>(panel, QStringLiteral("scatterRetry"))->isHidden() == true);
    QTreeWidget* conflictList = Find<QTreeWidget>(panel, QStringLiteral("scatterConflictList"));
    REQUIRE(conflictList->topLevelItemCount() == 1);
    CHECK(conflictList->topLevelItem(0)->text(0) == panel.DescribePlacement(targetOrNull->Identity));
    CHECK(conflictList->topLevelItem(0)->text(3).startsWith(QStringLiteral("Inside keep-out")));
    REQUIRE(session.GetAcceptedRevision() == 1);
    RequireSameManifest(accepted, session.GetAccepted());

    // Removing the override is the repair: the next candidate equals the accepted placements and publishes.
    SelectPlacement(panel, targetOrNull->Identity);
    Click(panel, QStringLiteral("scatterRemoveOverride"));
    Click(panel, QStringLiteral("scatterStage"));
    REQUIRE(session.GetCandidate().Status == procedural::GenerationStatus::Success);
    CHECK(conflicts->isHidden() == true);
    Click(panel, QStringLiteral("scatterPublish"));
    REQUIRE(session.GetAcceptedRevision() == 2);
    RequireSameManifest(accepted, session.GetAccepted());
}

namespace
{
QByteArray ReadFile(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly));
    return file.readAll();
}

/// The accepted placements of one room, in manifest order.
QVector<ScatterPlacement> GetRoomPlacements(const ScatterManifest& manifest, uint16 room)
{
    QVector<ScatterPlacement> placements;
    for (const ScatterPlacement& placement : manifest.Placements)
    {
        if (placement.Identity.Room == room)
        {
            placements.append(placement);
        }
    }
    return placements;
}

/// The saved World as the native World demo loads it: its placements, prepared with the player's default seed.
QVector<ludus::world_demo::Placement> PlaceInGame(const QByteArray& bytes)
{
    ludus::world_demo::Level level;
    REQUIRE(ludus::world_demo::ReadLevel({bytes.constData(), static_cast<usize>(bytes.size())}, level).Error ==
            ludus::world_demo::LevelError::None);
    ludus::world_demo::GameWorld world;
    REQUIRE(world.Prepare(level, ludus::world_demo::MAX_WORLD_ENTITIES, ludus::world_demo::WorldSeed{}) ==
            ludus::world_demo::Status::Success);
    QVector<ludus::world_demo::Placement> placements;
    for (const ludus::world_demo::Placement& placement : world.GetPlacements())
    {
        placements.append(placement);
    }
    return placements;
}

void RequireGameMatches(const QVector<ludus::world_demo::Placement>& game, const QVector<ScatterPlacement>& accepted)
{
    REQUIRE(game.size() == accepted.size());
    for (qsizetype i = 0; i < game.size(); ++i)
    {
        CHECK(game[i].Scope == procedural::PackScatterScope(accepted[i].Identity));
        CHECK(game[i].LatticeX == accepted[i].LatticeX);
        CHECK(game[i].LatticeY == accepted[i].LatticeY);
        CHECK(game[i].Variant == accepted[i].Variant);
        CHECK(game[i].Rotation == accepted[i].Rotation);
        CHECK(game[i].Scale == accepted[i].Scale);
    }
}
} // namespace

TEST_CASE("Scatter overrides and accepted placements are saved with the World, reopened and placed by the game",
          "[editor][world][world-demo][scatter]")
{
    QTemporaryDir directory;
    const QString path = WriteRooms(directory);
    QVector<ScatterPlacement> published;
    ScatterPlacement authored;
    {
        WorldWorkspace view;
        view.SetProject(directory.path(), 1);
        REQUIRE(view.Open(path));
        WorldScatterPanel* panelOrNull = view.findChild<WorldScatterPanel*>();
        REQUIRE(panelOrNull != nullptr);
        WorldScatterPanel& panel = *panelOrNull;
        const ScatterGenerationSession& session = panel.GetSession();
        REQUIRE(session.GetSavedState(0) == SavedScatterState::None);

        // Publish, then override a first-room placement's rotation, then publish again: three undoable World edits.
        Click(panel, QStringLiteral("scatterStage"));
        Click(panel, QStringLiteral("scatterPublish"));
        REQUIRE(view.Document().Draft().contains(WORLD_SCATTER_GENERATION) == true);
        REQUIRE(session.GetSavedState(0) == SavedScatterState::Current);
        const ScatterPlacement target = session.GetAccepted().Placements[0];
        REQUIRE(target.Identity.Room == FIRST_ROOM);
        SelectPlacement(panel, target.Identity);
        QSpinBox* rotation = Find<QSpinBox>(panel, QStringLiteral("scatterOverride:rotation"));
        authored = target;
        authored.Rotation = static_cast<uint16>((target.Rotation + QUARTER_TURN) % ROTATION_UNITS);
        rotation->setValue(authored.Rotation);
        Click(panel, QStringLiteral("scatterApplyOverride"));
        REQUIRE(session.GetSavedState(0) == SavedScatterState::Unpublished);
        CHECK(Find<QLabel>(panel, QStringLiteral("scatterSavedState"))
                  ->text()
                  .contains(QStringLiteral("first-room: the recipe or overrides changed since publication")));
        // A sibling room's placement belongs to its own World, so it cannot be overridden here.
        const ScatterPlacement sibling = session.GetAccepted().Placements.GetLast();
        REQUIRE(sibling.Identity.Room == SECOND_ROOM);
        SelectPlacement(panel, sibling.Identity);
        CHECK(Find<QPushButton>(panel, QStringLiteral("scatterApplyOverride"))->isEnabled() == false);
        Click(panel, QStringLiteral("scatterStage"));
        Click(panel, QStringLiteral("scatterPublish"));
        REQUIRE(session.GetAcceptedRevision() == 2);
        REQUIRE(AreEqual(*session.GetAccepted().FindPlacement(target.Identity), authored) == true);
        REQUIRE(session.GetSavedState(0) == SavedScatterState::Current);
        published = GetRoomPlacements(session.GetAccepted(), FIRST_ROOM);

        // Undo removes the publication from the World; the saved placements then no longer regenerate from the
        // overrides, and redo restores the published record.
        const QJsonValue saved = view.Document().Draft().value(WORLD_SCATTER_GENERATION);
        view.Undo();
        CHECK(view.Document().Draft().value(WORLD_SCATTER_GENERATION) != saved);
        CHECK(session.GetSavedState(0) == SavedScatterState::OutOfDate);
        view.Redo();
        REQUIRE(view.Document().Draft().value(WORLD_SCATTER_GENERATION) == saved);
        REQUIRE(session.GetSavedState(0) == SavedScatterState::Current);
        REQUIRE(view.Save());
    }

    // The saved World holds the override and the accepted placements, and the game places exactly them.
    const QByteArray bytes = ReadFile(path);
    RequireGameMatches(PlaceInGame(bytes), published);
    ludus::world_demo::Level level;
    REQUIRE(ludus::world_demo::ReadLevel({bytes.constData(), static_cast<usize>(bytes.size())}, level).Error ==
            ludus::world_demo::LevelError::None);
    REQUIRE(level.ScatterGeneration.OverrideCount == 1);
    CHECK(level.ScatterGeneration.Overrides[0].Rotation == authored.Rotation);

    SECTION("reopening restores the accepted placements and the override")
    {
        WorldWorkspace view;
        view.SetProject(directory.path(), 1);
        REQUIRE(view.Open(path));
        const ScatterGenerationSession& session = view.findChild<WorldScatterPanel*>()->GetSession();
        REQUIRE(session.GetAcceptedRevision() == 1);
        REQUIRE(session.GetSavedState(0) == SavedScatterState::Current);
        const QVector<ScatterPlacement> reopened = GetRoomPlacements(session.GetAccepted(), FIRST_ROOM);
        REQUIRE(reopened.size() == published.size());
        for (qsizetype i = 0; i < published.size(); ++i)
        {
            CHECK(AreEqual(reopened[i], published[i]) == true);
        }
        REQUIRE(session.FindOverrideOrNull(authored.Identity) != nullptr);
        CHECK(AreEqual(*session.FindOverrideOrNull(authored.Identity), authored) == true);
        CHECK(view.Dirty() == false);
    }
    SECTION("a recipe edited outside the Editor leaves the saved placements, reported as out of date")
    {
        // Raising the stones' largest scale changes the recipe, though every saved scale still fits it.
        QByteArray edited = bytes;
        const QByteArray from = QByteArrayLiteral("\"max_scale\":1200");
        REQUIRE(edited.contains(from));
        edited.replace(from, QByteArrayLiteral("\"max_scale\":1250"));
        Write(path, {edited.constData(), static_cast<usize>(edited.size())});
        WorldWorkspace view;
        view.SetProject(directory.path(), 1);
        REQUIRE(view.Open(path));
        WorldScatterPanel& panel = *view.findChild<WorldScatterPanel*>();
        const ScatterGenerationSession& session = panel.GetSession();
        REQUIRE(session.GetAcceptedRevision() == 0);
        REQUIRE(session.GetSavedState(0) == SavedScatterState::OutOfDate);
        CHECK(Find<QLabel>(panel, QStringLiteral("scatterSavedState"))
                  ->text()
                  .contains(QStringLiteral("The game still places them; stage and publish to replace them.")));
        // The game keeps placing the saved accepted placements until the room is published again.
        RequireGameMatches(PlaceInGame(edited), published);
        Click(panel, QStringLiteral("scatterStage"));
        Click(panel, QStringLiteral("scatterPublish"));
        REQUIRE(session.GetSavedState(0) == SavedScatterState::Current);
        REQUIRE(AreEqual(*session.GetAccepted().FindPlacement(authored.Identity), authored) == true);
    }
}

namespace
{
using ludus::foundation::int64;

/// The stones layer of the built-in first room: one stone variant, one candidate per cell.
constexpr ludus::foundation::uint8 STONE_LAYER = 2;
/// Significant digits that print a float64 exactly.
constexpr int32 EXACT_DIGITS = 17;

/// Select these entities in the World's entity list, as clicks do.
void SelectEntities(WorldWorkspace& inoutView, const QStringList& ids)
{
    QTreeWidget* list = Find<QTreeWidget>(inoutView, QStringLiteral("worldEntities"));
    list->clearSelection();
    for (int32 row = 0; row < list->topLevelItemCount(); ++row)
    {
        QTreeWidgetItem* item = list->topLevelItem(row);
        if (ids.contains(item->data(0, Qt::UserRole).toString()) == true)
        {
            list->setCurrentItem(item, 0, QItemSelectionModel::Select);
        }
    }
    REQUIRE(list->selectedItems().size() == ids.size());
}

/// One typed entity inspector field edit.
struct FieldEdit final
{
    /// The edited entity's ID.
    QString Entity;
    /// The field's component and field, as in `transform/x`.
    QString Key;
    /// The typed text.
    QString Value;
};

/// Type a value into an entity inspector field and apply it as one World edit.
void ApplyField(WorldWorkspace& inoutView, const FieldEdit& edit)
{
    SelectEntities(inoutView, {edit.Entity});
    QLineEdit* field = Find<QLineEdit>(*inoutView.window(), QStringLiteral("worldField:") + edit.Key);
    field->setFocus();
    field->selectAll();
    QTest::keyClicks(field, edit.Value);
    REQUIRE(inoutView.Apply() == true);
}

/// The index of a placement in a manifest's output, which a saved override must not depend on.
usize FindOrdinal(const ScatterManifest& manifest, ScatterIdentity identity)
{
    for (usize i = 0; i < manifest.Placements.GetSize(); ++i)
    {
        if (manifest.Placements[i].Identity == identity)
        {
            return i;
        }
    }
    FAIL("Missing scatter placement");
    return 0;
}

/// @brief A clean cook of the rooms: a new session, with an empty cache, generating every room's current recipe
///        and saved overrides, without the saved accepted placements.
ScatterManifest CookClean(const QVector<ludus::world_demo::Level>& levels)
{
    QVector<ludus::world_demo::Level> inputs = levels;
    for (ludus::world_demo::Level& level : inputs)
    {
        level.ScatterGeneration.HasAccepted = false;
        level.ScatterGeneration.PlacementCount = 0;
    }
    const std::unique_ptr<ScatterGenerationSession> clean = std::make_unique<ScatterGenerationSession>();
    usize failed = 0;
    REQUIRE(clean->TrySetRooms({inputs.constData(), static_cast<usize>(inputs.size())}, failed) == true);
    REQUIRE(clean->Stage() == procedural::GenerationStatus::Success);
    for (const procedural::GenerationStageRecord& record : clean->GetTrace())
    {
        REQUIRE(record.Outcome == procedural::GenerationStageOutcome::Executed);
    }
    REQUIRE(clean->Publish() == procedural::GenerationStatus::Success);
    return clean->GetAccepted();
}

/// The session's rooms with their current records, as a clean cook reads them.
QVector<ludus::world_demo::Level> GetSessionLevels(const ScatterGenerationSession& session)
{
    QVector<ludus::world_demo::Level> levels;
    for (usize index = 0; index < session.GetRoomCount(); ++index)
    {
        ludus::world_demo::Level level = session.GetLevel(index);
        ludus::world_demo::RoomScatterGeneration record;
        REQUIRE(session.GetRoomRecord(index, record) == true);
        level.HasScatterGeneration = true;
        level.ScatterGeneration = record;
        levels.append(level);
    }
    return levels;
}

/// The saved Worlds of both rooms, as the game and a clean cook read them.
QVector<ludus::world_demo::Level> ReadSavedLevels(const QString& firstPath)
{
    QVector<ludus::world_demo::Level> levels;
    const QDir folder = QFileInfo(firstPath).dir();
    for (const QString& name : {QStringLiteral("first-room.world.json"), QStringLiteral("second-room.world.json")})
    {
        const QByteArray bytes = ReadFile(folder.filePath(name));
        ludus::world_demo::Level level;
        REQUIRE(ludus::world_demo::ReadLevel({bytes.constData(), static_cast<usize>(bytes.size())}, level).Error ==
                ludus::world_demo::LevelError::None);
        levels.append(level);
    }
    return levels;
}

/// Whether a lattice point lies in a rectangle; the rectangle's maximum edges are exclusive.
bool Contains(const procedural::ScatterRectangle& rectangle, int32 x, int32 y)
{
    return x >= rectangle.MinimumX && x < rectangle.MaximumX && y >= rectangle.MinimumY && y < rectangle.MaximumY;
}

/// The keep-out, in lattice units, that the entity would make if it stood at the placement, widened by one unit.
procedural::ScatterRectangle MakeKeepOutAt(const ScatterPlacement& placement,
                                           const ludus::world_demo::Level& level,
                                           const ludus::world_demo::Recipe& entity)
{
    const ludus::foundation::float64 unitsPerMetre =
        static_cast<ludus::foundation::float64>(level.Scatter.UnitsPerMetre);
    const int32 halfX = static_cast<int32>((static_cast<ludus::foundation::float64>(
                                               entity.HalfExtent.X * entity.Scale.X + level.Scatter.KeepOutMargin)) *
                                           unitsPerMetre) +
                        1;
    const int32 halfY = static_cast<int32>((static_cast<ludus::foundation::float64>(
                                               entity.HalfExtent.Y * entity.Scale.Y + level.Scatter.KeepOutMargin)) *
                                           unitsPerMetre) +
                        1;
    return
    {
        .MinimumX = placement.LatticeX - halfX,
        .MinimumY = placement.LatticeY - halfY,
        .MaximumX = placement.LatticeX + halfX + 1,
        .MaximumY = placement.LatticeY + halfY + 1,
    };
}

/// A level entity by its ID.
const ludus::world_demo::Recipe& FindEntity(const ludus::world_demo::Level& level, std::string_view id)
{
    for (usize i = 0; i < level.EntityCount; ++i)
    {
        if (level.Entities[i].Id.View() == id)
        {
            return level.Entities[i];
        }
    }
    FAIL("Missing level entity");
    return level.Entities[0];
}

/// A lattice coordinate in the metres a transform field takes.
QString ToMetres(int32 lattice, const ludus::world_demo::Level& level)
{
    return QString::number(static_cast<ludus::foundation::float64>(lattice) /
                               static_cast<ludus::foundation::float64>(level.Scatter.UnitsPerMetre),
                           'g',
                           EXACT_DIGITS);
}
} // namespace

TEST_CASE("A saved scatter override follows its placement identity and is named and removed when it is orphaned",
          "[editor][world][world-demo][scatter]")
{
    QTemporaryDir directory;
    const QString path = WriteRooms(directory);
    WorldWorkspace view;
    view.SetProject(directory.path(), 1);
    REQUIRE(view.Open(path));
    WorldScatterPanel& panel = *view.findChild<WorldScatterPanel*>();
    const ScatterGenerationSession& session = panel.GetSession();
    Click(panel, QStringLiteral("scatterStage"));
    Click(panel, QStringLiteral("scatterPublish"));
    const ludus::world_demo::Level level = session.GetLevel(0);
    const ludus::world_demo::Recipe& guard = FindEntity(level, "guard-a");

    // A first-room stone and the nearest other stone, which a keep-out around the first, as the guard makes, leaves
    // free: the same species and variant, so only its identity tells the two apart.
    const ScatterPlacement* targetOrNull = nullptr;
    const ScatterPlacement* similarOrNull = nullptr;
    for (const ScatterPlacement& candidate : session.GetAccepted().Placements)
    {
        if (candidate.Identity.Room != FIRST_ROOM || candidate.Identity.Layer != STONE_LAYER)
        {
            continue;
        }
        const procedural::ScatterRectangle keepOut = MakeKeepOutAt(candidate, level, guard);
        const ScatterPlacement* nearestOrNull = nullptr;
        int64 nearest = 0;
        for (const ScatterPlacement& other : session.GetAccepted().Placements)
        {
            const int64 dx = static_cast<int64>(other.LatticeX) - candidate.LatticeX;
            const int64 dy = static_cast<int64>(other.LatticeY) - candidate.LatticeY;
            if (other.Identity.Room == FIRST_ROOM && other.Identity.Layer == STONE_LAYER &&
                (other.Identity == candidate.Identity) == false && other.Variant == candidate.Variant &&
                (nearestOrNull == nullptr || dx * dx + dy * dy < nearest))
            {
                nearestOrNull = &other;
                nearest = dx * dx + dy * dy;
            }
        }
        if (nearestOrNull != nullptr && Contains(keepOut, nearestOrNull->LatticeX, nearestOrNull->LatticeY) == false)
        {
            targetOrNull = &candidate;
            similarOrNull = nearestOrNull;
            break;
        }
    }
    REQUIRE(targetOrNull != nullptr);
    const ScatterPlacement target = *targetOrNull;
    const ScatterPlacement similar = *similarOrNull;

    // Save a quarter-turn override of the target and publish it.
    SelectPlacement(panel, target.Identity);
    ScatterPlacement authored = target;
    authored.Rotation = static_cast<uint16>((target.Rotation + QUARTER_TURN) % ROTATION_UNITS);
    Find<QSpinBox>(panel, QStringLiteral("scatterOverride:rotation"))->setValue(authored.Rotation);
    Click(panel, QStringLiteral("scatterApplyOverride"));
    Click(panel, QStringLiteral("scatterStage"));
    Click(panel, QStringLiteral("scatterPublish"));
    REQUIRE(session.GetAcceptedRevision() == 2);
    const usize ordinal = FindOrdinal(session.GetAccepted(), target.Identity);

    // A third shrub candidate per cell changes the shrubs, which precede the stones in the output: the target moves
    // in the output, its layer is reused from the cache, and the override still applies to its identity.
    ApplyField(view,
               {
                   .Entity = QStringLiteral("shrubs"),
                   .Key = QStringLiteral("scatter_layer/candidates"),
                   .Value = QStringLiteral("3"),
               });
    REQUIRE(session.GetSavedState(0) == SavedScatterState::Unpublished);
    Click(panel, QStringLiteral("scatterStage"));
    REQUIRE(session.GetCandidate().Status == procedural::GenerationStatus::Success);
    CHECK(GetTraceOutcomes(panel, QStringLiteral("first-room")) ==
          QStringList{QStringLiteral("shrubs: Executed"), QStringLiteral("stones: Cache hit")});
    Click(panel, QStringLiteral("scatterPublish"));
    REQUIRE(session.GetAcceptedRevision() == 3);
    REQUIRE(session.GetSavedState(0) == SavedScatterState::Current);
    CHECK(FindOrdinal(session.GetAccepted(), target.Identity) != ordinal);
    REQUIRE(AreEqual(*session.GetAccepted().FindPlacement(target.Identity), authored) == true);
    REQUIRE(AreEqual(*session.GetAccepted().FindPlacement(similar.Identity), similar) == true);
    RequireSameManifest(CookClean(GetSessionLevels(session)), session.GetAccepted());
    const ScatterManifest accepted = session.GetAccepted();

    QTreeWidget* conflictList = Find<QTreeWidget>(panel, QStringLiteral("scatterConflictList"));
    QTreeWidget* placements = Find<QTreeWidget>(panel, QStringLiteral("scatterPlacements"));
    SECTION("a keep-out over the placement orphans its override, and the similar stone keeps its own values")
    {
        // Moving the guard onto the target makes a keep-out there: the room no longer generates its identity.
        ApplyField(view,
                   {
                       .Entity = QStringLiteral("guard-a"),
                       .Key = QStringLiteral("transform/x"),
                       .Value = ToMetres(target.LatticeX, level),
                   });
        ApplyField(view,
                   {
                       .Entity = QStringLiteral("guard-a"),
                       .Key = QStringLiteral("transform/y"),
                       .Value = ToMetres(target.LatticeY, level),
                   });
        Click(panel, QStringLiteral("scatterStage"));
        REQUIRE(session.GetCandidate().Status == procedural::GenerationStatus::ConstraintFailed);
        REQUIRE(conflictList->topLevelItemCount() == 1);
        CHECK(conflictList->topLevelItem(0)->text(0) == panel.DescribePlacement(target.Identity));
        CHECK(conflictList->topLevelItem(0)->text(0).startsWith(QStringLiteral("first-room · stones · cell")));
        CHECK(conflictList->topLevelItem(0)->text(3).startsWith(QStringLiteral("Inside keep-out")));
        // The similar stone is generated with its own values; it does not receive the orphaned rotation.
        const ScatterPlacement* stagedOrNull = session.GetCandidate().Manifest.FindPlacement(similar.Identity);
        REQUIRE(stagedOrNull != nullptr);
        CHECK(AreEqual(*stagedOrNull, similar) == true);
        CHECK(session.GetCandidate().Manifest.FindPlacement(target.Identity) == nullptr);
    }
    SECTION("removing its layer orphans the override, which can still be removed")
    {
        SelectEntities(view, {QStringLiteral("stones"), QStringLiteral("stone")});
        QTimer::singleShot(0, []() {
            QMessageBox* confirmation = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            REQUIRE(confirmation != nullptr);
            QPushButton* removeOrNull = confirmation->findChild<QPushButton*>(QStringLiteral("worldDeleteConfirm"));
            REQUIRE(removeOrNull != nullptr);
            removeOrNull->click();
        });
        Find<QAction>(view, QStringLiteral("worldDelete"))->trigger();
        REQUIRE(session.FindLayerOrNull({ .Room = FIRST_ROOM, .Layer = STONE_LAYER }) == nullptr);
        // The saved stones no longer fit the recipe, so the game would refuse the room until it is published.
        CHECK(session.GetSavedState(0) == SavedScatterState::Unloadable);
        Click(panel, QStringLiteral("scatterStage"));
        REQUIRE(session.GetCandidate().Status == procedural::GenerationStatus::ConstraintFailed);
        REQUIRE(conflictList->topLevelItemCount() == 1);
        CHECK(conflictList->topLevelItem(0)->text(0) == panel.DescribePlacement(target.Identity));
        CHECK(
            conflictList->topLevelItem(0)->text(0).startsWith(QStringLiteral("first-room · layer 2 (removed) · cell")));
        CHECK(conflictList->topLevelItem(0)->text(3) == QStringLiteral("Its layer was removed"));
        CHECK(session.GetCandidate().Manifest.FindPlacement(similar.Identity) == nullptr);
    }
    // The accepted placements stay until a valid publication.
    REQUIRE(session.GetAcceptedRevision() == 3);
    RequireSameManifest(accepted, session.GetAccepted());

    // Selecting the conflict selects its placement; removing the override there is the repair.
    conflictList->setCurrentItem(conflictList->topLevelItem(0));
    REQUIRE(placements->currentItem() != nullptr);
    CHECK(placements->currentItem()->data(0, Qt::UserRole).toULongLong() ==
          procedural::PackScatterScope(target.Identity));
    CHECK(Find<QPushButton>(panel, QStringLiteral("scatterApplyOverride"))->isEnabled() ==
          (session.FindLayerOrNull({ .Room = FIRST_ROOM, .Layer = STONE_LAYER }) != nullptr));
    Click(panel, QStringLiteral("scatterRemoveOverride"));
    REQUIRE(session.FindOverrideOrNull(target.Identity) == nullptr);
    Click(panel, QStringLiteral("scatterStage"));
    REQUIRE(session.GetCandidate().Status == procedural::GenerationStatus::Success);
    Click(panel, QStringLiteral("scatterPublish"));
    REQUIRE(session.GetAcceptedRevision() == 4);
    REQUIRE(session.GetSavedState(0) == SavedScatterState::Current);
    REQUIRE(view.Save());

    // The published manifest, the saved World and the game's placements all equal a clean cook of the saved rooms.
    const QVector<ludus::world_demo::Level> saved = ReadSavedLevels(path);
    REQUIRE(saved[0].ScatterGeneration.OverrideCount == 0);
    const ScatterManifest clean = CookClean(saved);
    RequireSameManifest(clean, session.GetAccepted());
    RequireGameMatches(PlaceInGame(ReadFile(path)), GetRoomPlacements(clean, FIRST_ROOM));
}

namespace
{
/// The quality list's row of a room's layer, as the list names it.
QTreeWidgetItem* FindQualityRow(const QTreeWidget& quality, const QString& layer)
{
    for (int32 row = 0; row < quality.topLevelItemCount(); ++row)
    {
        if (quality.topLevelItem(row)->text(0) == layer)
        {
            return quality.topLevelItem(row);
        }
    }
    FAIL("no quality row for the layer");
    return nullptr;
}

const procedural::ScatterQualityComparison&
FindQuality(const ScatterGenerationSession& session, uint16 room, ludus::foundation::uint8 layer)
{
    for (const procedural::ScatterQualityComparison& comparison : session.GetQuality())
    {
        if (comparison.Room == room && comparison.Layer == layer)
        {
            return comparison;
        }
    }
    FAIL("no quality comparison for the layer");
    return session.GetQuality()[0];
}
} // namespace

TEST_CASE("Scatter tab sets each layer's decision counts beside the candidate's and names a changed placement's rule",
          "[editor][world][world-demo][scatter]")
{
    QTemporaryDir directory;
    const QString path = WriteRooms(directory);
    WorldWorkspace view;
    view.SetProject(directory.path(), 1);
    REQUIRE(view.Open(path));
    WorldScatterPanel& panel = *view.findChild<WorldScatterPanel*>();
    const ScatterGenerationSession& session = panel.GetSession();
    QTreeWidget* quality = Find<QTreeWidget>(panel, QStringLiteral("scatterQuality"));
    Click(panel, QStringLiteral("scatterStage"));
    REQUIRE(session.GetCandidate().Revision == 1);
    Click(panel, QStringLiteral("scatterPublish"));
    REQUIRE(session.GetAcceptedRevision() == 1);
    // Without a pending candidate there is nothing to compare.
    REQUIRE(quality->isHidden() == true);
    const ScatterManifest accepted = session.GetAccepted();
    const ludus::world_demo::Level level = session.GetLevel(0);
    const ScatterPlacement* targetOrNull = nullptr;
    for (const ScatterPlacement& placement : accepted.Placements)
    {
        if (placement.Identity.Room == FIRST_ROOM && placement.Identity.Layer == STONE_LAYER)
        {
            targetOrNull = &placement;
            break;
        }
    }
    REQUIRE(targetOrNull != nullptr);
    const ScatterPlacement target = *targetOrNull;

    // Moving a guard onto a stone makes a keep-out there; the candidate counts it, layer by layer.
    ApplyField(view,
               {
                   .Entity = QStringLiteral("guard-a"),
                   .Key = QStringLiteral("transform/x"),
                   .Value = ToMetres(target.LatticeX, level),
               });
    ApplyField(view,
               {
                   .Entity = QStringLiteral("guard-a"),
                   .Key = QStringLiteral("transform/y"),
                   .Value = ToMetres(target.LatticeY, level),
               });
    Click(panel, QStringLiteral("scatterStage"));
    REQUIRE(session.GetCandidate().Status == procedural::GenerationStatus::Success);
    REQUIRE(session.GetCandidate().Revision == 2);
    REQUIRE(quality->isHidden() == false);
    REQUIRE(static_cast<usize>(quality->topLevelItemCount()) == session.GetQuality().GetSize());

    const procedural::ScatterQualityComparison& stones = FindQuality(session, FIRST_ROOM, STONE_LAYER);
    REQUIRE(stones.Accepted.Source == procedural::ScatterEvidenceSource::Executed);
    REQUIRE(stones.Accepted.Revision == 1);
    REQUIRE(stones.Candidate.Source == procedural::ScatterEvidenceSource::Executed);
    REQUIRE(stones.Candidate.Revision == 2);
    // The guard leaves its old keep-out as it enters the new one, so the counts by rule need not move; the changed
    // identities show where the layer's quality changed.
    REQUIRE(stones.IdentityCount > 0);
    REQUIRE(stones.Candidate.Counts.Candidates == stones.Accepted.Counts.Candidates);
    QTreeWidgetItem* stoneRow = FindQualityRow(*quality, QStringLiteral("first-room · stones"));
    CHECK(stoneRow->text(1) == DescribeScatterEvidence(stones.Accepted));
    CHECK(stoneRow->text(1).endsWith(QStringLiteral("— ran in candidate 1")));
    CHECK(stoneRow->text(2) == DescribeScatterEvidence(stones.Candidate));
    CHECK(stoneRow->text(2).endsWith(QStringLiteral("— ran in candidate 2")));
    // The second room's layers are reused from the first run, which the list names as their origin.
    const procedural::ScatterQualityComparison& sibling = FindQuality(session, SECOND_ROOM, 1);
    REQUIRE(sibling.Candidate.Source == procedural::ScatterEvidenceSource::Reused);
    const ludus::world_demo::Level& second = session.GetLevel(1);
    REQUIRE(second.Scatter.Layers[0].Layer == sibling.Layer);
    const QString siblingLayer = QString::fromUtf8(second.Scatter.Layers[0].Id.View().data(),
                                                   static_cast<qsizetype>(second.Scatter.Layers[0].Id.View().size()));
    CHECK(FindQualityRow(*quality, QStringLiteral("second-room · ") + siblingLayer)
              ->text(2)
              .endsWith(QStringLiteral("— reused from candidate 1")));

    // The removed stone is listed under its layer with the stage and rule that removed it.
    const qulonglong packed = procedural::PackScatterScope(target.Identity);
    QTreeWidgetItem* changedOrNull = nullptr;
    for (int32 child = 0; child < stoneRow->childCount(); ++child)
    {
        if (stoneRow->child(child)->data(0, Qt::UserRole).toULongLong() == packed)
        {
            changedOrNull = stoneRow->child(child);
        }
    }
    REQUIRE(changedOrNull != nullptr);
    CHECK(changedOrNull->text(0) == panel.DescribePlacement(target.Identity));
    CHECK(changedOrNull->text(1).startsWith(QStringLiteral("Removed at the eligibility stage: inside keep-out")));
    // Selecting it shows its rule and selects its placement.
    quality->setCurrentItem(changedOrNull);
    const QLabel* detail = Find<QLabel>(panel, QStringLiteral("scatterQualityDetail"));
    CHECK(detail->text() == panel.DescribePlacement(target.Identity) + QStringLiteral(": ") + changedOrNull->text(1));
    QTreeWidget* placements = Find<QTreeWidget>(panel, QStringLiteral("scatterPlacements"));
    REQUIRE(placements->currentItem() != nullptr);
    CHECK(placements->currentItem()->data(0, Qt::UserRole).toULongLong() == packed);

    // Rejecting keeps the accepted placements, which the saved World still holds and the game places.
    Click(panel, QStringLiteral("scatterReject"));
    REQUIRE(quality->isHidden() == true);
    REQUIRE(session.GetAcceptedRevision() == 1);
    RequireSameManifest(accepted, session.GetAccepted());
    REQUIRE(view.Save());
    RequireGameMatches(PlaceInGame(ReadFile(path)), GetRoomPlacements(accepted, FIRST_ROOM));
}

TEST_CASE("Courtyard links checks to clearance and forgets the old revision on repair",
          "[editor][world][world-demo][scatter]")
{
    QWidget owner;
    QDialog* preview = CreateBuildingPreview(owner);
    preview->show();
    QApplication::processEvents();
    QListWidget* checks = Find<QListWidget>(*preview, QStringLiteral("buildingChecks"));
    QTableWidget* grid = Find<QTableWidget>(*preview, QStringLiteral("buildingCandidate"));
    QLabel* selection = Find<QLabel>(*preview, QStringLiteral("buildingSelection"));
    QPushButton* publish = Find<QPushButton>(*preview, QStringLiteral("buildingPublish"));
    QComboBox* example = Find<QComboBox>(*preview, QStringLiteral("buildingExample"));
    REQUIRE(checks->count() == 6);
    CHECK(publish->isEnabled() == false);
    checks->setCurrentRow(0);
    CHECK(selection->text().contains(QStringLiteral("Blocked")) == true);
    CHECK(selection->text().contains(QStringLiteral("pages -1 to 0")) == true);
    const auto clickCell = [grid](int row, int column) {
        QTest::mouseClick(grid->viewport(),
                          Qt::LeftButton,
                          Qt::NoModifier,
                          grid->visualRect(grid->model()->index(row, column)).center());
    };
    clickCell(2, 5);
    CHECK(checks->currentRow() == 1);
    CHECK(selection->text().contains(QStringLiteral("Pending")) == true);
    QLabel* trial = Find<QLabel>(*preview, QStringLiteral("buildingTrial"));
    REQUIRE(trial->text().contains(QStringLiteral("obstructed cell")) == true);
    clickCell(0, 7);
    CHECK(trial->text().contains(QStringLiteral("ms")) == false);
    clickCell(1, 8);
    CHECK(trial->text().contains(QStringLiteral("Linked")) == true);
    CHECK(trial->text().contains(QStringLiteral("1 wrong selection")) == true);
    QCheckBox* linked = Find<QCheckBox>(*preview, QStringLiteral("buildingLinked"));
    linked->setChecked(false);
    REQUIRE(checks->currentRow() == -1);
    checks->setCurrentRow(0);
    checks->setCurrentRow(1);
    CHECK(selection->text().isEmpty() == true);
    clickCell(1, 8);
    CHECK(checks->currentRow() == 1);
    CHECK(trial->text().contains(QStringLiteral("List")) == true);
    CHECK(trial->text().contains(QStringLiteral("0 wrong selections")) == true);
    CHECK(trial->text().contains(QStringLiteral("Linked")) == true);
    linked->setChecked(true);
    checks->setCurrentRow(0);
    example->setCurrentIndex(1);
    CHECK(checks->currentRow() == -1);
    CHECK(selection->text().isEmpty() == true);
    REQUIRE(publish->isEnabled() == true);
    publish->click();
    CHECK(publish->isEnabled() == false);
    QLabel* status = Find<QLabel>(*preview, QStringLiteral("buildingStatus"));
    example->setCurrentText(QStringLiteral("Misalign loop ports"));
    CHECK(status->text().contains(QStringLiteral("Ports 13 and 15")) == true);
    example->setCurrentText(QStringLiteral("Learn from disconnected rooms"));
    CHECK(status->text().contains(QStringLiteral("room 5 is unreachable")) == true);
    example->setCurrentText(QStringLiteral("Skip a route step"));
    CHECK(status->text().contains(QStringLiteral("Invalid route step at (8, 1)")) == true);
    CHECK(publish->isEnabled() == false);
}

TEST_CASE("The regional trial names the boundary to repair and keeps the accepted World",
          "[editor][world][world-demo][scatter]")
{
    QWidget owner;
    QDialog* preview = CreateRegionPreview(owner);
    preview->show();
    QApplication::processEvents();
    QComboBox* example = Find<QComboBox>(*preview, QStringLiteral("regionExample"));
    QCheckBox* eastFirst = Find<QCheckBox>(*preview, QStringLiteral("regionEastFirst"));
    QCheckBox* hold = Find<QCheckBox>(*preview, QStringLiteral("regionHold"));
    QPushButton* restore = Find<QPushButton>(*preview, QStringLiteral("regionRestore"));
    QPushButton* publish = Find<QPushButton>(*preview, QStringLiteral("regionPublish"));
    QLabel* status = Find<QLabel>(*preview, QStringLiteral("regionStatus"));
    QTableWidget* candidate = Find<QTableWidget>(*preview, QStringLiteral("regionCandidate"));
    QTableWidget* world = Find<QTableWidget>(*preview, QStringLiteral("regionWorld"));
    constexpr int NEAR_ROW = 9;
    constexpr int FAR_ROW = 13;
    constexpr int LAST_ROW = 15;
    constexpr int WEST_COLUMN = 15;
    constexpr int EAST_COLUMN = 16;
    const QString road = QStringLiteral("•");
    REQUIRE(status->text().contains(QStringLiteral("Accepted candidate")) == true);
    REQUIRE(world->item(NEAR_ROW, EAST_COLUMN)->text() == road);
    // Every row fits without scrolling.
    CHECK(candidate->visualItemRect(candidate->item(LAST_ROW, 0)).bottom() < candidate->viewport()->height());

    for (const bool isEastFirst : {false, true})
    {
        eastFirst->setChecked(isEastFirst);
        example->setCurrentText(QStringLiteral("Leave no common crossing"));
        CHECK(publish->isEnabled() == false);
        CHECK(status->text().contains(QStringLiteral("Tiles 0 and 1 have no common crossing")) == true);
        CHECK(status->text().contains(QStringLiteral("The west can use 1 and the east can use 2")) == true);
        CHECK(candidate->item(NEAR_ROW, EAST_COLUMN)->toolTip().contains(QStringLiteral("closed")) == true);
        CHECK(candidate->item(FAR_ROW, WEST_COLUMN)->toolTip().contains(QStringLiteral("closed")) == true);
        CHECK(candidate->item(NEAR_ROW, WEST_COLUMN)->toolTip().contains(QStringLiteral("closed")) == false);
        CHECK(world->item(NEAR_ROW, EAST_COLUMN)->text() == road);
        restore->click();
        CHECK(publish->isEnabled() == true);
    }

    example->setCurrentText(QStringLiteral("Leave one common crossing"));
    CHECK(status->text().contains(QStringLiteral("Crossing 2 suits both tiles")) == true);
    hold->setChecked(true);
    CHECK(status->text().contains(QStringLiteral("Waiting for tile 0")) == true);
    CHECK(publish->isEnabled() == false);
    CHECK(world->item(NEAR_ROW, EAST_COLUMN)->text() == road);
    hold->setChecked(false);
    REQUIRE(publish->isEnabled() == true);
    publish->click();
    CHECK(world->item(NEAR_ROW, EAST_COLUMN)->text() != road);
    CHECK(world->item(FAR_ROW, EAST_COLUMN)->text() == road);

    const auto expect = [&](const QString& name, const QString& message) {
        example->setCurrentText(name);
        CHECK(status->text().contains(message) == true);
        CHECK(publish->isEnabled() == false);
        CHECK(world->item(FAR_ROW, EAST_COLUMN)->text() == road);
    };
    expect(QStringLiteral("Cut off the western junction"), QStringLiteral("cannot reach junction 3 at (8, 7)"));
    expect(QStringLiteral("Widen lots, landmark by lot"), QStringLiteral("No lot matches assignment 8 at anchor 7"));
    expect(QStringLiteral("Two equal landmark lots"), QStringLiteral("Several lots match assignment 8 at anchor 7"));
    expect(QStringLiteral("No matching landmark lot"), QStringLiteral("No lot matches assignment 8 at anchor 7"));
    expect(QStringLiteral("Shorten the street"), QStringLiteral("0 of the required edges on street 5"));
    expect(QStringLiteral("Draw a lot over the notch"), QStringLiteral("leaves the block at (18, 2)"));
}
