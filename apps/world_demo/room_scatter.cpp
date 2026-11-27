#include "internal/room_scatter.h"
#include "internal/room_catalog.h"

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::world_demo
{
namespace
{
namespace procedural = content::procedural;
using foundation::BorrowedView;
using gameplay::world::Status;
/// Most authored entities of a level.
constexpr usize MAX_LEVEL_ENTITIES = sizeof(Level::Entities) / sizeof(Recipe);
static_assert(MAX_LEVEL_ENTITIES + sizeof(Level::Collision) / sizeof(Box) <= procedural::MAX_SCATTER_KEEP_OUTS);
/// Half-open lattice rectangle around a box, expanded by the keep-out margin; never empty.
bool TryMakeKeepOut(Vec2 center,
                    Vec2 half,
                    float32 margin,
                    uint32 units,
                    procedural::ScatterRectangle& outRectangle) noexcept
{
    procedural::ScatterRectangle rectangle;
    if (TryScaleToLattice(center.X - half.X - margin, units, rectangle.MinimumX) == false ||
        TryScaleToLattice(center.Y - half.Y - margin, units, rectangle.MinimumY) == false ||
        TryScaleToLattice(center.X + half.X + margin, units, rectangle.MaximumX) == false ||
        TryScaleToLattice(center.Y + half.Y + margin, units, rectangle.MaximumY) == false)
    {
        return false;
    }
    rectangle.MaximumX = foundation::math::Max(rectangle.MaximumX, rectangle.MinimumX + 1);
    rectangle.MaximumY = foundation::math::Max(rectangle.MaximumY, rectangle.MinimumY + 1);
    outRectangle = rectangle;
    return true;
}
/// Canonical order within a layer: cell Y, cell X, candidate.
[[nodiscard]] bool IsCanonicallyBefore(const procedural::ScatterIdentity& a,
                                       const procedural::ScatterIdentity& b) noexcept
{
    if (a.CellY != b.CellY)
    {
        return a.CellY < b.CellY;
    }
    if (a.CellX != b.CellX)
    {
        return a.CellX < b.CellX;
    }
    return a.Candidate < b.Candidate;
}
/// Floor division of a lattice coordinate by a cell size, as the kernel assigns cells.
[[nodiscard]] int64 FloorDivide(int32 value, uint16 divisor) noexcept
{
    const int64 quotient = static_cast<int64>(value) / divisor;
    return value % divisor != 0 && value < 0 ? quotient - 1 : quotient;
}
} // namespace
Status TryBuildRoomScatterRecipe(const Level& level, RoomScatterRecipe& outRecipe) noexcept
{
    if (level.HasScatter == false)
    {
        return Status::InvalidConfiguration;
    }
    const RoomScatter& scatter = level.Scatter;
    procedural::ScatterRecipe& recipe = outRecipe.Recipe;
    recipe = {};
    recipe.Room = FindCatalogRoom(level.Document, level.Id.View());
    if (recipe.Room == 0 || level.EntityCount > MAX_LEVEL_ENTITIES || scatter.LayerCount > MAX_ROOM_SCATTER_LAYERS)
    {
        return Status::InvalidConfiguration;
    }
    if (TryScaleToLattice(scatter.Minimum.X, scatter.UnitsPerMetre, recipe.Region.MinimumX) == false ||
        TryScaleToLattice(scatter.Minimum.Y, scatter.UnitsPerMetre, recipe.Region.MinimumY) == false ||
        TryScaleToLattice(scatter.Maximum.X, scatter.UnitsPerMetre, recipe.Region.MaximumX) == false ||
        TryScaleToLattice(scatter.Maximum.Y, scatter.UnitsPerMetre, recipe.Region.MaximumY) == false)
    {
        return Status::InvalidConfiguration;
    }
    // Keep-outs: every authored spawn point and exit in entity ID order, then every collision box, each with the
    // margin. The ID order makes the keep-out indices, and so the stage bytes, independent of the file's order.
    usize order[MAX_LEVEL_ENTITIES] = {};
    for (usize index = 0; index < level.EntityCount; ++index)
    {
        order[index] = index;
    }
    foundation::Sort(order, level.EntityCount, [&level](usize first, usize second) {
        return level.Entities[first].Id.View() < level.Entities[second].Id.View();
    });
    usize keepOutCount = 0;
    for (usize index = 0; index < level.EntityCount; ++index)
    {
        const Recipe& entity = level.Entities[order[index]];
        const Vec2 half{entity.HalfExtent.X * entity.Scale.X, entity.HalfExtent.Y * entity.Scale.Y};
        if (TryMakeKeepOut(entity.Position,
                           half,
                           scatter.KeepOutMargin,
                           scatter.UnitsPerMetre,
                           outRecipe.KeepOuts[keepOutCount]) == false)
        {
            return Status::InvalidConfiguration;
        }
        ++keepOutCount;
    }
    for (usize index = 0; index < level.CollisionCount; ++index)
    {
        const Box& box = level.Collision[index];
        if (TryMakeKeepOut(box.Center,
                           box.HalfExtent,
                           scatter.KeepOutMargin,
                           scatter.UnitsPerMetre,
                           outRecipe.KeepOuts[keepOutCount]) == false)
        {
            return Status::InvalidConfiguration;
        }
        ++keepOutCount;
    }
    recipe.KeepOuts = BorrowedView<const procedural::ScatterRectangle>(outRecipe.KeepOuts, keepOutCount);
    for (usize index = 0; index < scatter.LayerCount; ++index)
    {
        const ScatterLayerRecipe& authored = scatter.Layers[index];
        if (authored.VariantCount > MAX_ROOM_SCATTER_VARIANTS)
        {
            return Status::InvalidConfiguration;
        }
        for (usize variant = 0; variant < authored.VariantCount; ++variant)
        {
            outRecipe.Variants[index][variant].ExclusionRadius = authored.Variants[variant].ExclusionRadius;
        }
        outRecipe.Layers[index] =
        {
            .Id = authored.Layer,
            .CellSize = authored.CellSize,
            .CandidatesPerCell = authored.Candidates,
            .Variants =
                BorrowedView<const procedural::ScatterVariant>(outRecipe.Variants[index], authored.VariantCount),
            .MinimumScale = authored.MinimumScale,
            .MaximumScale = authored.MaximumScale,
            .Locks = {},
        };
    }
    recipe.Layers = BorrowedView<const procedural::ScatterLayer>(outRecipe.Layers, scatter.LayerCount);
    if (procedural::ValidateScatterRecipe(recipe).Status != procedural::ScatterStatus::Success)
    {
        return Status::InvalidConfiguration;
    }
    return Status::Success;
}
Status ValidateRoomAcceptedScatter(const Level& level,
                                   const RoomScatterRecipe& recipe,
                                   BorrowedView<uint8> outLayerIndices) noexcept
{
    if (level.HasScatterGeneration == false || level.ScatterGeneration.HasAccepted == false)
    {
        return Status::InvalidConfiguration;
    }
    const RoomScatterGeneration& record = level.ScatterGeneration;
    if (outLayerIndices.IsValid() == false || outLayerIndices.GetSize() < record.PlacementCount)
    {
        return Status::InvalidConfiguration;
    }
    const procedural::ScatterRecipe& kernel = recipe.Recipe;
    usize previousLayer = 0;
    for (usize index = 0; index < record.PlacementCount; ++index)
    {
        const procedural::ScatterPlacement& placement = record.Placements[index];
        usize layerIndex = kernel.Layers.GetSize();
        for (usize layer = 0; layer < kernel.Layers.GetSize(); ++layer)
        {
            layerIndex = kernel.Layers[layer].Id == placement.Identity.Layer ? layer : layerIndex;
        }
        if (layerIndex == kernel.Layers.GetSize() || layerIndex < previousLayer)
        {
            return Status::InvalidConfiguration;
        }
        if (index > 0 && layerIndex == previousLayer &&
            IsCanonicallyBefore(record.Placements[index - 1].Identity, placement.Identity) == false)
        {
            return Status::InvalidConfiguration;
        }
        const procedural::ScatterLayer& layer = kernel.Layers[layerIndex];
        procedural::ScatterCellRange cells;
        if (procedural::TryGetScatterCells(kernel, layerIndex, cells) != procedural::ScatterStatus::Success ||
            placement.Identity.Candidate >= layer.CandidatesPerCell || placement.Identity.CellX < cells.MinimumX ||
            placement.Identity.CellX >= cells.MaximumX || placement.Identity.CellY < cells.MinimumY ||
            placement.Identity.CellY >= cells.MaximumY ||
            FloorDivide(placement.LatticeX, layer.CellSize) != placement.Identity.CellX ||
            FloorDivide(placement.LatticeY, layer.CellSize) != placement.Identity.CellY ||
            placement.LatticeX < kernel.Region.MinimumX || placement.LatticeX >= kernel.Region.MaximumX ||
            placement.LatticeY < kernel.Region.MinimumY || placement.LatticeY >= kernel.Region.MaximumY ||
            placement.Variant >= layer.Variants.GetSize() || placement.Scale < layer.MinimumScale ||
            placement.Scale > layer.MaximumScale)
        {
            return Status::InvalidConfiguration;
        }
        outLayerIndices[index] = static_cast<uint8>(layerIndex);
        previousLayer = layerIndex;
    }
    return Status::Success;
}
} // namespace ludus::world_demo
