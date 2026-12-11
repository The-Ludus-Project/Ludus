#include "internal/render_graph_shader_target_window.h"

#include <ludus/foundation/base/core.h>

#include "internal/code_editor.h"
#include "internal/code_navigation.h"
#include "internal/render_graph_shader_assistance.h"
#include "internal/render_graph_target_code.h"

#include <QComboBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace foundation;
constexpr int32 NO_OFFSET = -1;

/// The UTF-16 offset where 1-based `line` of `text` starts, or NO_OFFSET past its end.
int32 FindLineStart(const QString& text, int32 line)
{
    qsizetype offset = 0;
    for (int32 current = 1; current < line; ++current)
    {
        const qsizetype next = text.indexOf(QLatin1Char('\n'), offset);
        if (next < 0)
        {
            return NO_OFFSET;
        }
        offset = next + 1;
    }
    return static_cast<int32>(offset);
}
} // namespace

RenderGraphShaderTargetWindow::RenderGraphShaderTargetWindow(QWidget* parentOrNull)
    : QWidget(parentOrNull), mSummary(new QLabel(this)), mStatus(new QLabel(this)), mTargetChoice(new QComboBox(this)),
      mRefresh(new QPushButton(QStringLiteral("Refresh"), this)), mCode(new CodeEditor(this))
{
    setObjectName(QStringLiteral("shaderTargetWindow"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    QHBoxLayout* header = new QHBoxLayout;
    mSummary->setObjectName(QStringLiteral("shaderTargetSummary"));
    mSummary->setText(
        QStringLiteral("Run Target Code in a package shader to see the code its selected context compiles to."));
    mSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mSummary->setWordWrap(true);
    header->addWidget(mSummary, 1);
    mTargetChoice->setObjectName(QStringLiteral("shaderTargetChoice"));
    mTargetChoice->setAccessibleName(QStringLiteral("Target"));
    mTargetChoice->setToolTip(QStringLiteral("The target to compile to. SPIR-V is shown as assembly with its line "
                                             "information; the package must build the chosen target."));
    for (usize index = 0; index < RENDER_GRAPH_TARGET_COUNT; ++index)
    {
        const QString name = GetRenderGraphTargetName(index);
        mTargetChoice->addItem(GetRenderGraphTargetLabel(name), name);
    }
    header->addWidget(mTargetChoice);
    mRefresh->setObjectName(QStringLiteral("shaderTargetRefresh"));
    mRefresh->setToolTip(QStringLiteral("Compile the shader's current draft in its selected context again."));
    mRefresh->setEnabled(false);
    header->addWidget(mRefresh);
    layout->addLayout(header);
    mStatus->setObjectName(QStringLiteral("shaderTargetStatus"));
    mStatus->setWordWrap(true);
    mStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mStatus->hide();
    layout->addWidget(mStatus);
    mCode->setObjectName(QStringLiteral("shaderTargetCode"));
    mCode->setAccessibleName(QStringLiteral("Target code"));
    mCode->setReadOnly(true);
    mCode->SetLanguage(CodeLanguage::Cpp);
    mCode->setToolTip(QStringLiteral("Moving the caret here moves the shader's caret to the line's source. "
                                     "Double-click or Return opens a line's source, also in another file."));
    layout->addWidget(mCode, 1);
    connect(mRefresh, &QPushButton::clicked, this, [this]() { static_cast<void>(Refresh()); });
    connect(mTargetChoice, &QComboBox::currentIndexChanged, this, [this]() {
        // Metal is C++; WGSL and SPIR-V assembly have no grammar in the editor yet.
        mCode->SetLanguage(GetTarget() == QStringLiteral("metal") ? CodeLanguage::Cpp : CodeLanguage::PlainText);
        if (mAssistance.isNull() == false)
        {
            static_cast<void>(Refresh());
        }
    });
    connect(mCode, &QPlainTextEdit::cursorPositionChanged, this, &RenderGraphShaderTargetWindow::followTarget);
    mCode->installEventFilter(this);
    mCode->viewport()->installEventFilter(this);
}

void RenderGraphShaderTargetWindow::Show(RenderGraphShaderAssistance& inoutAssistance, CodeNavigation& inoutSource)
{
    for (const QMetaObject::Connection& connection : mConnections)
    {
        disconnect(connection);
    }
    mConnections.clear();
    mAssistance = &inoutAssistance;
    mSource = &inoutSource;
    CodeEditor& editor = inoutSource.GetEditor();
    mConnections.append(connect(&inoutAssistance,
                                &RenderGraphShaderAssistance::TargetCodeChanged,
                                this,
                                &RenderGraphShaderTargetWindow::showCode));
    mConnections.append(
        connect(&editor, &QPlainTextEdit::cursorPositionChanged, this, &RenderGraphShaderTargetWindow::followSource));
    // An edit makes the shown code stale; the window says so once the edit reaches the draft
    // (the editor reports the change before its host records the new revision).
    mConnections.append(connect(&editor,
                                &QPlainTextEdit::textChanged,
                                this,
                                &RenderGraphShaderTargetWindow::showCode,
                                Qt::QueuedConnection));
    mRefresh->setEnabled(true);
    inoutAssistance.RequestTargetCode(GetTarget());
    showCode();
    Q_EMIT Shown();
}

bool RenderGraphShaderTargetWindow::Refresh()
{
    if (mAssistance.isNull() == true)
    {
        showCode();
        return false;
    }
    mAssistance->RequestTargetCode(GetTarget());
    return true;
}

bool RenderGraphShaderTargetWindow::SelectTarget(const QString& name)
{
    const int32 index = mTargetChoice->findData(name);
    if (index < 0)
    {
        return false;
    }
    if (index == mTargetChoice->currentIndex())
    {
        return Refresh();
    }
    // The change handler compiles the followed source to the new target.
    mTargetChoice->setCurrentIndex(index);
    return mAssistance.isNull() == false;
}

QString RenderGraphShaderTargetWindow::GetTarget() const
{
    return mTargetChoice->currentData().toString();
}

void RenderGraphShaderTargetWindow::showCode()
{
    if (mAssistance.isNull() == true || mSource.isNull() == true)
    {
        mRefresh->setEnabled(false);
        mCode->SetLinkedLines({});
        report(QStringLiteral("The shader tab Target Code ran from has closed. Open the shader and run Target Code "
                              "again."));
        return;
    }
    const RenderGraphTargetCode& code = mAssistance->GetTargetCode();
    if (mCode->toPlainText() != code.Text)
    {
        mIsMovingCaret = true;
        mCode->ReplaceHostedText(code.Text);
        mIsMovingCaret = false;
    }
    const bool isPending = mAssistance->IsTargetCodePending();
    if (code.Text.isEmpty() == true)
    {
        mSummary->setText(isPending == true ? QStringLiteral("Compiling %1 to %2…")
                                                  .arg(mAssistance->GetFile(), GetRenderGraphTargetLabel(GetTarget()))
                                            : QStringLiteral("No target code for %1.").arg(mAssistance->GetFile()));
    }
    else
    {
        // Name the draft revision the code came from, so a stale or retained result says which one it shows.
        QString summary = QStringLiteral("%1 · draft r%2 · context %3 · %4 entry %5 · %6")
                              .arg(code.Source,
                                   QString::number(code.Revision),
                                   code.Context,
                                   code.Stage,
                                   code.Entry,
                                   GetRenderGraphTargetLabel(code.Target));
        if (code.LineMappingNote.isEmpty() == false)
        {
            summary += QStringLiteral(" · %1").arg(code.LineMappingNote);
        }
        if (isPending == true)
        {
            summary += QStringLiteral(" · compiling to %1…").arg(GetRenderGraphTargetLabel(GetTarget()));
        }
        mSummary->setText(summary);
    }
    const QString message = mAssistance->GetTargetCodeMessage();
    if (message.isEmpty() == true)
    {
        mStatus->clear();
        mStatus->hide();
    }
    else
    {
        report(message);
    }
    followSource();
}

void RenderGraphShaderTargetWindow::followSource()
{
    if (mAssistance.isNull() == true || mSource.isNull() == true || mAssistance->IsTargetCodeCurrent() == false)
    {
        mCode->SetLinkedLines({});
        return;
    }
    const QList<int32> lines = FindRenderGraphTargetLines(mAssistance->GetTargetCode(),
                                                          mAssistance->GetFile(),
                                                          mSource->GetEditor().textCursor().blockNumber() + 1);
    mCode->SetLinkedLines(lines);
    if (lines.isEmpty() == true || mIsMovingCaret == true)
    {
        return;
    }
    // Show the first generated line without following it back to the source.
    mIsMovingCaret = true;
    mCode->setTextCursor(QTextCursor(mCode->document()->findBlockByNumber(lines.first())));
    mCode->centerCursor();
    mIsMovingCaret = false;
}

void RenderGraphShaderTargetWindow::followTarget()
{
    if (mIsMovingCaret == true || mAssistance.isNull() == true || mSource.isNull() == true ||
        mAssistance->IsTargetCodeCurrent() == false)
    {
        return;
    }
    QString file;
    int32 line = 0;
    if (GetRenderGraphTargetSource(mAssistance->GetTargetCode(), mCode->textCursor().blockNumber(), file, line) ==
            false ||
        file != mAssistance->GetFile())
    {
        // Another source opens on activation; following the caret never switches tabs.
        return;
    }
    CodeEditor& editor = mSource->GetEditor();
    const QTextBlock block = editor.document()->findBlockByNumber(line - 1);
    if (block.isValid() == false)
    {
        return;
    }
    mIsMovingCaret = true;
    editor.setTextCursor(QTextCursor(block));
    editor.ensureCursorVisible();
    mIsMovingCaret = false;
}

bool RenderGraphShaderTargetWindow::ActivateGeneratedLine(int32 index)
{
    if (mAssistance.isNull() == true || mSource.isNull() == true)
    {
        showCode();
        return false;
    }
    if (mAssistance->IsTargetCodeCurrent() == false)
    {
        const QString message = mAssistance->GetTargetCodeMessage();
        report(message.isEmpty() == false ? message
                                          : QStringLiteral("No target code is shown yet. Refresh to compile it."));
        return false;
    }
    const RenderGraphTargetCode& code = mAssistance->GetTargetCode();
    QString file;
    int32 line = 0;
    if (GetRenderGraphTargetSource(code, index, file, line) == false)
    {
        const bool isMapped = index >= 0 && index < code.Lines.size() && code.Lines.at(index).File >= 0;
        report(isMapped == true
                   ? QStringLiteral("Generated line %1 comes from %2, which is not an editable package source.")
                         .arg(index + 1)
                         .arg(code.Files.at(code.Lines.at(index).File).Label)
                   : QStringLiteral("Generated line %1 has no source line.").arg(index + 1));
        return false;
    }
    CodeNavigationTarget target;
    target.Label = QStringLiteral("%1:%2").arg(file).arg(line);
    target.File = file;
    target.Text = mAssistance->GetDraftText(file);
    target.Start = FindLineStart(target.Text, line);
    target.End = target.Start;
    if (target.Start == NO_OFFSET)
    {
        report(QStringLiteral("%1 no longer has line %2. Refresh the target code.").arg(file).arg(line));
        return false;
    }
    if (file == mAssistance->GetFile() && mSource->RevealView() == false)
    {
        report(QStringLiteral("Cannot show the shader tab Target Code ran from. Open the shader again."));
        return false;
    }
    mIsMovingCaret = true;
    const bool isShown = mSource->Navigate(target);
    mIsMovingCaret = false;
    if (isShown == false)
    {
        report(QStringLiteral("Cannot open %1. Open it from the package and Refresh.").arg(target.Label));
        return false;
    }
    mStatus->clear();
    mStatus->hide();
    followSource();
    return true;
}

bool RenderGraphShaderTargetWindow::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == mCode->viewport() && event->type() == QEvent::MouseButtonDblClick)
    {
        const QMouseEvent* mouse = static_cast<QMouseEvent*>(event);
        static_cast<void>(ActivateGeneratedLine(mCode->cursorForPosition(mouse->position().toPoint()).blockNumber()));
        return true;
    }
    if (watched == mCode && event->type() == QEvent::KeyPress)
    {
        const QKeyEvent* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)
        {
            static_cast<void>(ActivateGeneratedLine(mCode->textCursor().blockNumber()));
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

CodeEditor& RenderGraphShaderTargetWindow::GetCodeView() const noexcept
{
    return *mCode;
}

QList<int32> RenderGraphShaderTargetWindow::GetLinkedLines() const
{
    return mCode->GetLinkedLines();
}

QString RenderGraphShaderTargetWindow::GetSummary() const
{
    return mSummary->text();
}

QString RenderGraphShaderTargetWindow::GetStatus() const
{
    return mStatus->text();
}

void RenderGraphShaderTargetWindow::report(const QString& message)
{
    mStatus->setText(message);
    mStatus->show();
}
} // namespace ludus::editor
