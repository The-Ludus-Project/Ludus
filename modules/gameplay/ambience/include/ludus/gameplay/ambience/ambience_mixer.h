#pragma once

// Mixes the ambience zones of a World for one listener. The mixer decides, it does not play: it names the cues that
// should have a voice and their gains, and a playback adapter reports what the audio device did. The same positions,
// conditions and reports always give the same decisions, on every host. The contract is
// docs/architecture/world-building.md#spatial-ambience-zones-wb10-implemented.

#include <ludus/foundation/base/core.h>

#include <ludus/content/ambience/ambience_zones.h>
#include <ludus/content/content.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <string_view>

namespace ludus::gameplay::ambience
{
using namespace ludus::foundation;

/// Voices the zones of one World may hold together. The audio system streams four voices, and the World's own loop
/// uses one.
inline constexpr uint32 MAX_AMBIENCE_ZONE_VOICES = 3;
/// Gain below which a cue is silent.
inline constexpr float64 AMBIENCE_AUDIBLE_GAIN = 0.001;
/// Seconds a silent cue keeps its voice, so that turning back continues the loop instead of starting it again.
inline constexpr uint32 AMBIENCE_IDLE_HOLD_SECONDS = 5;
/// How much louder a waiting cue must be before it takes the voice of a playing one.
inline constexpr float64 AMBIENCE_PREEMPTION_RATIO = 1.25;
/// Most events kept until ClearEvents.
inline constexpr usize MAX_AMBIENCE_EVENTS = 256;

/// @brief What a cue is doing.
enum class AmbienceCueState : uint8
{
    Silent,      ///< No zone needs it and it holds no voice.
    Waiting,     ///< A zone needs it, but every voice is still held by another cue.
    Starting,    ///< It was given a voice; the adapter has not reported the start yet.
    Playing,     ///< Its loop runs at Gain.
    Releasing,   ///< Its loop runs silently or fades out and may continue without a new start.
    Unavailable, ///< The adapter could not play it. It is not tried again until the mixer is reset or configured.
};
/// Display spelling of a cue state, for example "Playing".
[[nodiscard]] std::string_view GetAmbienceCueStateName(AmbienceCueState state) noexcept;

/// @brief What changed for a cue.
enum class AmbienceEventKind : uint8
{
    Start,       ///< The adapter must start the loop from its beginning, silently.
    Restore,     ///< A releasing loop is needed again and continues where it is.
    Release,     ///< The loop is no longer needed, or lost its voice to a louder cue, and fades out.
    Stop,        ///< The adapter must stop the loop.
    Deny,        ///< A zone needs the cue, but every voice is held by a louder one.
    Unavailable, ///< The adapter could not play the cue.
};
/// Display spelling of an event kind, for example "Start".
[[nodiscard]] std::string_view GetAmbienceEventName(AmbienceEventKind kind) noexcept;

/// @brief One change, in the order it happened.
struct AmbienceEvent final
{
    uint64 Tick = 0;                                   ///< Mixer tick of the change.
    AmbienceEventKind Kind = AmbienceEventKind::Start; ///< What changed.
    uint32 Cue = 0;                                    ///< Index into GetCues().
    /// Whether both fields are equal.
    [[nodiscard]] friend bool operator==(const AmbienceEvent&, const AmbienceEvent&) noexcept = default;
};

/// @brief Where the listener is, and the time and weather there.
struct AmbienceListener final
{
    math::Vector3d PositionWorld{};                     ///< The listening character's head, never a debug camera.
    content::ambience::AmbienceConditions Conditions{}; ///< Time and weather at the listener.
};

/// @brief One zone's part in the mix.
struct AmbienceZoneMix final
{
    uint32 Zone = 0;          ///< Index of the zone in the configured document.
    uint32 Cue = 0;           ///< Index into GetCues(); AMBIENCE_NO_CUE for a silent zone.
    float64 Coverage = 0;     ///< Shape coverage at the listener.
    float64 HourLevel = 0;    ///< Time of day factor.
    float64 WeatherLevel = 0; ///< Weather factor.
    float64 Share = 0;        ///< Power share after priorities and overlap, before fades, in [0, 1].
    float64 Level = 0;        ///< Share that is heard now, after fades.
};
/// Cue index of a zone that is silent on purpose.
inline constexpr uint32 AMBIENCE_NO_CUE = 0xffffffffU;

/// @brief One cue's part in the mix. Zones that bind the same cue share one voice.
struct AmbienceCueMix final
{
    content::ResourceId Cue{};                         ///< AudioContent music ID.
    AmbienceCueState State = AmbienceCueState::Silent; ///< What the cue is doing.
    float64 TargetGain = 0;                            ///< Gain the zones ask for at this position.
    float64 Gain = 0;                                  ///< Gain to play now; zero until the adapter reports a start.
    uint32 Priority = 0;                               ///< Highest priority among the zones that ask for it.
    uint32 IdleTicks = 0;                              ///< Ticks spent silent while holding a voice.

    /// Whether the cue is meant to be heard: it plays, or its start was requested.
    [[nodiscard]] LUDUS_INLINE bool IsSounding() const noexcept
    {
        return State == AmbienceCueState::Starting || State == AmbienceCueState::Playing;
    }
    /// Whether the cue holds one of the zone voices.
    [[nodiscard]] LUDUS_INLINE bool HasVoice() const noexcept
    {
        return IsSounding() == true || State == AmbienceCueState::Releasing;
    }
};

/// @brief Decides which zone cues play for one listener. Not thread safe; call it from the simulation loop.
///
/// Zones compose from the highest priority down. Zones of one priority share the listener in proportion to their
/// coverage, and never add up to more than one. What a priority covers is taken from the priorities below it, except
/// for each zone's Transmission. Shares are powers, so a cue's gain is the square root of its share: a crossfade
/// between two unrelated loops keeps its loudness.
class AmbienceMixer final
{
public:
    /// Create a mixer without zones.
    AmbienceMixer() noexcept = default;

    /// @brief Replace the zones and forget every voice. The adapter must stop its voices first.
    /// @param zones Zones that pass ValidateAmbienceZones; copied. Zones that are not heard are ignored.
    /// @param voiceLimit Voices the zones may hold, in [1, MAX_AMBIENCE_ZONE_VOICES].
    /// @param ticksPerSecond Positive rate at which Advance is called.
    /// @return False, leaving the mixer unchanged, for invalid arguments or when storage cannot be allocated.
    [[nodiscard]] bool
    TryConfigure(const content::ambience::AmbienceZones& zones, uint32 voiceLimit, uint32 ticksPerSecond) noexcept;
    /// @brief Forget every voice and unavailable cue, as when a session restarts. Keeps the zones.
    ///
    /// Emits Stop for each held voice. The tick returns to zero and pending events are kept.
    void Reset() noexcept;
    /// @brief Compute the mix one tick later. Do not call it while the session is paused.
    void Advance(const AmbienceListener& listener) noexcept;

    /// @brief The adapter started a cue's loop at gain zero. Ignored unless the cue is Starting.
    void ReportStarted(usize cue) noexcept;
    /// @brief The adapter cannot play a cue. Frees its voice; the cue stays silent until Reset or TryConfigure.
    void ReportUnavailable(usize cue) noexcept;

    /// Zones that are heard, in document order. Valid until the next TryConfigure.
    [[nodiscard]] LUDUS_INLINE BorrowedView<const AmbienceZoneMix> GetZones() const noexcept
    {
        return mZoneMixes.AsView();
    }
    /// Distinct cues in ascending ID order. Valid until the next TryConfigure.
    [[nodiscard]] LUDUS_INLINE BorrowedView<const AmbienceCueMix> GetCues() const noexcept
    {
        return {mCues.GetData(), mCues.GetSize()};
    }
    /// The configured zones, without those that are not heard.
    [[nodiscard]] LUDUS_INLINE const content::ambience::AmbienceZones& GetConfiguredZones() const noexcept
    {
        return mZones;
    }
    /// Voices held now.
    [[nodiscard]] uint32 GetVoiceCount() const noexcept;
    /// Ticks since the last TryConfigure or Reset.
    [[nodiscard]] LUDUS_INLINE uint64 GetTick() const noexcept
    {
        return mTick;
    }
    /// Events since the last ClearEvents, oldest first.
    [[nodiscard]] LUDUS_INLINE BorrowedView<const AmbienceEvent> GetEvents() const noexcept
    {
        return {mEvents.GetData(), mEvents.GetSize()};
    }
    /// Events that did not fit since the last ClearEvents.
    [[nodiscard]] LUDUS_INLINE uint64 GetDroppedEventCount() const noexcept
    {
        return mDroppedEvents;
    }
    /// Forget the events.
    void ClearEvents() noexcept;

private:
    void addEvent(AmbienceEventKind kind, usize cue) noexcept;
    void computeShares(const AmbienceListener& listener) noexcept;
    void computeTargets() noexcept;
    void updateVoices() noexcept;
    void admitVoices() noexcept;
    void applyFades() noexcept;
    void releaseVoice(usize cue) noexcept;
    void denyVoice(usize cue) noexcept;
    void admitVoice(usize cue) noexcept;
    [[nodiscard]] bool isNeeded(usize cue) const noexcept;
    [[nodiscard]] bool isPreferred(usize cue, usize other) const noexcept;

    content::ambience::AmbienceZones mZones;
    Array<AmbienceZoneMix> mZoneMixes;
    FixedArray<AmbienceCueMix, content::ambience::MAX_AMBIENCE_CUES> mCues;
    FixedArray<AmbienceEvent, MAX_AMBIENCE_EVENTS> mEvents;
    uint64 mDroppedEvents = 0;
    uint64 mTick = 0;
    uint32 mVoiceLimit = 0;
    uint32 mTicksPerSecond = 0;
};
} // namespace ludus::gameplay::ambience
