#pragma once

#include "player_render_script.h"

#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/platform/hosted_surface.h>

#include <string_view>

namespace ludus::first_person
{
/// Development reports of render scripts (RS6). In the Editor's viewport they become debug text rows. A
/// standalone player writes them to its log only on request. Shipping payloads carry no reports.
class PlayerRenderText final : public RenderLogicText
{
public:
    /// Remove the rows of the previous target and send later reports to a new one.
    /// @param channelOrNull The Editor's viewport, borrowed until the next call. Null for a standalone player.
    /// @param generation Nonzero World activation, shared with the World's other debug text.
    /// @param shouldLog Whether reports also go to the log.
    void
    SetTarget(platform::HostedSurfaceChannel* channelOrNull, foundation::uint64 generation, bool shouldLog) noexcept;
    /// Send one report if its value changed.
    void Write(std::string_view operation,
               std::string_view label,
               foundation::uint32 ordinal,
               const foundation::float64* valueOrNull) noexcept override;

private:
    static constexpr foundation::usize MAX_ROWS = 32;
    static constexpr foundation::usize MAX_NAME_BYTES = 64;

    /// The last value of one report.
    struct Row final
    {
        foundation::StaticString<MAX_NAME_BYTES> Operation;
        foundation::uint32 Ordinal = 0;
        foundation::float64 Value = 0;
        bool HasValue = false;
    };

    platform::HostedSurfaceChannel* mChannelOrNull = nullptr;
    foundation::uint64 mGeneration = 1;
    foundation::FixedArray<Row, MAX_ROWS> mRows;
    bool mShouldLog = false;
    bool mHasReportedLimit = false;
};
} // namespace ludus::first_person
