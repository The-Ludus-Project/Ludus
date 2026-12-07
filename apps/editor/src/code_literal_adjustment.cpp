#include "internal/code_literal_adjustment.h"

#include <ludus/foundation/base/core.h>

#include "internal/code_editor.h"

#include <QColorDialog>
#include <QTextBlock>
#include <QTextDocument>

namespace ludus::editor
{
using foundation::int32;
using foundation::Move;

namespace
{
constexpr Qt::KeyboardModifiers SCRUB_MODIFIERS = Qt::ShiftModifier | Qt::ControlModifier;
} // namespace

CodeLiteralAdjustment::CodeLiteralAdjustment(CodeEditor& inoutEditor) : QObject(&inoutEditor), mEditor(inoutEditor) {}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a document position, then the pointer's viewport x.
bool CodeLiteralAdjustment::BeginScrub(int32 position, int32 x)
{
    if (mIsActive == true || mEditor.isReadOnly() == true)
    {
        return false;
    }
    const QTextBlock block = mEditor.document()->findBlock(position);
    CodeNumberLiteral literal;
    if (block.isValid() == false || FindCodeNumberLiteral(block.text(), position - block.position(), literal) == false)
    {
        return false;
    }
    if (begin(block.position() + literal.Start, block.text().mid(literal.Start, literal.End - literal.Start)) == false)
    {
        return false;
    }
    mIsScrubbing = true;
    mScrubLiteral = Move(literal);
    mScrubOrigin = x;
    mScrubModifiers = Qt::NoModifier;
    return true;
}

bool CodeLiteralAdjustment::findScrubLiteral(CodeNumberLiteral& outLiteral) const
{
    const QTextBlock block = mEditor.document()->findBlock(mStart.position());
    const int32 column = mStart.position() - block.position();
    CodeNumberLiteral literal;
    if (FindCodeNumberLiteral(block.text(), column, literal) == false || literal.Start != column)
    {
        return false;
    }
    outLiteral = Move(literal);
    return true;
}

void CodeLiteralAdjustment::MoveScrub(int32 x, Qt::KeyboardModifiers modifiers)
{
    if (mIsScrubbing == false)
    {
        return;
    }
    const Qt::KeyboardModifiers scrubModifiers = modifiers & SCRUB_MODIFIERS;
    if (scrubModifiers != mScrubModifiers)
    {
        // Continue from the value shown, at the new step size.
        CodeNumberLiteral literal;
        if (findScrubLiteral(literal) == false)
        {
            Q_EMIT Failed(QStringLiteral("The number changed while it was being dragged. Drag it again."));
            finish();
            return;
        }
        mScrubLiteral = Move(literal);
        mScrubOrigin = x;
        mScrubModifiers = scrubModifiers;
    }
    static_cast<void>(apply(ComputeScrubbedCodeNumber(mScrubLiteral, x - mScrubOrigin, mScrubModifiers)));
}

void CodeLiteralAdjustment::EndScrub()
{
    if (mIsScrubbing == true)
    {
        finish();
    }
}

bool CodeLiteralAdjustment::PickColor(int32 position)
{
    if (mIsActive == true || mEditor.isReadOnly() == true)
    {
        return false;
    }
    const QTextBlock block = mEditor.document()->findBlock(position);
    if (block.isValid() == false)
    {
        return false;
    }
    const QString line = block.text();
    const int32 column = position - block.position();
    for (const CodeColorLiteral& color : FindCodeColorLiterals(line))
    {
        if (color.Start <= column && column <= color.End)
        {
            if (begin(block.position() + color.Start, line.mid(color.Start, color.End - color.Start)) == false)
            {
                return false;
            }
            mColorLine = line;
            mColor = color;
            mIntensity = GetCodeColorIntensity(color);
            QColorDialog* picker = new QColorDialog(GetCodeColorDisplay(color, mIntensity), &mEditor);
            picker->setObjectName(QStringLiteral("codeColorPicker"));
            picker->setWindowTitle(QStringLiteral("Shader Color"));
            picker->setAttribute(Qt::WA_DeleteOnClose);
            picker->setOption(QColorDialog::ShowAlphaChannel,
                              color.ComponentCount == static_cast<int32>(MAX_CODE_COLOR_COMPONENTS));
            connect(picker, &QColorDialog::currentColorChanged, this, [this](const QColor& display) {
                static_cast<void>(apply(FormatCodeColorLiteral(mColorLine, mColor, display, mIntensity)));
            });
            // Accepting the native macOS panel reports the color, then finishes twice: Rejected while
            // the panel hides, then Accepted. Take the color from colorSelected and act on the first
            // finished signal only.
            connect(picker, &QColorDialog::colorSelected, this, [this](const QColor& display) {
                mHasSelectedColor = true;
                static_cast<void>(apply(FormatCodeColorLiteral(mColorLine, mColor, display, mIntensity)));
            });
            connect(picker, &QDialog::finished, this, [this, picker]() {
                disconnect(picker, nullptr, this, nullptr);
                if (mHasSelectedColor == false && mHasApplied == true)
                {
                    static_cast<void>(apply(mOriginal));
                }
                mPicker = nullptr;
                finish();
            });
            mPicker = picker;
            picker->open();
            return true;
        }
    }
    return false;
}

QColorDialog* CodeLiteralAdjustment::GetPickerOrNull() const noexcept
{
    return mPicker.data();
}

bool CodeLiteralAdjustment::begin(int32 start, const QString& text)
{
    if (mIsActive == true)
    {
        return false;
    }
    mStart = QTextCursor(mEditor.document());
    mStart.setPosition(start);
    mStart.setKeepPositionOnInsert(true);
    mOriginal = text;
    mCurrent = text;
    mIsActive = true;
    mHasApplied = false;
    mHasSelectedColor = false;
    // One cursor at the end of the literal; the gesture's history entry restores it.
    static_cast<void>(mEditor.GetMultiCursor().Collapse());
    QTextCursor caret(mEditor.document());
    caret.setPosition(start + static_cast<int32>(text.size()));
    mEditor.setTextCursor(caret);
    return true;
}

bool CodeLiteralAdjustment::apply(const QString& text)
{
    if (mIsActive == false)
    {
        return false;
    }
    if (text == mCurrent)
    {
        return true;
    }
    const int32 start = mStart.position();
    const int32 end = start + static_cast<int32>(mCurrent.size());
    QTextCursor range(mEditor.document());
    const bool isInDocument = end < mEditor.document()->characterCount();
    if (isInDocument == true)
    {
        range.setPosition(start);
        range.setPosition(end, QTextCursor::KeepAnchor);
    }
    if (isInDocument == false || range.selectedText() != mCurrent)
    {
        Q_EMIT Failed(QStringLiteral("The text of the literal changed during the adjustment, so nothing more was "
                                     "written. Start the adjustment again."));
        finish();
        return false;
    }
    if (mHasApplied == false)
    {
        // Typing just before the gesture must not join its undo step.
        Q_EMIT mEditor.EditBoundary();
    }
    mEditor.BeginEditOperation(CodeEditKind::Adjust);
    if (mHasApplied == true)
    {
        range.joinPreviousEditBlock();
    }
    else
    {
        range.beginEditBlock();
    }
    range.insertText(text);
    range.endEditBlock();
    QTextCursor caret(mEditor.document());
    caret.setPosition(start + static_cast<int32>(text.size()));
    mEditor.setTextCursor(caret);
    mEditor.EndEditOperation();
    mCurrent = text;
    mHasApplied = true;
    return true;
}

void CodeLiteralAdjustment::closePicker()
{
    QColorDialog* pickerOrNull = mPicker.data();
    mPicker = nullptr;
    if (pickerOrNull != nullptr)
    {
        disconnect(pickerOrNull, nullptr, this, nullptr);
        pickerOrNull->close();
    }
}

void CodeLiteralAdjustment::finish()
{
    if (mIsActive == false)
    {
        return;
    }
    if (mHasApplied == true)
    {
        // Later typing starts its own undo step.
        Q_EMIT mEditor.EditBoundary();
    }
    mIsActive = false;
    mIsScrubbing = false;
    mHasApplied = false;
    mHasSelectedColor = false;
    mStart = QTextCursor();
    closePicker();
}
} // namespace ludus::editor
