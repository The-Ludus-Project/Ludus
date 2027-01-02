#pragma once

#include "python_compat.h"

#include <ludus/content/scene_format/luscn.h>

// Records that a composed World adds to a LUSCN bundle. A cooked asset bundle of a version that has them stores
// them empty: it holds no layered terrain, analytic surface or foliage.
namespace ludus::content::scene_cook::detail
{
/// Bytes of the layered terrain record that follows a material's cliff repeat.
[[nodiscard]] constexpr usize GetTerrainLayerBytes(uint32 version) noexcept
{
    return scene_format::HasTerrainLayerMaps(version) == true ? sizeof(scene_format::TerrainLayerMapsRecord) : 0;
}
/// Bytes of the empty tables that follow the lighting records.
[[nodiscard]] constexpr usize GetEmptySceneTrailerBytes(uint32 version) noexcept
{
    return (scene_format::HasAnalyticSurfaces(version) == true ? sizeof(scene_format::AnalyticSurfaceTableRecord) : 0) +
           (scene_format::HasFoliage(version) == true ? sizeof(scene_format::FoliageTableRecord) : 0);
}
/// Append a layered terrain record without terrain, for the versions that store one.
inline void AppendAbsentTerrainLayers(uint32 version, ByteWriter& inoutWriter) noexcept
{
    for (usize offset = 0; offset < GetTerrainLayerBytes(version); offset += sizeof(uint32))
    {
        inoutWriter.AppendUint32(scene_format::NO_TEXTURE);
    }
}
/// Append the empty tables that follow the lighting records, for the versions that store them.
inline void AppendEmptySceneTrailers(uint32 version, ByteWriter& inoutWriter) noexcept
{
    for (usize offset = 0; offset < GetEmptySceneTrailerBytes(version); offset += sizeof(uint32))
    {
        inoutWriter.AppendUint32(0);
    }
}
} // namespace ludus::content::scene_cook::detail
