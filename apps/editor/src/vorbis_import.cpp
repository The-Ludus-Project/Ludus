#include "internal/content_import.h"

#include <ludus/foundation/base/byte_order.hpp>

#include <ludus/audio/audio_types.h>

#include <QByteArray>
#include <QByteArrayView>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QStringList>
#include <QTemporaryDir>

namespace ludus::editor
{
namespace
{
using namespace foundation;
using content::Status;

// Thanks to S. Pfeiffer, "The Ogg Encapsulation Format Version 0", RFC 3533 §6
// https://www.rfc-editor.org/rfc/rfc3533#section-6 and Xiph.Org Foundation,
// "Vorbis I specification" §§4.2.2, A.2 https://xiph.org/vorbis/doc/Vorbis_I_spec.html
// for the page layout and PCM granule units. Admit one zero-origin link only.
// FFmpeg checks CRCs and packets but can return success on an incomplete prefix.
constexpr qsizetype HEADER_BYTES = 27;
constexpr qsizetype FLAGS_OFFSET = 5;
constexpr qsizetype GRANULE_OFFSET = 6;
constexpr qsizetype SERIAL_OFFSET = 14;
constexpr qsizetype SEQUENCE_OFFSET = 18;
constexpr qsizetype SEGMENTS_OFFSET = 26;
constexpr uint8 BEGIN_STREAM = 2;
constexpr uint8 END_STREAM = 4;
constexpr qsizetype IDENTIFICATION_BYTES = 30;
constexpr qsizetype CHANNELS_OFFSET = 11;
constexpr qsizetype RATE_OFFSET = 12;
constexpr int POLL_MILLISECONDS = 25;
constexpr int TIMEOUT_MILLISECONDS = 30000;

template <typename Integer>
bool ReadField(QByteArrayView bytes, qsizetype offset, Integer& outValue) noexcept
{
    return offset < bytes.size() && TryReadLittleEndian({reinterpret_cast<const uint8*>(bytes.data() + offset),
                                                         static_cast<usize>(bytes.size() - offset)},
                                                        outValue);
}

Status InspectVorbis(QByteArrayView bytes, uint64& outFrames) noexcept
{
    uint32 serial = 0;
    uint32 sequence = 0;
    while (bytes.size() >= HEADER_BYTES)
    {
        uint32 pageSerial = 0;
        uint32 pageSequence = 0;
        if (bytes.startsWith(QByteArrayView("OggS\0", FLAGS_OFFSET)) == false ||
            ReadField(bytes, SERIAL_OFFSET, pageSerial) == false ||
            ReadField(bytes, SEQUENCE_OFFSET, pageSequence) == false || pageSequence != sequence)
        {
            return Status::Invalid;
        }
        const uint8 flags = static_cast<uint8>(bytes[FLAGS_OFFSET]);
        const qsizetype segments = static_cast<uint8>(bytes[SEGMENTS_OFFSET]);
        const qsizetype header = HEADER_BYTES + segments;
        if (header > bytes.size())
        {
            return Status::Invalid;
        }
        qsizetype length = header;
        for (qsizetype index = HEADER_BYTES; index < header; ++index)
        {
            length += static_cast<uint8>(bytes[index]);
        }
        if (length > bytes.size())
        {
            return Status::Invalid;
        }
        if (sequence == 0)
        {
            const QByteArrayView identification = bytes.sliced(header, length - header);
            uint32 rate = 0;
            if (flags != BEGIN_STREAM || segments != 1 || identification.size() != IDENTIFICATION_BYTES ||
                identification.startsWith(QByteArrayView("\x01vorbis\0\0\0\0", CHANNELS_OFFSET)) == false ||
                identification[CHANNELS_OFFSET] != 2 || ReadField(identification, RATE_OFFSET, rate) == false ||
                rate != VORBIS_IMPORT_RATE)
            {
                return Status::Unsupported;
            }
            serial = pageSerial;
        }
        else if (serial != pageSerial || (flags & BEGIN_STREAM) != 0)
        {
            return Status::Unsupported;
        }
        if ((flags & END_STREAM) != 0)
        {
            if (length != bytes.size())
            {
                return Status::Unsupported;
            }
            if (ReadField(bytes, GRANULE_OFFSET, outFrames) == false || outFrames == 0)
            {
                return Status::Invalid;
            }
            constexpr uint64 FRAME_BYTES = 2 * sizeof(int16);
            return outFrames > audio::BROWSER_ENCODED_CAP_BYTES / FRAME_BYTES ? Status::Limit : Status::Ok;
        }
        bytes = bytes.sliced(length);
        ++sequence;
    }
    return Status::Invalid;
}
} // namespace

ContentImportResult ConvertVorbis(const QByteArray& snapshot,
                                  const ContentImportGate& gate,
                                  const ContentImportHooks& hooks,
                                  QByteArray& outWave,
                                  foundation::uint64& outFrames)
{
    const Status status = InspectVorbis(snapshot, outFrames);
    if (status == Status::Unsupported)
    {
        return {status, QStringLiteral("Choose a single 48 kHz stereo Ogg Vorbis stream or export WAV or FLAC.")};
    }
    if (status == Status::Invalid)
    {
        return {status, QStringLiteral("Invalid or incomplete Ogg Vorbis file. Re-export the complete stream.")};
    }
    if (status == Status::Limit)
    {
        return {status,
                QStringLiteral("Converted WAV exceeds the audio import limit. Shorten the bed or export FLAC.")};
    }

    QTemporaryDir temporary;
    if (temporary.isValid() == false)
    {
        return {Status::IoError,
                QStringLiteral("Cannot stage WAV. Check free space and temporary folder permissions.")};
    }
    const QString path = temporary.filePath(QStringLiteral("bed.wav"));
    const QString executable = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    QProcess decoder;
    if (executable.isEmpty() == false)
    {
        // Only the captured bytes enter the demuxer. No user file name, URL,
        // metadata, resampling or channel mapping enters the output recipe.
        QStringList arguments = QProcess::splitCommand(
            QStringLiteral("-nostdin -v error -xerror -err_detect crccheck+explode -f ogg -c:a vorbis -i pipe:0 "
                           "-map 0:a:0 -map_metadata -1 -fflags +bitexact -c:a pcm_s16le -fs"));
        arguments << QString::number(audio::BROWSER_ENCODED_CAP_BYTES) << path;
        decoder.setStandardOutputFile(QProcess::nullDevice());
        decoder.start(executable, arguments);
    }
    if (executable.isEmpty() == true || decoder.waitForStarted() == false)
    {
        return {Status::Unsupported,
                QStringLiteral("Ogg Vorbis import needs FFmpeg. Install ffmpeg on PATH and restart the editor, or "
                               "export WAV or FLAC.")};
    }
    QElapsedTimer elapsed;
    elapsed.start();
    const bool hasInput = decoder.write(snapshot) == snapshot.size();
    decoder.closeWriteChannel();
    bool hasDecodeError = false;
    while (decoder.state() != QProcess::NotRunning && decoder.waitForFinished(POLL_MILLISECONDS) == false)
    {
        if (gate.Cancelled() == true || (hooks.Cancelled != nullptr && hooks.Cancelled(hooks.Context) == true))
        {
            decoder.kill();
            (void)decoder.waitForFinished();
            return {Status::Cancelled, QStringLiteral("Vorbis import cancelled before publication.")};
        }
        // Stop on the first error instead of collecting a log for every bad page.
        if (decoder.readAllStandardError().isEmpty() == false)
        {
            hasDecodeError = true;
            decoder.kill();
            (void)decoder.waitForFinished();
            break;
        }
        if (elapsed.elapsed() >= TIMEOUT_MILLISECONDS)
        {
            decoder.kill();
            (void)decoder.waitForFinished();
            return {Status::IoError,
                    QStringLiteral("Vorbis conversion timed out. Check FFmpeg or export WAV or FLAC.")};
        }
    }
    if (hasInput == false || hasDecodeError == true || decoder.exitStatus() != QProcess::NormalExit ||
        decoder.exitCode() != 0 || decoder.readAllStandardError().isEmpty() == false)
    {
        return {Status::Invalid,
                QStringLiteral(
                    "FFmpeg could not decode the complete Ogg Vorbis stream. Check the export or use WAV or FLAC.")};
    }
    QFile wave(path);
    if (wave.open(QIODevice::ReadOnly) == false || wave.size() <= 0)
    {
        return {Status::IoError, QStringLiteral("Cannot read converted WAV. Check temporary folder space and retry.")};
    }
    outWave = wave.read(static_cast<int64>(audio::BROWSER_ENCODED_CAP_BYTES) + 1);
    if (static_cast<uint64>(outWave.size()) > audio::BROWSER_ENCODED_CAP_BYTES || outWave.size() != wave.size())
    {
        return {Status::Limit,
                QStringLiteral("Cannot load converted WAV within the audio limit. Shorten the bed or export FLAC.")};
    }
    return {Status::Ok, {}};
}
} // namespace ludus::editor
