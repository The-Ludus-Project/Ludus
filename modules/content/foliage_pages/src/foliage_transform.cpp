#include <ludus/content/foliage_pages/foliage_transform.h>

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/foliage_format/lufol.h>

namespace ludus::content::foliage_pages
{
using namespace foundation;
namespace format = content::foliage_format;

bool TryGetFoliageTransform(const FoliagePlacement& placement,
                            const FoliageLayer& layer,
                            math::Vector3 originWorld,
                            float32 sampleMetres,
                            math::Affine3& outRootToWorld) noexcept
{
    if (layer.Id != placement.Layer || layer.CellSize == 0 || placement.Scale == 0 ||
        math::IsFinite(sampleMetres) == false || sampleMetres <= 0)
    {
        return false;
    }
    const float64 unit = static_cast<float64>(sampleMetres) / format::LATTICE_UNITS_PER_TERRAIN_SAMPLE;
    const FoliageRoot root = ComputeFoliageRoot(layer.CellSize, placement);
    const math::Vector3 positionWorld{
        static_cast<float32>(static_cast<float64>(originWorld.X) + static_cast<float64>(root.X) * unit),
        static_cast<float32>(static_cast<float64>(originWorld.Y) +
                             static_cast<float64>(placement.Height) / format::ROOT_HEIGHT_UNITS_PER_METRE),
        static_cast<float32>(static_cast<float64>(originWorld.Z) + static_cast<float64>(root.Z) * unit)};
    if (math::IsFinite(positionWorld) == false)
    {
        return false;
    }
    const float32 scale = static_cast<float32>(placement.Scale) / format::SCALE_UNITS_PER_ONE;
    // Shortest rotation from +Y to the cooked upper-hemisphere normal, then yaw in that tangent frame.
    const float32 x = static_cast<float32>(placement.NormalX) / format::NORMAL_UNITS;
    const float32 z = static_cast<float32>(placement.NormalZ) / format::NORMAL_UNITS;
    const float32 y = math::Sqrt(math::Max(0.0F, 1 - x * x - z * z));
    const float32 factor = 1 / (1 + y);
    const math::Vector3 right{1 - x * x * factor, -x, -x * z * factor};
    const math::Vector3 forward{-x * z * factor, -z, 1 - z * z * factor};
    const float32 yaw = static_cast<float32>(placement.Yaw) * (math::kTauF / format::YAW_UNITS_PER_TURN);
    const float32 sine = math::Sin(yaw) * scale;
    const float32 cosine = math::Cos(yaw) * scale;
    outRootToWorld = {
        {right * cosine - forward * sine, math::Vector3{x, y, z} * scale, forward * cosine + right * sine},
        positionWorld};
    return true;
}
} // namespace ludus::content::foliage_pages
