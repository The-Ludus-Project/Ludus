// The body and face of a Generated Human in World: control changes, the face lock, people of a roster, repairs, and the
// choices surviving undo, redo, save and reopen. The shapes themselves are covered by the character module's tests.

#include "internal/builtin_world.h"
#include "internal/render_panel.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"
#include "internal/world_human.h"
#include "internal/world_human_files.h"
#include "internal/world_human_panel.h"
#include "internal/world_human_repair.h"
#include "internal/world_human_roster.h"
#include "internal/world_human_shape.h"
#include "internal/world_workspace.h"
#include "render_dialog_fixture.h"
#include "world_human_fixture.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

#include <QAbstractButton>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPixmap>
#include <QPoint>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QTest>
#include <QToolButton>
#include <QWindow>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;
using namespace human_tests;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using render_script_tests::Find;
using render_script_tests::OnNextModal;

/// A roster cooks several bodies, faces and skins.
constexpr int32 ROSTER_WAIT_MILLISECONDS = 120000;
constexpr int32 COOK_WAIT_MILLISECONDS = 60000;
constexpr QLatin1StringView MARKET("rosters/market.json");

HumanShapeLibrary LoadShape(const HumanProject& project)
{
    HumanShapeLibrary library;
    QString error;
    const bool isLoaded = HumanShapeLibrary::Load(project.Root, HUMAN_FOLDER, library, error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    return library;
}

/// Everything a World stores of a human's body, face and roster, changed from a new human.
HumanRecipe MakeShapedRecipe(const HumanProject& project)
{
    HumanRecipe recipe = MakeRecipe(project);
    recipe.Build = u"builds/tall.json"_s;
    recipe.BuildChanges = {{u"muscularity"_s, 0.5}, {u"leg-length"_s, -0.25}};
    recipe.Face = u"faces/b.json"_s;
    recipe.FaceChanges = {{u"nose-length"_s, -0.375}};
    recipe.IsFaceLocked = true;
    recipe.Roster = MARKET;
    recipe.RosterPerson = u"22"_s;
    return recipe;
}

WorldDocument Reopen(const QByteArray& bytes)
{
    WorldDocument reopened;
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    REQUIRE(reopened.LoadSchema(schema, error) == true);
    const bool isLoaded = reopened.Load(bytes, error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    return reopened;
}

/// The top of the human, in metres above its feet.
float32 GetHeight(const RenderScene& scene)
{
    float32 height = 0;
    for (const PreviewObject& object : scene.Objects)
    {
        if (object.IsHumanPart == false)
        {
            continue;
        }
        for (const foundation::math::Vector3& position : scene.Meshes[object.Mesh].Positions)
        {
            height = foundation::math::Max(height, position.Y);
        }
    }
    return height;
}

void WriteFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

QByteArray ReadMarket(const HumanProject& project)
{
    QFile file(project.GetPath(MARKET));
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

/// The fixture roster with one part of its text replaced.
QByteArray EditMarket(const HumanProject& project, const QByteArray& before, const QByteArray& after)
{
    QByteArray market = ReadMarket(project);
    INFO(before.toStdString());
    REQUIRE(market.count(before) == 1);
    return market.replace(before, after);
}

const HumanRosterChoice& FindPerson(const HumanRosterResult& result, const QString& name)
{
    for (const HumanRosterChoice& choice : result.People)
    {
        if (choice.Member.Name == name)
        {
            return choice;
        }
    }
    FAIL("No one is named " << name.toStdString());
    return result.People.first();
}

bool IsAlwaysWanted()
{
    return true;
}

void CheckRepairsCook(const HumanProject& project, const HumanProposal& failed)
{
    for (const HumanRepair& repair : failed.Repairs)
    {
        const HumanProposal repaired = FindHumanRepairs(project.Root, repair.Recipe, IsAlwaysWanted);
        INFO(repair.Action.toStdString() << ": " << repaired.Problem.toStdString());
        CHECK(repaired.Problem.isEmpty() == true);
    }
}

/// Uses the panel as a person does.
struct ShapeJourney final
{
    ShapeJourney(const HumanProject& project, const HumanRecipe& recipe) : Journey(project, recipe)
    {
        Activate();
    }
    /// Only an active window has a field with the keyboard, and a closed question leaves none active here.
    void Activate()
    {
        Journey.Workspace.activateWindow();
        REQUIRE(QTest::qWaitForWindowActive(&Journey.Workspace) == true);
    }
    [[nodiscard]] WorldHumanPanel& GetPanel()
    {
        return Find<WorldHumanPanel>(Journey.Workspace, "worldHumanPanel");
    }
    [[nodiscard]] QLineEdit& GetField(const char* control)
    {
        return Find<QLineEdit>(GetPanel(), (QByteArray("humanControl-") + control).constData());
    }
    /// Type a number and press Return.
    void Type(const char* control, const QString& number)
    {
        QLineEdit& field = GetField(control);
        field.setFocus();
        field.selectAll();
        QTest::keyClicks(&field, number);
        QTest::keyClick(&field, Qt::Key_Return);
    }
    /// Choose a list entry as a click or the Return key does.
    void Choose(const char* list, const QVariant& entry)
    {
        QComboBox& choice = Find<QComboBox>(GetPanel(), list);
        const int32 index = choice.findData(entry);
        REQUIRE(index >= 0);
        choice.setCurrentIndex(index);
        Q_EMIT choice.activated(index);
    }
    void ChoosePerson(const QString& person)
    {
        // A rebuilt inspector shows once its layout has run; until then IsChoosing cannot see the pending row.
        REQUIRE(QTest::qWaitFor([this]() { return GetPanel().isVisible(); }) == true);
        Choose("humanRoster", QStringList{MARKET, person});
        REQUIRE(IsChoosing() == true);
    }
    [[nodiscard]] bool IsChoosing()
    {
        return Find<QPushButton>(GetPanel(), "humanCancelMember").isVisible();
    }
    template <typename Predicate>
    void WaitFor(Predicate predicate, int32 milliseconds = COOK_WAIT_MILLISECONDS)
    {
        REQUIRE(QTest::qWaitFor(predicate, milliseconds) == true);
        Journey.WaitIdle();
    }
    /// Press a button of the next question.
    void Answer(const QString& button, QString& outQuestion)
    {
        bool isAsked = false;
        OnNextModal<QMessageBox>(Journey.Workspace, [&](QMessageBox& inoutBox) {
            isAsked = true;
            outQuestion = inoutBox.text();
            CHECK(inoutBox.defaultButton() == inoutBox.button(QMessageBox::Cancel));
            QAbstractButton* pressedOrNull = inoutBox.button(QMessageBox::Cancel);
            for (QAbstractButton* candidate : inoutBox.buttons())
            {
                pressedOrNull = candidate->text() == button ? candidate : pressedOrNull;
            }
            pressedOrNull->click();
        });
        REQUIRE(QTest::qWaitFor([&isAsked]() { return isAsked; }, ROSTER_WAIT_MILLISECONDS) == true);
        Activate();
        Journey.WaitIdle();
    }
    void Capture(const QString& name)
    {
        const QString captures = qEnvironmentVariable("LUDUS_HUMAN_CAPTURE");
        if (captures.isEmpty() == false)
        {
            CHECK(GetPanel().grab().save(QDir(captures).filePath(name)) == true);
        }
    }
    HumanJourney Journey;
};
/// A press on a button of the panel that the mouse still holds. The window receives it as it does from the mouse, which
/// also moves the focus.
struct HeldClick final
{
    HeldClick(ShapeJourney& inoutUse, const char* name) : Button(&Find<QToolButton>(inoutUse.GetPanel(), name))
    {
        for (QWidget* parentOrNull = Button->parentWidget(); parentOrNull != nullptr;
             parentOrNull = parentOrNull->parentWidget())
        {
            if (QScrollArea* areaOrNull = qobject_cast<QScrollArea*>(parentOrNull); areaOrNull != nullptr)
            {
                areaOrNull->ensureWidgetVisible(Button);
            }
        }
        QApplication::processEvents();
        const QWidget& native = Button->internalWinId() != 0 ? *Button : *Button->nativeParentWidget();
        WindowOrNull = native.windowHandle();
        Position = Button->mapTo(&native, Button->rect().center());
        QTest::mousePress(WindowOrNull, Qt::LeftButton, Qt::NoModifier, Position);
        REQUIRE(QApplication::mouseButtons() == Qt::LeftButton);
    }
    /// The button must still be the one that was pressed.
    void Release() const
    {
        REQUIRE(Button.isNull() == false);
        QTest::mouseRelease(WindowOrNull, Qt::LeftButton, Qt::NoModifier, Position);
    }
    QPointer<QToolButton> Button;
    QWindow* WindowOrNull = nullptr;
    QPoint Position;
};

} // namespace

TEST_CASE("Body, face, lock and roster choices survive undo, redo, save and reopen", "[editor][world][human][shape]")
{
    const HumanProject project;
    const HumanRecipe first = MakeRecipe(project);
    CHECK(first.Build == u"builds/neutral.json"_s);
    QString id;
    WorldDocument world = MakeHumanWorld(first, id);
    const HumanRecipe second = MakeShapedRecipe(project);
    SetRecipe(world, id, second);
    CHECK(MakeHumanComponent(ReadStored(world, id)) == MakeHumanComponent(second));
    REQUIRE(world.Undo() == true);
    CHECK(MakeHumanComponent(ReadStored(world, id)) == MakeHumanComponent(first));
    REQUIRE(world.Redo() == true);

    const HumanRecipe stored = ReadStored(Reopen(world.Encode()), id);
    CHECK(stored.Build == second.Build);
    CHECK(stored.BuildChanges == second.BuildChanges);
    CHECK(stored.Face == second.Face);
    CHECK(stored.FaceChanges == second.FaceChanges);
    CHECK(stored.IsFaceLocked == true);
    CHECK(stored.Roster == second.Roster);
    CHECK(stored.RosterPerson == second.RosterPerson);
}

TEST_CASE("A World saved before body choices opens and draws the same human", "[editor][world][human][shape]")
{
    const HumanProject project;
    QString id;
    const WorldDocument world = MakeHumanWorld(MakeRecipe(project), id);
    const QByteArray current = world.Encode();
    // What a World of the previous revision holds.
    QJsonObject root = QJsonDocument::fromJson(current).object();
    const auto strip = [](const auto& self, const QJsonValue& value) -> QJsonValue {
        if (value.isArray() == true)
        {
            QJsonArray stripped;
            for (const QJsonValue entry : value.toArray())
            {
                stripped.append(self(self, entry));
            }
            return stripped;
        }
        if (value.isObject() == false)
        {
            return value;
        }
        QJsonObject stripped;
        const QJsonObject object = value.toObject();
        for (const QString& key : object.keys())
        {
            stripped.insert(key, self(self, object.value(key)));
        }
        if (object.contains(u"faceControls"_s) == true)
        {
            for (const QString& property :
                 {u"build"_s, u"buildControls"_s, u"faceControls"_s, u"faceLocked"_s, u"roster"_s, u"rosterPerson"_s})
            {
                REQUIRE(stripped.contains(property) == true);
                stripped.remove(property);
            }
        }
        return stripped;
    };
    root = strip(strip, root).toObject();
    const QByteArray earlier = QJsonDocument(root).toJson(QJsonDocument::Indented);
    REQUIRE(earlier.contains("faceControls") == false);

    const WorldDocument reopened = Reopen(earlier);
    const HumanRecipe recipe = ReadStored(reopened, id);
    CHECK(recipe.Build.isEmpty() == true);
    CHECK(recipe.Face == u"faces/neutral.json"_s);
    const RenderScene before = LoadScene(project, reopened);
    const RenderScene after = LoadScene(project, Reopen(current));
    REQUIRE(before.Meshes.size() == after.Meshes.size());
    for (qsizetype i = 0; i < before.Meshes.size(); ++i)
    {
        CHECK(before.Meshes[i].Positions == after.Meshes[i].Positions);
    }
}

TEST_CASE("Every shipped body keeps its skin, eyes and hair", "[editor][world][human][shape]")
{
    const HumanProject project;
    HumanRecipe recipe = MakeRecipe(project);
    QString id;
    WorldDocument world = MakeHumanWorld(recipe, id);
    RenderScene scene = LoadScene(project, world);
    const qsizetype neutralParts = scene.Objects.size();
    const float32 neutralHeight = GetHeight(scene);
    for (const QString& build : ListHumanFiles(project.Root, HUMAN_FOLDER, u"builds"_s))
    {
        CAPTURE(build.toStdString());
        recipe.Build = build;
        SetRecipe(world, id, recipe);
        scene = LoadScene(project, world, scene.Humans);
        CHECK(scene.Objects.size() == neutralParts);
        if (build == u"builds/tall.json"_s)
        {
            CHECK(GetHeight(scene) > neutralHeight);
        }
        if (build == u"builds/short.json"_s)
        {
            CHECK(GetHeight(scene) < neutralHeight);
        }
    }
}

TEST_CASE("Hair that does not fit a body offers a style and a shape that do", "[editor][world][human][shape]")
{
    const HumanProject project;
    HumanRecipe recipe = MakeBobRecipe(project, false);
    recipe.BuildChanges = {{u"height"_s, -1}};
    const HumanProposal open = FindHumanRepairs(project.Root, recipe, IsAlwaysWanted);
    INFO(open.Problem.toStdString() << " " << GetActions(open).join(u", "_s).toStdString());
    CHECK(open.Problem.contains(u"Bob (Hair) does not fit this body and face"_s) == true);
    REQUIRE(open.Repairs.size() == 2);
    CHECK(open.Repairs[0].Action == u"Change Hair to Cropped"_s);
    CHECK(open.Repairs[1].Action.startsWith(u"Set Height to -0."_s) == true);
    CheckRepairsCook(project, open);

    GetPick(recipe, content::procedural::HumanHairRegion::Scalp).IsLocked = true;
    const HumanProposal locked = FindHumanRepairs(project.Root, recipe, IsAlwaysWanted);
    REQUIRE(locked.Repairs.isEmpty() == false);
    CHECK(locked.Repairs[0].Action == u"Unlock and change Hair to Cropped"_s);
}

TEST_CASE("Skin that folds offers the face value nearest to the chosen one", "[editor][world][human][shape]")
{
    const HumanProject project;
    HumanRecipe recipe = MakeRecipe(project);
    recipe.Face = u"faces/b.json"_s;
    recipe.FaceChanges = {{u"nose-length"_s, 0.375}};
    const HumanProposal open = FindHumanRepairs(project.Root, recipe, IsAlwaysWanted);
    INFO(open.Problem.toStdString() << " " << GetActions(open).join(u", "_s).toStdString());
    CHECK(open.Problem.contains(u"skin folds"_s) == true);
    REQUIRE(open.Repairs.size() == 1);
    CHECK(open.Repairs[0].Action.startsWith(u"Set Nose length to "_s) == true);
    CHECK(open.Repairs[0].Recipe.FaceChanges.value(u"nose-length"_s) > -0.7);
    CHECK(open.Repairs[0].Recipe.FaceChanges.value(u"nose-length"_s) < 0.375);
    CheckRepairsCook(project, open);

    recipe.IsFaceLocked = true;
    const HumanProposal locked = FindHumanRepairs(project.Root, recipe, IsAlwaysWanted);
    REQUIRE(locked.Repairs.size() == 1);
    CHECK(locked.Repairs[0].Action.startsWith(u"Unlock the face and set Nose length to "_s) == true);
    CHECK(locked.Repairs[0].Recipe.IsFaceLocked == false);

    // A search that nobody waits for any more offers nothing.
    CHECK(FindHumanRepairs(project.Root, recipe, []() { return false; }).Repairs.isEmpty() == true);
}

TEST_CASE("A face change keeps the cooked body", "[editor][world][human][shape]")
{
    const HumanProject project;
    HumanRecipe recipe = MakeShapedRecipe(project);
    QString id;
    WorldDocument world = MakeHumanWorld(recipe, id);
    const RenderScene before = LoadScene(project, world);
    recipe.FaceChanges.insert(u"jaw-width"_s, 0.25);
    SetRecipe(world, id, recipe);
    const RenderScene after = LoadScene(project, world, before.Humans);
    CHECK(after.Identity != before.Identity);
    CHECK(GetHeight(after) == GetHeight(before));
}

TEST_CASE("A control returns to its recipe and a measurement gives way to it", "[editor][world][human][shape]")
{
    const HumanProject project;
    WriteFile(project.GetPath(u"builds/measured.json"_s),
              R"({"schema":1,"controls":{"muscularity":0.25},"measurements":{"stature":1.85}})");
    const HumanShapeLibrary library = LoadShape(project);
    HumanRecipe recipe = MakeRecipe(project);
    recipe.Build = u"builds/measured.json"_s;

    HumanProposal proposal = ProposeHumanControl(library, recipe, HumanShapePart::Body, u"muscularity"_s, 0.5);
    REQUIRE(proposal.Problem.isEmpty() == true);
    CHECK(proposal.Recipe.BuildChanges == HumanControlValues({{u"muscularity"_s, 0.5}}));
    proposal = ProposeHumanControl(library, proposal.Recipe, HumanShapePart::Body, u"muscularity"_s, 0.25);
    CHECK(proposal.Recipe.BuildChanges.isEmpty() == true);

    // The recipe asks for 1.85 m, which the height control decides: a height of one's own replaces it.
    proposal = ProposeHumanControl(library, recipe, HumanShapePart::Body, u"height"_s, -0.5);
    REQUIRE(proposal.Problem.isEmpty() == true);
    content::procedural::HumanShapeControls controls;
    HumanProposal problem;
    REQUIRE(library.Resolve(proposal.Recipe, controls, problem) == true);
    REQUIRE(controls.Body.IsEmpty() == false);
    CHECK(controls.Body[0].Id.View() == "height");
    CHECK(controls.Body[0].Value == -0.5);
    CHECK(controls.Body[0].Measurement.View().empty() == true);
}

TEST_CASE("A shape its folder does not support offers every repair", "[editor][world][human][shape]")
{
    const HumanProject project;
    const HumanShapeLibrary library = LoadShape(project);
    HumanRecipe recipe = MakeRecipe(project);
    recipe.BuildChanges = {{u"muscularity"_s, 0.9}};

    const HumanProposal both = ProposeHumanControl(library, recipe, HumanShapePart::Body, u"soft-tissue"_s, 0.8);
    CHECK(both.Problem.contains(u"at most 1.5"_s) == true);
    REQUIRE(GetActions(both) == QStringList({u"Set Soft tissue to 0.6"_s, u"Set Muscularity to 0.7"_s}));
    for (const HumanRepair& repair : both.Repairs)
    {
        CAPTURE(repair.Action.toStdString());
        content::procedural::HumanShapeControls controls;
        HumanProposal problem;
        CHECK(library.Resolve(repair.Recipe, controls, problem) == true);
    }

    const HumanProposal wide = ProposeHumanControl(library, recipe, HumanShapePart::Face, u"jaw-width"_s, 1.5);
    CHECK(wide.Problem == u"Jaw width is 1.5, and this face supports -1 to 1."_s);
    REQUIRE(GetActions(wide) == QStringList({u"Set Jaw width to 1"_s}));

    // A stored problem of one part does not stop a change to another.
    recipe.BuildChanges.insert(u"soft-tissue"_s, 0.8);
    CHECK(ProposeHumanControl(library, recipe, HumanShapePart::Face, u"jaw-width"_s, 0.5).Problem.isEmpty() == true);
}

TEST_CASE("A stored shape problem hides no new one", "[editor][world][human][shape]")
{
    const HumanProject project;
    const HumanShapeLibrary library = LoadShape(project);
    HumanRecipe recipe = MakeRecipe(project);
    const auto findProblem = [&](HumanShapePart part, const QString& control, float64 value) {
        return ProposeHumanControl(library, recipe, part, control, value).Problem;
    };
    // The body is reported before the face.
    recipe.BuildChanges = {{u"muscularity"_s, 0.9}, {u"soft-tissue"_s, 0.8}};
    const HumanProposal wide = ProposeHumanControl(library, recipe, HumanShapePart::Face, u"jaw-width"_s, 1.5);
    CHECK(wide.Problem == u"Jaw width is 1.5, and this face supports -1 to 1."_s);
    REQUIRE(GetActions(wide) == QStringList({u"Set Jaw width to 1"_s}));
    CHECK(wide.Repairs.first().Recipe.BuildChanges == recipe.BuildChanges);
    // Part of the way out of a pair is allowed; further in is not.
    CHECK(findProblem(HumanShapePart::Body, u"soft-tissue"_s, 0.7).isEmpty() == true);
    CHECK(findProblem(HumanShapePart::Body, u"soft-tissue"_s, 0.9).contains(u"at most 1.5"_s) == true);
    CHECK(findProblem(HumanShapePart::Body, u"height"_s, 0.5).isEmpty() == true);
    CHECK(findProblem(HumanShapePart::Body, u"height"_s, 2).contains(u"Height is 2"_s) == true);

    // One control of the same part hides both a range and a pair.
    recipe.BuildChanges = {{u"height"_s, 3}, {u"muscularity"_s, 0.9}};
    CHECK(findProblem(HumanShapePart::Body, u"arm-length"_s, 2).contains(u"Arm length is 2"_s) == true);
    CHECK(findProblem(HumanShapePart::Body, u"soft-tissue"_s, 0.8).contains(u"at most 1.5"_s) == true);
    CHECK(findProblem(HumanShapePart::Body, u"soft-tissue"_s, 0.5).isEmpty() == true);
    CHECK(findProblem(HumanShapePart::Body, u"height"_s, 1).isEmpty() == true);

    // So does a recipe file that no change repairs, or that is gone.
    WriteFile(project.GetPath(u"builds/broken.json"_s),
              R"({"schema":1,"controls":{"wings":1,"muscularity":0.9},"measurements":{}})");
    recipe.BuildChanges.clear();
    for (const QString& file : {u"builds/broken.json"_s, u"builds/gone.json"_s})
    {
        recipe.Build = file;
        CHECK(findProblem(HumanShapePart::Body, u"arm-length"_s, 2).contains(u"Arm length is 2"_s) == true);
        CHECK(findProblem(HumanShapePart::Body, u"arm-length"_s, 1).isEmpty() == true);
    }

    // A measurement that the other controls put out of reach belongs to the change that did it.
    const auto writeStature = [&project](float64 metres) {
        WriteFile(project.GetPath(u"builds/measured.json"_s),
                  QByteArray(R"({"schema":1,"controls":{},"measurements":{"stature":)") +
                      QByteArray::number(metres, 'g', 17) + "}}");
    };
    recipe.Build = u"builds/measured.json"_s;
    writeStature(9);
    CHECK(findProblem(HumanShapePart::Body, u"leg-length"_s, 0.5).isEmpty() == true);
    HumanShapeControlList controls;
    content::procedural::HumanFaceReport report;
    REQUIRE(library.ResolvePart(recipe, HumanShapePart::Body, controls, report) == false);
    writeStature(report.Body.SupportedMaximum - 0.001);
    REQUIRE(library.ResolvePart(recipe, HumanShapePart::Body, controls, report) == true);
    CHECK(findProblem(HumanShapePart::Body, u"leg-length"_s, -1).contains(u"asks for a stature"_s) == true);
    recipe.BuildChanges = {{u"muscularity"_s, 2}};
    CHECK(findProblem(HumanShapePart::Body, u"leg-length"_s, -1).contains(u"asks for a stature"_s) == true);
    CHECK(findProblem(HumanShapePart::Body, u"leg-length"_s, 0).isEmpty() == true);
}

TEST_CASE("A rejected part shows its own values and leaves the other's alone", "[editor][world][human][shape]")
{
    const HumanProject project;
    const HumanShapeLibrary library = LoadShape(project);
    HumanRecipe recipe = MakeRecipe(project);
    const auto getValue = [&](HumanShapePart part, const char* id) {
        float64 value = -9;
        for (const content::procedural::HumanShapeControl& control : library.ListControls(recipe, part))
        {
            value = control.Id.View() == id ? control.Value : value;
        }
        return value;
    };
    recipe.Build = u"builds/tall.json"_s;
    recipe.FaceChanges = {{u"jaw-width"_s, 4}, {u"nose-length"_s, 0.25}};
    CHECK(getValue(HumanShapePart::Body, "height") == 1);
    CHECK(getValue(HumanShapePart::Face, "jaw-width") == 4);
    CHECK(getValue(HumanShapePart::Face, "nose-length") == 0.25);
    // A change returns to the recipe's value although the other part is rejected.
    recipe.BuildChanges = {{u"height"_s, 0.5}};
    CHECK(ProposeHumanControl(library, recipe, HumanShapePart::Body, u"height"_s, 1).Recipe.BuildChanges.isEmpty() ==
          true);

    // The rest of a rejected part comes from its file, a rejected file included.
    recipe.BuildChanges = {{u"muscularity"_s, 3}};
    CHECK(getValue(HumanShapePart::Body, "height") == 1);
    CHECK(getValue(HumanShapePart::Body, "muscularity") == 3);
    WriteFile(project.GetPath(u"builds/broken.json"_s),
              R"({"schema":1,"controls":{"height":0.5,"muscularity":0.9,"soft-tissue":0.8},"measurements":{}})");
    recipe.Build = u"builds/broken.json"_s;
    recipe.BuildChanges.clear();
    CHECK(getValue(HumanShapePart::Body, "height") == 0.5);
    CHECK(getValue(HumanShapePart::Body, "soft-tissue") == 0.8);

    // Properties shows the same.
    recipe.Build = u"builds/tall.json"_s;
    ShapeJourney use(project, recipe);
    CHECK(use.GetField("height").text() == u"1"_s);
    CHECK(use.GetField("jaw-width").text() == u"4"_s);
}

TEST_CASE("A face that only the cook rejects names its repair and the lock in its way", "[editor][world][human][shape]")
{
    const HumanProject project;
    HumanRecipe recipe = MakeRecipe(project);
    CHECK(FindHumanRepairs(project.Root, recipe, IsAlwaysWanted).Problem.isEmpty() == true);
    recipe.FaceChanges = {{u"eye-opening"_s, -1}, {u"left-lid-droop"_s, 1}};
    const HumanProposal open = FindHumanRepairs(project.Root, recipe, IsAlwaysWanted);
    CAPTURE(open.Problem.toStdString());
    CHECK(open.Problem.contains(u"Eye opening"_s) == true);
    REQUIRE(open.Repairs.isEmpty() == false);
    CHECK(open.Repairs.first().Action.startsWith(u"Set Eye opening to -0."_s) == true);
    CheckRepairsCook(project, open);

    recipe.IsFaceLocked = true;
    const HumanProposal locked = FindHumanRepairs(project.Root, recipe, IsAlwaysWanted);
    REQUIRE(locked.Repairs.isEmpty() == false);
    CHECK(locked.Repairs.first().Action.startsWith(u"Unlock the face and set Eye opening to -0."_s) == true);
    CHECK(locked.Repairs.first().Recipe.IsFaceLocked == false);
}

TEST_CASE("A roster lists its people and resolves them together", "[editor][world][human][shape][roster]")
{
    const HumanProject project;
    QString problem;
    const QList<HumanRosterMember> members = ListHumanRosterMembers(project.Root, HUMAN_FOLDER, problem);
    CHECK(problem.isEmpty() == true);
    REQUIRE(members.size() == 4);
    CHECK(members.first().Name == u"Ana"_s);
    CHECK(members.first().Person == u"11"_s);

    const HumanRosterResult result = CookHumanRoster(project.Root, HUMAN_FOLDER, MARKET, IsAlwaysWanted);
    INFO(result.Problem.toStdString());
    REQUIRE(result.Problem.isEmpty() == true);
    REQUIRE(result.People.size() == members.size());
    const HumanRosterChoice& ana = FindPerson(result, u"Ana"_s);
    CHECK(ana.Build == u"builds/neutral.json"_s);
    CHECK(ana.Face == u"faces/a.json"_s);
    CHECK(ana.Appearance.startsWith(u"appearances/marked"_s) == true);
    CHECK(FindPerson(result, u"Bram"_s).Build == u"builds/tall.json"_s);
    // Dana's later stage has another body and the same face.
    CHECK(FindPerson(result, u"Dana"_s).Build == u"builds/held-out.json"_s);
    CHECK(FindPerson(result, u"Dana"_s).Face == u"faces/b.json"_s);

    // Everyone the roster gives a human draws.
    QString id;
    WorldDocument world = MakeHumanWorld(MakeRecipe(project), id);
    RenderScene scene;
    for (const HumanRosterChoice& person : result.People)
    {
        CAPTURE(person.Member.Name.toStdString());
        const HumanProposal proposal = ProposeHumanMember(MakeRecipe(project), person);
        REQUIRE(proposal.Problem.isEmpty() == true);
        SetRecipe(world, id, proposal.Recipe);
        scene = LoadScene(project, world, scene.Humans);
    }
}

TEST_CASE("A roster that cannot be used says what to change", "[editor][world][human][shape][roster]")
{
    struct Case final
    {
        QByteArray Before;
        QByteArray After;
        QString Problem;
    };
    const HumanProject project;
    const QString path = project.GetPath(MARKET);
    const QByteArray authored = ReadMarket(project);
    const Case malformed[]{
        {"\"schema\": 1", "\"schema\": 2", u"its “schema” is not 1"_s},
        {"\"seed\": \"17\"", "\"seed\": 17", u"the roster needs “seed” as a whole number in quotes"_s},
        {"\"seed\": \"17\"", "\"seeds\": \"17\"", u"unknown field “seeds”"_s},
        {"{\"id\": 2, \"file\": \"faces/b.json\"}",
         "{\"id\": 1, \"file\": \"faces/b.json\"}",
         u"“faces” has the id 1 twice"_s},
        {"\"name\": \"Bram\", \"body\": 2", "\"name\": \"Bram\", \"body\": 9", u"person “Bram” has the body 9"_s},
        {"\"id\": \"22\"", "\"id\": \"11\"", u"person “Bram” has the id of “Ana”"_s},
        {"\"stage\": \"later\"", "\"stage\": \"young\"", u"person “Dana” has the stage “young”"_s},
        {"\"stage\": \"later\"", "\"stage\": 2", u"person “Dana” needs “stage” as text"_s},
        {"\"weight\": 2,",
         "\"weight\": 2, \"minimumStature\": \"1.9\",",
         u"style “Marked skin” needs “minimumStature” as a number of metres"_s},
        {"\"weight\": 2,",
         "\"weight\": 2, \"maximumStature\": null,",
         u"style “Marked skin” needs “maximumStature” as a number of metres"_s},
        {"\"weight\": 2,",
         "\"weight\": 2, \"minimumStature\": -1,",
         u"style “Marked skin” needs “minimumStature” as a number of metres"_s},
    };
    for (const Case& entry : malformed)
    {
        WriteFile(path, authored);
        WriteFile(path, EditMarket(project, entry.Before, entry.After));
        QString problem;
        CHECK(ListHumanRosterMembers(project.Root, HUMAN_FOLDER, problem).isEmpty() == true);
        CAPTURE(problem.toStdString(), entry.Problem.toStdString());
        CHECK(problem.contains(u"rosters/market.json"_s) == true);
        CHECK(problem.contains(entry.Problem) == true);
        CHECK(CookHumanRoster(project.Root, HUMAN_FOLDER, MARKET, IsAlwaysWanted).Problem == problem);
    }

    // Two places of each style hold the four people; Ana's own style needs at least one.
    WriteFile(path, authored);
    WriteFile(path, EditMarket(project, "\"weight\": 2,\n      \"quota\": 2", "\"weight\": 2,\n      \"quota\": 0"));
    const HumanRosterResult result = CookHumanRoster(project.Root, HUMAN_FOLDER, MARKET, IsAlwaysWanted);
    CAPTURE(result.Problem.toStdString());
    CHECK(result.People.isEmpty() == true);
    CHECK(result.Problem.contains(u"Marked skin"_s) == true);
    CHECK(result.Problem.contains(u"quota"_s) == true);

    WriteFile(path, authored);
    REQUIRE(QFile::remove(project.GetPath(u"builds/tall.json"_s)) == true);
    CHECK(CookHumanRoster(project.Root, HUMAN_FOLDER, MARKET, IsAlwaysWanted).Problem.contains(u"builds/tall.json"_s) ==
          true);
}

TEST_CASE("A cancelled roster stops cooking", "[editor][world][human][shape][roster]")
{
    const HumanProject project;
    int32 asked = 0;
    const HumanRosterResult whole = CookHumanRoster(project.Root, HUMAN_FOLDER, MARKET, [&asked]() {
        ++asked;
        return true;
    });
    REQUIRE(whole.Problem.isEmpty() == true);
    const int32 total = asked;
    // At least before each person's face and appearance.
    REQUIRE(total >= 2 * static_cast<int32>(whole.People.size()));
    // While reading files, between two people and before the last appearance.
    for (const int32 allowed : {0, total - static_cast<int32>(whole.People.size()) - 1, total - 1})
    {
        CAPTURE(allowed);
        asked = 0;
        const HumanRosterResult result = CookHumanRoster(project.Root, HUMAN_FOLDER, MARKET, [&asked, allowed]() {
            ++asked;
            return asked <= allowed;
        });
        CHECK(asked == allowed + 1);
        CHECK(result.People.isEmpty() == true);
        CHECK(result.Problem.isEmpty() == true);
    }
}

TEST_CASE("A roster member replaces a locked face only when asked", "[editor][world][human][shape][roster]")
{
    const HumanProject project;
    HumanRecipe current = MakeShapedRecipe(project);
    HumanRosterChoice ana;
    ana.Member = {MARKET, u"11"_s, u"Ana"_s};
    ana.Build = u"builds/neutral.json"_s;
    ana.Face = u"faces/a.json"_s;
    ana.Appearance = u"appearances/marked.json"_s;
    const HumanProposal locked = ProposeHumanMember(current, ana);
    REQUIRE(GetActions(locked) == QStringList({u"Keep the Locked Face"_s, u"Unlock and Use the Face of Ana"_s}));
    const HumanRecipe kept = locked.Repairs.first().Recipe;
    CHECK(kept.Face == current.Face);
    CHECK(kept.FaceChanges == current.FaceChanges);
    CHECK(kept.IsFaceLocked == true);
    CHECK(kept.Build == ana.Build);
    CHECK(kept.BuildChanges.isEmpty() == true);
    CHECK(kept.RosterPerson == u"11"_s);
    const HumanRecipe replaced = locked.Repairs.last().Recipe;
    CHECK(replaced.Face == ana.Face);
    CHECK(replaced.FaceChanges.isEmpty() == true);
    CHECK(replaced.IsFaceLocked == false);

    current.IsFaceLocked = false;
    CHECK(ProposeHumanMember(current, ana).Problem.isEmpty() == true);
    // Hair is the human's own.
    CHECK(ProposeHumanMember(current, ana).Recipe.Hair[0] == current.Hair[0]);
}

TEST_CASE("Body and face are edited in Properties", "[editor][world][human][shape]")
{
    const HumanProject project;
    ShapeJourney use(project, MakeRecipe(project));
    const QByteArray saved = use.Journey.Workspace.Document().Encode();

    use.Type("height", u"0.5"_s);
    use.WaitFor([&]() { return use.Journey.GetStored().BuildChanges.value(u"height"_s) == 0.5; });
    CHECK(use.GetField("height").text() == u"0.5"_s);
    CHECK(use.GetField("height").hasFocus() == true);
    CHECK(Find<QComboBox>(use.GetPanel(), "humanBuild").currentText() == u"Neutral — changed"_s);

    // The keyboard moves a slider; its steps settle into one change.
    QSlider& slider = Find<QSlider>(use.GetPanel(), "humanSlider-jaw-width");
    slider.setFocus();
    QTest::keyClick(&slider, Qt::Key_PageUp);
    QTest::keyClick(&slider, Qt::Key_PageUp);
    use.WaitFor([&]() { return use.Journey.GetStored().FaceChanges.contains(u"jaw-width"_s); });
    CHECK(use.Journey.GetStored().FaceChanges.value(u"jaw-width"_s) > 0);
    CHECK(Find<QSlider>(use.GetPanel(), "humanSlider-jaw-width").hasFocus() == true);
    use.Journey.Workspace.Undo();
    use.Journey.WaitIdle();
    CHECK(use.Journey.GetStored().FaceChanges.isEmpty() == true);
    CHECK(use.Journey.GetStored().BuildChanges.size() == 1);

    // A pair the body rules out asks first; Cancel leaves the World and the field as they were.
    use.Type("muscularity", u"1"_s);
    use.WaitFor([&]() { return use.Journey.GetStored().BuildChanges.value(u"muscularity"_s) == 1; });
    QString question;
    use.Type("soft-tissue", u"0.75"_s);
    use.Answer({}, question);
    CHECK(question.contains(u"Muscularity and soft tissue"_s) == true);
    CHECK(use.Journey.GetStored().BuildChanges.contains(u"soft-tissue"_s) == false);
    CHECK(use.GetField("soft-tissue").text() == u"0"_s);
    use.Type("soft-tissue", u"0.75"_s);
    use.Answer(u"Set Muscularity to 0.75"_s, question);
    use.WaitFor([&]() { return use.Journey.GetStored().BuildChanges.value(u"muscularity"_s) == 0.75; });
    CHECK(use.Journey.GetStored().BuildChanges.value(u"soft-tissue"_s) == 0.75);
    use.Capture(u"shape-panel.png"_s);

    use.Type("nose-length", u"long"_s);
    CHECK(Find<QLabel>(use.GetPanel(), "humanMessage").text().contains(u"“long” is not a number"_s) == true);

    // A number that loses the focus to another entity is kept.
    QLineEdit& field = use.GetField("nose-length");
    field.setFocus();
    REQUIRE(field.hasFocus() == true);
    field.selectAll();
    QTest::keyClicks(&field, u"0.25"_s);
    field.clearFocus();
    REQUIRE(use.Journey.Workspace.SelectEntity(use.Journey.OtherId) == true);
    use.WaitFor([&]() { return use.Journey.GetStored().FaceChanges.value(u"nose-length"_s) == 0.25; });
    REQUIRE(use.Journey.Workspace.SelectEntity(use.Journey.Id) == true);

    Find<QToolButton>(use.GetPanel(), "humanResetFace").click();
    use.WaitFor([&]() { return use.Journey.GetStored().FaceChanges.isEmpty(); });
    // Another recipe starts without the changes made to the previous one.
    use.Choose("humanBuild", u"builds/short.json"_s);
    use.WaitFor([&]() { return use.Journey.GetStored().Build == u"builds/short.json"_s; });
    CHECK(use.Journey.GetStored().BuildChanges.isEmpty() == true);
    Find<QToolButton>(use.GetPanel(), "humanLockFace").click();
    use.WaitFor([&]() { return use.Journey.GetStored().IsFaceLocked; });

    const QJsonObject edited = MakeHumanComponent(use.Journey.GetStored());
    const QByteArray bytes = use.Journey.Workspace.Document().Encode();
    CHECK(bytes != saved);
    CHECK(MakeHumanComponent(ReadStored(Reopen(bytes), use.Journey.Id)) == edited);
}

TEST_CASE("A click that ends a typed value still does what was clicked", "[editor][world][human][shape]")
{
    const HumanProject project;
    ShapeJourney use(project, MakeRecipe(project));
    const HumanRecipe first = use.Journey.GetStored();
    QLineEdit& field = use.GetField("height");
    field.setFocus();
    field.selectAll();
    QTest::keyClicks(&field, u"0.5"_s);

    const HeldClick click(use, "humanLockFace");
    CHECK(field.hasFocus() == false);
    constexpr int32 HELD_MILLISECONDS = 100;
    QTest::qWait(HELD_MILLISECONDS);
    click.Release();
    use.WaitFor([&]() { return use.Journey.GetStored().IsFaceLocked; });
    CHECK(use.Journey.GetStored().BuildChanges.value(u"height"_s) == 0.5);
    use.Journey.Workspace.Undo();
    use.Journey.WaitIdle();
    CHECK(MakeHumanComponent(use.Journey.GetStored()) == MakeHumanComponent(first));
}

TEST_CASE("A question outlives the typed value that was entered with it", "[editor][world][human][shape]")
{
    const HumanProject project;
    ShapeJourney use(project, MakeRecipe(project));
    QLineEdit& field = use.GetField("muscularity");
    field.setFocus();
    REQUIRE(field.hasFocus() == true);
    field.selectAll();
    QTest::keyClicks(&field, u"1"_s);
    field.clearFocus();
    use.Type("soft-tissue", u"1"_s);
    QString question;
    use.Answer({}, question);
    CHECK(question.contains(u"Muscularity and soft tissue"_s) == true);
    use.WaitFor([&]() { return use.Journey.GetStored().BuildChanges.value(u"muscularity"_s) == 1; });
    CHECK(use.Journey.GetStored().BuildChanges.contains(u"soft-tissue"_s) == false);
}

TEST_CASE("A roster member that arrives during a change gives way or joins it", "[editor][world][human][shape][roster]")
{
    const HumanProject project;
    ShapeJourney use(project, MakeRecipe(project));
    const HumanRecipe first = use.Journey.GetStored();
    const auto typeHeight = [&use]() {
        QLineEdit& field = use.GetField("height");
        field.setFocus();
        field.selectAll();
        QTest::keyClicks(&field, u"0.5"_s);
    };
    const auto waitForRoster = [&use]() {
        REQUIRE(QTest::qWaitFor([&use]() { return use.IsChoosing() == false; }, ROSTER_WAIT_MILLISECONDS) == true);
    };

    // A number that a held click has entered is newer than the person, although the World does not have it yet.
    use.ChoosePerson(u"22"_s);
    typeHeight();
    const HeldClick changing(use, "humanLockFace");
    CHECK(use.IsChoosing() == false);
    CHECK(use.Journey.GetStored().BuildChanges.isEmpty() == true);
    changing.Release();
    use.WaitFor([&]() { return use.Journey.GetStored().IsFaceLocked; });
    CHECK(use.Journey.GetStored().BuildChanges.value(u"height"_s) == 0.5);
    CHECK(use.Journey.GetStored().RosterPerson.isEmpty() == true);
    use.Journey.Workspace.Undo();
    use.Journey.WaitIdle();

    // So is a number that is still being typed.
    use.ChoosePerson(u"22"_s);
    typeHeight();
    waitForRoster();
    use.Journey.WaitIdle();
    CHECK(MakeHumanComponent(use.Journey.GetStored()) == MakeHumanComponent(first));
    CHECK(use.GetField("height").text() == u"0.5"_s);
    QTest::keyClick(&use.GetField("height"), Qt::Key_Return);
    use.WaitFor([&]() { return use.Journey.GetStored().BuildChanges.value(u"height"_s) == 0.5; });
    CHECK(use.Journey.GetStored().RosterPerson.isEmpty() == true);
    use.Journey.Workspace.Undo();
    use.Journey.WaitIdle();

    // So is a slider that is still being dragged. The press takes the focus from every number.
    use.ChoosePerson(u"22"_s);
    QSlider& slider = Find<QSlider>(use.GetPanel(), "humanSlider-height");
    slider.setFocus();
    slider.setSliderDown(true);
    slider.setSliderPosition((slider.maximum() * 3) / 4);
    const QString dragged = use.GetField("height").text();
    waitForRoster();
    use.Journey.WaitIdle();
    CHECK(MakeHumanComponent(use.Journey.GetStored()) == MakeHumanComponent(first));
    REQUIRE(use.GetPanel().findChild<QSlider*>(u"humanSlider-height"_s) == &slider);
    CHECK(slider.isSliderDown() == true);
    CHECK(use.GetField("height").text() == dragged);
    slider.setSliderDown(false);
    use.WaitFor([&]() { return use.Journey.GetStored().BuildChanges.contains(u"height"_s); });
    CHECK(use.Journey.GetStored().RosterPerson.isEmpty() == true);
    use.Journey.Workspace.Undo();
    use.Journey.WaitIdle();

    // A click that changes nothing before its release keeps both.
    use.ChoosePerson(u"22"_s);
    const HeldClick joining(use, "humanLockFace");
    waitForRoster();
    constexpr int32 HELD_MILLISECONDS = 100;
    QTest::qWait(HELD_MILLISECONDS);
    joining.Release();
    use.WaitFor([&]() { return use.Journey.GetStored().IsFaceLocked; });
    CHECK(use.Journey.GetStored().RosterPerson == u"22"_s);
    use.Journey.Workspace.Undo();
    use.Journey.WaitIdle();
    CHECK(MakeHumanComponent(use.Journey.GetStored()) == MakeHumanComponent(first));
}

TEST_CASE("A face that fails to cook keeps the last view and repairs from Properties", "[editor][world][human][shape]")
{
    const HumanProject project;
    ShapeJourney use(project, MakeRecipe(project));
    RenderPanel& render = Find<RenderPanel>(use.Journey.Workspace, "worldRenderPanel");
    const auto getIdentity = [&render]() { return render.Preview().Scene().Identity; };
    REQUIRE(QTest::qWaitFor([&]() { return getIdentity().isEmpty() == false; }, COOK_WAIT_MILLISECONDS) == true);
    use.Type("eye-opening", u"-1"_s);
    use.WaitFor([&]() { return use.Journey.GetStored().FaceChanges.contains(u"eye-opening"_s); });
    use.Type("left-lid-droop", u"0.25"_s);
    use.WaitFor([&]() { return use.Journey.GetStored().FaceChanges.contains(u"left-lid-droop"_s); });
    const auto isFailed = [&]() { return Find<QLabel>(use.GetPanel(), "humanCookMessage").isVisible(); };
    use.Type("left-lid-droop", u"1"_s);
    REQUIRE(QTest::qWaitFor(isFailed, COOK_WAIT_MILLISECONDS) == true);
    const QByteArray shown = getIdentity();
    CHECK(shown.isEmpty() == false);
    CHECK(Find<QLabel>(use.GetPanel(), "humanCookMessage").text().contains(u"keeps the last view"_s) == true);
    // The repairs follow once they have been cooked.
    const auto hasRepair = [&]() { return use.GetPanel().findChild<QPushButton*>(u"humanCookRepair0"_s) != nullptr; };
    REQUIRE(QTest::qWaitFor(hasRepair, COOK_WAIT_MILLISECONDS) == true);
    CHECK(Find<QLabel>(use.GetPanel(), "humanCookMessage").text().contains(u"Looking for a repair"_s) == false);
    use.Capture(u"shape-failed.png"_s);
    // The repair replaces a value the person chose, so it says which and asks.
    const QString repair = Find<QPushButton>(use.GetPanel(), "humanCookRepair0").text();
    const HumanRecipe failed = use.Journey.GetStored();
    QString question;
    Find<QPushButton>(use.GetPanel(), "humanCookRepair0").click();
    use.Answer({}, question);
    CHECK(question.contains(u"• Eye opening: -1 to -0."_s) == true);
    CHECK(question.contains(u"Left lid droop"_s) == false);
    CHECK(MakeHumanComponent(use.Journey.GetStored()) == MakeHumanComponent(failed));
    Find<QPushButton>(use.GetPanel(), "humanCookRepair0").click();
    use.Answer(repair, question);
    REQUIRE(QTest::qWaitFor([&]() { return isFailed() == false && getIdentity() != shown; }, COOK_WAIT_MILLISECONDS) ==
            true);
    CHECK(use.Journey.GetStored().FaceChanges.value(u"eye-opening"_s) > -1);
}

TEST_CASE("A roster member is chosen in Properties", "[editor][world][human][shape][roster]")
{
    const HumanProject project;
    ShapeJourney use(project, MakeRecipe(project));
    const HumanRecipe first = use.Journey.GetStored();

    // Cancelling drops the late result.
    use.ChoosePerson(u"22"_s);
    CHECK(use.IsChoosing() == true);
    use.Capture(u"roster-pending.png"_s);
    Find<QPushButton>(use.GetPanel(), "humanCancelMember").click();
    CHECK(use.IsChoosing() == false);

    use.ChoosePerson(u"22"_s);
    use.WaitFor([&]() { return use.Journey.GetStored().RosterPerson == u"22"_s; }, ROSTER_WAIT_MILLISECONDS);
    CHECK(use.IsChoosing() == false);
    CHECK(use.Journey.GetStored().Build == u"builds/tall.json"_s);
    CHECK(Find<QComboBox>(use.GetPanel(), "humanRoster").currentText() == u"Bram"_s);
    use.Capture(u"roster-panel.png"_s);
    use.Journey.Workspace.Undo();
    use.Journey.WaitIdle();
    CHECK(MakeHumanComponent(use.Journey.GetStored()) == MakeHumanComponent(first));
    use.Journey.Workspace.Redo();
    use.Journey.WaitIdle();
    CHECK(use.Journey.GetStored().RosterPerson == u"22"_s);

    // A locked face is a question once the person is known.
    Find<QToolButton>(use.GetPanel(), "humanLockFace").click();
    use.WaitFor([&]() { return use.Journey.GetStored().IsFaceLocked; });
    const QString face = use.Journey.GetStored().Face;
    const QString otherPerson = face == u"faces/a.json"_s ? u"44"_s : u"11"_s;
    QString question;
    use.ChoosePerson(otherPerson);
    use.Answer(u"Keep the Locked Face"_s, question);
    CHECK(question.contains(u"locked"_s) == true);
    use.WaitFor([&]() { return use.Journey.GetStored().RosterPerson == otherPerson; });
    CHECK(use.Journey.GetStored().Face == face);

    // A change made while the roster cooks wins over its late result.
    use.ChoosePerson(u"22"_s);
    use.Type("height", u"0.25"_s);
    use.WaitFor([&]() { return use.Journey.GetStored().BuildChanges.contains(u"height"_s); });
    CHECK(use.IsChoosing() == false);
    use.ChoosePerson(u"22"_s);
    use.Journey.Workspace.Undo();
    REQUIRE(QTest::qWaitFor([&]() { return use.IsChoosing() == false; }, ROSTER_WAIT_MILLISECONDS) == true);
    use.Journey.WaitIdle();
    CHECK(use.Journey.GetStored().RosterPerson == otherPerson);

    Find<QComboBox>(use.GetPanel(), "humanRoster").activated(0);
    use.WaitFor([&]() { return use.Journey.GetStored().Roster.isEmpty(); });
    CHECK(use.Journey.GetStored().Face == face);
}
} // namespace ludus::editor
