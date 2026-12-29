#include "internal/automatic_shader_format.h"

#include "internal/code_document_controller.h"
#include "internal/code_formatter.h"
#include "internal/code_text.h"
#include "internal/shader_formatting.h"
#include "internal/slang_formatting.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/tooling/shader_language/format_style.hpp>
#include <ludus/tooling/shader_language/formatter.hpp>

#include <QActionGroup>
#include <QMenu>
#include <QSettings>
#if !defined(Q_OS_WASM)
#    include <QDeadlineTimer>
#    include <QFutureWatcher>
#    include <QProcess>
#    include <QSemaphore>
#    include <QThreadPool>
#    include <QtConcurrentRun>
#endif

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace shader = tooling::shader_language;

#if !defined(Q_OS_WASM)
enum class SaveScope : int32
{
    Off,
    Regions,
    Functions,
    Document
};

QString GetPrefix(CodeLanguage language)
{
    return language == CodeLanguage::Lusl ? QStringLiteral("codeEditor/lusl/") : QStringLiteral("codeEditor/slang/");
}

SaveScope GetScope(CodeLanguage language)
{
    const QString prefix = GetPrefix(language);
    const QSettings settings;
    if (settings.value(prefix + QStringLiteral("formatOnSave"), false).toBool() == false)
    {
        return SaveScope::Off;
    }
    const int32 scope =
        settings.value(prefix + QStringLiteral("saveScope"), static_cast<int32>(SaveScope::Functions)).toInt();
    return scope >= static_cast<int32>(SaveScope::Regions) && scope <= static_cast<int32>(SaveScope::Document)
               ? static_cast<SaveScope>(scope)
               : SaveScope::Off;
}

QString GetTriggerKey(CodeLanguage language, QChar typed)
{
    return GetPrefix(language) +
           (typed == QLatin1Char(';') ? QStringLiteral("onSemicolon") : QStringLiteral("onBrace"));
}

QThreadPool& GetFormatPool()
{
    static QThreadPool pool;
    pool.setMaxThreadCount(2);
    return pool;
}

struct Request final
{
    ShaderFormatContext Context;
    QByteArray Text;
    QByteArray Saved;
    QDeadlineTimer Deadline;
    CodeLanguage Language;
    SaveScope Scope;
    int32 Position = 0;
    bool IsTyping = false;
};

BorrowedView<const char> ViewBytes(const QByteArray& text)
{
    return {text.constData(), static_cast<usize>(text.size())};
}

QString GetTimeoutWarning()
{
    return QStringLiteral("Saved without formatting. The formatter timed out. Run Format Document and save again.");
}

ShaderSaveLayout Fail(const QString& detail)
{
    return {{}, QStringLiteral("Saved without formatting. %1 Check the source and run Format Document.").arg(detail)};
}

bool IsCanceled(const QPromise<ShaderSaveLayout>* promiseOrNull)
{
    return promiseOrNull != nullptr && promiseOrNull->isCanceled() == true;
}

ShaderSaveLayout
RunAdapter(const Request& request, const CodeFormatterTool& tool, const QPromise<ShaderSaveLayout>* promiseOrNull)
{
    constexpr int32 CANCEL_POLL_MILLISECONDS = 25;
    QByteArray layout;
    QByteArray errors;
    QProcess process;
    bool hasOverflowed = false;
    const auto drain = [&]() {
        if (ReadFormatterOutput(process, layout, errors) == false)
        {
            hasOverflowed = true;
            StopFormatterProcess(process);
        }
    };
    QObject::connect(&process, &QProcess::readyReadStandardOutput, &process, drain);
    QObject::connect(&process, &QProcess::readyReadStandardError, &process, drain);
    process.start(tool.Program,
                  tool.PrefixArguments + tool.Arguments + QStringList{QStringLiteral("--verified-layout")});
    process.write(tool.InputHeader);
    process.write(request.Text);
    process.closeWriteChannel();
    while (process.state() != QProcess::NotRunning)
    {
        if (IsCanceled(promiseOrNull) == true || request.Deadline.hasExpired() == true)
        {
            StopFormatterProcess(process);
            static_cast<void>(process.waitForFinished());
            return {{}, GetTimeoutWarning()};
        }
        static_cast<void>(process.waitForFinished(CANCEL_POLL_MILLISECONDS));
    }
    drain();
    if (hasOverflowed == true)
    {
        return Fail(QStringLiteral("Formatter output exceeded its transport limit."));
    }
    if (process.error() == QProcess::FailedToStart)
    {
        return Fail(process.errorString());
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
    {
        return Fail(QString::fromUtf8(errors).section(QLatin1Char('\n'), 0, 0));
    }
    return {layout, {}};
}

ShaderSaveLayout ComputeLayout(const Request& request, const QPromise<ShaderSaveLayout>* promiseOrNull = nullptr)
{
    if (IsCanceled(promiseOrNull) == true || request.Deadline.hasExpired() == true)
    {
        return {{}, GetTimeoutWarning()};
    }
    const bool isSlang = request.Language == CodeLanguage::Slang;
    const shader::ShaderDialect dialect = isSlang == true ? shader::ShaderDialect::Slang : shader::ShaderDialect::Lusl;
    const BorrowedView<const char> text = ViewBytes(request.Text);
    Array<shader::FormatSpan> spans;
    const bool isWhole = request.Scope == SaveScope::Document;
    if (isWhole == false)
    {
        const shader::AutomaticFormatScope scope = request.IsTyping == true ? shader::AutomaticFormatScope::Typed
                                                   : request.Scope == SaveScope::Regions
                                                       ? shader::AutomaticFormatScope::Regions
                                                       : shader::AutomaticFormatScope::Declarations;
        usize offset = 0;
        if (request.IsTyping == true && GetCodeByteOffset(request.Text, request.Position, offset) == false)
        {
            return {};
        }
        if (shader::FindAutomaticFormatTargets(text, ViewBytes(request.Saved), dialect, scope, offset, spans) !=
            shader::Status::Ready)
        {
            return Fail(
                QStringLiteral("Cannot safely identify complete statements. Check brackets and format markers."));
        }
        if (spans.IsEmpty() == true)
        {
            return {};
        }
    }
    if (IsCanceled(promiseOrNull) == true || request.Deadline.hasExpired() == true)
    {
        return {{}, GetTimeoutWarning()};
    }
    LuslFormatCache cache;
    shader::FormatRefusal refusal;
    shader::FormatResult result;
    const BorrowedView<const shader::FormatSpan> selections{spans.GetData(), spans.GetSize()};
    const ShaderFormatContext& context = request.Context;
    shader::Status status = shader::Status::Failed;
    if (isSlang == true)
    {
        const SlangFormatRequest adapter{context.ProjectRoot,
                                         context.SourcePath,
                                         FindShaderFormatter(),
                                         context.ToolingRoot,
                                         context.PythonPath,
                                         true};
        CodeFormatterTool tool;
        QString reason;
        if (PrepareSlangFormatter(adapter, cache, tool, reason) == false)
        {
            return Fail(reason);
        }
        const ShaderSaveLayout adapterResult = RunAdapter(request, tool, promiseOrNull);
        if (adapterResult.Warning.isEmpty() == false)
        {
            return adapterResult;
        }
        const shader::FormatSpan entire{0, text.GetSize()};
        status = shader::FormatSlangSelections(text,
                                               ViewBytes(adapterResult.Replacement),
                                               isWhole == true ? BorrowedView<const shader::FormatSpan>{&entire, 1}
                                                               : selections,
                                               refusal,
                                               result);
    }
    else
    {
        const ShaderStyleResolution style =
            ResolveShaderFormatStyle(context.ProjectRoot, context.SourcePath, dialect, cache);
        if (style.IsReady == false)
        {
            return Fail(style.Message);
        }
        status = isWhole == true ? shader::FormatSource(text, *cache.StyleOrNull, result)
                                 : shader::FormatSelections(text, *cache.StyleOrNull, selections, refusal, result);
    }
    if (status != shader::Status::Ready)
    {
        return Fail(QStringLiteral("Check syntax, bracket pairs and formatting overrides."));
    }
    if (result.Edits.IsEmpty() == true)
    {
        return {};
    }
    const Sha256Digest revision = cache.StyleOrNull->Revision;
    if (ResolveShaderFormatStyle(context.ProjectRoot, context.SourcePath, dialect, cache).IsReady == false ||
        cache.StyleOrNull->Revision != revision)
    {
        return Fail(QStringLiteral("The project style changed."));
    }
    return {QByteArray(result.Text.GetData(), static_cast<isize>(result.Text.GetSize())), {}};
}

/// The worker owns its inputs and completion even if the host's deadline has already elapsed.
struct SaveCompletion final
{
    SaveCompletion() noexcept = default;
    QSemaphore Finished;
    ShaderSaveLayout Layout;
};
#endif
} // namespace

ShaderSaveLayout PrepareShaderSave(CodeLanguage language,
                                   const ShaderFormatContext& context,
                                   const QByteArray& draft,
                                   const QByteArray& saved,
                                   int32 timeoutMilliseconds)
{
#if defined(Q_OS_WASM)
    static_cast<void>(language);
    static_cast<void>(context);
    static_cast<void>(draft);
    static_cast<void>(saved);
    static_cast<void>(timeoutMilliseconds);
    return {};
#else
    if ((language != CodeLanguage::Lusl && language != CodeLanguage::Slang) || draft == saved ||
        draft.isEmpty() == true)
    {
        return {};
    }
    const SaveScope scope = GetScope(language);
    if (scope == SaveScope::Off)
    {
        return {};
    }
    if (timeoutMilliseconds <= 0)
    {
        return {{}, GetTimeoutWarning()};
    }
    SharedPtr<SaveCompletion> completion;
    if (TryMakeShared<SaveCompletion>(GetSystemAllocationDomain(), completion) != OwnershipStatus::Ok)
    {
        return Fail(QStringLiteral("Free memory and retry."));
    }
    const Request request{context, draft, saved, QDeadlineTimer(timeoutMilliseconds), language, scope};
    GetFormatPool().start([completion, request]() {
        completion->Layout = ComputeLayout(request);
        completion->Finished.release();
    });
    // Both hosts return the outcome synchronously, including on close. Never pump a nested event
    // loop here: a second Save, project switch or edit must not re-enter either transaction.
    if (completion->Finished.tryAcquire(1, timeoutMilliseconds) == false || request.Deadline.hasExpired() == true)
    {
        return {{}, GetTimeoutWarning()};
    }
    return completion->Layout;
#endif
}

void PopulateShaderFormattingMenu(QMenu& inoutMenu, CodeLanguage language)
{
#if !defined(Q_OS_WASM)
    if (language != CodeLanguage::Lusl && language != CodeLanguage::Slang)
    {
        return;
    }
    QMenu* menu = inoutMenu.addMenu(language == CodeLanguage::Lusl ? QStringLiteral("Automatic formatting (LUSL)")
                                                                   : QStringLiteral("Automatic formatting (Slang)"));
    for (QChar character : {QLatin1Char(';'), QLatin1Char('}')})
    {
        const QString key = GetTriggerKey(language, character);
        QAction* action = menu->addAction(character == QLatin1Char(';') ? QStringLiteral("Format statement on ;")
                                                                        : QStringLiteral("Format block on }"));
        action->setCheckable(true);
        action->setChecked(QSettings().value(key, false).toBool());
        QObject::connect(action, &QAction::triggered, menu, [key](bool isChecked) {
            QSettings().setValue(key, isChecked);
        });
    }
    menu->addSection(QStringLiteral("Format on Save"));
    QActionGroup* group = new QActionGroup(menu);
    const QString prefix = GetPrefix(language);
    const auto add = [group, menu, prefix, language](const QString& label, SaveScope scope) {
        QAction* action = menu->addAction(label);
        group->addAction(action);
        action->setCheckable(true);
        action->setChecked(GetScope(language) == scope);
        QObject::connect(action, &QAction::triggered, menu, [scope, prefix]() {
            QSettings settings;
            settings.setValue(prefix + QStringLiteral("formatOnSave"), scope != SaveScope::Off);
            if (scope != SaveScope::Off)
            {
                settings.setValue(prefix + QStringLiteral("saveScope"), static_cast<int32>(scope));
            }
        });
    };
    add(QStringLiteral("Off"), SaveScope::Off);
    add(QStringLiteral("Modified regions"), SaveScope::Regions);
    add(QStringLiteral("Modified functions"), SaveScope::Functions);
    add(QStringLiteral("Entire document"), SaveScope::Document);
#else
    static_cast<void>(inoutMenu);
    static_cast<void>(language);
#endif
}

ShaderTyping::ShaderTyping(CodeEditor& inoutEditor,
                           CodeDocumentController& inoutDocument,
                           const ShaderFormatHost& host,
                           const CodeDocumentTab* tabOrNull,
                           QObject* parent)
#if defined(Q_OS_WASM)
    : QObject(parent)
{
    static_cast<void>(inoutEditor);
    static_cast<void>(inoutDocument);
    static_cast<void>(host);
    static_cast<void>(tabOrNull);
#else
    : QObject(parent), mEditor(inoutEditor), mDocument(inoutDocument), mHost(host), mTabOrNull(tabOrNull)
{
    constexpr int32 QUIET_MILLISECONDS = 35;
    mDebounce.setSingleShot(true);
    mDebounce.setInterval(QUIET_MILLISECONDS);
    connect(&mDebounce, &QTimer::timeout, this, &ShaderTyping::start);
    connect(&mEditor, &CodeEditor::ShaderCompositionStarted, this, &ShaderTyping::Cancel);
    connect(&mDocument, &CodeDocumentController::DraftTextChanged, this, &ShaderTyping::Cancel);
    connect(&mDocument, &CodeDocumentController::BindingChanged, this, &ShaderTyping::Cancel);
    connect(&mEditor, &CodeEditor::ShaderTerminatorTyped, this, [this](QChar typed) {
        Cancel();
        // Remember the keystroke even if the cursor moves. Convert to UTF-8 on the worker.
        const int32 caret = mEditor.textCursor().position();
        if (caret > 0)
        {
            mCharacter = typed;
            mPosition = caret - 1;
            mHasPending = true;
            mDebounce.start();
        }
    });
#endif
}

ShaderTyping::~ShaderTyping()
{
    Cancel();
}

void ShaderTyping::Cancel()
{
#if !defined(Q_OS_WASM)
    mCanPublish = false;
    if (mWatcherOrNull != nullptr)
    {
        mWatcherOrNull->cancel();
    }
    mHasPending = false;
    mDebounce.stop();
#endif
}

#if !defined(Q_OS_WASM)
void ShaderTyping::start()
{
    if (mHasPending == false || mWatcherOrNull != nullptr || mDocument.IsBound() == false ||
        mEditor.isReadOnly() == true)
    {
        return;
    }
    mHasPending = false;
    if (QSettings().value(GetTriggerKey(mEditor.GetLanguage(), mCharacter), false).toBool() == false)
    {
        return;
    }
    const CodeTextCapture capture = mDocument.Capture();
    const Request request{mHost.GetShaderFormatContext(mTabOrNull),
                          capture.Text,
                          {},
                          QDeadlineTimer(DEFAULT_FORMAT_TIMEOUT_MILLISECONDS),
                          mEditor.GetLanguage(),
                          SaveScope::Off,
                          mPosition,
                          true};
    QFutureWatcher<ShaderSaveLayout>* watcher = new QFutureWatcher<ShaderSaveLayout>(this);
    mWatcherOrNull = watcher;
    mCanPublish = true;
    connect(watcher, &QFutureWatcher<ShaderSaveLayout>::finished, this, [this, watcher, request, capture]() {
        watcher->deleteLater();
        mWatcherOrNull = nullptr;
        if (mCanPublish == true && watcher->isCanceled() == false && watcher->result().Replacement.isNull() == false &&
            request.Deadline.hasExpired() == false && mEditor.GetLanguage() == request.Language &&
            mDocument.IsBound() == true && mHost.GetShaderFormatContext(mTabOrNull) == request.Context)
        {
            const CodeTextEdit edit = MakeCodeTextEdit(capture.Text, watcher->result().Replacement);
            static_cast<void>(mDocument.ApplyWhitespaceEdits(capture.Identity, {&edit, 1}, true));
        }
        if (mHasPending == true && mDebounce.isActive() == false)
        {
            start();
        }
    });
    watcher->setFuture(QtConcurrent::run(&GetFormatPool(), [request](QPromise<ShaderSaveLayout>& inoutPromise) {
        inoutPromise.addResult(ComputeLayout(request, &inoutPromise));
    }));
}
#endif
} // namespace ludus::editor
