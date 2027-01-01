#include "internal/audio_workspace.h"
#include "internal/content_import.h"
#include "internal/score_audition.h"
#include "internal/score_editor.h"
#include "wav_fixture.h"
#include <ludus/foundation/containers/span_compatibility.hpp>

#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <catch2/catch_test_macros.hpp>

#if defined(Q_OS_LINUX) || defined(Q_OS_MACOS)
namespace
{
using namespace ludus::foundation;
using namespace ludus::editor;
namespace audio = ludus::audio;
namespace content = ludus::content;
void GenerateScore(const QString& root)
{
    QProcess generator;
    generator.start(
        QStringLiteral("python3"),
        {QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/examples/audio-content/generate_transition_fixture.py"), root});
    REQUIRE(generator.waitForFinished() == true);
    REQUIRE(generator.exitCode() == 0);
}
QByteArray ReadScore(const QString& root)
{
    QFile file(root + QStringLiteral("/journey.json"));
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}
void WriteFixtureFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}
void ClickScoreButton(QWidget& inoutWidget, const QString& text)
{
    for (QPushButton* button : inoutWidget.findChildren<QPushButton*>())
    {
        if (button->text() == text)
        {
            REQUIRE(button->isEnabled() == true);
            button->click();
            return;
        }
    }
    FAIL("Score action unavailable");
}
TEST_CASE("New score opens two linked sections on the selected imported source", "[editor][audio][score]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = directory.path();
    GenerateScore(root);
    AudioWorkspace workspace;
    workspace.SetRoot(root);
    QListWidget* resourcesOrNull = workspace.findChild<QListWidget*>(QStringLiteral("audio-resources"));
    REQUIRE(resourcesOrNull != nullptr);
    const QList<QListWidgetItem*> sources =
        resourcesOrNull->findItems(QStringLiteral("source/explore"), Qt::MatchExactly);
    REQUIRE(sources.size() == 1);
    resourcesOrNull->setCurrentItem(sources.first());
    QTimer prompts;
    QObject::connect(&prompts, &QTimer::timeout, []() {
        QInputDialog* inputOrNull = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
        if (inputOrNull != nullptr)
        {
            if (inputOrNull->inputMode() == QInputDialog::TextInput)
            {
                inputOrNull->setTextValue(QStringLiteral("music/new"));
            }
            inputOrNull->accept();
        }
    });
    prompts.start(10);
    ClickScoreButton(workspace, QStringLiteral("New score"));
    prompts.stop();
    QComboBox* transitionsOrNull = workspace.findChild<QComboBox*>(QStringLiteral("score-cue"));
    REQUIRE(transitionsOrNull != nullptr);
    REQUIRE(transitionsOrNull->count() == 2);
    REQUIRE(workspace.OpenResource(QStringLiteral("music/new")) == true);
    CHECK(workspace.IsDirty() == false);
    QFile saved(root + QStringLiteral("/definitions/music/new.json"));
    REQUIRE(saved.open(QIODevice::ReadOnly) == true);
    CHECK(saved.readAll().count("source/explore") == 2);
}

TEST_CASE("Dynamic score alternatives leave one undoable edit and retain revision evidence", "[editor][audio][score]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = directory.path();
    GenerateScore(root);
    const QByteArray original = ReadScore(root);
    AudioWorkspace workspace;
    workspace.SetRoot(root);
    REQUIRE(workspace.OpenResource(QStringLiteral("music/journey")) == true);
    QComboBox* choiceOrNull = workspace.findChild<QComboBox*>(QStringLiteral("score-choice"));
    QListWidget* runsOrNull = workspace.findChild<QListWidget*>(QStringLiteral("score-evidence"));
    REQUIRE(choiceOrNull != nullptr);
    REQUIRE(runsOrNull != nullptr);
    choiceOrNull->setCurrentIndex(2);
    ClickScoreButton(workspace, QStringLiteral("Audition transition"));
    REQUIRE(runsOrNull->count() == 1);
    REQUIRE(runsOrNull->item(0)->text().contains(QStringLiteral("bar · trial")) == true);
    REQUIRE(QTest::qWaitFor([&]() { return runsOrNull->item(0)->text().contains(QStringLiteral("observed +")); },
                            8000) == true);
    ClickScoreButton(workspace, QStringLiteral("Stop score"));
    ClickScoreButton(workspace, QStringLiteral("Discard timing"));
    REQUIRE(workspace.IsDirty() == false);
    REQUIRE(ReadScore(root) == original);
    choiceOrNull->setCurrentIndex(2);
    ClickScoreButton(workspace, QStringLiteral("Apply timing"));
    REQUIRE(workspace.IsDirty() == true);
    const QString previous = runsOrNull->item(0)->text();
    Q_EMIT runsOrNull->itemActivated(runsOrNull->item(0));
    REQUIRE(runsOrNull->item(0)->text() == previous);
    ClickScoreButton(workspace, QStringLiteral("Undo"));
    REQUIRE(workspace.IsDirty() == false);
    ClickScoreButton(workspace, QStringLiteral("Redo"));
    QTimer::singleShot(0, []() {
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (boxOrNull != nullptr)
        {
            boxOrNull->done(QMessageBox::Cancel);
        }
    });
    REQUIRE(workspace.OpenResource(QStringLiteral("sound/accent")) == false);
    REQUIRE(workspace.IsDirty() == true);
    workspace.Save();
    REQUIRE(workspace.IsDirty() == false);
    REQUIRE(workspace.OpenResource(QStringLiteral("music/journey")) == true);
    QComboBox* cueOrNull = workspace.findChild<QComboBox*>(QStringLiteral("score-cue"));
    REQUIRE(cueOrNull != nullptr);
    CHECK(cueOrNull->currentText().endsWith(QStringLiteral("bar")) == true);
    REQUIRE(runsOrNull->count() == 0);
    workspace.ShutdownPreview();
    REQUIRE(QTest::qWaitFor([&]() { return workspace.PreviewFinished(); }, 5000) == true);
}

TEST_CASE("The composer and native mixer agree about the first incoming transient", "[editor][audio][score]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = directory.path();
    GenerateScore(root);
    QByteArray json = ReadScore(root);
    bool isLate = false;
    uint32 expected = 24000;
    SECTION("On time") {}
    SECTION("Late on the same grid")
    {
        isLate = true;
        expected = 48000;
    }
    SECTION("Try a bar without saving")
    {
        const QByteArray beat("\"quantize\": \"beat\"");
        const qsizetype edge = json.indexOf(beat);
        REQUIRE(edge >= 0);
        json.replace(edge, beat.size(), "\"quantize\": \"bar\"");
        expected = 96000;
    }
    audio::AudioSystem system;
    REQUIRE(system.Initialize({}) == audio::Status::Ok);
    ScoreAudition player(system,
                         {
                             .Root = root.toUtf8(),
                             .Id = "music/journey",
                             .Json = json,
                             .Destination = "arrived",
                             .Run = 1,
                             .IsLate = isLate,
                         });
    REQUIRE(player.Begin() == true);
    const std::string_view buses[] = {"music"};
    const std::string_view groups[] = {"accents"};
    content::Status result = content::Status::Pending;
    REQUIRE(QTest::qWaitFor(
                [&]() {
                    result = player.Poll({buses, groups});
                    return result != content::Status::Pending;
                },
                5000) == true);
    REQUIRE(result == content::Status::Ok);
    REQUIRE(player.Start() == audio::Status::Ok);
    constexpr uint32 BLOCK = 512;
    constexpr uint32 MARKER_OFFSET = 384;
    StaticArray<float32, BLOCK * 2> output{};
    uint32 markers = 0;
    QString report;
    for (uint32 position = 0; position < expected + 2 * BLOCK; position += BLOCK)
    {
        REQUIRE(system.RenderOffline(MakeSpan(output),
                                     audio::ChannelLayout::Stereo,
                                     audio::BufferLayout::Interleaved,
                                     BLOCK) == audio::Status::Ok);
        report = player.Update();
        for (uint32 frame = 0; frame < BLOCK; ++frame)
        {
            if (output[frame * 2 + 1] > 0.1F)
            {
                CHECK(position + frame == expected + MARKER_OFFSET);
                ++markers;
            }
        }
        QTest::qWait(1);
    }
    INFO(report.toStdString());
    CHECK(markers == 1);
    CHECK(player.Control({ .Operation = ScoreControl::Action::Intensity, .Id = {}, .Intensity = 0.5F }) ==
          audio::Status::Ok);
    CHECK(player.Control({ .Operation = ScoreControl::Action::Stinger, .Id = "accent" }) == audio::Status::Ok);
    CHECK(report.contains(QStringLiteral("deferred")) == isLate);
    CHECK(report.contains(QStringLiteral("request +24000")) == true);
    CHECK(report.contains(QStringLiteral("accepted +%1").arg(expected)) == true);
    CHECK(report.contains(QStringLiteral("observed +%1").arg(expected)) == true);
}

TEST_CASE("A replacement audition waits for a full transition to release its streams", "[editor][audio][score]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = directory.path();
    GenerateScore(root);
    QByteArray json = ReadScore(root);
    json.replace("\"fade_frames\": 0", "\"fade_frames\": 24000");
    WriteFixtureFile(root + QStringLiteral("/journey.json"), json);
    AudioWorkspace workspace;
    workspace.SetRoot(root);
    REQUIRE(workspace.OpenResource(QStringLiteral("music/journey")) == true);
    QListWidget* runsOrNull = workspace.findChild<QListWidget*>(QStringLiteral("score-evidence"));
    QComboBox* choiceOrNull = workspace.findChild<QComboBox*>(QStringLiteral("score-choice"));
    REQUIRE(runsOrNull != nullptr);
    REQUIRE(choiceOrNull != nullptr);
    choiceOrNull->setCurrentIndex(2);
    ClickScoreButton(workspace, QStringLiteral("Audition transition"));
    REQUIRE(QTest::qWaitFor(
                [&]() {
                    const QString evidence = runsOrNull->item(0)->text();
                    return evidence.contains(QStringLiteral("accepted +96000")) == true &&
                           evidence.contains(QStringLiteral("observed —")) == true;
                },
                5000) == true);
    choiceOrNull->setCurrentIndex(0);
    ClickScoreButton(workspace, QStringLiteral("Audition transition"));
    REQUIRE(runsOrNull->count() == 2);
    REQUIRE(
        QTest::qWaitFor([&]() { return runsOrNull->item(0)->text().contains(QStringLiteral("Waiting for streams")); },
                        5000) == true);
    const bool hasTransition =
        QTest::qWaitFor([&]() { return runsOrNull->item(0)->text().contains(QStringLiteral("observed +24000")); },
                        8000);
    INFO(runsOrNull->item(0)->text().toStdString());
    REQUIRE(hasTransition == true);
    ClickScoreButton(workspace, QStringLiteral("Stop score"));
    CHECK(workspace.IsDirty() == false);
    CHECK(ReadScore(root) == json);
}
TEST_CASE("Score properties retain the last saved definition on invalid dependencies", "[editor][audio][score]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = directory.path();
    GenerateScore(root);
    const QByteArray original = ReadScore(root);
    AudioWorkspace workspace;
    workspace.SetRoot(root);
    REQUIRE(workspace.OpenResource(QStringLiteral("music/journey")) == true);
    QComboBox* propertyOrNull = workspace.findChild<QComboBox*>(QStringLiteral("score-property"));
    REQUIRE(propertyOrNull != nullptr);
    const int32 index = propertyOrNull->findText(QStringLiteral("explore · layer 1"), Qt::MatchStartsWith);
    REQUIRE(index >= 0);
    propertyOrNull->setCurrentIndex(index);
    const auto edit = [&](const QString& field, const QString& value) {
        QTimer::singleShot(0, [field, value]() {
            QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (dialogOrNull == nullptr)
            {
                return;
            }
            QLineEdit* inputOrNull = dialogOrNull->findChild<QLineEdit*>(field);
            QDialogButtonBox* buttonsOrNull = dialogOrNull->findChild<QDialogButtonBox*>();
            if (inputOrNull != nullptr && buttonsOrNull != nullptr)
            {
                inputOrNull->setText(value);
                buttonsOrNull->button(QDialogButtonBox::Ok)->click();
            }
            if (dialogOrNull->isVisible() == true)
            {
                dialogOrNull->reject();
            }
        });
        ClickScoreButton(workspace, QStringLiteral("Edit properties"));
    };
    edit(QStringLiteral("gain_curve"), QStringLiteral("[[1,1],[0,0]]"));
    CHECK(workspace.IsDirty() == false);
    edit(QStringLiteral("source"), QStringLiteral("source/missing"));
    REQUIRE(workspace.IsDirty() == true);
    workspace.Save();
    CHECK(workspace.IsDirty() == true);
    CHECK(ReadScore(root) == original);
    ClickScoreButton(workspace, QStringLiteral("Undo"));
    QLabel* messageOrNull = workspace.findChild<QLabel*>(QStringLiteral("audio-message"));
    REQUIRE(messageOrNull != nullptr);
    const int32 section = propertyOrNull->findText(QStringLiteral("sections · explore"));
    REQUIRE(section >= 0);
    propertyOrNull->setCurrentIndex(section);
    edit(QStringLiteral("loop_end_frame"), QStringLiteral("192001"));
    REQUIRE(workspace.IsDirty() == true);
    workspace.Save();
    CHECK(workspace.IsDirty() == true);
    CHECK(ReadScore(root) == original);
    CHECK(messageOrNull->text().contains(QStringLiteral("192000")) == true);
    ClickScoreButton(workspace, QStringLiteral("Undo"));
    propertyOrNull->setCurrentIndex(index);
    edit(QStringLiteral("source"), QStringLiteral("source/arrive"));
    const Array<uint8> monoStem = audio::test::MakeSineWav(48000, 1, 192000);
    const QString stem = root + QStringLiteral("/arrive.wav");
    REQUIRE(QFile::rename(stem, stem + QStringLiteral(".original")) == true);
    REQUIRE(content::SaveFile(root.toUtf8().constData(), "arrive.wav", MakeSpan(monoStem), nullptr) ==
            content::Status::Ok);
    workspace.Save();
    CHECK(workspace.IsDirty() == true);
    CHECK(ReadScore(root) == original);
    CHECK(messageOrNull->text().contains(QStringLiteral("channels")) == true);
    REQUIRE(QFile::rename(stem, stem + QStringLiteral(".mono")) == true);
    REQUIRE(QFile::rename(stem + QStringLiteral(".original"), stem) == true);
    ClickScoreButton(workspace, QStringLiteral("Undo"));
    edit(QStringLiteral("gain_curve"), QStringLiteral("[[0,0.25],[1,1]]"));
    const QString path = root + QStringLiteral("/accent.json");
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    const QByteArray sound = file.readAll();
    file.close();
    QByteArray looping = sound;
    looping.replace("\"enabled\": false", "\"enabled\": true").replace("\"end_frame\": 0", "\"end_frame\": 48000");
    WriteFixtureFile(path, looping);
    workspace.Save();
    CHECK(workspace.IsDirty() == true);
    CHECK(ReadScore(root) == original);
    CHECK(messageOrNull->text().contains(QStringLiteral("sound/accent")) == true);
    CHECK(messageOrNull->text().contains(QStringLiteral("looping")) == true);
    WriteFixtureFile(path, sound);
    REQUIRE(workspace.IsDirty() == true);
    workspace.Save();
    CHECK(workspace.IsDirty() == false);
    CHECK(ReadScore(root).contains("0.25") == true);
}
TEST_CASE("A rejected score preview preserves the live transport", "[editor][audio][score]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = directory.path();
    GenerateScore(root);
    AudioWorkspace workspace;
    workspace.SetRoot(root);
    REQUIRE(workspace.OpenResource(QStringLiteral("music/journey")) == true);
    QListWidget* runsOrNull = workspace.findChild<QListWidget*>(QStringLiteral("score-evidence"));
    REQUIRE(runsOrNull != nullptr);
    ClickScoreButton(workspace, QStringLiteral("Play score"));
    REQUIRE(QTest::qWaitFor([&]() { return runsOrNull->item(0)->text().contains(QStringLiteral("beat grid")); },
                            5000) == true);
    REQUIRE(QFile::rename(root + QStringLiteral("/accent.json"), root + QStringLiteral("/missing.json")) == true);
    ClickScoreButton(workspace, QStringLiteral("Play score"));
    REQUIRE(QTest::qWaitFor(
                [&]() { return runsOrNull->item(0)->text().contains(QStringLiteral("Cannot play sound/accent")); },
                5000) == true);
    ClickScoreButton(workspace, QStringLiteral("State · arrived"));
    REQUIRE(QTest::qWaitFor([&]() { return runsOrNull->item(1)->text().contains(QStringLiteral("observed +")); },
                            5000) == true);
    ClickScoreButton(workspace, QStringLiteral("Stop score"));
    CHECK(workspace.IsDirty() == false);
}
TEST_CASE("Reimport checks the saved dynamic score before publishing", "[editor][audio][score]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = directory.path();
    GenerateScore(root);
    ContentImportGate gate;
    const ContentImportResult accepted =
        ImportAudioSource({root, root + QStringLiteral("/arrive.wav"), QStringLiteral("source/explore")}, gate);
    REQUIRE(accepted.Status == content::Status::Ok);
    QFile catalog(root + QStringLiteral("/catalog.json"));
    REQUIRE(catalog.open(QIODevice::ReadOnly) == true);
    const QByteArray revision = catalog.readAll();
    catalog.close();
    QByteArray json = ReadScore(root);
    const QByteArray source("source/explore");
    const qsizetype first = json.indexOf(source);
    REQUIRE(first >= 0);
    json.replace(first, source.size(), "source/arrive");
    WriteFixtureFile(root + QStringLiteral("/journey.json"), json);
    const Array<uint8> monoStem = audio::test::MakeSineWav(48000, 1, 192000);
    REQUIRE(content::SaveFile(root.toUtf8().constData(), "mono.wav", MakeSpan(monoStem), nullptr) ==
            content::Status::Ok);
    ContentImportGate monoGate;
    const ContentImportResult mismatch =
        ImportAudioSource({root, root + QStringLiteral("/mono.wav"), QStringLiteral("source/explore")}, monoGate);
    REQUIRE(mismatch.Status == content::Status::Invalid);
    CHECK(mismatch.Message.contains(QStringLiteral("2 channels")) == true);
    const Array<uint8> shortStem = audio::test::MakeSineWav(48000, 2, 48000);
    REQUIRE(content::SaveFile(root.toUtf8().constData(), "short.wav", MakeSpan(shortStem), nullptr) ==
            content::Status::Ok);
    ContentImportGate nextGate;
    const ContentImportResult rejected =
        ImportAudioSource({root, root + QStringLiteral("/short.wav"), QStringLiteral("source/explore")}, nextGate);
    REQUIRE(rejected.Status == content::Status::Invalid);
    CHECK(rejected.Message.contains(QStringLiteral("192000")) == true);
    REQUIRE(catalog.open(QIODevice::ReadOnly) == true);
    CHECK(catalog.readAll() == revision);
}
} // namespace
#endif
