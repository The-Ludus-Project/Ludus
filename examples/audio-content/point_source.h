#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/audio/audio_system.h>

namespace sample::point_source
{
using namespace ludus::foundation;
namespace audio = ludus::audio;

// Shared by the in-memory DSP test and the standalone sample. The WAV
// generator authors the same tone and spatial defaults for the sample.
inline constexpr uint32 SAMPLE_RATE = 48000;
inline constexpr uint32 TONE_HERTZ = 1000;
inline constexpr uint32 TONE_FRAMES = 384;
inline constexpr float64 TONE_AMPLITUDE = 0.5;
inline constexpr float32 VOICE_GAIN = 0.5F;
inline constexpr float32 MIN_DISTANCE_METERS = 1.0F;
inline constexpr float32 MAX_DISTANCE_METERS = 9.0F;
inline constexpr uint32 SOUND_BUS = 1;

[[nodiscard]] audio::SystemConfig MakeSystemConfig() noexcept;

// Requires a fresh offline session and an authored looping mono point sound.
// Plays one voice at a time, reporting settled measurements and ramp timing.
[[nodiscard]] bool VerifyPointSource(audio::AudioSystem& inoutSystem, audio::PlayParams play) noexcept;
} // namespace sample::point_source
