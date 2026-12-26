#include "internal/name_style.hpp"

#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::tooling::shader_language::internal
{
using foundation::uint32;
using foundation::usize;
/// Case-insensitive Levenshtein distance between two bounded identifier spellings.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): edit distance is symmetric in its two strings.
[[nodiscard]] uint32 EditDistanceIgnoreCase(std::string_view left, std::string_view right) noexcept
{
    if (left.size() > MAX_SUGGESTION_LENGTH || right.size() > MAX_SUGGESTION_LENGTH)
    {
        return static_cast<uint32>(MAX_SUGGESTION_LENGTH + 1);
    }
    foundation::StaticArray<uint32, MAX_SUGGESTION_LENGTH + 1> previous{};
    foundation::StaticArray<uint32, MAX_SUGGESTION_LENGTH + 1> current{};
    for (usize j = 0; j <= right.size(); ++j)
    {
        previous[j] = static_cast<uint32>(j);
    }
    for (usize i = 1; i <= left.size(); ++i)
    {
        current[0] = static_cast<uint32>(i);
        const char leftChar = ToLower(left[i - 1]);
        for (usize j = 1; j <= right.size(); ++j)
        {
            const uint32 substitutionCost = leftChar == ToLower(right[j - 1]) ? 0U : 1U;
            const uint32 deletion = previous[j] + 1U;
            const uint32 insertion = current[j - 1] + 1U;
            const uint32 substitution = previous[j - 1] + substitutionCost;
            uint32 best = deletion < insertion ? deletion : insertion;
            if (substitution < best)
            {
                best = substitution;
            }
            current[j] = best;
        }
        previous = current;
    }
    return previous[right.size()];
}
} // namespace ludus::tooling::shader_language::internal
