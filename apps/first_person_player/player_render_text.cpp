#include "player_render_text.h"

#include <ludus/foundation/logging/debug_text.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>

namespace ludus::first_person
{
using namespace foundation;
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_RENDER_TEXT, "FirstPersonRenderText");
/// Each row is one debug text owner. The World's behaviors use the owners from 1 up.
constexpr uint64 FIRST_OWNER = uint64{1} << 32U; // ludus-style: magic-number half of the owner range
constexpr std::string_view ROW_KEY = "value";
constexpr uint8 UTF8_CONTINUATION_MASK = 0xc0;
constexpr uint8 UTF8_CONTINUATION = 0x80;

/// The longest prefix that fits without cutting a UTF-8 sequence.
[[nodiscard]] std::string_view Shorten(std::string_view text, usize limit) noexcept
{
    if (text.size() <= limit)
    {
        return text;
    }
    usize size = limit;
    while (size > 0 && (static_cast<uint8>(text[size]) & UTF8_CONTINUATION_MASK) == UTF8_CONTINUATION)
    {
        --size;
    }
    return text.substr(0, size);
}

[[nodiscard]] BorrowedView<const char> AsView(std::string_view text) noexcept
{
    return {text.data(), text.size()};
}
} // namespace

void PlayerRenderText::SetTarget(platform::HostedSurfaceChannel* channelOrNull,
                                 uint64 generation,
                                 bool shouldLog) noexcept
{
    if (mChannelOrNull != nullptr)
    {
        for (usize row = 0; row < mRows.GetSize(); ++row)
        {
            logging::DebugTextSink retiring({ .Owner = FIRST_OWNER + row, .Generation = mGeneration });
            retiring.Retire();
            // A closed viewport has removed its rows already.
            static_cast<void>(mChannelOrNull->SendDebugText(retiring.GetUpdates()[0]));
        }
    }
    mRows.Clear();
    mChannelOrNull = channelOrNull;
    mGeneration = generation;
    mShouldLog = shouldLog;
    mHasReportedLimit = false;
}

void PlayerRenderText::Write(std::string_view operation,
                             std::string_view label,
                             uint32 ordinal,
                             const float64* valueOrNull) noexcept
{
    if (mChannelOrNull == nullptr && mShouldLog == false)
    {
        return;
    }
    const std::string_view name = Shorten(operation, MAX_NAME_BYTES);
    usize index = 0;
    while (index < mRows.GetSize() && (mRows[index].Ordinal != ordinal || mRows[index].Operation.GetView() != name))
    {
        ++index;
    }
    const bool isNew = index == mRows.GetSize();
    if (isNew == true)
    {
        Row added;
        added.Ordinal = ordinal;
        if (added.Operation.TryAssign(name) != StringStatus::Ok || mRows.TryAdd(added) == false)
        {
            if (mHasReportedLimit == false)
            {
                LUDUS_LOG_WARN(LOG_RENDER_TEXT,
                               "Only {} render script reports are shown. Report fewer values.",
                               MAX_ROWS);
                mHasReportedLimit = true;
            }
            return;
        }
    }
    Row& row = mRows[index];
    const float64 value = valueOrNull != nullptr ? *valueOrNull : 0;
    if (isNew == false && row.HasValue == (valueOrNull != nullptr) && row.Value == value)
    {
        return;
    }
    row.Value = value;
    row.HasValue = valueOrNull != nullptr;
    if (mShouldLog == true)
    {
        LUDUS_LOG_INFO(LOG_RENDER_TEXT, "[render-text] {} {} {} {}", operation, ordinal, label, value);
    }
    if (mChannelOrNull == nullptr)
    {
        return;
    }
    logging::DebugTextSink sink({ .Owner = FIRST_OWNER + index, .Generation = mGeneration });
    const std::string_view title = Shorten(label.empty() == true ? operation : label, logging::DEBUG_NAME_BYTES);
    const logging::DebugValue shown = valueOrNull != nullptr ? logging::DebugValue{ .Number = value }
                                                             : logging::DebugValue
                                                             {
                                                                 .Kind = logging::DebugValueKind::Text,
                                                                 .Text = AsView("reported"),
                                                             };
    if (sink.Watch(AsView(ROW_KEY), AsView(title), shown) == true)
    {
        // The Editor drops rows it cannot show and reports the loss there.
        static_cast<void>(mChannelOrNull->SendDebugText(sink.GetUpdates()[0]));
    }
}
} // namespace ludus::first_person
