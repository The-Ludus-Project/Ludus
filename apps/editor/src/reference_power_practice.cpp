#include "internal/reference_power_practice.h"

#include <ludus/content/render_graph_format/capture.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <QByteArray>
#include <QFile>
#include <QtEndian>

#include <bit>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace format = content::render_graph_format;

constexpr uint32 PRACTICE_WIDTH = 16;
constexpr uint32 PRACTICE_HEIGHT = 8;
constexpr usize PRACTICE_PIXEL_COUNT = PRACTICE_WIDTH * PRACTICE_HEIGHT;
constexpr usize PRACTICE_CAPTURE_BYTES =
    format::CAPTURE_HEADER_BYTES + PRACTICE_PIXEL_COUNT * format::CAPTURE_PIXEL_BYTES;
constexpr usize PIXEL_SAMPLE_OFFSET = format::CAPTURE_PIXEL_BYTES - sizeof(uint32);
constexpr float32 RECEIVER_CLIP_SHIFT = 1.5F;
constexpr float32 BRIGHT_HALF = 0.75F;
constexpr float32 DIM_HALF = 0.25F;

bool WritePracticeCapture(const QString& path, float32 left, float32 right)
{
    QByteArray bytes(format::CAPTURE_MAGIC, format::CAPTURE_MAGIC_BYTES);
    bytes.resize(PRACTICE_CAPTURE_BYTES, '\0');
    const auto writeWord = [&bytes](usize offset, uint32 value) { qToLittleEndian(value, bytes.data() + offset); };
    writeWord(format::CAPTURE_VERSION_OFFSET, format::CAPTURE_VERSION);
    writeWord(format::CAPTURE_HEADER_SIZE_OFFSET, format::CAPTURE_HEADER_BYTES);
    writeWord(format::CAPTURE_PIXEL_SIZE_OFFSET, format::CAPTURE_PIXEL_BYTES);
    writeWord(format::CAPTURE_FLAGS_OFFSET, static_cast<uint32>(format::CaptureFlag::Orthographic));
    writeWord(format::CAPTURE_WIDTH_OFFSET, PRACTICE_WIDTH);
    writeWord(format::CAPTURE_HEIGHT_OFFSET, PRACTICE_HEIGHT);
    writeWord(format::CAPTURE_TARGET_SAMPLES_OFFSET, 1);
    writeWord(format::CAPTURE_SUBMITTED_SAMPLES_OFFSET, 1);
    writeWord(format::CAPTURE_AUTHORED_LIMIT_OFFSET, 1);
    // Orthographic projection onto equal-area pixels. The shift places the receiver at world Z = -1 in clip depth.
    constexpr StaticArray<float32, format::CAPTURE_MATRIX_VALUES> PROJECTION{
        1,
        0,
        0,
        0,
        0,
        1,
        0,
        0,
        0,
        0,
        1,
        0,
        0,
        0,
        RECEIVER_CLIP_SHIFT,
        1,
    };
    for (usize i = 0; i < PROJECTION.GetSize(); ++i)
    {
        writeWord(format::CAPTURE_WORLD_TO_CLIP_OFFSET + i * sizeof(float32), std::bit_cast<uint32>(PROJECTION[i]));
    }
    for (usize pixel = 0; pixel < PRACTICE_PIXEL_COUNT; ++pixel)
    {
        const usize offset = format::CAPTURE_HEADER_BYTES + pixel * format::CAPTURE_PIXEL_BYTES;
        const uint32 radiance = std::bit_cast<uint32>(pixel % PRACTICE_WIDTH < PRACTICE_WIDTH / 2 ? left : right);
        for (usize channelOffset = 0; channelOffset < PIXEL_SAMPLE_OFFSET; channelOffset += sizeof(float32))
        {
            writeWord(offset + channelOffset, radiance);
        }
        writeWord(offset + PIXEL_SAMPLE_OFFSET, 1);
    }

    QFile file(path);
    return file.open(QIODevice::WriteOnly) == true && file.write(bytes) == bytes.size() && file.flush() == true;
}
} // namespace

bool PrepareReferencePowerPractice(ReferencePowerPractice& inoutPractice, QString& outError)
{
    QFile guide(QStringLiteral(":/editor-help/diffraction-power.md"));
    if (guide.open(QIODevice::ReadOnly) == false)
    {
        outError = QStringLiteral("The bundled diffraction tutorial is missing. Repair or reinstall the Ludus Editor.");
        return false;
    }
    if (inoutPractice.Directory.isValid() == false)
    {
        outError = QStringLiteral("Ludus could not create a folder for the practice captures. Check that the system "
                                  "temporary folder is writable, then try again.");
        return false;
    }
    inoutPractice.Guide = QString::fromUtf8(guide.readAll());
    inoutPractice.MaskedFile = QStringLiteral("practice-with-mask.lurgcap");
    inoutPractice.UnmaskedFile = QStringLiteral("practice-without-mask.lurgcap");
    inoutPractice.PatternFile = QStringLiteral("practice-reference-pattern.lurgcap");
    const QTemporaryDir& directory = inoutPractice.Directory;
    if (WritePracticeCapture(directory.filePath(inoutPractice.MaskedFile), BRIGHT_HALF, DIM_HALF) == false ||
        WritePracticeCapture(directory.filePath(inoutPractice.UnmaskedFile), 1, 1) == false ||
        WritePracticeCapture(directory.filePath(inoutPractice.PatternFile), DIM_HALF, BRIGHT_HALF) == false)
    {
        outError = QStringLiteral("Ludus could not write the practice captures. Check available disk space and "
                                  "temporary folder permissions, then try again.");
        return false;
    }
    return true;
}
} // namespace ludus::editor
