#include "internal/audio_preview.h"
#include "internal/audio_workspace.h"
#include "internal/content_browser.h"
#include "internal/content_import.h"
#include "internal/main_window.h"
#include "internal/settings_page.h"
#include "internal/state_view.h"
#include "wav_fixture.h"
#include <QApplication>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileInfo>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSplitter>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <ludus/audio/content/definitions.h>

namespace
{
using namespace ludus::foundation;
// Upper bound for main-window workers to quiesce or for an accepted close to
// hide the window; the close handler retries every 20 ms while workers quiesce,
// and only a hung worker should reach this bound.
constexpr int32 CLOSE_WAIT_MILLISECONDS = 10000;
namespace content = ludus::content;
namespace audio = ludus::audio;
void Save(std::string_view root, std::string_view path, const content::Bytes& bytes)
{
    REQUIRE(content::SaveFile(root, path, bytes.Data(), nullptr) == content::Status::Ok);
}
void Fixture(const QString& path)
{
    const auto root = path.toUtf8();
    content::Catalog catalog;
    content::Resource source, soundResource;
    REQUIRE(source.Id.Set("source/hit"));
    REQUIRE(source.Path.Set("hit.wav"));
    REQUIRE(catalog.Put(source) == content::Status::Ok);
    REQUIRE(soundResource.Id.Set("sound/hit"));
    REQUIRE(soundResource.Path.Set("hit.json"));
    soundResource.Type = content::Kind::Sound;
    REQUIRE(catalog.Put(soundResource) == content::Status::Ok);
    content::Bytes bytes;
    REQUIRE(catalog.Write(bytes) == content::Status::Ok);
    Save(root.constData(), "catalog.json", bytes);
    audio::content::Sound sound;
    REQUIRE(sound.Id.Set("sound/hit"));
    REQUIRE(sound.Bus.Set("sfx"));
    REQUIRE(sound.Group.Set("default"));
    REQUIRE(sound.Variations[0].Set("source/hit"));
    sound.VariationCount = 1;
    REQUIRE(audio::content::WriteSound(sound, bytes) == content::Status::Ok);
    Save(root.constData(), "hit.json", bytes);
    const auto wav = audio::test::MakeSineWav(44100, 1, 4410);
    REQUIRE(content::SaveFile(root.constData(), "hit.wav", wav, nullptr) == content::Status::Ok);
}
void Activate(ludus::editor::AudioWorkspace& workspace)
{
    auto* list = workspace.findChild<QListWidget*>(QStringLiteral("audio-resources"));
    REQUIRE(list != nullptr);
    for (int i = 0; i < list->count(); ++i)
    {
        if (list->item(i)->text() == QStringLiteral("sound/hit"))
        {
            list->setCurrentRow(i);
            Q_EMIT list->itemActivated(list->item(i));
            return;
        }
    }
    FAIL("sound resource missing");
}
void ClickSave(ludus::editor::AudioWorkspace& workspace)
{
    for (auto* button : workspace.findChildren<QPushButton*>())
    {
        if (button->text() == QStringLiteral("Save audio"))
        {
            button->click();
            return;
        }
    }
    FAIL("save action missing");
}
} // namespace
TEST_CASE("Audio editor saves drafts, reopens canonical data and preserves external conflicts", "[editor][audio]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    Fixture(directory.path());
    ludus::editor::AudioWorkspace workspace;
    workspace.SetRoot(directory.path());
    Activate(workspace);
    auto* gain = workspace.findChild<QDoubleSpinBox*>(QStringLiteral("audio-gain"));
    REQUIRE(gain != nullptr);
    gain->setValue(0.25);
    REQUIRE(workspace.IsDirty() == true);
    ClickSave(workspace);
    REQUIRE(workspace.IsDirty() == false);
    ludus::editor::AudioWorkspace reopened;
    reopened.SetRoot(directory.path());
    Activate(reopened);
    auto* saved = reopened.findChild<QDoubleSpinBox*>(QStringLiteral("audio-gain"));
    REQUIRE(saved != nullptr);
    REQUIRE(saved->value() == 0.25);
    const auto root = directory.path().toUtf8();
    content::Bytes original;
    REQUIRE(content::ReadFile(root.constData(), "hit.json", content::MAX_DOCUMENT_BYTES, original) ==
            content::Status::Ok);
    const auto digest = content::Hash(original.Data());
    const uint8 invalid[] = {'{', '}'};
    REQUIRE(content::SaveFile(root.constData(), "hit.json", invalid, &digest) == content::Status::Ok);
    gain->setValue(0.75);
    ClickSave(workspace);
    REQUIRE(gain->value() == 0.75);
    REQUIRE(workspace.IsDirty() == true);
    content::Bytes current;
    REQUIRE(content::ReadFile(root.constData(), "hit.json", 100, current) == content::Status::Ok);
    REQUIRE(current.String() == "{}");
}
TEST_CASE("Audio import runs off the GUI thread and retains the last valid artifact after a malformed WAV",
          "[editor][audio][concurrency]")
{
    constexpr int32 IMPORT_WAIT_MILLISECONDS = 5000;
    QTemporaryDir directory;
    QTemporaryDir exported;
    REQUIRE(directory.isValid());
    REQUIRE(exported.isValid());
    const auto wav = audio::test::MakeSineWav(44100, 1, 44100);
    const auto exportRoot = exported.path().toUtf8();
    REQUIRE(content::SaveFile(exportRoot.constData(), "export.wav", wav, nullptr) == content::Status::Ok);
    std::atomic<uint32> imported{0};
    std::atomic<bool> hasDecodeError{false};
    std::atomic<bool> importedOnGui{false};
    ludus::editor::AudioPreview preview;
    const auto* guiThread = QThread::currentThread();
    // Observe the emitting thread directly: a fast import need not outlast a GUI timer.
    QObject::connect(
        &preview,
        &ludus::editor::AudioPreview::Imported,
        &preview,
        [&imported, &importedOnGui, guiThread]() {
            if (QThread::currentThread() == guiThread)
            {
                importedOnGui.store(true, std::memory_order_relaxed);
            }
            imported.fetch_add(1, std::memory_order_release);
        },
        Qt::DirectConnection);
    const ludus::editor::ContentImportSource source
    {
        .Root = directory.path(),
        .File = exported.path() + QStringLiteral("/export.wav"),
        .Id = QStringLiteral("source/hit"),
    };
    preview.Import(source);
    REQUIRE(QTest::qWaitFor([&imported] { return imported.load(std::memory_order_acquire) == 1; },
                            IMPORT_WAIT_MILLISECONDS));
    REQUIRE_FALSE(importedOnGui.load(std::memory_order_relaxed));
    preview.Import(source);
    REQUIRE(QTest::qWaitFor([&imported] { return imported.load(std::memory_order_acquire) == 2; },
                            IMPORT_WAIT_MILLISECONDS));
    REQUIRE_FALSE(importedOnGui.load(std::memory_order_relaxed));
    const auto root = directory.path().toUtf8();
    content::Bytes bytes;
    content::Catalog catalog;
    content::Diagnostic diagnostic;
    REQUIRE(content::ReadFile(root.constData(), "catalog.json", content::MAX_DOCUMENT_BYTES, bytes) ==
            content::Status::Ok);
    REQUIRE(catalog.Read(bytes.String(), diagnostic) == content::Status::Ok);
    REQUIRE(catalog.Entries().size() == 1);
    const content::Resource* resourceOrNull = catalog.Find("source/hit");
    REQUIRE(resourceOrNull != nullptr);
    const content::Digest catalogDigest = content::Hash(bytes.Data());

    // Exercise the same worker with the WAV that used to keep it from returning (#4628).
    const content::Digest sourceDigest = content::Hash(wav);
    REQUIRE(
        content::SaveFile(exportRoot.constData(), "export.wav", audio::test::FORGED_FORMAT_SIZE_WAV, &sourceDigest) ==
        content::Status::Ok);
    QObject::connect(
        &preview,
        &ludus::editor::AudioPreview::Message,
        &preview,
        [&hasDecodeError](const QString& message) {
            if (message == QStringLiteral("Source decoding failed; the last valid artifact is retained."))
            {
                hasDecodeError.store(true, std::memory_order_release);
            }
        },
        Qt::DirectConnection);
    preview.Import(source);
    REQUIRE(QTest::qWaitFor([&hasDecodeError] { return hasDecodeError.load(std::memory_order_acquire); },
                            IMPORT_WAIT_MILLISECONDS));
    preview.Stop();
    preview.Shutdown();
    REQUIRE(QTest::qWaitFor([&preview] { return preview.Finished(); }, CLOSE_WAIT_MILLISECONDS));
    CHECK(imported.load(std::memory_order_acquire) == 2);
    REQUIRE(content::ReadFile(root.constData(), "catalog.json", content::MAX_DOCUMENT_BYTES, bytes) ==
            content::Status::Ok);
    CHECK(content::Hash(bytes.Data()) == catalogDigest);
    REQUIRE(content::ReadFile(root.constData(), resourceOrNull->Path.View(), wav.GetSize(), bytes) ==
            content::Status::Ok);
    CHECK(content::Hash(bytes.Data()) == sourceDigest);
}

TEST_CASE("Cancelling close preserves the audio draft and does not save workspace preferences",
          "[editor][audio][layout]")
{
    QTemporaryDir directory;
    const auto contentRoot = directory.filePath(QStringLiteral("content"));
    REQUIRE(QDir().mkpath(contentRoot));
    Fixture(contentRoot);
    QFile descriptor(directory.filePath(QStringLiteral("ludus.project.json")));
    REQUIRE(descriptor.open(QIODevice::WriteOnly));
    descriptor.write(QByteArrayLiteral(R"json({"version":1,"name":"demo","provider":"cmake",
"source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}})json"));
    descriptor.close();
    ludus::editor::EditorController controller(ludus::editor::ToolingPaths{});
    const auto preferences = directory.filePath(QStringLiteral("workspace.json"));
    ludus::editor::MainWindow window(&controller, nullptr, preferences);
    controller.OpenProject(descriptor.fileName());
    window.show();
    auto* audio = window.findChild<ludus::editor::AudioWorkspace*>();
    REQUIRE(audio != nullptr);
    Activate(*audio);
    auto* gain = audio->findChild<QDoubleSpinBox*>(QStringLiteral("audio-gain"));
    REQUIRE(gain != nullptr);
    gain->setValue(0.25);
    bool prompted = false;
    QTimer::singleShot(0, &window, [&window, &prompted]() {
        if (auto* dialog = window.findChild<QMessageBox*>())
        {
            prompted = true;
            dialog->button(QMessageBox::Cancel)->click();
        }
    });
    CHECK_FALSE(window.close());
    CHECK(prompted);
    CHECK(window.isVisible());
    CHECK(gain->value() == 0.25);
    CHECK_FALSE(QFileInfo::exists(preferences));
    // Opening the project started a background catalog refresh. The close
    // handler ignores the event and retries every 20 ms until that job is
    // retired, so on a slow runner an accepted close() may still return false.
    // Wait for the workers the close handler checks before asserting that an
    // accepted close completes synchronously.
    ludus::editor::ContentWorkspace* contentWorkspace = window.findChild<ludus::editor::ContentWorkspace*>();
    REQUIRE(contentWorkspace != nullptr);
    REQUIRE(QTest::qWaitFor(
        [contentWorkspace, audio] { return contentWorkspace->Finished() == true && audio->PreviewFinished() == true; },
        CLOSE_WAIT_MILLISECONDS));
    // A later accepted close can publish the layout after the draft decision.
    // QMessageBox::question reports the clicked button, so the choice must be
    // a click; done(Discard) leaves no clicked button and reads as Cancel.
    QTimer::singleShot(0, &window, [&window]() {
        if (auto* dialog = window.findChild<QMessageBox*>())
        {
            dialog->button(QMessageBox::Discard)->click();
        }
    });
    CHECK(window.close());
    // A QtTest QTRY_* macro returns silently on failure inside a Catch2 case;
    // report the wait through Catch2 instead.
    REQUIRE(QTest::qWaitFor([&window] { return window.isVisible() == false; }, CLOSE_WAIT_MILLISECONDS));
    CHECK(QFileInfo::exists(preferences));
}

TEST_CASE("Audio workspace rejects mesh entries even when their bytes resemble an audio definition",
          "[editor][audio][mesh]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    Fixture(directory.path());
    const auto root = directory.path().toUtf8();
    content::Bytes bytes;
    content::Diagnostic diagnostic;
    content::Catalog catalog;
    REQUIRE(content::ReadFile(root.constData(), "catalog.json", content::MAX_DOCUMENT_BYTES, bytes) ==
            content::Status::Ok);
    const auto catalogDigest = content::Hash(bytes.Data());
    REQUIRE(catalog.Read(bytes.String(), diagnostic) == content::Status::Ok);
    content::Resource mesh;
    mesh.Type = content::Kind::Mesh;
    REQUIRE(mesh.Id.Set("mesh/disguised"));
    REQUIRE(mesh.Path.Set("mesh.json"));
    REQUIRE(catalog.Put(mesh) == content::Status::Ok);
    REQUIRE(catalog.Write(bytes) == content::Status::Ok);
    REQUIRE(content::SaveFile(root.constData(), "catalog.json", bytes.Data(), &catalogDigest) == content::Status::Ok);
    audio::content::Sound disguised;
    REQUIRE(disguised.Id.Set("mesh/disguised"));
    REQUIRE(disguised.Bus.Set("sfx"));
    REQUIRE(disguised.Group.Set("default"));
    REQUIRE(disguised.Variations[0].Set("source/hit"));
    disguised.VariationCount = 1;
    REQUIRE(audio::content::WriteSound(disguised, bytes) == content::Status::Ok);
    Save(root.constData(), "mesh.json", bytes);
    ludus::editor::AudioWorkspace workspace;
    workspace.SetRoot(directory.path());
    CHECK_FALSE(workspace.OpenResource(QStringLiteral("mesh/disguised")));
    CHECK_FALSE(workspace.CanSave());
    CHECK(workspace.OpenResource(QStringLiteral("sound/hit")));
}

namespace
{
using ludus::editor::AudioWorkspace;
using ludus::editor::StateView;
/// A fixture project with several sounds, so the list has more rows than a short window shows.
void ManyFixture(const QString& path, float32 gain = 1.0F)
{
    const auto root = path.toUtf8();
    content::Catalog catalog;
    for (int index = 0; index < 24; ++index)
    {
        const std::string name = "hit" + std::to_string(index);
        content::Resource source;
        REQUIRE(source.Id.Set(("source/" + name).c_str()));
        REQUIRE(source.Path.Set((name + ".wav").c_str()));
        REQUIRE(catalog.Put(source) == content::Status::Ok);
        content::Resource definition;
        REQUIRE(definition.Id.Set(("sound/" + name).c_str()));
        REQUIRE(definition.Path.Set((name + ".json").c_str()));
        definition.Type = content::Kind::Sound;
        REQUIRE(catalog.Put(definition) == content::Status::Ok);
        audio::content::Sound sound;
        REQUIRE(sound.Id.Set(("sound/" + name).c_str()));
        REQUIRE(sound.Bus.Set("sfx"));
        REQUIRE(sound.Group.Set("default"));
        REQUIRE(sound.Variations[0].Set(("source/" + name).c_str()));
        sound.VariationCount = 1;
        sound.Gain = gain;
        content::Bytes bytes;
        REQUIRE(audio::content::WriteSound(sound, bytes) == content::Status::Ok);
        Save(root.constData(), (name + ".json").c_str(), bytes);
    }
    content::Bytes bytes;
    REQUIRE(catalog.Write(bytes) == content::Status::Ok);
    Save(root.constData(), "catalog.json", bytes);
}
int RowOf(const QListWidget& list, const QString& id)
{
    for (int row = 0; row < list.count(); ++row)
    {
        if (list.item(row)->text() == id)
        {
            return row;
        }
    }
    return -1;
}
void ActivateRow(QListWidget& inoutList, int row)
{
    inoutList.setCurrentRow(row);
    Q_EMIT inoutList.itemActivated(inoutList.item(row));
}
/// The Audio tab as the main window hosts it: a resizable scroll area around the workspace.
class AudioHost final
{
public:
    explicit AudioHost(const QString& root) : Workspace(*new AudioWorkspace(&Scroll))
    {
        Scroll.setWidgetResizable(true);
        Scroll.setFrameShape(QFrame::NoFrame);
        Scroll.setWidget(&Workspace);
        Workspace.SetRoot(root);
    }
    void ShowAt(int width, int height)
    {
        Scroll.resize(width, height);
        Scroll.show();
        QApplication::processEvents();
    }
    [[nodiscard]] QListWidget& List() const
    {
        QListWidget* list = Workspace.findChild<QListWidget*>(QStringLiteral("audio-resources"));
        REQUIRE(list != nullptr);
        return *list;
    }
    template <typename T>
    [[nodiscard]] T& Find(const char* name) const
    {
        T* found = Workspace.findChild<T*>(QString::fromLatin1(name));
        REQUIRE(found != nullptr);
        return *found;
    }
    QScrollArea Scroll;
    AudioWorkspace& Workspace;
};
QRect RectIn(const QWidget& widget, const QWidget& ancestor)
{
    return QRect(widget.mapTo(&ancestor, QPoint(0, 0)), widget.size());
}
} // namespace
TEST_CASE("The Audio tab shows an empty state, not blank fields, until a resource is open", "[editor][audio][layout]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    ManyFixture(directory.path());
    AudioHost host(directory.path());
    host.ShowAt(1200, 800);
    const StateView& empty = host.Find<StateView>("audio-empty-state");
    const QScrollArea& form = host.Find<QScrollArea>("audio-form-scroll");
    QListWidget& list = host.List();
    CHECK(empty.isVisibleTo(&host.Workspace) == true);
    CHECK(form.isVisibleTo(&host.Workspace) == false);
    CHECK(empty.GetContent().Message == QStringLiteral("No sound or music selected"));
    CHECK(empty.GetContent().Cause.contains(QStringLiteral("edit it")) == true);
    // Selecting a row only selects it: nothing is open until it is activated.
    list.setCurrentRow(RowOf(list, QStringLiteral("sound/hit3")));
    CHECK(empty.isVisibleTo(&host.Workspace) == true);
    CHECK(form.isVisibleTo(&host.Workspace) == false);
    ActivateRow(list, RowOf(list, QStringLiteral("sound/hit3")));
    CHECK(empty.isVisibleTo(&host.Workspace) == false);
    CHECK(form.isVisibleTo(&host.Workspace) == true);
    CHECK(host.Find<QLineEdit>("audio-id").text() == QStringLiteral("sound/hit3"));
    // A project with no audio and a window with no project say so instead.
    QTemporaryDir emptyDirectory;
    REQUIRE(emptyDirectory.isValid());
    content::Catalog catalog;
    content::Bytes bytes;
    REQUIRE(catalog.Write(bytes) == content::Status::Ok);
    const QByteArray emptyRoot = emptyDirectory.path().toUtf8();
    Save(emptyRoot.constData(), "catalog.json", bytes);
    AudioHost emptyHost(emptyDirectory.path());
    emptyHost.ShowAt(800, 600);
    CHECK(emptyHost.Find<StateView>("audio-empty-state").GetContent().Message ==
          QStringLiteral("No audio in this project yet"));
    AudioHost closedHost(QString{});
    closedHost.ShowAt(800, 600);
    CHECK(closedHost.Find<StateView>("audio-empty-state").GetContent().Message == QStringLiteral("No project is open"));
}
TEST_CASE("The Audio tab marks the open resource apart from the selected one", "[editor][audio][layout]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    ManyFixture(directory.path());
    AudioHost host(directory.path());
    host.ShowAt(1200, 800);
    QListWidget& list = host.List();
    const int first = RowOf(list, QStringLiteral("sound/hit1"));
    const int second = RowOf(list, QStringLiteral("sound/hit2"));
    REQUIRE(first >= 0);
    REQUIRE(second >= 0);
    for (int row = 0; row < list.count(); ++row)
    {
        CHECK(list.item(row)->font().bold() == false);
    }
    ActivateRow(list, first);
    CHECK(list.item(first)->font().bold() == true);
    // Moving the selection leaves the open resource marked and does not mark the selected one.
    list.setCurrentRow(second);
    CHECK(list.item(first)->font().bold() == true);
    CHECK(list.item(second)->font().bold() == false);
    ActivateRow(list, second);
    CHECK(list.item(first)->font().bold() == false);
    CHECK(list.item(second)->font().bold() == true);
}
TEST_CASE("The Audio tab puts the list beside a form whose fields fill the pane", "[editor][audio][layout]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    ManyFixture(directory.path());
    AudioHost host(directory.path());
    host.ShowAt(1500, 900);
    QListWidget& list = host.List();
    ActivateRow(list, RowOf(list, QStringLiteral("sound/hit0")));
    QApplication::processEvents();
    const QSplitter& splitter = host.Find<QSplitter>("audio-splitter");
    const QWidget& column = host.Find<QWidget>("audio-form-column");
    const QLineEdit& sources = host.Find<QLineEdit>("audio-sources");
    CHECK(splitter.orientation() == Qt::Horizontal);
    const QRect listRect = RectIn(list, host.Scroll);
    const QRect columnRect = RectIn(column, host.Scroll);
    // The list sits to the left of the form and runs the height of the tab, not ten rows of it.
    CHECK(listRect.right() < columnRect.left());
    CHECK(list.height() >= host.Scroll.height() / 2);
    CHECK(list.verticalScrollBar()->maximum() >= 0);
    // The fields take the width left of the label column; the old layout left them about 70 px wide.
    const QRect sourcesRect = RectIn(sources, column);
    CHECK(sources.width() >= column.width() / 2);
    CHECK(sourcesRect.right() >= column.width() - 2);
    const ludus::editor::SettingsColumn* settingsColumn = qobject_cast<const ludus::editor::SettingsColumn*>(&column);
    REQUIRE(settingsColumn != nullptr);
    CHECK(sourcesRect.left() >= settingsColumn->GetLabelWidth());
    const QLineEdit& bus = host.Find<QLineEdit>("audio-bus");
    CHECK(bus.x() == sources.x());
    CHECK(bus.width() == sources.width());
}
TEST_CASE("The Audio tab stacks the list above the form in a narrow window and never scrolls sideways",
          "[editor][audio][layout]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    ManyFixture(directory.path());
    for (const int width : {360, 420, 560, 700, 900, 1500})
    {
        AudioHost host(directory.path());
        host.ShowAt(width, 760);
        QListWidget& list = host.List();
        ActivateRow(list, RowOf(list, QStringLiteral("sound/hit0")));
        QApplication::processEvents();
        INFO("width " << width);
        const QSplitter& splitter = host.Find<QSplitter>("audio-splitter");
        const QScrollArea& form = host.Find<QScrollArea>("audio-form-scroll");
        const bool isSideBySide = width >= host.Workspace.fontMetrics().averageCharWidth() *
                                               ludus::editor::AUDIO_SIDE_BY_SIDE_MINIMUM_CHARACTERS;
        CHECK(splitter.orientation() == (isSideBySide == true ? Qt::Horizontal : Qt::Vertical));
        if (isSideBySide == false)
        {
            CHECK(RectIn(list, host.Scroll).bottom() < RectIn(form, host.Scroll).top());
        }
        // Nothing needs a horizontal scrollbar, the form's or the tab's, and every command is whole inside the tab.
        CHECK(form.horizontalScrollBar()->maximum() == 0);
        CHECK(host.Scroll.horizontalScrollBar()->maximum() == 0);
        for (const QPushButton* button : host.Workspace.findChildren<QPushButton*>())
        {
            if (button->isVisibleTo(&host.Workspace) == true)
            {
                const QRect rect = RectIn(*button, host.Workspace);
                CHECK(rect.left() >= 0);
                CHECK(rect.right() < host.Workspace.width());
            }
        }
    }
}
TEST_CASE("The Audio gain field shortens what it shows and keeps the value", "[editor][audio][layout]")
{
    for (const float32 gain : {1.0F, 0.8F, 0.8512F})
    {
        QTemporaryDir directory;
        REQUIRE(directory.isValid());
        ManyFixture(directory.path(), gain);
        AudioHost host(directory.path());
        host.ShowAt(1200, 800);
        QListWidget& list = host.List();
        ActivateRow(list, RowOf(list, QStringLiteral("sound/hit0")));
        QDoubleSpinBox& field = host.Find<QDoubleSpinBox>("audio-gain");
        INFO("gain " << gain);
        CHECK(field.decimals() == 4);
        CHECK(static_cast<float32>(field.value()) == gain);
        const QString text = field.text();
        CHECK(text.size() <= 6);
        CHECK(text.endsWith(QLatin1Char('0')) == (gain == 1.0F || gain == 0.8F));
        if (gain == 1.0F)
        {
            CHECK(text == QStringLiteral("1.00"));
        }
        if (gain == 0.8512F)
        {
            CHECK(text == QStringLiteral("0.8512"));
        }
        // Saving without touching the field writes the stored gain, not the displayed one.
        ClickSave(host.Workspace);
        content::Bytes bytes;
        const QByteArray root = directory.path().toUtf8();
        REQUIRE(content::ReadFile(root.constData(), "hit0.json", content::MAX_DOCUMENT_BYTES, bytes) ==
                content::Status::Ok);
        audio::content::Sound saved;
        content::Diagnostic diagnostic;
        REQUIRE(audio::content::ReadSound(bytes.String(), saved, diagnostic) == content::Status::Ok);
        CHECK(saved.Gain == gain);
    }
}
