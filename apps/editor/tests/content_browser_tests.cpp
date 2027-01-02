#include "content_scene_fixture.h"
#include "internal/action_strip.h"
#include "internal/chip_strip.h"
#include "internal/content_browser.h"
#include "internal/content_import.h"
#include "internal/state_view.h"
#include "wav_fixture.h"

#if !defined(LUDUS_EDITOR_COOPERATIVE_CONTENT_JOBS) && !defined(Q_OS_WASM)
#    include "internal/activity_chip.h"
#    include "internal/audio_workspace.h"
#    include "internal/code_document_tab.h"
#    include "internal/code_editor.h"
#    include "internal/code_editor_area.h"
#    include "internal/controller.h"
#    include "internal/main_window.h"
#    include "internal/project_explorer.h"

#    include <QAccessible>
#    include <QDockWidget>
#    include <QFileDialog>
#    include <QFileInfo>
#    include <QFormLayout>
#    include <QHash>
#    include <QMetaObject>
#    include <QRect>
#    include <QScopeGuard>
#    include <QTextCursor>
#    include <QTimer>
#endif

#include <ludus/audio/content/definitions.h>
#include <ludus/foundation/containers/array.hpp>

#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QHeaderView>
#include <QImage>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPersistentModelIndex>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollBar>
#include <QSet>
#include <QSignalSpy>
#include <QSize>
#include <QSortFilterProxyModel>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QSysInfo>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QToolButton>
#include <QtEndian>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <string_view>
#include <utility>

namespace
{
using namespace ludus::foundation;
using namespace ludus::editor;
using namespace ludus::editor::content_scene_fixture;
namespace content = ludus::content;
namespace audio = ludus::audio;
std::string_view View(const QByteArray& bytes)
{
    return {bytes.constData(), static_cast<usize>(bytes.size())};
}
void Write(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    REQUIRE(file.write(bytes) == bytes.size());
}
ContentRow
MakeRow(const QString& id, const QString& path, ContentType type, const QString& key = {}, const QString& label = {})
{
    ContentRow row;
    row.Id = id;
    row.Path = path;
    row.Type = type;
    row.Key = key;
    row.Label = label;
    return row;
}
void WriteFixtureWav(const QString& path, uint32 frames)
{
    const Array<uint8> data = audio::test::MakeSineWav(44100, 1, frames);
    Write(path, QByteArray(reinterpret_cast<const char*>(data.data()), static_cast<qsizetype>(data.size())));
}
QString WriteExportedWav(const QTemporaryDir& directory, uint32 frames)
{
    const QString path = directory.filePath(QStringLiteral("export.wav"));
    WriteFixtureWav(path, frames);
    return path;
}
QString WriteBrokenWav(const QTemporaryDir& directory)
{
    const QString path = directory.filePath(QStringLiteral("broken.wav"));
    Write(path, QByteArrayLiteral("RIFF this is not audio"));
    return path;
}
content::Catalog ReadCatalog(const QString& root)
{
    content::Bytes bytes;
    content::Catalog catalog;
    content::Diagnostic diagnostic;
    const auto encoded = root.toUtf8();
    REQUIRE(content::ReadFile(View(encoded), "catalog.json", content::MAX_DOCUMENT_BYTES, bytes) ==
            content::Status::Ok);
    REQUIRE(catalog.Read(bytes.String(), diagnostic) == content::Status::Ok);
    return catalog;
}
audio::content::Music WriteSavedLoop(const QString& contentRoot)
{
    content::Catalog catalog = ReadCatalog(contentRoot);
    audio::content::Music music;
    REQUIRE(music.Id.Set("music/theme"));
    REQUIRE(music.Source.Set("source/hit"));
    REQUIRE(music.Bus.Set("music"));
    music.Region = {true, 10, 400};
    content::Bytes bytes;
    REQUIRE(audio::content::WriteMusic(music, bytes) == content::Status::Ok);
    Write(QDir(contentRoot).filePath(QStringLiteral("theme.json")),
          QByteArray(bytes.String().data(), static_cast<qsizetype>(bytes.String().size())));
    content::Resource entry;
    REQUIRE(entry.Id.Set("music/theme"));
    REQUIRE(entry.Path.Set("theme.json"));
    entry.Type = content::Kind::Music;
    REQUIRE(catalog.Put(entry) == content::Status::Ok);
    REQUIRE(catalog.Write(bytes) == content::Status::Ok);
    Write(QDir(contentRoot).filePath(QStringLiteral("catalog.json")),
          QByteArray(bytes.String().data(), static_cast<qsizetype>(bytes.String().size())));
    return music;
}
void Wait(ContentWorkspace& workspace)
{
    for (uint32 attempt = 0; workspace.Busy() && attempt < 1000; ++attempt)
    {
        QTest::qWait(10);
    }
    REQUIRE_FALSE(workspace.Busy());
}
struct HookContext final
{
    ContentImportGate* Gate = nullptr;
    QString Path;
    QByteArray Bytes;
    bool Written = false;
};
void Mutate(void* input) noexcept
{
    auto* context = static_cast<HookContext*>(input);
    QFile file(context->Path);
    context->Written = file.open(QIODevice::WriteOnly) && file.write(context->Bytes) == context->Bytes.size();
}
} // namespace

TEST_CASE("Content import switches immutable versions and preserves IDs and old bytes", "[editor][content]")
{
    QTemporaryDir root, exported;
    const QString file = WriteExportedWav(exported, 500);
    ContentImportGate first;
    REQUIRE(ImportAudioSource(
                {
                    .Root = root.path(),
                    .File = file,
                    .Id = QStringLiteral("source/hit"),
                },
                first)
                .Status == content::Status::Ok);
    auto catalog = ReadCatalog(root.path());
    REQUIRE(catalog.Find("source/hit") != nullptr);
    const auto oldPath = QString::fromUtf8(catalog.Find("source/hit")->Path.Data);
    QFile oldFile(root.filePath(oldPath));
    REQUIRE(oldFile.open(QIODevice::ReadOnly));
    const auto oldBytes = oldFile.readAll();
    (void)WriteExportedWav(exported, 700);
    ContentImportGate second;
    const auto result =
        ImportAudioSource({ .Root = root.path(), .File = file, .Id = QStringLiteral("source/hit") }, second);
    REQUIRE(result.Status == content::Status::Ok);
    catalog = ReadCatalog(root.path());
    REQUIRE(catalog.Entries().size() == 1);
    CHECK(QString::fromUtf8(catalog.Find("source/hit")->Path.Data) != oldPath);
    oldFile.seek(0);
    CHECK(oldFile.readAll() == oldBytes);
    QFile reopened(root.filePath(oldPath));
    REQUIRE(reopened.open(QIODevice::ReadOnly));
    CHECK(reopened.readAll() == oldBytes);
    Write(file, QByteArrayLiteral("invalid audio"));
    ContentImportGate bad;
    CHECK(ImportAudioSource({ .Root = root.path(), .File = file, .Id = QStringLiteral("source/hit") }, bad).Status ==
          content::Status::Invalid);
    CHECK(QString::fromUtf8(ReadCatalog(root.path()).Find("source/hit")->Path.Data) == result.CandidatePath);
}

#if !defined(Q_OS_WASM)
TEST_CASE("Vorbis preflight rejects incomplete pages and other codecs before publication", "[editor][content]")
{
    QTemporaryDir root;
    QTemporaryDir exported;
    const QString file = exported.filePath(QStringLiteral("bed.ogg"));
    const ContentImportSource source{ .Root = root.path(), .File = file, .Id = QStringLiteral("source/bed") };
    // A page whose segment table claims eight bytes, initially truncated.
    QByteArray page = QByteArray::fromHex("4f676753000200000000000000000100000000000000000000000108");
    Write(file, page);
    ContentImportGate truncated;
    const ContentImportResult incomplete = ImportAudioSource(source, truncated);
    CHECK(incomplete.Status == content::Status::Invalid);
    CHECK(incomplete.Message.contains(QStringLiteral("incomplete Ogg")) == true);
    page.append("OpusHead");
    Write(file, page);
    ContentImportGate unsupported;
    const ContentImportResult wrongCodec = ImportAudioSource(source, unsupported);
    CHECK(wrongCodec.Status == content::Status::Unsupported);
    CHECK(wrongCodec.Message.contains(QStringLiteral("48 kHz stereo Ogg Vorbis")) == true);
    CHECK_FALSE(QFile::exists(root.filePath(QStringLiteral("catalog.json"))));
    CHECK_FALSE(QDir(root.filePath(QStringLiteral("sources"))).exists());
}
#endif

TEST_CASE("Cancellation and catalog conflicts never publish a broken active catalog", "[editor][content]")
{
    QTemporaryDir root, exported;
    const QString file = WriteExportedWav(exported, 500);
    ContentImportGate cancelled;
    HookContext cancelContext;
    cancelContext.Gate = &cancelled;
    ContentImportHooks cancelHooks;
    cancelHooks.Context = &cancelContext;
    cancelHooks.BeforePublish = [](void* input) noexcept { (void)static_cast<HookContext*>(input)->Gate->Cancel(); };
    REQUIRE(ImportAudioSource({ .Root = root.path(), .File = file, .Id = QStringLiteral("source/hit") },
                              cancelled,
                              nullptr,
                              cancelHooks)
                .Status == content::Status::Cancelled);
    CHECK_FALSE(QFile::exists(root.filePath(QStringLiteral("catalog.json"))));
    CHECK_FALSE(QDir(root.filePath(QStringLiteral("sources"))).exists());

    Write(root.filePath(QStringLiteral("catalog.json")), QByteArrayLiteral("{\"version\":1,\"resources\":[]}\n"));
    HookContext conflict;
    conflict.Path = root.filePath(QStringLiteral("catalog.json"));
    conflict.Bytes = QByteArrayLiteral("{\"version\":1,\"resources\":[]}\n\n");
    ContentImportHooks hooks;
    hooks.Context = &conflict;
    hooks.BeforePublish = &Mutate;
    ContentImportGate gate;
    const auto result = ImportAudioSource({ .Root = root.path(), .File = file, .Id = QStringLiteral("source/hit") },
                                          gate,
                                          nullptr,
                                          hooks);
    REQUIRE(conflict.Written);
    CHECK(result.Status == content::Status::Conflict);
    CHECK_FALSE(result.CandidatePath.isEmpty());
    CHECK(QFile::exists(root.filePath(result.CandidatePath)));
    CHECK(ReadCatalog(root.path()).Entries().empty());
}

TEST_CASE("Reimport checks saved loop constraints and changing dependencies", "[editor][content]")
{
    QTemporaryDir root, exported;
    const QString file = WriteExportedWav(exported, 500);
    ContentImportGate first;
    REQUIRE(ImportAudioSource(
                {
                    .Root = root.path(),
                    .File = file,
                    .Id = QStringLiteral("source/hit"),
                },
                first)
                .Status == content::Status::Ok);
    auto catalog = ReadCatalog(root.path());
    const auto oldPath = QString::fromUtf8(catalog.Find("source/hit")->Path.Data);
    audio::content::Music music = WriteSavedLoop(root.path());
    content::Bytes bytes;
    (void)WriteExportedWav(exported, 100);
    ContentImportGate shortSource;
    const auto shortResult =
        ImportAudioSource({ .Root = root.path(), .File = file, .Id = QStringLiteral("source/hit") }, shortSource);
    CHECK(shortResult.Status == content::Status::Invalid);
    CHECK(shortResult.Message.contains(QStringLiteral("100 frames at 44100 Hz")) == true);
    CHECK(shortResult.Message.contains(QStringLiteral("ends at frame 400")) == true);
    CHECK(shortResult.ReplacementGuidance.contains(QStringLiteral("at least 400 frames")) == true);
    CHECK(QString::fromUtf8(ReadCatalog(root.path()).Find("source/hit")->Path.Data) == oldPath);
    (void)WriteExportedWav(exported, 600);
    music.Region.End = 550;
    REQUIRE(audio::content::WriteMusic(music, bytes) == content::Status::Ok);
    HookContext changed;
    changed.Path = root.filePath(QStringLiteral("theme.json"));
    changed.Bytes = QByteArray(bytes.String().data(), static_cast<qsizetype>(bytes.String().size()));
    ContentImportHooks hooks;
    hooks.Context = &changed;
    hooks.BeforePublish = &Mutate;
    ContentImportGate dependency;
    CHECK(ImportAudioSource({ .Root = root.path(), .File = file, .Id = QStringLiteral("source/hit") },
                            dependency,
                            nullptr,
                            hooks)
              .Status == content::Status::Conflict);
    CHECK(changed.Written);
    CHECK(QString::fromUtf8(ReadCatalog(root.path()).Find("source/hit")->Path.Data) == oldPath);
}

TEST_CASE("An audio file cannot replace a source rendered from MIDI", "[editor][content]")
{
    QTemporaryDir root;
    QTemporaryDir exported;
    const QString file = WriteExportedWav(exported, 500);
    const QString catalogPath = root.filePath(QStringLiteral("catalog.json"));
    Write(catalogPath,
          QByteArrayLiteral("{\"version\":1,\"resources\":[{\"id\":\"source/cue\",\"kind\":\"audio-source\","
                            "\"path\":\"sources/midi/revision/mix.wav\"}]}\n"));
    ContentImportGate gate;
    const ContentImportResult refused =
        ImportAudioSource({ .Root = root.path(), .File = file, .Id = QStringLiteral("source/cue") }, gate);
    CHECK(refused.Status == content::Status::Conflict);
    CHECK(refused.Message.contains(QStringLiteral("saved MIDI recipe")) == true);
    CHECK(QString::fromUtf8(ReadCatalog(root.path()).Find("source/cue")->Path.Data) ==
          QStringLiteral("sources/midi/revision/mix.wav"));
    ContentImportGate other;
    CHECK(ImportAudioSource({ .Root = root.path(), .File = file, .Id = QStringLiteral("source/hit") }, other).Status ==
          content::Status::Ok);
}

TEST_CASE("Content model updates roles without resetting unchanged identities", "[editor][content][model]")
{
    ContentCatalogModel model;
    QVector<ContentRow> rows = {MakeRow(QStringLiteral("source/a"), QStringLiteral("a.wav"), ContentType::AudioSource),
                                MakeRow(QStringLiteral("source/b"), QStringLiteral("b.wav"), ContentType::AudioSource)};
    model.SetRows(rows);
    QSignalSpy resets(&model, &QAbstractItemModel::modelReset);
    QSignalSpy changes(&model, &QAbstractItemModel::dataChanged);
    QPersistentModelIndex selected(model.FindId(QStringLiteral("source/b")));
    model.SetRows(rows);
    CHECK(resets.count() == 0);
    CHECK(changes.count() == 0);
    rows[1].Path = QStringLiteral("new-b.wav");
    model.SetRows(rows);
    CHECK(changes.count() == 1);
    CHECK(resets.count() == 0);
    CHECK(selected.data(Qt::UserRole).toString() == QStringLiteral("source/b"));
    std::swap(rows[0], rows[1]);
    model.SetRows(rows);
    CHECK_FALSE(selected.isValid());
    CHECK(model.FindId(QStringLiteral("source/b")).row() == 0);
}

TEST_CASE("Content workspace preserves focused search and selection and rejects stale results",
          "[editor][content][widget]")
{
    QTemporaryDir root, exported;
    const QString file = WriteExportedWav(exported, 500);
    ContentImportGate gate;
    REQUIRE(ImportAudioSource({ .Root = root.path(), .File = file, .Id = QStringLiteral("source/hit") }, gate).Status ==
            content::Status::Ok);
    ContentWorkspace workspace;
    ContentJobs* jobs = workspace.findChild<ContentJobs*>();
    REQUIRE(jobs != nullptr);
    ContentResult old;
    QObject::connect(jobs, &ContentJobs::Completed, &workspace, [&old](const ContentResult& result) { old = result; });
    workspace.SetProject(root.path(), 1);
    Wait(workspace);
    QTableView* table = workspace.findChild<QTableView*>(QStringLiteral("contentTable"));
    QLineEdit* search = workspace.findChild<QLineEdit*>(QStringLiteral("contentSearch"));
    REQUIRE(table != nullptr);
    REQUIRE(search != nullptr);
    workspace.show();
    workspace.activateWindow();
    table->setCurrentIndex(table->model()->index(0, 0));
    search->setFocus();
    search->setText(QStringLiteral("source"));
    search->setSelection(1, 3);
    const auto selectedText = search->selectedText();
    workspace.SetProject(root.path(), 1);
    workspace.Refresh();
    Wait(workspace);
    CHECK(search->selectedText() == selectedText);
    CHECK(workspace.SelectedId() == QStringLiteral("source/hit"));
    search->setText(QStringLiteral("hidden"));
    CHECK(workspace.SelectedId().isEmpty());
    search->clear();
    CHECK(workspace.SelectedId() == QStringLiteral("source/hit"));
    auto stale = old;
    workspace.SetProject(root.path(), 2);
    Wait(workspace);
    stale.Rows.clear();
    stale.Message = QStringLiteral("stale project");
    Q_EMIT jobs->Completed(stale);
    CHECK(table->model()->rowCount() == 1);
    auto obsoleteOperation = old;
    workspace.Refresh();
    Wait(workspace);
    obsoleteOperation.Rows.clear();
    Q_EMIT jobs->Completed(obsoleteOperation);
    CHECK(table->model()->rowCount() == 1);
    Write(root.filePath(QStringLiteral("catalog.json")), QByteArrayLiteral("broken catalog"));
    workspace.Refresh();
    Wait(workspace);
    CHECK(table->model()->rowCount() == 1);
    CHECK(workspace.findChild<QLabel*>(QStringLiteral("contentStatus"))->text().contains(QStringLiteral("last valid")));
    // The failure also reads as a state: a sentence, the worker's message as the cause, a fix and a Refresh action.
    StateView* problem = workspace.findChild<StateView*>(QStringLiteral("contentProblem"));
    REQUIRE(problem != nullptr);
    CHECK(problem->isVisibleTo(&workspace) == true);
    CHECK(problem->GetContent().Message == QStringLiteral("The content catalog could not be read."));
    CHECK(problem->GetContent().Cause.contains(QStringLiteral("last valid")) == true);
    CHECK(problem->GetContent().Fix.isEmpty() == false);
    CHECK(problem->GetContent().ActionLabel == QStringLiteral("Refresh"));
    workspace.Shutdown();
    CHECK(workspace.Finished());
}

TEST_CASE("Content completion runs on the GUI owner and shutdown acknowledges cancellation",
          "[editor][content][concurrency]")
{
    QTemporaryDir root;
    Write(root.filePath(QStringLiteral("catalog.json")), QByteArrayLiteral("{\"version\":1,\"resources\":[]}\n"));
    ContentJobs jobs;
    ContentRequest request;
    request.Root = root.path();
    request.Operation = 42;
    request.ProjectEpoch = 5;
    bool delivered = false;
    bool onGui = false;
    ContentResult result;
    QObject::connect(&jobs, &ContentJobs::Completed, &jobs, [&](const ContentResult& value) {
        delivered = true;
        onGui = QThread::currentThread() == QApplication::instance()->thread();
        result = value;
    });
    REQUIRE(jobs.Start(request));
    CHECK_FALSE(jobs.Start(request));
    jobs.Shutdown();
    for (uint32 attempt = 0; jobs.Finished() == false && attempt < 1000; ++attempt)
    {
        QTest::qWait(10);
    }
    REQUIRE(jobs.Finished());
    CHECK(delivered);
    CHECK(onGui);
    CHECK(result.Request.Operation == 42);
    CHECK(result.Request.ProjectEpoch == 5);
    CHECK_FALSE(jobs.Start(request));
}

#if defined(LUDUS_EDITOR_COOPERATIVE_CONTENT_JOBS)
TEST_CASE("Browser content cancellation before dispatch publishes no source or catalog", "[editor][content][browser]")
{
    QTemporaryDir root;
    QTemporaryDir exported;
    const QString file = WriteExportedWav(exported, 500);
    ContentJobs jobs;
    ContentRequest request;
    request.Root = root.path();
    request.File = file;
    request.Id = QStringLiteral("source/cancelled");
    content::Status status = content::Status::Pending;
    QObject::connect(&jobs, &ContentJobs::Completed, &jobs, [&](const ContentResult& result) {
        status = result.Status;
    });
    REQUIRE(jobs.Start(request) == true);
    REQUIRE(jobs.Cancel() == true);
    while (jobs.Finished() == false)
    {
        QTest::qWait(10);
    }
    CHECK(status == content::Status::Cancelled);
    CHECK(QFile::exists(root.filePath(QStringLiteral("catalog.json"))) == false);
    CHECK(QDir(root.filePath(QStringLiteral("sources"))).exists() == false);
}
#endif

TEST_CASE("Destroying active content owners retires copied work without late delivery",
          "[editor][content][concurrency]")
{
    QTemporaryDir root;
    const auto catalog = QByteArrayLiteral("{\"version\":1,\"resources\":[]}\n");
    Write(root.filePath(QStringLiteral("catalog.json")), catalog);
    bool delivered = false;
    for (uint32 attempt = 0; attempt < 32; ++attempt)
    {
        ContentJobs jobs;
        ContentRequest request;
        request.Root = root.path();
        request.Operation = attempt;
        QObject::connect(&jobs, &ContentJobs::Completed, QApplication::instance(), [&](const ContentResult&) {
            delivered = true;
        });
        REQUIRE(jobs.Start(request));
        // Destroy before polling completion; detached retirement must not borrow
        // the GUI owner's implementation or emit a later completion to it.
    }
    QTest::qWait(100);
    CHECK_FALSE(delivered);
    QFile file(root.filePath(QStringLiteral("catalog.json")));
    REQUIRE(file.open(QIODevice::ReadOnly));
    CHECK(file.readAll() == catalog);
}

TEST_CASE("Browser imports acknowledge publication and refresh the selected stable ID", "[editor][content][widget]")
{
    QTemporaryDir root, exported;
    ContentWorkspace workspace;
    workspace.SetProject(root.path(), 9);
    CHECK_FALSE(workspace.Importing());
    Wait(workspace);
    const QString file = WriteExportedWav(exported, 500);
    REQUIRE(workspace.Import(file, QStringLiteral("source/hit")));
    CHECK(workspace.Importing());
    CHECK_FALSE(workspace.Import(file, QStringLiteral("source/other")));
    Wait(workspace);
    CHECK(workspace.SelectedId() == QStringLiteral("source/hit"));
    QTableView* table = workspace.findChild<QTableView*>(QStringLiteral("contentTable"));
    REQUIRE(table != nullptr);
    CHECK(table->model()->rowCount() == 1);
    const QString path = table->model()->index(0, static_cast<int>(ContentColumn::Path)).data().toString();
    (void)WriteExportedWav(exported, 700);
    REQUIRE(workspace.Import(file, QStringLiteral("source/hit")));
    Wait(workspace);
    CHECK(workspace.SelectedId() == QStringLiteral("source/hit"));
    CHECK(table->model()->index(0, static_cast<int>(ContentColumn::Path)).data().toString() != path);
    workspace.Shutdown();
    CHECK(workspace.Finished());
}

TEST_CASE("Content projection records a 100000 row search and selection baseline", "[editor][content][scale]")
{
    constexpr int ROWS = 100000;
    QVector<ContentRow> rows;
    rows.reserve(ROWS);
    for (int row = 0; row < ROWS; ++row)
    {
        rows.append(MakeRow(QStringLiteral("source/%1").arg(row, 6, 10, QLatin1Char('0')),
                            QStringLiteral("sources/%1.wav").arg(row),
                            ContentType::AudioSource));
    }
    ContentCatalogModel model;
    ContentFilterProxyModel proxy;
    proxy.SetCatalogModel(&model);
    QElapsedTimer timer;
    timer.start();
    model.SetRows(std::move(rows));
    const auto populate = timer.nsecsElapsed();
    QVector<int64> samples;
    for (int query = 0; query < 20; ++query)
    {
        timer.restart();
        proxy.SetSearchText(QStringLiteral("%1").arg(query, 3, 10, QLatin1Char('0')));
        REQUIRE(proxy.rowCount() > 0);
        samples.append(timer.nsecsElapsed());
    }
    std::sort(samples.begin(), samples.end());
    timer.restart();
    REQUIRE(model.FindId(QStringLiteral("source/099999")).isValid());
    const auto selection = timer.nsecsElapsed();
    INFO("Synthetic view dataset: " << ROWS << " rows, 20 fixed-string queries; catalog admission remains 4096.");
    INFO("Host: " << QSysInfo::machineHostName().toStdString() << " / " << QSysInfo::prettyProductName().toStdString()
                  << " / " << QSysInfo::currentCpuArchitecture().toStdString() << "; Qt " << qVersion());
    INFO("Nanoseconds: populate=" << populate << ", filter p50=" << samples[10] << ", p95=" << samples[19]
                                  << ", ID lookup=" << selection);
    CHECK(model.rowCount() == ROWS);
    CHECK(model.columnCount() == CONTENT_COLUMN_COUNT);
}

TEST_CASE("Mesh catalog entries retain identity during audio import and never activate audio",
          "[editor][content][mesh]")
{
    QTemporaryDir root, exported;
    content::Catalog catalog;
    content::Resource mesh;
    mesh.Type = content::Kind::Mesh;
    REQUIRE(mesh.Id.Set("mesh/quad"));
    REQUIRE(mesh.Path.Set("meshes/quad"));
    REQUIRE(catalog.Put(mesh) == content::Status::Ok);
    content::Bytes bytes;
    REQUIRE(catalog.Write(bytes) == content::Status::Ok);
    Write(root.filePath(QStringLiteral("catalog.json")),
          QByteArray(bytes.String().data(), static_cast<qsizetype>(bytes.String().size())));
    const QString file = WriteExportedWav(exported, 500);
    ContentImportGate gate;
    REQUIRE(ImportAudioSource({ .Root = root.path(), .File = file, .Id = QStringLiteral("source/hit") }, gate).Status ==
            content::Status::Ok);
    const auto saved = ReadCatalog(root.path());
    REQUIRE(saved.Find("mesh/quad") != nullptr);
    CHECK(saved.Find("mesh/quad")->Type == content::Kind::Mesh);
    CHECK(saved.Find("mesh/quad")->Path.View() == "meshes/quad");
    ContentImportGate conflict;
    CHECK(ImportAudioSource(
              {
                  .Root = root.path(),
                  .File = file,
                  .Id = QStringLiteral("mesh/quad"),
              },
              conflict)
              .Status == content::Status::Conflict);

    ContentWorkspace workspace;
    QSignalSpy opened(&workspace, &ContentWorkspace::OpenAudio);
    workspace.SetProject(root.path(), 1);
    Wait(workspace);
    QTableView* table = workspace.findChild<QTableView*>(QStringLiteral("contentTable"));
    REQUIRE(table != nullptr);
    QModelIndex selected;
    for (int row = 0; row < table->model()->rowCount(); ++row)
    {
        const auto index = table->model()->index(row, 0);
        if (index.data(Qt::UserRole).toString() == QStringLiteral("mesh/quad"))
        {
            selected = index;
        }
    }
    REQUIRE(selected.isValid());
    CHECK(table->model()->index(selected.row(), 1).data().toString() == QStringLiteral("Mesh"));
    table->setCurrentIndex(selected);
    Q_EMIT table->activated(selected);
    CHECK(opened.count() == 0);
    CHECK(workspace.findChild<QLabel*>(QStringLiteral("contentStatus"))->text() ==
          QStringLiteral("Mesh editing is not available yet."));
    CHECK_FALSE(workspace.findChild<QPushButton*>(QStringLiteral("contentReimport"))->isEnabled());
    workspace.Shutdown();
}

TEST_CASE("Content keeps a selected group by identity through search sorting and refresh",
          "[editor][content][selection]")
{
    QTemporaryDir root;
    QTemporaryDir exported;
    const QString file = WriteExportedWav(exported, 500);
    for (const QString& id : {QStringLiteral("source/first"), QStringLiteral("source/second")})
    {
        ContentImportGate gate;
        REQUIRE(ImportAudioSource({ .Root = root.path(), .File = file, .Id = id }, gate).Status == content::Status::Ok);
    }
    ContentWorkspace workspace;
    workspace.SetProject(root.path(), 1);
    Wait(workspace);
    QTableView* table = workspace.findChild<QTableView*>(QStringLiteral("contentTable"));
    QLineEdit* search = workspace.findChild<QLineEdit*>(QStringLiteral("contentSearch"));
    REQUIRE(table != nullptr);
    REQUIRE(search != nullptr);
    table->setCurrentIndex(table->model()->index(0, 0));
    table->selectAll();
    CHECK(table->selectionModel()->selectedRows().size() == 2);
    search->setText(QStringLiteral("first"));
    CHECK(table->selectionModel()->selectedRows().size() == 1);
    search->clear();
    CHECK(table->selectionModel()->selectedRows().size() == 2);
    table->sortByColumn(0, Qt::DescendingOrder);
    workspace.Refresh();
    Wait(workspace);
    CHECK(table->selectionModel()->selectedRows().size() == 2);
    CHECK(workspace.SelectedId() == QStringLiteral("source/first"));
}

namespace
{
/// Allowed per-channel difference after filtering.
constexpr int COLOUR_TOLERANCE = 8;

bool IsNear(QRgb actual, QRgb expected)
{
    return std::abs(qRed(actual) - qRed(expected)) <= COLOUR_TOLERANCE &&
           std::abs(qGreen(actual) - qGreen(expected)) <= COLOUR_TOLERANCE &&
           std::abs(qBlue(actual) - qBlue(expected)) <= COLOUR_TOLERANCE;
}
void WaitForThumbnails(ContentThumbnailCache& inoutCache)
{
    for (uint32 attempt = 0; inoutCache.IsIdle() == false && attempt < 1000; ++attempt)
    {
        QTest::qWait(10);
    }
    REQUIRE(inoutCache.IsIdle() == true);
}
QStringList GetVisibleIds(const QTableView& table)
{
    QStringList ids;
    for (int row = 0; row < table.model()->rowCount(); ++row)
    {
        ids.append(table.model()->index(row, 0).data(Qt::UserRole).toString());
    }
    return ids;
}
} // namespace

TEST_CASE("Content search matches every term against name, type and path, and chips narrow by type",
          "[editor][content][filter]")
{
    const QVector<ContentRow> rows = {
        MakeRow(QStringLiteral("texture/brick"), QStringLiteral("assets/objects/a.bin"), ContentType::Texture),
        MakeRow(QStringLiteral("material/brick"),
                QStringLiteral("assets/objects/b.bin"),
                ContentType::Material,
                QStringLiteral("b"),
                QStringLiteral("Red brick wall")),
        MakeRow(QStringLiteral("material/gold"), QStringLiteral("assets/objects/c.bin"), ContentType::Material),
        MakeRow(QStringLiteral("mesh/wall"), QStringLiteral("assets/objects/d.bin"), ContentType::Mesh),
        MakeRow(QStringLiteral("source/hit"), QStringLiteral("sources/hit.wav"), ContentType::AudioSource),
        MakeRow(QStringLiteral("music/theme"), QStringLiteral("music.json"), ContentType::Music),
        MakeRow(QStringLiteral("license/cc0"), QStringLiteral("assets/objects/e.bin"), ContentType::License),
    };
    CHECK(SplitContentSearch(QStringLiteral("  Brick   WALL ")) ==
          QStringList{QStringLiteral("Brick"), QStringLiteral("WALL")});
    CHECK(SplitContentSearch(QStringLiteral("   ")).isEmpty() == true);
    // Every term must match somewhere: the label, the ID, the type name or the path.
    CHECK(DoesContentRowMatch(rows[1], SplitContentSearch(QStringLiteral("red wall")), 0) == true);
    CHECK(DoesContentRowMatch(rows[0], SplitContentSearch(QStringLiteral("red wall")), 0) == false);
    CHECK(DoesContentRowMatch(rows[4], SplitContentSearch(QStringLiteral(".wav")), 0) == true);
    CHECK(DoesContentRowMatch(rows[2], SplitContentSearch(QStringLiteral("MATERIAL gold")), 0) == true);
    // The British-English type name reads "Licence" while the catalog kind is "license"; both find it.
    CHECK(DoesContentRowMatch(rows[6], SplitContentSearch(QStringLiteral("licence")), 0) == true);
    CHECK(DoesContentRowMatch(rows[6], SplitContentSearch(QStringLiteral("license")), 0) == true);
    const ContentCategoryMask materials = GetContentCategoryBit(ContentCategory::Materials);
    CHECK(DoesContentRowMatch(rows[0], {}, materials) == false);
    CHECK(DoesContentRowMatch(rows[1], {}, materials) == true);

    ContentCatalogModel model;
    model.SetRows(rows);
    ContentFilterProxyModel proxy;
    proxy.SetCatalogModel(&model);
    CHECK(proxy.rowCount() == rows.size());
    proxy.SetSearchText(QStringLiteral("brick"));
    CHECK(proxy.rowCount() == 2);
    proxy.SetCategoryMask(materials);
    REQUIRE(proxy.rowCount() == 1);
    CHECK(proxy.index(0, 0).data(Qt::UserRole).toString() == QStringLiteral("material/brick"));
    // Chip counts follow the search but ignore the chips themselves, so another chip shows what it would add.
    QVector<int> counts = proxy.CountCategories();
    REQUIRE(counts.size() == CONTENT_CATEGORY_COUNT);
    CHECK(counts[static_cast<int>(ContentCategory::Textures)] == 1);
    CHECK(counts[static_cast<int>(ContentCategory::Materials)] == 1);
    CHECK(counts[static_cast<int>(ContentCategory::Meshes)] == 0);
    proxy.SetSearchText({});
    proxy.SetCategoryMask(GetContentCategoryBit(ContentCategory::Audio) |
                          GetContentCategoryBit(ContentCategory::Other));
    CHECK(proxy.rowCount() == 3);
    counts = proxy.CountCategories();
    CHECK(counts[static_cast<int>(ContentCategory::Audio)] == 2);
    CHECK(counts[static_cast<int>(ContentCategory::Materials)] == 2);
    // New rows enter the filtered view as soon as the catalog lists them.
    QVector<ContentRow> grown = rows;
    grown.append(MakeRow(QStringLiteral("sound/step"), QStringLiteral("step.json"), ContentType::Sound));
    model.SetRows(grown);
    CHECK(proxy.rowCount() == 4);
    // A refreshed catalog can change only a binding while the exact-ID query is active.
    proxy.SetCategoryMask(materials);
    proxy.SetSearchText(QStringLiteral("uses:texture/brick"));
    CHECK(proxy.rowCount() == 0);
    grown[1].Dependencies = {QStringLiteral("texture/brick")};
    model.SetRows(grown);
    REQUIRE(proxy.rowCount() == 1);
    CHECK(proxy.index(0, 0).data(Qt::UserRole).toString() == QStringLiteral("material/brick"));
    grown[1].Dependencies.clear();
    model.SetRows(grown);
    CHECK(proxy.rowCount() == 0);
}

TEST_CASE("Texture thumbnails balance both phases of one-texel stripes", "[editor][content][thumbnail]")
{
    // Thanks to Eduardo S. L. Gastal and Manuel M. Oliveira, "Spectral Remapping for Image Downscaling",
    // SIGGRAPH 2017, Figure 1, for the repeating-pattern control. Check a bounded average here.
    // https://www.inf.ufrgs.br/~eslgastal/SpectralRemapping/
    QTemporaryDir root;
    const QString path = root.filePath(QStringLiteral("stripes.bin"));
    constexpr uint32 SIDE = CONTENT_THUMBNAIL_SIZE * 4;
    QImage expected(CONTENT_THUMBNAIL_SIZE, CONTENT_THUMBNAIL_SIZE, QImage::Format_ARGB32_Premultiplied);
    expected.fill(qRgb(128, 0, 128)); // The full footprint contains equal counts of red and blue.
    for (const bool isHorizontal : {true, false})
    {
        for (const uint32 phase : {0U, 1U})
        {
            CAPTURE(isHorizontal, phase);
            QVector<uint32> texels;
            for (uint32 y = 0; y < SIDE; ++y)
            {
                for (uint32 x = 0; x < SIDE; ++x)
                {
                    const uint32 position = isHorizontal == true ? y : x;
                    texels.append((position + phase) % 2 == 0 ? OPAQUE_RED : OPAQUE_BLUE);
                }
            }
            WriteTexture(path, SIDE, SIDE, texels);
            QImage image;
            QString failure;
            REQUIRE(TryMakeTextureThumbnail(path, CONTENT_THUMBNAIL_SIZE, image, failure) == true);
            CHECK(image == expected);
        }
    }
}

TEST_CASE("Texture thumbnails centre the row samples in odd-sized reductions", "[editor][content][thumbnail]")
{
    QTemporaryDir root;
    const QString path = root.filePath(QStringLiteral("ramp.bin"));
    constexpr uint32 HEIGHT = 9;
    QVector<uint32> texels;
    for (uint32 y = 0; y < HEIGHT; ++y)
    {
        texels.append(0xff000000U | (y * 20));
    }
    WriteTexture(path, 1, HEIGHT, texels);
    QImage image;
    QString failure;
    REQUIRE(TryMakeTextureThumbnail(path, 2, image, failure) == true);
    REQUIRE(image.size() == QSize(1, 2));
    CHECK(image.pixel(0, 0) == qRgb(30, 0, 0));  // Mean over rows 0 through 3.
    CHECK(image.pixel(0, 1) == qRgb(120, 0, 0)); // Mean over rows 4 through 8.
}

TEST_CASE("Cooked texture and material thumbnails are drawn from artifact bytes", "[editor][content][thumbnail]")
{
    QTemporaryDir root;
    WriteSceneProject(root.path());
    const QDir directory(root.path());
    constexpr int SIDE = 8;
    QImage image;
    QString failure;
    REQUIRE(TryMakeTextureThumbnail(directory.filePath(QStringLiteral("assets/objects/checker1.bin")),
                                    SIDE,
                                    image,
                                    failure) == true);
    REQUIRE(image.size() == QSize(SIDE, SIDE));
    // A 2 by 2 checker scales to quadrants; texel (0, 0) is red and (1, 0) blue.
    CHECK(IsNear(image.pixel(1, 1), qRgb(255, 0, 0)) == true);
    CHECK(IsNear(image.pixel(SIDE - 2, 1), qRgb(0, 0, 255)) == true);
    CHECK(IsNear(image.pixel(SIDE - 2, SIDE - 2), qRgb(255, 0, 0)) == true);
    // A fully clear texel shows the checkerboard behind it rather than black.
    REQUIRE(TryMakeTextureThumbnail(directory.filePath(QStringLiteral("assets/objects/glass1.bin")),
                                    SIDE,
                                    image,
                                    failure) == true);
    CHECK(qAlpha(image.pixel(0, 0)) == 255);
    CHECK(image.pixel(0, 0) != image.pixel(SIDE - 1, 0));

    const QString truncated = directory.filePath(QStringLiteral("truncated.bin"));
    Write(truncated, QByteArrayLiteral("\x02\x00\x00\x00\x02\x00\x00\x00\x10\x00\x00\x00\xff"));
    CHECK(TryMakeTextureThumbnail(truncated, SIDE, image, failure) == false);
    CHECK(failure.isEmpty() == false);
    const QString huge = directory.filePath(QStringLiteral("huge.bin"));
    WriteTexture(huge, 1U << 20U, 1, {});
    CHECK(TryMakeTextureThumbnail(huge, SIDE, image, failure) == false);
    CHECK(TryMakeTextureThumbnail(directory.filePath(QStringLiteral("missing.bin")), SIDE, image, failure) == false);

    // Materials draw a lit sphere: opaque in the middle, transparent in the corners, textured from the checker.
    constexpr int MATERIAL_SIDE = 32;
    const QHash<QString, QString> textures = {
        {QStringLiteral("texture/checker"), directory.filePath(QStringLiteral("assets/objects/checker1.bin"))}};
    REQUIRE(TryMakeMaterialThumbnail(directory.filePath(QStringLiteral("assets/objects/brick1.bin")),
                                     textures,
                                     MATERIAL_SIDE,
                                     image,
                                     failure) == true);
    REQUIRE(image.size() == QSize(MATERIAL_SIDE, MATERIAL_SIDE));
    CHECK(qAlpha(image.pixel(0, 0)) == 0);
    CHECK(qAlpha(image.pixel(MATERIAL_SIDE / 2, MATERIAL_SIDE / 2)) == 255);
    const QRgb centre = image.pixel(MATERIAL_SIDE / 2, MATERIAL_SIDE / 2);
    CHECK((qRed(centre) > qGreen(centre) || qBlue(centre) > qGreen(centre)) == true);
    // A missing texture falls back to the untextured albedo instead of failing the thumbnail.
    REQUIRE(TryMakeMaterialThumbnail(directory.filePath(QStringLiteral("assets/objects/brick1.bin")),
                                     {},
                                     MATERIAL_SIDE,
                                     image,
                                     failure) == true);
    const QString broken = directory.filePath(QStringLiteral("broken.bin"));
    Write(broken, QByteArrayLiteral("{not json"));
    CHECK(TryMakeMaterialThumbnail(broken, {}, MATERIAL_SIDE, image, failure) == false);
    CHECK(failure.isEmpty() == false);
}

TEST_CASE("The thumbnail cache generates off the UI thread, keys by artifact and records failures",
          "[editor][content][thumbnail]")
{
    QTemporaryDir root;
    WriteSceneProject(root.path());
    const QDir directory(root.path());
    ContentThumbnailCache cache;
    QStringList ready;
    QObject::connect(&cache, &ContentThumbnailCache::ThumbnailReady, &cache, [&ready](const QString& id) {
        ready.append(id);
    });
    ContentThumbnailRequest request;
    request.Id = QStringLiteral("texture/checker");
    request.Key = QStringLiteral("checker1");
    request.Type = ContentType::Texture;
    request.Path = directory.filePath(QStringLiteral("assets/objects/checker1.bin"));
    cache.Request(request);
    // Request returns before anything is drawn; the result arrives through the event loop.
    CHECK(cache.Find(request.Id, request.Key).isNull() == true);
    CHECK(cache.IsIdle() == false);
    WaitForThumbnails(cache);
    CHECK(ready == QStringList{request.Id});
    CHECK(cache.Find(request.Id, request.Key).isNull() == false);
    CHECK(cache.GetGeneratedCount() == 1);
    // Asking again for the same artifact is free.
    cache.Request(request);
    cache.Request(request);
    WaitForThumbnails(cache);
    CHECK(cache.GetGeneratedCount() == 1);
    // A recook changes the key: the stale thumbnail is not returned and the new artifact is drawn.
    WriteTexture(directory.filePath(QStringLiteral("assets/objects/checker2.bin")), 1, 1, {OPAQUE_BLUE});
    CHECK(cache.Find(request.Id, QStringLiteral("checker2")).isNull() == true);
    request.Key = QStringLiteral("checker2");
    request.Path = directory.filePath(QStringLiteral("assets/objects/checker2.bin"));
    cache.Request(request);
    WaitForThumbnails(cache);
    CHECK(cache.GetGeneratedCount() == 2);
    const QImage recooked = cache.Find(request.Id, request.Key).toImage();
    REQUIRE(recooked.isNull() == false);
    CHECK(IsNear(recooked.pixel(recooked.width() / 2, recooked.height() / 2), qRgb(0, 0, 255)) == true);
    cache.Invalidate(request.Id);
    CHECK(cache.Find(request.Id, request.Key).isNull() == true);
    cache.Request(request);
    WaitForThumbnails(cache);
    CHECK(cache.GetGeneratedCount() == 3);
    // A failure is remembered for that key, so a broken artifact is not decoded on every paint.
    ContentThumbnailRequest broken = request;
    broken.Id = QStringLiteral("texture/broken");
    broken.Key = QStringLiteral("broken1");
    broken.Path = directory.filePath(QStringLiteral("assets/objects/missing.bin"));
    cache.Request(broken);
    WaitForThumbnails(cache);
    CHECK(cache.HasFailed(broken.Id, broken.Key) == true);
    CHECK(cache.Find(broken.Id, broken.Key).isNull() == true);
    cache.Request(broken);
    WaitForThumbnails(cache);
    CHECK(cache.GetGeneratedCount() == 4);
    // The queue is bounded; requests beyond the limit drop the oldest waiting ones.
    for (int index = 0; index < CONTENT_THUMBNAIL_QUEUE_LIMIT * 2; ++index)
    {
        ContentThumbnailRequest flood = request;
        flood.Id = QStringLiteral("texture/flood%1").arg(index);
        cache.Request(flood);
    }
    CHECK(cache.GetQueuedCount() <= CONTENT_THUMBNAIL_QUEUE_LIMIT);
    cache.Clear();
    CHECK(cache.GetQueuedCount() == 0);
    WaitForThumbnails(cache);
    CHECK(cache.GetCachedCount() == 0);
}

TEST_CASE("A long content list asks only for the thumbnails it paints", "[editor][content][thumbnail][scale]")
{
    QTemporaryDir root;
    WriteSceneProject(root.path());
    constexpr int ROW_COUNT = 5000;
    QVector<ContentRow> rows;
    rows.reserve(ROW_COUNT);
    for (int index = 0; index < ROW_COUNT; ++index)
    {
        rows.append(MakeRow(QStringLiteral("texture/%1").arg(index, 5, 10, QLatin1Char('0')),
                            QStringLiteral("assets/objects/checker1.bin"),
                            ContentType::Texture,
                            QStringLiteral("key%1").arg(index)));
    }
    ContentThumbnailCache cache;
    ContentCatalogModel model;
    model.SetRoot(root.path());
    model.SetThumbnailCache(&cache);
    ContentFilterProxyModel proxy;
    proxy.SetCatalogModel(&model);
    QElapsedTimer timer;
    timer.start();
    model.SetRows(rows);
    QTableView table;
    table.setModel(&proxy);
    table.verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    table.verticalHeader()->setDefaultSectionSize(CONTENT_THUMBNAIL_SIZE);
    table.resize(400, 400);
    table.show();
    QTest::qWait(50);
    const qint64 firstPaint = timer.elapsed();
    WaitForThumbnails(cache);
    const usize visibleGenerated = cache.GetGeneratedCount();
    // About 400 / 32 rows fit; nothing like 5000 thumbnails is drawn.
    CHECK(visibleGenerated > 0);
    CHECK(visibleGenerated < 64);
    table.scrollToBottom();
    QTest::qWait(50);
    WaitForThumbnails(cache);
    CHECK(cache.GetGeneratedCount() < visibleGenerated * 3);
    CHECK(firstPaint < 2000);
}

TEST_CASE("The content browser lists cooked scene assets with thumbnails, chips and live search",
          "[editor][content][widget]")
{
    QTemporaryDir root;
    WriteSceneProject(root.path());
    ContentWorkspace workspace;
    workspace.SetProject(QDir(root.path()).filePath(QStringLiteral("content")), 1, root.path());
    Wait(workspace);
    QTableView* table = workspace.findChild<QTableView*>(QStringLiteral("contentTable"));
    QLineEdit* search = workspace.findChild<QLineEdit*>(QStringLiteral("contentSearch"));
    QToolButton* textures = workspace.findChild<QToolButton*>(QStringLiteral("contentFilterTextures"));
    QToolButton* materials = workspace.findChild<QToolButton*>(QStringLiteral("contentFilterMaterials"));
    QToolButton* audio = workspace.findChild<QToolButton*>(QStringLiteral("contentFilterAudio"));
    QLabel* noMatches = workspace.findChild<QLabel*>(QStringLiteral("contentNoMatches"));
    REQUIRE(table != nullptr);
    REQUIRE(search != nullptr);
    REQUIRE(textures != nullptr);
    REQUIRE(materials != nullptr);
    REQUIRE(audio != nullptr);
    REQUIRE(noMatches != nullptr);
    CHECK(table->model()->rowCount() == 7);
    CHECK(textures->text() == QStringLiteral("Textures 2"));
    CHECK(materials->text() == QStringLiteral("Materials 2"));
    CHECK(audio->isEnabled() == false);
    // The material row shows its source name and its type.
    const QStringList ids = GetVisibleIds(*table);
    const int brick = static_cast<int>(ids.indexOf(QStringLiteral("material/brick")));
    REQUIRE(brick >= 0);
    CHECK(table->model()->index(brick, 0).data().toString() == QStringLiteral("Brick wall"));
    CHECK(table->model()->index(brick, static_cast<int>(ContentColumn::Type)).data().toString() ==
          QStringLiteral("Material"));

    // Only direct users appear. The scene uses brick, which in turn uses checker.
    QPushButton* findUsers = workspace.findChild<QPushButton*>(QStringLiteral("contentFindUsers"));
    REQUIRE(findUsers != nullptr);
    textures->click();
    const int checker = static_cast<int>(GetVisibleIds(*table).indexOf(QStringLiteral("texture/checker")));
    REQUIRE(checker >= 0);
    table->setCurrentIndex(table->model()->index(checker, 0));
    REQUIRE(findUsers->isEnabled() == true);
    findUsers->click();
    CHECK(textures->isChecked() == false);
    CHECK(search->text() == QStringLiteral("uses:texture/checker"));
    CHECK(GetVisibleIds(*table) == QStringList{QStringLiteral("material/brick")});
    search->setText(QStringLiteral("uses:texture/checker WALL"));
    CHECK(GetVisibleIds(*table) == QStringList{QStringLiteral("material/brick")});
    materials->click();
    search->setText(QStringLiteral("uses:material/brick"));
    CHECK(table->model()->rowCount() == 0);
    materials->click();
    CHECK(GetVisibleIds(*table) == QStringList{QStringLiteral("scene/main")});
    for (const QString& query :
         {QStringLiteral("uses:texture/check"), QStringLiteral("uses:Texture/checker"), QStringLiteral("uses:")})
    {
        search->setText(query);
        CHECK(table->model()->rowCount() == 0);
    }
    search->clear();

    workspace.resize(800, 600);
    workspace.show();
    QTest::qWait(50);
    WaitForThumbnails(workspace.GetThumbnails());
    QTest::qWait(10);
    CHECK(workspace.GetThumbnails().Find(QStringLiteral("texture/checker"), QStringLiteral("checker1")).isNull() ==
          false);
    CHECK(workspace.GetThumbnails().Find(QStringLiteral("material/brick"), QStringLiteral("brick1")).isNull() == false);
    // Meshes have no cheap thumbnail and are never decoded.
    CHECK(workspace.GetThumbnails().HasFailed(QStringLiteral("mesh/quad"), QStringLiteral("quad1")) == false);

    textures->click();
    CHECK(table->model()->rowCount() == 2);
    materials->click();
    CHECK(table->model()->rowCount() == 4);
    search->setText(QStringLiteral("brick"));
    REQUIRE(table->model()->rowCount() == 1);
    CHECK(table->model()->index(0, 0).data(Qt::UserRole).toString() == QStringLiteral("material/brick"));
    search->setText(QStringLiteral("nothing like this"));
    CHECK(table->model()->rowCount() == 0);
    CHECK(noMatches->isVisibleTo(&workspace) == true);
    CHECK(noMatches->text().contains(QStringLiteral("7 assets")) == true);
    // One action undoes the search and both chips, and hides itself with the message.
    QPushButton* showAll = workspace.findChild<QPushButton*>(QStringLiteral("contentShowAll"));
    REQUIRE(showAll != nullptr);
    REQUIRE(showAll->isVisible() == true);
    showAll->click();
    CHECK(search->text().isEmpty() == true);
    CHECK(textures->isChecked() == false);
    CHECK(materials->isChecked() == false);
    CHECK(table->model()->rowCount() == 7);
    CHECK(noMatches->isVisibleTo(&workspace) == false);
    CHECK(showAll->isVisible() == false);

    // Recooking the texture publishes a new key; the browser refreshes and the old thumbnail is not shown.
    WriteSceneProject(root.path(), QStringLiteral("checker2"));
    workspace.Refresh();
    Wait(workspace);
    QTest::qWait(50);
    WaitForThumbnails(workspace.GetThumbnails());
    CHECK(workspace.GetThumbnails().Find(QStringLiteral("texture/checker"), QStringLiteral("checker2")).isNull() ==
          false);
    workspace.Shutdown();
    CHECK(workspace.Finished());
}

TEST_CASE("Import progress advances through every stage and finishes at one", "[editor][content][progress]")
{
    double previous = -1.0;
    for (int stage = 0; stage < static_cast<int>(CONTENT_IMPORT_STAGE_COUNT); ++stage)
    {
        for (uint32 completed = 0; completed <= 2; ++completed)
        {
            const double fraction = GetContentImportFraction(
                { .Stage = static_cast<ContentImportStage>(stage), .CompletedSteps = completed, .TotalSteps = 2 });
            CHECK(fraction >= previous);
            CHECK(fraction >= 0.0);
            CHECK(fraction <= 1.0);
            previous = fraction;
        }
    }
    CHECK(previous == 1.0);
    // Overreported steps never pass the stage's end.
    CHECK(GetContentImportFraction({ .Stage = ContentImportStage::Reading, .CompletedSteps = 9, .TotalSteps = 2 }) <
          GetContentImportFraction({ .Stage = ContentImportStage::Validating, .CompletedSteps = 0, .TotalSteps = 1 }) +
              1e-9);

    QTemporaryDir root;
    QTemporaryDir exported;
    ContentImportGate gate;
    CHECK(gate.GetProgress().Stage == ContentImportStage::Waiting);
    REQUIRE(ImportAudioSource(
                { .Root = root.path(), .File = WriteExportedWav(exported, 500), .Id = QStringLiteral("source/hit") },
                gate)
                .Status == content::Status::Ok);
    CHECK(gate.GetProgress().Stage == ContentImportStage::Publishing);
    CHECK(GetContentImportFraction(gate.GetProgress()) == 1.0);
}

TEST_CASE("Queued imports show overall progress, keep failures readable and retry them",
          "[editor][content][widget][progress]")
{
    QTemporaryDir root;
    QTemporaryDir exported;
    ContentWorkspace workspace;
    workspace.SetProject(root.path(), 3);
    Wait(workspace);
    const QString good = WriteExportedWav(exported, 500);
    const QString bad = WriteBrokenWav(exported);
    QWidget* progress = workspace.findChild<QWidget*>(QStringLiteral("contentProgress"));
    QLabel* progressLabel = workspace.findChild<QLabel*>(QStringLiteral("contentProgressLabel"));
    QProgressBar* progressBar = workspace.findChild<QProgressBar*>(QStringLiteral("contentProgressBar"));
    QPushButton* retry = workspace.findChild<QPushButton*>(QStringLiteral("contentRetry"));
    QTableView* table = workspace.findChild<QTableView*>(QStringLiteral("contentTable"));
    REQUIRE(progress != nullptr);
    REQUIRE(progressLabel != nullptr);
    REQUIRE(progressBar != nullptr);
    REQUIRE(retry != nullptr);
    REQUIRE(table != nullptr);

    REQUIRE(workspace.QueueImport(good, QStringLiteral("source/good")) == true);
    REQUIRE(workspace.QueueImport(bad, QStringLiteral("source/bad")) == true);
    // The same ID cannot wait twice.
    CHECK(workspace.QueueImport(bad, QStringLiteral("source/bad")) == false);
    CHECK(workspace.Importing() == true);
    CHECK(progress->isVisibleTo(&workspace) == true);
    CHECK(progressLabel->text().contains(QStringLiteral("of 2")) == true);
    // Both rows appear at once, the waiting one marked as queued.
    CHECK(table->model()->rowCount() == 2);
    Wait(workspace);
    CHECK(progress->isVisibleTo(&workspace) == false);

    const QStringList ids = GetVisibleIds(*table);
    const int badRow = static_cast<int>(ids.indexOf(QStringLiteral("source/bad")));
    const int goodRow = static_cast<int>(ids.indexOf(QStringLiteral("source/good")));
    REQUIRE(badRow >= 0);
    REQUIRE(goodRow >= 0);
    const QString status = table->model()->index(badRow, static_cast<int>(ContentColumn::Status)).data().toString();
    CHECK(status.startsWith(QStringLiteral("Failed")) == true);
    CHECK(status.size() > QStringLiteral("Failed: ").size());
    CHECK(table->model()->index(badRow, 0).data(CONTENT_FAILED_ROLE).toBool() == true);
    CHECK(table->model()->index(goodRow, 0).data(CONTENT_FAILED_ROLE).toBool() == false);
    StateView* problem = workspace.findChild<StateView*>(QStringLiteral("contentProblem"));
    REQUIRE(problem != nullptr);
    CHECK(problem->isVisibleTo(&workspace) == true);
    CHECK(problem->GetContent().Message.contains(QStringLiteral("source/bad")) == true);
    CHECK(problem->GetContent().Cause.isEmpty() == false);
    CHECK(problem->GetContent().ActionLabel == QStringLiteral("Retry import"));

    // Fix the file and retry from the failed row: the same file and ID import again.
    table->setCurrentIndex(table->model()->index(badRow, 0));
    REQUIRE(workspace.SelectedId() == QStringLiteral("source/bad"));
    CHECK(retry->isEnabled() == true);
    WriteFixtureWav(bad, 300);
    retry->click();
    CHECK(workspace.Importing() == true);
    Wait(workspace);
    CHECK(problem->isVisibleTo(&workspace) == false);
    CHECK(table->model()->rowCount() == 2);
    for (int row = 0; row < table->model()->rowCount(); ++row)
    {
        CHECK(table->model()->index(row, 0).data(CONTENT_FAILED_ROLE).toBool() == false);
    }
    CHECK(workspace.RetryImport(QStringLiteral("source/bad")) == false);
    workspace.Shutdown();
    CHECK(workspace.Finished());
}

TEST_CASE("A failed import stays marked in a dock too narrow for the Status column",
          "[editor][content][widget][layout]")
{
    constexpr int32 NARROW_WIDTH = 220;
    // Name and Type fit here; Status does not.
    constexpr int32 TYPE_ONLY_WIDTH = 340;
    constexpr int32 WIDE_WIDTH = 900;
    constexpr int32 DOCK_HEIGHT = 560;
    QTemporaryDir root;
    QTemporaryDir exported;
    ContentWorkspace workspace;
    workspace.SetProject(root.path(), 1);
    Wait(workspace);
    REQUIRE(workspace.QueueImport(WriteExportedWav(exported, 500), QStringLiteral("source/good")) == true);
    REQUIRE(workspace.QueueImport(WriteBrokenWav(exported), QStringLiteral("source/bad")) == true);
    Wait(workspace);
    QTableView* table = workspace.findChild<QTableView*>(QStringLiteral("contentTable"));
    REQUIRE(table != nullptr);
    const QStringList ids = GetVisibleIds(*table);
    const int32 badRow = static_cast<int32>(ids.indexOf(QStringLiteral("source/bad")));
    const int32 goodRow = static_cast<int32>(ids.indexOf(QStringLiteral("source/good")));
    REQUIRE(badRow >= 0);
    REQUIRE(goodRow >= 0);

    // Paint each Name cell as the view does, over the same background and without its text or selection.
    const auto paintIcon = [table](int32 row) {
        const QModelIndex index = table->model()->index(row, static_cast<int>(ContentColumn::Name));
        QImage image(CONTENT_THUMBNAIL_SIZE, CONTENT_THUMBNAIL_SIZE, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QStyleOptionViewItem option;
        option.initFrom(table);
        option.widget = table;
        option.state = QStyle::State_Enabled;
        option.rect = image.rect();
        option.decorationSize = table->iconSize();
        option.showDecorationSelected = false;
        QPainter painter(&image);
        table->itemDelegateForIndex(index)->paint(&painter, option, index);
        return image;
    };
    const QString captures = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    for (const int32 width : {NARROW_WIDTH, TYPE_ONLY_WIDTH, WIDE_WIDTH})
    {
        CAPTURE(width);
        workspace.resize(width, DOCK_HEIGHT);
        workspace.show();
        QApplication::processEvents();
        if (captures.isEmpty() == false)
        {
            REQUIRE(workspace.grab().save(captures + QStringLiteral("-content-failed-%1.png").arg(width)) == true);
        }
        const bool isStatusHidden = table->isColumnHidden(static_cast<int>(ContentColumn::Status));
        CHECK(isStatusHidden == (width != WIDE_WIDTH));
        // Both rows are audio sources, so their icons differ only by the failure mark. A wide dock marks Status.
        CHECK((paintIcon(badRow) != paintIcon(goodRow)) == isStatusHidden);
    }
    workspace.DismissFailure(QStringLiteral("source/bad"));
    workspace.Shutdown();
    // Showing the table can start a refresh; shutting down cancels it, and a slow build is still finishing.
    Wait(workspace);
    CHECK(workspace.Finished());
}

TEST_CASE("Content filters and actions fit a narrow dock without clipping a label", "[editor][content][widget][layout]")
{
    // The narrowest a side dock gets, and a width that holds every chip.
    constexpr int32 NARROW_DOCK_WIDTH = 220;
    constexpr int32 WIDE_DOCK_WIDTH = 900;
    // Room for two actions side by side, not for all of them in one row.
    constexpr int32 GRID_DOCK_WIDTH = 340;
    constexpr int32 DOCK_HEIGHT = 600;
    // A project with content, so the chips have counts and stay enabled.
    QTemporaryDir root;
    WriteSceneProject(root.path());
    ContentWorkspace workspace;
    workspace.SetProject(QDir(root.path()).filePath(QStringLiteral("content")), 1, root.path());
    Wait(workspace);
    workspace.resize(NARROW_DOCK_WIDTH, DOCK_HEIGHT);
    workspace.show();
    QApplication::processEvents();
    ChipStrip* strip = workspace.findChild<ChipStrip*>(QStringLiteral("contentFilters"));
    REQUIRE(strip != nullptr);
    CHECK(workspace.minimumSizeHint().width() <= NARROW_DOCK_WIDTH);

    const auto checkWhole = [](const QWidget& widget, const QWidget& container) {
        CAPTURE(widget.objectName().toStdString(), widget.width(), widget.sizeHint().width());
        // Laid out at its full size hint, so its label is never shortened, and inside its container.
        CHECK(widget.width() >= widget.sizeHint().width());
        const QRect area = QRect(widget.mapTo(&container, QPoint(0, 0)), widget.size());
        CHECK(area.left() >= 0);
        CHECK(area.right() < container.width());
    };
    QList<QToolButton*> chips;
    for (QToolButton* button : strip->findChildren<QToolButton*>(Qt::FindDirectChildrenOnly))
    {
        if (button != &strip->GetOverflowButton())
        {
            chips.append(button);
        }
    }
    REQUIRE(chips.size() == static_cast<qsizetype>(CONTENT_CATEGORY_COUNT));
    // Chips that do not fit move into More; the shown ones stay whole.
    CHECK(strip->GetOverflowCount() > 0);
    CHECK(strip->GetOverflowButton().isVisible() == true);
    checkWhole(strip->GetOverflowButton(), workspace);
    int32 hiddenCount = 0;
    for (QToolButton* chip : chips)
    {
        if (chip->isVisible() == true)
        {
            checkWhole(*chip, workspace);
        }
        else
        {
            ++hiddenCount;
        }
    }
    CHECK(hiddenCount == strip->GetOverflowCount());
    // Footer actions stay on one row. Those that do not fit move into More instead of wrapping
    // and squeezing the list, and a shown action keeps its full label.
    ActionStrip* actions = workspace.findChild<ActionStrip*>(QStringLiteral("contentActions"));
    REQUIRE(actions != nullptr);
    QList<QPushButton*> shownActions;
    for (QPushButton* action : workspace.findChildren<QPushButton*>())
    {
        if (action->parent() == actions && action->isVisible() == true)
        {
            checkWhole(*action, workspace);
            shownActions.append(action);
        }
    }
    REQUIRE(shownActions.isEmpty() == false);
    QSet<int32> rowTops;
    for (const QPushButton* action : std::as_const(shownActions))
    {
        rowTops.insert(action->y());
    }
    CHECK(rowTops.size() == 1);
    CHECK(actions->GetOverflowCount() > 0);
    CHECK(actions->GetOverflowButton().isVisible() == true);
    checkWhole(actions->GetOverflowButton(), workspace);
    QMenu* actionMenu = actions->GetOverflowButton().menu();
    REQUIRE(actionMenu != nullptr);
    Q_EMIT actionMenu->aboutToShow();
    QList<QPushButton*> hiddenActions;
    for (QPushButton* action : workspace.findChildren<QPushButton*>())
    {
        // Retry is withdrawn until an import fails, so it is hidden without going into More.
        if (action->parent() == actions && action->isHidden() == true &&
            action->objectName() != QStringLiteral("contentRetry"))
        {
            hiddenActions.append(action);
        }
    }
    const QList<QAction*> overflowEntries = actionMenu->actions();
    REQUIRE(overflowEntries.size() == hiddenActions.size());
    CHECK(overflowEntries.size() == actions->GetOverflowCount());
    REQUIRE(overflowEntries.isEmpty() == false);
    CHECK(overflowEntries.front()->text() == hiddenActions.front()->text());

    // The More menu offers the hidden chips; choosing one turns that filter on and lights More.
    QMenu* menu = strip->GetOverflowButton().menu();
    REQUIRE(menu != nullptr);
    Q_EMIT menu->aboutToShow();
    const QList<QAction*> entries = menu->actions();
    REQUIRE(entries.size() == static_cast<qsizetype>(hiddenCount));
    // Each entry mirrors a hidden chip in order, enabled exactly when the chip is (an empty category is off).
    QList<QToolButton*> hiddenChips;
    std::copy_if(chips.cbegin(), chips.cend(), std::back_inserter(hiddenChips), [](const QToolButton* chip) {
        return chip->isHidden() == true;
    });
    REQUIRE(hiddenChips.size() == entries.size());
    qsizetype enabledIndex = -1;
    for (qsizetype index = 0; index < entries.size(); ++index)
    {
        CHECK(entries[index]->text() == hiddenChips[index]->text());
        CHECK(entries[index]->isEnabled() == hiddenChips[index]->isEnabled());
        if (enabledIndex < 0 && entries[index]->isEnabled() == true)
        {
            enabledIndex = index;
        }
    }
    REQUIRE(enabledIndex >= 0);
    entries[enabledIndex]->trigger();
    CHECK(hiddenChips[enabledIndex]->isChecked() == true);
    CHECK(strip->GetOverflowButton().isChecked() == true);

    // At a middle width the actions still share one row; overflow holds the rest.
    workspace.resize(GRID_DOCK_WIDTH, DOCK_HEIGHT);
    QApplication::processEvents();
    QSet<int32> midTops;
    int32 shownMid = 0;
    for (QPushButton* action : workspace.findChildren<QPushButton*>())
    {
        if (action->parent() == actions && action->isVisible() == true)
        {
            checkWhole(*action, workspace);
            midTops.insert(action->y());
            ++shownMid;
        }
    }
    CHECK(shownMid > 0);
    CHECK(midTops.size() == 1);

    // With room for every chip, More goes away and the chips show in order.
    workspace.resize(WIDE_DOCK_WIDTH, DOCK_HEIGHT);
    QApplication::processEvents();
    CHECK(strip->GetOverflowCount() == 0);
    CHECK(strip->GetOverflowButton().isVisible() == false);
    for (QToolButton* chip : chips)
    {
        CHECK(chip->isVisible() == true);
    }
    workspace.Shutdown();
}

TEST_CASE("A short Content dock keeps the list above one action row", "[editor][content][widget][layout]")
{
    constexpr int32 NARROW_DOCK_WIDTH = 220;
    // Tall enough for the action row to stay on screen, short enough that a
    // wrapped grid of buttons would have stolen list rows.
    constexpr int32 SHORT_DOCK_HEIGHT = 400;
    constexpr int32 MINIMUM_LIST_ROWS = 5;
    constexpr int32 CLEAR_BUTTON_RESERVE = 28;
    QTemporaryDir root;
    WriteSceneProject(root.path());
    ContentWorkspace workspace;
    workspace.SetProject(QDir(root.path()).filePath(QStringLiteral("content")), 1, root.path());
    Wait(workspace);
    workspace.resize(NARROW_DOCK_WIDTH, SHORT_DOCK_HEIGHT);
    workspace.show();
    QApplication::processEvents();

    QLineEdit* searchOrNull = workspace.findChild<QLineEdit*>(QStringLiteral("contentSearch"));
    REQUIRE(searchOrNull != nullptr);
    CHECK(searchOrNull->placeholderText() == QStringLiteral("Search by name or type"));
    const int32 placeholderWidth = searchOrNull->fontMetrics().horizontalAdvance(searchOrNull->placeholderText());
    CHECK(placeholderWidth + CLEAR_BUTTON_RESERVE <= searchOrNull->width());

    QTableView* tableOrNull = workspace.findChild<QTableView*>(QStringLiteral("contentTable"));
    REQUIRE(tableOrNull != nullptr);
    const int32 rowHeight = tableOrNull->verticalHeader()->defaultSectionSize();
    REQUIRE(rowHeight > 0);
    const int32 visibleRows = tableOrNull->viewport()->height() / rowHeight;
    CHECK(visibleRows >= MINIMUM_LIST_ROWS);

    ActionStrip* actionsOrNull = workspace.findChild<ActionStrip*>(QStringLiteral("contentActions"));
    REQUIRE(actionsOrNull != nullptr);
    CHECK(actionsOrNull->isVisibleTo(&workspace) == true);
    CHECK(actionsOrNull->geometry().bottom() <= workspace.height());
    QSet<int32> rowTops;
    for (QPushButton* action : workspace.findChildren<QPushButton*>())
    {
        if (action->parent() == actionsOrNull && action->isVisible() == true)
        {
            rowTops.insert(action->y());
            CHECK(action->width() >= action->sizeHint().width());
        }
    }
    CHECK(rowTops.size() == 1);
    workspace.Shutdown();
}
TEST_CASE("A stale material binding reads whole in a narrow Content dock", "[editor][content][widget][layout]")
{
    // The narrowest a side dock gets, and a width that holds the sentence on a few lines.
    constexpr int32 NARROW_DOCK_WIDTH = 220;
    constexpr int32 MEDIUM_DOCK_WIDTH = 340;
    constexpr int32 DOCK_HEIGHT = 560;
    QTemporaryDir root;
    WriteSceneProject(root.path());
    // A material with a real resource ID, whose texture was recooked after the material was: its binding is stale.
    const QString catalogPath = QDir(root.path()).filePath(QStringLiteral("assets/catalog.json"));
    QFile catalogFile(catalogPath);
    REQUIRE(catalogFile.open(QIODevice::ReadOnly) == true);
    QByteArray catalogText = catalogFile.readAll();
    catalogFile.close();
    catalogText.replace("material/brick", "material/0b2d8a4c-1f3e-4b7a-9c21-5d6e7f80448a");
    QJsonObject catalog = QJsonDocument::fromJson(catalogText).object();
    QJsonObject resources = catalog.value(QStringLiteral("resources")).toObject();
    const QString materialId = QStringLiteral("material/0b2d8a4c-1f3e-4b7a-9c21-5d6e7f80448a");
    QJsonObject material = resources.value(materialId).toObject();
    QJsonObject bindings = material.value(QStringLiteral("dependency_keys")).toObject();
    bindings.insert(QStringLiteral("texture/checker"), QStringLiteral("checker0"));
    material.insert(QStringLiteral("dependency_keys"), bindings);
    resources.insert(materialId, material);
    catalog.insert(QStringLiteral("resources"), resources);
    Write(catalogPath, QJsonDocument(catalog).toJson());

    ContentWorkspace workspace;
    workspace.SetProject(QDir(root.path()).filePath(QStringLiteral("content")), 1, root.path());
    Wait(workspace);
    StateView* problemOrNull = workspace.findChild<StateView*>(QStringLiteral("contentProblem"));
    QLabel* statusOrNull = workspace.findChild<QLabel*>(QStringLiteral("contentStatus"));
    REQUIRE(problemOrNull != nullptr);
    REQUIRE(statusOrNull != nullptr);
    const QString captures = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    for (const int32 width : {NARROW_DOCK_WIDTH, MEDIUM_DOCK_WIDTH})
    {
        INFO("Dock width " << width);
        workspace.resize(width, DOCK_HEIGHT);
        workspace.show();
        QApplication::processEvents();
        REQUIRE(problemOrNull->isVisibleTo(&workspace) == true);
        // The warning names the material and its stale dependency; the dock shows it whole, wrapped or shortened.
        const LongWordLabel* causeOrNull = problemOrNull->findChild<LongWordLabel*>(QStringLiteral("stateCause"));
        REQUIRE(causeOrNull != nullptr);
        CHECK(causeOrNull->GetFullText().contains(QStringLiteral("stale binding")) == true);
        CHECK(causeOrNull->GetFullText().contains(materialId) == true);
        CHECK(causeOrNull->height() >= causeOrNull->heightForWidth(causeOrNull->width()));
        // The path wraps at its slashes. At the narrowest dock the ID is wider than a line, so its middle is
        // shortened with the whole text in the tooltip; the status line steps aside because it would repeat the
        // cause word for word.
        CHECK(statusOrNull->isVisibleTo(&workspace) == false);
        if (width == NARROW_DOCK_WIDTH)
        {
            CHECK(causeOrNull->IsShortened() == true);
            CHECK(causeOrNull->toolTip().contains(materialId) == true);
        }
        else
        {
            CHECK(causeOrNull->IsShortened() == false);
            CHECK(causeOrNull->text().contains(materialId) == true);
        }
        CHECK(problemOrNull->width() <= width);
        CHECK(workspace.width() == width);
        // The problem keeps the height its wrapped text needs; the list gives way.
        CHECK(problemOrNull->height() >= problemOrNull->heightForWidth(problemOrNull->width()));
        // One stale material keeps its message, and the other catalog rows are not this test's concern.
        QPlainTextEdit* detailsOrNull = problemOrNull->findChild<QPlainTextEdit*>(QStringLiteral("stateDetails"));
        REQUIRE(detailsOrNull != nullptr);
        CHECK(detailsOrNull->toPlainText().contains(materialId) == true);
        if (captures.isEmpty() == false)
        {
            REQUIRE(workspace.grab().save(captures + QStringLiteral("-content-stale-%1.png").arg(width)) == true);
        }
    }
    workspace.Shutdown();
    CHECK(workspace.Finished());
}

namespace
{
/// Add `count` extra cooked materials to the scene project's catalog, so the Content list scrolls vertically.
void AddCatalogMaterials(const QString& root, int32 count)
{
    const QString catalogPath = QDir(root).filePath(QStringLiteral("assets/catalog.json"));
    QFile catalogFile(catalogPath);
    REQUIRE(catalogFile.open(QIODevice::ReadOnly) == true);
    QJsonObject catalog = QJsonDocument::fromJson(catalogFile.readAll()).object();
    catalogFile.close();
    QJsonObject resources = catalog.value(QStringLiteral("resources")).toObject();
    const QJsonObject gold = resources.value(QStringLiteral("material/gold")).toObject();
    for (int32 index = 0; index < count; ++index)
    {
        resources.insert(QStringLiteral("material/extra-%1").arg(index, 2, 10, QLatin1Char('0')), gold);
    }
    catalog.insert(QStringLiteral("resources"), resources);
    Write(catalogPath, QJsonDocument(catalog).toJson());
}
} // namespace
TEST_CASE("Content columns that fit the dock never need a horizontal scrollbar", "[editor][content][layout]")
{
    // Viewport widths in logical pixels: a dock like the Mac window's left panel, a narrow dock, room for Type, room
    // for Type and Status, and a wide dock.
    constexpr int32 PANEL_WIDTH = 110;
    constexpr int32 NARROW_WIDTH = 220;
    constexpr int32 TYPE_WIDTH = 330;
    constexpr int32 STATUS_WIDTH = 450;
    constexpr int32 WIDE_WIDTH = 900;
    for (const int32 width : {PANEL_WIDTH, NARROW_WIDTH, TYPE_WIDTH, STATUS_WIDTH, WIDE_WIDTH})
    {
        CAPTURE(width);
        const ContentColumnFit fit = FitContentColumns(width);
        const int32 shownWidth = fit.NameWidth + (fit.IsStatusShown == true ? fit.StatusWidth : 0) +
                                 (fit.IsTypeShown == true ? fit.TypeWidth : 0) +
                                 (fit.IsPathShown == true ? CONTENT_PATH_COLUMN_MINIMUM_WIDTH : 0);
        CHECK(shownWidth <= width);
        CHECK(fit.NameWidth > 0);
    }
    // A dock narrower than a column shows Name alone, filling the viewport.
    const ContentColumnFit panel = FitContentColumns(PANEL_WIDTH);
    CHECK(panel.NameWidth == PANEL_WIDTH);
    CHECK(panel.IsStatusShown == false);
    CHECK(panel.IsTypeShown == false);
    CHECK(panel.IsPathShown == false);
    // Columns join in display order: Type first, then Status, then the path.
    CHECK(FitContentColumns(NARROW_WIDTH).IsTypeShown == false);
    const ContentColumnFit type = FitContentColumns(TYPE_WIDTH);
    CHECK(type.IsTypeShown == true);
    CHECK(type.IsStatusShown == false);
    CHECK(type.IsPathShown == false);
    const ContentColumnFit status = FitContentColumns(STATUS_WIDTH);
    CHECK(status.IsTypeShown == true);
    CHECK(status.IsStatusShown == true);
    CHECK(status.IsPathShown == false);
    // A column never appears while an earlier one is hidden, at any width.
    for (int32 width = 0; width <= WIDE_WIDTH; ++width)
    {
        const ContentColumnFit fit = FitContentColumns(width);
        CHECK((fit.IsStatusShown == false || fit.IsTypeShown == true) == true);
        CHECK((fit.IsPathShown == false || fit.IsStatusShown == true) == true);
    }
    // A wide dock keeps every column at its usual width.
    const ContentColumnFit wide = FitContentColumns(WIDE_WIDTH);
    CHECK(wide.IsStatusShown == true);
    CHECK(wide.IsTypeShown == true);
    CHECK(wide.IsPathShown == true);
    CHECK(wide.NameWidth == CONTENT_NAME_COLUMN_WIDTH);
}
TEST_CASE("A Content dock shows its last row above a horizontal scrollbar, or none",
          "[editor][content][widget][layout]")
{
    constexpr int32 PANEL_WIDTH = 120;
    constexpr int32 NARROW_WIDTH = 220;
    // Between the narrow dock and 460 px, where Name is joined by Type alone.
    constexpr int32 TYPE_ONLY_WIDTH = 340;
    constexpr int32 MEDIUM_WIDTH = 460;
    constexpr int32 WIDE_WIDTH = 900;
    constexpr int32 DOCK_HEIGHT = 560;
    constexpr int32 EXTRA_MATERIALS = 40;
    QTemporaryDir root;
    WriteSceneProject(root.path());
    AddCatalogMaterials(root.path(), EXTRA_MATERIALS);
    const QString captures = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    for (const int32 width : {PANEL_WIDTH, NARROW_WIDTH, TYPE_ONLY_WIDTH, MEDIUM_WIDTH, WIDE_WIDTH})
    {
        CAPTURE(width);
        ContentWorkspace workspace;
        workspace.SetProject(QDir(root.path()).filePath(QStringLiteral("content")), 1, root.path());
        Wait(workspace);
        workspace.resize(width, DOCK_HEIGHT);
        workspace.show();
        QApplication::processEvents();
        QTableView* tableOrNull = workspace.findChild<QTableView*>(QStringLiteral("contentTable"));
        REQUIRE(tableOrNull != nullptr);
        const int32 rowCount = tableOrNull->model()->rowCount();
        REQUIRE(rowCount > EXTRA_MATERIALS);
        // Scrolled to the end, so the vertical scrollbar is shown beside the list.
        tableOrNull->scrollToBottom();
        QApplication::processEvents();
        if (captures.isEmpty() == false)
        {
            REQUIRE(workspace.grab().save(captures + QStringLiteral("-content-scroll-%1.png").arg(width)) == true);
        }
        CHECK(tableOrNull->verticalScrollBar()->isVisible() == true);
        // Columns that cannot fit stay hidden, so the list never scrolls sideways under its last row.
        CHECK(tableOrNull->horizontalScrollBar()->isVisible() == false);
        CHECK(tableOrNull->horizontalScrollBar()->maximum() == 0);
        int32 shownWidth = 0;
        for (int32 column = 0; column < CONTENT_COLUMN_COUNT; ++column)
        {
            shownWidth += tableOrNull->isColumnHidden(column) == true ? 0 : tableOrNull->columnWidth(column);
        }
        CHECK(shownWidth <= tableOrNull->viewport()->width());
        // The last row lies whole inside the viewport.
        const QRect lastRow = tableOrNull->visualRect(tableOrNull->model()->index(rowCount - 1, 0));
        CHECK(lastRow.isValid() == true);
        CHECK(tableOrNull->viewport()->rect().contains(lastRow) == true);
        // Name is always shown; a dock wide enough also keeps Status, Type and the path.
        const ContentColumnFit fit = FitContentColumns(tableOrNull->viewport()->width());
        CHECK(tableOrNull->isColumnHidden(static_cast<int>(ContentColumn::Name)) == false);
        CHECK(tableOrNull->isColumnHidden(static_cast<int>(ContentColumn::Type)) == (fit.IsTypeShown == false));
        CHECK(tableOrNull->isColumnHidden(static_cast<int>(ContentColumn::Status)) == (fit.IsStatusShown == false));
        CHECK(tableOrNull->isColumnHidden(static_cast<int>(ContentColumn::Path)) == (fit.IsPathShown == false));
        const bool isWide = width == WIDE_WIDTH;
        CHECK(tableOrNull->isColumnHidden(static_cast<int>(ContentColumn::Path)) == (isWide == false));
        // Name alone in the narrow docks; Type joins next, so the medium docks show Type and never Status alone.
        const int32 typeColumn = static_cast<int>(ContentColumn::Type);
        const int32 statusColumn = static_cast<int>(ContentColumn::Status);
        const bool isNarrow = width == PANEL_WIDTH || width == NARROW_WIDTH;
        CHECK(tableOrNull->isColumnHidden(typeColumn) == isNarrow);
        CHECK(tableOrNull->isColumnHidden(statusColumn) == (width != WIDE_WIDTH));
        // Status never shows while Type is hidden.
        CHECK((tableOrNull->isColumnHidden(statusColumn) == true || tableOrNull->isColumnHidden(typeColumn) == false) ==
              true);
        workspace.Shutdown();
    }
}

#if !defined(LUDUS_EDITOR_COOPERATIVE_CONTENT_JOBS) && !defined(Q_OS_WASM)
namespace
{
QString WriteContentProject(const QTemporaryDir& project)
{
    const QString descriptor = project.filePath(QStringLiteral("ludus.project.json"));
    Write(descriptor, QByteArrayLiteral(R"json({"version":1,"name":"Content acceptance","provider":"cmake",
"source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}})json"));
    REQUIRE(QDir(project.path()).mkdir(QStringLiteral("content")) == true);
    return descriptor;
}

void SelectContentResource(ContentWorkspace& inoutWorkspace, const QString& id)
{
    QTableView* tableOrNull = inoutWorkspace.findChild<QTableView*>(QStringLiteral("contentTable"));
    REQUIRE(tableOrNull != nullptr);
    const qsizetype row = GetVisibleIds(*tableOrNull).indexOf(id);
    REQUIRE(row >= 0);
    tableOrNull->setFocus();
    tableOrNull->setCurrentIndex(tableOrNull->model()->index(static_cast<int>(row), 0));
    REQUIRE(inoutWorkspace.SelectedId() == id);
}

QString GetArtifactPath(const QString& root, std::string_view id)
{
    const content::Catalog catalog = ReadCatalog(root);
    const content::Resource* entryOrNull = catalog.Find(id);
    REQUIRE(entryOrNull != nullptr);
    return QDir(root).filePath(QString::fromUtf8(entryOrNull->Path.Data));
}

QByteArray ReadContentFixtureFile(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void ChooseFixtureFile(QPushButton& inoutButton, const QString& path)
{
    // Automate the real file-picker callback on offscreen runners. The native acceptance
    // journey uses the OS dialog and its keyboard navigation.
    const bool hasNonNativeDialogs = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
    const QScopeGuard restoreDialogs(
        [hasNonNativeDialogs]() { QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, hasNonNativeDialogs); });
    constexpr int PICKER_TIMEOUT_MILLISECONDS = 5000;
    bool isDialogFound = false;
    bool hasTimedOut = false;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &inoutButton, [&hasTimedOut]() {
        hasTimedOut = true;
        QFileDialog* dialogOrNull = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        if (dialogOrNull != nullptr)
        {
            dialogOrNull->reject();
        }
    });
    QTimer::singleShot(0, &timeout, [&path, &isDialogFound]() {
        QFileDialog* dialogOrNull = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        if (dialogOrNull != nullptr)
        {
            isDialogFound = true;
            if (path.isEmpty() == true)
            {
                dialogOrNull->reject();
            }
            else
            {
                dialogOrNull->selectFile(path);
                (void)QMetaObject::invokeMethod(dialogOrNull, "accept");
            }
        }
    });
    timeout.start(PICKER_TIMEOUT_MILLISECONDS);
    inoutButton.setFocus();
    QTest::keyClick(&inoutButton, Qt::Key_Space);
    REQUIRE(isDialogFound == true);
    REQUIRE(hasTimedOut == false);
}
} // namespace

TEST_CASE("MainWindow content queue leaves keyboard input in the code document and recovers a failed row",
          "[editor][content][shell][content-lifecycle]")
{
    QTemporaryDir project;
    QTemporaryDir exported;
    QTemporaryDir settings;
    const QString descriptor = WriteContentProject(project);
    const QString script = QDir(QFileInfo(project.path()).canonicalFilePath()).filePath(QStringLiteral("door.luau"));
    Write(script, QByteArrayLiteral("return 1\n"));
    const QString good = WriteExportedWav(exported, 500);
    const QString bad = WriteBrokenWav(exported);
    const QString contentRoot = project.filePath(QStringLiteral("content"));
    const QString adapter = settings.filePath(QStringLiteral("configure.py"));
    const ToolingPaths tooling =
    {
        .PythonPath = QStringLiteral(LUDUS_TEST_PYTHON),
        .AdapterPath = adapter,
        .ToolingRoot = settings.path(),
    };
    EditorController controller(tooling, nullptr, settings.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, settings.filePath(QStringLiteral("workspace.json")));
    window.show();
    controller.OpenProject(descriptor);

    ContentWorkspace* workspaceOrNull = window.findChild<ContentWorkspace*>();
    QDockWidget* dockOrNull = window.findChild<QDockWidget*>(QStringLiteral("contentDock"));
    ProjectExplorer* explorerOrNull = window.findChild<ProjectExplorer*>();
    CodeEditorArea* codeAreaOrNull = window.findChild<CodeEditorArea*>();
    StatusActivityBar* barOrNull = window.findChild<StatusActivityBar*>();
    REQUIRE(workspaceOrNull != nullptr);
    REQUIRE(dockOrNull != nullptr);
    REQUIRE(explorerOrNull != nullptr);
    REQUIRE(codeAreaOrNull != nullptr);
    REQUIRE(barOrNull != nullptr);
    dockOrNull->show();
    dockOrNull->raise();
    Wait(*workspaceOrNull);

    ContentJobs* jobsOrNull = workspaceOrNull->findChild<ContentJobs*>();
    StateView* problemOrNull = workspaceOrNull->findChild<StateView*>(QStringLiteral("contentProblem"));
    REQUIRE(jobsOrNull != nullptr);
    REQUIRE(problemOrNull != nullptr);
    REQUIRE(explorerOrNull->ActivateItem(ProjectItemKind::Scripts, script) == true);
    CodeDocumentTab* tabOrNull = codeAreaOrNull->GetActiveTabOrNull();
    REQUIRE(tabOrNull != nullptr);
    CodeEditor& editor = tabOrNull->GetEditor();
    window.activateWindow();
    QApplication::processEvents();
    QTableView* tableOrNull = workspaceOrNull->findChild<QTableView*>(QStringLiteral("contentTable"));
    REQUIRE(tableOrNull != nullptr);
    tableOrNull->setFocus();
    REQUIRE(workspaceOrNull->QueueImport(good, QStringLiteral("source/good")) == true);
    REQUIRE(workspaceOrNull->QueueImport(bad, QStringLiteral("source/bad")) == true);
    // Return to the document before processing events, so the real worker's
    // progress and completion all arrive while the Editor is handling typing.
    REQUIRE(explorerOrNull->ActivateItem(ProjectItemKind::Scripts, script) == true);
    editor.setFocus();
    REQUIRE(QApplication::focusWidget() == &editor);

    QTextCursor selection = editor.textCursor();
    selection.movePosition(QTextCursor::Start);
    selection.movePosition(QTextCursor::NextWord, QTextCursor::KeepAnchor);
    editor.setTextCursor(selection);
    const QRect dockGeometry = dockOrNull->geometry();
    const QRect documentGeometry = window.centralWidget()->geometry();
    REQUIRE(workspaceOrNull->Importing() == true);
    barOrNull->Flush();
    CHECK(barOrNull->GetActivityText() == QStringLiteral("Importing content"));
    Write(adapter, QByteArrayLiteral(R"py(import json, sys
print(json.dumps(dict(protocol=1, type='ready')), flush=True)
request = json.loads(sys.stdin.readline())
print(json.dumps(dict(protocol=1, type='phase', job=request['job'], stage='configuring')), flush=True)
print(json.dumps(dict(protocol=1, type='result', job=request['job'], outcome='success',
    stage='configuring', code='Ok', message='Configured', cleanup_confirmed=True,
    exit_code=None, signal=None)), flush=True)
)py"));

    int progressEvents = 0;
    const QMetaObject::Connection progressConnection =
        QObject::connect(jobsOrNull, &ContentJobs::ProgressChanged, &window, [&](const ContentImportProgress&) {
            if (workspaceOrNull->Importing() == true)
            {
                ++progressEvents;
                CHECK(QApplication::focusWidget() == &editor);
                CHECK(dockOrNull->geometry() == dockGeometry);
                CHECK(window.centralWidget()->geometry() == documentGeometry);
            }
        });
    int completedImports = 0;
    const QMetaObject::Connection completionConnection =
        QObject::connect(jobsOrNull, &ContentJobs::Completed, &window, [&](const ContentResult& result) {
            if (result.Request.Id.isEmpty() == true || completedImports >= 2)
            {
                return;
            }
            ++completedImports;
            CHECK(QApplication::focusWidget() == &editor);
            CHECK(dockOrNull->geometry() == dockGeometry);
            CHECK(window.centralWidget()->geometry() == documentGeometry);
            if (completedImports == 1)
            {
                CHECK(editor.textCursor() == selection);
            }
            if (QApplication::focusWidget() == &editor)
            {
                QTest::keyClicks(&editor, completedImports == 1 ? QStringLiteral("local") : QStringLiteral(" x"));
            }
        });
    const QScopeGuard disconnectJobs([&]() {
        QObject::disconnect(progressConnection);
        QObject::disconnect(completionConnection);
    });
    controller.Configure();
    REQUIRE(controller.State().OperationPhase == Phase::Starting);
    REQUIRE(workspaceOrNull->Importing() == true);
    barOrNull->Flush();
    CHECK(barOrNull->GetActivityText() == QStringLiteral("Starting"));
    Wait(*workspaceOrNull);
    QObject::disconnect(progressConnection);
    QObject::disconnect(completionConnection);
    CHECK(progressEvents > 0);
    CHECK(completedImports == 2);
    CHECK(editor.toPlainText().startsWith(QStringLiteral("local x")) == true);
    CHECK(QApplication::focusWidget() == &editor);
    CHECK(dockOrNull->geometry() == dockGeometry);
    CHECK(window.centralWidget()->geometry() == documentGeometry);
    REQUIRE(QTest::qWaitFor([&controller]() { return controller.State().OperationPhase == Phase::Idle; }) == true);
    barOrNull->Flush();
    CHECK(barOrNull->IsActivityShown() == false);

    REQUIRE(problemOrNull->isVisibleTo(workspaceOrNull) == true);
    CHECK(problemOrNull->GetContent().Message.contains(QStringLiteral("source/bad")) == true);
    CHECK(problemOrNull->GetContent().ActionLabel == QStringLiteral("Retry import"));
    const QString goodPath = GetArtifactPath(contentRoot, "source/good");
    CHECK(ReadContentFixtureFile(goodPath) == ReadContentFixtureFile(good));
    REQUIRE(ReadCatalog(contentRoot).Find("source/bad") == nullptr);
    SelectContentResource(*workspaceOrNull, QStringLiteral("source/bad"));
    WriteFixtureWav(bad, 300);
    QPushButton* retryOrNull = workspaceOrNull->findChild<QPushButton*>(QStringLiteral("contentRetry"));
    REQUIRE(retryOrNull != nullptr);
    REQUIRE(retryOrNull->isEnabled() == true);
    QTest::keyClick(retryOrNull, Qt::Key_Space);
    Wait(*workspaceOrNull);
    CHECK(workspaceOrNull->SelectedId() == QStringLiteral("source/bad"));
    CHECK(problemOrNull->isVisibleTo(workspaceOrNull) == false);
    CHECK(GetArtifactPath(contentRoot, "source/good") == goodPath);
    CHECK(ReadContentFixtureFile(GetArtifactPath(contentRoot, "source/bad")) == ReadContentFixtureFile(bad));
}

TEST_CASE("MainWindow reimport exposes saved loop rejection and opens the repaired project in Audio",
          "[editor][content][shell][content-lifecycle]")
{
    QTemporaryDir project;
    QTemporaryDir settings;
    QTemporaryDir original;
    QTemporaryDir shortExport;
    QTemporaryDir correctExport;
    const QString descriptor = WriteContentProject(project);
    const QString contentRoot = project.filePath(QStringLiteral("content"));
    ContentImportGate gate;
    REQUIRE(ImportAudioSource(
                { .Root = contentRoot, .File = WriteExportedWav(original, 500), .Id = QStringLiteral("source/hit") },
                gate)
                .Status == content::Status::Ok);
    (void)WriteSavedLoop(contentRoot);
    const QString originalPath = GetArtifactPath(contentRoot, "source/hit");
    const QByteArray originalBytes = ReadContentFixtureFile(originalPath);
    const QString musicPath = GetArtifactPath(contentRoot, "music/theme");
    const QByteArray musicBytes = ReadContentFixtureFile(musicPath);
    const QString tooShort = WriteExportedWav(shortExport, 100);
    const QString corrected = WriteExportedWav(correctExport, 600);

    EditorController controller(ToolingPaths{}, nullptr, settings.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, settings.filePath(QStringLiteral("workspace.json")));
    window.show();
    controller.OpenProject(descriptor);
    QDockWidget* dockOrNull = window.findChild<QDockWidget*>(QStringLiteral("contentDock"));
    ContentWorkspace* workspaceOrNull = window.findChild<ContentWorkspace*>();
    REQUIRE(dockOrNull != nullptr);
    REQUIRE(workspaceOrNull != nullptr);
    dockOrNull->show();
    dockOrNull->raise();
    Wait(*workspaceOrNull);
    SelectContentResource(*workspaceOrNull, QStringLiteral("source/hit"));
    QPushButton* reimportOrNull = workspaceOrNull->findChild<QPushButton*>(QStringLiteral("contentReimport"));
    StateView* problemOrNull = workspaceOrNull->findChild<StateView*>(QStringLiteral("contentProblem"));
    REQUIRE(reimportOrNull != nullptr);
    REQUIRE(problemOrNull != nullptr);
    REQUIRE(reimportOrNull->isEnabled() == true);
    ChooseFixtureFile(*reimportOrNull, tooShort);
    Wait(*workspaceOrNull);
    CHECK(workspaceOrNull->SelectedId() == QStringLiteral("source/hit"));
    CHECK(GetArtifactPath(contentRoot, "source/hit") == originalPath);
    CHECK(ReadContentFixtureFile(originalPath) == originalBytes);
    CHECK(ReadContentFixtureFile(musicPath) == musicBytes);
    REQUIRE(problemOrNull->isVisibleTo(workspaceOrNull) == true);
    QAccessibleInterface* accessibleOrNull = QAccessible::queryAccessibleInterface(problemOrNull);
    REQUIRE(accessibleOrNull != nullptr);
    const QString description = accessibleOrNull->text(QAccessible::Description);
    CHECK(description.contains(QStringLiteral("Dependency validation failed for source/hit")) == true);
    CHECK(description.contains(QStringLiteral("100 frames at 44100 Hz")) == true);
    CHECK(description.contains(QStringLiteral("music/theme ends at frame 400")) == true);
    CHECK(description.contains(QStringLiteral("at least 400 frames")) == true);
    CHECK(description.contains(QStringLiteral("The active source stays in use.")) == true);
    QPushButton* actionOrNull = problemOrNull->findChild<QPushButton*>(QStringLiteral("stateAction"));
    REQUIRE(actionOrNull != nullptr);
    CHECK(actionOrNull->text() == QStringLiteral("Choose corrected file…"));
    ChooseFixtureFile(*actionOrNull, QString());
    CHECK(problemOrNull->isVisibleTo(workspaceOrNull) == true);
    CHECK(GetArtifactPath(contentRoot, "source/hit") == originalPath);
    ChooseFixtureFile(*actionOrNull, corrected);
    Wait(*workspaceOrNull);
    CHECK(problemOrNull->isVisibleTo(workspaceOrNull) == false);
    CHECK(workspaceOrNull->SelectedId() == QStringLiteral("source/hit"));
    CHECK(window.focusWidget() == workspaceOrNull->findChild<QTableView*>(QStringLiteral("contentTable")));
    const QString repairedPath = GetArtifactPath(contentRoot, "source/hit");
    CHECK(repairedPath != originalPath);
    CHECK(ReadContentFixtureFile(repairedPath) == ReadContentFixtureFile(corrected));
    CHECK(ReadContentFixtureFile(musicPath) == musicBytes);

    SelectContentResource(*workspaceOrNull, QStringLiteral("music/theme"));
    QTableView* tableOrNull = workspaceOrNull->findChild<QTableView*>(QStringLiteral("contentTable"));
    REQUIRE(tableOrNull != nullptr);
    QTest::keyClick(tableOrNull, Qt::Key_Return);
    AudioWorkspace* audioOrNull = window.findChild<AudioWorkspace*>();
    REQUIRE(audioOrNull != nullptr);
    CHECK(audioOrNull->isVisible() == true);
    CHECK(audioOrNull->CanSave() == true);
    CHECK(audioOrNull->IsDirty() == false);
    const QLineEdit* idOrNull = audioOrNull->findChild<QLineEdit*>(QStringLiteral("audio-id"));
    REQUIRE(idOrNull != nullptr);
    CHECK(idOrNull->text() == QStringLiteral("music/theme"));
    QHash<QString, QString> audioFields;
    for (const QFormLayout* form : audioOrNull->findChildren<QFormLayout*>())
    {
        for (QLineEdit* field : audioOrNull->findChildren<QLineEdit*>())
        {
            const QLabel* labelOrNull = qobject_cast<QLabel*>(form->labelForField(field));
            if (labelOrNull != nullptr)
            {
                audioFields.insert(labelOrNull->text(), field->text());
            }
        }
    }
    CHECK(audioFields.value(QStringLiteral("Source IDs")) == QStringLiteral("source/hit"));
    CHECK(audioFields.value(QStringLiteral("Loop begin frame")) == QStringLiteral("10"));
    CHECK(audioFields.value(QStringLiteral("Loop end frame")) == QStringLiteral("400"));
}
#endif
