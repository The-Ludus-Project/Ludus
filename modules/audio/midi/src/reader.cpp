#include "internal/timeline.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/core.h>

// Thanks to The MIDI Association, Standard MIDI Files (RP-001), https://midi.org/standard-midi-files,
// for the interchange model, and Summary of MIDI 1.0 Messages, Table 1, and MIDI 1.0 Control Change
// Messages (Data Bytes) for the channel encodings. https://midi.org/summary-of-midi-1-0-messages
// https://midi.org/midi-1-0-control-change-messages. The accepted subset is Ludus's (docs/architecture/midi.md).
namespace ludus::audio::midi
{
namespace
{
using Bytes = foundation::BorrowedView<const uint8>;
constexpr uint32 HEADER_TAG = 0x4D546864; // MThd
constexpr uint32 TRACK_TAG = 0x4D54726B;  // MTrk
constexpr uint32 HEADER_LENGTH = 3 * sizeof(uint16);
constexpr uint16 SMPTE_FLAG = 0x8000;
constexpr uint8 HIGH_BIT = 0x80;
constexpr uint8 DATA_MASK = 0x7F;
constexpr uint8 DATA_BITS = 7;
constexpr uint8 VLQ_BYTES = 4;
constexpr uint8 CHANNEL_MASK = 0x0F;
constexpr uint8 MESSAGE_MASK = 0xF0;
constexpr uint8 SYSTEM = 0xF0;
constexpr uint8 META = 0xFF;
constexpr uint8 TEMPO_BYTES = 3;
constexpr uint8 METER_BYTES = 4;
constexpr uint8 BYTE_BITS = 8;
constexpr uint8 MAX_DENOMINATOR_POWER = 31; // Label denominator must fit a uint32.
constexpr uint8 FIRST_PRINTABLE = 32;
constexpr uint8 LAST_PRINTABLE = 126;

enum class Message : uint8
{
    Release = 0x80,
    Attack = 0x90,
    KeyPressure = 0xA0,
    Control = 0xB0,
    Program = 0xC0,
    ChannelPressure = 0xD0,
    Bend = 0xE0
};

enum class Controller : uint8
{
    BankHigh = 0,
    Volume = 7,
    Pan = 10,
    Expression = 11,
    BankLow = 32,
    Sustain = 64,
    Silence = 120,
    ReleaseAll = 123
};

enum class Metadata : uint8
{
    Sequence = 0,
    Name = 3,
    Marker = 6,
    Channel = 0x20,
    Port = 0x21,
    End = 0x2F,
    Tempo = 0x51,
    Offset = 0x54,
    Meter = 0x58,
    Key = 0x59
};

bool IsSupported(Controller controller) noexcept
{
    switch (controller)
    {
        case Controller::BankHigh:
        case Controller::BankLow:
        case Controller::Volume:
        case Controller::Pan:
        case Controller::Expression:
        case Controller::Sustain:
        case Controller::Silence:
        case Controller::ReleaseAll:
            return true;
    }
    return false;
}

// The track cursor cannot borrow bytes from the next chunk, even to finish a VLQ.
struct Cursor final
{
    Bytes File;
    uint32 Position = 0;
    uint32 End = 0;

    template <typename Value>
    [[nodiscard]] bool Read(Value& outValue) noexcept
    {
        if (End - Position < sizeof(Value) ||
            foundation::TryReadBigEndian({File.GetDataOrNull() + Position, End - Position}, outValue) == false)
        {
            return false;
        }
        Position += sizeof(Value);
        return true;
    }

    [[nodiscard]] bool ReadVariable(uint32& outValue) noexcept
    {
        outValue = 0;
        for (uint8 i = 0; i < VLQ_BYTES && Position < End; ++i)
        {
            const uint8 part = File[Position++];
            outValue = (outValue << DATA_BITS) | (part & DATA_MASK);
            if (part < HIGH_BIT)
            {
                return true;
            }
        }
        return false;
    }
};

Diagnostic Reject(Location source, uint32 offset, const char* repair, Status status = Status::Malformed) noexcept
{
    source.ByteOffset = offset;
    return {status, source, repair};
}

Diagnostic ReadChannel(Cursor& inoutCursor, uint8& inoutRunning, Event& inoutEvent) noexcept
{
    const uint32 start = inoutCursor.Position;
    const uint8 first = inoutCursor.File[start];
    if (first >= SYSTEM)
    {
        inoutRunning = 0;
        return Reject(inoutEvent.Source,
                      start,
                      "Remove system messages and SysEx before exporting.",
                      Status::Unsupported);
    }
    if (first >= HIGH_BIT)
    {
        inoutRunning = first;
        ++inoutCursor.Position;
    }
    if (inoutRunning == 0)
    {
        return Reject(inoutEvent.Source, start, "Missing running status. Export an explicit channel status here.");
    }
    const Message message = static_cast<Message>(inoutRunning & MESSAGE_MASK);
    if (message == Message::ChannelPressure || message == Message::KeyPressure)
    {
        return Reject(inoutEvent.Source, start, "Remove channel and key pressure before export.", Status::Unsupported);
    }
    const uint32 count = message == Message::Program ? 1 : 2;
    const uint32 data = inoutCursor.Position;
    if (inoutCursor.End - data < count)
    {
        return Reject(inoutEvent.Source, data, "Incomplete channel message. Re-export the complete track.");
    }
    for (uint32 i = 0; i < count; ++i)
    {
        if (inoutCursor.File[data + i] >= HIGH_BIT)
        {
            return Reject(inoutEvent.Source, data + i, "Invalid data byte. Export 7-bit channel values.");
        }
    }
    inoutCursor.Position += count;
    inoutEvent.Channel = inoutRunning & CHANNEL_MASK;
    const uint8 number = inoutCursor.File[data];
    if (message == Message::Program)
    {
        inoutEvent.Type = Kind::Program;
        inoutEvent.Value = number;
        return {};
    }
    const uint8 value = inoutCursor.File[data + 1];
    if (message == Message::Bend)
    {
        inoutEvent.Type = Kind::PitchBend;
        inoutEvent.Value = (uint32{value} << DATA_BITS) | number;
        return {};
    }
    inoutEvent.Number = number;
    inoutEvent.Value = value;
    if (message == Message::Release || message == Message::Attack)
    {
        inoutEvent.Type = message == Message::Release || value == 0 ? Kind::NoteOff : Kind::NoteOn;
        return {};
    }
    if (IsSupported(static_cast<Controller>(number)) == false)
    {
        return Reject(inoutEvent.Source,
                      data,
                      "Remove this controller or export CC 0, 7, 10, 11, 32, 64, 120 or 123.",
                      Status::Unsupported);
    }
    inoutEvent.Type = Kind::Control;
    return {};
}

struct Changes final
{
    uint64 TempoTick = 0;
    uint32 Tempo = 0;
    uint64 MeterTick = 0;
    uint32 Signature = 0;
};

Diagnostic ReadChange(Bytes payload, Metadata type, Changes& inoutChanges, Event& inoutEvent) noexcept
{
    const Location source = inoutEvent.Source;
    if (source.Track != 0)
    {
        return {Status::Unsupported, source, "Move tempo and meter changes to the first track."};
    }
    if (type == Metadata::Tempo)
    {
        if (payload.GetSize() != TEMPO_BYTES)
        {
            return {Status::Malformed, source, "Re-export tempo as three bytes."};
        }
        const uint32 tempo = (uint32{payload[0]} << (2 * BYTE_BITS)) | (uint32{payload[1]} << BYTE_BITS) | payload[2];
        if (tempo == 0 ||
            (source.Tick == inoutChanges.TempoTick && inoutChanges.Tempo != 0 && tempo != inoutChanges.Tempo))
        {
            return {Status::Malformed, source, "Keep one positive tempo at this tick."};
        }
        inoutChanges.TempoTick = source.Tick;
        inoutChanges.Tempo = tempo;
        inoutEvent.Type = Kind::Tempo;
        inoutEvent.Value = tempo;
        return {};
    }
    uint32 signature = 0;
    constexpr usize THIRTY_SECONDS_INDEX = 3;
    if (payload.GetSize() != METER_BYTES || foundation::TryReadBigEndian(payload, signature) == false ||
        payload[0] == 0 || payload[1] > MAX_DENOMINATOR_POWER || payload[2] == 0 ||
        payload[THIRTY_SECONDS_INDEX] == 0 ||
        (source.Tick == inoutChanges.MeterTick && inoutChanges.Signature != 0 && signature != inoutChanges.Signature))
    {
        return {Status::Malformed,
                source,
                "Export one four-byte meter per tick with positive counts and denominator exponent 0-31."};
    }
    inoutChanges.MeterTick = source.Tick;
    inoutChanges.Signature = signature;
    inoutEvent.Type = Kind::TimeSignature;
    inoutEvent.Signature = {payload[0], payload[1], payload[2], payload[THIRTY_SECONDS_INDEX]};
    return {};
}

struct Counts final
{
    uint32 Events = 0;
    uint32 Skipped = 0;
    uint32 Segments = 1;
    uint32 Characters = 0;
};

Diagnostic ReadMeta(Cursor& inoutCursor, Changes& inoutChanges, Counts& inoutCounts, Event& inoutEvent) noexcept
{
    ++inoutCursor.Position;
    const uint32 start = inoutCursor.Position;
    uint8 tag = 0;
    uint32 length = 0;
    if (inoutCursor.Read(tag) == false || tag >= HIGH_BIT || inoutCursor.ReadVariable(length) == false ||
        length > inoutCursor.End - inoutCursor.Position)
    {
        return Reject(inoutEvent.Source,
                      start,
                      "Invalid meta type or length. Re-export a complete 7-bit type and bounded payload.");
    }
    const Bytes payload{inoutCursor.File.GetDataOrNull() + inoutCursor.Position, length};
    inoutCursor.Position += length;
    const Metadata type = static_cast<Metadata>(tag);
    if (type == Metadata::End)
    {
        if (length != 0 || inoutCursor.Position != inoutCursor.End)
        {
            return Reject(inoutEvent.Source, start, "Place a zero-length End of Track last and remove trailing bytes.");
        }
        inoutEvent.Type = Kind::End;
    }
    else if (type == Metadata::Tempo || type == Metadata::Meter)
    {
        if (type == Metadata::Tempo && inoutEvent.Source.Tick != inoutChanges.TempoTick)
        {
            ++inoutCounts.Segments;
        }
        return ReadChange(payload, type, inoutChanges, inoutEvent);
    }
    else if (type == Metadata::Name || type == Metadata::Marker)
    {
        inoutEvent.Type = type == Metadata::Name ? Kind::TrackName : Kind::Marker;
        inoutEvent.TextOffset = inoutCounts.Characters;
        inoutEvent.TextLength = length;
        inoutCounts.Characters += length; // Disjoint payloads within MAX_FILE_BYTES.
    }
    else
    {
        constexpr uint32 OFFSET_BYTES = 5;
        if ((type == Metadata::Sequence && length != 2) || (type == Metadata::Key && length != 2) ||
            (type == Metadata::Offset && length != OFFSET_BYTES) || (type == Metadata::Port && length != 1) ||
            (type == Metadata::Channel && (length != 1 || payload[0] > CHANNEL_MASK)))
        {
            return Reject(inoutEvent.Source,
                          start,
                          "Malformed metadata. Remove it or re-export with standard field lengths.");
        }
        ++inoutCounts.Skipped;
    }
    return {};
}

Diagnostic
ReadTrack(Cursor cursor, uint16 track, Counts& inoutCounts, Score* scoreOrNull, Cancellation cancellation) noexcept
{
    Location source{};
    source.Track = track;
    uint8 running = 0;
    Changes changes{};
    while (cursor.Position < cursor.End)
    {
        source.ByteOffset = cursor.Position;
        if (internal::IsCancelled(cancellation) == true)
        {
            return {Status::Cancelled, source, "Reading cancelled. Retry to read this track."};
        }
        if (++inoutCounts.Events > MAX_EVENTS)
        {
            return {Status::Limit,
                    source,
                    "Too many events including metadata. Thin automation or export a shorter section.",
                    inoutCounts.Events,
                    MAX_EVENTS};
        }
        uint32 delta = 0;
        if (cursor.ReadVariable(delta) == false)
        {
            return {Status::Malformed,
                    source,
                    "Invalid delta. Re-export variable quantities using at most four bytes."};
        }
        if (foundation::TryAdd(source.Tick, uint64{delta}, source.Tick) == false)
        {
            return {Status::Overflow, source, "Tick overflow. Export a shorter section."};
        }
        if (cursor.Position == cursor.End)
        {
            return Reject(source, cursor.Position, "Missing message after delta. Re-export a complete track.");
        }
        Event event{};
        event.Source = source;
        const uint32 skipped = inoutCounts.Skipped;
        Diagnostic result{};
        if (cursor.File[cursor.Position] == META)
        {
            running = 0;
            result = ReadMeta(cursor, changes, inoutCounts, event);
        }
        else
        {
            result = ReadChannel(cursor, running, event);
            if (result.Result == Status::Ok && scoreOrNull != nullptr)
            {
                scoreOrNull->ChannelMask |= static_cast<uint16>(1U << event.Channel);
            }
        }
        if (result.Result != Status::Ok)
        {
            return result;
        }
        ++source.Ordinal;
        if (skipped != inoutCounts.Skipped)
        {
            continue;
        }
        if (scoreOrNull != nullptr)
        {
            for (uint32 i = 0; i < event.TextLength; ++i)
            {
                const uint8 character = cursor.File[cursor.Position - event.TextLength + i];
                scoreOrNull->Text[event.TextOffset + i] =
                    character >= FIRST_PRINTABLE && character <= LAST_PRINTABLE ? static_cast<char>(character) : '?';
            }
            scoreOrNull->Events.Add(event);
        }
        if (event.Type == Kind::End)
        {
            return {};
        }
    }
    return Reject(source, cursor.End, "Missing End of Track. Export a final FF 2F 00 event.");
}

Diagnostic
ReadTracks(Cursor cursor, uint16 count, Counts& inoutCounts, Score* scoreOrNull, Cancellation cancellation) noexcept
{
    for (uint16 track = 0; track < count; ++track)
    {
        const Location source{ .ByteOffset = cursor.Position, .Track = track };
        uint32 tag = 0;
        uint32 length = 0;
        if (cursor.Read(tag) == false || tag != TRACK_TAG || cursor.Read(length) == false ||
            length > cursor.End - cursor.Position)
        {
            return {Status::Malformed,
                    source,
                    "Missing or truncated MTrk. Re-export all declared tracks with correct lengths."};
        }
        const uint32 end = cursor.Position + length;
        const Diagnostic result =
            ReadTrack({cursor.File, cursor.Position, end}, track, inoutCounts, scoreOrNull, cancellation);
        if (result.Result != Status::Ok)
        {
            return result;
        }
        cursor.Position = end;
    }
    if (cursor.Position != cursor.End)
    {
        return Reject({},
                      cursor.Position,
                      "Unexpected bytes after declared tracks. Remove trailing data or correct the track count.");
    }
    return {};
}

Diagnostic ReadHeader(Cursor& inoutCursor, Score& outScore) noexcept
{
    uint32 tag = 0;
    uint32 length = 0;
    if (inoutCursor.Read(tag) == false || tag != HEADER_TAG || inoutCursor.Read(length) == false ||
        length != HEADER_LENGTH || length > inoutCursor.End - inoutCursor.Position)
    {
        return Reject({}, 0, "Invalid MThd. Export a Standard MIDI File with a six-byte header.");
    }
    uint32 offset = inoutCursor.Position;
    if (inoutCursor.Read(outScore.Format) == false || outScore.Format > 1)
    {
        return Reject({}, offset, "Export simultaneous tracks as SMF format 0 or 1.", Status::Unsupported);
    }
    offset = inoutCursor.Position;
    if (inoutCursor.Read(outScore.TrackCount) == false || outScore.TrackCount == 0 ||
        (outScore.Format == 0 && outScore.TrackCount != 1))
    {
        return Reject({}, offset, "Export one track for format 0 or at least one for format 1.");
    }
    if (outScore.TrackCount > MAX_TRACKS)
    {
        return {Status::Limit,
                { .ByteOffset = offset },
                "Too many tracks. Merge tracks before export.",
                outScore.TrackCount,
                MAX_TRACKS};
    }
    offset = inoutCursor.Position;
    if (inoutCursor.Read(outScore.TicksPerQuarter) == false || outScore.TicksPerQuarter == 0 ||
        (outScore.TicksPerQuarter & SMPTE_FLAG) != 0)
    {
        return Reject({},
                      offset,
                      "Export positive ticks per quarter note without SMPTE division.",
                      Status::Unsupported);
    }
    return {};
}
} // namespace

Diagnostic ReadScore(Bytes bytes, Score& inoutScore, Cancellation cancellation) noexcept
{
    if (bytes.IsValid() == false)
    {
        return {Status::Malformed, {}, "Missing score storage. Capture the complete file before reading."};
    }
    if (bytes.GetSize() > MAX_FILE_BYTES)
    {
        return {Status::Limit,
                {},
                "Score exceeds the byte limit. Remove excess metadata or export a shorter selection.",
                bytes.GetSize(),
                MAX_FILE_BYTES};
    }
    Cursor cursor{bytes, 0, static_cast<uint32>(bytes.GetSize())};
    Score candidate{};
    const Diagnostic header = ReadHeader(cursor, candidate);
    if (header.Result != Status::Ok)
    {
        return header;
    }
    Counts counts{};
    const Diagnostic inspection = ReadTracks(cursor, candidate.TrackCount, counts, nullptr, cancellation);
    if (inspection.Result != Status::Ok)
    {
        return inspection;
    }
    if (internal::IsCancelled(cancellation) == true)
    {
        return {Status::Cancelled, {}, "Reading cancelled. Retry to prepare the timeline."};
    }
    // All counts are bounded by MAX_EVENTS or MAX_FILE_BYTES. The same immutable capture
    // and decoder guarantee the following pass never grows past these exact reservations.
    if (candidate.Events.TryEnsureCapacity(counts.Events - counts.Skipped) == false ||
        candidate.Tempos.TryEnsureCapacity(counts.Segments) == false ||
        candidate.Text.TryResize(counts.Characters) == false)
    {
        return {Status::OutOfMemory, {}, "Cannot allocate the timeline. Free memory or export a smaller selection."};
    }
    candidate.SkippedMetadata = counts.Skipped;
    Counts decoded{};
    const Diagnostic read = ReadTracks(cursor, candidate.TrackCount, decoded, &candidate, cancellation);
    if (read.Result != Status::Ok)
    {
        return read;
    }
    const Diagnostic timing = internal::BuildTimeline(candidate, cancellation);
    if (timing.Result != Status::Ok)
    {
        return timing;
    }
    if (internal::IsCancelled(cancellation) == true)
    {
        return {Status::Cancelled,
                candidate.Events.GetLast().Source,
                "Preparation cancelled. Retry to replace the score."};
    }
    inoutScore = foundation::Move(candidate);
    return {};
}
} // namespace ludus::audio::midi
