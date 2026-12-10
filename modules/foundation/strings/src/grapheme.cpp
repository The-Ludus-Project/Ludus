#include <ludus/foundation/strings/grapheme.hpp>

#include "internal/utf8_sequence.hpp"

namespace ludus::foundation
{
namespace
{
// Thanks to Josh Hadley and the Unicode Consortium, Unicode Standard Annex #29,
// Unicode Text Segmentation, revision 47, §3.1.1 (https://www.unicode.org/reports/tr29/tr29-47.html).
// The rule order and Unicode 17.0.0 properties implement default extended grapheme clusters.
enum class GraphemeBreak : uint8
{
    Other,
    CarriageReturn,
    LineFeed,
    Control,
    Extend,
    Joiner,
    RegionalIndicator,
    Prepend,
    SpacingMark,
    Leading,
    Vowel,
    Trailing,
    LeadingVowel,
    LeadingVowelTrailing,
};

enum class IndicBreak : uint8
{
    Other,
    Consonant,
    Linker,
    Extend,
};

enum class EmojiBreak : uint8
{
    Other,
    Pictographic,
};

template <typename Property>
struct PropertyRange final
{
    uint32 First;
    uint32 Last;
    Property Value;
};

#include "internal/grapheme_tables.inc"

template <typename Property, usize Count>
Property FindProperty(const PropertyRange<Property> (&ranges)[Count], uint32 scalar) noexcept
{
    usize first = 0;
    usize last = Count;
    while (first < last)
    {
        const usize middle = first + (last - first) / 2;
        const PropertyRange<Property>& range = ranges[middle];
        if (scalar < range.First)
        {
            last = middle;
        }
        else if (scalar > range.Last)
        {
            first = middle + 1;
        }
        else
        {
            return range.Value;
        }
    }
    return Property::Other;
}

GraphemeBreak GetGraphemeBreak(uint32 scalar) noexcept
{
    constexpr uint32 FIRST_HANGUL_SYLLABLE = 0xAC00;
    constexpr uint32 LAST_HANGUL_SYLLABLE = 0xD7A3;
    constexpr uint32 HANGUL_TRAILING_COUNT = 28;
    if (scalar >= FIRST_HANGUL_SYLLABLE && scalar <= LAST_HANGUL_SYLLABLE)
    {
        return (scalar - FIRST_HANGUL_SYLLABLE) % HANGUL_TRAILING_COUNT == 0 ? GraphemeBreak::LeadingVowel
                                                                             : GraphemeBreak::LeadingVowelTrailing;
    }
    return FindProperty(GRAPHEME_BREAKS, scalar);
}

bool IsControl(GraphemeBreak property) noexcept
{
    return property == GraphemeBreak::Control || property == GraphemeBreak::CarriageReturn ||
           property == GraphemeBreak::LineFeed;
}

bool JoinsHangul(GraphemeBreak previous, GraphemeBreak current) noexcept
{
    return (previous == GraphemeBreak::Leading &&
            (current == GraphemeBreak::Leading || current == GraphemeBreak::Vowel ||
             current == GraphemeBreak::LeadingVowel || current == GraphemeBreak::LeadingVowelTrailing)) ||
           ((previous == GraphemeBreak::LeadingVowel || previous == GraphemeBreak::Vowel) &&
            (current == GraphemeBreak::Vowel || current == GraphemeBreak::Trailing)) ||
           ((previous == GraphemeBreak::LeadingVowelTrailing || previous == GraphemeBreak::Trailing) &&
            current == GraphemeBreak::Trailing);
}

struct GraphemeHistory final
{
    GraphemeBreak Previous = GraphemeBreak::Other;
    bool HasPictographic = false;
    bool HasEmojiJoiner = false;
    bool HasIndicConsonant = false;
    bool HasIndicLinker = false;
    bool HasOddRegionalCount = false;

    [[nodiscard]] bool HasBoundary(GraphemeBreak current, IndicBreak indic, EmojiBreak emoji) const noexcept
    {
        if (Previous == GraphemeBreak::CarriageReturn && current == GraphemeBreak::LineFeed)
        {
            return false;
        }
        if (IsControl(Previous) || IsControl(current))
        {
            return true;
        }
        if (JoinsHangul(Previous, current) || current == GraphemeBreak::Extend || current == GraphemeBreak::Joiner ||
            current == GraphemeBreak::SpacingMark || Previous == GraphemeBreak::Prepend)
        {
            return false;
        }
        if (indic == IndicBreak::Consonant && HasIndicLinker == true)
        {
            return false;
        }
        if (emoji == EmojiBreak::Pictographic && HasEmojiJoiner == true)
        {
            return false;
        }
        return current != GraphemeBreak::RegionalIndicator || HasOddRegionalCount == false;
    }

    void Consume(GraphemeBreak current, IndicBreak indic, EmojiBreak emoji) noexcept
    {
        HasEmojiJoiner = current == GraphemeBreak::Joiner && HasPictographic == true;
        HasPictographic =
            emoji == EmojiBreak::Pictographic || (current == GraphemeBreak::Extend && HasPictographic == true);
        if (indic == IndicBreak::Linker)
        {
            HasIndicLinker = HasIndicConsonant;
        }
        else if (indic != IndicBreak::Extend)
        {
            HasIndicConsonant = indic == IndicBreak::Consonant;
            HasIndicLinker = false;
        }
        HasOddRegionalCount = current == GraphemeBreak::RegionalIndicator && HasOddRegionalCount == false;
        Previous = current;
    }
};
} // namespace

GraphemeBoundaries FindGraphemeBoundaries(Utf8View text, usize offset) noexcept
{
    const std::string_view bytes = text.GetView();
    if (offset >= bytes.size())
    {
        return {bytes.size(), bytes.size()};
    }
    GraphemeHistory history;
    GraphemeBoundaries boundaries{0, bytes.size()};
    for (usize index = 0; index < bytes.size();)
    {
        const detail::Utf8Sequence sequence = detail::ScanUtf8Sequence(bytes, index);
        const uint32 scalar = detail::DecodeUtf8Sequence(bytes, index, sequence.Length);
        const GraphemeBreak current = GetGraphemeBreak(scalar);
        const IndicBreak indic = FindProperty(INDIC_BREAKS, scalar);
        const EmojiBreak emoji = FindProperty(EMOJI_BREAKS, scalar);
        if (index != 0 && history.HasBoundary(current, indic, emoji))
        {
            if (index > offset)
            {
                boundaries.Next = index;
                break;
            }
            boundaries.AtOrBefore = index;
        }
        history.Consume(current, indic, emoji);
        index += sequence.Length;
    }
    return boundaries;
}
} // namespace ludus::foundation
