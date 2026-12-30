// Engine pin drift detection, the one-click "Use this editor's engine" repair and
// engine install validation (scripts/python/ludus_tools/engine_pin.py owns the
// backend comparison; these cover the Editor's parsing, gating and dialog checks).

#include "internal/controller.h"
#include "internal/document_well.h"
#include "internal/engine_pin.h"
#include "internal/main_window.h"
#include "internal/project_setup_dialog.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QComboBox>
#include <QDeadlineTimer>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QToolBar>
#include <QToolButton>

using namespace ludus::editor;

namespace
{
constexpr ludus::foundation::int32 SETUP_CHECK_TIMEOUT_MILLISECONDS = 10000;
// Time for a cancelled dialog's queued work to run, if any.
constexpr ludus::foundation::int32 SHORT_SETTLE_MILLISECONDS = 200;

void WriteFile(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()));
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    REQUIRE(file.write(bytes) == bytes.size());
}

QString MakeInstall(const QString& folder, const QString& flavor, const QString& revision)
{
    WriteFile(QDir(folder).filePath(QStringLiteral("share/Ludus/LudusSdkManifest.json")),
              QJsonDocument(QJsonObject{
                                {QStringLiteral("name"), QStringLiteral("Ludus")},
                                {QStringLiteral("version"), QStringLiteral("0.1.0")},
                                {QStringLiteral("build_flavor"), flavor},
                                {QStringLiteral("source_revision"), revision},
                            })
                  .toJson());
    return folder;
}

struct StoreEntryFields
{
    QString Version = QStringLiteral("0.1.0");
    QString Target = QStringLiteral("x86_64-linux-gnu");
    QString Revision = QStringLiteral("5c74c12abc");
    QString Origin; ///< Empty writes no origin record, like an archive install.
};

QString MakeStoreEntry(const QString& store, const QString& slug, const StoreEntryFields& fields)
{
    const QString folder = QDir(store).filePath(QStringLiteral("sdks/") + slug);
    WriteFile(QDir(folder).filePath(QStringLiteral("share/Ludus/LudusSdkManifest.json")),
              QJsonDocument(QJsonObject{
                                {QStringLiteral("name"), QStringLiteral("Ludus")},
                                {QStringLiteral("version"), fields.Version},
                                {QStringLiteral("build_flavor"), QStringLiteral("Development")},
                                {QStringLiteral("source_revision"), fields.Revision},
                                {QStringLiteral("target_triple"), fields.Target},
                            })
                  .toJson());
    if (fields.Origin.isEmpty() == false)
    {
        WriteFile(QDir(folder).filePath(QStringLiteral(".ludus-origin.json")),
                  QJsonDocument(QJsonObject{{QStringLiteral("kind"), fields.Origin}}).toJson());
    }
    return folder;
}

QString MakeBuildFolder(const QString& folder)
{
    WriteFile(QDir(folder).filePath(QStringLiteral("CMakeCache.txt")), QByteArrayLiteral("CMAKE_BUILD_TYPE:STRING=\n"));
    WriteFile(QDir(folder).filePath(QStringLiteral("cmake/LudusSdkManifest.json")), QByteArrayLiteral("{}"));
    return folder;
}
} // namespace

TEST_CASE("Engine pin states parse strictly and only drift offers the editor engine", "[editor][setup][engine]")
{
    CHECK(ParseEnginePinState(QStringLiteral("current")) == EnginePinState::Current);
    CHECK(ParseEnginePinState(QStringLiteral("stale")) == EnginePinState::Stale);
    CHECK(ParseEnginePinState(QStringLiteral("invalid")) == EnginePinState::Invalid);
    CHECK(ParseEnginePinState(QStringLiteral("unknown")) == EnginePinState::Unknown);
    CHECK_FALSE(ParseEnginePinState(QStringLiteral("Stale")).has_value());
    CHECK_FALSE(ParseEnginePinState(QString()).has_value());

    EnginePinStatus status;
    CHECK_FALSE(ShouldOfferEditorEngine(status));
    for (const EnginePinState state : {EnginePinState::Current, EnginePinState::Unknown})
    {
        status.State = state;
        CHECK_FALSE(ShouldOfferEditorEngine(status));
    }
    for (const EnginePinState state : {EnginePinState::Stale, EnginePinState::Invalid})
    {
        status.State = state;
        CHECK(ShouldOfferEditorEngine(status));
    }
    CHECK(GetFlavorForProfile(QStringLiteral("macos-clang-development")) == QStringLiteral("Development"));
    CHECK(GetFlavorForProfile(QStringLiteral("linux-clang-debug")) == QStringLiteral("Debug"));
    CHECK(GetFlavorForProfile(QStringLiteral("linux-clang-release")) == QStringLiteral("Release"));
    CHECK(GetFlavorForProfile(QStringLiteral("linux-clang-asan-ubsan")).isEmpty());
}

TEST_CASE("Engine install folders reject build folders and wrong flavors", "[editor][setup][engine]")
{
    QTemporaryDir root;
    const QString install = MakeInstall(root.filePath(QStringLiteral("install")),
                                        QStringLiteral("Development"),
                                        QStringLiteral("5c74c12abc"));
    const EngineInstallCheck valid = CheckEngineInstallFolder(install, QStringLiteral("Development"));
    CHECK(valid.IsInstall);
    CHECK(valid.Revision == QStringLiteral("5c74c12abc"));
    CHECK(valid.Message.contains(QStringLiteral("5c74c12")));
    CHECK(CheckEngineInstallFolder(install, QString()).IsInstall);

    const EngineInstallCheck flavor = CheckEngineInstallFolder(install, QStringLiteral("Release"));
    CHECK_FALSE(flavor.IsInstall);
    CHECK(flavor.Message.contains(QStringLiteral("needs Release")));

    // The mistake seen in practice: local.json pointing at out/build/<profile>.
    const EngineInstallCheck build = CheckEngineInstallFolder(MakeBuildFolder(root.filePath(QStringLiteral("build"))),
                                                              QStringLiteral("Development"));
    CHECK_FALSE(build.IsInstall);
    CHECK(build.Message.contains(QStringLiteral("build folder")));

    REQUIRE(QDir(root.path()).mkdir(QStringLiteral("empty")));
    const EngineInstallCheck empty = CheckEngineInstallFolder(root.filePath(QStringLiteral("empty")), QString());
    CHECK_FALSE(empty.IsInstall);
    CHECK(empty.Message.contains(QStringLiteral("LudusSdkManifest.json")));
    CHECK_FALSE(CheckEngineInstallFolder(root.filePath(QStringLiteral("missing")), QString()).IsInstall);
    CHECK_FALSE(CheckEngineInstallFolder(QStringLiteral("relative/install"), QString()).IsInstall);

    WriteFile(root.filePath(QStringLiteral("partial/share/Ludus/LudusSdkManifest.json")), QByteArrayLiteral("{}"));
    CHECK_FALSE(CheckEngineInstallFolder(root.filePath(QStringLiteral("partial")), QString()).IsInstall);
}

TEST_CASE("Repair discovers this editor's installs and validates the chosen folder", "[editor][setup][engine]")
{
    QTemporaryDir tooling;
    QTemporaryDir project;
    const QString installs = tooling.filePath(QStringLiteral("out/install"));
    const QString current = MakeInstall(QDir(installs).filePath(QStringLiteral("linux-clang-development-0123")),
                                        QStringLiteral("Development"),
                                        QStringLiteral("aaaaaaa"));
    (void)MakeInstall(QDir(installs).filePath(QStringLiteral("linux-clang-release")),
                      QStringLiteral("Release"),
                      QStringLiteral("aaaaaaa"));
    (void)MakeBuildFolder(QDir(installs).filePath(QStringLiteral("not-installed")));
    CHECK(DiscoverEngineInstalls(tooling.path(), QStringLiteral("Development")) == QStringList{current});
    CHECK(DiscoverEngineInstalls(tooling.path(), QString()).size() == 2);
    CHECK(DiscoverEngineInstalls(QString(), QStringLiteral("Development")).isEmpty());

    ProjectSetupDialog dialog(project.path(),
                              nullptr,
                              {
                                  .ExpectedFlavor = QStringLiteral("Development"),
                                  .ToolingRoot = tooling.path(),
                                  .EngineVersion = QString(),
                                  .TargetTriple = QString(),
                                  .SdkStoreRoot = QString(),
                              });
    dialog.show();
    QComboBox* engine = dialog.findChild<QComboBox*>(QStringLiteral("setupEngineChoice"));
    QComboBox* detected = dialog.findChild<QComboBox*>(QStringLiteral("setupDetectedEngines"));
    QLineEdit* native = dialog.findChild<QLineEdit*>(QStringLiteral("setupSdk"));
    QLabel* check = dialog.findChild<QLabel*>(QStringLiteral("setupSdkCheck"));
    QDialogButtonBox* buttons = dialog.findChild<QDialogButtonBox*>();
    REQUIRE(engine != nullptr);
    REQUIRE(detected != nullptr);
    REQUIRE(native != nullptr);
    REQUIRE(check != nullptr);
    REQUIRE(buttons != nullptr);
    engine->setCurrentIndex(2);
    CHECK(detected->isVisible());
    REQUIRE(detected->count() == 2);
    CHECK_FALSE(buttons->button(QDialogButtonBox::Ok)->isEnabled());

    native->setText(QDir(installs).filePath(QStringLiteral("not-installed")));
    CHECK(check->text().contains(QStringLiteral("build folder")));
    CHECK_FALSE(buttons->button(QDialogButtonBox::Ok)->isEnabled());
    native->setText(QDir(installs).filePath(QStringLiteral("linux-clang-release")));
    CHECK(check->text().contains(QStringLiteral("needs Development")));
    CHECK_FALSE(buttons->button(QDialogButtonBox::Ok)->isEnabled());

    detected->setCurrentIndex(1);
    CHECK(native->text() == current);
    CHECK(buttons->button(QDialogButtonBox::Ok)->isEnabled());
    CHECK(dialog.Options().Sdk == current);
    CHECK_FALSE(dialog.Options().PrepareEngine);
}

TEST_CASE("Repair offers compatible shared SDK store engines with their origin", "[editor][setup][engine]")
{
    QTemporaryDir store;
    QTemporaryDir project;
    const QString tooling = MakeStoreEntry(store.path(),
                                           QStringLiteral("Development-variant-0123456789abcdef"),
                                           {
                                               .Version = QStringLiteral("0.1.0"),
                                               .Target = QStringLiteral("x86_64-linux-gnu"),
                                               .Revision = QStringLiteral("5c74c12abc"),
                                               .Origin = QStringLiteral("tooling-checkout"),
                                           });
    const QString release = MakeStoreEntry(store.path(),
                                           QStringLiteral("Development-variant-fedcba9876543210"),
                                           {
                                               .Version = QStringLiteral("0.1.0"),
                                               .Target = QStringLiteral("x86_64-linux-gnu"),
                                               .Revision = QStringLiteral("0361c59def"),
                                               .Origin = QString(),
                                           });
    (void)MakeStoreEntry(store.path(),
                         QStringLiteral("Development-variant-1111111111111111"),
                         {
                             .Version = QStringLiteral("0.2.0"),
                             .Target = QStringLiteral("x86_64-linux-gnu"),
                             .Revision = QStringLiteral("5c74c12abc"),
                             .Origin = QStringLiteral("selected-install"),
                         });
    (void)MakeStoreEntry(store.path(),
                         QStringLiteral("Development-variant-2222222222222222"),
                         {
                             .Version = QStringLiteral("0.1.0"),
                             .Target = QStringLiteral("arm64-apple-darwin"),
                             .Revision = QStringLiteral("5c74c12abc"),
                             .Origin = QString(),
                         });
    const QString corrupt = MakeStoreEntry(store.path(), QStringLiteral("Development-variant-3333333333333333"), {});
    WriteFile(QDir(corrupt).filePath(QStringLiteral(".ludus-corrupt")), QByteArrayLiteral("corrupt\n"));
    (void)MakeStoreEntry(store.path(), QStringLiteral("Development-variant-4444444444444444.staging"), {});

    const EngineInstallRequirement requirement =
    {
        .Flavor = QStringLiteral("Development"),
        .EngineVersion = QStringLiteral("0.1.0"),
        .TargetTriple = QStringLiteral("x86_64-linux-gnu"),
    };
    const QList<StoreEngineInstall> found = DiscoverStoreEngineInstalls(store.path(), requirement);
    REQUIRE(found.size() == 2);
    CHECK(found[0].Folder == tooling);
    CHECK(found[0].Origin == QStringLiteral("tooling-checkout"));
    CHECK(found[1].Folder == release);
    CHECK(found[1].Origin == QStringLiteral("release"));
    CHECK(found[1].Revision == QStringLiteral("0361c59def"));
    CHECK(DescribeStoreEngineInstall(found[0]) ==
          QStringLiteral("Shared SDK store · prepared by an editor · revision 5c74c12 · 0123456789abcdef"));
    CHECK(DescribeStoreEngineInstall(found[1]).contains(QStringLiteral("release SDK · revision 0361c59")));
    CHECK(DiscoverStoreEngineInstalls(store.path(), {}).size() == 4);
    CHECK(DiscoverStoreEngineInstalls(QString(), requirement).isEmpty());
    CHECK(DiscoverStoreEngineInstalls(store.filePath(QStringLiteral("missing")), requirement).isEmpty());

    CHECK(GetTargetTripleForProfile(QStringLiteral("linux-clang-development")) == QStringLiteral("x86_64-linux-gnu"));
    CHECK(GetTargetTripleForProfile(QStringLiteral("windows-msvc-release")) ==
          QStringLiteral("x86_64-pc-windows-msvc"));
    CHECK(GetTargetTripleForProfile(QStringLiteral("unknown")).isEmpty());
    const QByteArray savedStore = qgetenv("LUDUS_SDK_STORE");
    qputenv("LUDUS_SDK_STORE", store.path().toUtf8());
    CHECK(GetDefaultSdkStoreRoot() == store.path());
    if (savedStore.isEmpty() == true)
    {
        qunsetenv("LUDUS_SDK_STORE");
    }
    else
    {
        qputenv("LUDUS_SDK_STORE", savedStore);
    }

    // The Repair dialog lists the store entries with no tooling checkout at all.
    ProjectSetupContext context =
    {
        .ExpectedFlavor = requirement.Flavor,
        .ToolingRoot = QString(),
        .EngineVersion = requirement.EngineVersion,
        .TargetTriple = requirement.TargetTriple,
        .SdkStoreRoot = store.path(),
    };
    ProjectSetupDialog dialog(project.path(), nullptr, context);
    dialog.show();
    QComboBox* engine = dialog.findChild<QComboBox*>(QStringLiteral("setupEngineChoice"));
    QComboBox* detected = dialog.findChild<QComboBox*>(QStringLiteral("setupDetectedEngines"));
    QLineEdit* native = dialog.findChild<QLineEdit*>(QStringLiteral("setupSdk"));
    REQUIRE(engine != nullptr);
    REQUIRE(detected != nullptr);
    REQUIRE(native != nullptr);
    engine->setCurrentIndex(2);
    CHECK(detected->isVisible());
    REQUIRE(detected->count() == 3);
    CHECK(detected->itemText(1).contains(QStringLiteral("prepared by an editor")));
    CHECK(detected->itemData(1, Qt::ToolTipRole).toString() == QDir::toNativeSeparators(tooling));
    detected->setCurrentIndex(2);
    CHECK(native->text() == release);
    CHECK(dialog.Options().Sdk == release);
}

TEST_CASE("A stale engine pin offers one-click repair with this editor's engine", "[editor][setup][engine]")
{
    QTemporaryDir dir;
    QFile fixture(QStringLiteral(LUDUS_EDITOR_SOURCE_DIR) + QStringLiteral("/tests/fixtures/valid_v2_cmake.json"));
    REQUIRE(fixture.open(QIODevice::ReadOnly));
    const QString descriptor = dir.filePath(QStringLiteral("ludus.project.json"));
    WriteFile(descriptor, fixture.readAll());
    WriteFile(dir.filePath(QStringLiteral("CMakeLists.txt")),
              QByteArrayLiteral("cmake_minimum_required(VERSION 3.29)\n"));
    const QString adapter = dir.filePath(QStringLiteral("engine_pin_adapter.py"));
    WriteFile(adapter, QByteArrayLiteral(R"py(import json, sys
from pathlib import Path
def send(kind, **fields):
    fields.update(protocol=1, type=kind)
    if kind != 'ready': fields['job'] = request['job']
    print(json.dumps(fields), flush=True)
send('ready')
request = json.loads(sys.stdin.readline())
if request['operation'] == 'project_check':
    send('engine_pin', state='stale', installation='/checkout/out/install/linux-clang-release',
         pinned_revision='0361c59' + '0' * 33, editor_revision='5c74c12' + '0' * 33, editor_owned=True,
         message='The project engine install was built from 0361c59, but this editor runs 5c74c12.')
    send('result', outcome='failed', stage='configuring', code='BootstrapStale',
         message='BootstrapStale: SDK or tool inputs changed; run repair', cleanup_confirmed=True, exit_code=None,
         signal=None)
else:
    Path(request['project']).with_name('setup_request.json').write_text(json.dumps(request))
    send('result', outcome='success', stage='configuring', code='Ok', message='Setup checked',
         cleanup_confirmed=True, exit_code=None, signal=None)
)py"));
    ToolingPaths tooling;
    tooling.PythonPath = QString::fromUtf8(LUDUS_TEST_PYTHON);
    tooling.AdapterPath = adapter;
    tooling.ToolingRoot = dir.path();
    EditorController controller(tooling);
    MainWindow window(&controller);
    QPushButton* useEngine = window.findChild<QPushButton*>(QStringLiteral("projectUseEditorEngine"));
    QWidget* status = window.findChild<QWidget*>(QStringLiteral("projectSetupDetails"));
    REQUIRE(useEngine != nullptr);
    REQUIRE(status != nullptr);
    // The engine pin's message is one of the setup check's detail rows.
    const auto details = [status]() {
        QStringList texts;
        for (const QLabel* value : status->findChildren<QLabel*>(QStringLiteral("projectSetupDetail")))
        {
            texts.append(value->text());
        }
        return texts.join(QLatin1Char('\n'));
    };
    window.show();
    controller.OpenProject(descriptor);
    // The button sits on the Project Settings page; the World document is in front when a project opens.
    QWidget* settings = window.findChild<QWidget*>(QStringLiteral("projectSettingsScroll"));
    REQUIRE(settings != nullptr);
    REQUIRE(window.GetDocumentWell().OpenDocument(settings) == true);
    CHECK(useEngine->isHidden() == true);
    REQUIRE(QTest::qWaitFor(
                [&controller]() {
                    return controller.State().EnginePin.State == EnginePinState::Stale &&
                           controller.Caps().CanCloseImmediately == true;
                },
                SETUP_CHECK_TIMEOUT_MILLISECONDS) == true);
    CHECK(controller.State().EnginePin.IsEditorOwned);
    CHECK(controller.State().EnginePin.PinnedRevision.startsWith(QStringLiteral("0361c59")));
    // The failed check still reports the drift and its fix.
    CHECK(controller.State().Result.Kind == Outcome::Failed);
    REQUIRE(QTest::qWaitFor([useEngine]() { return useEngine->isVisible() == true && useEngine->isEnabled() == true; },
                            SETUP_CHECK_TIMEOUT_MILLISECONDS) == true);
    CHECK(details().contains(QStringLiteral("built from 0361c59")));

    useEngine->click();
    const QString requestPath = dir.filePath(QStringLiteral("setup_request.json"));
    REQUIRE(
        QTest::qWaitFor([&]() { return QFile::exists(requestPath) && controller.Caps().CanCloseImmediately == true; },
                        SETUP_CHECK_TIMEOUT_MILLISECONDS) == true);
    QFile requestFile(requestPath);
    REQUIRE(requestFile.open(QIODevice::ReadOnly));
    const QJsonObject request = QJsonDocument::fromJson(requestFile.readAll()).object();
    CHECK(request.value(QStringLiteral("operation")).toString() == QStringLiteral("project_setup"));
    CHECK(request.value(QStringLiteral("prepare_engine")).toBool());
    CHECK(request.value(QStringLiteral("sdk")).toString().isEmpty());
    // Saved browser setup is reused, not cleared.
    CHECK_FALSE(request.value(QStringLiteral("disable_web")).toBool());
    // A repair replaces the selection, so the stale report and its button are retired.
    CHECK(controller.State().EnginePin.State == EnginePinState::None);
    CHECK(QTest::qWaitFor([useEngine]() { return useEngine->isHidden() == true; }, SETUP_CHECK_TIMEOUT_MILLISECONDS) ==
          true);
}

TEST_CASE("Use this editor's engine offers to move the CI pin and asks first", "[editor][setup][engine]")
{
    QTemporaryDir dir;
    QFile fixture(QStringLiteral(LUDUS_EDITOR_SOURCE_DIR) + QStringLiteral("/tests/fixtures/valid_v2_cmake.json"));
    REQUIRE(fixture.open(QIODevice::ReadOnly));
    const QString descriptor = dir.filePath(QStringLiteral("ludus.project.json"));
    WriteFile(descriptor, fixture.readAll());
    WriteFile(dir.filePath(QStringLiteral("CMakeLists.txt")),
              QByteArrayLiteral("cmake_minimum_required(VERSION 3.29)\n"));
    // The adapter offers the move after every engine repair and records each confirmed CI pin request.
    const QString adapter = dir.filePath(QStringLiteral("ci_pin_adapter.py"));
    WriteFile(adapter, QByteArrayLiteral(R"py(import json, sys
from pathlib import Path
def send(kind, **fields):
    fields.update(protocol=1, type=kind)
    if kind != 'ready': fields['job'] = request['job']
    print(json.dumps(fields), flush=True)
send('ready')
request = json.loads(sys.stdin.readline())
files = ['config/ludus-tools-revision.txt', '.github/workflows/ci.yml']
if request['operation'] == 'project_setup':
    send('ci_pin_offer', tools_ref='c' * 40, previous='a' * 40, refresh=True, files=files,
         message='CI builds Ludus aaaaaaaa. Moving it to cccccccc changes:\n- ' + '\n- '.join(files))
    send('result', outcome='success', stage='configuring', code='Ok', message='Project setup verified',
         cleanup_confirmed=True, exit_code=None, signal=None)
elif request['operation'] == 'project_ci_pin':
    Path(request['project']).with_name('ci_pin_request.json').write_text(json.dumps(request))
    send('setup_details', text='Moved the CI pin to Ludus cccccccc.\nWarning: cccccccc has no published Ludus SDK')
    send('result', outcome='success', stage='configuring', code='Ok', message='Moved the CI pin to Ludus cccccccc',
         cleanup_confirmed=True, exit_code=None, signal=None)
else:
    send('result', outcome='success', stage='configuring', code='Ok', message='Setup checked',
         cleanup_confirmed=True, exit_code=None, signal=None)
)py"));
    ToolingPaths tooling;
    tooling.PythonPath = QString::fromUtf8(LUDUS_TEST_PYTHON);
    tooling.AdapterPath = adapter;
    tooling.ToolingRoot = dir.path();
    EditorController controller(tooling);
    MainWindow window(&controller);
    controller.OpenProject(descriptor);
    REQUIRE(QTest::qWaitFor([&controller]() { return controller.Caps().CanProjectSetup; },
                            SETUP_CHECK_TIMEOUT_MILLISECONDS) == true);

    const auto offer = [&window, &controller]() {
        REQUIRE(QTest::qWaitFor([&]() { return controller.Caps().CanProjectSetup; }, SETUP_CHECK_TIMEOUT_MILLISECONDS));
        controller.UseEditorEngine();
        QMessageBox* dialogOrNull = nullptr;
        const bool hasOffer = QTest::qWaitFor(
            [&]() {
                dialogOrNull = window.findChild<QMessageBox*>(QStringLiteral("ciPinDialog"));
                return dialogOrNull != nullptr && dialogOrNull->isVisible();
            },
            SETUP_CHECK_TIMEOUT_MILLISECONDS);
        // A failed repair job (for example a slow adapter start) shows no offer; report why.
        INFO(controller.State().Result.Message.toStdString());
        REQUIRE(hasOffer);
        return dialogOrNull;
    };
    const QString requestPath = dir.filePath(QStringLiteral("ci_pin_request.json"));

    // The dialog names every file the move changes, and Cancel is the default.
    QMessageBox* dialog = offer();
    CHECK(dialog->text().contains(QStringLiteral("- config/ludus-tools-revision.txt")));
    CHECK(dialog->text().contains(QStringLiteral("- .github/workflows/ci.yml")));
    CHECK(dialog->informativeText().contains(QStringLiteral("builds the SDK from source")));
    CHECK(dialog->defaultButton() == dialog->button(QMessageBox::Cancel));
    dialog->button(QMessageBox::Cancel)->click();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QTest::qWait(SHORT_SETTLE_MILLISECONDS);
    CHECK_FALSE(QFile::exists(requestPath));

    // Confirming runs the shared tooling with exactly the offered revision and files.
    dialog = offer();
    QPushButton* move = dialog->findChild<QPushButton*>(QStringLiteral("ciPinMoveButton"));
    REQUIRE(move != nullptr);
    move->click();
    QMessageBox* resultOrNull = nullptr;
    REQUIRE(QTest::qWaitFor(
        [&]() {
            resultOrNull = window.findChild<QMessageBox*>(QStringLiteral("ciPinResultDialog"));
            return resultOrNull != nullptr && resultOrNull->isVisible();
        },
        SETUP_CHECK_TIMEOUT_MILLISECONDS));
    CHECK(resultOrNull->text().contains(QStringLiteral("no published Ludus SDK")));
    QFile requestFile(requestPath);
    REQUIRE(requestFile.open(QIODevice::ReadOnly));
    const QJsonObject request = QJsonDocument::fromJson(requestFile.readAll()).object();
    CHECK(request.value(QStringLiteral("operation")).toString() == QStringLiteral("project_ci_pin"));
    CHECK(request.value(QStringLiteral("tools_ref")).toString() == QString(40, QLatin1Char('c')));
    CHECK(request.value(QStringLiteral("refresh")).toBool());
    CHECK(request.value(QStringLiteral("files")).toArray().size() == 2);
    resultOrNull->close();
}

TEST_CASE("A repair that fails on the project's pin check offers the move and repairs again", "[editor][setup][engine]")
{
    QTemporaryDir dir;
    QFile fixture(QStringLiteral(LUDUS_EDITOR_SOURCE_DIR) + QStringLiteral("/tests/fixtures/valid_v2_cmake.json"));
    REQUIRE(fixture.open(QIODevice::ReadOnly));
    const QString descriptor = dir.filePath(QStringLiteral("ludus.project.json"));
    WriteFile(descriptor, fixture.readAll());
    WriteFile(dir.filePath(QStringLiteral("CMakeLists.txt")),
              QByteArrayLiteral("cmake_minimum_required(VERSION 3.29)\n"));
    // The first Automatic repair fails to configure because the project checks the CI pin; the
    // adapter offers the move. After the pin moves, the repair that follows succeeds.
    const QString adapter = dir.filePath(QStringLiteral("pin_check_adapter.py"));
    WriteFile(adapter, QByteArrayLiteral(R"py(import json, sys
from pathlib import Path
def send(kind, **fields):
    fields.update(protocol=1, type=kind)
    if kind != 'ready': fields['job'] = request['job']
    print(json.dumps(fields), flush=True)
send('ready')
request = json.loads(sys.stdin.readline())
root = Path(request['project']).parent
if request['operation'] == 'project_setup':
    repairs = root / 'repairs.txt'
    count = int(repairs.read_text()) + 1 if repairs.exists() else 1
    repairs.write_text(str(count))
    if (root / 'pin_moved.txt').exists():
        send('result', outcome='success', stage='configuring', code='Ok', message='Project setup verified',
             cleanup_confirmed=True, exit_code=None, signal=None)
    else:
        send('ci_pin_offer', tools_ref='c' * 40, previous='a' * 40, refresh=False, verification_failed=True,
             files=['config/ludus-tools-revision.txt', 'CMakeLists.txt'],
             message='CI builds Ludus aaaaaaaa. Moving it to cccccccc changes:\n- config/ludus-tools-revision.txt'
                     '\n- CMakeLists.txt (its engine revision check names aaaaaaaa)')
        send('result', outcome='failed', stage='configuring', code='ConfigureFailed',
             message='configuring failed: the project checks its engine against the CI pin aaaaaaaa',
             cleanup_confirmed=True, exit_code=1, signal=None)
elif request['operation'] == 'project_ci_pin':
    (root / 'pin_moved.txt').write_text(json.dumps(request))
    send('setup_details', text='Moved the CI pin to Ludus cccccccc.')
    send('result', outcome='success', stage='configuring', code='Ok', message='Moved the CI pin to Ludus cccccccc',
         cleanup_confirmed=True, exit_code=None, signal=None)
else:
    send('result', outcome='success', stage='configuring', code='Ok', message='Setup checked',
         cleanup_confirmed=True, exit_code=None, signal=None)
)py"));
    ToolingPaths tooling;
    tooling.PythonPath = QString::fromUtf8(LUDUS_TEST_PYTHON);
    tooling.AdapterPath = adapter;
    tooling.ToolingRoot = dir.path();
    EditorController controller(tooling);
    MainWindow window(&controller);
    controller.OpenProject(descriptor);
    REQUIRE(QTest::qWaitFor([&controller]() { return controller.Caps().CanProjectSetup; },
                            SETUP_CHECK_TIMEOUT_MILLISECONDS) == true);

    controller.SetupProject(QString(), QString(), false, false);
    QMessageBox* dialogOrNull = nullptr;
    const bool hasOffer = QTest::qWaitFor(
        [&]() {
            dialogOrNull = window.findChild<QMessageBox*>(QStringLiteral("ciPinDialog"));
            return dialogOrNull != nullptr && dialogOrNull->isVisible();
        },
        SETUP_CHECK_TIMEOUT_MILLISECONDS);
    INFO(controller.State().Result.Message.toStdString());
    REQUIRE(hasOffer == true);
    CHECK(controller.State().Result.Code == ResultCode::ConfigureFailed);
    CHECK(dialogOrNull->text().contains(QStringLiteral("- CMakeLists.txt (its engine revision check names")));
    CHECK(dialogOrNull->informativeText().contains(QStringLiteral("checks its engine against the CI pin (aaaaaaaa)")));
    CHECK(dialogOrNull->defaultButton() == dialogOrNull->button(QMessageBox::Cancel));
    QPushButton* move = dialogOrNull->findChild<QPushButton*>(QStringLiteral("ciPinMoveButton"));
    REQUIRE(move != nullptr);
    CHECK(move->text() == QStringLiteral("Move CI pin and repair"));
    move->click();

    // The confirmed move runs, then Automatic repair runs again and verifies the project.
    const QString repairsPath = dir.filePath(QStringLiteral("repairs.txt"));
    REQUIRE(QTest::qWaitFor([&dir]() { return QFile::exists(dir.filePath(QStringLiteral("pin_moved.txt"))); },
                            SETUP_CHECK_TIMEOUT_MILLISECONDS) == true);
    const auto readRepairs = [&repairsPath]() {
        QFile file(repairsPath);
        return file.open(QIODevice::ReadOnly) == true ? file.readAll().trimmed() : QByteArray();
    };
    REQUIRE(QTest::qWaitFor(
                [&]() {
                    return readRepairs() == QByteArrayLiteral("2") &&
                           controller.State().Result.Code == ResultCode::Ok &&
                           controller.Caps().CanProjectSetup == true;
                },
                SETUP_CHECK_TIMEOUT_MILLISECONDS) == true);
    QMessageBox* resultOrNull = window.findChild<QMessageBox*>(QStringLiteral("ciPinResultDialog"));
    REQUIRE(resultOrNull != nullptr);
    CHECK(resultOrNull->text().contains(QStringLiteral("Repairing the project again")));
    resultOrNull->close();
}

TEST_CASE("Project setup failures stay actionable above World until verified", "[editor][setup][notice]")
{
    QTemporaryDir directory;
    QFile fixture(QStringLiteral(LUDUS_EDITOR_SOURCE_DIR) + QStringLiteral("/tests/fixtures/valid_v2_cmake.json"));
    REQUIRE(fixture.open(QIODevice::ReadOnly));
    const QString descriptor = directory.filePath(QStringLiteral("ludus.project.json"));
    WriteFile(descriptor, fixture.readAll());
    WriteFile(directory.filePath(QStringLiteral("CMakeLists.txt")),
              QByteArrayLiteral("cmake_minimum_required(VERSION 3.29)\n"));
    const QString adapter = directory.filePath(QStringLiteral("setup_adapter.py"));
    WriteFile(adapter, QByteArrayLiteral(R"py(import json, sys, time
from pathlib import Path
print(json.dumps(dict(protocol=1, type='ready')), flush=True)
request = json.loads(sys.stdin.readline())
time.sleep(0.15)
is_ready = Path(request['project']).with_name('ready').exists()
print(json.dumps(dict(protocol=1, type='result', job=request['job'],
    outcome='success' if is_ready else 'failed', stage='configuring',
    code='Ok' if is_ready else 'BootstrapStale',
    message='Setup checked' if is_ready else 'BootstrapStale: SDK or tool inputs changed; run repair',
    cleanup_confirmed=True, exit_code=None, signal=None)), flush=True)
)py"));
    ToolingPaths tooling;
    tooling.PythonPath = QString::fromUtf8(LUDUS_TEST_PYTHON);
    tooling.AdapterPath = adapter;
    tooling.ToolingRoot = directory.path();
    EditorController controller(tooling);
    MainWindow window(&controller);
    window.show();
    QToolBar* notice = window.findChild<QToolBar*>(QStringLiteral("projectSetupNotice"));
    QLabel* message = window.findChild<QLabel*>(QStringLiteral("projectSetupNoticeText"));
    QPushButton* repair = window.findChild<QPushButton*>(QStringLiteral("projectSetupNoticeRepair"));
    QPushButton* check = window.findChild<QPushButton*>(QStringLiteral("projectSetupNoticeCheck"));
    REQUIRE(notice != nullptr);
    REQUIRE(message != nullptr);
    REQUIRE(repair != nullptr);
    REQUIRE(check != nullptr);
    CHECK_FALSE(notice->isVisible());
    controller.OpenProject(descriptor);
    REQUIRE(QTest::qWaitFor(
        [&controller, check]() {
            return controller.State().SetupProblem.isEmpty() == false && controller.Caps().CanCloseImmediately &&
                   check->isEnabled() == true;
        },
        10000));
    CHECK(notice->isVisible());
    CHECK(message->text() == QStringLiteral("This project's build setup is out of date."));
    QLabel* detail = window.findChild<QLabel*>(QStringLiteral("projectSetupNoticeDetail"));
    REQUIRE(detail != nullptr);
    // The line says what to do; the plain-words cause and the tool's message wait in the details.
    CHECK(detail->text() ==
          QStringLiteral("Update the build settings to build and run this project with the current Ludus."));
    QLabel* details = window.findChild<QLabel*>(QStringLiteral("projectSetupNoticeDetails"));
    REQUIRE(details != nullptr);
    CHECK(details->text().contains(QStringLiteral("changed since this project was set up")));
    CHECK(message->toolTip().contains(QStringLiteral("SDK or tool inputs changed")));
    // A stale setup is a routine update, so the notice offers Update setup rather than the settings file.
    CHECK(repair->text() == QStringLiteral("Update setup"));
    CHECK(repair->isEnabled());
    ProjectDescriptor draft = controller.State().Draft;
    draft.Name = QStringLiteral("Changed project settings");
    controller.EditDraft(draft);
    CHECK(notice->isVisible());
    CHECK_FALSE(repair->isEnabled());
    CHECK_FALSE(check->isEnabled());
    CHECK(detail->text().contains(QStringLiteral("Save project settings")));
    controller.UndoProjectEdit();
    CHECK(repair->isEnabled());
    repair->click();
    QDialog* dialog = window.findChild<QDialog*>(QStringLiteral("projectSetupDialog"));
    REQUIRE(dialog != nullptr);
    CHECK(dialog->isVisible());
    dialog->reject();
    CHECK(controller.Caps().CanCloseImmediately);
    CHECK(notice->isVisible());

    controller.SetupProject(QString(), QString(), false, true);
    CHECK(notice->isVisible());
    CHECK_FALSE(repair->isEnabled());
    REQUIRE(QTest::qWaitFor(
        [&controller, check]() { return controller.Caps().CanCloseImmediately && check->isEnabled() == true; },
        10000));
    CHECK(notice->isVisible());
    CHECK(controller.State().Result.Kind == Outcome::Failed);
    controller.ClearOutput();
    CHECK(notice->isVisible());
    QAction* reset = window.findChild<QAction*>(QStringLiteral("resetWorkspaceLayout"));
    REQUIRE(reset != nullptr);
    reset->trigger();
    CHECK(notice->isVisible());

    controller.EditDraft(draft);
    controller.Save();
    CHECK(notice->isVisible());
    REQUIRE(QTest::qWaitFor(
        [&controller, check]() {
            return controller.State().Result.Kind == Outcome::Failed && controller.Caps().CanCloseImmediately &&
                   check->isEnabled() == true;
        },
        10000));
    CHECK(notice->isVisible());

    WriteFile(directory.filePath(QStringLiteral("ready")), QByteArrayLiteral("ready"));
    check->click();
    CHECK(notice->isVisible());
    REQUIRE(QTest::qWaitFor(
        [&controller, check]() { return controller.Caps().CanCloseImmediately && check->isEnabled() == true; },
        10000));
    CHECK(controller.State().SetupProblem.isEmpty());
    // A verified repair is acknowledged, in words, before the notice leaves on its own or is dismissed.
    CHECK(notice->isVisible() == true);
    CHECK(message->text() == QStringLiteral("Your project is ready."));
    CHECK(repair->isVisible() == false);
    QToolButton* dismiss = window.findChild<QToolButton*>(QStringLiteral("projectSetupNoticeDismiss"));
    REQUIRE(dismiss != nullptr);
    dismiss->click();
    CHECK(notice->isVisible() == false);

    // A graph build can detect a new tool dependency while an older read-only setup
    // check is running. Preserve that newer problem until a fresh verification succeeds.
    check->click();
    const QString renderingProblem = QStringLiteral("Rendering tools need preparation.");
    controller.ReportProjectSetupProblem(renderingProblem);
    // ToolProcess retires before its queued Finished notification refreshes the
    // controls. Wait for the button too, so the next click cannot be ignored.
    REQUIRE(QTest::qWaitFor(
        [&controller, check]() { return controller.Caps().CanCloseImmediately == true && check->isEnabled() == true; },
        SETUP_CHECK_TIMEOUT_MILLISECONDS));
    CHECK(controller.State().SetupProblem == renderingProblem);
    CHECK(notice->isVisible() == true);
    check->click();
    REQUIRE(QTest::qWaitFor(
        [&controller, check]() { return controller.Caps().CanCloseImmediately == true && check->isEnabled() == true; },
        SETUP_CHECK_TIMEOUT_MILLISECONDS));
    CHECK(controller.State().SetupProblem.isEmpty() == true);
    CHECK(message->text() == QStringLiteral("Your project is ready."));
    dismiss->click();
    CHECK(notice->isVisible() == false);

    REQUIRE(QFile::remove(directory.filePath(QStringLiteral("ready"))));
    check->click();
    REQUIRE(QTest::qWaitFor(
        [&controller, check]() { return controller.Caps().CanCloseImmediately && check->isEnabled() == true; },
        10000));
    CHECK(notice->isVisible());
    CHECK(controller.CloseProject());
    CHECK_FALSE(notice->isVisible());
}

TEST_CASE("Package Release offers to prepare a missing Release engine and then packages", "[editor][release][engine]")
{
    QTemporaryDir dir;
    QFile fixture(QStringLiteral(LUDUS_EDITOR_SOURCE_DIR) + QStringLiteral("/tests/fixtures/valid_v2_cmake.json"));
    REQUIRE(fixture.open(QIODevice::ReadOnly));
    const QString descriptor = dir.filePath(QStringLiteral("ludus.project.json"));
    WriteFile(descriptor, fixture.readAll());
    WriteFile(dir.filePath(QStringLiteral("CMakeLists.txt")),
              QByteArrayLiteral("cmake_minimum_required(VERSION 3.29)\n"));
    // Like a project fresh from New Project: packaging finds no Release engine until a request prepares one.
    const QString adapter = dir.filePath(QStringLiteral("package_adapter.py"));
    WriteFile(adapter, QByteArrayLiteral(R"py(import json, sys
from pathlib import Path
def send(kind, **fields):
    fields.update(protocol=1, type=kind)
    if kind != 'ready': fields['job'] = request['job']
    print(json.dumps(fields), flush=True)
def finish(outcome, code, message):
    send('result', outcome=outcome, stage='configuring', code=code, message=message, cleanup_confirmed=True,
         exit_code=None, signal=None)
send('ready')
request = json.loads(sys.stdin.readline())
if request['operation'] != 'package':
    finish('success', 'Ok', 'Setup checked')
elif request['prepare_engine']:
    Path(request['project']).with_name('package_request.json').write_text(json.dumps(request))
    finish('success', 'Ok', 'release package verified')
else:
    finish('failed', 'ReleaseEngineMissing', 'Packaging needs a Release engine')
)py"));
    ToolingPaths tooling;
    tooling.PythonPath = QString::fromUtf8(LUDUS_TEST_PYTHON);
    tooling.AdapterPath = adapter;
    tooling.ToolingRoot = dir.path();
    EditorController controller(tooling);
    MainWindow window(&controller);
    controller.OpenProject(descriptor);
    const auto package = [&window, &controller]() {
        REQUIRE(QTest::qWaitFor([&]() { return controller.Caps().CanPackage; }, SETUP_CHECK_TIMEOUT_MILLISECONDS) ==
                true);
        controller.PackageRelease(QStringLiteral("macos-release"), QStringLiteral("0.4.0"), QString());
        QMessageBox* dialogOrNull = nullptr;
        const bool hasOffer = QTest::qWaitFor(
            [&]() {
                dialogOrNull = window.findChild<QMessageBox*>(QStringLiteral("releaseEngineDialog"));
                return dialogOrNull != nullptr && dialogOrNull->isVisible();
            },
            SETUP_CHECK_TIMEOUT_MILLISECONDS);
        INFO(controller.State().Result.Message.toStdString());
        REQUIRE(hasOffer == true);
        return dialogOrNull;
    };
    const QString requestPath = dir.filePath(QStringLiteral("package_request.json"));

    // The question says that the build is long and what stays unchanged; Cancel is the default and starts nothing.
    QMessageBox* dialog = package();
    CHECK(dialog->informativeText().contains(QStringLiteral("half an hour")) == true);
    CHECK(dialog->informativeText().contains(QStringLiteral("0.4.0")) == true);
    CHECK(dialog->defaultButton() == dialog->button(QMessageBox::Cancel));
    dialog->button(QMessageBox::Cancel)->click();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QTest::qWait(SHORT_SETTLE_MILLISECONDS);
    CHECK(QFile::exists(requestPath) == false);
    CHECK(controller.State().Busy() == false);

    // Confirming repeats the same package request, now preparing the engine first.
    dialog = package();
    QPushButton* prepareOrNull = dialog->findChild<QPushButton*>(QStringLiteral("releaseEnginePrepareButton"));
    REQUIRE(prepareOrNull != nullptr);
    prepareOrNull->click();
    REQUIRE(QTest::qWaitFor(
                [&]() {
                    return controller.State().Busy() == false && controller.State().Result.Kind == Outcome::Success &&
                           QFile::exists(requestPath) == true;
                },
                SETUP_CHECK_TIMEOUT_MILLISECONDS) == true);
    QFile requestFile(requestPath);
    REQUIRE(requestFile.open(QIODevice::ReadOnly) == true);
    const QJsonObject request = QJsonDocument::fromJson(requestFile.readAll()).object();
    CHECK(request.value(QStringLiteral("profile")).toString() == QStringLiteral("macos-release"));
    CHECK(request.value(QStringLiteral("version")).toString() == QStringLiteral("0.4.0"));
    CHECK(request.value(QStringLiteral("sdk")).toString().isEmpty() == true);
}
