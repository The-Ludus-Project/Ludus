#include "internal/fix_builder.hpp"

namespace ludus::tooling::shader_language::internal
{
using foundation::uint32;

bool FixBuilder::isEditable(uint32 token) const noexcept
{
    if (token == NO_TOKEN || token >= mInput.Tokens.GetSize())
    {
        return false;
    }
    const Token& spelled = mInput.Tokens[token];
    return spelled.IsSynthesized == false && spelled.ExpansionIndex == NO_EXPANSION &&
           spelled.Location.FileIndex < mRequest.Files.GetSize();
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters): a token, a byte offset and a byte count.
void FixBuilder::addEdit(uint32 token, uint32 offset, uint32 removed, std::string_view text) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    if (mFix.EditCount >= MAX_FIX_EDITS || text.size() > FixText::GetCapacity())
    {
        mIsValid = false;
        return;
    }
    TextEdit& edit = mFix.Edits[mFix.EditCount];
    edit.FileIndex = mInput.Tokens[token].Location.FileIndex;
    edit.ByteOffset = offset;
    edit.RemovedBytes = removed;
    if (edit.Inserted.TryAssign(text) != foundation::StringStatus::Ok)
    {
        mIsValid = false;
        return;
    }
    ++mFix.EditCount;
}

void FixBuilder::InsertBefore(uint32 token, std::string_view text) noexcept
{
    if (isEditable(token) == false)
    {
        mIsValid = false;
        return;
    }
    addEdit(token, mInput.Tokens[token].SpellingOffset, 0, text);
}

void FixBuilder::InsertAfter(uint32 token, std::string_view text) noexcept
{
    if (isEditable(token) == false)
    {
        mIsValid = false;
        return;
    }
    const Token& spelled = mInput.Tokens[token];
    addEdit(token, spelled.SpellingOffset + spelled.SpellingSize, 0, text);
}

void FixBuilder::Replace(uint32 token, std::string_view text) noexcept
{
    if (isEditable(token) == false)
    {
        mIsValid = false;
        return;
    }
    const Token& spelled = mInput.Tokens[token];
    addEdit(token, spelled.SpellingOffset, spelled.SpellingSize, text);
}

void FixBuilder::Remove(uint32 token) noexcept
{
    if (isEditable(token) == false)
    {
        mIsValid = false;
        return;
    }
    const Token& spelled = mInput.Tokens[token];
    const foundation::BorrowedView<const char> text = mRequest.Files[spelled.Location.FileIndex].Text;
    uint32 removed = spelled.SpellingSize;
    const foundation::usize next = static_cast<foundation::usize>(spelled.SpellingOffset) + removed;
    if (next < text.GetSize() && text[next] == ' ')
    {
        ++removed;
    }
    addEdit(token, spelled.SpellingOffset, removed, {});
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the ends of a token range, in order.
void FixBuilder::RemoveRange(uint32 first, uint32 last) noexcept
{
    if (first > last || isEditable(first) == false)
    {
        mIsValid = false;
        return;
    }
    const Token& start = mInput.Tokens[first];
    const foundation::BorrowedView<const char> text = mRequest.Files[start.Location.FileIndex].Text;
    uint32 end = start.SpellingOffset + start.SpellingSize;
    for (uint32 token = first + 1; token <= last; ++token)
    {
        if (isEditable(token) == false || mInput.Tokens[token].Location.FileIndex != start.Location.FileIndex ||
            mInput.Tokens[token].SpellingOffset < end)
        {
            mIsValid = false;
            return;
        }
        for (uint32 i = end; i < mInput.Tokens[token].SpellingOffset; ++i)
        {
            if (text[i] != ' ' && text[i] != '\t' && text[i] != '\r' && text[i] != '\n')
            {
                mIsValid = false;
                return;
            }
        }
        end = mInput.Tokens[token].SpellingOffset + mInput.Tokens[token].SpellingSize;
    }
    addEdit(first, start.SpellingOffset, end - start.SpellingOffset, {});
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the ends of a token range, in order.
void FixBuilder::RemoveRangeAndLeadingSpace(uint32 first, uint32 last) noexcept
{
    RemoveRange(first, last);
    if (mIsValid == false)
    {
        return;
    }
    TextEdit& edit = mFix.Edits[mFix.EditCount - 1];
    const foundation::BorrowedView<const char> text = mRequest.Files[edit.FileIndex].Text;
    while (edit.ByteOffset > 0 && (text[edit.ByteOffset - 1] == ' ' || text[edit.ByteOffset - 1] == '\t'))
    {
        --edit.ByteOffset;
        ++edit.RemovedBytes;
    }
}
} // namespace ludus::tooling::shader_language::internal
