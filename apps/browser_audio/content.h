#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/audio/audio_types.h>

namespace browser_audio
{
using ludus::foundation::uint32;
using ludus::foundation::uint8;

// The page uses the same slot order for catalog lookup, playback and bus probes.
enum class Slot : uint8
{
    Music,
    Effect,
};
enum class LoopMode : uint8
{
    Once,
    Authored,
};

inline constexpr uint32 MUSIC_BUS = 1;
inline constexpr uint32 EFFECTS_BUS = 2;
inline constexpr uint32 BUS_COUNT = EFFECTS_BUS + 1;
inline constexpr uint32 GYM_GROUP = 1;
inline constexpr uint32 GROUP_COUNT = GYM_GROUP + 1;

// Only the page owner reads this candidate. Copy the playback settings into
// the live slot together with the handle after the decoder succeeds.
struct Playback final
{
    ludus::audio::ClipDescriptor Source;
    ludus::audio::PlayParams Voice;
};

[[nodiscard]] const Playback& GetCandidate() noexcept;
} // namespace browser_audio
