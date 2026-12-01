#include "internal/png_encoder.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/containers/static_array.hpp>

// PNG layout follows the W3C Portable Network Graphics (PNG) Specification (Third Edition),
// sections 5 (datastream structure), 11.2.1 (IHDR) and 10 (compression); the zlib wrapper
// and stored deflate blocks follow RFC 1950 and RFC 1951, section 3.2.4. Written from the
// specifications; no library code is copied. Stored blocks keep encoding simple and exact:
// images are larger than compressed PNG but byte-for-byte deterministic.
namespace ludus::runtime::sequence_capture::detail
{
namespace
{
using foundation::uint32;
using foundation::uint8;
using foundation::usize;

constexpr usize SIGNATURE_BYTES = 8;
constexpr foundation::StaticArray<uint8, SIGNATURE_BYTES> SIGNATURE{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
/// Chunk length, type and CRC around each chunk's data.
constexpr usize CHUNK_OVERHEAD_BYTES = 12;
constexpr usize CHUNK_TYPE_BYTES = 4;
constexpr usize HEADER_DATA_BYTES = 13;
constexpr usize RGBA_BYTES = 4;
constexpr uint8 BIT_DEPTH = 8;
constexpr uint8 COLOR_TYPE_RGBA = 6;
/// zlib CMF/FLG for deflate with a 32 KiB window and no dictionary (RFC 1950, section 2.2).
constexpr uint8 ZLIB_METHOD = 0x78;
constexpr uint8 ZLIB_FLAGS = 0x01;
constexpr usize ZLIB_HEADER_BYTES = 2;
constexpr usize ADLER_BYTES = 4;
/// Stored block header: BFINAL/BTYPE byte, LEN and NLEN (RFC 1951, section 3.2.4).
constexpr usize STORED_BLOCK_HEADER_BYTES = 5;
constexpr usize MAX_STORED_BLOCK_BYTES = 0xFFFF;
constexpr uint8 FINAL_STORED_BLOCK = 0x01;
constexpr uint32 ADLER_MODULUS = 65521;
constexpr uint32 ADLER_HALF_SHIFT = 16;
constexpr uint32 CRC_POLYNOMIAL = 0xEDB88320U;
constexpr usize CRC_TABLE_SIZE = 256;
constexpr uint32 CRC_BYTE_BITS = 8;
constexpr uint32 BYTE_MASK = 0xFF;
/// Largest chunk data length a PNG admits (section 5.3).
constexpr usize MAX_CHUNK_DATA_BYTES = 0x7FFFFFFF;

constexpr foundation::StaticArray<uint32, CRC_TABLE_SIZE> MakeCrcTable() noexcept
{
    foundation::StaticArray<uint32, CRC_TABLE_SIZE> table{};
    for (usize index = 0; index < CRC_TABLE_SIZE; ++index)
    {
        uint32 value = static_cast<uint32>(index);
        for (uint32 bit = 0; bit < CRC_BYTE_BITS; ++bit)
        {
            value = (value & 1U) != 0 ? CRC_POLYNOMIAL ^ (value >> 1U) : value >> 1U;
        }
        table[index] = value;
    }
    return table;
}
constexpr foundation::StaticArray<uint32, CRC_TABLE_SIZE> CRC_TABLE = MakeCrcTable();

/// Sequential writer into a buffer whose size was computed in advance.
class ByteWriter final
{
public:
    explicit ByteWriter(foundation::BorrowedView<uint8> output) noexcept : mOutput(output) {}
    void WriteByte(uint8 value) noexcept
    {
        mOutput[mOffset] = value;
        ++mOffset;
    }
    void WriteBytes(const uint8* bytes, usize count) noexcept
    {
        for (usize index = 0; index < count; ++index)
        {
            mOutput[mOffset + index] = bytes[index];
        }
        mOffset += count;
    }
    void WriteBigEndian32(uint32 value) noexcept
    {
        uint8 encoded[sizeof(uint32)]{};
        (void)foundation::TryWriteBigEndian(value, encoded);
        WriteBytes(encoded, sizeof(uint32));
    }
    void WriteLittleEndian16(foundation::uint16 value) noexcept
    {
        uint8 encoded[sizeof(foundation::uint16)]{};
        (void)foundation::TryWriteLittleEndian(value, encoded);
        WriteBytes(encoded, sizeof(foundation::uint16));
    }
    [[nodiscard]] usize GetOffset() const noexcept
    {
        return mOffset;
    }
    [[nodiscard]] foundation::BorrowedView<const uint8> GetWritten(usize start) const noexcept
    {
        return {mOutput.GetDataOrNull() + start, mOffset - start};
    }

private:
    foundation::BorrowedView<uint8> mOutput;
    usize mOffset = 0;
};

/// Raw scanline bytes: a filter-type byte before every row of RGBA pixels.
bool TryGetRawBytes(uint32 width, uint32 height, usize& outBytes) noexcept
{
    usize row = 0;
    usize raw = 0;
    if (foundation::TryMultiply(static_cast<usize>(width), RGBA_BYTES, row) == false ||
        foundation::TryAdd(row, usize{1}, row) == false ||
        foundation::TryMultiply(row, static_cast<usize>(height), raw) == false)
    {
        return false;
    }
    outBytes = raw;
    return true;
}

/// Starts a chunk; returns the offset where its type begins, which its CRC covers.
usize BeginChunk(ByteWriter& inoutWriter, uint32 dataBytes, const char (&type)[CHUNK_TYPE_BYTES + 1]) noexcept
{
    inoutWriter.WriteBigEndian32(dataBytes);
    const usize start = inoutWriter.GetOffset();
    for (usize index = 0; index < CHUNK_TYPE_BYTES; ++index)
    {
        inoutWriter.WriteByte(static_cast<uint8>(type[index]));
    }
    return start;
}

void EndChunk(ByteWriter& inoutWriter, usize start) noexcept
{
    inoutWriter.WriteBigEndian32(UpdateCrc32(0, inoutWriter.GetWritten(start)));
}
} // namespace

uint32 UpdateCrc32(uint32 crc, foundation::BorrowedView<const uint8> bytes) noexcept
{
    uint32 value = ~crc;
    for (usize index = 0; index < bytes.GetSize(); ++index)
    {
        value = CRC_TABLE[(value ^ bytes[index]) & BYTE_MASK] ^ (value >> CRC_BYTE_BITS);
    }
    return ~value;
}

bool TryGetPngBytes(uint32 width, uint32 height, usize& outBytes) noexcept
{
    usize raw = 0;
    if (width == 0 || height == 0 || TryGetRawBytes(width, height, raw) == false)
    {
        return false;
    }
    const usize blocks = raw / MAX_STORED_BLOCK_BYTES + (raw % MAX_STORED_BLOCK_BYTES != 0 ? 1 : 0);
    usize stream = 0;
    usize blockHeaders = 0;
    if (foundation::TryMultiply(blocks, STORED_BLOCK_HEADER_BYTES, blockHeaders) == false ||
        foundation::TryAdd(raw, blockHeaders, stream) == false ||
        foundation::TryAdd(stream, ZLIB_HEADER_BYTES + ADLER_BYTES, stream) == false || stream > MAX_CHUNK_DATA_BYTES)
    {
        return false;
    }
    usize total = 0;
    if (foundation::TryAdd(stream,
                           SIGNATURE_BYTES + CHUNK_OVERHEAD_BYTES + HEADER_DATA_BYTES + CHUNK_OVERHEAD_BYTES +
                               CHUNK_OVERHEAD_BYTES,
                           total) == false)
    {
        return false;
    }
    outBytes = total;
    return true;
}

bool TryEncodePng(foundation::BorrowedView<const uint8> pixels,
                  usize rowPitch,
                  uint32 width,
                  uint32 height,
                  foundation::BorrowedView<uint8> output) noexcept
{
    usize expected = 0;
    usize raw = 0;
    usize lastRow = 0;
    const usize rowBytes = static_cast<usize>(width) * RGBA_BYTES;
    if (TryGetPngBytes(width, height, expected) == false || output.GetSize() != expected ||
        TryGetRawBytes(width, height, raw) == false || rowPitch < rowBytes ||
        foundation::TryMultiply(rowPitch, static_cast<usize>(height - 1), lastRow) == false ||
        foundation::TryAdd(lastRow, rowBytes, lastRow) == false || pixels.GetSize() < lastRow)
    {
        return false;
    }
    ByteWriter writer(output);
    writer.WriteBytes(SIGNATURE.GetData(), SIGNATURE_BYTES);

    usize start = BeginChunk(writer, static_cast<uint32>(HEADER_DATA_BYTES), "IHDR");
    writer.WriteBigEndian32(width);
    writer.WriteBigEndian32(height);
    writer.WriteByte(BIT_DEPTH);
    writer.WriteByte(COLOR_TYPE_RGBA);
    writer.WriteByte(0); // Compression method 0: deflate.
    writer.WriteByte(0); // Filter method 0: adaptive filtering with five types.
    writer.WriteByte(0); // No interlace.
    EndChunk(writer, start);

    const usize streamBytes = expected - SIGNATURE_BYTES - CHUNK_OVERHEAD_BYTES - HEADER_DATA_BYTES -
                              CHUNK_OVERHEAD_BYTES - CHUNK_OVERHEAD_BYTES;
    start = BeginChunk(writer, static_cast<uint32>(streamBytes), "IDAT");
    writer.WriteByte(ZLIB_METHOD);
    writer.WriteByte(ZLIB_FLAGS);
    uint32 adlerLow = 1;
    uint32 adlerHigh = 0;
    // Raw stream position: row y occupies [y * (rowBytes + 1), (y + 1) * (rowBytes + 1)), filter byte first.
    usize remaining = raw;
    usize position = 0;
    while (remaining > 0)
    {
        const usize block = remaining < MAX_STORED_BLOCK_BYTES ? remaining : MAX_STORED_BLOCK_BYTES;
        writer.WriteByte(block == remaining ? FINAL_STORED_BLOCK : uint8{0});
        writer.WriteLittleEndian16(static_cast<foundation::uint16>(block));
        writer.WriteLittleEndian16(static_cast<foundation::uint16>(~block & MAX_STORED_BLOCK_BYTES));
        for (usize index = 0; index < block; ++index)
        {
            const usize row = position / (rowBytes + 1);
            const usize column = position % (rowBytes + 1);
            const uint8 value = column == 0 ? uint8{0} : pixels[row * rowPitch + column - 1];
            writer.WriteByte(value);
            adlerLow = (adlerLow + value) % ADLER_MODULUS;
            adlerHigh = (adlerHigh + adlerLow) % ADLER_MODULUS;
            ++position;
        }
        remaining -= block;
    }
    writer.WriteBigEndian32((adlerHigh << ADLER_HALF_SHIFT) | adlerLow);
    EndChunk(writer, start);

    start = BeginChunk(writer, 0, "IEND");
    EndChunk(writer, start);
    return writer.GetOffset() == expected;
}
} // namespace ludus::runtime::sequence_capture::detail
