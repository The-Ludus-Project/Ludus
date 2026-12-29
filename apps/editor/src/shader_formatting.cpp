#include "internal/shader_formatting.h"

#include <ludus/foundation/base/core.h>

#include "internal/automatic_shader_format.h"
#include "internal/code_document_controller.h"
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_format_repair.h"
#include "internal/code_formatter.h"
#include "internal/code_text.h"
#include "internal/slang_formatting.h"

#include "internal/code_keymap.h"
#include "internal/editor_commands.h"
#include "internal/shader_format_result.h"
#include "internal/shader_style_inspector.h"
#include "internal/shader_style_preview.h"

#include <QAction>
#include <QDialog>
#include <QFileDialog>
#include <QFileInfo>
#include <QKeySequence>
#include <QSettings>

namespace ludus::editor
{
using namespace foundation;

ShaderFormatting::ShaderFormatting(CodeEditor& inoutEditor,
                                   CodeDocumentController& inoutDocument,
                                   LuslFormatCache& inoutCache,
                                   const ShaderFormatHost& host,
                                   const CodeDocumentTab* tabOrNull,
                                   QObject* parentOrNull)
    : QObject(parentOrNull), mEditor(inoutEditor), mDocument(inoutDocument), mCache(inoutCache), mHost(host),
      mTabOrNull(tabOrNull), mSlangFormatter(new CodeFormatter(inoutDocument, this)),
      mTyping(new ShaderTyping(inoutEditor, inoutDocument, host, tabOrNull, this))
{
    connect(&mEditor, &CodeEditor::FormatRequested, this, [this]() { format(false); });
    connect(&mEditor, &CodeEditor::FormatSelectionRequested, this, [this]() { format(true); });
    connect(&mEditor, &CodeEditor::ChooseFormatterRequested, this, &ShaderFormatting::chooseFormatter);
    connect(mSlangFormatter, &CodeFormatter::Finished, this, [this](bool, const QString& message) {
        Q_EMIT MessageChanged(message);
    });
    connect(mSlangFormatter, &CodeFormatter::RepairRequested, this, [this](const CodeFormatRepair& repair) {
        ShowCodeFormatRepair(mEditor, mDocument, repair);
    });
    mInspectStyle = new QAction(QStringLiteral("Shader Formatting…"), this);
    mInspectStyle->setObjectName(QString::fromLatin1(SHADER_STYLE_COMMAND_ID));
    mInspectStyle->setShortcut(QKeySequence(CodeKeymap().ResolveShortcut(mInspectStyle->objectName())));
    mInspectStyle->setShortcutContext(Qt::WidgetShortcut);
    mInspectStyle->setEnabled(false);
    mEditor.addAction(mInspectStyle);
    connect(mInspectStyle, &QAction::triggered, this, &ShaderFormatting::inspectStyle);
}

ShaderFormatting::~ShaderFormatting() = default;

void ShaderFormatting::UpdateAvailability(bool isReady)
{
    const CodeLanguage language = mEditor.GetLanguage();
    // A request during a run stays pending, so a running formatter does not disable the command.
    const bool canFormat =
        language == CodeLanguage::Lusl || (language == CodeLanguage::Slang && CodeFormatter::IsAvailable() == true);
    mInspectStyle->setEnabled(isReady == true && canFormat == true);
    mEditor.SetCanFormat(isReady == true && canFormat == true);
    mEditor.SetFormatSelectionUnavailableReason(
        isReady == true ? DescribeRangeFormatting(language)
                        : QStringLiteral("The source is still opening. Format it when its text has loaded."));
}

void ShaderFormatting::Cancel()
{
    mTyping->Cancel();
    mSlangFormatter->Cancel();
}

QString ShaderFormatting::PrepareSave(const QByteArray& saved)
{
    Cancel();
    const CodeTextCapture capture = mDocument.Capture();
    const ShaderSaveLayout layout =
        PrepareShaderSave(mEditor.GetLanguage(), mHost.GetShaderFormatContext(mTabOrNull), capture.Text, saved);
    if (layout.Replacement.isNull() == false)
    {
        const CodeTextEdit edit = MakeCodeTextEdit(capture.Text, layout.Replacement);
        if (mDocument.ApplyWhitespaceEdits(capture.Identity, {&edit, 1}, true) != CodeEditStatus::Ok)
        {
            return QStringLiteral("Saved without formatting. Check the source size and run Format Document.");
        }
    }
    return layout.Warning;
}

void ShaderFormatting::format(bool isSelection)
{
    mTyping->Cancel();
    if (mEditor.isReadOnly() == true)
    {
        Q_EMIT MessageChanged(QStringLiteral("This source is read-only. Open the editable source to format it."));
        return;
    }
    if (mEditor.GetLanguage() != CodeLanguage::Lusl)
    {
        requestSlang(isSelection);
        return;
    }
    // LUSL formats in process with the compiler library's formatter.
    const ShaderFormatContext context = mHost.GetShaderFormatContext(mTabOrNull);
    Q_EMIT MessageChanged(isSelection == true
                              ? FormatLuslSelection(mEditor, mDocument, context.ProjectRoot, context.SourcePath, mCache)
                              : FormatLuslDocument(mDocument, context.ProjectRoot, context.SourcePath, mCache));
}

void ShaderFormatting::requestSlang(bool isSelection)
{
    const ShaderFormatContext context = mHost.GetShaderFormatContext(mTabOrNull);
    const SlangFormatRequest request =
    {
        .ProjectRoot = context.ProjectRoot,
        .SourcePath = context.SourcePath,
        .ClangFormat = FindShaderFormatter(),
        .ToolingRoot = context.ToolingRoot,
        .PythonPath = context.PythonPath,
        .IsSelection = isSelection,
    };
    CodeFormatterTool tool;
    QString message;
    if (PrepareSlangFormatter(request, mCache, tool, message) == true)
    {
        static_cast<void>(mSlangFormatter->Request(tool));
        message = mSlangFormatter->GetMessage();
    }
    Q_EMIT MessageChanged(message);
}

void ShaderFormatting::inspectStyle()
{
    const ShaderFormatContext context = mHost.GetShaderFormatContext(mTabOrNull);
    ShaderStyleInput input;
    input.Paths =
    {
        .ProjectRoot = context.ProjectRoot,
        .SourcePath = context.SourcePath,
        .ClangFormat = FindShaderFormatter(),
        .ToolingRoot = context.ToolingRoot,
        .PythonPath = context.PythonPath,
    };
    input.IsSlang = mEditor.GetLanguage() == CodeLanguage::Slang;
    input.Source = mDocument.Capture().Text;
    input.Selections = MakeFormatSpans(mDocument.CaptureSelectionSet());
    input.Selections.removeIf([](const tooling::shader_language::FormatSpan& span) { return span.Size == 0; });
    QDialog* dialog = CreateShaderStyleInspector(input, mEditor);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(&mDocument, &CodeDocumentController::DraftTextChanged, dialog, &QDialog::reject);
    connect(&mDocument, &CodeDocumentController::BindingChanged, dialog, &QDialog::reject);
    dialog->open();
}

void ShaderFormatting::chooseFormatter()
{
    const QString program =
        QFileDialog::getOpenFileName(&mEditor, QStringLiteral("Choose clang-format executable"), FindShaderFormatter());
    if (program.isEmpty() == false)
    {
        QSettings().setValue(QStringLiteral("codeEditor/clangFormat"), program);
    }
}

ShaderFileFormatting::ShaderFileFormatting(const QString& toolingRoot, const QString& pythonPath, QObject* parentOrNull)
    : QObject(parentOrNull), mToolingRoot(toolingRoot), mPythonPath(pythonPath)
{
}

void ShaderFileFormatting::SetProjectRoot(const QString& root)
{
    // Style files are found relative to the project, so both sides need one spelling of a linked folder.
    mProjectRoot = root.isEmpty() == true ? QString() : QFileInfo(root).canonicalFilePath();
}

ShaderFormatContext ShaderFileFormatting::GetShaderFormatContext(const CodeDocumentTab* tabOrNull) const
{
    // Every view this service attaches is a tab, so a missing one has no file to name.
    return ShaderFormatContext
    {
        .ProjectRoot = mProjectRoot,
        .SourcePath = tabOrNull == nullptr ? QString() : QFileInfo(tabOrNull->GetPath()).canonicalFilePath(),
        .ToolingRoot = mToolingRoot,
        .PythonPath = mPythonPath,
    };
}

void ShaderFileFormatting::Attach(CodeDocumentTab& inoutTab)
{
    CodeEditor& editor = inoutTab.GetEditor();
    if (editor.GetLanguage() != CodeLanguage::Lusl && editor.GetLanguage() != CodeLanguage::Slang)
    {
        return;
    }
    ShaderFormatting* formatting =
        new ShaderFormatting(editor, inoutTab.GetController(), mCache, *this, &inoutTab, &inoutTab);
    connect(formatting, &ShaderFormatting::MessageChanged, this, &ShaderFileFormatting::MessageChanged);
    connect(&editor, &CodeEditor::UnavailableCommandRequested, this, &ShaderFileFormatting::MessageChanged);
    connect(&inoutTab, &CodeDocumentTab::OpeningFinished, formatting, [formatting]() {
        formatting->UpdateAvailability();
    });
    formatting->UpdateAvailability(inoutTab.IsOpening() == false);
}
} // namespace ludus::editor
