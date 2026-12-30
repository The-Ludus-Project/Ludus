#include <ludus/content/voxel/voxel_material_mesh_cache.h>

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::voxel
{
using namespace foundation;

namespace
{
constexpr uint32 NO_VERTEX = ~uint32{0};
/// Faces of a cell. A mesh of every face of every cell still has 32-bit corner and index numbers.
constexpr uint64 CELL_FACES = 6;
static_assert(uint64{voxel_format::MAX_GRID_CELLS} * CELL_FACES * VOXEL_FACE_INDEX_COUNT < NO_VERTEX);

/// Reserve storage for `size` elements. Growing at least doubles it, so repeated edits rarely move a mesh.
template <typename ElementType>
bool TryReserve(Array<ElementType>& inoutArray, usize size) noexcept
{
    const usize capacity = inoutArray.GetCapacity();
    return size <= capacity || inoutArray.TryEnsureCapacity(math::Max(size, 2 * capacity)) == true ||
           inoutArray.TryEnsureCapacity(size) == true;
}

/// Append to an array whose storage was reserved when the update was staged.
template <typename ElementType>
void AddReserved(Array<ElementType>& inoutArray, const ElementType& value) noexcept
{
    LUDUS_ASSERT(inoutArray.GetSize() < inoutArray.GetCapacity());
    inoutArray.Add(value);
}
} // namespace

bool VoxelMaterialMeshCache::TryBuild(const VoxelChunkMeshCache& cache) noexcept
{
    VoxelMaterialMeshCache built;
    built.mChunkCounts = cache.GetChunkCounts();
    if (built.mChunks.TryResize(cache.GetLinearChunkCount()) == false || built.mStaged.TryResize(1) == false)
    {
        return false;
    }
    const VoxelChunkCoordinate counts = cache.GetChunkCounts();
    for (uint32 chunkZ = 0; chunkZ < counts.Z; ++chunkZ)
    {
        for (uint32 chunkY = 0; chunkY < counts.Y; ++chunkY)
        {
            for (uint32 chunkX = 0; chunkX < counts.X; ++chunkX)
            {
                const VoxelChunkCoordinate chunk{ .X = chunkX, .Y = chunkY, .Z = chunkZ };
                const VoxelChunkMesh* meshOrNull = cache.GetChunkMeshOrNull(chunk);
                LUDUS_ASSERT(meshOrNull != nullptr);
                if (built.mStaged.TryResize(1) == false ||
                    built.stageChunk(GetVoxelChunkLinearIndex(counts, chunk), *meshOrNull, built.mStaged[0]) == false ||
                    built.reserveStaged() == false)
                {
                    return false;
                }
                built.PublishUpdate();
            }
        }
    }
    built.DiscardUpdate();
    *this = Move(built);
    return true;
}

bool VoxelMaterialMeshCache::TryStageUpdate(const VoxelChunkMeshUpdate& update) noexcept
{
    DiscardUpdate();
    Array<StagedChunk> staged;
    if (update.Chunks.GetSize() != update.Meshes.GetSize() || staged.TryResize(update.Chunks.GetSize()) == false)
    {
        return false;
    }
    for (usize index = 0; index < update.Chunks.GetSize(); ++index)
    {
        const VoxelChunkCoordinate& chunk = update.Chunks[index];
        if (chunk.X >= mChunkCounts.X || chunk.Y >= mChunkCounts.Y || chunk.Z >= mChunkCounts.Z)
        {
            return false;
        }
        const usize linearIndex = GetVoxelChunkLinearIndex(mChunkCounts, chunk);
        for (usize other = 0; other < index; ++other)
        {
            if (staged[other].Chunk == linearIndex)
            {
                return false;
            }
        }
        if (stageChunk(linearIndex, update.Meshes[index], staged[index]) == false)
        {
            return false;
        }
    }
    mStaged = Move(staged);
    if (reserveStaged() == false)
    {
        DiscardUpdate();
        return false;
    }
    return true;
}

void VoxelMaterialMeshCache::PublishUpdate() noexcept
{
    // Remove first, so that the new faces reuse the corners and never need more storage than was reserved.
    for (const StagedChunk& staged : mStaged)
    {
        const Array<ChunkSection>& sections = mChunks[staged.Chunk];
        for (usize section = 0; section < sections.GetSize(); ++section)
        {
            if (isKept(staged, section) == false)
            {
                removeSection(sections[section]);
            }
        }
    }
    for (StagedChunk& staged : mStaged)
    {
        Array<ChunkSection>& sections = mChunks[staged.Chunk];
        sections.Swap(staged.Sections);
        for (usize section = 0; section < sections.GetSize(); ++section)
        {
            const SectionSource& source = staged.Sources[section];
            if (source.UnchangedSection == 0)
            {
                addSection(static_cast<uint32>(staged.Chunk), static_cast<uint32>(section), source);
                continue;
            }
            // The faces stay where they are. Only the section's place in the chunk can differ.
            sections[section] = Move(staged.Sections[source.UnchangedSection - 1]);
            for (const uint32 face : sections[section].Faces)
            {
                mSlots[sections[section].Mesh].Owners[face].Section = static_cast<uint32>(section);
            }
        }
    }
    mStaged.Clear();
}

void VoxelMaterialMeshCache::DiscardUpdate() noexcept
{
    mStaged.Clear();
}

BorrowedView<const VoxelMaterialMesh> VoxelMaterialMeshCache::GetMeshes() const noexcept
{
    return mMeshes.AsView();
}

const VoxelMaterialMesh* VoxelMaterialMeshCache::FindMeshOrNull(uint16 material) const noexcept
{
    for (const VoxelMaterialMesh& mesh : mMeshes)
    {
        if (mesh.Material == material)
        {
            return mesh.Indices.IsEmpty() == true ? nullptr : &mesh;
        }
    }
    return nullptr;
}

bool VoxelMaterialMeshCache::findOrAddMesh(uint16 material, uint32& outMesh) noexcept
{
    for (usize index = 0; index < mMeshes.GetSize(); ++index)
    {
        if (mMeshes[index].Material == material)
        {
            outMesh = static_cast<uint32>(index);
            return true;
        }
    }
    VoxelMaterialMesh mesh;
    mesh.Material = material;
    if (mSlots.TryAdd({}) == false)
    {
        return false;
    }
    if (mMeshes.TryAdd(Move(mesh)) == false)
    {
        mSlots.RemoveLast();
        return false;
    }
    outMesh = static_cast<uint32>(mMeshes.GetSize() - 1);
    return true;
}

bool VoxelMaterialMeshCache::stageChunk(usize chunk, const VoxelChunkMesh& mesh, StagedChunk& outStaged) noexcept
{
    const usize sectionCount = mesh.Sections.GetSize();
    outStaged.Chunk = chunk;
    if (outStaged.Sections.TryResize(sectionCount) == false || outStaged.Sources.TryResize(sectionCount) == false ||
        (mRemap.GetSize() < mesh.Vertices.GetSize() && mRemap.TryResize(mesh.Vertices.GetSize(), NO_VERTEX) == false))
    {
        return false;
    }
    for (usize index = 0; index < sectionCount; ++index)
    {
        const VoxelMeshSection& section = mesh.Sections[index];
        ChunkSection& target = outStaged.Sections[index];
        SectionSource& source = outStaged.Sources[index];
        if (findOrAddMesh(section.Material, target.Mesh) == false ||
            source.Indices.TryEnsureCapacity(section.IndexCount) == false)
        {
            return false;
        }
        // Sections of a chunk share corners. Each mesh needs its own.
        bool isComplete = true;
        const usize end = usize{section.FirstIndex} + section.IndexCount;
        for (usize i = section.FirstIndex; i < end && isComplete == true; ++i)
        {
            uint32& local = mRemap[mesh.Indices[i]];
            if (local == NO_VERTEX)
            {
                local = static_cast<uint32>(source.Vertices.GetSize());
                isComplete = source.Vertices.TryAdd(mesh.Vertices[mesh.Indices[i]]);
            }
            AddReserved(source.Indices, local);
        }
        for (usize i = section.FirstIndex; i < end; ++i)
        {
            mRemap[mesh.Indices[i]] = NO_VERTEX;
        }
        if (isComplete == false || target.Vertices.TryResize(source.Vertices.GetSize()) == false ||
            target.Faces.TryResize(section.IndexCount / VOXEL_FACE_INDEX_COUNT) == false)
        {
            return false;
        }
        const Array<ChunkSection>& current = mChunks[chunk];
        for (usize other = 0; other < current.GetSize(); ++other)
        {
            if (current[other].Mesh == target.Mesh && isSameGeometry(current[other], source) == true)
            {
                source.UnchangedSection = static_cast<uint32>(other + 1);
            }
        }
    }
    return true;
}

bool VoxelMaterialMeshCache::isSameGeometry(const ChunkSection& section, const SectionSource& source) const noexcept
{
    if (section.Vertices.GetSize() != source.Vertices.GetSize() ||
        section.Faces.GetSize() * VOXEL_FACE_INDEX_COUNT != source.Indices.GetSize())
    {
        return false;
    }
    const VoxelMaterialMesh& mesh = mMeshes[section.Mesh];
    for (usize index = 0; index < source.Vertices.GetSize(); ++index)
    {
        const VoxelMeshVertex& vertex = source.Vertices[index];
        const uint32 slot = section.Vertices[index];
        if (mesh.PositionGrid[slot] != vertex.PositionGrid || mesh.NormalGrid[slot] != vertex.NormalGrid ||
            mesh.Uv[slot] != vertex.Uv)
        {
            return false;
        }
    }
    for (usize index = 0; index < source.Indices.GetSize(); ++index)
    {
        const usize face = section.Faces[index / VOXEL_FACE_INDEX_COUNT];
        if (mesh.Indices[face * VOXEL_FACE_INDEX_COUNT + index % VOXEL_FACE_INDEX_COUNT] !=
            section.Vertices[source.Indices[index]])
        {
            return false;
        }
    }
    return true;
}

bool VoxelMaterialMeshCache::isKept(const StagedChunk& staged, usize section) noexcept
{
    for (const SectionSource& source : staged.Sources)
    {
        if (source.UnchangedSection == section + 1)
        {
            return true;
        }
    }
    return false;
}

bool VoxelMaterialMeshCache::reserveStaged() noexcept
{
    Array<MeshDemand> demands;
    if (demands.TryResize(mMeshes.GetSize()) == false)
    {
        return false;
    }
    for (const StagedChunk& staged : mStaged)
    {
        const Array<ChunkSection>& current = mChunks[staged.Chunk];
        for (usize index = 0; index < current.GetSize(); ++index)
        {
            if (isKept(staged, index) == false)
            {
                demands[current[index].Mesh].RemovedVertices += current[index].Vertices.GetSize();
                demands[current[index].Mesh].RemovedFaces += current[index].Faces.GetSize();
            }
        }
        for (usize index = 0; index < staged.Sections.GetSize(); ++index)
        {
            const ChunkSection& section = staged.Sections[index];
            if (staged.Sources[index].UnchangedSection == 0)
            {
                demands[section.Mesh].AddedVertices += section.Vertices.GetSize();
                demands[section.Mesh].AddedFaces += section.Faces.GetSize();
            }
        }
    }
    for (usize index = 0; index < demands.GetSize(); ++index)
    {
        const MeshDemand& demand = demands[index];
        VoxelMaterialMesh& mesh = mMeshes[index];
        MeshSlots& slots = mSlots[index];
        const usize freeVertices = slots.FreeVertices.GetSize() + demand.RemovedVertices;
        const usize appended = demand.AddedVertices > freeVertices ? demand.AddedVertices - freeVertices : 0;
        const usize vertices = mesh.PositionGrid.GetSize() + appended;
        const usize faces = slots.Owners.GetSize() - demand.RemovedFaces + demand.AddedFaces;
        if (TryReserve(slots.FreeVertices, freeVertices) == false || TryReserve(mesh.PositionGrid, vertices) == false ||
            TryReserve(mesh.NormalGrid, vertices) == false || TryReserve(mesh.Uv, vertices) == false ||
            TryReserve(slots.Owners, faces) == false ||
            TryReserve(mesh.Indices, faces * VOXEL_FACE_INDEX_COUNT) == false)
        {
            return false;
        }
    }
    return true;
}

// The mesh's last face takes the place of each removed one, so Indices never has a gap.
void VoxelMaterialMeshCache::removeSection(const ChunkSection& section) noexcept
{
    Array<uint32>& indices = mMeshes[section.Mesh].Indices;
    MeshSlots& slots = mSlots[section.Mesh];
    for (const uint32 vertex : section.Vertices)
    {
        AddReserved(slots.FreeVertices, vertex);
    }
    // Moving a face of this same section corrects an entry that the loop has not reached yet.
    for (usize entry = 0; entry < section.Faces.GetSize(); ++entry)
    {
        const usize face = section.Faces[entry];
        const usize last = slots.Owners.GetSize() - 1;
        if (face != last)
        {
            for (usize corner = 0; corner < VOXEL_FACE_INDEX_COUNT; ++corner)
            {
                indices[face * VOXEL_FACE_INDEX_COUNT + corner] = indices[last * VOXEL_FACE_INDEX_COUNT + corner];
            }
            const FaceOwner& owner = slots.Owners[last];
            mChunks[owner.Chunk][owner.Section].Faces[owner.Entry] = static_cast<uint32>(face);
            slots.Owners[face] = owner;
        }
        slots.Owners.RemoveLast();
        indices.RemoveRange(last * VOXEL_FACE_INDEX_COUNT, indices.GetSize());
    }
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a chunk, then a section of that chunk.
void VoxelMaterialMeshCache::addSection(uint32 chunk, uint32 sectionIndex, const SectionSource& source) noexcept
{
    ChunkSection& section = mChunks[chunk][sectionIndex];
    VoxelMaterialMesh& mesh = mMeshes[section.Mesh];
    MeshSlots& slots = mSlots[section.Mesh];
    for (usize index = 0; index < source.Vertices.GetSize(); ++index)
    {
        const VoxelMeshVertex& vertex = source.Vertices[index];
        if (slots.FreeVertices.IsEmpty() == true)
        {
            section.Vertices[index] = static_cast<uint32>(mesh.PositionGrid.GetSize());
            AddReserved(mesh.PositionGrid, vertex.PositionGrid);
            AddReserved(mesh.NormalGrid, vertex.NormalGrid);
            AddReserved(mesh.Uv, vertex.Uv);
            continue;
        }
        const uint32 slot = slots.FreeVertices[slots.FreeVertices.GetSize() - 1];
        slots.FreeVertices.RemoveLast();
        section.Vertices[index] = slot;
        mesh.PositionGrid[slot] = vertex.PositionGrid;
        mesh.NormalGrid[slot] = vertex.NormalGrid;
        mesh.Uv[slot] = vertex.Uv;
    }
    for (usize entry = 0; entry < section.Faces.GetSize(); ++entry)
    {
        section.Faces[entry] = static_cast<uint32>(slots.Owners.GetSize());
        AddReserved(slots.Owners,
                    FaceOwner{ .Chunk = chunk, .Section = sectionIndex, .Entry = static_cast<uint32>(entry) });
        for (usize corner = 0; corner < VOXEL_FACE_INDEX_COUNT; ++corner)
        {
            AddReserved(mesh.Indices, section.Vertices[source.Indices[entry * VOXEL_FACE_INDEX_COUNT + corner]]);
        }
    }
}
} // namespace ludus::content::voxel
