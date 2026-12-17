#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>

#include "checkpoint_layout.h"

// Thanks to Brian Burg, Richard Bailey, Amy J. Ko and Michael D. Ernst,
// "Interactive Record/Replay for Web Application Debugging", UIST 2013, for
// recording only the nondeterministic inputs of a run, with enough decisions to
// check a replay against it. The sample records input edges at the game boundary
// and each door decision; it does not record a full execution history.

namespace ludus::sample
{
/// Kinds of Play trace entries.
enum class TraceKind : foundation::uint8
{
    /// HeldActions changed at an Update; Frame and HeldActions are set.
    Edge,
    /// A debugger interact request reached the first door after Frame; Amount is set.
    Interact,
    /// An invocation completed; Tick, Door, the door's Interactions and Applied, and the request are set.
    Decision,
};

/// One Play trace entry. Fields that its kind does not name stay 0.
struct TraceEvent
{
    TraceKind Kind = TraceKind::Edge;
    foundation::uint64 Frame = 0;
    foundation::uint64 HeldActions = 0;
    foundation::uint64 Amount = 0;
    foundation::uint64 Tick = 0;
    foundation::uint64 Door = 0;
    foundation::uint64 Interactions = 0;
    foundation::uint64 Applied = 0;
    foundation::uint64 RequestOperation = 0;
    foundation::uint64 RequestStatus = 0;
};

/// Values of a decision entry: tick, door, interactions, applied commands, request operation and status.
inline constexpr foundation::usize TRACE_DECISION_FIELDS = 6;
/// Entries one trace keeps; it fits one script-debug reply.
inline constexpr foundation::usize MAX_TRACE_EVENTS = 48;

/// @brief Bounded trace of one game generation's Play inputs and door decisions, for an editor capture.
///
/// It keeps the first MAX_TRACE_EVENTS entries and counts the rest as dropped, which makes a capture incomplete.
/// A trace starts when the generation's door state is created, restarted or restored from a checkpoint.
struct PlayTrace
{
    foundation::StaticArray<TraceEvent, MAX_TRACE_EVENTS> Events = {};
    foundation::usize Count = 0;
    foundation::uint64 Dropped = 0;
    /// FrameIndex of the last Update the trace saw.
    foundation::uint64 LastFrame = 0;
    /// Whether the trace starts from a restored checkpoint rather than the initial door state.
    bool IsRestored = false;
    foundation::uint64 InitialTick = 0;
    foundation::StaticArray<foundation::uint64, DOOR_COUNT> InitialInteractions = {};
    foundation::StaticArray<foundation::uint64, DOOR_COUNT> InitialApplied = {};

    /// Appends an entry, or counts it as dropped when the trace is full.
    void Append(const TraceEvent& event) noexcept
    {
        if (Count == Events.GetSize())
        {
            ++Dropped;
            return;
        }
        Events[Count] = event;
        ++Count;
    }
};
} // namespace ludus::sample
