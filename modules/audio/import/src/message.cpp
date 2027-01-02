#include <ludus/audio/source_import/message.h>

#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::audio::source_import
{
namespace
{
using namespace ludus::foundation;
constexpr uint64 DECIMAL_RADIX = 10;
/// Digits in the largest uint64, 18446744073709551615.
constexpr usize MAX_DECIMAL_DIGITS = 20;
} // namespace

ImportMessage& ImportMessage::Append(std::string_view text) noexcept
{
    (void)mText.TryAppend(text);
    return *this;
}

ImportMessage& ImportMessage::AppendNumber(uint64 value) noexcept
{
    StaticArray<char, MAX_DECIMAL_DIGITS> digits{};
    usize begin = digits.GetSize();
    do
    {
        digits[--begin] = static_cast<char>('0' + value % DECIMAL_RADIX);
        value /= DECIMAL_RADIX;
    } while (value != 0);
    return Append({digits.GetData() + begin, digits.GetSize() - begin});
}
} // namespace ludus::audio::source_import
