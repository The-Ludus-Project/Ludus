#include "player_sky_control.h"

#include "player_sky_protocol.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/time/time.hpp>

namespace ludus::first_person
{
using namespace foundation;
using namespace sky_control;

bool PlayerSkyControl::Open(std::string_view directory) noexcept
{
    return mInput.Open(directory).Succeeded() == true && mOutput.Open(directory).Succeeded() == true;
}

void PlayerSkyControl::ReadCommand(float64 simulationSeconds, PlayerSkyClock& inoutClock) noexcept
{
    filesystem::FileStamp stamp;
    if (mInput.IsOpen() == false || mInput.Observe(COMMAND_FILE, stamp).Succeeded() == false || stamp == mCommandStamp)
    {
        return;
    }
    filesystem::File file;
    Bytes<COMMAND_WORDS> bytes;
    Record<COMMAND_WORDS> record;
    if (mInput.OpenRead(COMMAND_FILE, file).Succeeded() == false || file.Size() != bytes.GetSize())
    {
        return;
    }
    const filesystem::ReadResult read = file.ReadAt(0, {bytes.GetData(), bytes.GetSize()});
    if (read.Outcome.Succeeded() == false || read.BytesRead != bytes.GetSize() ||
        Decode({bytes.GetData(), bytes.GetSize()}, record) == false || record[0] != mCommandSerial + 1)
    {
        return;
    }
    mCommandStamp = stamp;
    mCommandSerial = record[0];
    const uint64 commandWord = record[1];
    if (commandWord < static_cast<uint64>(Command::Pause) || commandWord > static_cast<uint64>(Command::Reset))
    {
        return;
    }
    const Command command = static_cast<Command>(commandWord);
    const uint64 argument = record[2];
    switch (command)
    {
        case Command::Pause:
            mIsPaused = true;
            break;
        case Command::Resume:
            mIsPaused = false;
            break;
        case Command::Step:
            mShouldStep = mIsPaused;
            break;
        case Command::Scrub:
            static_cast<void>(inoutClock.TryScrub(
            {
                .SimulationSeconds = simulationSeconds,
                .UtcDays = static_cast<float64>(static_cast<int64>(argument)) / MILLISECONDS_PER_DAY,
            }));
            break;
        case Command::Speed:
            static_cast<void>(inoutClock.TrySetSpeed(
            {
                .SimulationSeconds = simulationSeconds,
                .Multiplier = static_cast<float64>(argument) / SPEED_PERCENT,
            }));
            break;
        case Command::Reset:
            inoutClock.ResetToWorld();
            break;
    }
}

void PlayerSkyControl::Publish(uint64 now, const PlayerSkyFrame& frame) noexcept
{
    constexpr uint64 PUBLICATION_INTERVAL = time::NANOSECONDS_PER_SECOND / 20;
    if (mOutput.IsOpen() == false || (mCommandSerial == mPublishedSerial && mLastPublication != 0 &&
                                      (mIsPaused == true || now - mLastPublication < PUBLICATION_INTERVAL)))
    {
        return;
    }
    const auto encodeSigned = [](float64 value) noexcept {
        return static_cast<uint64>(static_cast<int64>(math::Floor(value + 0.5)));
    };
    const Record<PRESENTED_WORDS> record{{
        mCommandSerial,
        encodeSigned(frame.UtcDays * MILLISECONDS_PER_DAY),
        encodeSigned(frame.Speed * SPEED_PERCENT),
        mIsPaused == true ? 1ULL : 0ULL,
        frame.GameplayTick,
        encodeSigned(frame.SimulationSeconds * time::NANOSECONDS_PER_SECOND),
        encodeSigned(frame.EyeWorld.X * MICROMETRES_PER_METRE),
        encodeSigned(frame.EyeWorld.Y * MICROMETRES_PER_METRE),
        encodeSigned(frame.EyeWorld.Z * MICROMETRES_PER_METRE),
    }};
    const Bytes<PRESENTED_WORDS> bytes = Encode(record);
    filesystem::WriteOptions options
    {
        .MaxBytes = bytes.GetSize(),
        .Sync = filesystem::SyncPolicy::PublishOnly,
        .Expected = {},
    };
    if (frame.HasWeather == true)
    {
        const Bytes<WEATHER_WORDS> weatherBytes = Encode(Record<WEATHER_WORDS>{{
            frame.GameplayTick,
            encodeSigned(frame.WindWorld.X * MILLIMETRES_PER_METRE),
            encodeSigned(frame.WindWorld.Y * MILLIMETRES_PER_METRE),
            encodeSigned(frame.WindWorld.Z * MILLIMETRES_PER_METRE),
            encodeSigned(frame.CloudDisplacementWorld.X * MILLIMETRES_PER_METRE),
            encodeSigned(frame.CloudDisplacementWorld.Z * MILLIMETRES_PER_METRE),
        }});
        options.MaxBytes = weatherBytes.GetSize();
        // The Editor shows the tick alone when this record is missing, so a failed write does not stop the frame's.
        static_cast<void>(
            mOutput.Publish(WEATHER_FILE, {weatherBytes.GetData(), weatherBytes.GetSize()}, options).Published);
        options.MaxBytes = bytes.GetSize();
    }
    if (mOutput.Publish(PRESENTED_FILE, {bytes.GetData(), bytes.GetSize()}, options).Published == true)
    {
        mPublishedSerial = mCommandSerial;
        mLastPublication = now;
    }
}

bool PlayerSkyControl::IsPaused() const noexcept
{
    return mIsPaused;
}

bool PlayerSkyControl::TakeStep() noexcept
{
    const bool shouldStep = mShouldStep;
    mShouldStep = false;
    return shouldStep;
}
} // namespace ludus::first_person
