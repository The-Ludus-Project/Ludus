#include "midi_fixture.h"

#include <ludus/audio/midi/score.h>
#include <ludus/foundation/base/borrowed_view.hpp>

int ExerciseInstalledMidi() noexcept
{
    using namespace ludus::audio::midi;
    using namespace ludus::foundation;
    Score score;
    if (ReadScore(midi_fixture::ARC, score).Result != Status::Ok || score.ChannelMask != 4 || score.EndFrame != 60000)
    {
        return 1;
    }
    const BorrowedView<const Event> atChange = GetEvents(score, 24000, 24001);
    uint64 frame = 0;
    if (atChange.GetSize() != 3 || atChange[0].Type != Kind::Tempo || atChange[1].Type != Kind::Control ||
        atChange[2].Source.Track != 1 || TryGetFrame(score, 720, frame) == false || frame != 42000)
    {
        return 2;
    }
    if (ReadScore({}, score).Result != Status::Malformed || score.EndFrame != 60000)
    {
        return 3;
    }
    if (ReadScore(midi_fixture::PULSE, score).Result != Status::Ok || score.EndFrame != 24001 ||
        TryGetFrame(score, 1, frame) == false || frame != 26)
    {
        return 4;
    }
    return 0;
}

#if defined(LUDUS_SDK_MIDI_STANDALONE)
int main()
{
    return ExerciseInstalledMidi();
}
#endif
