#pragma once

// A project with the committed neutral adult, a World that holds one, and its opened workspace.

#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/controller.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"
#include "internal/world_human.h"
#include "internal/world_human_cook.h"
#include "internal/world_human_picker.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QPixmap>
#include <QPushButton>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor::human_tests
{
using namespace Qt::StringLiterals;

/// The human's folder inside the project of these tests.
inline constexpr QLatin1StringView HUMAN_FOLDER("humans/neutral");
inline constexpr foundation::int32 CAPTURE_WIDTH_PIXELS = 1500;
inline constexpr foundation::int32 CAPTURE_HEIGHT_PIXELS = 950;
/// Each picture cooks a human, which takes seconds on a loaded machine.
inline constexpr foundation::int32 PICTURE_WAIT_MILLISECONDS = 120000;
/// Pixels per side of a test picture.
inline constexpr foundation::int32 PICTURE_SIDE = 160;

/// A project that holds a copy of the committed neutral adult.
struct HumanProject final
{
    HumanProject()
    {
        REQUIRE(Directory.isValid() == true);
        Root = QFileInfo(Directory.path()).canonicalFilePath();
        const QDir source(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/scenes/characters/neutral-human"));
        QDirIterator files(source.path(), QDir::Files, QDirIterator::Subdirectories);
        while (files.hasNext() == true)
        {
            const QString file = files.next();
            const QString copy = GetPath(source.relativeFilePath(file));
            REQUIRE(QDir().mkpath(QFileInfo(copy).path()) == true);
            REQUIRE(QFile::copy(file, copy) == true);
        }
    }
    [[nodiscard]] QString GetPath(const QString& file) const
    {
        return QDir(Root).filePath(HUMAN_FOLDER + u'/' + file);
    }
    QTemporaryDir Directory;
    QString Root;
};

[[nodiscard]] inline HumanHairLibrary LoadLibrary(const HumanProject& project)
{
    HumanHairLibrary library;
    QString error;
    const bool isLoaded = HumanHairLibrary::Load(project.Root, HUMAN_FOLDER, library, error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    return library;
}

[[nodiscard]] inline HumanRecipe MakeRecipe(const HumanProject& project)
{
    HumanRecipe recipe;
    QString error;
    const bool isMade = MakeInitialHumanRecipe(project.Root, HUMAN_FOLDER, recipe, error);
    INFO(error.toStdString());
    REQUIRE(isMade == true);
    return recipe;
}

[[nodiscard]] inline HumanHairPick& GetPick(HumanRecipe& inoutRecipe, content::procedural::HumanHairRegion region)
{
    return inoutRecipe.Hair[static_cast<foundation::usize>(region)];
}

/// The bob with every other region as a new human has it.
[[nodiscard]] inline HumanRecipe MakeBobRecipe(const HumanProject& project, bool isLocked)
{
    HumanRecipe recipe =
        LoadLibrary(project).WithStyle(MakeRecipe(project), content::procedural::HumanHairRegion::Scalp, u"bob"_s);
    GetPick(recipe, content::procedural::HumanHairRegion::Scalp).IsLocked = isLocked;
    return recipe;
}

[[nodiscard]] inline QStringList GetActions(const HumanProposal& proposal)
{
    QStringList actions;
    for (const HumanRepair& repair : proposal.Repairs)
    {
        actions.append(repair.Action);
    }
    return actions;
}

[[nodiscard]] inline WorldDocument MakeHumanWorld(const HumanRecipe& recipe, QString& outId)
{
    WorldDocument world;
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    const bool hasSchema = world.LoadSchema(schema, error);
    INFO(error.toStdString());
    REQUIRE(hasSchema == true);
    REQUIRE(world.New(error) == true);
    const bool isCreated =
        CreateWorldObject(world, tests::MakeFixedEntropySource(), QStringLiteral("Generated Human"), outId, error);
    INFO(error.toStdString());
    REQUIRE(isCreated == true);
    QJsonObject components = world.Entity(outId).value(u"components"_s).toObject();
    components.insert(GetGeneratedHumanComponentId(), MakeHumanComponent(recipe));
    const bool isEdited = world.Edit(outId, components, QStringLiteral("Mina"), error);
    INFO(error.toStdString());
    REQUIRE(isEdited == true);
    return world;
}

[[nodiscard]] inline HumanRecipe ReadStored(const WorldDocument& world, const QString& id)
{
    return ReadHumanRecipe(
        world.Entity(id).value(u"components"_s).toObject().value(GetGeneratedHumanComponentId()).toObject());
}

inline void SetRecipe(WorldDocument& inoutWorld, const QString& id, const HumanRecipe& recipe)
{
    const QJsonObject entity = inoutWorld.Entity(id);
    QJsonObject components = entity.value(u"components"_s).toObject();
    components.insert(GetGeneratedHumanComponentId(), MakeHumanComponent(recipe));
    QString error;
    REQUIRE(inoutWorld.Edit(id, components, entity.value(u"name"_s).toString(), error) == true);
}

[[nodiscard]] inline RenderScene
LoadScene(const HumanProject& project, const WorldDocument& world, const WorldHumanCache& previous = {})
{
    RenderScene scene;
    QString error;
    const bool isLoaded = RenderScene::Load(project.Root, world, scene, error, false, {}, {}, previous);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    return scene;
}

/// The opened World of one human, with its Properties and hair pictures.
struct HumanJourney final
{
    HumanJourney(const HumanProject& project, const HumanRecipe& recipe) : Workspace(makeTools(), nullptr)
    {
        WorldDocument world = MakeHumanWorld(recipe, Id);
        tests::SequentialEntropy entropy;
        QString error;
        REQUIRE(CreateWorldObject(world,
                                  tests::MakeSequentialEntropySource(entropy),
                                  QStringLiteral("Cube"),
                                  OtherId,
                                  error) == true);
        Path = QDir(project.Root).filePath(u"mina.world.json"_s);
        QFile file(Path);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        const QByteArray bytes = world.Encode();
        REQUIRE(file.write(bytes) == bytes.size());
        file.close();
        Workspace.SetProject(project.Root, 1);
        REQUIRE(Workspace.Open(Path) == true);
        REQUIRE(Workspace.SelectEntity(Id) == true);
        Workspace.resize(CAPTURE_WIDTH_PIXELS, CAPTURE_HEIGHT_PIXELS);
        Workspace.show();
        WaitIdle();
    }
    void WaitIdle()
    {
        REQUIRE(QTest::qWaitFor([this]() { return Workspace.CanSave(); }) == true);
    }
    [[nodiscard]] HumanRecipe GetStored()
    {
        return ReadStored(Workspace.Document(), Id);
    }
    [[nodiscard]] HumanHairPick GetStoredPick(content::procedural::HumanHairRegion region)
    {
        HumanRecipe recipe = GetStored();
        return GetPick(recipe, region);
    }
    /// Open the pictures from Properties.
    [[nodiscard]] WorldHumanPicker& OpenPicker()
    {
        QPushButton* openOrNull = Workspace.findChild<QPushButton*>(u"humanPictures"_s);
        REQUIRE(openOrNull != nullptr);
        openOrNull->click();
        WorldHumanPicker* pickerOrNull = Workspace.findChild<WorldHumanPicker*>();
        REQUIRE(pickerOrNull != nullptr);
        REQUIRE(pickerOrNull->isVisible() == true);
        return *pickerOrNull;
    }
    /// Save the picker with every picture drawn, when captures are asked for.
    static void Capture(WorldHumanPicker& inoutPicker, const QString& name)
    {
        const QString captures = qEnvironmentVariable("LUDUS_HUMAN_CAPTURE");
        if (captures.isEmpty() == true)
        {
            return;
        }
        WaitForPictures(inoutPicker);
        // An inactive window draws its marked tab like the others.
        inoutPicker.raise();
        inoutPicker.activateWindow();
        static_cast<void>(QTest::qWaitForWindowActive(&inoutPicker));
        CHECK(inoutPicker.grab().save(QDir(captures).filePath(name)) == true);
    }
    static void WaitForPictures(const WorldHumanPicker& picker)
    {
        REQUIRE(QTest::qWaitFor([&picker]() { return picker.HasEveryPicture(); }, PICTURE_WAIT_MILLISECONDS) == true);
    }
    QString Id;
    /// An entity that is not a human.
    QString OtherId;
    QString Path;
    WorldWorkspace Workspace;

private:
    [[nodiscard]] static ToolingPaths makeTools()
    {
        ToolingPaths tools;
        tools.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
        return tools;
    }
};
} // namespace ludus::editor::human_tests
