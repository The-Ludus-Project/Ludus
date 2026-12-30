#include "midi_fixture.h"

#include <ludus/audio/midi/score.h>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <initializer_list>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::audio::midi;
using namespace ludus::foundation;
using namespace midi_fixture;
using Bytes = Array<uint8>;

void Append(Bytes& inoutBytes, std::initializer_list<uint8> values)
{
    inoutBytes.AddRange({values.begin(), values.size()});
}

void AppendVariable(Bytes& inoutBytes, uint32 value)
{
    if (value >= 128)
    {
        AppendVariable(inoutBytes, value >> 7);
        inoutBytes.GetLast() |= 128;
    }
    inoutBytes.Add(static_cast<uint8>(value & 127));
}

void AppendTrack(Bytes& inoutFile, const Bytes& track)
{
    const usize length = track.GetSize();
    Append(inoutFile,
           {'M',
            'T',
            'r',
            'k',
            static_cast<uint8>(length >> 24),
            static_cast<uint8>(length >> 16),
            static_cast<uint8>(length >> 8),
            static_cast<uint8>(length)});
    inoutFile.AddRange(track);
}

Bytes MakeFile(const Bytes& track, uint16 division = 480)
{
    Bytes file;
    Append(
        file,
        {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, static_cast<uint8>(division >> 8), static_cast<uint8>(division)});
    AppendTrack(file, track);
    return file;
}

Bytes MakeTrack(std::initializer_list<uint8> events)
{
    Bytes track;
    Append(track, events);
    Append(track, {0, 0xff, 0x2f, 0});
    return track;
}

Bytes MakeTracks(uint8 count, const Bytes& other)
{
    Bytes file = MakeFile(MakeTrack({0, 0x91, 64, 100}));
    file[9] = 1;
    file[11] = count;
    for (uint8 i = 1; i < count; ++i)
    {
        AppendTrack(file, other);
    }
    return file;
}

Diagnostic CheckRejected(BorrowedView<const uint8> file, Status expected, Cancellation cancellation = {})
{
    Score score;
    REQUIRE(ReadScore(ARC, score).Result == Status::Ok);
    const Event* events = score.Events.GetData();
    const Diagnostic result = ReadScore(file, score, cancellation);
    REQUIRE(result.Result == expected);
    CHECK(result.Repair[0] != 0);
    CHECK(result.Source.ByteOffset <= file.GetSize());
    CHECK(score.Events.GetData() == events);
    CHECK(score.EndFrame == 60000);
    CHECK(score.Text[0] == 'A');
    CHECK(score.Tempos.GetLast().Tick == 480);
    return result;
}

void CheckBlocks(const Score& score, uint64 blockSize)
{
    usize next = 0;
    for (uint64 start = 0; start <= score.EndFrame; start += blockSize)
    {
        for (const Event& event : GetEvents(score, start, start + blockSize))
        {
            REQUIRE(next < score.Events.GetSize());
            CHECK(&event == &score.Events[next]);
            CHECK(event.Frame >= start);
            CHECK(event.Frame < start + blockSize);
            ++next;
        }
    }
    CHECK(next == score.Events.GetSize());
}

TEST_CASE("MIDI merges shared channels in tick, track and ordinal order, including the final rest")
{
    Score score;
    REQUIRE(ReadScore(ARC, score).Result == Status::Ok);
    CHECK(score.Format == 1);
    CHECK(score.TrackCount == 2);
    CHECK(score.TicksPerQuarter == 480);
    CHECK(score.ChannelMask == 4);
    CHECK(score.EndTick == 960);
    CHECK(score.EndFrame == 60000);
    REQUIRE(score.Tempos.GetSize() == 2);
    CHECK(score.Tempos[0].MicrosecondsPerQuarter == DEFAULT_TEMPO);
    CHECK(score.Tempos[1].MicrosecondsPerQuarter == 750000);
    constexpr usize COUNT = 13;
    constexpr StaticArray<uint64, COUNT> FRAMES{
        {0, 0, 0, 0, 24000, 24000, 24000, 42000, 42000, 42000, 42000, 51000, 60000}};
    REQUIRE(score.Events.GetSize() == COUNT);
    for (usize i = 0; i < COUNT; ++i)
    {
        const Event& event = score.Events[i];
        CHECK(event.Frame == FRAMES[i]);
        uint64 frame = 0;
        REQUIRE(TryGetFrame(score, event.Source.Tick, frame) == true);
        CHECK(frame == FRAMES[i]);
    }
    CHECK(score.Events[0].Type == Kind::TrackName);
    CHECK(score.Events[1].Signature.Numerator == 3);
    CHECK(score.Events[2].Value == 41);
    CHECK(score.Events[4].Type == Kind::Tempo);
    CHECK(score.Events[5].Number == 64);
    CHECK(score.Events[6].Type == Kind::NoteOn);
    CHECK(score.Events[7].Type == Kind::Marker);
    CHECK(score.Text[score.Events[7].TextOffset] == 'X');
    const Event& release = score.Events[8];
    CHECK(release.Type == Kind::NoteOff);
    CHECK(release.Channel == 2);
    CHECK(release.Number == 65);
    CHECK(release.Value == 0);
    CHECK(release.Source.Track == 1);
    CHECK(release.Source.Ordinal == 4);
    CHECK(release.Source.ByteOffset == 80);
    CHECK(release.Source.Tick == 720);
    CHECK(score.Events[10].Value == 27);
    CHECK(GetEvents(score, 24000, 24000).IsEmpty() == true);
    CHECK(GetEvents(score, 60000, 42000).IsEmpty() == true);
    for (uint64 block : {1U, 127U, 480U, 24000U, 65536U})
    {
        CheckBlocks(score, block);
    }
}

TEST_CASE("MIDI maps fractional ticks and tempo boundaries once, keeping tick order inside one frame")
{
    Score score;
    uint64 frame = 17;
    CHECK(TryGetFrame(score, 0, frame) == false);
    CHECK(frame == 17);
    REQUIRE(ReadScore(PULSE, score).Result == Status::Ok);
    CHECK(score.Format == 0);
    CHECK(score.Events[1].Frame == 26);
    CHECK(score.EndFrame == 24001);
    for (uint64 tick = 0; tick <= 960; ++tick)
    {
        REQUIRE(TryGetFrame(score, tick, frame) == true);
        CHECK(frame == (tick * 500001 * 48000 + 959999999) / 960000000);
    }
    CHECK(TryGetFrame(score, 961, frame) == false);
    CHECK(frame == 24001);
    CheckBlocks(score, 26);
    CheckBlocks(score, 128);

    Bytes file = MakeFile(MakeTrack({0, 0xff, 0x51, 3, 0, 0, 1, 2, 0x93, 66, 80, 1, 0xff, 0x51, 3, 0, 0, 2}), 960);
    file[9] = 1;
    file[11] = 2;
    AppendTrack(file, MakeTrack({1, 0xc3, 7, 1, 0x93, 55, 70, 1, 55, 0}));
    REQUIRE(ReadScore(file, score).Result == Status::Ok);
    CHECK(score.EndFrame == 1);
    CHECK(score.Events[1].Source.Track == 1);
    CHECK(score.Events[2].Source.Track == 0);
    CHECK(score.Events[3].Source.Track == 1);
    CHECK(score.Events[3].Channel == score.Events[2].Channel);
    CHECK(score.ChannelMask == 8);
    CheckBlocks(score, 1);

    // 0.6 + 0.4 frames: rounding the two intervals independently would give 2.
    REQUIRE(ReadScore(MakeFile(MakeTrack({0, 0xff, 0x51, 3, 0, 0, 6, 1, 0xff, 0x51, 3, 0, 0, 4, 1, 0xc0, 0})), score)
                .Result == Status::Ok);
    CHECK(score.EndFrame == 1);
}

TEST_CASE("MIDI retains bounded plain text, controller messages and running programs, counting skipped metadata")
{
    Score score;
    Bytes file = MakeFile(
        MakeTrack({0, 0xff, 3, 3,  'a', 0, 255, 0, 0xff, 0x7f, 1, 0xff, 0,  0xcf, 0, 0,  127, 0, 0xef, 0, 64, 0,   0xbf,
                   0, 1,    0, 32, 2,   0, 7,   3, 0,    10,   4, 0,    11, 5,    0, 64, 6,   0, 120,  0, 0,  123, 0}));
    REQUIRE(ReadScore(file, score).Result == Status::Ok);
    file.Clear();
    CHECK(score.ChannelMask == 0x8000);
    CHECK(score.SkippedMetadata == 1);
    CHECK(score.Text.GetSize() == 3);
    CHECK(score.Text[0] == 'a');
    CHECK(score.Text[1] == '?');
    CHECK(score.Text[2] == '?');
    CHECK(score.Events[2].Source.Ordinal == 3);
    CHECK(score.Events[2].Value == 127);
    CHECK(score.Events[3].Type == Kind::PitchBend);
    CHECK(score.Events[3].Value == 8192);
    CHECK(score.Events[11].Number == 123);
}

TEST_CASE("MIDI rejects malformed headers, tracks, lengths and channel data transactionally")
{
    CheckRejected({nullptr, 1}, Status::Malformed);
    for (usize i = 0; i < ARC.GetSize(); ++i)
    {
        CheckRejected({ARC.GetData(), i}, Status::Malformed);
    }
    Bytes file = Bytes::FromRange(PULSE);
    file.Add(0);
    CheckRejected(file, Status::Malformed);
    for (usize index : {0U, 7U, 11U, 14U, 18U, 21U})
    {
        file = Bytes::FromRange(PULSE);
        file[index] = 255;
        CheckRejected(file, Status::Malformed);
    }
    file = Bytes::FromRange(PULSE);
    file[9] = 2;
    CheckRejected(file, Status::Unsupported);
    file[9] = 0;
    file[12] = 128;
    CheckRejected(file, Status::Unsupported);
    CheckRejected(MakeFile(MakeTrack({}), 0), Status::Unsupported);
    CheckRejected(MakeFile({}), Status::Malformed);
    CheckRejected(MakeFile(MakeTrack({0, 0xff, 0x2f, 0})), Status::Malformed);
    CheckRejected(MakeFile(MakeTrack({0, 0xff, 0x2f, 1, 0})), Status::Malformed);
    CheckRejected(MakeFile(MakeTrack({0, 0xff, 0x81, 0})), Status::Malformed);
    CheckRejected(MakeFile(MakeTrack({0, 0xff, 1, 0xff, 0xff, 0xff, 0x7f})), Status::Malformed);
    CheckRejected(MakeFile(MakeTrack({0, 0xff, 1, 0x80, 0x80, 0x80, 0x80, 0})), Status::Malformed);
    CheckRejected(MakeFile(MakeTrack({0x81, 0x80, 0x80, 0x80, 0, 0xc0, 1})), Status::Malformed);
    CheckRejected(MakeFile(MakeTrack({0, 65, 0})), Status::Malformed);
    CheckRejected(MakeTracks(2, MakeTrack({0, 65, 0})), Status::Malformed);
    CheckRejected(MakeFile(MakeTrack({0, 0x90, 65, 1, 0, 0xff, 1, 0, 0, 65, 0})), Status::Malformed);
    const Diagnostic error = CheckRejected(MakeFile(MakeTrack({1, 0x90, 65, 128})), Status::Malformed);
    CHECK(error.Source.ByteOffset == 25);
    CHECK(error.Source.Tick == 1);
    CHECK(error.Source.Track == 0);
    Bytes truncated;
    Append(truncated, {0, 0x90, 65});
    CheckRejected(MakeTracks(2, truncated), Status::Malformed);
    Append(truncated, {1});
    CheckRejected(MakeFile(truncated), Status::Malformed);
}

TEST_CASE("MIDI rejects unsupported messages and ambiguous ruler changes")
{
    for (uint8 status : std::initializer_list<uint8>{0xa0, 0xd0, 0xf0, 0xf7, 0xf8})
    {
        CheckRejected(MakeFile(MakeTrack({0, status, 60, 1})), Status::Unsupported);
    }
    CheckRejected(MakeFile(MakeTrack({0, 0xb0, 1, 2})), Status::Unsupported);
    CheckRejected(MakeTracks(2, MakeTrack({0, 0xff, 0x51, 3, 1, 2, 3})), Status::Unsupported);
    CheckRejected(MakeTracks(2, MakeTrack({0, 0xff, 0x58, 4, 4, 2, 24, 8})), Status::Unsupported);
    CheckRejected(MakeFile(MakeTrack({0, 0xff, 0x51, 3, 0, 0, 0})), Status::Malformed);
    CheckRejected(MakeFile(MakeTrack({0, 0xff, 0x51, 2, 0, 1})), Status::Malformed);
    CheckRejected(MakeFile(MakeTrack({0, 0xff, 0x51, 3, 0, 0, 1, 0, 0xff, 0x51, 3, 0, 0, 2})), Status::Malformed);
    CheckRejected(MakeFile(MakeTrack({0, 0xff, 0x58, 4, 4, 2, 24, 8, 0, 0xff, 0x58, 4, 3, 2, 24, 8})),
                  Status::Malformed);
    CheckRejected(MakeFile(MakeTrack({0, 0xff, 0x58, 4, 0, 2, 24, 8})), Status::Malformed);
    CheckRejected(MakeFile(MakeTrack({0, 0xff, 0x58, 4, 4, 32, 24, 8})), Status::Malformed);
    Score score;
    REQUIRE(ReadScore(MakeFile(MakeTrack({0, 0xff, 0x51, 3, 0, 0, 1, 0, 0xff, 0x51, 3, 0, 0, 1})), score).Result ==
            Status::Ok);
    CHECK(score.Tempos.GetSize() == 1);
}

TEST_CASE("MIDI admits file and track ceilings, rejecting the next byte and track")
{
    Score score;
    Bytes track;
    constexpr uint32 OVERHEAD = 14 + 8 + 3 + 4 + 4; // Header, MTrk, marker tag, VLQ and end.
    constexpr uint32 LENGTH = MAX_FILE_BYTES - OVERHEAD;
    Append(track, {0, 0xff, 6});
    AppendVariable(track, LENGTH);
    track.Resize(track.GetSize() + LENGTH, 'a');
    Append(track, {0, 0xff, 0x2f, 0});
    Bytes file = MakeFile(track);
    REQUIRE(file.GetSize() == MAX_FILE_BYTES);
    REQUIRE(ReadScore(file, score).Result == Status::Ok);
    CHECK(score.Text.GetSize() == LENGTH);
    CHECK(score.Text.GetLast() == 'a');
    file.Add(0);
    const Diagnostic bytes = CheckRejected(file, Status::Limit);
    CHECK(bytes.Required == MAX_FILE_BYTES + 1);
    CHECK(bytes.Allowed == MAX_FILE_BYTES);
    REQUIRE(ReadScore(MakeTracks(MAX_TRACKS, MakeTrack({})), score).Result == Status::Ok);
    CHECK(score.Events.GetLast().Source.Track == MAX_TRACKS - 1);
    const Diagnostic tracks = CheckRejected(MakeTracks(MAX_TRACKS + 1, MakeTrack({})), Status::Limit);
    CHECK(tracks.Required == MAX_TRACKS + 1);
    CHECK(tracks.Allowed == MAX_TRACKS);
}

TEST_CASE("MIDI counts all events before expansion and reserves exact timeline arrays")
{
    Score score;
    Bytes track;
    for (uint32 i = 1; i < MAX_EVENTS; ++i)
    {
        Append(track, {1, 0xff, 0x51, 3, 0, 0, 1});
    }
    Append(track, {0, 0xff, 0x2f, 0});
    REQUIRE(ReadScore(MakeFile(track), score).Result == Status::Ok);
    REQUIRE(score.Events.GetSize() == MAX_EVENTS);
    CHECK(score.Tempos.GetSize() == MAX_EVENTS);
    CHECK(score.Tempos.GetCapacity() == MAX_EVENTS);
    CHECK(score.Events.GetCapacity() == MAX_EVENTS);
    CHECK(score.EndTick == MAX_EVENTS - 1);
    CHECK(score.EndFrame == 70);
    track.Resize(track.GetSize() - 4);
    Append(track, {0, 0xff, 1, 0, 0, 0xff, 0x2f, 0});
    const Diagnostic events = CheckRejected(MakeFile(track), Status::Limit);
    CHECK(events.Required == MAX_EVENTS + 1);
    CHECK(events.Allowed == MAX_EVENTS);
    CHECK(events.Source.Ordinal == MAX_EVENTS);
}

TEST_CASE("MIDI preflights exact PCM16 bytes and detects timing overflow")
{
    Score score;
    Bytes track;
    AppendVariable(track, MAX_FRAMES);
    Append(track, {0xff, 0x2f, 0});
    REQUIRE(ReadScore(MakeFile(track, 24000), score).Result == Status::Ok);
    CHECK(score.EndFrame == MAX_FRAMES);
    track.Clear();
    AppendVariable(track, MAX_FRAMES + 1);
    Append(track, {0xff, 0x2f, 0});
    const Diagnostic frames = CheckRejected(MakeFile(track, 24000), Status::Limit);
    CHECK(frames.Required == ludus::audio::BROWSER_ENCODED_CAP_BYTES + FRAME_BYTES);
    CHECK(frames.Allowed == ludus::audio::BROWSER_ENCODED_CAP_BYTES);

    track.Clear();
    Append(track, {0, 0xff, 0x51, 3, 255, 255, 255});
    for (uint32 i = 0; i < 4097; ++i)
    {
        Append(track, {255, 255, 255, 127, 0xff, 0x51, 3, 255, 255, 255});
    }
    Append(track, {0, 0xff, 0x2f, 0});
    const Diagnostic overflow = CheckRejected(MakeFile(track), Status::Overflow);
    CHECK(overflow.Source.Ordinal == 4097);
    CHECK(overflow.Source.Tick == 4097ULL * 0x0fffffff);
}

TEST_CASE("MIDI cancellation through the last publication poll keeps previous storage alive")
{
    const auto cancel = [](void* contextOrNull) noexcept {
        LUDUS_REQUIRE(contextOrNull != nullptr);
        return --*static_cast<uint32*>(contextOrNull) == 0;
    };
    uint32 remaining = 100;
    Score score;
    const Cancellation cancellation{cancel, &remaining};
    REQUIRE(ReadScore(ARC, score, cancellation).Result == Status::Ok);
    const uint32 polls = 100 - remaining;
    REQUIRE(polls > score.Events.GetSize() * 2);
    for (uint32 i = 1; i <= polls; ++i)
    {
        remaining = i;
        CheckRejected(ARC, Status::Cancelled, cancellation);
    }
}

TEST_CASE("MIDI byte mutation corpus either preserves the draft or yields a consistent map")
{
    Score score;
    REQUIRE(ReadScore(ARC, score).Result == Status::Ok);
    for (usize i = 0; i < ARC.GetSize(); ++i)
    {
        for (uint32 bit = 0; bit < 8; ++bit)
        {
            StaticArray<uint8, ARC_SIZE> bytes = ARC;
            bytes[i] ^= static_cast<uint8>(1U << bit);
            const uint64 previous = score.EndFrame;
            const Diagnostic result = ReadScore(bytes, score);
            if (result.Result != Status::Ok)
            {
                CHECK(score.EndFrame == previous);
                CHECK(result.Repair[0] != 0);
                CHECK(result.Source.ByteOffset <= ARC_SIZE);
                continue;
            }
            uint64 previousFrame = 0;
            for (const Event& event : score.Events)
            {
                uint64 frame = 0;
                REQUIRE(TryGetFrame(score, event.Source.Tick, frame) == true);
                CHECK(frame == event.Frame);
                CHECK(frame >= previousFrame);
                previousFrame = frame;
            }
        }
    }
}
} // namespace
