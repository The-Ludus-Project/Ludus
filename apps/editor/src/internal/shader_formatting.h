#pragma once

#include "internal/lusl_formatting.h"

#include <QObject>
#include <QString>

#include <functional>

namespace ludus::editor
{
class CodeDocumentController;
class CodeDocumentTab;
class CodeEditor;
class CodeFormatter;

/// Where one shader view's source lives and which tooling formats it. All paths are absolute.
struct ShaderFormatContext final
{
    QString ProjectRoot; ///< Owning project; style files above it are ignored.
    QString SourcePath;  ///< Authored path, which need not exist yet.
    QString ToolingRoot; ///< Checkout or package that holds scripts/python/ludus_tools.
    QString PythonPath;  ///< Managed interpreter. Empty finds python3 on PATH.
};

/// @brief Format Document, Format Selection or Statement and Choose Formatter for one shader view.
///
/// The render-graph source view, its shader tabs and the shader files of the Project Explorer all use it, so
/// one source formats the same wherever it is open. LUSL runs in process; Slang runs the shared adapter
/// (PrepareSlangFormatter) without blocking. GUI thread only. The view, its controller and the style cache
/// must outlive this object.
class ShaderFormatting final : public QObject
{
    Q_OBJECT
public:
    /// @param getContext Read again for every request, so a view can change its file.
    ShaderFormatting(CodeEditor& inoutEditor,
                     CodeDocumentController& inoutDocument,
                     LuslFormatCache& inoutCache,
                     std::function<ShaderFormatContext()> getContext,
                     QObject* parentOrNull = nullptr);
    ~ShaderFormatting() override;

    /// Enable the commands that the view's language supports. Call after the language or readiness changes.
    /// @param isReady False while the view has no editable source.
    void UpdateAvailability(bool isReady = true);
    /// Stop a running Slang request and retain the source.
    void Cancel();

Q_SIGNALS:
    /// The outcome of a command, or its progress, for the view's status area.
    void MessageChanged(const QString& message);

private:
    /// Format the statements at the cursors, or the document.
    void format(bool isSelection);
    void chooseFormatter();
    void requestSlang(bool isSelection);

    CodeEditor& mEditor;
    CodeDocumentController& mDocument;
    LuslFormatCache& mCache;
    std::function<ShaderFormatContext()> mGetContext;
    CodeFormatter* mSlangFormatter;
};

/// Formats the shader files that open in the code editor area without a render graph. GUI thread only.
class ShaderFileFormatting final : public QObject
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
    QString mProjectRoot;
    QString mToolingRoot;
    QString mPythonPath;
    LuslFormatCache mCache;
};
} // namespace ludus::editor
