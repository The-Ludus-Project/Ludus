#include "voxel_reader.h"

#include "../front_end_support.h"
#include "../transform_utilities.h"

#include <ludus/content/scene_format/limits.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/voxel/voxel_mesh.h>
#include <ludus/foundation/containers/borrowed_view.hpp>

namespace ludus::content::scene_cook::importers::voxel_asset
{
namespace
{
using foundation::uint16;
using foundation::uint64;
using voxel::VoxelChunkCoordinate;
using voxel::VoxelChunkMesh;
using voxel::VoxelGrid;
using voxel::VoxelMaterial;
using voxel::VoxelMeshSection;
using voxel::VoxelMeshVertex;
using voxel::VoxelResult;
using voxel::VoxelStatus;

constexpr std::string_view MAGICA_VOXEL_MAGIC = "VOX ";
/// The voxel source's "format" value as it appears in the document.
constexpr std::string_view QUOTED_VOXEL_SOURCE_FORMAT = "\"ludus.voxel-source\"";
static_assert(QUOTED_VOXEL_SOURCE_FORMAT.substr(1, QUOTED_VOXEL_SOURCE_FORMAT.size() - 2) ==
              voxel::VOXEL_SOURCE_FORMAT);
constexpr float64 UNORM_SCALE = 1.0 / voxel_format::UNORM_MAXIMUM;
/// Bytes to mebibytes in messages, as a right shift.
constexpr uint32 MEBIBYTE_SHIFT = 20;

[[nodiscard]] std::string_view DescribeStatus(VoxelStatus status) noexcept
{
    switch (status)
    {
        case VoxelStatus::InvalidSyntax:
            return "the file is not well formed";
        case VoxelStatus::Truncated:
            return "the file ends early";
        case VoxelStatus::UnsupportedVersion:
            return "the file version is not supported; save it from a current MagicaVoxel or as voxel source version 1";
        case VoxelStatus::Unsupported:
            return "the file holds more than one model; export each model to its own file";
        case VoxelStatus::MissingField:
            return "a required entry is missing";
        case VoxelStatus::UnknownField:
            return "the file has a field that the voxel source format does not define";
        case VoxelStatus::WrongType:
            return "a value has the wrong type";
        case VoxelStatus::DuplicateEntry:
            return "an entry or cell is given twice";
        case VoxelStatus::OutOfRange:
            return "a value is out of range";
        case VoxelStatus::CapacityExceeded:
            return "the grid is too large; split it into several files";
        case VoxelStatus::Success:
        case VoxelStatus::InvalidArgument:
        case VoxelStatus::NonCanonical:
        case VoxelStatus::AllocationFailed:
            break;
    }
    return "the voxel file is invalid";
}

/// Log a parse failure with its field, entry and byte offset, and map it to the import status.
[[nodiscard]] Status
ReportFailure(const VoxelResult& result, std::string_view entryName, DiagnosticLog& inoutLog) noexcept
{
    if (result.Status == VoxelStatus::AllocationFailed)
    {
        return Status::OutOfMemory;
    }
    MessageBuilder message;
    message.Append(DescribeStatus(result.Status));
    if (result.Field.empty() == false)
    {
        message.Append(" (").Append(result.Field);
        if (result.Index != voxel::VOXEL_NO_INDEX)
        {
            message.Append(" entry ").AppendUnsigned(result.Index);
        }
        message.Append(")");
    }
    if (result.Offset != voxel::VOXEL_UNKNOWN_OFFSET)
    {
        message.Append(" at byte ").AppendUnsigned(result.Offset);
    }
    std::string_view code = codes::MALFORMED_INPUT;
    if (result.Status == VoxelStatus::CapacityExceeded)
    {
        code = codes::LIMIT_EXCEEDED;
    }
    else if (result.Status == VoxelStatus::Unsupported || result.Status == VoxelStatus::UnsupportedVersion)
    {
        code = codes::UNSUPPORTED_FEATURE;
    }
    (void)inoutLog.Add(DiagnosticSeverity::Error, code, entryName, 0, message.GetView());
    return Status::Invalid;
}

/// Map a palette entry to a metallic-roughness material that emits its nits tinted by the base color.
[[nodiscard]] Status AddMaterial(const VoxelMaterial& source, uint16 paletteIndex, SceneIr& inoutScene) noexcept
{
    MessageBuilder name;
    name.Append("Palette ").AppendUnsigned(paletteIndex);
    IrMaterial material;
    if (material.Name.TryAssign(name.GetView()) != foundation::StringStatus::Ok ||
        material.SourceType.TryAssign("voxel_palette") != foundation::StringStatus::Ok)
    {
        return Status::OutOfMemory;
    }
    const uint8 encoded[IR_RGB_CHANNEL_COUNT] = {source.Red, source.Green, source.Blue};
    for (usize channel = 0; channel < IR_RGB_CHANNEL_COUNT; ++channel)
    {
        const float32 unit = static_cast<float32>(static_cast<float64>(encoded[channel]) * UNORM_SCALE);
        material.BaseColour[channel] = static_cast<float64>(math::DecodeSrgb(unit));
    }
    material.IsUntexturedReflectanceExact = true;
    material.Roughness = static_cast<float64>(source.Roughness) * UNORM_SCALE;
    material.Metallic = static_cast<float64>(source.Metallic) * UNORM_SCALE;
    if (source.EmissionNits > 0.0F)
    {
        const float64 nits = static_cast<float64>(source.EmissionNits);
        const float64 luminance = ComputeRec709Luminance(material.BaseColour);
        for (usize channel = 0; channel < IR_RGB_CHANNEL_COUNT; ++channel)
        {
            // Black has no tint to normalize, so it emits white.
            material.Emission[channel] = luminance > 0.0 ? material.BaseColour[channel] / luminance * nits : nits;
        }
    }
    material.SourceFile = 0;
    return inoutScene.Materials.TryAdd(static_cast<IrMaterial&&>(material)) == true ? Status::Ok : Status::OutOfMemory;
}

/// Shape number of each palette index, created on first use.
class PaletteShapes final
{
public:
    [[nodiscard]] bool Initialize(usize paletteCount) noexcept
    {
        if (mShapes.TryResize(paletteCount + 1) == false)
        {
            return false;
        }
        for (uint32& shape : mShapes)
        {
            shape = IR_NONE;
        }
        return true;
    }

    /// Mark a palette index as used by at least one exposed face.
    void MarkUsed(uint16 paletteIndex) noexcept
    {
        mShapes[paletteIndex] = 0;
    }

    /// Create the material, mesh and shape of every used index, in ascending palette index.
    [[nodiscard]] Status CreateShapes(const VoxelGrid& grid, SceneIr& inoutScene) noexcept
    {
        const float64 cellMetres =
            static_cast<float64>(grid.CellSizeMicrometres) / voxel_format::CELL_SIZE_UNITS_PER_METRE;
        for (usize paletteIndex = 1; paletteIndex < mShapes.GetSize(); ++paletteIndex)
        {
            if (mShapes[paletteIndex] == IR_NONE)
            {
                continue;
            }
            const Status added =
                AddMaterial(grid.Palette[paletteIndex - 1], static_cast<uint16>(paletteIndex), inoutScene);
            if (added != Status::Ok)
            {
                return added;
            }
            const uint32 number = static_cast<uint32>(inoutScene.Shapes.GetSize());
            const IrMaterial& material = inoutScene.Materials[number];
            IrShape shape;
            shape.Mesh = number;
            shape.Material = number;
            shape.SourceFile = 0;
            shape.Transform = MakeScale(math::Vector3d{cellMetres, cellMetres, cellMetres});
            ApplyMaterialEmission(material, false, shape);
            if (shape.IsEmissionOptional == true)
            {
                ++inoutScene.Lights.Area;
            }
            if (inoutScene.Meshes.TryAdd(IrMesh{}) == false || inoutScene.WorldShapes.TryAdd(number) == false ||
                inoutScene.Shapes.TryAdd(shape) == false)
            {
                return Status::OutOfMemory;
            }
            mShapes[paletteIndex] = number;
        }
        return Status::Ok;
    }

    [[nodiscard]] uint32 GetShape(uint16 paletteIndex) const noexcept
    {
        return mShapes[paletteIndex];
    }

private:
    Array<uint32> mShapes;
};

[[nodiscard]] bool AppendVertex(const VoxelMeshVertex& vertex, IrMesh& inoutMesh) noexcept
{
    for (const float32 component : {vertex.PositionGrid.X, vertex.PositionGrid.Y, vertex.PositionGrid.Z})
    {
        if (inoutMesh.Positions.TryAdd(component) == false)
        {
            return false;
        }
    }
    for (const float32 component : {vertex.NormalGrid.X, vertex.NormalGrid.Y, vertex.NormalGrid.Z})
    {
        if (inoutMesh.Normals.TryAdd(component) == false)
        {
            return false;
        }
    }
    return inoutMesh.Uvs.TryAdd(vertex.Uv.X) == true && inoutMesh.Uvs.TryAdd(vertex.Uv.Y) == true;
}

/// Append one material run of a chunk mesh, renumbering the vertices it uses.
/// @param inoutRemap One entry per chunk vertex, all IR_NONE on entry and on success.
[[nodiscard]] bool AppendSection(const VoxelChunkMesh& chunk,
                                 const VoxelMeshSection& section,
                                 Array<uint32>& inoutRemap,
                                 IrMesh& inoutMesh) noexcept
{
    const usize end = usize{section.FirstIndex} + section.IndexCount;
    for (usize i = section.FirstIndex; i < end; ++i)
    {
        const uint32 source = chunk.Indices[i];
        if (inoutRemap[source] == IR_NONE)
        {
            inoutRemap[source] = static_cast<uint32>(inoutMesh.GetVertexCount());
            if (AppendVertex(chunk.Vertices[source], inoutMesh) == false)
            {
                return false;
            }
        }
        if (inoutMesh.Indices.TryAdd(inoutRemap[source]) == false)
        {
            return false;
        }
    }
    for (usize i = section.FirstIndex; i < end; ++i)
    {
        inoutRemap[chunk.Indices[i]] = IR_NONE;
    }
    return true;
}

/// Whether a corner lies on a chunk boundary plane, where a neighbouring chunk may repeat it.
[[nodiscard]] bool IsOnChunkBoundary(const VoxelMeshVertex& vertex) noexcept
{
    for (const float32 component : {vertex.PositionGrid.X, vertex.PositionGrid.Y, vertex.PositionGrid.Z})
    {
        if (static_cast<uint32>(component) % voxel_format::CHUNK_EDGE_CELLS == 0)
        {
            return true;
        }
    }
    return false;
}

/// Lower bound of the cooked geometry bytes of one chunk; corners a neighbour may share are not counted.
[[nodiscard]] uint64 CountMinimumBytes(const VoxelChunkMesh& chunk) noexcept
{
    uint64 bytes = uint64{chunk.Indices.GetSize()} * sizeof(uint32);
    for (const VoxelMeshVertex& vertex : chunk.Vertices)
    {
        bytes += IsOnChunkBoundary(vertex) == true ? 0 : sizeof(scene_format::VertexRecordV6);
    }
    return bytes;
}

/// Build every chunk mesh once and hand it to visit(mesh) -> Status, stopping at the first failure.
template <typename Visitor>
[[nodiscard]] Status
VisitChunkMeshes(const VoxelGrid& grid, const Cancellation* cancelOrNull, const Visitor& visit) noexcept
{
    const VoxelChunkCoordinate counts = voxel::GetVoxelChunkCounts(grid);
    VoxelChunkMesh mesh;
    for (uint32 z = 0; z < counts.Z; ++z)
    {
        for (uint32 y = 0; y < counts.Y; ++y)
        {
            for (uint32 x = 0; x < counts.X; ++x)
            {
                if (IsCancelled(cancelOrNull) == true)
                {
                    return Status::Cancelled;
                }
                const VoxelChunkCoordinate chunk{ .X = x, .Y = y, .Z = z };
                if (voxel::TryBuildVoxelChunkMesh(grid, chunk, mesh).IsSuccess() == false)
                {
                    return Status::OutOfMemory;
                }
                const Status visited = visit(mesh);
                if (visited != Status::Ok)
                {
                    return visited;
                }
            }
        }
    }
    return Status::Ok;
}

/// Add the exposed faces of every chunk to one mesh per palette entry.
[[nodiscard]] Status AddFaces(const VoxelGrid& grid,
                              std::string_view entryName,
                              SceneIr& inoutScene,
                              DiagnosticLog& inoutLog,
                              const Cancellation* cancelOrNull) noexcept
{
    PaletteShapes shapes;
    if (shapes.Initialize(grid.Palette.GetSize()) == false)
    {
        return Status::OutOfMemory;
    }
    // The first pass sizes the product, so a grid that cannot fit is refused before its triangles are kept.
    uint64 minimumBytes = 0;
    IrVoxelGrid& facts = inoutScene.Voxels;
    Status status = VisitChunkMeshes(grid, cancelOrNull, [&](const VoxelChunkMesh& mesh) noexcept {
        for (const VoxelMeshSection& section : mesh.Sections)
        {
            shapes.MarkUsed(section.Material);
        }
        facts.ChunksWithFaces += mesh.Indices.IsEmpty() == true ? 0 : 1;
        facts.Faces += mesh.Indices.GetSize() / voxel::VOXEL_FACE_INDEX_COUNT;
        minimumBytes += CountMinimumBytes(mesh);
        return Status::Ok;
    });
    if (status != Status::Ok)
    {
        return status;
    }
    if (facts.Faces == 0)
    {
        (void)inoutLog.Add(DiagnosticSeverity::Error,
                           codes::MALFORMED_INPUT,
                           entryName,
                           0,
                           "the voxel file has no filled cell, so there is nothing to draw; add at least one voxel");
        return Status::Invalid;
    }
    if (minimumBytes > scene_format::IMPORT_LIMITS.BundleBytes)
    {
        MessageBuilder message;
        message.Append("the grid's ")
            .AppendUnsigned(facts.Faces)
            .Append(" exposed faces need at least ")
            .AppendUnsigned(minimumBytes >> MEBIBYTE_SHIFT)
            .Append(" MiB; one import holds ")
            .AppendUnsigned(scene_format::IMPORT_LIMITS.BundleBytes >> MEBIBYTE_SHIFT)
            .Append(" MiB. Split the model into several files");
        (void)inoutLog.Add(DiagnosticSeverity::Error, codes::LIMIT_EXCEEDED, entryName, 0, message.GetView());
        return Status::Invalid;
    }
    status = shapes.CreateShapes(grid, inoutScene);
    if (status != Status::Ok)
    {
        return status;
    }
    Array<uint32> remap;
    return VisitChunkMeshes(grid, cancelOrNull, [&](const VoxelChunkMesh& mesh) noexcept {
        const usize previousSize = remap.GetSize();
        if (previousSize < mesh.Vertices.GetSize())
        {
            if (remap.TryResize(mesh.Vertices.GetSize()) == false)
            {
                return Status::OutOfMemory;
            }
            for (usize i = previousSize; i < remap.GetSize(); ++i)
            {
                remap[i] = IR_NONE;
            }
        }
        for (const VoxelMeshSection& section : mesh.Sections)
        {
            if (AppendSection(mesh, section, remap, inoutScene.Meshes[shapes.GetShape(section.Material)]) == false)
            {
                return Status::OutOfMemory;
            }
        }
        return Status::Ok;
    });
}
} // namespace

bool IsMagicaVoxelPrefix(std::string_view prefix) noexcept
{
    return prefix.substr(0, MAGICA_VOXEL_MAGIC.size()) == MAGICA_VOXEL_MAGIC;
}

bool IsVoxelSourcePrefix(std::string_view prefix) noexcept
{
    return prefix.find(QUOTED_VOXEL_SOURCE_FORMAT) != std::string_view::npos;
}

Status ReadScene(std::span<const uint8> entryBytes,
                 std::string_view entryName,
                 SceneIr& outScene,
                 DiagnosticLog& inoutLog,
                 const Cancellation* cancelOrNull) noexcept
{
    SceneIr freshScene;
    outScene = static_cast<SceneIr&&>(freshScene);
    if (AddSourceFile(outScene, entryName, Hash(entryBytes)) == false)
    {
        return Status::OutOfMemory;
    }
    const std::string_view text(reinterpret_cast<const char*>(entryBytes.data()), entryBytes.size());
    const bool isMagicaVoxel = IsMagicaVoxelPrefix(text);
    VoxelGrid grid;
    const VoxelResult parsed =
        isMagicaVoxel == true
            ? voxel::TryImportMagicaVoxel(foundation::BorrowedView<const uint8>(entryBytes.data(), entryBytes.size()),
                                          DEFAULT_MAGICA_VOXEL_CELL_SIZE_MICROMETRES,
                                          grid)
            : voxel::TryParseVoxelSource(text, grid);
    if (parsed.IsSuccess() == false)
    {
        return ReportFailure(parsed, entryName, inoutLog);
    }
    if (isMagicaVoxel == true)
    {
        (void)inoutLog.Add(DiagnosticSeverity::Info,
                           codes::VOXEL_SCALE_ASSUMED,
                           entryName,
                           0,
                           "MagicaVoxel files have no scale: one voxel is 0.1 m. Scale the placed entity to resize it");
        (void)inoutLog.Add(DiagnosticSeverity::Info,
                           codes::MATERIAL_APPROXIMATED,
                           entryName,
                           0,
                           "only palette colors are read; MagicaVoxel transparency and material settings are ignored");
    }
    const VoxelChunkCoordinate counts = voxel::GetVoxelChunkCounts(grid);
    outScene.Voxels.IsPresent = true;
    outScene.Voxels.SizeX = grid.SizeX;
    outScene.Voxels.SizeY = grid.SizeY;
    outScene.Voxels.SizeZ = grid.SizeZ;
    outScene.Voxels.CellSizeMicrometres = grid.CellSizeMicrometres;
    outScene.Voxels.Chunks = counts.X * counts.Y * counts.Z;
    return AddFaces(grid, entryName, outScene, inoutLog, cancelOrNull);
}
} // namespace ludus::content::scene_cook::importers::voxel_asset
