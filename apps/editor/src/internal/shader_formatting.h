#pragma once

#include "internal/lusl_formatting.h"

#include <QObject>
#include <QString>

QT_BEGIN_NAMESPACE
class QAction;
QT_END_NAMESPACE

namespace ludus::editor
{
class CodeDocumentController;
class CodeDocumentTab;
class CodeEditor;
class CodeFormatter;
class ShaderTyping;

/// Where one shader view's source lives and which tooling formats it. All paths are absolute.
struct ShaderFormatContext final
{
    [[nodiscard]] bool operator==(const ShaderFormatContext&) const = default;
    QString ProjectRoot; ///< Owning project; style files above it are ignored.
    QString SourcePath;  ///< Authored path, which need not exist yet.
    QString ToolingRoot; ///< Checkout or package that holds scripts/python/ludus_tools.
    QString PythonPath;  ///< Managed interpreter. Empty finds python3 on PATH.
};

/// Tells the formatting commands which file a view shows. GUI thread only.
class ShaderFormatHost
{
public:
    /// Read again for every request, because a view can change its file.
    /// @param tabOrNull The code tab of the view, or null for a view outside the code editor area.
    [[nodiscard]] virtual ShaderFormatContext GetShaderFormatContext(const CodeDocumentTab* tabOrNull) const = 0;

protected:
    ~ShaderFormatHost() = default;
};

/// @brief Format Document, Format Selection or Statement and Choose Formatter for one shader view.
///
/// The render-graph source view, its shader tabs and the shader files of the Project Explorer all use it, so
/// one source formats the same wherever it is open. LUSL runs in process; Slang runs the shared adapter
/// (PrepareSlangFormatter) without blocking. GUI thread only. The view, its controller, the style cache and
/// the host must outlive this object.
class ShaderFormatting final : public QObject
{
    Q_OBJECT
public:
    /// @param tabOrNull The code tab that shows `inoutEditor`, passed back to `host`, or null without one.
    ShaderFormatting(CodeEditor& inoutEditor,
                     CodeDocumentController& inoutDocument,
                     LuslFormatCache& inoutCache,
                     const ShaderFormatHost& host,
                     const CodeDocumentTab* tabOrNull = nullptr,
                     QObject* parentOrNull = nullptr);
    ~ShaderFormatting() override;

    /// Enable the commands that the view's language supports. Call after the language or readiness changes.
    /// @param isReady False while the view has no editable source.
    void UpdateAvailability(bool isReady = true);
    /// Stop a running Slang request and retain the source.
    void Cancel();
    /// Cancel typing and prepare a project file for the normal, synchronous save transaction.
    /// Returns a warning to show after the write, or an empty string on success.
    [[nodiscard]] QString PrepareSave(const QByteArray& saved);

Q_SIGNALS:
    /// The outcome of a command, or its progress, for the view's status area.
    void MessageChanged(const QString& message);

private:
    /// Format the statements at the cursors, or the document.
    void format(bool isSelection);
    void chooseFormatter();
    void inspectStyle();
    void requestSlang(bool isSelection);

    QAction* mInspectStyle;
    CodeEditor& mEditor;
    CodeDocumentController& mDocument;
    LuslFormatCache& mCache;
    const ShaderFormatHost& mHost;
    const CodeDocumentTab* mTabOrNull;
    CodeFormatter* mSlangFormatter;
    ShaderTyping* mTyping;
};

/// Formats the shader files that open in the code editor area without a render graph. GUI thread only.
class ShaderFileFormatting final : public QObject, private ShaderFormatHost
{
    Q_OBJECT
public:
    ShaderFileFormatting(const QString& toolingRoot, const QString& pythonPath, QObject* parentOrNull = nullptr);

    /// The project whose style files apply; empty closes it.
    void SetProjectRoot(const QString& root);
    /// Attach formatting to a tab of a LUSL or Slang file; other tabs are left alone. Lives with the tab.
    void Attach(CodeDocumentTab& inoutTab);

Q_SIGNALS:
    /// The outcome of a command in one of the tabs, or why its shortcut cannot run.
    void MessageChanged(const QString& message);

private:
    [[nodiscard]] ShaderFormatContext GetShaderFormatContext(const CodeDocumentTab* tabOrNull) const override;

    QString mProjectRoot;
    QString mToolingRoot;
    QString mPythonPath;
    LuslFormatCache mCache;
};
} // namespace ludus::editor
