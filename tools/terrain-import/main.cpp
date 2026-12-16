// Private host bridge for import_dtm.py. The staging directory contains one field
// (sample count per side, cells per page, spacing in metres, then Float32 heights,
// little-endian). Only the standard terrain manifest and page pack are shipped.
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/filesystem/persistence.hpp>
#include <ludus/foundation/hash/hash.hpp>

#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/content/terrain_format/limits.h>

#include <bit>

namespace
{
namespace terrain = ludus::content::terrain;
namespace format = ludus::content::terrain_format;
namespace filesystem = ludus::foundation::filesystem;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::int32;
using ludus::foundation::MakeSpan;
using ludus::foundation::TryReadLittleEndian;
using ludus::foundation::TryWriteLittleEndian;
using ludus::foundation::uint32;
using ludus::foundation::uint8;
using ludus::foundation::usize;
using terrain::TerrainCookStatus;

constexpr usize HEADER_BYTES = 2 * sizeof(uint32) + sizeof(float32);
constexpr usize MAX_SIDE = terrain::MAX_TERRAIN_FIELD_AXIS_SAMPLES;
constexpr usize MAX_INPUT_BYTES = HEADER_BYTES + MAX_SIDE * MAX_SIDE * sizeof(float32);
constexpr float32 HEIGHT_QUANTUM_METRES = 1.0F / 4096.0F;

bool ReadField(Array<uint8>& outBytes) noexcept
{
    filesystem::Directory root;
    filesystem::File input;
    if (root.Open(".").Succeeded() == false || root.OpenRead("field.bin", input).Succeeded() == false ||
        input.Size() < HEADER_BYTES || input.Size() > MAX_INPUT_BYTES ||
        outBytes.TryResize(static_cast<usize>(input.Size())) == false)
    {
        return false;
    }
    const filesystem::ReadResult result = input.ReadAt(0, MakeSpan(outBytes));
    return result.Outcome.Succeeded() == true && result.BytesRead == outBytes.GetSize();
}

bool CookField(const Array<uint8>& bytes, terrain::TerrainCookedRevision& outRevision) noexcept
{
    uint32 side = 0;
    uint32 cells = 0;
    uint32 spacingBits = 0;
    if (TryReadLittleEndian({bytes.GetData(), sizeof(uint32)}, side) == false ||
        TryReadLittleEndian({bytes.GetData() + sizeof(uint32), sizeof(uint32)}, cells) == false ||
        TryReadLittleEndian({bytes.GetData() + 2 * sizeof(uint32), sizeof(float32)}, spacingBits) == false ||
        side < terrain::MIN_TERRAIN_FIELD_AXIS_SAMPLES || side > MAX_SIDE || cells == 0 ||
        cells > format::MAX_PAGE_AXIS_CELLS || (side - 1) % cells != 0 ||
        bytes.GetSize() != HEADER_BYTES + static_cast<usize>(side) * side * sizeof(float32))
    {
        return false;
    }
    Array<float32> heights;
    if (heights.TryResize(static_cast<usize>(side) * side) == false)
    {
        return false;
    }
    for (usize i = 0; i < heights.GetSize(); ++i)
    {
        uint32 bits = 0;
        if (TryReadLittleEndian({bytes.GetData() + HEADER_BYTES + i * sizeof(float32), sizeof(float32)}, bits) == false)
        {
            return false;
        }
        heights[i] = std::bit_cast<float32>(bits);
    }
    terrain::TerrainRevisionLayout layout;
    layout.Revision = 1;
    layout.RecipeVersion = 1;
    layout.SourceDigest = ludus::foundation::StableFingerprint128(MakeSpan(bytes));
    layout.PagesX = (side - 1) / cells;
    layout.PagesZ = layout.PagesX;
    layout.CellsPerPage = cells;
    layout.SpacingMetres = std::bit_cast<float32>(spacingBits);
    layout.Codec = { .Encoding = terrain::TerrainHeightEncoding::Signed32, .QuantumMetres = HEIGHT_QUANTUM_METRES };
    const terrain::TerrainFieldGrid grid{side, side, layout.SpacingMetres, layout.SpacingMetres};
    return terrain::TryCookTerrainRevision(layout, grid, heights.AsView(), outRevision) == TerrainCookStatus::Success;
}

// Read every page through the production decoder. Feed only decoded samples to
// downstream measurements and mesh construction, including the transition strip.
bool DecodeField(const terrain::TerrainCookedRevision& revision, Array<uint8>& outGrid) noexcept
{
    terrain::TerrainManifest manifest;
    if (terrain::TryReadTerrainManifest(revision.GetManifestBytes(), manifest) != TerrainCookStatus::Success)
    {
        return false;
    }
    const terrain::TerrainRevisionLayout& layout = manifest.GetLayout();
    const usize cells = layout.CellsPerPage;
    const usize side = layout.PagesX * cells + 1;
    if (outGrid.TryResize(side * side * sizeof(float32)) == false)
    {
        return false;
    }
    const BorrowedView<const uint8> pack = revision.GetPagePackBytes();
    const BorrowedView<const terrain::TerrainPageRecord> records = manifest.GetPageRecords();
    for (usize i = 0; i < records.GetSize(); ++i)
    {
        const terrain::TerrainPageRecord& record = records[i];
        if (record.ByteOffset > pack.GetSize() || record.ByteSize > pack.GetSize() - record.ByteOffset)
        {
            return false;
        }
        terrain::TerrainPage page;
        if (terrain::TryReadTerrainPage(manifest,
                                        i,
                                        {pack.GetDataOrNull() + record.ByteOffset, record.ByteSize},
                                        page) != TerrainCookStatus::Success)
        {
            return false;
        }
        const usize originX = (i % layout.PagesX) * cells;
        const usize originZ = (i / layout.PagesX) * cells;
        for (usize z = 0; z <= cells; ++z)
        {
            for (usize x = 0; x <= cells; ++x)
            {
                float64 height = 0;
                const usize offset = ((originZ + z) * side + originX + x) * sizeof(float32);
                if (terrain::TryGetTerrainPageHeight(page, static_cast<int32>(x), static_cast<int32>(z), height) !=
                        TerrainCookStatus::Success ||
                    TryWriteLittleEndian(std::bit_cast<uint32>(static_cast<float32>(height)),
                                         {outGrid.GetData() + offset, sizeof(float32)}) == false)
                {
                    return false;
                }
            }
        }
    }
    return true;
}
} // namespace

int main()
{
    Array<uint8> bytes;
    terrain::TerrainCookedRevision revision;
    if (ReadField(bytes) == false || CookField(bytes, revision) == false)
    {
        return 1;
    }
    Array<uint8> decoded;
    if (DecodeField(revision, decoded) == false)
    {
        return 2;
    }
    filesystem::WriteDirectory output;
    filesystem::WriteOptions options;
    options.Condition = filesystem::WriteCondition::Missing;
    options.MaxBytes =
        revision.GetManifestBytes().GetSize() + revision.GetPagePackBytes().GetSize() + decoded.GetSize();
    if (output.Open(".").Succeeded() == false ||
        output.Publish("manifest.lutrn", MakeSpan(revision.GetManifestBytes()), options).Outcome.Succeeded() == false ||
        output.Publish("pages.bin", MakeSpan(revision.GetPagePackBytes()), options).Outcome.Succeeded() == false ||
        output.Publish("decoded.bin", MakeSpan(decoded), options).Outcome.Succeeded() == false)
    {
        return 2;
    }
    return 0;
}
