// Native acceptance of the World Properties -> explicit game adapter -> Release handoff.
#include "internal/code_keymap.h"
#include "internal/controller.h"
#include "internal/main_window.h"
#include "internal/world_renderable.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <catch2/catch_test_macros.hpp>

#include <QApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QProcess>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#if defined(Q_OS_MACOS)
namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
using namespace Qt::StringLiterals;
constexpr int32 WORKSPACE_TIMEOUT = 30'000;
constexpr int32 BUILD_TIMEOUT = 180'000;
constexpr usize MIDPOINT_CASE_COUNT = 5;
constexpr usize PLACEMENT_CASE_COUNT = 9;
constexpr usize REENTRY_COUNT = 2;

struct PlacementCase final
{
    QLatin1StringView Typed;
    QLatin1StringView Shortest;
    uint32 Bits;
};

// Clinger, "How to Read Floating Point Numbers Accurately", and Steele and
// White, "How to Print Floating-Point Numbers Accurately" (PLDI '90), motivate
// checking input rounding and short re-entry. Burger and Dybvig, "Printing
// Floating-Point Numbers Quickly and Accurately" (PLDI '96), motivate checking
// the unequal spacing around powers of two. Expectations come from the IEEE
// representation: the midpoint of 1 and 1 + 2^-23 is 1 + 2^-24, with the
// lower significand even. Around 2, the spacings are 2^-23 and 2^-22.
constexpr StaticArray<PlacementCase, PLACEMENT_CASE_COUNT> PLACEMENTS{{
    {"1.00000005960464"_L1, "1"_L1, 0x3f800000},
    {"1.000000059604644775390625"_L1, "1"_L1, 0x3f800000},
    {"1.00000005960465"_L1, "1.0000001"_L1, 0x3f800001},
    {"1"_L1, "1"_L1, 0x3f800000},
    {"1.0000001"_L1, "1.0000001"_L1, 0x3f800001},
    {"1.9999999"_L1, "1.9999999"_L1, 0x3fffffff},
    {"2.0000002"_L1, "2.0000002"_L1, 0x40000001},
    {"0.00000095367431640625"_L1, "9.536743e-7"_L1, 0x35800000},
    {"8192.0009765625"_L1, "8192.001"_L1, 0x46000001},
}};

struct RestoreLocale final
{
    QLocale Previous;
    ~RestoreLocale()
    {
        QLocale::setDefault(Previous);
    }
};

QByteArray Read(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void Write(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

QString GetSha256(const QString& path)
{
    return QString::fromLatin1(QCryptographicHash::hash(Read(path), QCryptographicHash::Sha256).toHex());
}

void RunVerifier(const QString& root, const QStringList& arguments)
{
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    QStringList command{QStringLiteral("-O"), root + QStringLiteral("/tests/sdk_consumer/cooked_gltf/verify.py")};
    command.append(arguments);
    process.start(root + QStringLiteral("/out/host-tools/venv/bin/python"), command);
    REQUIRE(process.waitForFinished(BUILD_TIMEOUT) == true);
    const QByteArray output = process.readAll();
    INFO(output.toStdString());
    REQUIRE(process.exitStatus() == QProcess::NormalExit);
    REQUIRE(process.exitCode() == 0);
    if (output.isEmpty() == false)
    {
        qInfo().noquote() << output;
    }
}

void WaitForWorkspace(WorldWorkspace& inoutWorld)
{
    REQUIRE(QTest::qWaitFor([&inoutWorld] { return inoutWorld.CanSave() && inoutWorld.IsSavePending() == false; },
                            WORKSPACE_TIMEOUT) == true);
}

void WaitForJob(EditorController& inoutController)
{
    REQUIRE(QTest::qWaitFor(
                [&inoutController] {
                    return inoutController.Caps().CanCloseImmediately &&
                           inoutController.State().Result.Kind != Outcome::None;
                },
                BUILD_TIMEOUT) == true);
    INFO(inoutController.JobDetails().toStdString());
    INFO(inoutController.Log().Text().toStdString());
    REQUIRE(inoutController.State().Result.Kind == Outcome::Success);
}

void Enter(QLineEdit& inoutField, const QString& text)
{
    inoutField.setFocus();
    inoutField.selectAll();
    QTest::keyClicks(&inoutField, text);
    REQUIRE(inoutField.text() == text);
}

QLineEdit& FindField(MainWindow& inoutWindow, const QString& id)
{
    QLineEdit* editOrNull = inoutWindow.findChild<QLineEdit*>(id);
    REQUIRE(editOrNull != nullptr);
    return *editOrNull;
}

QJsonObject GetPlacement(const WorldDocument& world, const QString& instance)
{
    return world.ScenePlacement(world.Entity(instance));
}

uint32 GetPlacementBits(const QJsonObject& placement)
{
    return __builtin_bit_cast(uint32, static_cast<float32>(placement.value("position"_L1).toArray().at(0).toDouble()));
}

void EditAndReopen(MainWindow& inoutWindow,
                   WorldWorkspace& inoutWorld,
                   const QString& instance,
                   const PlacementCase& expected,
                   bool shouldRepeat)
{
    const QString name = inoutWorld.Path();
    const QString field = QStringLiteral("worldField:scene/position0");
    REQUIRE(inoutWorld.SelectEntity(instance) == true);
    QLineEdit& coordinate = FindField(inoutWindow, field);
    Enter(coordinate, QString(expected.Typed));
    REQUIRE(inoutWorld.Apply() == true);
    WaitForWorkspace(inoutWorld);
    REQUIRE(GetPlacementBits(GetPlacement(inoutWorld.Document(), instance)) == expected.Bits);

    const usize repetitions = shouldRepeat == true ? REENTRY_COUNT : 0;
    for (usize step = 0; step <= repetitions; ++step)
    {
        REQUIRE(inoutWorld.Save() == true);
        WaitForWorkspace(inoutWorld);
        REQUIRE(inoutWorld.Dirty() == false);
        const QByteArray persisted = Read(name);
        const QJsonArray entities = QJsonDocument::fromJson(persisted).object().value("entities"_L1).toArray();
        REQUIRE(entities.size() == 1);
        const QJsonObject savedPlacement = ReadWorldSceneSlot(entities.first().toObject());
        REQUIRE(GetPlacementBits(savedPlacement) == expected.Bits);
        REQUIRE(inoutWorld.Open(name) == true);
        WaitForWorkspace(inoutWorld);
        REQUIRE(GetPlacementBits(GetPlacement(inoutWorld.Document(), instance)) == expected.Bits);
        REQUIRE(inoutWorld.SelectEntity(instance) == true);
        QLineEdit& reopened = FindField(inoutWindow, field);
        qInfo().noquote() << "placement locale" << QLocale().name() << "typed" << expected.Typed << "editable"
                          << expected.Shortest << "display" << reopened.text() << "stored"
                          << QString::fromUtf8(QJsonDocument(savedPlacement.value("position"_L1).toArray())
                                                   .toJson(QJsonDocument::Compact));
        if (step < repetitions)
        {
            Enter(reopened, QString(expected.Shortest));
            QLineEdit& entityName = FindField(inoutWindow, QStringLiteral("worldEntityName"));
            Enter(entityName, QStringLiteral("Sign pass %1").arg(step));
            REQUIRE(inoutWorld.Apply() == true);
            WaitForWorkspace(inoutWorld);
            REQUIRE(GetPlacementBits(GetPlacement(inoutWorld.Document(), instance)) == expected.Bits);
        }
    }
}

void Play(MainWindow& inoutWindow,
          EditorController& inoutController,
          const QString& root,
          const QString& project,
          uint32 bits,
          QLatin1StringView color)
{
    QFile::remove(QDir(project).filePath("gltf-placement.bin"_L1));
    QFile::remove(QDir(project).filePath("gltf-frame.rgba"_L1));
    QPushButton* buttonOrNull = inoutWindow.findChild<QPushButton*>(QStringLiteral("worldPlay"));
    REQUIRE(buttonOrNull != nullptr);
    REQUIRE(buttonOrNull->isEnabled() == true);
    buttonOrNull->click();
    const QDir directory(project);
    REQUIRE(QTest::qWaitFor(
                [&inoutController, &directory] {
                    return directory.exists("gltf-placement.bin"_L1) ||
                           (inoutController.Caps().CanCloseImmediately &&
                            inoutController.State().Result.Kind == Outcome::Failed);
                },
                BUILD_TIMEOUT) == true);
    WaitForJob(inoutController);
    RunVerifier(root, {QStringLiteral("frame"), project, QString::number(bits), QString(color)});
}

QString
Package(EditorController& inoutController, const QString& project, const QString& releaseSdk, const QString& version)
{
    const QDir packages(QDir(project).filePath("out/packages/macos-release"_L1));
    const QStringList before = packages.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    REQUIRE(inoutController.Caps().CanPackage == true);
    inoutController.PackageRelease(QStringLiteral("macos-release"), version, releaseSdk);
    WaitForJob(inoutController);
    packages.refresh();
    QStringList created;
    for (const QString& folder : packages.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
    {
        if (before.contains(folder) == false && QFileInfo::exists(packages.filePath(folder + "/game.zip"_L1)) == true)
        {
            created.append(folder);
        }
    }
    REQUIRE(created.size() == 1);
    return packages.filePath(created.first());
}
} // namespace

TEST_CASE("Cocoa Play and relocated Release render the saved glTF World", "[.macos-gltf-delivery]")
{
    REQUIRE(QApplication::platformName() == QStringLiteral("cocoa"));
    CodeKeymap().SetActiveProfile(CodeKeymapProfile::Ludus);
    const QString developmentSdk = qEnvironmentVariable("LUDUS_SETUP_TEST_SDK");
    const QString releaseSdk = qEnvironmentVariable("LUDUS_RELEASE_TEST_SDK");
    REQUIRE(developmentSdk.isEmpty() == false);
    REQUIRE(releaseSdk.isEmpty() == false);
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QString root = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    const QString asset = root + QStringLiteral("/modules/content/scene_cook/tests/fixtures/gltf/maps");
    const QString fixture = root + QStringLiteral("/tests/sdk_consumer/cooked_gltf");
    ToolingPaths paths;
    paths.PythonPath = root + QStringLiteral("/out/host-tools/venv/bin/python");
    paths.AdapterPath = root + QStringLiteral("/scripts/python/editor_tool.py");
    paths.ToolingRoot = root;
    EditorController controller(paths, nullptr, temporary.filePath("recent.json"_L1));
    MainWindow window(&controller, nullptr, temporary.filePath("workspace.json"_L1));
    window.show();
    REQUIRE(QTest::qWaitForWindowExposed(&window) == true);
    ProjectCreationOptions creation;
    creation.Destination = temporary.filePath("glTF World game"_L1);
    creation.Name = QStringLiteral("GltfDelivery");
    creation.Sdk = developmentSdk;
    controller.CreateProject(creation);
    WaitForJob(controller);
    controller.SetupRelease(QStringLiteral("macos"), {});
    WaitForJob(controller);

    const QDir project(QFileInfo(creation.Destination).canonicalFilePath());
    REQUIRE(project.mkpath("fixture"_L1) == true);
    REQUIRE(project.mkpath("source"_L1) == true);
    for (const QString& file :
         QStringList{QStringLiteral("stage.py"), QStringLiteral("cook.cpp"), QStringLiteral("player.cpp")})
    {
        REQUIRE(QFile::copy(QDir(fixture).filePath(file), project.filePath("fixture/"_L1 + file)) == true);
    }
    REQUIRE(QFile::copy(QDir(fixture).filePath("fixture.cmake"_L1), project.filePath("cmake/GltfDelivery.cmake"_L1)) ==
            true);
    REQUIRE(QFile::copy(QDir(asset).filePath("LICENSE.txt"_L1), project.filePath("fixture/LICENSE.txt"_L1)) == true);
    REQUIRE(QFile::copy(QDir(asset).filePath("LICENSE.txt"_L1), project.filePath("source/LICENSE.txt"_L1)) == true);
    const QString source = project.filePath("source/scene.gltf"_L1);
    REQUIRE(QFile::copy(QDir(asset).filePath("scene.gltf"_L1), source) == true);
    const QString originalSha = GetSha256(source);
    const QString cmake = project.filePath("CMakeLists.txt"_L1);
    Write(cmake,
          Read(cmake) + "\nset(GLTF_DELIVERY_FROM_WORLD ON)\n"
                        "set(GLTF_DELIVERY_FIXTURE_DIRECTORY \"${CMAKE_CURRENT_SOURCE_DIR}/fixture\")\n"
                        "include(cmake/GltfDelivery.cmake)\n");
    ProjectDescriptor descriptor = controller.State().Saved;
    descriptor.RunCwd = QStringLiteral(".");
    descriptor.RunArgs = {QStringLiteral("--level"), QStringLiteral("sign.world.json")};
    controller.EditDraft(descriptor);
    REQUIRE(controller.Save() == ResultCode::Ok);

    WorldWorkspace* worldOrNull = window.findChild<WorldWorkspace*>();
    REQUIRE(worldOrNull != nullptr);
    const QString worldPath = project.filePath("sign.world.json"_L1);
    const bool isCreated = worldOrNull->Create(worldPath);
    const QLabel* statusOrNull = worldOrNull->findChild<QLabel*>(QStringLiteral("worldStatus"));
    REQUIRE(statusOrNull != nullptr);
    INFO(statusOrNull->text().toStdString());
    REQUIRE(isCreated == true);
    REQUIRE(worldOrNull->Save() == true);
    WaitForWorkspace(*worldOrNull);
    REQUIRE(worldOrNull->ImportScene(source) == true);
    WaitForWorkspace(*worldOrNull);
    const QJsonArray entities = worldOrNull->Document().Draft().value("entities"_L1).toArray();
    REQUIRE(entities.size() == 1);
    const QString instance = entities.first().toObject().value("id"_L1).toString();
    const QJsonObject initial = GetPlacement(worldOrNull->Document(), instance);
    REQUIRE(initial.value("parent"_L1) == QString());
    REQUIRE(initial.value("rotation"_L1).toArray() == QJsonArray{0, 0, 0});
    REQUIRE(initial.value("scale"_L1).toArray() == QJsonArray{1, 1, 1});
    REQUIRE(worldOrNull->Save() == true);
    WaitForWorkspace(*worldOrNull);
    REQUIRE(QTest::qWaitFor([&controller] { return controller.Caps().CanProjectSetup; }, BUILD_TIMEOUT) == true);
    controller.SetupProject(developmentSdk, {}, false);
    REQUIRE(controller.State().ActiveJob != 0);
    WaitForJob(controller);
    RunVerifier(root, {QStringLiteral("prepare-release"), project.absolutePath(), root, releaseSdk});
    worldOrNull->SetPlayMode(PlayMode::SeparateWindow);
    const RestoreLocale restore;
    const auto verifyRelease = [&](const QString& package,
                                   uint32 expected,
                                   QLatin1StringView color,
                                   const QString& sourceSha,
                                   const QStringList& extra) {
        QStringList arguments{QStringLiteral("release"),
                              QStringLiteral("--package"),
                              package,
                              QStringLiteral("--project"),
                              project.absolutePath(),
                              QStringLiteral("--tools"),
                              root,
                              QStringLiteral("--sdk"),
                              releaseSdk,
                              QStringLiteral("--bits"),
                              QString::number(expected),
                              QStringLiteral("--color"),
                              QString(color),
                              QStringLiteral("--source-sha"),
                              sourceSha};
        arguments.append(extra);
        RunVerifier(root, arguments);
    };

    for (const QLocale::Language language : {QLocale::English, QLocale::German})
    {
        QLocale::setDefault(QLocale(language));
        for (usize index = 0; index < PLACEMENTS.GetSize(); ++index)
        {
            const PlacementCase& entry = PLACEMENTS[index];
            EditAndReopen(window, *worldOrNull, instance, entry, true);
            if (language == QLocale::English && index < MIDPOINT_CASE_COUNT)
            {
                Play(window, controller, root, project.absolutePath(), entry.Bits, "red"_L1);
                const QString version = QStringLiteral("0.1.%1").arg(index);
                verifyRelease(Package(controller, project.absolutePath(), releaseSdk, version),
                              entry.Bits,
                              "red"_L1,
                              originalSha,
                              {});
            }
        }
    }
    const PlacementCase finalPlacement = PLACEMENTS[MIDPOINT_CASE_COUNT - 1];
    EditAndReopen(window, *worldOrNull, instance, finalPlacement, true);
    Play(window, controller, root, project.absolutePath(), finalPlacement.Bits, "red"_L1);
    const QString before = Package(controller, project.absolutePath(), releaseSdk, QStringLiteral("0.2.0"));
    const QString previousEvidence = temporary.filePath("original-release.json"_L1);
    verifyRelease(before,
                  finalPlacement.Bits,
                  "red"_L1,
                  originalSha,
                  {QStringLiteral("--omit-texture"), QStringLiteral("--evidence"), previousEvidence});

    RunVerifier(root, {QStringLiteral("replace-emission"), source});
    REQUIRE(worldOrNull->Open(worldPath) == true);
    WaitForWorkspace(*worldOrNull);
    Play(window, controller, root, project.absolutePath(), finalPlacement.Bits, "red"_L1);
    const QString held = Package(controller, project.absolutePath(), releaseSdk, QStringLiteral("0.2.1"));
    verifyRelease(held, finalPlacement.Bits, "red"_L1, originalSha, {});

    // Import places an instance and publishes the shared catalog. Reimport in
    // another World in this project so the release still has just its authored Sign.
    REQUIRE(worldOrNull->Create(project.filePath("reimport.world.json"_L1)) == true);
    REQUIRE(worldOrNull->Save() == true);
    WaitForWorkspace(*worldOrNull);
    REQUIRE(worldOrNull->ImportScene(source) == true);
    WaitForWorkspace(*worldOrNull);
    REQUIRE(worldOrNull->Save() == true);
    WaitForWorkspace(*worldOrNull);
    REQUIRE(worldOrNull->Open(worldPath) == true);
    WaitForWorkspace(*worldOrNull);
    REQUIRE(GetPlacementBits(GetPlacement(worldOrNull->Document(), instance)) == finalPlacement.Bits);
    REQUIRE(worldOrNull->Save() == true);
    WaitForWorkspace(*worldOrNull);
    Play(window, controller, root, project.absolutePath(), finalPlacement.Bits, "green"_L1);
    const QString updated = Package(controller, project.absolutePath(), releaseSdk, QStringLiteral("0.2.2"));
    verifyRelease(before, finalPlacement.Bits, "red"_L1, originalSha, {});
    verifyRelease(updated,
                  finalPlacement.Bits,
                  "green"_L1,
                  GetSha256(source),
                  {QStringLiteral("--previous"), previousEvidence});
    REQUIRE(controller.CloseProject() == true);
    window.close();
}
#endif

#if defined(Q_OS_MACOS) || defined(Q_OS_LINUX)
TEST_CASE("Play saved World waits for the imported scene to validate and save", "[editor][world][play]")
{
    using namespace ludus::editor;
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QDir project(QFileInfo(directory.path()).canonicalFilePath());
    const QString root = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    const QString source = root + QStringLiteral("/modules/content/scene_cook/tests/fixtures/gltf/maps/scene.gltf");
    ToolingPaths paths;
    paths.ToolingRoot = root;
    WorldWorkspace workspace(paths, nullptr);
    workspace.SetProject(project.absolutePath(), 1);
    REQUIRE(workspace.Create(project.filePath(QStringLiteral("sign.world.json"))) == true);
    REQUIRE(workspace.Save() == true);
    REQUIRE(workspace.ImportScene(source) == true);
    constexpr ludus::foundation::int32 TIMEOUT_MILLISECONDS = 15'000;
    REQUIRE(QTest::qWaitFor([&workspace] { return workspace.CanSave(); }, TIMEOUT_MILLISECONDS) == true);
    REQUIRE(workspace.Dirty() == true);
    QPushButton* playOrNull = workspace.findChild<QPushButton*>(QStringLiteral("worldPlay"));
    REQUIRE(playOrNull != nullptr);
    QObject::connect(&workspace, &WorldWorkspace::PlayActionRequested, &workspace, &WorldWorkspace::SaveAndRequestPlay);
    QSignalSpy launches(&workspace, &WorldWorkspace::PlayRequested);
    playOrNull->click();
    CHECK(launches.isEmpty() == true);
    REQUIRE(QTest::qWaitFor([&launches] { return launches.count() == 1; }, TIMEOUT_MILLISECONDS) == true);
    CHECK(workspace.IsSavePending() == false);
    CHECK(workspace.Dirty() == false);
}
#endif
