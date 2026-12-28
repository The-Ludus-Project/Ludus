#include "internal/native_code_workspace.h"

#include "internal/code_assistance.h"
#include "internal/code_document_tab.h"
#include "internal/code_editor_area.h"
#include "internal/code_file_limits.h"
#include "internal/code_formatter.h"
#include "internal/code_text.h"
#include "internal/code_text_detect.h"
#include "ludus_editor_formatter_config.h"

#include <QAction>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#if !defined(Q_OS_WASM)
#    include <QProcess>
#endif

namespace ludus::editor
{
namespace
{
using namespace foundation;

#if !defined(Q_OS_WASM)
constexpr qsizetype MAX_SETUP_BYTES = CODE_FILE_BYTES_PER_MIB;
constexpr qsizetype DATABASE_PREFIX_BYTES = 4096;
constexpr qsizetype MAX_VERSION_BYTES = 4096;
#endif
#if !defined(Q_OS_WASM)
/// Below the preset folder of the callback preview.
const QString CALLBACK_DATABASE = QStringLiteral("/build/compile_commands.json");
#endif
const QString SERVER_SETTING = QStringLiteral("codeEditor/clangd");
const QString FORMATTER_SETTING = QStringLiteral("codeEditor/clangFormat");
const QString SDK_EXPLANATION = QStringLiteral("Installed Ludus SDK header · Read-only. Edit your project sources.");

bool IsNativeLanguage(CodeLanguage language)
{
    return language == CodeLanguage::Cpp || language == CodeLanguage::C;
}

bool IsWithinDirectory(const QString& path, const QString& directory)
{
    return directory.isEmpty() == false && path.startsWith(directory + QLatin1Char('/'),
#if defined(Q_OS_WIN)
                                                           Qt::CaseInsensitive
#else
                                                           Qt::CaseSensitive
#endif
                                           );
}

QByteArray ReadNativeFile(const QString& path, qsizetype limit)
{
    QFile file(path);
    const QFileInfo info(file);
    if (info.isFile() == false || info.size() > limit || file.open(QIODevice::ReadOnly) == false)
    {
        return {};
    }
    const QByteArray result = file.read(limit + 1);
    return result.size() <= limit && file.atEnd() == true ? result : QByteArray{};
}

#if !defined(Q_OS_WASM)
QString ReadCacheValue(const QByteArray& cache, const QByteArray& key)
{
    const QRegularExpression entry(QStringLiteral("(?:^|\\n)%1:[^=\\n]*=([^\\r\\n]*)").arg(QString::fromLatin1(key)));
    return entry.match(QString::fromUtf8(cache)).captured(1);
}

QString FindSdkHeaders(const QString& package, const QString& stampedPrefix)
{
    if (stampedPrefix.isEmpty() == false)
    {
        const QString prefix = QFileInfo(stampedPrefix).canonicalFilePath();
        if (IsWithinDirectory(package, prefix) == true)
        {
            return QFileInfo(QDir(prefix).filePath(QStringLiteral("include/ludus"))).canonicalFilePath();
        }
        return {};
    }
    // A manual configure has no Ludus stamp. Follow the selected package's
    // ancestors, including lib/<multiarch>/cmake/Ludus installs.
    for (QDir directory(package); directory.cdUp() == true;)
    {
        const QFileInfo headers(directory.filePath(QStringLiteral("include/ludus")));
        if (headers.isDir() == true)
        {
            return headers.canonicalFilePath();
        }
    }
    return {};
}

struct NativeBuildSetup final
{
    QString Headers;
    QString Problem;
    QString Identity;
    QStringList Inputs;
};

// Root, descriptor, active build and the callback preview's compilation database, each absolute.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
NativeBuildSetup InspectNativeBuild(const QString& root,
                                    const QString& descriptor,
                                    const QString& build,
                                    const QString& callbackDatabase)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    NativeBuildSetup setup;
    if (build.isEmpty() == true)
    {
        return setup;
    }
    const QDir source(root);
    const QDir output(build);
    const QString database = output.filePath(QStringLiteral("compile_commands.json"));
    const QString cache = output.filePath(QStringLiteral("CMakeCache.txt"));
    const QString stamp = output.filePath(QStringLiteral(".cmake/.ludus-sdk-stamp.json"));
    const QString generated = output.filePath(QStringLiteral("CMakeFiles/cmake.check_cache"));
    const QDir project(QFileInfo(descriptor).absolutePath());
    const QStringList inputs{source.filePath(QStringLiteral("CMakeLists.txt")),
                             source.filePath(QStringLiteral("CMakePresets.json")),
                             source.filePath(QStringLiteral("CMakeUserPresets.json")),
                             project.filePath(QStringLiteral("ludus.lock.json")),
                             project.filePath(QStringLiteral(".ludus/local.json"))};
    setup.Inputs = inputs + QStringList{database, cache, stamp, generated, callbackDatabase};
    const QFileInfo databaseInfo(database);
    QFile databaseFile(database);
    const QByteArray prefix = databaseInfo.isFile() == true && databaseFile.open(QIODevice::ReadOnly) == true
                                  ? databaseFile.peek(DATABASE_PREFIX_BYTES).trimmed()
                                  : QByteArray{};
    if (prefix.startsWith('[') == false || prefix.sliced(1).trimmed().startsWith('{') == false)
    {
        setup.Problem = QStringLiteral("The active build has no compilation database. Configure with a Ninja preset "
                                       "and CMAKE_EXPORT_COMPILE_COMMANDS=ON.");
        return setup;
    }

    // CMake can leave compile_commands.json untouched when its bytes are equal.
    const QDateTime configured = qMax(databaseInfo.lastModified(), QFileInfo(generated).lastModified());
    const QByteArray values = ReadNativeFile(cache, MAX_SETUP_BYTES);
    const QString home = ReadCacheValue(values, QByteArrayLiteral("CMAKE_HOME_DIRECTORY"));
    const QString compiler = ReadCacheValue(values, QByteArrayLiteral("CMAKE_CXX_COMPILER"));
    const QString package = ReadCacheValue(values, QByteArrayLiteral("Ludus_DIR"));
    const QString stampedPrefix = QJsonDocument::fromJson(ReadNativeFile(stamp, MAX_SETUP_BYTES))
                                      .object()
                                      .value(QStringLiteral("prefix"))
                                      .toString();
    if (home.isEmpty() == true || QFileInfo(home).canonicalFilePath() != root ||
        (compiler.isEmpty() == false && QFileInfo(compiler).isExecutable() == false))
    {
        setup.Problem = QStringLiteral("The active build's CMake cache is stale or missing. Reconfigure the project.");
        return setup;
    }
    if (package.isEmpty() == false || stampedPrefix.isEmpty() == false)
    {
        const QString canonical = QFileInfo(package).canonicalFilePath();
        setup.Headers = canonical.isEmpty() == true ? QString{} : FindSdkHeaders(canonical, stampedPrefix);
        if (setup.Headers.isEmpty() == true)
        {
            setup.Problem = QStringLiteral("The configured Ludus SDK headers are missing or moved. "
                                           "Select the SDK in Project Settings and reconfigure.");
            return setup;
        }
        setup.Inputs.append(setup.Headers);
    }
    for (const QString& input : inputs)
    {
        const QFileInfo info(input);
        if (info.isFile() == true && info.lastModified() > configured)
        {
            setup.Problem = QStringLiteral("%1 changed since the active build was configured. Reconfigure the project.")
                                .arg(info.fileName());
            return setup;
        }
    }
    for (const QString& path : {database, cache, stamp, generated, callbackDatabase})
    {
        const QFileInfo info(path);
        setup.Identity +=
            QStringLiteral("%1:%2:%3\n").arg(path).arg(info.size()).arg(info.lastModified().toMSecsSinceEpoch());
    }
    return setup;
}

QString WatchPath(const QString& path)
{
    if (QFileInfo::exists(path) == true)
    {
        return path;
    }
    QDir directory(QFileInfo(path).absolutePath());
    while (directory.exists() == false)
    {
        // cdUp() needs the starting directory to exist.
        directory.setPath(QFileInfo(directory.absolutePath()).absolutePath());
    }
    return directory.absolutePath();
}

#endif

QString FindClangd()
{
    const QString chosen = QSettings().value(SERVER_SETTING).toString();
    if (chosen.isEmpty() == false)
    {
        return chosen;
    }
    const QString built = QString::fromUtf8(formatter_config::DEFAULT_CLANGD_PROGRAM);
    if (QFileInfo(built).isExecutable() == true)
    {
        return built;
    }
    const QString major = QString::fromLatin1(formatter_config::CLANGD_VERSION).section(QLatin1Char('.'), 0, 0);
    const QString versioned = QStandardPaths::findExecutable(QStringLiteral("clangd-") + major);
    return versioned.isEmpty() == true ? QStandardPaths::findExecutable(QStringLiteral("clangd")) : versioned;
}

QString FindClangFormatter()
{
    const QString chosen = QSettings().value(FORMATTER_SETTING).toString();
    return chosen.isEmpty() == true ? FindShaderFormatter() : chosen;
}
} // namespace

class NativeCodeSession final : public QObject, public CodeWorkspaceEditHost
{
public:
    NativeCodeSession(NativeCodeWorkspace& inoutWorkspace, CodeEditorArea& inoutArea, CodeDocumentTab& inoutTab)
        : mWorkspace(inoutWorkspace), mArea(inoutArea), mTab(inoutTab),
          mAssistance(inoutTab.GetEditor(), inoutTab.GetController()), mFormatter(inoutTab.GetController()),
          mPanel(new QWidget(&mTab)), mMessage(new QLabel(mPanel)),
          mConfigure(new QPushButton(tr("Configure"), mPanel)), mChooseServer(new QAction(tr("Choose clangd…"), this))
    {
        QHBoxLayout* row = new QHBoxLayout(mPanel);
        mMessage->setObjectName(QStringLiteral("nativeCodeMessage"));
        mMessage->setTextFormat(Qt::PlainText);
        mMessage->setWordWrap(true);
        mConfigure->setObjectName(QStringLiteral("nativeCodeConfigure"));
        row->addWidget(mMessage, 1);
        row->addWidget(mConfigure);
        static_cast<QVBoxLayout*>(mTab.layout())->insertWidget(1, mPanel);
        mAssistance.SetNavigationSourceResolver(&mWorkspace);
        mAssistance.SetWorkspaceEditHost(this);
        connect(&mAssistance, &CodeAssistance::ContextRequested, this, &NativeCodeSession::prepare);
        connect(&mAssistance, &CodeAssistance::StatusChanged, this, [this](const QString& message) {
            showMessage(mWorkspace.GetSetupProblem().isEmpty() == true ? message : mWorkspace.GetSetupProblem());
        });
        connect(mConfigure, &QPushButton::clicked, this, [&inoutArea]() {
            Q_EMIT inoutArea.ConfigureNativeCodeRequested();
        });
        mTab.GetEditor().addAction(mChooseServer);
        mChooseServer->setVisible(CodeFormatter::IsAvailable());
        connect(mChooseServer, &QAction::triggered, this, [this]() {
            const QString path = QFileDialog::getOpenFileName(&mTab, tr("Choose clangd executable"), FindClangd());
            if (path.isEmpty() == false)
            {
                QSettings().setValue(SERVER_SETTING, path);
                reset();
                start(true);
            }
        });
        CodeEditor& editor = mTab.GetEditor();
        connect(&editor, &CodeEditor::ChooseFormatterRequested, this, [this]() {
            const QString path =
                QFileDialog::getOpenFileName(&mTab, tr("Choose clang-format executable"), FindClangFormatter());
            if (path.isEmpty() == false)
            {
                QSettings().setValue(FORMATTER_SETTING, path);
            }
        });
        connect(&editor, &CodeEditor::FormatRequested, this, [this]() {
            if (mFormatter.Start(MakeNativeCodeFormatter(FindClangFormatter(), mTab.GetPath())) == false)
            {
                showMessage(mFormatter.GetMessage());
            }
        });
        connect(&mFormatter, &CodeFormatter::Finished, this, [this](bool isSuccessful, const QString& message) {
            static_cast<void>(isSuccessful);
            showMessage(message);
        });
        connect(&mTab, &CodeDocumentTab::OpeningFinished, this, &NativeCodeSession::Refresh);
#if !defined(Q_OS_WASM)
        mDeadline.setSingleShot(true);
        connect(&mDeadline, &QTimer::timeout, this, [this]() { failProbe(); });
        connect(&mProbe, &QProcess::readyRead, this, [this]() {
            mVersionOutput += mProbe.readAll();
            if (mVersionOutput.size() > MAX_VERSION_BYTES)
            {
                failProbe();
            }
        });
        connect(&mProbe, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart)
            {
                failProbe();
            }
        });
        connect(&mProbe, &QProcess::finished, this, [this](int32 code, QProcess::ExitStatus status) {
            if (mDeadline.isActive() == false)
            {
                return;
            }
            mVersionOutput += mProbe.readAll();
            const QString version = QString::fromLatin1(formatter_config::CLANGD_VERSION);
            const QRegularExpression pin(
                QStringLiteral("\\bclangd version %1(?:\\b|$)").arg(QRegularExpression::escape(version)));
            if (code != 0 || status != QProcess::NormalExit || mVersionOutput.size() > MAX_VERSION_BYTES ||
                pin.match(QString::fromUtf8(mVersionOutput)).hasMatch() == false)
            {
                failProbe();
                return;
            }
            mDeadline.stop();
            mCheckedExecutable = mProbingExecutable;
            publish(mShouldStartWithoutIntent);
        });
#endif
        Refresh();
    }

    ~NativeCodeSession() override
    {
        reset();
        delete mPanel;
    }

    void Refresh()
    {
        reset();
        mTab.GetEditor().SetCanFormat(mTab.IsOpening() == false && mTab.IsReadOnly() == false &&
                                      CodeFormatter::IsAvailable() == true);
#if defined(Q_OS_WASM)
        const QString reason = tr("C/C++ language services and formatting require the native editor.");
        for (usize index = 0; index < CODE_NAVIGATION_KIND_COUNT; ++index)
        {
            mTab.GetEditor().GetNavigation().SetSemanticAvailability(static_cast<CodeNavigationKind>(index), reason);
        }
        mTab.GetEditor().SetAssistanceAvailability(
        {
            .CompletionUnavailableReason = reason,
            .SignatureUnavailableReason = reason,
            .HoverUnavailableReason = reason,
            .RenameUnavailableReason = reason,
            .CodeActionsUnavailableReason = reason,
        });
        showMessage(reason);
#else
        showMessage(mWorkspace.GetSetupProblem());
#endif
    }

    void Suspend()
    {
        reset();
        showMessage({});
    }

    [[nodiscard]] CodeEditStatus ApplyWorkspaceEdit(const CodeDocumentIdentity& expected,
                                                    const QList<CodeWorkspaceFileChange>& changes,
                                                    int32 caret,
                                                    const char* name) override
    {
        static_cast<void>(name);
        const CodeFileDocument* originOrNull = mTab.GetHostOrNull();
        if (originOrNull == nullptr)
        {
            return CodeEditStatus::Unavailable;
        }
        const QString current = QFileInfo(mTab.GetPath()).canonicalFilePath();
        QList<CodeWorkspaceFileEdit> edits;
        usize caretBytes = mTab.GetController().CaptureSelection().CaretBytes;
        for (const CodeWorkspaceFileChange& change : changes)
        {
            const QString path = change.File.isEmpty() == true ? current : change.File;
            if (mWorkspace.CanEditSource(path) == false || QFileInfo(path).canonicalFilePath() != path)
            {
                return CodeEditStatus::Conflict;
            }
            CodeWorkspaceFileEdit file{path, {}, change.Text};
            for (const CodeWorkspaceTextEdit& replacement : change.Edits)
            {
                file.Replacements.append({replacement.Start, replacement.End, replacement.NewText});
            }
            if (path == current)
            {
                const CodeDocumentSnapshot snapshot = originOrNull->GetSnapshot();
                const QByteArray draft = QByteArray::fromRawData(snapshot.Text.GetDataOrNull(),
                                                                 static_cast<qsizetype>(snapshot.Text.GetSize()));
                QByteArray updated;
                if (ApplyCodeWorkspaceEditBytes(draft, change.Edits, updated) == false ||
                    GetCodeByteOffset(updated, caret, caretBytes) == false)
                {
                    return CodeEditStatus::InvalidText;
                }
            }
            edits.append(file);
        }
        const CodeWorkspaceDraftOrigin origin{current,
                                              expected,
                                              mTab.GetController().CaptureSelection(),
                                              {caretBytes, caretBytes}};
        return mArea.ApplyNativeWorkspaceEdit(mTab, edits, origin);
    }

private:
    void showMessage(const QString& message)
    {
        const QString& setup = mWorkspace.GetSetupProblem();
        const QString text = setup.isEmpty() == true || message == setup
                                 ? message
                                 : (message.isEmpty() == true ? setup : setup + QLatin1Char('\n') + message);
        mMessage->setText(text);
        mConfigure->setVisible(setup.isEmpty() == false);
        mPanel->setVisible(text.isEmpty() == false);
    }

    void reset()
    {
#if !defined(Q_OS_WASM)
        mDeadline.stop();
        if (mProbe.state() != QProcess::NotRunning)
        {
            mProbe.kill();
        }
#endif
        mAssistance.ClearContext();
    }

    void prepare()
    {
        start(false);
    }

    void start(bool shouldStartWithoutIntent)
    {
#if defined(Q_OS_WASM)
        static_cast<void>(shouldStartWithoutIntent);
#else
        if (mWorkspace.GetSetupProblem().isEmpty() == false)
        {
            showMessage(mWorkspace.GetSetupProblem());
            return;
        }
        if (IsNativeLanguage(mTab.GetEditor().GetLanguage()) == false || mTab.GetController().IsBound() == false ||
            mTab.IsReadOnly() == true || mTab.GetHostOrNull() == nullptr ||
            mTab.GetHostOrNull()->GetProfile().SizeMode != CodeFileSizeMode::Normal)
        {
            return;
        }
        const QFileInfo executable(FindClangd());
        const QString path = executable.canonicalFilePath();
        const QString identity =
            path + QStringLiteral(":%1:%2").arg(executable.size()).arg(executable.lastModified().toMSecsSinceEpoch());
        if (path.isEmpty() == true || executable.isExecutable() == false)
        {
            showMessage(GetClangdServerProfile(false).StartRepair);
            return;
        }
        mWorkspace.ActivateAnalysis(*this);
        if (identity == mCheckedExecutable)
        {
            publish(shouldStartWithoutIntent);
            return;
        }
        if (mProbe.state() != QProcess::NotRunning)
        {
            return;
        }
        mProgram = path;
        mProbingExecutable = identity;
        mShouldStartWithoutIntent = shouldStartWithoutIntent;
        mVersionOutput.clear();
        mProbe.setProcessChannelMode(QProcess::MergedChannels);
        mDeadline.start(LANGUAGE_SERVER_REQUEST_TIMEOUT_MILLISECONDS);
        mProbe.start(mProgram, {QStringLiteral("--version")});
        showMessage(tr("Checking the pinned clangd executable…"));
#endif
    }

#if !defined(Q_OS_WASM)
    void failProbe()
    {
        mDeadline.stop();
        if (mProbe.state() != QProcess::NotRunning)
        {
            mProbe.kill();
        }
        showMessage(tr("This editor requires clangd %1. Install the pinned LLVM tools or choose a matching executable.")
                        .arg(QString::fromLatin1(formatter_config::CLANGD_VERSION)));
    }

    void publish(bool shouldStartWithoutIntent)
    {
        const bool isC = mTab.GetEditor().GetLanguage() == CodeLanguage::C;
        const QString path = QFileInfo(mTab.GetPath()).canonicalFilePath();
        if (IsWithinDirectory(path, mWorkspace.GetRoot()) == false || mWorkspace.GetSetupProblem().isEmpty() == false)
        {
            return;
        }
        showMessage({});
        mAssistance.SetContext(mProgram,
                               mWorkspace.GetRoot(),
                               QUrl::fromLocalFile(path).toString(),
                               {},
                               {},
                               {QStringLiteral("--compile-commands-dir=") + mWorkspace.FindBuildDirectory(path),
                                QStringLiteral("--enable-config=false"),
                                QStringLiteral("--pch-storage=memory")},
                               {},
                               GetClangdServerProfile(isC),
                               {},
                               shouldStartWithoutIntent);
    }
#endif

    NativeCodeWorkspace& mWorkspace;
    CodeEditorArea& mArea;
    CodeDocumentTab& mTab;
    CodeAssistance mAssistance;
    CodeFormatter mFormatter;
    QWidget* mPanel;
    QLabel* mMessage;
    QPushButton* mConfigure;
    QAction* mChooseServer;
#if !defined(Q_OS_WASM)
    QProcess mProbe;
    QTimer mDeadline;
    QByteArray mVersionOutput;
    QString mProgram;
    QString mCheckedExecutable;
    QString mProbingExecutable;
    bool mShouldStartWithoutIntent = false;
#endif
};

NativeCodeWorkspace::NativeCodeWorkspace(CodeEditorArea& inoutArea) : QObject(&inoutArea), mArea(inoutArea)
{
    connect(&mWatch, &QFileSystemWatcher::fileChanged, this, [this]() { RefreshSetup(); });
    connect(&mWatch, &QFileSystemWatcher::directoryChanged, this, [this]() { RefreshSetup(); });
}

void NativeCodeWorkspace::SetProject(const QString& root, const QString& descriptor, const QString& preset)
{
    const QString canonical = root.isEmpty() == true ? QString{} : QFileInfo(root).canonicalFilePath();
    if (canonical == mRoot && descriptor == mDescriptor && preset == mPreset)
    {
        return;
    }
    mRoot = canonical;
    mDescriptor = descriptor;
    mPreset = preset;
    mBuild = mRoot.isEmpty() == true || mPreset.isEmpty() == true
                 ? QString{}
                 : QDir(mRoot).filePath(QStringLiteral("out/build/") + mPreset);
    RefreshSetup();
}

void NativeCodeWorkspace::RefreshSetup()
{
#if !defined(Q_OS_WASM)
    const NativeBuildSetup setup =
        InspectNativeBuild(mRoot,
                           mDescriptor,
                           mBuild,
                           QDir(getCallbackDirectory()).filePath(mPreset + CALLBACK_DATABASE));
    QSet<QString> paths;
    for (const QString& path : setup.Inputs)
    {
        paths.insert(WatchPath(path));
    }
    const QStringList watched = mWatch.files() + mWatch.directories();
    for (const QString& path : watched)
    {
        if (paths.remove(path) == false)
        {
            static_cast<void>(mWatch.removePath(path));
        }
    }
    if (paths.isEmpty() == false)
    {
        static_cast<void>(mWatch.addPaths(paths.values()));
    }
    if (setup.Problem == mSetupProblem && setup.Identity == mSetupIdentity && setup.Headers == mSdkHeaders)
    {
        return;
    }
    mSetupProblem = setup.Problem;
    mSetupIdentity = setup.Identity;
    mSdkHeaders = setup.Headers;
    for (NativeCodeSession* session : mSessions)
    {
        if (session != nullptr)
        {
            session->Refresh();
        }
    }
#endif
}

void NativeCodeWorkspace::Attach(CodeDocumentTab& inoutTab)
{
    if (IsNativeLanguage(inoutTab.GetEditor().GetLanguage()) == false || mRoot.isEmpty() == true ||
        mPreset.isEmpty() == true)
    {
        return;
    }
    const QString path = QFileInfo(inoutTab.GetPath()).canonicalFilePath();
    if (IsWithinDirectory(path, mRoot) == false && GetReadOnlyExplanation(path).isEmpty() == true)
    {
        return;
    }
    CodeNavigation& navigation = inoutTab.GetEditor().GetNavigation();
    if (mHistoryOwner.isNull() == true)
    {
        mHistoryOwner = &navigation;
    }
    navigation.SetViewHost(this, mHistoryOwner.data() == &navigation ? nullptr : mHistoryOwner.data());
    navigation.BeginSource(mRoot, path, {});
    navigation.EndSource();
    if (GetReadOnlyExplanation(path).isEmpty() == true)
    {
        mSessions.insert(&inoutTab, new NativeCodeSession(*this, mArea, inoutTab));
    }
    else
    {
        mSessions.insert(&inoutTab, nullptr);
    }
}

void NativeCodeWorkspace::Detach(CodeDocumentTab& inoutTab)
{
    if (mSessions.contains(&inoutTab) == false)
    {
        return;
    }
    NativeCodeSession* sessionOrNull = mSessions.take(&inoutTab);
    if (mActiveSessionOrNull == sessionOrNull)
    {
        mActiveSessionOrNull = nullptr;
    }
    delete sessionOrNull;
    CodeNavigation& removed = inoutTab.GetEditor().GetNavigation();
    removed.SetViewHost(nullptr);
    if (mHistoryOwner.data() != &removed)
    {
        return;
    }
    mHistoryOwner.clear();
    for (CodeDocumentTab* tab : mSessions.keys())
    {
        CodeNavigation& navigation = tab->GetEditor().GetNavigation();
        if (mHistoryOwner.isNull() == true)
        {
            mHistoryOwner = &navigation;
        }
        navigation.SetViewHost(this, mHistoryOwner.data() == &navigation ? nullptr : mHistoryOwner.data());
    }
}

void NativeCodeWorkspace::SourceSaved(CodeDocumentTab& inoutTab)
{
    if (mSessions.contains(&inoutTab) == true)
    {
        // Cross-file references come from disk. Retire the old index before
        // another workspace edit can use locations captured before the save.
        invalidateAnalysis();
    }
}

void NativeCodeWorkspace::invalidateAnalysis()
{
    if (mActiveSessionOrNull != nullptr)
    {
        mActiveSessionOrNull->Suspend();
        mActiveSessionOrNull = nullptr;
    }
}

void NativeCodeWorkspace::ActivateAnalysis(NativeCodeSession& inoutSession)
{
    if (mActiveSessionOrNull == &inoutSession)
    {
        return;
    }
    invalidateAnalysis();
    mActiveSessionOrNull = &inoutSession;
}

const QString& NativeCodeWorkspace::GetRoot() const noexcept
{
    return mRoot;
}

const QString& NativeCodeWorkspace::GetBuildDirectory() const noexcept
{
    return mBuild;
}

QString NativeCodeWorkspace::getCallbackDirectory() const
{
    return mDescriptor.isEmpty() == true
               ? QString{}
               : QFileInfo(mDescriptor).absoluteDir().filePath(QStringLiteral(".ludus/render-callbacks"));
}

QString NativeCodeWorkspace::FindBuildDirectory(const QString& path) const
{
#if !defined(Q_OS_WASM)
    const QFileInfo database(QDir(getCallbackDirectory()).filePath(mPreset + CALLBACK_DATABASE));
    const QByteArray commands = ReadNativeFile(database.filePath(), MAX_SETUP_BYTES);
    if (commands.contains(QByteArrayLiteral("\"file\": \"") + path.toUtf8() + '"') == true)
    {
        return database.absolutePath();
    }
#else
    static_cast<void>(path);
#endif
    return mBuild;
}

const QString& NativeCodeWorkspace::GetSetupProblem() const noexcept
{
    return mSetupProblem;
}

bool NativeCodeWorkspace::CanEditSource(const QString& path) const
{
    const QString build = QFileInfo(mBuild).canonicalFilePath();
    return IsWithinDirectory(path, mRoot) == true && IsWithinDirectory(path, mSdkHeaders) == false &&
           IsWithinDirectory(path, build) == false &&
           IsWithinDirectory(path, QFileInfo(getCallbackDirectory()).canonicalFilePath()) == false;
}

QString NativeCodeWorkspace::GetReadOnlyExplanation(const QString& path) const
{
    return IsWithinDirectory(QFileInfo(path).canonicalFilePath(), mSdkHeaders) == true ? SDK_EXPLANATION : QString{};
}

CodeNavigationSource NativeCodeWorkspace::ResolveSource(const QString& uri, bool isEdit) const
{
    const QUrl file(uri);
    if (file.isLocalFile() == false || file.host().isEmpty() == false || file.hasQuery() == true ||
        file.hasFragment() == true || mSetupProblem.isEmpty() == false)
    {
        return {};
    }
    const QString path = QFileInfo(file.toLocalFile()).canonicalFilePath();
    const bool isSdk = IsWithinDirectory(path, mSdkHeaders);
    if ((isSdk == false && IsWithinDirectory(path, mRoot) == false) || (isEdit == true && CanEditSource(path) == false))
    {
        return {};
    }
    const CodeFileDocument* hostOrNull = mArea.GetRegistry().FindHostOrNull(path);
    if (hostOrNull != nullptr && hostOrNull->IsDirty() == true)
    {
        // This clangd connection sends only its own draft. Other paths in its
        // results refer to the disk snapshot, whose offsets can differ.
        return {};
    }
    QByteArray bytes = ReadNativeFile(path, CODE_FILE_NORMAL_LIMIT_BYTES);
    if (bytes.size() >= static_cast<qsizetype>(CODE_UTF8_BOM_LENGTH) && bytes.at(0) == CODE_UTF8_BOM_0 &&
        bytes.at(1) == CODE_UTF8_BOM_1 && bytes.at(CODE_UTF8_BOM_LENGTH - 1) == CODE_UTF8_BOM_2)
    {
        bytes.remove(0, CODE_UTF8_BOM_LENGTH);
    }
    QString text;
    if (bytes.isEmpty() == true || DecodeCodeText(bytes, text) == false)
    {
        return {};
    }
    return {path, text, isSdk};
}

bool NativeCodeWorkspace::OpenAuthoredOwner(const CodeNavigationTarget& target)
{
    GeneratedSourceResolver* resolverOrNull = mArea.GetGeneratedSourceResolverOrNull();
    return resolverOrNull != nullptr &&
           resolverOrNull->OpenGeneratedReference(
               target.File,
               static_cast<int32>(target.Text.left(target.Start).count(QLatin1Char('\n'))) + 1) == true;
}

CodeNavigation* NativeCodeWorkspace::OpenNavigationTarget(const CodeNavigationTarget& target)
{
    const CodeNavigationSource current = ResolveSource(QUrl::fromLocalFile(target.File).toString(), false);
    if (current.File.isEmpty() == true || current.Text != target.Text || current.IsReadOnly != target.IsReadOnly)
    {
        return nullptr;
    }
    if (mArea.OpenFile(current.File, false) == false)
    {
        return nullptr;
    }
    CodeDocumentTab* tabOrNull = mArea.GetActiveTabOrNull();
    return tabOrNull == nullptr ? nullptr : &tabOrNull->GetEditor().GetNavigation();
}

CodeNavigation* NativeCodeWorkspace::ActivateNavigationView(CodeNavigation* viewOrNull, const QString& file)
{
    for (CodeDocumentTab* tab : mArea.GetTabs())
    {
        if (&tab->GetEditor().GetNavigation() == viewOrNull && mArea.ActivateTab(*tab) == true)
        {
            return viewOrNull;
        }
    }
    if ((IsWithinDirectory(QFileInfo(file).canonicalFilePath(), mRoot) == true ||
         GetReadOnlyExplanation(file).isEmpty() == false) &&
        mArea.OpenFile(file, false) == true)
    {
        if (CodeDocumentTab* tabOrNull = mArea.GetActiveTabOrNull(); tabOrNull != nullptr)
        {
            return &tabOrNull->GetEditor().GetNavigation();
        }
    }
    return nullptr;
}
} // namespace ludus::editor
