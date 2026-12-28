#include "internal/failure.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>

#include <string_view>

namespace ludus::runtime::world_data::internal
{
namespace
{
/// Digits of the largest 64-bit count.
constexpr usize MAX_COUNT_DIGITS = 20;
constexpr usize DECIMAL_BASE = 10;

/// Append text to a message. Text that does not fit is cut, because the status still names the category.
void AppendText(content::MessageText& inoutMessage, std::string_view text) noexcept
{
    for (const char letter : text)
    {
        if (inoutMessage.Length == content::MAX_MESSAGE_BYTES)
        {
            return;
        }
        inoutMessage.Data[inoutMessage.Length++] = letter;
    }
}

void AppendCount(content::MessageText& inoutMessage, usize count) noexcept
{
    foundation::StaticArray<char, MAX_COUNT_DIGITS> digits{};
    usize first = MAX_COUNT_DIGITS;
    do
    {
        digits[--first] = static_cast<char>('0' + count % DECIMAL_BASE);
        count /= DECIMAL_BASE;
    } while (count != 0);
    AppendText(inoutMessage, {digits.GetData() + first, MAX_COUNT_DIGITS - first});
}
} // namespace

// A cause always precedes its subject.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
WorldDataStatus
Fail(WorldDataError& outError, WorldDataStatus status, std::string_view message, std::string_view entity) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    outError.Status = status;
    outError.Entity = {};
    outError.HasElement = false;
    outError.Message = {};
    // A cause that does not fit is dropped. The status still names the category.
    (void)outError.Entity.Set(entity);
    (void)outError.Message.Set(message);
    return status;
}

WorldDataStatus FailBound(WorldDataError& outError,
                          WorldDataStatus status,
                          const ExceededBound& bound,
                          std::string_view entity) noexcept
{
    (void)Fail(outError, status, {}, entity);
    AppendCount(outError.Message, bound.Required);
    AppendText(outError.Message, " ");
    AppendText(outError.Message, bound.What);
    AppendText(outError.Message, " exceed the bound of ");
    AppendCount(outError.Message, bound.Allowed);
    AppendText(outError.Message, ". ");
    AppendText(outError.Message, bound.Repair);
    return status;
}

WorldDataStatus FailMemory(WorldDataError& outError) noexcept
{
    return Fail(outError, WorldDataStatus::OutOfMemory, "Free memory and retry the World Data extraction");
}
} // namespace ludus::runtime::world_data::internal
