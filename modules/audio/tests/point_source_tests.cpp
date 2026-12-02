#include "point_source.h"
#include "wav_fixture.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/logging/log_system.hpp>

#include <catch2/catch_test_macros.hpp>

TEST_CASE("Point-source stereo follows split listener origins and head yaw", "[audio][dsp][point-source]")
{
    using namespace sample::point_source;
    namespace logging = ludus::foundation::logging;
    logging::LogConfig log;
    log.EnableConsole = true;
    log.EnableDebugger = false;
    log.EnableFile = false;
    logging::LogSystem::Initialize(log);
    struct LogCleanup final
    {
        ~LogCleanup() noexcept
        {
            logging::LogSystem::Shutdown();
        }
    } logCleanup;

    audio::AudioSystem system;
    REQUIRE(system.Initialize(MakeSystemConfig()) == audio::Status::Ok);
    constexpr uint16 MONO_CHANNELS = 1;
    const ludus::foundation::Array<uint8> wave =
        audio::test::MakeSineWav(SAMPLE_RATE, MONO_CHANNELS, TONE_FRAMES, TONE_HERTZ, TONE_AMPLITUDE);
    audio::ClipDescriptor descriptor;
    descriptor.SourceLoopEnd = TONE_FRAMES;
    audio::PlayParams play;
    REQUIRE(system.PrepareClip({wave.data(), wave.size()}, descriptor, play.Clip) == audio::Status::Ok);
    play.BusIndex = SOUND_BUS;
    play.Gain = VOICE_GAIN;
    play.Looping = true;
    play.Positional = true;
    play.MinDistance = MIN_DISTANCE_METERS;
    play.MaxDistance = MAX_DISTANCE_METERS;
    REQUIRE(VerifyPointSource(system, play));
    REQUIRE(system.BeginShutdown() == audio::Status::Ok);
}
