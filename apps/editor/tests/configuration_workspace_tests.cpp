#include "internal/configuration_workspace.h"

#include <catch2/catch_test_macros.hpp>

#include <QComboBox>
#include <QFile>
#if defined(LUDUS_CONFIGURATION_TEST_HOST)
#    include "internal/project_store.h"

#    include <QFileInfo>
#    include <QJsonArray>
#    include <QJsonDocument>
#    include <QJsonObject>
#    include <QLabel>
#    include <QProcess>
#    include <QProcessEnvironment>

#    include <string_view>
#endif
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>

using namespace ludus::editor;
using namespace ludus::foundation::config;
TEST_CASE("Configuration applies Enter to the selected setting only", "[editor][configuration]")
{
    ConfigurationWorkspace workspace;
    QTableWidget* table = workspace.findChild<QTableWidget*>(QStringLiteral("configurationSettings"));
    QLineEdit* value = workspace.findChild<QLineEdit*>(QStringLiteral("configurationValue"));
    QPushButton* apply = workspace.findChild<QPushButton*>(QStringLiteral("configurationApply"));
    REQUIRE(table != nullptr);
    REQUIRE(value != nullptr);
    REQUIRE(apply != nullptr);
    CHECK(apply->isEnabled() == false);
    table->setCurrentCell(1, 0);
    REQUIRE(value->isEnabled() == true);
    value->setText(QStringLiteral("42"));
    QTest::keyClick(value, Qt::Key_Return);
    CHECK(workspace.Dirty() == true);
    table->clearSelection();
    CHECK(apply->isEnabled() == false);
    CHECK(value->text().isEmpty() == true);
}

TEST_CASE("Configuration workspace shares runtime schema and saves sparse preferences", "[editor][configuration]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    ConfigurationWorkspace workspace;
    auto* table = workspace.findChild<QTableWidget*>(QStringLiteral("configurationSettings"));
    REQUIRE(table != nullptr);
    CHECK(table->rowCount() == 2);
    REQUIRE(workspace.Edit("host.max_frames", QStringLiteral("18446744073709551615")));
    CHECK(workspace.Dirty());
    CHECK_FALSE(workspace.Edit("host.max_frames", QStringLiteral("18446744073709551616")));
    CHECK_FALSE(workspace.Edit("host.headless", QStringLiteral("1")));
    const auto path = directory.filePath(QStringLiteral("preferences.json"));
    REQUIRE(workspace.SavePreferences(path));
    CHECK_FALSE(workspace.Dirty());
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly));
    const auto bytes = file.readAll();
    file.close();
    CHECK(bytes.contains("18446744073709551615"));
    CHECK_FALSE(bytes.contains("host.headless"));
    ConfigurationWorkspace loaded;
    REQUIRE(loaded.Load(path, Layer::Preference));
    REQUIRE(loaded.Edit("host.max_frames", {}, true));
    REQUIRE(loaded.SavePreferences(path));
    REQUIRE(file.open(QIODevice::ReadOnly));
    CHECK(file.readAll().contains("\"values\":[]"));
    file.close();
}
TEST_CASE("Configuration workspace rejects malformed files and external preference changes", "[editor][configuration]")
{
    QTemporaryDir directory;
    const auto path = directory.filePath(QStringLiteral("preferences.json"));
    ConfigurationWorkspace workspace;
    REQUIRE(workspace.Edit("host.headless", QStringLiteral("true")));
    REQUIRE(workspace.SavePreferences(path));
    REQUIRE(workspace.Edit("host.headless", QStringLiteral("false")));
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    REQUIRE(file.write("changed") == 7);
    file.close();
    CHECK_FALSE(workspace.SavePreferences(path));
    CHECK(workspace.Dirty());
    CHECK_FALSE(workspace.Load(path, Layer::Preference));
    REQUIRE(file.open(QIODevice::ReadOnly));
    CHECK(file.readAll() == QByteArrayLiteral("changed"));
}
TEST_CASE("Configuration workspace selects engine schemas explicitly and from loaded bundles",
          "[editor][configuration]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    ConfigurationWorkspace workspace;
    auto* table = workspace.findChild<QTableWidget*>(QStringLiteral("configurationSettings"));
    QComboBox* selector = workspace.findChild<QComboBox*>(QStringLiteral("configurationSchema"));
    REQUIRE(table != nullptr);
    REQUIRE(selector != nullptr);
    CHECK(workspace.GetSchemaIdentity() == "ludus.host.v1");
    CHECK(selector->count() >= 2);

    selector->setCurrentIndex(selector->findData(QStringLiteral("ludus.audio.v1")));
    CHECK(workspace.GetSchemaIdentity() == "ludus.audio.v1");
    CHECK(table->rowCount() == 4);
    CHECK_FALSE(workspace.Edit("host.headless", QStringLiteral("true")));
    REQUIRE(workspace.Edit("audio.volume.music", QStringLiteral("0.5")));
    CHECK_FALSE(workspace.Edit("audio.volume.music", QStringLiteral("2")));
    const QString audio = directory.filePath(QStringLiteral("audio.json"));
    REQUIRE(workspace.SavePreferences(audio));
    QFile file(audio);
    REQUIRE(file.open(QIODevice::ReadOnly));
    const auto bytes = file.readAll();
    file.close();
    CHECK(bytes.contains("\"schema\":\"ludus.audio.v1\""));
    CHECK(bytes.contains("audio.volume.music"));
    CHECK_FALSE(bytes.contains("audio.volume.master"));
    CHECK_FALSE(workspace.SelectSchema("ludus.audio.v0"));
    CHECK(workspace.GetSchemaIdentity() == "ludus.audio.v1");

    // A clean host workspace switches to the schema an audio bundle names.
    ConfigurationWorkspace loaded;
    REQUIRE(loaded.Load(audio, Layer::Preference));
    CHECK(loaded.GetSchemaIdentity() == "ludus.audio.v1");
    QComboBox* loadedSelector = loaded.findChild<QComboBox*>(QStringLiteral("configurationSchema"));
    REQUIRE(loadedSelector != nullptr);
    CHECK(loadedSelector->currentData().toString() == QStringLiteral("ludus.audio.v1"));
    Binding binding;
    Explanation explanation;
    REQUIRE(loaded.Preview()->Bind("audio.volume.music", binding) == Status::Ok);
    REQUIRE(loaded.Preview()->Explain(binding, explanation) == Status::Ok);
    CHECK(explanation.Requested.Real == 0.5);
    REQUIRE(loaded.SelectSchema("ludus.host.v1"));
    CHECK(loaded.findChild<QTableWidget*>(QStringLiteral("configurationSettings"))->rowCount() == 2);
}

#if defined(LUDUS_CONFIGURATION_TEST_HOST)
namespace
{
constexpr int CONFIGURATION_WAIT_MILLISECONDS = 30'000;
constexpr ludus::foundation::uint64 PROJECT_FRAME_LIMIT = 5;
constexpr ludus::foundation::uint64 PREFERENCE_FRAME_LIMIT = 2;
const QString TOOLING_ROOT = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
const QString PYTHON = QStringLiteral(LUDUS_TEST_PYTHON);

QByteArray ReadBytes(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly));
    return file.readAll();
}

void WriteBytes(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    REQUIRE(file.write(bytes) == bytes.size());
    REQUIRE(file.flush());
}

QByteArray RunConfigurationFixture(const QStringList& arguments)
{
    QStringList invocation{
        QStringLiteral("-B"),
        TOOLING_ROOT + QStringLiteral("/modules/runtime/game_host/tests/configuration_acceptance.py"),
        QStringLiteral(LUDUS_CONFIGURATION_TEST_HOST),
        QStringLiteral(LUDUS_CONFIGURATION_TEST_MODULE),
    };
    invocation.append(arguments);
    QProcess process;
#    if defined(Q_OS_MACOS)
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("LUDUS_DSYMUTIL"), QStringLiteral(LUDUS_CONFIGURATION_TEST_DSYMUTIL));
    process.setProcessEnvironment(environment);
#    endif
    process.start(PYTHON, invocation);
    REQUIRE(process.waitForFinished(CONFIGURATION_WAIT_MILLISECONDS));
    INFO(process.readAllStandardError().toStdString());
    REQUIRE(process.exitStatus() == QProcess::NormalExit);
    REQUIRE(process.exitCode() == 0);
    return process.readAllStandardOutput();
}

Explanation ReadPreview(const ConfigurationWorkspace& workspace, std::string_view key)
{
    const Context* preview = workspace.Preview();
    REQUIRE(preview != nullptr);
    Binding binding;
    Explanation explanation;
    REQUIRE(preview->Bind(key, binding) == Status::Ok);
    REQUIRE(preview->Explain(binding, explanation) == Status::Ok);
    return explanation;
}

void CheckFramePreview(const ConfigurationWorkspace& workspace, ludus::foundation::uint64 frames, Layer source)
{
    const Explanation explanation = ReadPreview(workspace, "host.max_frames");
    CHECK(explanation.Requested.Unsigned == frames);
    CHECK(explanation.IsDefault == false);
    CHECK(explanation.Winner == source);
}
} // namespace

// Thanks to Karl Wiegers, SE Radio 518, 07:12–10:10 (https://se-radio.net/?p=6107),
// for deriving requirements from an author task. This journey follows the task through a real launch.
// Thanks to Oliver Hanappi, Waldemar Hummer and Schahram Dustdar, "Asserting Reliable Convergence for
// Configuration Management Scripts", OOPSLA 2016, §§4–6 (https://doi.org/10.1145/2983990.2984000).
// We compare sparse bytes and runtime behavior after a transient publication failure and after repeated Save.
TEST_CASE("Project Configuration cooks, retries Save and launches the previewed sparse settings",
          "[editor][configuration][project-configuration]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const QString root = directory.path();
    RunConfigurationFixture({QStringLiteral("--prepare-project"), root});
    const QString descriptor = directory.filePath(QStringLiteral("ludus.project.json"));
    const ProjectConfigurationPaths paths{root};
    WriteBytes(
        paths.Manifest(),
        ReadBytes(paths.Manifest()) +
            QByteArrayLiteral("\n[profiles.preview]\nfiles = []\ndevices = [\"desktop\"]\nqualities = [\"low\"]\n"
                              "[devices]\ndesktop = []\n[qualities]\nlow = []\n"));
    const ProjectStore store;
    const LoadOutcome opened = store.Load(descriptor);
    REQUIRE(opened.Ok());
    CHECK(opened.Parse.Descriptor.RunArgs.isEmpty());
    ConfigurationWorkspace workspace;
    QString validator;
    QObject::connect(&workspace,
                     &ConfigurationWorkspace::ConfigurationValidatorChanged,
                     &workspace,
                     [&validator](const QString& path) { validator = path; });
    workspace.SetProject(descriptor, PYTHON, TOOLING_ROOT);
    QLabel* projectStatus = workspace.findChild<QLabel*>(QStringLiteral("configurationProjectStatus"));
    QLabel* editStatus = workspace.findChild<QLabel*>(QStringLiteral("configurationStatus"));
    QPushButton* cook = workspace.findChild<QPushButton*>(QStringLiteral("configurationCook"));
    QPushButton* apply = workspace.findChild<QPushButton*>(QStringLiteral("configurationApply"));
    QPushButton* reset = workspace.findChild<QPushButton*>(QStringLiteral("configurationReset"));
    QPushButton* save = workspace.findChild<QPushButton*>(QStringLiteral("configurationSave"));
    QLineEdit* value = workspace.findChild<QLineEdit*>(QStringLiteral("configurationValue"));
    QComboBox* profileOrNull = workspace.findChild<QComboBox*>(QStringLiteral("configurationProfile"));
    QComboBox* deviceOrNull = workspace.findChild<QComboBox*>(QStringLiteral("configurationDevice"));
    QComboBox* qualityOrNull = workspace.findChild<QComboBox*>(QStringLiteral("configurationQuality"));
    QTableWidget* table = workspace.findChild<QTableWidget*>(QStringLiteral("configurationSettings"));
    REQUIRE(projectStatus != nullptr);
    REQUIRE(editStatus != nullptr);
    REQUIRE(cook != nullptr);
    REQUIRE(apply != nullptr);
    REQUIRE(reset != nullptr);
    REQUIRE(save != nullptr);
    REQUIRE(value != nullptr);
    REQUIRE(profileOrNull != nullptr);
    REQUIRE(deviceOrNull != nullptr);
    REQUIRE(qualityOrNull != nullptr);
    REQUIRE(table != nullptr);

    REQUIRE(QTest::qWaitFor([&]() { return cook->isEnabled(); }, CONFIGURATION_WAIT_MILLISECONDS));
    CHECK(projectStatus->text().contains(QStringLiteral("missing or stale")));
    CHECK_FALSE(QFileInfo::exists(directory.filePath(QStringLiteral(".ludus"))));
    CHECK(ReadBytes(descriptor) == opened.Bytes);

    const int preview = profileOrNull->findText(QStringLiteral("preview"));
    REQUIRE(preview >= 0);
    profileOrNull->setCurrentIndex(preview);
    CHECK(deviceOrNull->findText(QStringLiteral("desktop")) >= 0);
    CHECK(qualityOrNull->findText(QStringLiteral("low")) >= 0);
    cook->click();
    REQUIRE(QTest::qWaitFor([&]() { return cook->isEnabled(); }, CONFIGURATION_WAIT_MILLISECONDS));
    INFO(projectStatus->text().toStdString());
    REQUIRE(QFileInfo::exists(paths.Startup()));
    CheckFramePreview(workspace, PROJECT_FRAME_LIMIT, Layer::Project);
    REQUIRE(workspace.Edit("host.headless", QStringLiteral("true")));
    save->click();
    const QByteArray previous = ReadBytes(paths.Preferences());
    CHECK(previous.contains("host.headless"));

    table->setCurrentCell(1, 0);
    value->setText(QString::number(PREFERENCE_FRAME_LIMIT));
    apply->click();
    CheckFramePreview(workspace, PREFERENCE_FRAME_LIMIT, Layer::Preference);
    CHECK(editStatus->text().contains(QStringLiteral("Save to use")));
    workspace.FailNextPreferenceCommitForTest();
    save->click();
    CHECK(workspace.Dirty());
    CHECK(editStatus->text().contains(QStringLiteral("retry Save")));
    CHECK(ReadBytes(paths.Preferences()) == previous);
    CheckFramePreview(workspace, PREFERENCE_FRAME_LIMIT, Layer::Preference);

    save->click();
    REQUIRE_FALSE(workspace.Dirty());
    const QByteArray retried = ReadBytes(paths.Preferences());
    CHECK(retried.contains("host.headless"));
    CHECK(retried.contains("host.max_frames"));
    save->click();
    CHECK(ReadBytes(paths.Preferences()) == retried);
    const QStringList launch{QStringLiteral("--launch-project"),
                             root,
                             QStringLiteral("--tooling-root"),
                             TOOLING_ROOT,
                             QStringLiteral("--frames")};
    workspace.SetProject(descriptor, PYTHON, TOOLING_ROOT);
    REQUIRE(QTest::qWaitFor([&]() { return cook->isEnabled(); }, CONFIGURATION_WAIT_MILLISECONDS));
    CheckFramePreview(workspace, PREFERENCE_FRAME_LIMIT, Layer::Preference);
    RunConfigurationFixture(launch + QStringList{QString::number(PREFERENCE_FRAME_LIMIT)});

    WriteBytes(paths.Preferences(), previous);
    workspace.SetProject(descriptor, PYTHON, TOOLING_ROOT);
    REQUIRE(QTest::qWaitFor([&]() { return cook->isEnabled(); }, CONFIGURATION_WAIT_MILLISECONDS));
    REQUIRE(workspace.Edit("host.max_frames", QString::number(PREFERENCE_FRAME_LIMIT)));
    save->click();
    CHECK(ReadBytes(paths.Preferences()) == retried);
    CheckFramePreview(workspace, PREFERENCE_FRAME_LIMIT, Layer::Preference);
    RunConfigurationFixture(launch + QStringList{QString::number(PREFERENCE_FRAME_LIMIT)});

    workspace.SetProject({}, {}, {});
    workspace.SetProject(descriptor, PYTHON, TOOLING_ROOT);
    REQUIRE(QTest::qWaitFor([&]() { return cook->isEnabled(); }, CONFIGURATION_WAIT_MILLISECONDS));
    table->setCurrentCell(1, 0);
    reset->click();
    save->click();
    const QByteArray inherited = ReadBytes(paths.Preferences());
    CHECK_FALSE(inherited.contains("host.max_frames"));
    CHECK(inherited.contains("host.headless"));
    CheckFramePreview(workspace, PROJECT_FRAME_LIMIT, Layer::Project);
    RunConfigurationFixture(launch + QStringList{QString::number(PROJECT_FRAME_LIMIT)});

    const QByteArray cooked = ReadBytes(paths.Startup());
    const QString source = directory.filePath(QStringLiteral("config/game.toml"));
    QByteArray changed = ReadBytes(source);
    changed.replace("max_frames = 5", "max_frames = 7");
    WriteBytes(source, changed);
    workspace.SetProject(descriptor, PYTHON, TOOLING_ROOT);
    REQUIRE(QTest::qWaitFor([&]() { return cook->isEnabled(); }, CONFIGURATION_WAIT_MILLISECONDS));
    CHECK(projectStatus->text().contains(QStringLiteral("game.toml changed")));
    CHECK(ReadBytes(paths.Startup()) == cooked);
    CHECK(ReadBytes(paths.Preferences()) == inherited);
    profileOrNull->setCurrentText(QStringLiteral("unknown"));
    cook->click();
    REQUIRE(QTest::qWaitFor([&]() { return cook->isEnabled(); }, CONFIGURATION_WAIT_MILLISECONDS));
    CHECK(projectStatus->text().contains(QStringLiteral("unknown profile")));
    CHECK(projectStatus->text().contains(QStringLiteral("preview")));
    CHECK(projectStatus->text().contains(QStringLiteral("default")));
    CHECK(ReadBytes(paths.Startup()) == cooked);
    CHECK(ReadBytes(descriptor) == opened.Bytes);

    // Play uses the saved selection even when an attempted replacement was rejected.
    REQUIRE(validator.isEmpty() == false);
    constexpr ludus::foundation::uint64 RECOOKED_FRAME_LIMIT = 7;
    const QStringList recook =
        launch + QStringList{QString::number(RECOOKED_FRAME_LIMIT), QStringLiteral("--recook-with"), validator};
    RunConfigurationFixture(recook);
    workspace.RefreshAfterRecook();
    REQUIRE(QTest::qWaitFor([&]() { return cook->isEnabled(); }, CONFIGURATION_WAIT_MILLISECONDS));
    CHECK(profileOrNull->currentText() == QStringLiteral("preview"));
    CHECK(profileOrNull->currentIndex() == preview);
    CheckFramePreview(workspace, RECOOKED_FRAME_LIMIT, Layer::Project);
    const Explanation recooked = ReadPreview(workspace, "host.max_frames");
    CHECK(recooked.From.Source.GetView() == "game.toml");
    const QByteArray accepted = ReadBytes(paths.Startup());
    REQUIRE(accepted != cooked);
    REQUIRE(workspace.Edit("host.max_frames", QString::number(PREFERENCE_FRAME_LIMIT)));
    changed.replace("max_frames = 7", "max_frames = -1");
    WriteBytes(source, changed);
    const QByteArray rejection = RunConfigurationFixture(recook + QStringList{QStringLiteral("--expect-rejection")});
    CHECK(rejection.contains("game.toml"));
    CHECK(rejection.contains("host.max_frames"));
    CHECK(rejection.contains("ludus-config --schema"));
    CHECK(ReadBytes(paths.Startup()) == accepted);
    CHECK(ReadBytes(paths.Preferences()) == inherited);
    CHECK(workspace.Dirty());
    CheckFramePreview(workspace, PREFERENCE_FRAME_LIMIT, Layer::Preference);
}

TEST_CASE("Project Configuration preserves precedence and provenance through cook and Play",
          "[editor][configuration][project-configuration]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const QString root = directory.path();
    const ProjectConfigurationPaths paths{root};
    RunConfigurationFixture({QStringLiteral("--prepare-project"), root});
    const QByteArray matrixBytes = RunConfigurationFixture({QStringLiteral("--startup-matrix")});
    const QJsonDocument matrix = QJsonDocument::fromJson(matrixBytes);
    REQUIRE(matrix.isArray());
    REQUIRE(matrix.array().isEmpty() == false);

    ConfigurationWorkspace workspace;
    workspace.SetProject(directory.filePath(QStringLiteral("ludus.project.json")), PYTHON, TOOLING_ROOT);
    QPushButton* cookOrNull = workspace.findChild<QPushButton*>(QStringLiteral("configurationCook"));
    QLabel* statusOrNull = workspace.findChild<QLabel*>(QStringLiteral("configurationProjectStatus"));
    REQUIRE(cookOrNull != nullptr);
    REQUIRE(statusOrNull != nullptr);
    const QTableWidget* settingsOrNull = workspace.findChild<QTableWidget*>(QStringLiteral("configurationSettings"));
    REQUIRE(settingsOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([&]() { return cookOrNull->isEnabled(); }, CONFIGURATION_WAIT_MILLISECONDS));

    const QJsonArray rows = matrix.array();
    for (const QJsonValue row : rows)
    {
        const QJsonArray fields = row.toArray();
        const QString name = fields.at(0).toString();
        const QJsonObject expected = fields.at(1).toObject();
        INFO(name.toStdString());
        RunConfigurationFixture({QStringLiteral("--author-case"), name, QStringLiteral("--project"), root});
        const QJsonArray errors = expected.value(QStringLiteral("errors")).toArray();
        if (errors.isEmpty() == false)
        {
            const QByteArray accepted = ReadBytes(paths.Startup());
            const Explanation priorFrames = ReadPreview(workspace, "host.max_frames");
            const Explanation priorHeadless = ReadPreview(workspace, "host.headless");
            REQUIRE(workspace.Preview() != nullptr);
            const ludus::foundation::uint64 revision = workspace.Preview()->Revision();
            cookOrNull->click();
            REQUIRE(QTest::qWaitFor([&]() { return cookOrNull->isEnabled(); }, CONFIGURATION_WAIT_MILLISECONDS));
            INFO(statusOrNull->text().toStdString());
            for (const QJsonValue error : errors)
            {
                CHECK(statusOrNull->text().contains(error.toString()));
            }
            CHECK(ReadBytes(paths.Startup()) == accepted);
            REQUIRE(workspace.Preview() != nullptr);
            CHECK(workspace.Preview()->Revision() == revision);
            const Explanation frames = ReadPreview(workspace, "host.max_frames");
            const Explanation headless = ReadPreview(workspace, "host.headless");
            CHECK(frames.Active.Unsigned == priorFrames.Active.Unsigned);
            CHECK(frames.Winner == priorFrames.Winner);
            CHECK(frames.From.Source.GetView() == priorFrames.From.Source.GetView());
            CHECK(headless.Active.Boolean == priorHeadless.Active.Boolean);
            CHECK(headless.Winner == priorHeadless.Winner);
            CHECK(headless.From.Source.GetView() == priorHeadless.From.Source.GetView());
            continue;
        }

        cookOrNull->click();
        REQUIRE(QTest::qWaitFor([&]() { return cookOrNull->isEnabled(); }, CONFIGURATION_WAIT_MILLISECONDS));
        INFO(statusOrNull->text().toStdString());
        const Explanation frames = ReadPreview(workspace, "host.max_frames");
        const Explanation headless = ReadPreview(workspace, "host.headless");
        const int expectedFrames = expected.value(QStringLiteral("frames")).toInt();
        REQUIRE(expectedFrames > 0);
        CHECK(frames.Requested.Unsigned == static_cast<ludus::foundation::uint64>(expectedFrames));
        CHECK(frames.Active.Unsigned == frames.Requested.Unsigned);
        CHECK(frames.IsDefault == false);
        CHECK(LayerName(frames.Winner) == expected.value(QStringLiteral("rank")).toString().toStdString());
        CHECK(frames.From.Source.GetView() == expected.value(QStringLiteral("source")).toString().toStdString());
        CHECK(headless.Active.Boolean == true);
        CHECK(headless.IsDefault == false);
        CHECK(headless.Winner == Layer::Project);
        CHECK(headless.From.Source.GetView() == "game.toml");
        constexpr int FRAME_SETTING_ROW = 1;
        constexpr int REQUESTED_COLUMN = 3;
        constexpr int SOURCE_COLUMN = 4;
        const QTableWidgetItem* requestedOrNull = settingsOrNull->item(FRAME_SETTING_ROW, REQUESTED_COLUMN);
        const QTableWidgetItem* sourceOrNull = settingsOrNull->item(FRAME_SETTING_ROW, SOURCE_COLUMN);
        REQUIRE(requestedOrNull != nullptr);
        REQUIRE(sourceOrNull != nullptr);
        CHECK(requestedOrNull->text() == QString::number(expectedFrames));
        CHECK(sourceOrNull->text() == expected.value(QStringLiteral("rank")).toString() + QStringLiteral(": ") +
                                          expected.value(QStringLiteral("source")).toString());
        RunConfigurationFixture({QStringLiteral("--launch-project"),
                                 root,
                                 QStringLiteral("--tooling-root"),
                                 TOOLING_ROOT,
                                 QStringLiteral("--frames"),
                                 QString::number(expectedFrames)});
    }
}
#endif
