#pragma once

#include "internal/code_document_controller.h"
#include "internal/code_format_repair.h"

#include <QList>
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <QXmlStreamReader>
#if !defined(Q_OS_WASM)
#    include <QProcess>
#endif

namespace ludus::editor
{
#if !defined(Q_OS_WASM)
/// Stop a native tool and the adapter's child process group, on the process owner's thread.
void StopFormatterProcess(QProcess& inoutProcess);
/// Drain both native channels without allowing either buffer to exceed its transport budget.
[[nodiscard]] bool ReadFormatterOutput(QProcess& inoutProcess, QByteArray& inoutOutput, QByteArray& inoutErrors);
#endif

/// Default wall-clock deadline, in milliseconds, for one formatting request
/// (version probe, formatting and replacement decoding together).
inline constexpr foundation::int32 DEFAULT_FORMAT_TIMEOUT_MILLISECONDS = 10000;

/// Language/tool profile. Arguments are passed directly; never interpreted by a shell.
/// The first provider uses clang-format replacement XML; future scripting providers
/// can supply their own profile/decoder without changing document/history ownership.
struct CodeFormatterTool final
{
    QString Program;
    QStringList Arguments;
    /// Pinned MAJOR.MINOR.PATCH; newer releases of the same major are accepted.
    QString MinimumVersion;
    /// Interpreter arguments prepended to both version and formatting requests.
    QStringList PrefixArguments;
    /// Deadline in milliseconds for the whole request; must be positive. On
    /// expiry the process is stopped and the source is retained.
    foundation::int32 TimeoutMilliseconds = DEFAULT_FORMAT_TIMEOUT_MILLISECONDS;
    bool IsWholeText = false;
    /// Bytes written to the formatting process ahead of the source, such as a resolved style.
    QByteArray InputHeader{};
    /// Append the first line the tool wrote to standard error to a successful result's message.
    bool ShouldReportWarnings = false;
    /// The tool is the Slang adapter: it has verified that only whitespace and comment layout changed, so
    /// every cursor can keep its token.
    bool IsSlangAdapter = false;
    /// Publish only the statements at the cursors of the moment the request starts. Slang adapter only.
    bool IsSelection = false;
};

/// Replacement positions refer to the captured UTF-8 source, in ascending order.
struct CodeFormatReplacement final
{
    foundation::usize StartBytes = 0;
    foundation::usize RemovedBytes = 0;
    QByteArray Inserted;
};

/// Successful output owns all bytes. Identity is checked again at publication.
struct CodeFormatResult final
{
    CodeDocumentIdentity Identity;
    QByteArray Text;
    QList<CodeFormatReplacement> Replacements;
    [[nodiscard]] CodeTextSelection MapSelection(CodeTextSelection selection) const noexcept;
};

/// One bounded asynchronous native formatter process. GUI thread only. Never
/// opens/saves a source file; browser capability is explicitly unavailable.
/// Destruction cancels work; the document controller must outlive this object.
class CodeFormatter final : public QObject
{
    Q_OBJECT
public:
    explicit CodeFormatter(CodeDocumentController& inoutDocument, QObject* parentOrNull = nullptr);
    ~CodeFormatter() override;
    /// False if unavailable, unbound, already running or the tool's deadline is
    /// not positive. A successful launch
    /// reports completion through Finished; failure leaves the document untouched.
    [[nodiscard]] bool Start(const CodeFormatterTool& tool);
    /// Start the request, or keep it as the only pending request while another one runs. A newer request
    /// replaces the pending one. It starts after the active request finishes and formats the text of that
    /// moment. Each started request reports its own Finished.
    /// @return False if unavailable, unbound or the deadline is not positive; GetMessage() has the repair.
    [[nodiscard]] bool Request(const CodeFormatterTool& tool);
    /// Stop the active request, drop the pending one and retain the source.
    void Cancel();
    [[nodiscard]] bool IsRunning() const noexcept;
    [[nodiscard]] static bool IsAvailable() noexcept;
    [[nodiscard]] QString GetMessage() const;

Q_SIGNALS:
    void Finished(bool isSuccessful, const QString& message);
    /// A selection request was refused and its cursors have not moved since. Follows Finished, which carried
    /// the reason. The receiver shows the repair (ShowCodeFormatRepair).
    void RepairRequested(const CodeFormatRepair& repair);

private:
    enum class Phase : foundation::uint8
    {
        Idle,
        Version,
        Format,
        Decode,
        Stopping
    };
    void readOutput();
    void processFinished(foundation::int32 exitCode, bool hasCrashed);
    void decodeSlice();
    void decodeWholeText();
    void publish();
    void publishSelection();
    /// Apply the whole result. Cursors keep their tokens where the change allows it.
    [[nodiscard]] CodeEditStatus applyReplacements();
    /// The first warning of the tool, with a leading space, or nothing.
    [[nodiscard]] QString describeWarning() const;
    void finish(bool isSuccessful, const QString& message);
    [[nodiscard]] bool canStart(const CodeFormatterTool& tool);
    void stopProcess();
    CodeDocumentController& mDocument;
    CodeFormatterTool mTool;
    CodeFormatterTool mPendingTool;
    bool mHasPendingTool = false;
    CodeTextCapture mCapture;
    /// Cursors when the request started; empty for a whole document.
    QList<CodeTextSelection> mSelections;
    CodeFormatResult mResult;
    QByteArray mOutput;
    QByteArray mErrors;
    QString mMessage;
    QXmlStreamReader mReader;
    QTimer mTimeout;
    QTimer mDecodeTimer;
    Phase mPhase = Phase::Idle;
    foundation::usize mCopiedBytes = 0;
    bool mHasRoot = false;
    bool mHasClosedRoot = false;
#if !defined(Q_OS_WASM)
    QProcess mProcess;
#endif
};

/// Pinned C and C++ formatting profile; sourcePath locates the authored style file. Slang goes through
/// PrepareSlangFormatter, whose adapter protects the constructs that C++ reads differently.
[[nodiscard]] CodeFormatterTool MakeNativeCodeFormatter(const QString& program, const QString& sourcePath);
/// Finds the configured host tool without installation or other side effects.
[[nodiscard]] QString FindShaderFormatter();
/// Pinned StyLua profile, with style discovery starting at the source path.
[[nodiscard]] CodeFormatterTool MakeLuauFormatter(const QString& program, const QString& sourcePath);
} // namespace ludus::editor
