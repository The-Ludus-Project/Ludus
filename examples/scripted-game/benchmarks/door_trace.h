#pragma once

// Replay of a captured Play trace. qualify.py turns a capture into one HeldActions
// value per Update frame; both replay targets deliver those frames from a fresh
// generation and print every door decision, which qualify.py compares with the
// capture and the reviewer's expectation.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>

#include <cstring>

#include "door_input.h"
#include "door_replay.h"
#include "play_trace.h"

namespace ludus::s7::door
{
/// Largest number of Update frames one captured trace replays.
inline constexpr foundation::usize MAX_TRACE_FRAMES = 4096;
/// Largest HeldActions value a trace frame carries: the interact, second-door and lock bits.
inline constexpr foundation::uint32 MAX_TRACE_HELD_ACTIONS =
    sample::INTERACT_ACTION | sample::SECOND_DOOR_ACTION | sample::LOCK_ACTION;
/// Largest number of decisions one replay reports; a replay with more fails rather than truncating.
inline constexpr foundation::usize MAX_TRACE_DECISIONS = 256;

/// Per-frame HeldActions of a captured trace.
struct TraceFrames
{
    foundation::StaticArray<foundation::uint8, MAX_TRACE_FRAMES> HeldActions = {};
    foundation::usize Count = 0;
};

/// @brief Parses one decimal digit per frame, each at most MAX_TRACE_HELD_ACTIONS.
/// @return false for an empty, overlong or malformed trace; outFrames is then unspecified.
[[nodiscard]] inline bool TryParseTraceFrames(const char* text, TraceFrames& outFrames) noexcept
{
    const foundation::usize length = std::strlen(text);
    if (length == 0 || length > MAX_TRACE_FRAMES)
    {
        return false;
    }
    for (foundation::usize i = 0; i < length; ++i)
    {
        if (text[i] < '0' || static_cast<foundation::uint32>(text[i] - '0') > MAX_TRACE_HELD_ACTIONS)
        {
            return false;
        }
        outFrames.HeldActions[i] = static_cast<foundation::uint8>(text[i] - '0');
    }
    outFrames.Count = length;
    return true;
}

/// One completed door invocation of a trace replay.
struct TraceDecision
{
    foundation::uint64 Tick = 0;
    foundation::uint64 Door = 0;
    /// The decided door's interactions and applied commands after the invocation.
    foundation::uint64 Interactions = 0;
    foundation::uint64 Applied = 0;
    /// Door request of the invocation, 0 when it made none, and its CommandStatus.
    foundation::uint64 RequestOperation = 0;
    foundation::uint64 RequestStatus = 0;
};

/// Decisions of one trace replay, in completion order.
struct TraceReplay
{
    foundation::StaticArray<TraceDecision, MAX_TRACE_DECISIONS> Decisions = {};
    foundation::usize Count = 0;

    [[nodiscard]] bool Append(const TraceDecision& decision) noexcept
    {
        if (Count == Decisions.GetSize())
        {
            return false;
        }
        Decisions[Count] = decision;
        ++Count;
        return true;
    }
};

/// Writes `{"frames":n,"decisions":[[tick,door,interactions,applied,request,status],...]}`.
inline void WriteTraceReplay(const TraceFrames& frames, const TraceReplay& replay) noexcept
{
    WriteText("{\"frames\":");
    WriteNumber(frames.Count);
    WriteText(",\"decisions\":[");
    for (foundation::usize i = 0; i < replay.Count; ++i)
    {
        const TraceDecision& decision = replay.Decisions[i];
        WriteText(i == 0 ? "[" : ",[");
        const foundation::StaticArray<foundation::uint64, sample::TRACE_DECISION_FIELDS> values = {{
            decision.Tick,
            decision.Door,
            decision.Interactions,
            decision.Applied,
            decision.RequestOperation,
            decision.RequestStatus,
        }};
        for (foundation::usize j = 0; j < values.GetSize(); ++j)
        {
            if (j != 0)
            {
                WriteText(",");
            }
            WriteNumber(values[j]);
        }
        WriteText("]");
    }
    WriteText("]}");
}
} // namespace ludus::s7::door
