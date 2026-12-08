#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include "internal/code_literal_values.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QTextCursor>

QT_BEGIN_NAMESPACE
class QColorDialog;
QT_END_NAMESPACE

namespace ludus::editor
{
class CodeEditor;

/// Literal adjustment gestures of a code view (code editor M7, CE15): Alt+drag scrubbing of a
/// number literal and the color picker of a color constructor. Each gesture is one undo step:
/// its first edit breaks the undo group, and every later edit is a CodeEditKind::Adjust edit
/// that the document history merges into it. Every step is committed as it happens, so a
/// draft consumer such as Live Preview sees the value change while the gesture runs.
///
/// Before each edit the gesture checks that the text it wrote last is still at its place; if
/// anything else changed it, the gesture ends with Failed and writes nothing. GUI thread only;
/// owned by its CodeEditor.
class CodeLiteralAdjustment final : public QObject
{
    Q_OBJECT
public:
    explicit CodeLiteralAdjustment(CodeEditor& inoutEditor);

    /// Begin scrubbing the number literal at document `position`, with the pointer at `x`.
    /// False when the editor is read-only, another gesture runs, or no scrubbable literal is there.
    [[nodiscard]] bool BeginScrub(foundation::int32 position, foundation::int32 x);
    /// Write the literal for the pointer at `x`. A change of Shift or Control starts a new
    /// scrub from the current value, so the value does not jump.
    void MoveScrub(foundation::int32 x, Qt::KeyboardModifiers modifiers);
    /// End the scrub; the value written last stays.
    void EndScrub();
    [[nodiscard]] LUDUS_INLINE bool IsScrubbing() const noexcept
    {
        return mIsScrubbing;
    }

    /// Open the color picker for the color constructor that contains document `position`.
    /// Moving in the picker writes the color; OK keeps it and Cancel writes the original text
    /// back. False when the editor is read-only, another gesture runs, or no color is there.
    [[nodiscard]] bool PickColor(foundation::int32 position);
    /// The open picker, or null.
    [[nodiscard]] QColorDialog* GetPickerOrNull() const noexcept;

    /// Whether a scrub or a picker is running.
    [[nodiscard]] LUDUS_INLINE bool IsActive() const noexcept
    {
        return mIsActive;
    }

Q_SIGNALS:
    /// A gesture ended because its text changed under it; `message` names the next step.
    void Failed(const QString& message);

private:
    [[nodiscard]] bool begin(foundation::int32 start, const QString& text);
    bool apply(const QString& text);
    void finish();
    [[nodiscard]] bool findScrubLiteral(CodeNumberLiteral& outLiteral) const;
    void closePicker();

    CodeEditor& mEditor;
    /// The start of the edited span; it stays in place when text is inserted there.
    QTextCursor mStart;
    QString mOriginal;
    QString mCurrent;
    bool mIsActive = false;
    bool mHasApplied = false;
    bool mIsScrubbing = false;
    CodeNumberLiteral mScrubLiteral;
    foundation::int32 mScrubOrigin = 0;
    Qt::KeyboardModifiers mScrubModifiers;
    QPointer<QColorDialog> mPicker;
    /// The picker reported an accepted color; its finished signal then keeps the edit.
    bool mHasSelectedColor = false;
    QString mColorLine;
    CodeColorLiteral mColor;
    foundation::float64 mIntensity = 1;
};
} // namespace ludus::editor
