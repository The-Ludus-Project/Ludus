#include "voxel_golden_corpus.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/content/voxel/magica_voxel.h>
#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_raycast.h>
#include <ludus/content/voxel/voxel_source.h>

#include <bit>
#include <initializer_list>
#include <span>

namespace ludus::content::voxel::testing
{
namespace
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::StaticArray;
using foundation::uint64;
using foundation::math::Vector3d;

// Ludus cell (x, y, z) is MagicaVoxel voxel (x, SizeZ - 1 - z, y): the scene below is authored in both spaces.
constexpr std::string_view GOLDEN_SOURCE = R"({
  "format": "ludus.voxel-source",
  "version": 1,
  "cellSizeMetres": 0.25,
  "size": [20, 18, 17],
  "palette": [
    {"baseColor": [120, 110, 96]},
    {"baseColor": [64, 128, 200]},
    {"baseColor": [255, 214, 140]}
  ],
  "boxes": [
    {"minimum": [0, 0, 0], "maximum": [16, 16, 16], "material": 1},
    {"minimum": [16, 0, 0], "maximum": [18, 16, 16], "material": 2},
    {"minimum": [18, 4, 0], "maximum": [20, 8, 4], "material": 2},
    {"minimum": [0, 16, 0], "maximum": [4, 18, 4], "material": 3}
  ],
  "cells": [[5, 16, 5, 2], [9, 17, 13, 3], [0, 0, 16, 2]]
}
)";

/// MagicaVoxel extents of the scene: Ludus (20, 18, 17) seen Z-up.
constexpr uint32 VOX_SIZE_X = 20;
constexpr uint32 VOX_SIZE_Y = 17;
constexpr uint32 VOX_SIZE_Z = 18;
constexpr uint32 VOX_VERSION = 200;
constexpr usize RGBA_ENTRY_COUNT = 256;
constexpr usize GOLDEN_PALETTE_COUNT = 3;
constexpr usize RGB_CHANNEL_COUNT = 3;
constexpr uint32 HIGH_WORD_SHIFT = 32;
constexpr uint8 OPAQUE_ALPHA = 255;

/// A half-open MagicaVoxel box and its palette index.
struct VoxBox final
{
    uint32 MinimumX;
    uint32 MaximumX;
    uint32 MinimumY;
    uint32 MaximumY;
    uint32 MinimumZ;
    uint32 MaximumZ;
    uint8 Index;
};

constexpr usize VOX_BOX_COUNT = 7;
// Boxes A, B, E and C of the source, then its three single cells, converted by hand to MagicaVoxel space.
constexpr StaticArray<VoxBox, VOX_BOX_COUNT> VOX_BOXES = {{
    VoxBox{0, 16, 1, 17, 0, 16, 1},
    VoxBox{16, 18, 1, 17, 0, 16, 2},
    VoxBox{18, 20, 13, 17, 4, 8, 2},
    VoxBox{0, 4, 13, 17, 16, 18, 3},
    VoxBox{5, 6, 11, 12, 16, 17, 2},
    VoxBox{9, 10, 3, 4, 17, 18, 3},
    VoxBox{0, 1, 0, 1, 0, 1, 2},
}};

constexpr StaticArray<StaticArray<uint8, RGB_CHANNEL_COUNT>, GOLDEN_PALETTE_COUNT> GOLDEN_COLORS = {{
    {{120, 110, 96}},
    {{64, 128, 200}},
    {{255, 214, 140}},
}};

/// Byte writer for the fixture and digest input; reports allocation failure once at the end.
class ByteWriter final
{
public:
    void WriteBytes(std::string_view text) noexcept
    {
        for (const char character : text)
        {
            WriteUint8(static_cast<uint8>(character));
        }
    }
    void WriteUint8(uint8 value) noexcept
    {
        mIsOk = mIsOk == true && mBytes.TryAdd(value) == true;
    }
    void WriteUint32(uint32 value) noexcept
    {
        StaticArray<uint8, sizeof(uint32)> bytes{};
        [[maybe_unused]] const bool isWritten =
            foundation::TryWriteLittleEndian(value, BorrowedView<uint8>(bytes.GetData(), bytes.GetSize()));
        for (const uint8 byte : bytes)
        {
            WriteUint8(byte);
        }
    }
    void WriteUint64(uint64 value) noexcept
    {
        WriteUint32(static_cast<uint32>(value));
        WriteUint32(static_cast<uint32>(value >> HIGH_WORD_SHIFT));
    }
    /// Write a chunk header for content and children of the given sizes.
    void WriteChunkHeader(std::string_view id, usize contentBytes, usize childrenBytes) noexcept
    {
        WriteBytes(id);
        WriteUint32(static_cast<uint32>(contentBytes));
        WriteUint32(static_cast<uint32>(childrenBytes));
    }
    [[nodiscard]] bool IsOk() const noexcept
    {
        return mIsOk;
    }
    [[nodiscard]] Array<uint8>& GetBytes() noexcept
    {
        return mBytes;
    }

private:
    Array<uint8> mBytes;
    bool mIsOk = true;
};

constexpr usize RAY_COUNT = 10;
constexpr float64 UNLIMITED = 1.0e9;

// Rays through a uniform chunk face, shared and uniform blocks, a start inside an occupied cell, a corner entry,
// a grazing face plane, rays that leave or never reach the grid and an oblique ray.
constexpr StaticArray<VoxelRay, RAY_COUNT> GOLDEN_RAYS = {{
    VoxelRay{Vector3d{-1.0, 8.5, 8.5}, Vector3d{1.0, 0.0, 0.0}, UNLIMITED},
    VoxelRay{Vector3d{19.5, 8.5, 8.5}, Vector3d{-1.0, 0.0, 0.0}, UNLIMITED},
    VoxelRay{Vector3d{19.5, 5.5, 2.5}, Vector3d{-1.0, 0.0, 0.0}, UNLIMITED},
    VoxelRay{Vector3d{2.5, 30.0, 2.5}, Vector3d{0.0, -1.0, 0.0}, UNLIMITED},
    VoxelRay{Vector3d{-2.0, -2.0, 8.5}, Vector3d{1.0, 1.0, 0.0}, UNLIMITED},
    VoxelRay{Vector3d{-1.0, 16.0, 8.5}, Vector3d{1.0, 0.0, 0.0}, UNLIMITED},
    VoxelRay{Vector3d{10.0, 20.0, 8.0}, Vector3d{0.0, 1.0, 0.0}, UNLIMITED},
    VoxelRay{Vector3d{18.5, 12.5, 16.5}, Vector3d{0.0, 0.0, 1.0}, UNLIMITED},
    VoxelRay{Vector3d{25.0, 17.5, -3.0}, Vector3d{-1.0, -0.25, 0.5}, UNLIMITED},
    VoxelRay{Vector3d{9.5, 17.5, 30.0}, Vector3d{0.0, 0.0, -1.0}, UNLIMITED},
}};

[[nodiscard]] bool AreGridsEqual(const VoxelGrid& left, const VoxelGrid& right) noexcept
{
    return left.SizeX == right.SizeX && left.SizeY == right.SizeY && left.SizeZ == right.SizeZ &&
           left.CellSizeMicrometres == right.CellSizeMicrometres && left.Palette == right.Palette &&
           left.Cells == right.Cells;
}
} // namespace

std::string_view GetVoxelGoldenSource() noexcept
{
    return GOLDEN_SOURCE;
}

bool TryBuildVoxelGoldenMagicaVoxel(Array<uint8>& outBytes) noexcept
{
    usize voxelCount = 0;
    for (const VoxBox& box : VOX_BOXES)
    {
        voxelCount +=
            usize{box.MaximumX - box.MinimumX} * (box.MaximumY - box.MinimumY) * (box.MaximumZ - box.MinimumZ);
    }
    // Skipped chunks carry arbitrary content; the importer must step over them by their declared sizes.
    constexpr std::string_view SKIPPED_CONTENT = "skipped dictionary bytes";
    constexpr usize CHUNK_HEADER_BYTES = 12;
    constexpr usize SIZE_BYTES = 12;
    constexpr usize VOXEL_BYTES = 4;
    constexpr usize RGBA_BYTES = 4;
    constexpr usize SKIPPED_CHUNK_COUNT = 5;
    const usize xyziBytes = sizeof(uint32) + voxelCount * VOXEL_BYTES;
    const usize childrenBytes = CHUNK_HEADER_BYTES + SIZE_BYTES + CHUNK_HEADER_BYTES + xyziBytes +
                                SKIPPED_CHUNK_COUNT * (CHUNK_HEADER_BYTES + SKIPPED_CONTENT.size()) +
                                CHUNK_HEADER_BYTES + RGBA_ENTRY_COUNT * RGBA_BYTES;

    ByteWriter writer;
    writer.WriteBytes("VOX ");
    writer.WriteUint32(VOX_VERSION);
    writer.WriteChunkHeader("MAIN", 0, childrenBytes);
    writer.WriteChunkHeader("SIZE", SIZE_BYTES, 0);
    writer.WriteUint32(VOX_SIZE_X);
    writer.WriteUint32(VOX_SIZE_Y);
    writer.WriteUint32(VOX_SIZE_Z);
    writer.WriteChunkHeader("XYZI", xyziBytes, 0);
    writer.WriteUint32(static_cast<uint32>(voxelCount));
    // Author the voxels in reverse box order; the import must not depend on voxel order.
    for (usize i = VOX_BOXES.GetSize(); i > 0; --i)
    {
        const VoxBox& box = VOX_BOXES[i - 1];
        for (uint32 z = box.MinimumZ; z < box.MaximumZ; ++z)
        {
            for (uint32 y = box.MinimumY; y < box.MaximumY; ++y)
            {
                for (uint32 x = box.MinimumX; x < box.MaximumX; ++x)
                {
                    writer.WriteUint8(static_cast<uint8>(x));
                    writer.WriteUint8(static_cast<uint8>(y));
                    writer.WriteUint8(static_cast<uint8>(z));
                    writer.WriteUint8(box.Index);
                }
            }
        }
    }
    for (const std::string_view id : {"nTRN", "nGRP", "nSHP", "LAYR", "MATL"})
    {
        writer.WriteChunkHeader(id, SKIPPED_CONTENT.size(), 0);
        writer.WriteBytes(SKIPPED_CONTENT);
    }
    writer.WriteChunkHeader("RGBA", RGBA_ENTRY_COUNT * RGBA_BYTES, 0);
    for (usize entry = 0; entry < RGBA_ENTRY_COUNT; ++entry)
    {
        // Entries past the highest used index must not reach the palette.
        const bool isUsed = entry < GOLDEN_PALETTE_COUNT;
        writer.WriteUint8(isUsed == true ? GOLDEN_COLORS[entry][0] : static_cast<uint8>(entry));
        writer.WriteUint8(isUsed == true ? GOLDEN_COLORS[entry][1] : static_cast<uint8>(OPAQUE_ALPHA - entry));
        writer.WriteUint8(isUsed == true ? GOLDEN_COLORS[entry][2] : static_cast<uint8>(entry / 2));
        writer.WriteUint8(OPAQUE_ALPHA);
    }
    if (writer.IsOk() == false)
    {
        return false;
    }
    outBytes.Swap(writer.GetBytes());
    return true;
}

bool TryComputeVoxelGoldenDigest(foundation::Fingerprint128& outDigest) noexcept
{
    VoxelGrid sourceGrid;
    if (TryParseVoxelSource(GOLDEN_SOURCE, sourceGrid).IsSuccess() == false)
    {
        return false;
    }
    Array<uint8> voxFile;
    VoxelGrid importedGrid;
    if (TryBuildVoxelGoldenMagicaVoxel(voxFile) == false ||
        TryImportMagicaVoxel(voxFile.AsView(), GOLDEN_CELL_SIZE_MICROMETRES, importedGrid).IsSuccess() == false)
    {
        return false;
    }
    Array<uint8> sourceBytes;
    Array<uint8> repeatedBytes;
    Array<uint8> importedBytes;
    if (TryCookVoxelGrid(sourceGrid, sourceBytes).IsSuccess() == false ||
        TryCookVoxelGrid(sourceGrid, repeatedBytes).IsSuccess() == false ||
        TryCookVoxelGrid(importedGrid, importedBytes).IsSuccess() == false)
    {
        return false;
    }
    if ((sourceBytes == repeatedBytes) == false || (sourceBytes == importedBytes) == false)
    {
        return false;
    }
    VoxelGrid decodedGrid;
    if (TryDecodeVoxelAsset(sourceBytes.AsView(), decodedGrid).IsSuccess() == false ||
        AreGridsEqual(decodedGrid, sourceGrid) == false)
    {
        return false;
    }

    ByteWriter digestInput;
    digestInput.WriteUint64(sourceBytes.GetSize());
    for (const uint8 byte : sourceBytes)
    {
        digestInput.WriteUint8(byte);
    }
    for (const VoxelRay& ray : GOLDEN_RAYS)
    {
        VoxelRayHit hit;
        if (RaycastVoxelCells(decodedGrid, ray, hit) != VoxelStatus::Success)
        {
            return false;
        }
        digestInput.WriteUint8(hit.IsHit == true ? 1 : 0);
        digestInput.WriteUint32(hit.CellX);
        digestInput.WriteUint32(hit.CellY);
        digestInput.WriteUint32(hit.CellZ);
        digestInput.WriteUint32(hit.Material);
        digestInput.WriteUint8(static_cast<uint8>(hit.EnteredFace));
        digestInput.WriteUint64(std::bit_cast<uint64>(hit.Distance));
    }
    if (digestInput.IsOk() == false)
    {
        return false;
    }
    const Array<uint8>& bytes = digestInput.GetBytes();
    outDigest = foundation::StableFingerprint128(std::span<const uint8>(bytes.GetData(), bytes.GetSize()));
    return true;
}

bool RunVoxelGoldenCorpus() noexcept
{
    foundation::Fingerprint128 digest{};
    return TryComputeVoxelGoldenDigest(digest) == true && digest.Low == EXPECTED_VOXEL_GOLDEN_DIGEST.Low &&
           digest.High == EXPECTED_VOXEL_GOLDEN_DIGEST.High;
}
} // namespace ludus::content::voxel::testing
