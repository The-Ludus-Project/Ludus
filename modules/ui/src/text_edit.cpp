#include <ludus/ui/text_edit.h>

#include <ludus/foundation/strings/grapheme.hpp>
#include <ludus/foundation/strings/utf8.hpp>

#include <string_view>

namespace ludus::ui
{
namespace
{
using foundation::FindGraphemeBoundaries;
using foundation::GraphemeBoundaries;
using foundation::StringStatus;
using foundation::Utf8View;

std::string_view GetStringView(foundation::BorrowedView<const char> bytes) noexcept
{
    return bytes.IsEmpty() == true ? std::string_view{} : std::string_view(bytes.GetDataOrNull(), bytes.GetSize());
}

bool TryValidateText(foundation::BorrowedView<const char> bytes, Utf8View& outText) noexcept
{
    if (bytes.IsValid() == false || bytes.GetSize() > TextEdit::MAXIMUM_BYTES)
    {
        return false;
    }
    const std::string_view view = GetStringView(bytes);
    usize errorOffset = 0;
    return foundation::ValidateUtf8(view, outText, errorOffset) == StringStatus::Ok &&
           foundation::ValidateCString(view) == StringStatus::Ok;
}

Utf8View GetValidated(std::string_view bytes) noexcept
{
    Utf8View text;
    usize errorOffset = 0;
    [[maybe_unused]] const StringStatus status = foundation::ValidateUtf8(bytes, text, errorOffset);
    LUDUS_ASSERT(status == StringStatus::Ok);
    return text;
}

bool IsGraphemeBoundary(Utf8View text, usize position) noexcept
{
    return FindGraphemeBoundaries(text, position).AtOrBefore == position;
}

usize GetSelectionStart(TextSelection selection) noexcept
{
    return selection.Anchor < selection.Caret ? selection.Anchor : selection.Caret;
}

usize GetSelectionEnd(TextSelection selection) noexcept
{
    return selection.Anchor > selection.Caret ? selection.Anchor : selection.Caret;
}
} // namespace

Status TextEdit::TrySetText(foundation::BorrowedView<const char> text) noexcept
{
    Utf8View validated;
    if (text.GetSize() > MAXIMUM_BYTES)
    {
        return Status::CapacityExceeded;
    }
    if (TryValidateText(text, validated) == false || mText.TryAssign(validated.GetView()) != StringStatus::Ok)
    {
        return Status::InvalidDescription;
    }
    mSelection = {text.GetSize(), text.GetSize()};
    CancelComposition();
    return Status::Ok;
}

foundation::BorrowedView<const char> TextEdit::GetText() const noexcept
{
    return {mText.GetData(), mText.GetSize()};
}

TextSelection TextEdit::GetSelection() const noexcept
{
    return mSelection;
}

Status TextEdit::TrySelect(TextSelection selection) noexcept
{
    if (mHasComposition == true)
    {
        return Status::InvalidState;
    }
    const Utf8View text = GetValidated(mText.GetView());
    if (IsGraphemeBoundary(text, selection.Anchor) == false || IsGraphemeBoundary(text, selection.Caret) == false)
    {
        return Status::InvalidDescription;
    }
    mSelection = selection;
    return Status::Ok;
}

Status TextEdit::TryEdit(TextEditCommand command, bool shouldExtendSelection) noexcept
{
    if (mHasComposition == true)
    {
        return Status::InvalidState;
    }
    const Utf8View text = GetValidated(mText.GetView());
    const usize start = GetSelectionStart(mSelection);
    const usize end = GetSelectionEnd(mSelection);
    usize position = mSelection.Caret;
    switch (command)
    {
        case TextEditCommand::SelectAll:
            mSelection = {0, mText.GetSize()};
            return Status::Ok;
        case TextEditCommand::DeletePrevious:
            return replace(
                {start == end && start != 0 ? FindGraphemeBoundaries(text, start - 1).AtOrBefore : start, end},
                {});
        case TextEditCommand::DeleteNext:
            return replace({start, start == end ? FindGraphemeBoundaries(text, end).Next : end}, {});
        case TextEditCommand::Previous:
            position = start != end && shouldExtendSelection == false ? start : position;
            if ((start == end || shouldExtendSelection == true) && position != 0)
            {
                position = FindGraphemeBoundaries(text, position - 1).AtOrBefore;
            }
            break;
        case TextEditCommand::Next:
            position =
                start != end && shouldExtendSelection == false ? end : FindGraphemeBoundaries(text, position).Next;
            break;
        case TextEditCommand::Start:
            position = 0;
            break;
        case TextEditCommand::End:
            position = mText.GetSize();
            break;
        default:
            return Status::InvalidDescription;
    }
    mSelection = {shouldExtendSelection == true ? mSelection.Anchor : position, position};
    return Status::Ok;
}

Status TextEdit::TryReplaceSelection(foundation::BorrowedView<const char> text) noexcept
{
    return mHasComposition == true ? Status::InvalidState : replace(mSelection, text);
}

Status TextEdit::TrySetComposition(foundation::BorrowedView<const char> marked, TextSelection selection) noexcept
{
    const usize retainedBytes = mText.GetSize() - (GetSelectionEnd(mSelection) - GetSelectionStart(mSelection));
    if (marked.GetSize() > MAXIMUM_BYTES - retainedBytes)
    {
        return Status::CapacityExceeded;
    }
    Utf8View validated;
    if (TryValidateText(marked, validated) == false || selection.Anchor > marked.GetSize() ||
        selection.Caret > marked.GetSize() ||
        foundation::FindPrecedingUtf8Boundary(validated, selection.Anchor) != selection.Anchor ||
        foundation::FindPrecedingUtf8Boundary(validated, selection.Caret) != selection.Caret ||
        mMarked.TryAssign(validated.GetView()) != StringStatus::Ok)
    {
        return Status::InvalidDescription;
    }
    mMarkedSelection = selection;
    mHasComposition = true;
    return Status::Ok;
}

TextComposition TextEdit::GetComposition() const noexcept
{
    return {mHasComposition, {mMarked.GetData(), mMarked.GetSize()}, mMarkedSelection};
}

Status TextEdit::TryCommitComposition(foundation::BorrowedView<const char> text) noexcept
{
    if (mHasComposition == false)
    {
        return Status::InvalidState;
    }
    const Status status = replace(mSelection, text);
    if (status == Status::Ok)
    {
        CancelComposition();
    }
    return status;
}

void TextEdit::CancelComposition() noexcept
{
    mHasComposition = false;
    mMarkedSelection = {};
    mMarked.Clear();
}

Status TextEdit::replace(TextSelection selection, foundation::BorrowedView<const char> bytes) noexcept
{
    const usize start = GetSelectionStart(selection);
    const usize end = GetSelectionEnd(selection);
    const std::string_view original = mText.GetView();
    if (bytes.GetSize() > MAXIMUM_BYTES - (original.size() - (end - start)))
    {
        return Status::CapacityExceeded;
    }
    Utf8View inserted;
    if (TryValidateText(bytes, inserted) == false)
    {
        return Status::InvalidDescription;
    }
    Buffer candidate;
    if (candidate.TryAssign(original.substr(0, start)) != StringStatus::Ok ||
        candidate.TryAppend(inserted.GetView()) != StringStatus::Ok ||
        candidate.TryAppend(original.substr(end)) != StringStatus::Ok)
    {
        return Status::CapacityExceeded;
    }
    const usize insertionEnd = start + bytes.GetSize();
    const GraphemeBoundaries boundary = FindGraphemeBoundaries(GetValidated(candidate.GetView()), insertionEnd);
    const usize caret = boundary.AtOrBefore == insertionEnd ? insertionEnd : boundary.Next;
    mText = candidate;
    mSelection = {caret, caret};
    return Status::Ok;
}
} // namespace ludus::ui
