#include "internal/script_language_service.h"

#include "internal/editor_file_write.h"
#include "ludus_editor_formatter_config.h"

#include <QCryptographicHash>
#include <QCursor>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMenu>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QTextBlock>
#include <QTextBrowser>
#include <QUrl>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace foundation;

constexpr isize MAX_CONTEXT_BYTES = isize{256} * 1024;
struct ScriptEditorTool final
{
    QString Name;
    const char* Version;
};

const ScriptEditorTool SERVER{QStringLiteral("luau-lsp"), formatter_config::LUAU_LSP_VERSION};
const ScriptEditorTool FORMATTER{QStringLiteral("stylua"), formatter_config::STYLUA_VERSION};
const QString EXAMPLE = QStringLiteral("architecture/behavior-s4.md#runtime-ownership-and-effects");
const QString SOURCE_REPAIR = QStringLiteral(" Check the project contract and retry completion.");

QString GetSetting(const QString& name)
{
    return QStringLiteral("codeEditor/") + name;
}

QString FindScriptEditorTool(const QString& toolingRoot, const ScriptEditorTool& tool)
{
    QString chosen = QSettings().value(GetSetting(tool.Name)).toString();
    if (chosen.isEmpty() == false)
    {
        return chosen;
    }
#if defined(Q_OS_WIN)
    const QString filename = tool.Name + QStringLiteral(".exe");
#else
    const QString& filename = tool.Name;
#endif
    const QString path =
        QDir(toolingRoot)
            .filePath(QStringLiteral("out/script-editor/%1/%2").arg(QString::fromLatin1(tool.Version), filename));
    return QFileInfo(path).isExecutable() == true ? path : QString{};
}

QByteArray ReadBoundedFile(const QString& path)
{
    QFile file(path);
    if (QFileInfo(path).isFile() == false || file.open(QIODevice::ReadOnly) == false)
    {
        return {};
    }
    const QByteArray bytes = file.read(MAX_CONTEXT_BYTES + 1);
    return bytes.size() <= MAX_CONTEXT_BYTES ? bytes : QByteArray{};
}
} // namespace

ScriptLanguageService::ScriptLanguageService(CodeEditor& inoutEditor,
                                             CodeDocumentController& inoutDocument,
                                             const ScriptLanguageTooling& tooling)
    : mEditor(inoutEditor), mTooling(tooling), mAssistance(inoutEditor, inoutDocument), mFormatter(inoutDocument)
{
    connect(&mAssistance, &CodeAssistance::ContextRequested, this, &ScriptLanguageService::prepare);
    connect(&mAssistance, &CodeAssistance::StatusChanged, this, &ScriptLanguageService::report);
    connect(&mFormatter, &CodeFormatter::Finished, this, [this](bool isSuccessful, const QString& message) {
        static_cast<void>(isSuccessful);
        report(message);
    });
    connect(&mEditor, &CodeEditor::FormatRequested, this, [this]() {
        const QString program = FindScriptEditorTool(mTooling.ToolingRoot, FORMATTER);
        if (mFile.isEmpty() == false && mFormatter.Start(MakeLuauFormatter(program, mFile)) == false)
        {
            report(mFormatter.GetMessage());
        }
    });
    connect(&mEditor, &CodeEditor::ChooseFormatterRequested, this, [this]() { ShowTools(mEditor); });
    connect(&mInputs, &QFileSystemWatcher::fileChanged, this, [this](const QString& path) {
        InvalidateContract();
        if (QFileInfo(path).isFile() == true && mInputs.files().contains(path) == false)
        {
            static_cast<void>(mInputs.addPath(path));
        }
    });
    mDeadline.setSingleShot(true);
    connect(&mDeadline, &QTimer::timeout, this, [this]() {
        fail(QStringLiteral("Luau preparation timed out.") + SOURCE_REPAIR);
    });
#if !defined(Q_OS_WASM)
    connect(&mProcess, &QProcess::readyReadStandardOutput, this, [this]() {
        mOutput += mProcess.readAllStandardOutput();
        if (mOutput.size() > MAX_CONTEXT_BYTES)
        {
            fail(QStringLiteral("Luau preparation exceeded the response limit.") + SOURCE_REPAIR);
        }
    });
    connect(&mProcess, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart && mPreparation != Preparation::Idle)
        {
            fail(QStringLiteral("Luau preparation could not start. Check the Editor tooling and chosen executable."));
        }
    });
    connect(&mProcess, &QProcess::finished, this, [this](int32 exitCode, QProcess::ExitStatus exitStatus) {
        const Preparation stage = mPreparation;
        mPreparation = Preparation::Idle;
        mOutput += mProcess.readAllStandardOutput();
        const QString detail = QString::fromUtf8(mProcess.readAllStandardError().left(MAX_CONTEXT_BYTES)).trimmed();
        if (stage == Preparation::Idle)
        {
            return;
        }
        if (exitStatus != QProcess::NormalExit || exitCode != 0 || mOutput.size() > MAX_CONTEXT_BYTES)
        {
            fail(detail.isEmpty() == true ? QStringLiteral("Luau preparation failed.") + SOURCE_REPAIR : detail);
            return;
        }
        if (stage == Preparation::Version)
        {
            if (mOutput.trimmed() != formatter_config::LUAU_LSP_VERSION)
            {
                fail(GetLuauServerProfile().StartRepair);
                return;
            }
            mOutput.clear();
            mPreparation = Preparation::Definitions;
            QStringList arguments{
                QDir(mTooling.ToolingRoot).filePath(QStringLiteral("scripts/python/ludus_tools/behavior_cook.py")),
                QStringLiteral("--editor-definitions"),
                mContract};
            if (mProfile.isEmpty() == false)
            {
                arguments.append({QStringLiteral("--profile"), mProfile});
            }
            mProcess.start(mTooling.PythonPath, arguments);
            return;
        }
        if (QCryptographicHash::hash(ReadBoundedFile(mContract), QCryptographicHash::Sha256) != mContractHash)
        {
            fail(QStringLiteral("The contract changed during preparation. Request completion again."));
            return;
        }
        const QJsonObject context = QJsonDocument::fromJson(mOutput).object();
        const QByteArray definitions = context.value(QStringLiteral("definitions")).toString().toUtf8();
        const QString candidate =
            QDir(mTemporary.path()).filePath(QStringLiteral("contract-%1.d.luau").arg(++mGeneration));
        QString error;
        if (definitions.isEmpty() == true || WriteEditorFileAtomically(candidate, definitions, error) == false)
        {
            fail(QStringLiteral("Could not prepare the Luau declarations.") + SOURCE_REPAIR);
            return;
        }
        if (mDefinitionsPath.isEmpty() == false)
        {
            QFile::remove(mDefinitionsPath);
        }
        mDefinitionsPath = candidate;
        mExample = context.value(QStringLiteral("example")).toString();
        mDeadline.stop();
        publishContext();
    });
#endif
}

ScriptLanguageService::~ScriptLanguageService()
{
    stopPreparation();
    mAssistance.ClearContext();
}

void ScriptLanguageService::SetSource(const QString& package, const QString& contract, const QString& file)
{
    mFormatter.Cancel();
    InvalidateContract();
    if (mInputs.files().isEmpty() == false)
    {
        static_cast<void>(mInputs.removePaths(mInputs.files()));
    }
    mPackage = package;
    mContract = contract;
    mFile = file;
    if (mFile.isEmpty() == false && mContract.isEmpty() == false && mPackage.isEmpty() == false)
    {
        static_cast<void>(mInputs.addPaths({mContract, mPackage}));
        if (mProfile.isEmpty() == false)
        {
            static_cast<void>(mInputs.addPath(mProfile));
        }
    }
    mEditor.SetCanFormat(mFile.isEmpty() == false && CodeFormatter::IsAvailable() == true);
}

void ScriptLanguageService::SetTargetProfile(const QString& profile)
{
    if (profile == mProfile)
    {
        return;
    }
    if (mProfile.isEmpty() == false && mInputs.files().contains(mProfile) == true)
    {
        static_cast<void>(mInputs.removePath(mProfile));
    }
    mProfile = profile;
    if (mFile.isEmpty() == false && mProfile.isEmpty() == false)
    {
        static_cast<void>(mInputs.addPath(mProfile));
    }
    InvalidateContract();
}

void ScriptLanguageService::InvalidateContract()
{
    stopPreparation();
    mAssistance.ClearContext();
    if (mDefinitionsPath.isEmpty() == false)
    {
        QFile::remove(mDefinitionsPath);
        mDefinitionsPath.clear();
    }
    mContractHash.clear();
    mExample.clear();
    if (mGuideOrNull.isNull() == false)
    {
        mGuideOrNull->close();
    }
}

void ScriptLanguageService::stopPreparation()
{
    mDeadline.stop();
#if !defined(Q_OS_WASM)
    mPreparation = Preparation::Idle;
    if (mProcess.state() != QProcess::NotRunning)
    {
        mProcess.kill();
    }
#endif
    mOutput.clear();
}

void ScriptLanguageService::prepare()
{
#if defined(Q_OS_WASM)
    report(QStringLiteral("Luau assistance requires the native Editor."));
#else
    if (mProcess.state() != QProcess::NotRunning || mPreparation != Preparation::Idle)
    {
        return;
    }
    const QByteArray contract = ReadBoundedFile(mContract);
    if (mFile.isEmpty() == true || contract.isEmpty() == true || mTemporary.isValid() == false)
    {
        fail(QStringLiteral("Luau assistance needs a readable behavior contract.") + SOURCE_REPAIR);
        return;
    }
    const QString server = FindScriptEditorTool(mTooling.ToolingRoot, SERVER);
    if (server.isEmpty() == true)
    {
        fail(GetLuauServerProfile().StartRepair);
        return;
    }
    const QByteArray hash = QCryptographicHash::hash(contract, QCryptographicHash::Sha256);
    if (hash == mContractHash && server == mServer && mDefinitionsPath.isEmpty() == false)
    {
        publishContext();
        return;
    }
    mContractHash = hash;
    mServer = server;
    mPreparation = Preparation::Version;
    mOutput.clear();
    mDeadline.start(LANGUAGE_SERVER_REQUEST_TIMEOUT_MILLISECONDS);
    report(QStringLiteral("Preparing Luau contract…"));
    mProcess.start(mServer, {QStringLiteral("--version")});
#endif
}

void ScriptLanguageService::publishContext()
{
    const QString settings = QDir(mTemporary.path()).filePath(QStringLiteral("settings.json"));
    const QByteArray settingsText = R"({"luau-lsp.platform.type":"standard","luau-lsp.sourcemap.enabled":false})";
    if (QFileInfo::exists(settings) == false)
    {
        QString error;
        if (WriteEditorFileAtomically(settings, settingsText, error) == false)
        {
            fail(QStringLiteral("Could not write Luau settings. Check the Editor temporary directory."));
            return;
        }
    }
    const QDir root(QFileInfo(mPackage).absolutePath());
    const QJsonArray programs =
        QJsonDocument::fromJson(ReadBoundedFile(mPackage)).object().value(QStringLiteral("programs")).toArray();
    QMap<QString, QString> modules;
    QMap<QString, QString> moduleFiles;
    QSet<QString> declaredImports;
    CodeNavigationSources sources;
    static const QRegularExpression ASSET_ID(QStringLiteral("^[0-9a-f]{16}$"));
    constexpr isize MAX_PACKAGE_PROGRAMS = 8;
    if (programs.size() <= MAX_PACKAGE_PROGRAMS)
    {
        for (const QJsonValue entry : programs)
        {
            const QJsonObject program = entry.toObject();
            const QString relative = program.value(QStringLiteral("source")).toString();
            if (relative.isEmpty() == true || QDir::isAbsolutePath(relative) == true)
            {
                continue;
            }
            const QFileInfo info(root.filePath(relative));
            const QString sourcePath = info.canonicalFilePath();
            if (sourcePath.startsWith(root.canonicalPath() + QLatin1Char('/')) == false || info.isSymLink() == true ||
                info.suffix() != QStringLiteral("luau"))
            {
                continue;
            }
            if (sourcePath != mFile)
            {
                const QByteArray bytes = ReadBoundedFile(sourcePath);
                if (bytes.isEmpty() == false)
                {
                    sources.insert(QUrl::fromLocalFile(sourcePath).toString(), {sourcePath, QString::fromUtf8(bytes)});
                    const QString asset = program.value(QStringLiteral("asset")).toString();
                    if (program.value(QStringLiteral("entrypoint")).toBool(true) == false &&
                        ASSET_ID.match(asset).hasMatch() == true)
                    {
                        moduleFiles.insert(asset, relative);
                    }
                }
            }
            if (sourcePath == mFile)
            {
                const QJsonArray imports = program.value(QStringLiteral("imports")).toArray();
                for (const QJsonValue dependency : imports)
                {
                    const QString identity = dependency.toString();
                    if (ASSET_ID.match(identity).hasMatch() == true)
                    {
                        declaredImports.insert(identity);
                    }
                }
            }
        }
        for (const QString& identity : declaredImports)
        {
            if (moduleFiles.contains(identity) == true)
            {
                modules.insert(identity, moduleFiles.value(identity));
            }
        }
    }
    mAssistance.SetProjectModules(modules);
    mAssistance.SetContext(mServer,
                           root.absolutePath(),
                           QUrl::fromLocalFile(mFile).toString(),
                           {},
                           {},
                           {QStringLiteral("lsp"),
                            QStringLiteral("--stdio"),
                            QStringLiteral("--settings"),
                            settings,
                            QStringLiteral("--definitions=@ludus=") + mDefinitionsPath},
                           sources,
                           GetLuauServerProfile());
}

void ScriptLanguageService::report(const QString& message)
{
    mEditor.SetLanguageServerStatus(message, message);
}

void ScriptLanguageService::fail(const QString& message)
{
    stopPreparation();
    mAssistance.Cancel();
    report(message);
}

void ScriptLanguageService::ShowTools(QWidget& inoutParent)
{
    QMenu menu(&inoutParent);
    const QAction* serverAction = menu.addAction(QStringLiteral("Choose Luau language server…"));
    const QAction* formatterAction = menu.addAction(QStringLiteral("Choose StyLua formatter…"));
    const QAction* resetAction = menu.addAction(QStringLiteral("Use pinned tools"));
    const QAction* selectedOrNull = menu.exec(QCursor::pos());
    if (selectedOrNull == resetAction)
    {
        QSettings().remove(GetSetting(SERVER.Name));
        QSettings().remove(GetSetting(FORMATTER.Name));
        InvalidateContract();
    }
    else if (selectedOrNull == serverAction || selectedOrNull == formatterAction)
    {
        const QString path = QFileDialog::getOpenFileName(&inoutParent, selectedOrNull->text());
        if (path.isEmpty() == false)
        {
            QSettings().setValue(GetSetting(selectedOrNull == serverAction ? SERVER.Name : FORMATTER.Name), path);
            InvalidateContract();
        }
    }
}

void ScriptLanguageService::ShowBindingExample(QWidget& inoutParent, const QString& sdk)
{
    QTextCursor cursor = mEditor.textCursor();
    cursor.select(QTextCursor::WordUnderCursor);
    const QString sourceBeforeWord = cursor.block().text().left(cursor.selectionStart() - cursor.block().position());
    static const QRegularExpression API_RECEIVER(QStringLiteral(R"(\bapi\s*\.\s*$)"));
    const QByteArray currentHash = QCryptographicHash::hash(ReadBoundedFile(mContract), QCryptographicHash::Sha256);
    if (cursor.selectedText() != QStringLiteral("RequestDoorOpen") ||
        API_RECEIVER.match(sourceBeforeWord).hasMatch() == false || mExample != EXAMPLE || currentHash != mContractHash)
    {
        report(
            QStringLiteral("Request completion on RequestDoorOpen in the hosted door sample, then open its example."));
        return;
    }
    const QString page = EXAMPLE.section(QLatin1Char('#'), 0, 0);
    const QString installed = QDir(sdk).filePath(QStringLiteral("share/Ludus/docs/") + page);
    const QString checkout = QDir(mTooling.ToolingRoot).filePath(QStringLiteral("docs/") + page);
    const QByteArray markdown =
        ReadBoundedFile(sdk.isEmpty() == false && QFileInfo(installed).isFile() == true ? installed : checkout);
    if (markdown.isEmpty() == true)
    {
        report(QStringLiteral("Restore the offline SDK guide to open the RequestDoorOpen example."));
        return;
    }
    if (mGuideOrNull.isNull() == false)
    {
        mGuideOrNull->raise();
        return;
    }
    QDialog* dialog = new QDialog(&inoutParent);
    mGuideOrNull = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &QDialog::finished, this, [this, dialog](int32 result) {
        static_cast<void>(result);
        if (mGuideOrNull == dialog)
        {
            mGuideOrNull.clear();
        }
    });
    dialog->setWindowTitle(QStringLiteral("RequestDoorOpen · SDK example"));
    QVBoxLayout* layout = new QVBoxLayout(dialog);
    QTextBrowser* guide = new QTextBrowser(dialog);
    guide->setOpenLinks(false);
    const QString text = QString::fromUtf8(markdown);
    const isize section = text.indexOf(QStringLiteral("## Runtime ownership and effects"));
    const isize next = text.indexOf(QStringLiteral("\n## "), section + 1);
    guide->setMarkdown(section < 0 ? text : text.mid(section, next < 0 ? -1 : next - section));
    layout->addWidget(guide);
    constexpr int32 GUIDE_WIDTH = 720;
    constexpr int32 GUIDE_HEIGHT = 480;
    dialog->resize(GUIDE_WIDTH, GUIDE_HEIGHT);
    dialog->open();
}
} // namespace ludus::editor
