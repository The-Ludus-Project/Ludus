#include "internal/token_text.hpp"

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/tooling/shader_language/limits.hpp>

namespace ludus::tooling::shader_language::internal
{
using foundation::uint32;

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the first token of a range, then the last.
uint32 GetTokenRangeBytes(const PreprocessResult& preprocessed, uint32 first, uint32 last) noexcept
{
    const foundation::Array<Token>& tokens = preprocessed.Tokens;
    if (first >= tokens.GetSize() || last >= tokens.GetSize())
    {
        return 0;
    }
    const Token& start = tokens[first];
    const Token& end = tokens[last];
    const bool isContiguous =
        start.IsSynthesized == false && end.IsSynthesized == false && start.ExpansionIndex == end.ExpansionIndex &&
        start.Location.FileIndex == end.Location.FileIndex && end.Location.ByteOffset >= start.Location.ByteOffset;
    return isContiguous == true ? end.Location.ByteOffset + end.SpellingSize - start.Location.ByteOffset : 0;
}

std::string_view SpellToken(foundation::BorrowedView<const shader_compiler::SourceFile> files,
                            std::string_view synthesized,
                            const Token& token) noexcept
{
    std::string_view storage;
    if (token.IsSynthesized == true)
    {
        storage = synthesized;
    }
    else if (token.Location.FileIndex < files.GetSize())
    {
        const shader_compiler::SourceFile& file = files[token.Location.FileIndex];
        if (file.Text.IsValid() == false)
        {
            return {};
        }
        storage = std::string_view(file.Text.GetDataOrNull(), file.Text.GetSize());
    }
    const foundation::usize offset = token.SpellingOffset;
    const foundation::usize size = token.SpellingSize;
    if (offset > storage.size() || size > storage.size() - offset)
    {
        return {};
    }
    return storage.substr(offset, size);
}

std::string_view TokenText::Spell(const Token& token) const noexcept
{
    return SpellToken(mFiles, GetSynthesized(), token);
}

TextOutcome TokenText::TryAppend(std::string_view text, foundation::uint32& outOffset) noexcept
{
    const foundation::usize offset = mSynthesized.GetSize();
    if (text.size() > MAX_SYNTHESIZED_BYTES - offset)
    {
        return TextOutcome::Limit;
    }
    if (mSynthesized.TryAddRange(foundation::BorrowedView<const char>(text.data(), text.size())) == false)
    {
        return TextOutcome::OutOfMemory;
    }
    outOffset = static_cast<foundation::uint32>(offset);
    return TextOutcome::Ok;
}
} // namespace ludus::tooling::shader_language::internal
