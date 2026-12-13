#pragma once
#include "world.h"

#include <ludus/audio/audio_system.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/pack.hpp>

#include <ludus/input/keyboard.h>

#include <string_view>

namespace ludus::world_demo
{
enum class CueRequest : uint8
{
    None,
    North,
    East,
    South,
    West,
    List,
    Repeat,
    Stop
};
enum class CueMode : uint8
{
    Off,
    Scan,
    List,
    Both
};
enum class CueCompanion : uint8
{
    Off,
    Static,
    Active,
    VisualOnly
};
enum class RoomSound : uint8
{
    Quiet,
    Overlap,
    ShortGap,
    LongGap
};
struct CueOptions final
{
    CueMode Mode = CueMode::Off;
    CueCompanion Companion = CueCompanion::Off;
    RoomSound Sound = RoomSound::Quiet;
    bool HasEmptyTone = false;
};
enum class Landmark : uint8
{
    Exit,
    Post
};
struct RoomLabel final
{
    Name Id;
    Landmark Object = Landmark::Exit;
    CueRequest Direction = CueRequest::None;
    float32 DistanceSquared = 0;
};
inline constexpr usize MAX_ROOM_LABELS = 2;
struct RoomAnswer final
{
    uint64 World = 0;
    uint64 Tick = 0;
    Vec2 OriginWorld{};
    StaticArray<RoomLabel, MAX_ROOM_LABELS> Labels{};
    usize Count = 0;
    usize Active = MAX_ROOM_LABELS;
};

/// Snapshot only the live player's eligible landmarks. List order also breaks exact distance ties.
[[nodiscard]] RoomAnswer QueryRoom(const GameWorld& world, CueRequest request) noexcept;
[[nodiscard]] std::string_view GetBearingName(CueRequest direction) noexcept;

[[nodiscard]] CueRequest ReadCueRequest(const input::KeyboardSnapshot& keyboard) noexcept;
/// Produce the optional two-row legend in the fixed shot.
[[nodiscard]] usize
WriteCompanion(const RoomAnswer& answer, CueCompanion companion, BorrowedView<Draw> outDraws) noexcept;

/// One dedicated mixer for the optional pilot. The caller owns its device and shutdown.
/// Update after simulation, even when the renderer has no new image to present.
class RoomCues final
{
public:
    RoomCues(audio::AudioSystem& inoutAudio, CueOptions options) noexcept;
    [[nodiscard]] bool Prepare(const filesystem::Provider& pack) noexcept;
    void Update(const GameWorld& world, CueRequest request) noexcept;
    void Reset() noexcept;
    [[nodiscard]] LUDUS_INLINE const RoomAnswer& GetAnswer() const noexcept
    {
        return mAnswer;
    }
    [[nodiscard]] LUDUS_INLINE CueOptions GetOptions() const noexcept
    {
        return mOptions;
    }
    [[nodiscard]] LUDUS_INLINE bool IsAvailable() const noexcept
    {
        return mIsAvailable;
    }

private:
    static constexpr usize BEARINGS = 4;
    static constexpr usize EMPTY_TONE = MAX_ROOM_LABELS * BEARINGS;
    static constexpr usize ROOM_SOUND = EMPTY_TONE + 1;
    static constexpr usize CLIPS = ROOM_SOUND + 1;
    void stop() noexcept;
    void fail() noexcept;
    void service() noexcept;
    void playLabel() noexcept;
    void mark(usize active) noexcept;
    audio::AudioSystem& mAudio;
    CueOptions mOptions;
    StaticArray<audio::ClipHandle, CLIPS> mClips;
    RoomAnswer mAnswer;
    uint64 mWorld = 0;
    CueRequest mLast = CueRequest::None;
    audio::VoiceHandle mVoice;
    usize mIndex = 0;
    bool mIsAvailable = false;
};
} // namespace ludus::world_demo
