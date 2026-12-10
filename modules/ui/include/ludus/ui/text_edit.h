#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>

#include <ludus/foundation/strings/static_string.hpp>

#include <ludus/ui/context.h>

namespace ludus::ui
{
/// Directed selection measured in UTF-8 bytes, with equal ends for a caret.
struct TextSelection final
{
    usize Anchor = 0; ///< Fixed end of an extended selection.
    usize Caret = 0;  ///< Moving end of a selection.
};

/// Native composition preview, separate from the committed value.
struct TextComposition final
{
    bool IsActive = false; ///< A composition session is in progress, even when its preview is empty.
    foundation::BorrowedView<const char> Text; ///< Counted UTF-8; valid until the next edit or destruction.
    TextSelection Selection;                   ///< Selection in the preview in UTF-8 bytes, on scalar boundaries.
};

/// Editing commands in logical string order. The platform may set a visual bidi selection explicitly.
enum class TextEditCommand : uint8
{
    Previous,       ///< Move toward the preceding grapheme boundary.
    Next,           ///< Move toward the following grapheme boundary.
    Start,          ///< Move to the first byte.
    End,            ///< Move to the end of the value.
    SelectAll,      ///< Select the entire value.
    DeletePrevious, ///< Delete the selection or preceding grapheme.
    DeleteNext,     ///< Delete the selection or following grapheme.
};

/// Bounded text and composition state for one game-owned field. Does not allocate.
/// Drive from ordered host text events. Keep logical UTF-8 order for bidi shaping and submission.
/// Failed operations preserve committed text, selection and composition.
class TextEdit final
{
public:
    /// Byte budget for the field's committed text, or text including an active preview in place of its selection.
    static constexpr usize MAXIMUM_BYTES = 384;

    /// Copy valid UTF-8 without embedded zeroes, put the caret at end, and cancel pending composition.
    [[nodiscard]] Status TrySetText(foundation::BorrowedView<const char> text) noexcept;
    /// Borrow the committed value until the next edit or destruction.
    [[nodiscard]] foundation::BorrowedView<const char> GetText() const noexcept;
    /// Selection in the committed value, on extended grapheme cluster boundaries.
    [[nodiscard]] TextSelection GetSelection() const noexcept;
    /// Set an explicit grapheme-aligned selection. InvalidState during composition.
    [[nodiscard]] Status TrySelect(TextSelection selection) noexcept;
    /// Move or edit the committed selection. Motion extends from the anchor when requested.
    /// InvalidState during composition.
    [[nodiscard]] Status TryEdit(TextEditCommand command, bool shouldExtendSelection = false) noexcept;
    /// Replace the committed selection with plain text, advancing the caret past its resulting grapheme.
    /// InvalidState during composition. An empty replacement deletes the selection.
    [[nodiscard]] Status TryReplaceSelection(foundation::BorrowedView<const char> text) noexcept;
    /// Start or update an IME preview over the current selection. Preview selection uses UTF-8 scalar boundaries.
    [[nodiscard]] Status TrySetComposition(foundation::BorrowedView<const char> marked,
                                           TextSelection selection) noexcept;
    /// Borrow the composition preview and its own selection for rendering or semantic presentation.
    [[nodiscard]] TextComposition GetComposition() const noexcept;
    /// Commit the platform's final candidate over the original selection exactly once.
    /// InvalidState when no composition is active.
    [[nodiscard]] Status TryCommitComposition(foundation::BorrowedView<const char> text) noexcept;
    /// Drop the preview; the original value and selection remain available.
    void CancelComposition() noexcept;

private:
    using Buffer = foundation::StaticString<MAXIMUM_BYTES>;
    [[nodiscard]] Status replace(TextSelection selection, foundation::BorrowedView<const char> bytes) noexcept;
    Buffer mText;
    Buffer mMarked;
    TextSelection mSelection;
    TextSelection mMarkedSelection;
    bool mHasComposition = false;
};
} // namespace ludus::ui
