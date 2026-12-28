#include "internal/shader_formatting.h"

#include <ludus/foundation/base/core.h>

#include "internal/code_document_controller.h"
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_format_repair.h"
#include "internal/code_formatter.h"
#include "internal/slang_formatting.h"

#include <QFileDialog>
#include <QFileInfo>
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
      mTabOrNull(tabOrNull), mSlangFormatter(new CodeFormatter(inoutDocument, this))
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
}

ShaderFormatting::~ShaderFormatting() = default;

void ShaderFormatting::UpdateAvailability(bool isReady)
{
    const CodeLanguage language = mEditor.GetLanguage();
    // A request during a run stays pending, so a running formatter does not disable the command.
    const bool canFormat =
        language == CodeLanguage::Lusl || (language == CodeLanguage::Slang && CodeFormatter::IsAvailable() == true);
    mEditor.SetCanFormat(isReady == true && canFormat == true);
    mEditor.SetFormatSelectionUnavailableReason(
        isReady == true ? DescribeRangeFormatting(language)
                        : QStringLiteral("The source is still opening. Format it when its text has loaded."));
}

void ShaderFormatting::Cancel()
{
    mSlangFormatter->Cancel();
}

void ShaderFormatting::format(bool isSelection)
{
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
