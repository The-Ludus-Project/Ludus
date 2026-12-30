#include <ludus/audio/midi/score.h>
#include <ludus/foundation/base/core.h>

extern "C" int LLVMFuzzerTestOneInput(const ludus::foundation::uint8* dataOrNull, ludus::foundation::usize size)
{
    using namespace ludus::audio::midi;
    Score score;
    const Diagnostic result = ReadScore({dataOrNull, size}, score);
    if (result.Result == Status::Ok)
    {
        ludus::foundation::uint64 previousFrame = 0;
        for (const Event& event : score.Events)
        {
            ludus::foundation::uint64 frame = 0;
            LUDUS_REQUIRE(TryGetFrame(score, event.Source.Tick, frame) == true);
            LUDUS_REQUIRE(frame == event.Frame && previousFrame <= frame && frame <= score.EndFrame);
            previousFrame = frame;
        }
    }
    else
    {
        LUDUS_REQUIRE(score.Events.IsEmpty() == true && result.Source.ByteOffset <= size);
    }
    return 0;
}
