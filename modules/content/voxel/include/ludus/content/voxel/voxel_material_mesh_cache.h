#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <ludus/content/voxel/voxel_edit.h>
#include <ludus/content/voxel/voxel_mesh.h>
#include <ludus/content/voxel/voxel_surface.h>

/// @file
/// Draw meshes of an edited voxel grid that follow the edited chunks. See docs/modules/content/voxel.md, "Update draw
/// meshes after an edit".
namespace ludus::content::voxel
{
/// @brief One run of elements of a VoxelMaterialMesh that an update changed.
struct VoxelMeshRange final
{
    uint32 First = 0;    ///< First changed corner or index.
    uint32 Count = 0;    ///< Changed elements from First. A later update can have removed the end of the run.
    uint64 Revision = 0; ///< Revision of the mesh that first had the change.
};

/// @brief Recent changes of one VoxelMaterialMesh, for a consumer that keeps a copy of it.
///
/// A copy of revision R, with BaseRevision <= R, becomes the current mesh by copying the runs whose Revision is greater
/// than R. An older copy must be replaced whole.
struct VoxelMaterialMeshChanges final
{
    uint64 Revision = 0;                       ///< Grows by one with each update that changes the mesh. Never zero.
    uint64 BaseRevision = 0;                   ///< Oldest revision that the runs lead from.
    foundation::Array<VoxelMeshRange> Corners; ///< Runs in PositionGrid, NormalGrid and Uv, oldest first.
    /// Runs in Indices, oldest first. They hold every triangle that uses a changed corner.
    foundation::Array<VoxelMeshRange> Indices;
};

/// @brief One mesh per palette material of a grid, updated in place for the chunks that an edit rebuilt.
///
/// TryBuildVoxelMaterialMeshes gathers every chunk. This cache holds the same meshes and remembers which corners and
/// triangles each chunk owns, so the cost of an update depends on the faces of the replaced chunks and not on the
/// size of the grid. An update has two stages, like VoxelChunkMeshCache: TryStageUpdate can fail and changes no face,
/// and PublishUpdate cannot fail. A material whose faces are the same in every replaced chunk keeps its arrays byte
/// for byte, so a consumer that compares content does not upload its mesh again.
///
/// After an update the order of a mesh's triangles and corners differs from a fresh gather, but its faces are the
/// same. A removed face leaves no gap in Indices. Its corners stay in the vertex arrays without a triangle until a
/// later face reuses them, so those arrays hold the most corners the material ever needed at once.
///
/// GetChanges tells what the last CHANGE_HISTORY updates of each mesh changed, so that a consumer can follow the edited
/// faces as well.
class VoxelMaterialMeshCache final
{
public:
    /// Updates of a mesh whose changes GetChanges still lists.
    static constexpr uint64 CHANGE_HISTORY = 8;

    /// @brief Gather every chunk of a grid. A staged update is discarded.
    /// @param cache Chunk meshes of the grid.
    /// @return False without memory; the previous meshes are then unchanged.
    [[nodiscard]] bool TryBuild(const VoxelChunkMeshCache& cache) noexcept;

    /// @brief Copy the replacement faces of an update and reserve the storage they need. Replaces a staged update.
    ///
    /// Reserving can move the arrays of a mesh and can append a mesh without faces for a material that had none, also
    /// when this call fails. The faces of every mesh stay the same. Read GetMeshes again before using a borrowed
    /// pointer.
    /// @param update Chunks and meshes from VoxelChunkMeshCache::TryPrepareUpdate for the grid passed to TryBuild.
    /// Not used after the call.
    /// @return False without memory, for an update of another grid or when a chunk is listed twice; nothing is staged
    /// then.
    [[nodiscard]] bool TryStageUpdate(const VoxelChunkMeshUpdate& update) noexcept;
    /// @brief Replace the faces of the staged chunks. Does nothing without a staged update. Never allocates.
    void PublishUpdate() noexcept;
    /// @brief Forget the staged update.
    void DiscardUpdate() noexcept;

    /// @brief Current meshes, in the order the grid first used each material.
    /// A material whose last face was removed keeps an entry without indices. The view and the pointers in it expire
    /// at TryBuild, TryStageUpdate and PublishUpdate.
    [[nodiscard]] foundation::BorrowedView<const VoxelMaterialMesh> GetMeshes() const noexcept;
    /// @brief Mesh of one palette index with at least one face, or null. Expires like GetMeshes.
    [[nodiscard]] const VoxelMaterialMesh* FindMeshOrNull(uint16 material) const noexcept;
    /// @brief Recent changes of each mesh, in the order of GetMeshes. TryBuild starts every mesh at revision 1 without
    /// changes. Expires like GetMeshes.
    [[nodiscard]] foundation::BorrowedView<const VoxelMaterialMeshChanges> GetChanges() const noexcept;

private:
    /// @cond INTERNAL
    /// Corners and faces of one mesh that belong to one chunk. A face is two triangles, or six indices.
    struct ChunkSection final
    {
        uint32 Mesh = 0;
        foundation::Array<uint32> Vertices; ///< Corner numbers in the mesh.
        foundation::Array<uint32> Faces;    ///< Face numbers in the mesh.
    };
    /// The chunk section entry that names a face, so that moving the face can correct it.
    struct FaceOwner final
    {
        uint32 Chunk = 0;
        uint32 Section = 0;
        uint32 Entry = 0;
    };
    struct MeshSlots final
    {
        foundation::Array<uint32> FreeVertices; ///< Corners without a triangle, reused last in, first out.
        foundation::Array<FaceOwner> Owners;    ///< Owner of each face.
        bool IsChanging = false;                ///< Scratch of PublishUpdate; false between calls.
    };
    /// Geometry of one section before it has a place in its mesh. Indices refer to Vertices.
    struct SectionSource final
    {
        foundation::Array<VoxelMeshVertex> Vertices;
        foundation::Array<uint32> Indices;
        uint32 UnchangedSection = 0; ///< One more than the chunk's current section with the same faces, or 0.
    };
    struct StagedChunk final
    {
        usize Chunk = 0;
        foundation::Array<ChunkSection> Sections; ///< Sized at staging and numbered at publication.
        foundation::Array<SectionSource> Sources; ///< Parallel to Sections.
    };
    /// Corners and faces that an update takes from and gives to one mesh.
    struct MeshDemand final
    {
        usize RemovedVertices = 0;
        usize AddedVertices = 0;
        usize RemovedFaces = 0;
        usize AddedFaces = 0;
    };
    /// @endcond

    [[nodiscard]] bool findOrAddMesh(uint16 material, uint32& outMesh) noexcept;
    [[nodiscard]] bool stageChunk(usize chunk, const VoxelChunkMesh& mesh, StagedChunk& outStaged) noexcept;
    /// Whether a current section already holds exactly the geometry of `source`, in the same order.
    [[nodiscard]] bool isSameGeometry(const ChunkSection& section, const SectionSource& source) const noexcept;
    [[nodiscard]] static bool isKept(const StagedChunk& staged, usize section) noexcept;
    [[nodiscard]] bool reserveStaged() noexcept;
    /// Forget runs older than the history and reserve the most that an update of `demand` can add.
    [[nodiscard]] static bool reserveChanges(const MeshDemand& demand, VoxelMaterialMeshChanges& inoutChanges) noexcept;
    void removeSection(const ChunkSection& section) noexcept;
    void addSection(uint32 chunk, uint32 sectionIndex, const SectionSource& source) noexcept;

    VoxelChunkCoordinate mChunkCounts{};
    foundation::Array<VoxelMaterialMesh> mMeshes;
    foundation::Array<MeshSlots> mSlots;                        ///< Parallel to mMeshes.
    foundation::Array<VoxelMaterialMeshChanges> mChanges;       ///< Parallel to mMeshes.
    foundation::Array<foundation::Array<ChunkSection>> mChunks; ///< Sections of each chunk, by linear chunk index.
    foundation::Array<StagedChunk> mStaged;
    foundation::Array<uint32> mRemap; ///< Scratch of stageChunk; NO_VERTEX in every entry between calls.
};
} // namespace ludus::content::voxel
