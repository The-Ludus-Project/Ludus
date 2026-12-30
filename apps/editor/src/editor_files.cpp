#include "internal/editor_files.h"

#include "internal/browser_folder.h"
#include "internal/scene_archive.h"

#include <ludus/foundation/base/core.h>

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QMessageBox>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSharedPointer>
#include <QStandardPaths>
#include <QStringList>
#include <QStringView>
#include <QWeakPointer>
#include <QWidget>

#include <utility>

#if defined(Q_OS_WASM)
#    include <QtCore/private/qstdweb_p.h>
#    include <ludus/audio/audio_types.h>
#endif

namespace ludus::editor
{
namespace
{
/// Archive bytes one entry may add beyond its data: a 512-byte ustar header,
/// up to 511 bytes of block padding and the 1024-byte end-of-archive marker.
constexpr foundation::int64 ARCHIVE_ENTRY_OVERHEAD_BYTES = 2048;
} // namespace
#if defined(Q_OS_WASM)
namespace
{
constexpr foundation::int64 MAX_DOCUMENT_BYTES = 1024LL * 1024;
/// Bytes that document, audio and archive imports may copy into the session in total.
constexpr foundation::int64 MAX_IMPORT_BYTES = static_cast<foundation::int64>(BROWSER_FILE_BUDGET_BYTES);
foundation::int64 ImportedBytes = 0;
foundation::uint32 ImportSerial = 0;

struct BrowserImport
{
    QPointer<QWidget> Owner;
    QString Name;
    QString Directory;
    QString Descriptor;
    QStringList Paths;
    QList<foundation::uint32> Indices;
    emscripten::val Files = emscripten::val::undefined();
    foundation::uint32 Index = 0;
    bool IsAudioSource = false;
    bool Admitted = false;
    foundation::int64 ChargedBytes = 0;
    emscripten::val Input = emscripten::val::undefined();
    QSharedPointer<qstdweb::EventCallback> Change;
    QSharedPointer<qstdweb::EventCallback> Cancel;
    QSharedPointer<qstdweb::FileReader> Reader;
    foundation::uint64 Size = 0;
    std::function<void(const QString&)> Completed;
};
QSharedPointer<BrowserImport> PendingImport;
/// Why copying `requestedBytes` more would exceed the session's import budget, and what to do instead.
QString DescribeSessionImportBudget(foundation::uint64 requestedBytes)
{
    return QStringLiteral("This import needs %1, but imported copies in this tab may hold at most %2 (a quarter of "
                          "the editor's %3 memory) and %4 are already used. Reload the page to release earlier "
                          "imports, or open the scene's folder with Scene folder… to read it in place.")
        .arg(FormatBrowserByteSize(requestedBytes),
             FormatBrowserByteSize(static_cast<foundation::uint64>(MAX_IMPORT_BYTES)),
             FormatBrowserByteSize(BROWSER_EDITOR_MAXIMUM_MEMORY_BYTES),
             FormatBrowserByteSize(static_cast<foundation::uint64>(ImportedBytes)));
}
void Report(QWidget* owner, const QString& message)
{
    auto* dialog =
        new QMessageBox(QMessageBox::Warning, QStringLiteral("Browser files"), message, QMessageBox::Ok, owner);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->open();
}
} // namespace
extern "C" void LudusBrowserDownloadDocument(const char* name, const foundation::uint8* bytes, foundation::int32 size);
extern "C" void LudusBrowserMarkEdited();
void MarkBrowserEdited()
{
    LudusBrowserMarkEdited();
}
#endif

void OpenEditorDocument(QWidget* owner,
                        const EditorDocumentDialog& dialog,
                        const std::function<void(const QString&)>& loaded)
{
#if defined(Q_OS_WASM)
    if (dialog.ProjectFolder == true)
    {
        // Folders open in place, without copying them into the session.
        OpenBrowserFolder(owner, BrowserFolderIntent::Project, loaded);
        return;
    }
    if (PendingImport)
    {
        return;
    }
    auto state = QSharedPointer<BrowserImport>::create();
    PendingImport = state;
    state->Owner = owner;
    state->IsAudioSource = dialog.IsAudioSource;
    state->Completed = loaded;
    const QWeakPointer<BrowserImport> weak(state);
    // Thanks to Qt Group, qstdweb::EventCallback/FileReader (Qt 6.11.3): these
    // callbacks participate in Qt's suspend/resume dispatcher. A raw Wasm call
    // from a JavaScript promise cannot safely re-enter modal editor workflows.
    // Thanks also to MDN contributors, "<input type=file>" and "cancel event":
    // check size before reading, and release selection on cancellation.
    // https://developer.mozilla.org/en-US/docs/Web/HTML/Reference/Elements/input/file
    // https://developer.mozilla.org/en-US/docs/Web/API/HTMLInputElement/cancel_event
    // This adapter and browser_host_folder.cpp share the pinned QtCore private API.
    // https://code.qt.io/cgit/qt/qtbase.git/tree/src/corelib/platform/wasm/qstdweb.cpp?h=v6.11.3
    state->Input = emscripten::val::global("document").call<emscripten::val>("createElement", emscripten::val("input"));
    state->Input.set("type", emscripten::val("file"));
    state->Input.set("accept", emscripten::val(state->IsAudioSource == true ? ".wav,.flac" : ".json,application/json"));
    state->Input.set("hidden", true);
    auto finish = [weak]() {
        const auto state = weak.toStrongRef();
        if (state)
        {
            state->Input.call<void>("remove");
            if (state->Admitted == false)
            {
                ImportedBytes -= state->ChargedBytes;
                state->ChargedBytes = 0;
                if (state->Directory.isEmpty() == false)
                {
                    (void)QDir(state->Directory).removeRecursively();
                }
            }
            if (PendingImport == state)
            {
                PendingImport.clear();
            }
        }
    };
    state->Cancel = QSharedPointer<qstdweb::EventCallback>::create(state->Input,
                                                                   "cancel",
                                                                   [finish](const emscripten::val&) { finish(); });
    state->Change =
        QSharedPointer<qstdweb::EventCallback>::create(state->Input, "change", [weak, finish](const emscripten::val&) {
            const auto state = weak.toStrongRef();
            if (state == nullptr || state->Owner.isNull())
            {
                finish();
                return;
            }
            const auto files = state->Input["files"];
            const auto count = files["length"].as<foundation::uint32>();
            if (count != 1)
            {
                Report(state->Owner, QStringLiteral("Choose one file."));
                finish();
                return;
            }
            foundation::uint64 total = 0;
            for (foundation::uint32 index = 0; index < count; ++index)
            {
                const qstdweb::File file(files[index]);
                const QString path = QFileInfo(QString::fromStdString(file.name())).fileName();
                const bool isAudioName = path.endsWith(QStringLiteral(".wav"), Qt::CaseInsensitive) == true ||
                                         path.endsWith(QStringLiteral(".flac"), Qt::CaseInsensitive) == true;
                if (state->IsAudioSource == true && isAudioName == false)
                {
                    Report(state->Owner, QStringLiteral("Choose a WAV or FLAC source."));
                    finish();
                    return;
                }
                total += file.size();
                const foundation::uint64 maximumFileBytes = state->IsAudioSource == true
                                                                ? audio::BROWSER_ENCODED_CAP_BYTES
                                                                : static_cast<foundation::uint64>(MAX_DOCUMENT_BYTES);
                if (file.size() == 0 || file.size() > maximumFileBytes)
                {
                    Report(state->Owner,
                           QStringLiteral("%1 is %2; this import accepts files of 1 byte to %3. Choose another file.")
                               .arg(path, FormatBrowserByteSize(file.size()), FormatBrowserByteSize(maximumFileBytes)));
                    finish();
                    return;
                }
                if (total > static_cast<foundation::uint64>(MAX_IMPORT_BYTES - ImportedBytes))
                {
                    Report(state->Owner, DescribeSessionImportBudget(total));
                    finish();
                    return;
                }
                state->Paths.append(path);
                state->Indices.append(index);
            }
            if (ValidateEditorImportPaths(state->Paths, false, state->Descriptor) == false)
            {
                Report(state->Owner, QStringLiteral("Choose a file with a plain name (no path separators)."));
                finish();
                return;
            }
            state->ChargedBytes = static_cast<foundation::int64>(total);
            ImportedBytes += state->ChargedBytes;
            state->Files = files;
            state->Directory = QStringLiteral("/browser-imports/") + QString::number(++ImportSerial);
            state->Size = qstdweb::File(files[state->Indices[0]]).size();
            state->Name = state->Paths[0];
            state->Reader = QSharedPointer<qstdweb::FileReader>::create();
            auto failed = [weak, finish](const emscripten::val&) {
                const auto state = weak.toStrongRef();
                if (state && state->Owner.isNull() == false)
                {
                    Report(state->Owner, QStringLiteral("Import failed; the current document was retained."));
                }
                finish();
            };
            state->Reader->onError(failed);
            state->Reader->onAbort(failed);
            state->Reader->onLoad([weak, finish](const emscripten::val&) {
                const auto state = weak.toStrongRef();
                if (state == nullptr || state->Owner.isNull())
                {
                    finish();
                    return;
                }
                const auto result = state->Reader->result();
                if (result.byteLength() != state->Size)
                {
                    Report(state->Owner, QStringLiteral("Could not read the complete selected document."));
                    finish();
                    return;
                }
                const auto bytes = qstdweb::Uint8Array(result).copyToQByteArray();
                const auto path = QDir(state->Directory).filePath(state->Name);
                QSaveFile output(path);
                output.setDirectWriteFallback(false);
                if (QDir().mkpath(QFileInfo(path).absolutePath()) == false ||
                    output.open(QIODevice::WriteOnly) == false || output.write(bytes) != bytes.size() ||
                    output.commit() == false)
                {
                    Report(state->Owner, QStringLiteral("Import failed; the current document was retained."));
                    finish();
                    return;
                }
                ++state->Index;
                if (state->Index < static_cast<foundation::uint32>(state->Paths.size()))
                {
                    state->Name = state->Paths[state->Index];
                    const qstdweb::File next(state->Files[state->Indices[state->Index]]);
                    state->Size = next.size();
                    state->Reader->readAsArrayBuffer(next.slice(0, state->Size));
                    return;
                }
                state->Admitted = true;
                finish();
                state->Completed(path);
            });
            state->Reader->readAsArrayBuffer(qstdweb::File(files[state->Indices[0]]).slice(0, state->Size));
        });
    emscripten::val::global("document")["body"].call<void>("appendChild", state->Input);
    state->Input.call<void>("click");
#else
    const auto selection = dialog.ProjectFolder
                               ? QFileDialog::getExistingDirectory(owner, dialog.Title, dialog.Directory)
                               : QFileDialog::getOpenFileName(owner, dialog.Title, dialog.Directory, dialog.Filter);
    const QString path = dialog.ProjectFolder && selection.isEmpty() == false
                             ? QDir(selection).filePath(QStringLiteral("ludus.project.json"))
                             : selection;
    if (path.isEmpty() == false)
    {
        loaded(path);
    }
#endif
}

#if defined(Q_OS_WASM)
void OpenBrowserSceneImport(QWidget* owner, bool isFolder, const std::function<void(const QString&)>& loaded)
{
    if (isFolder == true)
    {
        // A scene folder keeps the relative textures/ and models/ paths that the entry references; it is read
        // in place like a project folder.
        OpenBrowserFolder(owner, BrowserFolderIntent::Scene, loaded);
        return;
    }
    if (PendingImport)
    {
        return;
    }
    QSharedPointer<BrowserImport> state = QSharedPointer<BrowserImport>::create();
    PendingImport = state;
    state->Owner = owner;
    state->Completed = loaded;
    const QWeakPointer<BrowserImport> weak(state);
    state->Input = emscripten::val::global("document").call<emscripten::val>("createElement", emscripten::val("input"));
    state->Input.set("type", emscripten::val("file"));
    state->Input.set("multiple", true);
    // One .zip archive, or a scene entry plus its companion files picked together (flat).
    state->Input.set("accept",
                     emscripten::val(".pbrt,.gltf,.glb,.bin,.obj,.mtl,.json,.vox,.zip,application/zip,image/*,"
                                     ".ply,.spd,.exr,.hdr"));
    state->Input.set("hidden", true);
    auto finish = [weak]() {
        const QSharedPointer<BrowserImport> state = weak.toStrongRef();
        if (state)
        {
            state->Input.call<void>("remove");
            if (state->Admitted == false)
            {
                ImportedBytes -= state->ChargedBytes;
                state->ChargedBytes = 0;
                if (state->Directory.isEmpty() == false)
                {
                    (void)QDir(state->Directory).removeRecursively();
                }
            }
            if (PendingImport == state)
            {
                PendingImport.clear();
            }
        }
    };
    state->Cancel = QSharedPointer<qstdweb::EventCallback>::create(state->Input,
                                                                   "cancel",
                                                                   [finish](const emscripten::val&) { finish(); });
    state->Change =
        QSharedPointer<qstdweb::EventCallback>::create(state->Input, "change", [weak, finish](const emscripten::val&) {
            const QSharedPointer<BrowserImport> state = weak.toStrongRef();
            if (state.isNull() == true || state->Owner.isNull() == true)
            {
                finish();
                return;
            }
            const emscripten::val files = state->Input["files"];
            const foundation::uint32 count = files["length"].as<foundation::uint32>();
            if (count == 0 || count > static_cast<foundation::uint32>(MAX_BROWSER_FOLDER_FILES))
            {
                Report(state->Owner,
                       QStringLiteral("Choose a scene folder, one .pbrt/.gltf/.glb/.obj/.luscene.json/.vox/"
                                      ".luvox.json file, or a .zip archive."));
                finish();
                return;
            }
            foundation::uint64 total = 0;
            for (foundation::uint32 index = 0; index < count; ++index)
            {
                const qstdweb::File file(files[index]);
                const QString path = QFileInfo(QString::fromStdString(file.name())).fileName();
                if (path.isEmpty() == true)
                {
                    continue;
                }
                total += file.size();
                if (total > static_cast<foundation::uint64>(MAX_IMPORT_BYTES - ImportedBytes))
                {
                    Report(state->Owner, DescribeSessionImportBudget(total));
                    finish();
                    return;
                }
                state->Paths.append(path);
                state->Indices.append(index);
            }
            if (ValidateSceneImportPaths(state->Paths, false, state->Descriptor) == false)
            {
                Report(state->Owner,
                       QStringLiteral(
                           "Choose one .pbrt, .gltf, .glb, .obj, .luscene.json, .vox or .luvox.json "
                           "file with its companion files, or one .zip archive, or use Scene folder… for a folder."));
                finish();
                return;
            }
            state->ChargedBytes = static_cast<foundation::int64>(total);
            ImportedBytes += state->ChargedBytes;
            state->Files = files;
            state->Directory = QStringLiteral("/browser-imports/") + QString::number(++ImportSerial);
            state->Size = qstdweb::File(files[state->Indices[0]]).size();
            state->Name = state->Paths[0];
            state->Reader = QSharedPointer<qstdweb::FileReader>::create();
            auto failed = [weak, finish](const emscripten::val&) {
                const QSharedPointer<BrowserImport> state = weak.toStrongRef();
                if (state && state->Owner.isNull() == false)
                {
                    Report(state->Owner, QStringLiteral("Import failed; the current document was retained."));
                }
                finish();
            };
            state->Reader->onError(failed);
            state->Reader->onAbort(failed);
            state->Reader->onLoad([weak, finish](const emscripten::val&) {
                const QSharedPointer<BrowserImport> state = weak.toStrongRef();
                if (state.isNull() == true || state->Owner.isNull() == true)
                {
                    finish();
                    return;
                }
                const qstdweb::ArrayBuffer result = state->Reader->result();
                if (result.byteLength() != state->Size)
                {
                    Report(state->Owner, QStringLiteral("Could not read the complete selected document."));
                    finish();
                    return;
                }
                const QByteArray bytes = qstdweb::Uint8Array(result).copyToQByteArray();
                if (state->Name.endsWith(QStringLiteral(".zip"), Qt::CaseInsensitive) == true)
                {
                    // Expand the archive into MEMFS beside the other session imports.
                    // Charge the declared expanded size, not the compressed file, against the
                    // session budget before decompressing (the archive bytes are released after).
                    QString error;
                    const foundation::int64 available = MAX_IMPORT_BYTES - (ImportedBytes - state->ChargedBytes);
                    foundation::uint64 expanded = 0;
                    if (ExpandSceneArchive(bytes,
                                           state->Directory,
                                           static_cast<foundation::uint64>(available),
                                           expanded,
                                           error) == false)
                    {
                        Report(state->Owner, error);
                        finish();
                        return;
                    }
                    ImportedBytes += static_cast<foundation::int64>(expanded) - state->ChargedBytes;
                    state->ChargedBytes = static_cast<foundation::int64>(expanded);
                    QString entry;
                    // Prefer a .pbrt entry; otherwise the first glTF, OBJ, Ludus scene source or voxel entry.
                    QDirIterator pbrtFiles(state->Directory,
                                           QStringList{QStringLiteral("*.pbrt")},
                                           QDir::Files,
                                           QDirIterator::Subdirectories);
                    QDirIterator otherFiles(state->Directory,
                                            QStringList{QStringLiteral("*.gltf"),
                                                        QStringLiteral("*.glb"),
                                                        QStringLiteral("*.obj"),
                                                        QStringLiteral("*.luscene.json"),
                                                        QStringLiteral("*.vox"),
                                                        QStringLiteral("*.luvox.json")},
                                            QDir::Files,
                                            QDirIterator::Subdirectories);
                    QDirIterator& files = pbrtFiles.hasNext() == true ? pbrtFiles : otherFiles;
                    if (files.hasNext() == false)
                    {
                        Report(state->Owner,
                               QStringLiteral("The .zip archive contains no .pbrt, .gltf, .glb, .obj, "
                                              ".luscene.json, .vox or .luvox.json entry."));
                        finish();
                        return;
                    }
                    entry = files.next();
                    state->Admitted = true;
                    finish();
                    state->Completed(entry);
                    return;
                }
                const QString path = QDir(state->Directory).filePath(state->Name);
                QSaveFile output(path);
                output.setDirectWriteFallback(false);
                if (QDir().mkpath(QFileInfo(path).absolutePath()) == false ||
                    output.open(QIODevice::WriteOnly) == false || output.write(bytes) != bytes.size() ||
                    output.commit() == false)
                {
                    Report(state->Owner, QStringLiteral("Import failed; the current document was retained."));
                    finish();
                    return;
                }
                ++state->Index;
                if (state->Index < static_cast<foundation::uint32>(state->Paths.size()))
                {
                    state->Name = state->Paths[state->Index];
                    const qstdweb::File next(state->Files[state->Indices[state->Index]]);
                    state->Size = next.size();
                    state->Reader->readAsArrayBuffer(next.slice(0, state->Size));
                    return;
                }
                state->Admitted = true;
                const QString descriptor = QDir(state->Directory).filePath(state->Descriptor);
                finish();
                state->Completed(descriptor);
            });
            state->Reader->readAsArrayBuffer(qstdweb::File(files[state->Indices[0]]).slice(0, state->Size));
        });
    emscripten::val::global("document")["body"].call<void>("appendChild", state->Input);
    state->Input.call<void>("click");
}
#endif

bool ValidateEditorImportPaths(const QStringList& paths, bool folder, QString& descriptor)
{
    if (paths.isEmpty() || paths.size() > MAX_BROWSER_FOLDER_FILES || (folder == false && paths.size() != 1))
    {
        return false;
    }
    QSet<QString> unique;
    QString project;
    QString root;
    for (const auto& path : paths)
    {
        const auto parts = path.split(QLatin1Char('/'));
        if (path.toUtf8().size() > 4096 || QDir::isAbsolutePath(path) || path.contains(QLatin1Char('\\')) ||
            path.contains(QChar(0)) || unique.contains(path) || (folder == false && parts.size() != 1))
        {
            return false;
        }
        for (const auto& part : parts)
        {
            if (part.isEmpty() || part == QStringLiteral(".") || part == QStringLiteral(".."))
            {
                return false;
            }
        }
        if (folder)
        {
            if (parts.size() < 2 || (root.isEmpty() == false && parts.first() != root))
            {
                return false;
            }
            root = parts.first();
            if (parts.size() == 2 && parts.back() == QStringLiteral("ludus.project.json"))
            {
                project = path;
            }
        }
        unique.insert(path);
    }
    if (folder && project.isEmpty())
    {
        return false;
    }
    descriptor = folder ? project : paths.first();
    return true;
}

bool EncodeEditorProjectArchive(const QString& directory, QByteArray& outArchive, foundation::uint64 maximumBytes)
{
    const foundation::int64 maxBytes = static_cast<foundation::int64>(maximumBytes);
    if (QDir(directory).exists() == false)
    {
        return false;
    }
    // Size the archive first so building it never doubles a large buffer.
    foundation::int64 expectedBytes = ARCHIVE_ENTRY_OVERHEAD_BYTES;
    QDirIterator sizes(directory, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (sizes.hasNext() == true)
    {
        const QString path = sizes.next();
        if (IsGeneratedProjectPath(QDir(directory).relativeFilePath(path)) == false)
        {
            expectedBytes += QFileInfo(path).size() + ARCHIVE_ENTRY_OVERHEAD_BYTES;
        }
        if (expectedBytes > maxBytes)
        {
            return false;
        }
    }
    QByteArray result;
    result.reserve(static_cast<qsizetype>(expectedBytes));
    QDirIterator files(directory, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    foundation::uint32 count = 0;
    while (files.hasNext())
    {
        const auto path = files.next();
        const auto relative = QDir(directory).relativeFilePath(path);
        if (IsGeneratedProjectPath(relative))
        {
            continue;
        }
        if (QFileInfo(path).isSymLink())
        {
            return false;
        }
        if (QFileInfo(path).isDir())
        {
            continue;
        }
        QFile input(path);
        if (++count > MAX_BROWSER_FOLDER_FILES || QFileInfo(path).isSymLink() ||
            input.open(QIODevice::ReadOnly) == false || input.size() > maxBytes ||
            result.size() + input.size() + ARCHIVE_ENTRY_OVERHEAD_BYTES > maxBytes)
        {
            return false;
        }
        auto name = relative.toUtf8();
        QByteArray prefix;
        if (name.size() > 100)
        {
            const auto slash = name.lastIndexOf('/', 155);
            if (slash <= 0 || name.size() - slash - 1 > 100)
            {
                return false;
            }
            prefix = name.first(slash);
            name = name.sliced(slash + 1);
        }
        QByteArray header(512, '\0');
        header.replace(0, name.size(), name);
        header.replace(100, 7, QByteArrayLiteral("0000644"));
        header.replace(108, 7, QByteArrayLiteral("0000000"));
        header.replace(116, 7, QByteArrayLiteral("0000000"));
        header.replace(124, 11, QByteArray::number(input.size(), 8).rightJustified(11, '0'));
        header.replace(136, 11, QByteArrayLiteral("00000000000"));
        header.replace(148, 8, QByteArray(8, ' '));
        header[156] = '0';
        header.replace(257, 5, QByteArrayLiteral("ustar"));
        header.replace(263, 2, QByteArrayLiteral("00"));
        header.replace(345, prefix.size(), prefix);
        foundation::uint32 checksum = 0;
        for (const auto byte : header)
        {
            checksum += static_cast<foundation::uint8>(byte);
        }
        header.replace(148, 6, QByteArray::number(checksum, 8).rightJustified(6, '0'));
        header[154] = '\0';
        header[155] = ' ';
        const auto data = input.readAll();
        if (data.size() != input.size())
        {
            return false;
        }
        result.append(header);
        result.append(data);
        result.append(QByteArray((512 - data.size() % 512) % 512, '\0'));
    }
    result.append(QByteArray(1024, '\0'));
    outArchive = foundation::Move(result);
    return true;
}

bool CopyEditorSample(const QString& id, QString& descriptor, const QString& destinationRoot)
{
    if (id != QStringLiteral("cornell-box") && id != QStringLiteral("live-edit-game") &&
        id != QStringLiteral("scripted-game") && id != QStringLiteral("editor-sdk-project"))
    {
        return false;
    }
    const auto source = QStringLiteral(":/samples/") + id;
    const auto base = destinationRoot.isEmpty()
                          ? QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
                                .filePath(QStringLiteral("sample-projects"))
                          : destinationRoot;
    QString destination;
    for (foundation::uint32 serial = 1; serial <= 10000; ++serial)
    {
        const auto candidate = QDir(base).filePath(id + QLatin1Char('-') + QString::number(serial));
        if (QFileInfo::exists(candidate) == false)
        {
            destination = candidate;
            break;
        }
    }
    if (destination.isEmpty() || QDir().mkpath(destination) == false)
    {
        return false;
    }
    QDirIterator files(source, QDir::Files, QDirIterator::Subdirectories);
    while (files.hasNext())
    {
        const auto input = files.next();
        const auto output = QDir(destination).filePath(QDir(source).relativeFilePath(input));
        if (QDir().mkpath(QFileInfo(output).absolutePath()) == false || QFile::copy(input, output) == false ||
            QFile::setPermissions(output, QFileDevice::ReadOwner | QFileDevice::WriteOwner) == false)
        {
            (void)QDir(destination).removeRecursively();
            return false;
        }
    }
    const auto result = QDir(destination).filePath(QStringLiteral("ludus.project.json"));
    if (QFileInfo::exists(result) == false)
    {
        (void)QDir(destination).removeRecursively();
        return false;
    }
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    QFile original(result);
    if (original.open(QIODevice::ReadOnly) == false)
    {
        (void)QDir(destination).removeRecursively();
        return false;
    }
    auto document = QJsonDocument::fromJson(original.readAll()).object();
    original.close();
    if (document.value(QStringLiteral("version")).toInt() == 2)
    {
#    if defined(Q_OS_WIN)
        document.insert(QStringLiteral("preset"), QStringLiteral("windows-msvc-development"));
#    else
        document.insert(QStringLiteral("preset"), QStringLiteral("macos-clang-development"));
#    endif
        QSaveFile output(result);
        const auto bytes = QJsonDocument(document).toJson();
        if (output.open(QIODevice::WriteOnly) == false || output.write(bytes) != bytes.size() ||
            output.commit() == false)
        {
            (void)QDir(destination).removeRecursively();
            return false;
        }
    }
#endif
    descriptor = result;
    return true;
}

namespace
{
/// Longest project name the descriptor admits, in UTF-8 bytes (ludus_tools.descriptor MAX_NAME_BYTES).
constexpr qsizetype MAX_PROJECT_NAME_BYTES = 128;
/// Longest derived target (ludus_tools.create._derive_target).
constexpr qsizetype MAX_PROJECT_TARGET_CHARACTERS = 128;
/// Where the build places the rendered session template (apps/editor/CMakeLists.txt).
constexpr QStringView PROJECT_TEMPLATE_ROOT = u":/project-templates/minimal";

bool IsTargetCharacter(char32_t character)
{
    return (character >= U'a' && character <= U'z') || (character >= U'A' && character <= U'Z') ||
           (character >= U'0' && character <= U'9') || character == U'_' || character == U'.' || character == U'+' ||
           character == U'-';
}

bool IsTrimmedTargetCharacter(QChar character)
{
    return character == QLatin1Char('.') || character == QLatin1Char('_') || character == QLatin1Char('+') ||
           character == QLatin1Char('-');
}

/// The body of `text` as a JSON string, escaped like Python's json.dumps(text, ensure_ascii=False).
QString EscapeJsonStringBody(const QString& text)
{
    const QByteArray array = QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact);
    // `["` and `"]` surround the escaped body.
    constexpr qsizetype ARRAY_DELIMITER_BYTES = 2;
    return QString::fromUtf8(array.sliced(ARRAY_DELIMITER_BYTES, array.size() - 2 * ARRAY_DELIMITER_BYTES));
}

/// Substitute the session template's deferred placeholders; false on any other placeholder.
bool SubstituteTemplatePlaceholders(const QString& text,
                                    const QString& escapedName,
                                    const QString& target,
                                    QString& outText)
{
    static const QRegularExpression PLACEHOLDER(QStringLiteral(R"(\{\{\s*([A-Z0-9_]+)\s*\}\})"));
    QString result;
    qsizetype copied = 0;
    QRegularExpressionMatchIterator matches = PLACEHOLDER.globalMatch(text);
    while (matches.hasNext() == true)
    {
        const QRegularExpressionMatch match = matches.next();
        const QString key = match.captured(1);
        result += QStringView(text).sliced(copied, match.capturedStart() - copied);
        if (key == QStringLiteral("NAME"))
        {
            result += escapedName;
        }
        else if (key == QStringLiteral("TARGET"))
        {
            result += target;
        }
        else
        {
            return false;
        }
        copied = match.capturedEnd();
    }
    result += QStringView(text).sliced(copied);
    outText = result;
    return true;
}
} // namespace

QString DeriveProjectTarget(const QString& name)
{
    QString cleaned;
    for (const char32_t character : name.toUcs4())
    {
        cleaned += IsTargetCharacter(character) == true ? QChar(static_cast<char16_t>(character)) : QLatin1Char('_');
    }
    qsizetype first = 0;
    qsizetype last = cleaned.size();
    while (first < last && IsTrimmedTargetCharacter(cleaned[first]) == true)
    {
        ++first;
    }
    while (last > first && IsTrimmedTargetCharacter(cleaned[last - 1]) == true)
    {
        --last;
    }
    QString token = cleaned.sliced(first, last - first);
    if (token.isEmpty() == true)
    {
        return QStringLiteral("app");
    }
    const QChar leading = token.front();
    if (leading.isLetterOrNumber() == false && leading != QLatin1Char('_'))
    {
        token.prepend(QStringLiteral("app_"));
    }
    return token.left(MAX_PROJECT_TARGET_CHARACTERS);
}

bool CreateEditorProjectFromTemplate(const QString& name,
                                     const QString& destination,
                                     QString& outDescriptor,
                                     QString& outProblem)
{
    bool isValidName = name.isEmpty() == false && name.trimmed() == name && name != QStringLiteral(".") &&
                       name != QStringLiteral("..") && name.toUtf8().size() <= MAX_PROJECT_NAME_BYTES;
    for (const char32_t character : name.toUcs4())
    {
        isValidName = isValidName && QChar::isPrint(character) == true && character != U'/' && character != U'\\';
    }
    if (isValidName == false)
    {
        outProblem = QStringLiteral("Enter a project name of at most 128 UTF-8 bytes, without surrounding spaces, "
                                    "path separators or control characters.");
        return false;
    }
    const QFileInfo destinationInfo(destination);
    if (destinationInfo.exists() == true || destinationInfo.isSymLink() == true)
    {
        outProblem = QStringLiteral("The folder %1 already exists. Choose another project name.")
                         .arg(QDir::toNativeSeparators(destination));
        return false;
    }
    const QString descriptor = QDir(destination).filePath(QStringLiteral("ludus.project.json"));
    const QString templateRoot = PROJECT_TEMPLATE_ROOT.toString();
    if (QFileInfo::exists(QDir(templateRoot).filePath(QStringLiteral("ludus.project.json"))) == false)
    {
        outProblem = QStringLiteral("This editor build has no project template. Reinstall or rebuild the editor.");
        return false;
    }
    // mkdir claims the absent folder; it fails when another folder appeared meanwhile.
    if (QDir().mkpath(destinationInfo.absolutePath()) == false ||
        QDir(destinationInfo.absolutePath()).mkdir(destinationInfo.fileName()) == false)
    {
        outProblem = QStringLiteral("Could not create the folder %1. Choose another project name.")
                         .arg(QDir::toNativeSeparators(destination));
        return false;
    }
    const QString escapedName = EscapeJsonStringBody(name);
    const QString target = DeriveProjectTarget(name);
    QDirIterator files(templateRoot, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (files.hasNext() == true)
    {
        const QString input = files.next();
        const QString output = QDir(destination).filePath(QDir(templateRoot).relativeFilePath(input));
        QFile source(input);
        QString rendered;
        if (source.open(QIODevice::ReadOnly) == false ||
            SubstituteTemplatePlaceholders(QString::fromUtf8(source.readAll()), escapedName, target, rendered) == false)
        {
            (void)QDir(destination).removeRecursively();
            outProblem = QStringLiteral("The bundled project template is damaged. Reinstall or rebuild the editor.");
            return false;
        }
        const QByteArray bytes = rendered.toUtf8();
        QFile written(output);
        if (QDir().mkpath(QFileInfo(output).absolutePath()) == false ||
            written.open(QIODevice::WriteOnly | QIODevice::NewOnly) == false || written.write(bytes) != bytes.size())
        {
            (void)QDir(destination).removeRecursively();
            outProblem = QStringLiteral("Could not write %1. Free space in the project location and try again.")
                             .arg(QDir::toNativeSeparators(output));
            return false;
        }
    }
    outDescriptor = descriptor;
    return true;
}

#if defined(Q_OS_WASM)
bool DownloadEditorProject(QWidget* owner, const QString& descriptor)
{
    QByteArray bytes;
    const auto directory = QFileInfo(descriptor).absolutePath();
    if (QFileInfo::exists(descriptor) == false || EncodeEditorProjectArchive(directory, bytes) == false)
    {
        Report(owner,
               QStringLiteral("Could not export %1: a download holds at most %2 regular files and %3 outside the "
                              "generated folders (%4), with names of up to 255 bytes and no symbolic links. Remove "
                              "files the project does not need, or open it in the desktop editor.")
                   .arg(QFileInfo(directory).fileName(),
                        QString::number(MAX_BROWSER_FOLDER_FILES),
                        FormatBrowserByteSize(BROWSER_FILE_BUDGET_BYTES),
                        GetGeneratedProjectFolderNames().join(QStringLiteral(", "))));
        return false;
    }
    const auto name = (QFileInfo(directory).fileName() + QStringLiteral(".tar")).toUtf8();
    LudusBrowserDownloadDocument(name.constData(),
                                 reinterpret_cast<const foundation::uint8*>(bytes.constData()),
                                 static_cast<foundation::int32>(bytes.size()));
    return true;
}

bool DownloadEditorDocument(QWidget* owner, const QString& path)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false || file.size() <= 0 || file.size() > MAX_DOCUMENT_BYTES)
    {
        Report(owner, QStringLiteral("Could not read the document for download."));
        return false;
    }
    const auto bytes = file.readAll();
    if (bytes.size() != file.size())
    {
        Report(owner, QStringLiteral("Could not read the complete document for download."));
        return false;
    }
    const auto name = QFileInfo(path).fileName().toUtf8();
    LudusBrowserDownloadDocument(name.constData(),
                                 reinterpret_cast<const foundation::uint8*>(bytes.constData()),
                                 static_cast<foundation::int32>(bytes.size()));
    return true;
}
#endif
} // namespace ludus::editor
