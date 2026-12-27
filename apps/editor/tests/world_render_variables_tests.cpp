// Render variables created from World fields, without a GPU: which World they follow and what World says when the
// project has no graph that can use them.
#include "internal/render_logic_sources.h"
#include "internal/render_script_controller.h"
#include "internal/renderer_workspace.h"
#include "internal/world_workspace.h"
#include "render_script_fixture.h"

#include <ludus/foundation/base/types.h>

#include <QAction>
#include <QContextMenuEvent>
#include <QDir>
#include <QJsonObject>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <catch2/catch_test_macros.hpp>

using namespace ludus::editor;
using namespace ludus::editor::render_script_tests;
using ludus::foundation::float64;

namespace
{
const QString STARTER_WORLD = QStringLiteral("authoring/starter.world.json");
const QString LAMP = QStringLiteral("starter.cube");
const QString INTENSITY_FIELD = QStringLiteral("worldField:light/intensity");
constexpr float64 APPLIED_INTENSITY = 100;
constexpr float64 TYPED_INTENSITY = 7;

struct LitWorld final
{
    QTemporaryDir Folder;
    QDir Project;
    RendererWorkspace Renderer;
    WorldWorkspace World;

    LitWorld() : Project(QFileInfo(Folder.path()).canonicalFilePath()), Renderer({})
    {
        for (const QString& name : {STARTER_WORLD, QStringLiteral("authoring/world.schema.json")})
        {
            WriteFixture(Project.filePath(name),
                         ReadFixture(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/examples/live-edit-game/") + name));
        }
        Renderer.SetProject(Project.path(), 1);
        World.UseProjectGraph(Renderer);
        World.SetProject(Project.path(), 1);
        REQUIRE(World.Open(Project.filePath(STARTER_WORLD)) == true);
        World.show();
        REQUIRE(World.SelectEntity(LAMP) == true);
        QAction* lightOrNull = World.window()->findChild<QAction*>(QStringLiteral("worldAttach:light"));
        REQUIRE(lightOrNull != nullptr);
        lightOrNull->trigger();
        REQUIRE(GetFollowedIntensity() == APPLIED_INTENSITY);
    }
    [[nodiscard]] QLineEdit& GetField()
    {
        QLineEdit* fieldOrNull = World.window()->findChild<QLineEdit*>(INTENSITY_FIELD);
        REQUIRE(fieldOrNull != nullptr);
        return *fieldOrNull;
    }
    /// The light intensity that the graph's variables read.
    [[nodiscard]] float64 GetFollowedIntensity()
    {
        for (const QJsonObject& entity : GetRenderLogicEntities(Renderer.GetRenderScripts().GetWorld()))
        {
            for (const RenderLogicEntityField& field : GetRenderLogicEntityFields(entity))
            {
                if (GetRenderLogicEntityKey(entity) == LAMP && field.Component == QStringLiteral("light") &&
                    field.Field == QStringLiteral("intensity"))
                {
                    return field.Value;
                }
            }
        }
        return 0;
    }
    void Type(float64 value)
    {
        GetField().selectAll();
        QTest::keyClicks(&GetField(), QString::number(value));
    }
    void Click(const char* name)
    {
        QPushButton* buttonOrNull = World.window()->findChild<QPushButton*>(QString::fromLatin1(name));
        REQUIRE(buttonOrNull != nullptr);
        buttonOrNull->click();
    }
};
} // namespace

TEST_CASE("Render variables follow the unapplied World edit that the viewport draws", "[editor][render-logic][world]")
{
    LitWorld world;
    const auto isFollowing = [&world](float64 value) {
        return QTest::qWaitFor([&world, value]() { return world.GetFollowedIntensity() == value; },
                               CHECK_TIMEOUT_MILLISECONDS);
    };
    world.Type(TYPED_INTENSITY);
    REQUIRE(isFollowing(TYPED_INTENSITY) == true);
    CHECK(world.GetField().text() == QString::number(TYPED_INTENSITY));
    // Resetting the fields draws the applied World again.
    world.Click("worldReset");
    CHECK(world.GetFollowedIntensity() == APPLIED_INTENSITY);
    world.Type(TYPED_INTENSITY);
    REQUIRE(isFollowing(TYPED_INTENSITY) == true);
    world.Click("worldApply");
    CHECK(world.GetFollowedIntensity() == TYPED_INTENSITY);
}

TEST_CASE("Create Render Variable explains in World why the project cannot use one", "[editor][render-logic][world]")
{
    LitWorld world;
    QString problem;
    QTimer::singleShot(0, &world.World, [&world, &problem]() {
        QLineEdit& field = world.GetField();
        QContextMenuEvent event(QContextMenuEvent::Keyboard, QPoint(1, 1), field.mapToGlobal(QPoint(1, 1)));
        QApplication::sendEvent(&field, &event);
        QMenu* menuOrNull = field.findChild<QMenu*>(QStringLiteral("worldFieldMenu"));
        REQUIRE(menuOrNull != nullptr);
        QAction* createOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("worldCreateRenderVariable"));
        REQUIRE(createOrNull != nullptr);
        REQUIRE(createOrNull->isEnabled() == true);
        QTimer::singleShot(0, &world.World, [&world, &problem]() {
            QMessageBox* boxOrNull = world.World.findChild<QMessageBox*>(QStringLiteral("worldRenderVariableProblem"));
            REQUIRE(boxOrNull != nullptr);
            problem = boxOrNull->text();
            boxOrNull->reject();
        });
        menuOrNull->close();
        createOrNull->trigger();
    });
    REQUIRE(QTest::qWaitFor([&problem]() { return problem.isEmpty() == false; }, CHECK_TIMEOUT_MILLISECONDS) == true);
    CHECK(problem.contains(QStringLiteral("open a project graph package")) == true);
}
