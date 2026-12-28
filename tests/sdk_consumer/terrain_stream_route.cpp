#include "terrain_stream_route.h"
#include "test_files.hpp"

#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/strings/string.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/terrain/terrain_patch_mesh.h>
#include <ludus/physics/collision/queries.h>
#include <ludus/physics/collision/status.h>

namespace ludus::gameplay::terrain::testing
{
namespace
{
using namespace foundation;
namespace surface = content::terrain;
namespace render = graphics::terrain;
namespace collision = physics::collision;
using Status = TerrainStreamStatus;
using Cook = surface::TerrainCookStatus;
using Pair = StaticArray<usize, 2>;
constexpr usize SLOTS = 2 * Pair{}.GetSize();
constexpr uint32 PAGES_PER_AXIS = 4;
constexpr uint32 CELLS = 32;
constexpr uint32 AXIS = CELLS * PAGES_PER_AXIS + 1;
constexpr float32 QUANTUM = 1.0F / 1024.0F;
constexpr float64 RAY_HEIGHT = 10000;
constexpr float64 HIT_TOLERANCE_METRES = 0.00001;

struct Pack final
{
    String Directory;
    filesystem::File File;

    ~Pack() noexcept
    {
        static_cast<void>(File.Close());
        if (Directory.IsEmpty() == false)
        {
            static_cast<void>(test_support::RemoveTree({Directory.GetData(), Directory.GetSize()}));
        }
    }

    bool Open(const surface::TerrainCookedRevision& revision) noexcept
    {
        String path;
        filesystem::Directory root;
        if (test_support::CreateScratchDirectory("ludus-terrain", Directory) == false ||
            path.TryAppend({Directory.GetData(), Directory.GetSize()}) != StringStatus::Ok ||
            path.TryAppend("/pages") != StringStatus::Ok ||
            test_support::WriteFile({path.GetData(), path.GetSize()}, MakeSpan(revision.GetPagePackBytes())) == false ||
            root.Open({Directory.GetData(), Directory.GetSize()}).Succeeded() == false)
        {
            return false;
        }
        return root.OpenRead("pages", File).Succeeded();
    }
};

bool CheckHit(const TerrainCoverage& coverage, usize index, math::Vector3d expectedMesh) noexcept
{
    const collision::TriangleMesh* meshOrNull = coverage.GetMeshOrNull(index);
    collision::RaycastResult hit;
    return meshOrNull != nullptr &&
           meshOrNull->RaycastClosest(
               {
                   .OriginMesh = {expectedMesh.X, RAY_HEIGHT, expectedMesh.Z},
                   .DirectionMesh = {0, -1, 0},
                   .MaxDistanceMeters = 2 * RAY_HEIGHT,
               },
               hit) == collision::Status::Success &&
           hit.HasHit == true && math::Abs(hit.PositionMesh.Y - expectedMesh.Y) <= HIT_TOLERANCE_METRES;
}

bool ReadReference(const surface::TerrainCookedRevision& revision,
                   const surface::TerrainManifest& manifest,
                   usize index,
                   surface::TerrainPage& outPage) noexcept
{
    const surface::TerrainPageRecord& record = manifest.GetPageRecords()[index];
    const BorrowedView<const uint8> pack = revision.GetPagePackBytes();
    return record.ByteOffset <= pack.GetSize() && record.ByteSize <= pack.GetSize() - record.ByteOffset &&
           surface::TryReadTerrainPage(manifest,
                                       index,
                                       {pack.GetDataOrNull() + record.ByteOffset, record.ByteSize},
                                       outPage) == Cook::Success;
}

bool CheckReturn(const TerrainStream& stream,
                 const surface::TerrainManifest& manifest,
                 const surface::TerrainCookedRevision& edited,
                 Pair border) noexcept
{
    const surface::TerrainRevisionLayout& layout = manifest.GetLayout();
    const usize side = layout.CellsPerPage + 1;
    Array<render::TerrainVertex> vertices;
    Array<render::TerrainVertex> reference;
    Array<math::Vector3> normals;
    if (vertices.TryResize(side * side) == false || reference.TryResize(side * side) == false ||
        normals.TryResize(side) == false || stream.GetActiveVisual().GetSize() != border.GetSize())
    {
        return false;
    }
    for (usize index = 0; index < border.GetSize(); ++index)
    {
        const surface::TerrainPage& page = *stream.GetActiveVisual()[index];
        surface::TerrainPage accepted;
        const render::TerrainPatchMeshLayout mesh{layout.CellsPerPage, layout.CellsPerPage};
        if (ReadReference(edited, manifest, border[index], accepted) == false ||
            render::TryPrepareTerrainPatchVertices(layout, page, 0, 0, mesh, {}, {}, vertices.AsView()) !=
                render::TerrainRenderStatus::Success ||
            render::TryPrepareTerrainPatchVertices(layout, accepted, 0, 0, mesh, {}, {}, reference.AsView()) !=
                render::TerrainRenderStatus::Success)
        {
            return false;
        }
        for (usize row = 0; row < side; ++row)
        {
            for (usize column = 0; column < side; ++column)
            {
                const int32 x = static_cast<int32>(column);
                const int32 z = static_cast<int32>(row);
                float64 height = 0;
                float64 expected = 0;
                if (surface::TryGetTerrainPageHeight(page, x, z, height) != Cook::Success ||
                    surface::TryGetTerrainPageHeight(accepted, x, z, expected) != Cook::Success || height != expected ||
                    vertices[row * side + column].NormalWorld != reference[row * side + column].NormalWorld)
                {
                    return false;
                }
            }
            if (index == 0)
            {
                normals[row] = vertices[row * side + layout.CellsPerPage].NormalWorld;
            }
            else if (normals[row] != vertices[row * side].NormalWorld)
            {
                return false;
            }
        }
    }
    return true;
}

bool VisitPair(TerrainStream& inoutStream,
               const surface::TerrainCookedRevision& revision,
               const Pack& pack,
               Pair pair,
               Visit& outVisit) noexcept
{
    const uint64 start = time::NowTicks();
    uint64 generation = 0;
    if (inoutStream.TryBegin(revision.GetManifestBytes(), {pair, pair}, generation) != Status::Success)
    {
        return false;
    }
    Array<uint8> bytes;
    TerrainPageRequest request;
    usize reads = 0;
    Visit visit;
    while (inoutStream.GetNext(request) == Status::Pending)
    {
        if (reads >= pair.GetSize() || request.Index != pair[reads] || bytes.TryResize(request.Bytes) == false ||
            inoutStream.TryCommit(generation) != Status::Pending || inoutStream.GetPreparedVisual().IsEmpty() == false)
        {
            return false;
        }
        const uint64 before = time::NowTicks();
        const filesystem::ReadResult read = pack.File.ReadAt(request.Offset, MakeSpan(bytes));
        visit.IoNanoseconds += time::NowTicks() - before;
        if (read.Outcome.Succeeded() == false || read.BytesRead != request.Bytes ||
            inoutStream.TrySupply(request, bytes.AsView()) != Status::Success)
        {
            return false;
        }
        ++reads;
    }
    const uint64 install = time::NowTicks();
    if (inoutStream.TryCommit(generation) != Status::Success)
    {
        return false;
    }
    const uint64 finish = time::NowTicks();
    visit.InstallNanoseconds = finish - install;
    visit.TotalNanoseconds = finish - start;
    visit.Work = inoutStream.GetTrace();
    outVisit = visit;
    return true;
}

struct Edit final
{
    Pair Border{};
    float64 X = 0;
    float64 Z = 0;
    float64 Before = 0;
    float64 After = 0;
};

bool FindEdit(const surface::TerrainCookedRevision& original,
              const surface::TerrainCookedRevision& edited,
              const surface::TerrainManifest& manifest,
              Edit& outEdit) noexcept
{
    surface::TerrainManifest base;
    const surface::TerrainRevisionLayout& layout = manifest.GetLayout();
    if (surface::TryReadTerrainManifest(original.GetManifestBytes(), base) != Cook::Success ||
        layout.PagesX != PAGES_PER_AXIS || layout.PagesZ != PAGES_PER_AXIS ||
        base.GetPageRecords().GetSize() != manifest.GetPageRecords().GetSize())
    {
        return false;
    }
    const int32 cells = static_cast<int32>(layout.CellsPerPage);
    for (usize index = PAGES_PER_AXIS / 2 - 1; index < manifest.GetPageRecords().GetSize(); index += PAGES_PER_AXIS)
    {
        surface::TerrainPage before;
        surface::TerrainPage after;
        if (ReadReference(original, base, index, before) == false ||
            ReadReference(edited, manifest, index, after) == false)
        {
            return false;
        }
        for (int32 row = 1; row < cells; ++row)
        {
            if (surface::TryGetTerrainPageHeight(before, cells, row, outEdit.Before) != Cook::Success ||
                surface::TryGetTerrainPageHeight(after, cells, row, outEdit.After) != Cook::Success)
            {
                return false;
            }
            if (outEdit.Before != outEdit.After)
            {
                outEdit.Border = {index, index + 1};
                outEdit.X = static_cast<float64>(cells) * static_cast<float64>(layout.SpacingMetres);
                outEdit.Z = static_cast<float64>(row) * static_cast<float64>(layout.SpacingMetres);
                return true;
            }
        }
    }
    return false;
}
} // namespace

bool TryReturnToBorder(const surface::TerrainCookedRevision& original,
                       const surface::TerrainCookedRevision& edited,
                       ReturnTrace& inoutTrace) noexcept
{
    surface::TerrainManifest manifest;
    Pack oldPack;
    Pack newPack;
    TerrainStream stream;
    TerrainCoverage pin;
    TerrainCoverage replacement;
    Edit edit;
    if (surface::TryReadTerrainManifest(edited.GetManifestBytes(), manifest) != Cook::Success ||
        FindEdit(original, edited, manifest, edit) == false || oldPack.Open(original) == false ||
        newPack.Open(edited) == false ||
        stream.TryInitialize(SLOTS, manifest.GetLayout().CellsPerPage) != Status::Success ||
        VisitPair(stream, original, oldPack, edit.Border, inoutTrace.Initial) == false ||
        stream.TryPin(edit.Border, pin) != Status::Success ||
        CheckHit(pin, edit.Border[0], {edit.X, edit.Before, edit.Z}) == false ||
        VisitPair(stream, edited, newPack, edit.Border, inoutTrace.Replacement) == false ||
        CheckHit(pin, edit.Border[0], {edit.X, edit.Before, edit.Z}) == false ||
        stream.TryPin(edit.Border, replacement) != Status::Success || pin.GetRevision() >= replacement.GetRevision() ||
        CheckHit(replacement, edit.Border[0], {edit.X, edit.After, edit.Z}) == false ||
        CheckHit(replacement, edit.Border[1], {0, edit.After, edit.Z}) == false)
    {
        return false;
    }

    constexpr Pair OUTBOUND{0, PAGES_PER_AXIS};
    constexpr usize LAST = PAGES_PER_AXIS * PAGES_PER_AXIS - 1;
    constexpr Pair DESTINATION{LAST, LAST - PAGES_PER_AXIS};
    uint64 generation = 0;
    TerrainCoverage missing;
    if (stream.TryPin(DESTINATION, missing) != Status::NotResident ||
        stream.TryBegin(edited.GetManifestBytes(), {OUTBOUND, OUTBOUND}, generation) != Status::BudgetExceeded)
    {
        return false;
    }
    pin.Release();
    if (VisitPair(stream, edited, newPack, OUTBOUND, inoutTrace.Outbound) == false ||
        stream.TryBegin(edited.GetManifestBytes(), {DESTINATION, DESTINATION}, generation) != Status::BudgetExceeded ||
        CheckHit(replacement, edit.Border[0], {edit.X, edit.After, edit.Z}) == false)
    {
        return false;
    }
    replacement.Release();
    return VisitPair(stream, edited, newPack, DESTINATION, inoutTrace.Destination) == true &&
           stream.TryPin(DESTINATION, missing) == Status::Success &&
           inoutTrace.Destination.Work.Evictions == edit.Border.GetSize() &&
           VisitPair(stream, edited, newPack, edit.Border, inoutTrace.Cold) == true &&
           inoutTrace.Cold.Work.Reads == edit.Border.GetSize() &&
           CheckReturn(stream, manifest, edited, edit.Border) == true &&
           VisitPair(stream, edited, newPack, edit.Border, inoutTrace.Warm) == true &&
           inoutTrace.Warm.Work.Hits == edit.Border.GetSize() && inoutTrace.Warm.Work.Reads == 0 &&
           CheckReturn(stream, manifest, edited, edit.Border) == true;
}

bool TryRunTerrainRoute(ReturnTrace& outTrace) noexcept
{
    const surface::TerrainFieldGrid grid{AXIS, AXIS};
    surface::TerrainRevisionLayout layout;
    layout.Revision = 1;
    layout.RecipeVersion = 1;
    layout.PagesX = PAGES_PER_AXIS;
    layout.PagesZ = PAGES_PER_AXIS;
    layout.CellsPerPage = CELLS;
    layout.Codec = {surface::TerrainHeightEncoding::Signed32, 0, QUANTUM};
    Array<float32> heights;
    if (heights.TryResize(surface::GetTerrainSampleCount(grid), 0) == false)
    {
        return false;
    }
    surface::TerrainCookedRevision original;
    surface::TerrainCookedRevision edited;
    surface::TerrainManifest manifest;
    ReturnTrace trace;
    const uint64 start = time::NowTicks();
    if (surface::TryComputeTerrainFieldDigest(grid, heights.AsView(), layout.SourceDigest) != Cook::Success ||
        surface::TryCookTerrainRevision(layout, grid, heights.AsView(), original) != Cook::Success)
    {
        return false;
    }
    trace.EncodeNanoseconds = time::NowTicks() - start;
    if (surface::TryReadTerrainManifest(original.GetManifestBytes(), manifest) != Cook::Success)
    {
        return false;
    }
    constexpr uint32 X = AXIS / 2;
    constexpr uint32 Z = CELLS + CELLS / 2;
    heights[Z * AXIS + X] = 2;
    heights[Z * AXIS + X + 1] = 1;
    ++layout.Revision;
    surface::TerrainRecookSummary summary;
    const uint64 recook = time::NowTicks();
    if (surface::TryComputeTerrainFieldDigest(grid, heights.AsView(), layout.SourceDigest) != Cook::Success ||
        surface::TryRecookTerrainRevision(manifest,
                                          original.GetPagePackBytes(),
                                          layout,
                                          grid,
                                          heights.AsView(),
                                          {{X, Z}, {X + 1, Z}},
                                          edited,
                                          summary) != Cook::Success ||
        summary.RecookedPages != 2)
    {
        return false;
    }
    trace.RecookNanoseconds = time::NowTicks() - recook;
    if (TryReturnToBorder(original, edited, trace) == false)
    {
        return false;
    }
    outTrace = trace;
    return true;
}
} // namespace ludus::gameplay::terrain::testing
