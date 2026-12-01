#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/reference.hpp>

#include <QString>
#include <QVector>

class QWidget;

namespace ludus::editor
{
class RenderPreview;
class WorldWorkspace;
struct RenderScene;

inline constexpr foundation::uint32 MAX_WORLD_POWER_PROBE_DENSITY = 4;

inline constexpr foundation::math::Vector3d WORLD_POWER_REC709_WEIGHTS{0.2126, 0.7152, 0.0722};

// Trigger on a signed residual outside ±10% of emitted power. Allow three percentage
// points for sampling uncertainty when comparing the independent direct-light estimates.
inline constexpr foundation::float64 WORLD_POWER_LARGE_RESIDUAL_FRACTION = 0.10;
inline constexpr foundation::float64 WORLD_POWER_DIRECT_CHECK_MARGIN = 0.03;

struct WorldPowerTriangle final
{
    foundation::StaticArray<foundation::math::Vector3, graphics::renderer::AREA_TRIANGLE_CORNERS> CornersWorld;
    foundation::math::Vector3 NormalWorld;
    foundation::math::Vector3 OriginErrorWorld{};
    foundation::math::Vector3d Reflectance;
    foundation::math::Vector3d Emission;
    foundation::float64 AreaWorld = 0;
    qsizetype ObjectIndex = 0;
    bool IsEmissionTwoSided = false;
};

struct WorldPowerGeometry final
{
    QVector<WorldPowerTriangle> Triangles;
    QVector<QString> ObjectNames;
};

struct WorldPowerEmitterReport final
{
    QString StrongestAbsorber;
    foundation::float64 DirectAbsorbedFraction = 0;
    foundation::float64 DirectEscapedFraction = 0;
    foundation::float64 StrongestAbsorbedFraction = 0;
    bool IsAvailable = false;
};

struct WorldPowerProbes final
{
    foundation::Array<graphics::renderer::ReferenceProbeRay> Rays;
    foundation::Array<foundation::math::Vector3d> Weights;
    foundation::math::Vector3d Emitted{};
    WorldPowerGeometry Geometry;
    foundation::usize EscapeRayCount = 0;
    foundation::uint32 RowWidth = 0;
};

struct WorldPowerFlux final
{
    foundation::math::Vector3d Emitted{};
    foundation::math::Vector3d Absorbed{};
    foundation::math::Vector3d Escaped{};
};

/// Build a common set of radiance probes for both RT1 tracers. Escape samples an enclosing sphere;
/// absorption integrates each diffuse triangle's incident hemisphere on both sides.
/// When provided, outObjectIdOrNull receives the failing material's object ID or an empty string.
[[nodiscard]] QString BuildWorldPowerProbes(const RenderScene& scene,
                                            foundation::uint32 probeDensity,
                                            WorldPowerProbes& outProbes,
                                            QString* outObjectIdOrNull = nullptr);

/// Estimate the share of emitted power absorbed or escaping before a reflected bounce.
[[nodiscard]] WorldPowerEmitterReport CheckWorldPowerEmitters(const WorldPowerGeometry& geometry);

/// Weight the selected tracer's radiances by surface area, solid angle, and absorptance.
[[nodiscard]] bool IntegrateWorldPower(const WorldPowerProbes& probes,
                                       foundation::BorrowedView<const graphics::renderer::ReferencePixel> pixels,
                                       WorldPowerFlux& outFlux) noexcept;

/// Build the native Reference Capture tab that snapshots and measures the viewport's loaded World.
[[nodiscard]] QWidget*
CreateWorldPowerBudgetView(RenderPreview* previewOrNull, WorldWorkspace* workspaceOrNull, QWidget* parentOrNull);
} // namespace ludus::editor
