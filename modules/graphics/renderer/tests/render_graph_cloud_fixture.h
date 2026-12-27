#pragma once

#include "earth_sky_quadrature.hpp"
#include "orbital_atmosphere_probes.hpp"
#include "render_graph_readback_fixture.h"
#include "renderer_composite.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/atmosphere.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>

#include <cmath>

namespace ludus::graphics::renderer::testing
{
namespace renderer = ludus::graphics::renderer;

// Cloud layer fixtures (CloudLayerDescription). The Atmosphere anchors at the world origin with +Y up and +X as the
// layer's X axis, so the layer frame is the world frame.
inline constexpr float64 CLOUD_METRES_PER_KILOMETRE = 1000;
inline constexpr float32 CLOUD_BASE_METRES = 1000;
inline constexpr float32 CLOUD_THICKNESS_METRES = 500;
inline constexpr float32 CLOUD_SIZE_METRES = 40000;
inline constexpr float32 CLOUD_HALF_SIZE_METRES = CLOUD_SIZE_METRES / 2;
inline constexpr float32 CLOUD_CAMERA_HEIGHT_METRES = 2;

/// Aim the central pixel's centre along directionWorld, as SetOrbitalCamera does, with a near plane short enough
/// for surfaces a few hundred metres away and a far plane beyond the layer.
inline void SetCloudCamera(renderer::ViewDescription& inoutCamera,
                           math::Vector3 directionWorld,
                           math::Vector3 upWorld,
                           uint32 width = WIDTH,
                           uint32 height = HEIGHT)
{
    constexpr float32 TARGET_OFFSET_METRES = 1000;
    constexpr float32 NEAR_METRES = 1;
    constexpr float32 FAR_METRES = 200000;
    constexpr float32 FIELD_OF_VIEW_RADIANS = 0.05F;
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    REQUIRE(math::TryLookAt(inoutCamera.CameraPosition,
                            inoutCamera.CameraPosition + directionWorld * TARGET_OFFSET_METRES,
                            upWorld,
                            worldToView) == math::MathStatus::Success);
    REQUIRE(math::TryPerspectiveReverseZ(FIELD_OF_VIEW_RADIANS,
                                         static_cast<float32>(width) / static_cast<float32>(height),
                                         NEAR_METRES,
                                         FAR_METRES,
                                         viewToClip) == math::MathStatus::Success);
    for (math::Vector4& column : viewToClip.Columns)
    {
        column.Z = column.W - column.Z;
    }
    viewToClip.Columns[2].X = -1.0F / static_cast<float32>(width);
    viewToClip.Columns[2].Y = 1.0F / static_cast<float32>(height);
    inoutCamera.OrthographicCamera = false;
    inoutCamera.Depth = renderer::DepthConvention::Conventional;
    inoutCamera.InfiniteFar = false;
    inoutCamera.CameraForward = directionWorld;
    inoutCamera.WorldToClip = viewToClip * worldToView;
}

inline float64 GetCloudAxis(const math::Vector3d& value, usize axis)
{
    return axis == 0 ? value.X : (axis == 1 ? value.Y : value.Z);
}

/// Distances in metres along a reference ray.
struct CloudInterval final
{
    float64 Near = 0;
    float64 Far = 0;
};

/// Clip origin + t * direction, t in [0, maximumMetres], to the box [minimum, maximum] in metres.
inline bool ClipCloudReference(const math::Vector3d& originWorld,
                               const math::Vector3d& directionWorld,
                               const math::Vector3d& minimumWorld,
                               const math::Vector3d& maximumWorld,
                               float64 maximumMetres,
                               CloudInterval& outInterval)
{
    constexpr usize AXIS_COUNT = 3;
    constexpr float64 PARALLEL_EPSILON = 1e-12;
    float64 near = 0;
    float64 far = maximumMetres;
    for (usize axis = 0; axis < AXIS_COUNT; ++axis)
    {
        const float64 origin = GetCloudAxis(originWorld, axis);
        const float64 direction = GetCloudAxis(directionWorld, axis);
        const float64 minimum = GetCloudAxis(minimumWorld, axis);
        const float64 maximum = GetCloudAxis(maximumWorld, axis);
        if (math::Abs(direction) < PARALLEL_EPSILON)
        {
            if (origin < minimum || origin > maximum)
            {
                return false;
            }
            continue;
        }
        const float64 first = (minimum - origin) / direction;
        const float64 second = (maximum - origin) / direction;
        near = math::Max(near, math::Min(first, second));
        far = math::Min(far, math::Max(first, second));
    }
    outInterval = {near, far};
    return near < far;
}

struct CloudReference final
{
    /// Radiance scattered toward the camera at the layer's entry, per unit top-of-atmosphere illuminance.
    float64 Radiance = 0;
    float64 Transmittance = 1;
    float64 EntryMetres = 0;
    bool IsHit = false;
};

/// Independent binary64 scattering of the Sun through a homogeneous slab with sharp sides: a dense midpoint rule along
/// the view ray, single scattering over the slab's exact path toward the Sun plus the slab's conservative two-stream
/// field, and the air's transmittance and the Earth's shadow from the clear-sky quadrature at each point.
inline CloudReference IntegrateCloudReference(const renderer::CloudLayerDescription& clouds,
                                              math::Vector3d eyeWorld,
                                              math::Vector3d directionWorld,
                                              math::Vector3d sunWorld,
                                              usize channel)
{
    constexpr usize VIEW_STEPS = 4096;
    constexpr usize SOLAR_STEPS = 256;
    constexpr float64 UNBOUNDED_METRES = 1e7;
    const float64 halfX = static_cast<float64>(clouds.SizeXMetres) * 0.5;
    const float64 halfZ = static_cast<float64>(clouds.SizeZMetres) * 0.5;
    const float64 base = static_cast<float64>(clouds.BaseHeightMetres);
    const math::Vector3d minimumWorld{-halfX, base, -halfZ};
    const math::Vector3d maximumWorld{halfX, base + static_cast<float64>(clouds.ThicknessMetres), halfZ};
    CloudReference result;
    CloudInterval view;
    if (ClipCloudReference(eyeWorld, directionWorld, minimumWorld, maximumWorld, UNBOUNDED_METRES, view) == false)
    {
        return result;
    }
    const float64 near = view.Near;
    const float64 far = view.Far;
    const float64 extinction = static_cast<float64>(clouds.Density) * static_cast<float64>(clouds.ExtinctionPerMetre);
    const float64 scattering = extinction * static_cast<float64>(clouds.SingleScatteringAlbedo);
    const float64 asymmetry = static_cast<float64>(clouds.PhaseAsymmetry);
    const float64 phaseBase = 1 + asymmetry * asymmetry - 2 * asymmetry * math::Dot(directionWorld, sunWorld);
    const float64 phase = (1 - asymmetry * asymmetry) / (4 * math::kPi * phaseBase * std::sqrt(phaseBase));
    // The conservative two-stream field of the slab
    // (docs/architecture/world-environment.md#weather-driven-cloud-layer): net flux N = mu0 / (1 + k tau), mean
    // intensity N (1 + 2 k (tau - t)) / (2 pi), less the unscattered beam's share.
    const float64 thickness = static_cast<float64>(clouds.ThicknessMetres);
    const float64 sunCosine = sunWorld.Y;
    const float64 netFlux = sunCosine / (1 + (1 - asymmetry) * extinction * thickness);
    const float64 step = (far - near) / static_cast<float64>(VIEW_STEPS);
    for (usize sample = 0; sample < VIEW_STEPS; ++sample)
    {
        const float64 distance = near + (static_cast<float64>(sample) + 0.5) * step;
        const math::Vector3d pointWorld = eyeWorld + directionWorld * distance;
        CloudInterval sun;
        REQUIRE(ClipCloudReference(pointWorld, sunWorld, minimumWorld, maximumWorld, UNBOUNDED_METRES, sun) == true);
        const math::Vector3d pointKilometres{pointWorld.X / CLOUD_METRES_PER_KILOMETRE,
                                             EARTH_GROUND_RADIUS_KILOMETRES + pointWorld.Y / CLOUD_METRES_PER_KILOMETRE,
                                             pointWorld.Z / CLOUD_METRES_PER_KILOMETRE};
        float64 airTransmittance = 0;
        if (ComputeEarthSolarTransmittance(pointKilometres, sunWorld, channel, SOLAR_STEPS, airTransmittance) == true)
        {
            const float64 sunTransmittance = std::exp(-extinction * sun.Far);
            float64 diffuse = 0;
            if (sunCosine > 0 && clouds.Validation.ShouldUseSingleScatteringOnly == false)
            {
                const float64 depthToBottom = extinction * (pointWorld.Y - base);
                const float64 meanIntensity = netFlux * (1 + 2 * (1 - asymmetry) * depthToBottom) / (2 * math::kPi);
                diffuse = math::Max(meanIntensity - sunTransmittance / (4 * math::kPi), 0.0);
            }
            result.Radiance += std::exp(-extinction * (distance - near)) * scattering *
                               (phase * sunTransmittance + diffuse) * airTransmittance * step;
        }
    }
    result.Transmittance = std::exp(-extinction * (far - near));
    result.EntryMetres = near;
    result.IsHit = true;
    return result;
}

inline math::Vector3d ToDouble(math::Vector3 value)
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

/// Binary64 Simpson integration of the compact density profile over the clipped ray, with sharp slab edges.
inline float64 IntegrateCloudDensityReference(const renderer::CloudLayerDescription& clouds,
                                              math::Vector3d eyeLocal,
                                              math::Vector3d directionLocal,
                                              float64 maximumMetres)
{
    constexpr usize REFERENCE_STEPS = 32768;
    constexpr float64 SUPPORT_HALF_EXTENT_SCALE = 0.375;
    const float64 thicknessMetres = static_cast<float64>(clouds.ThicknessMetres);
    const math::Vector3d centerLocal{0, static_cast<float64>(clouds.BaseHeightMetres) + thicknessMetres * 0.5, 0};
    const math::Vector3d halfSupportLocal = math::Vector3d{static_cast<float64>(clouds.SizeXMetres),
                                                           thicknessMetres,
                                                           static_cast<float64>(clouds.SizeZMetres)} *
                                            SUPPORT_HALF_EXTENT_SCALE;
    CloudInterval support;
    if (ClipCloudReference(eyeLocal,
                           directionLocal,
                           centerLocal - halfSupportLocal,
                           centerLocal + halfSupportLocal,
                           maximumMetres,
                           support) == false)
    {
        return 1;
    }
    const auto evaluateDensity = [&](float64 distanceMetres) {
        const math::Vector3d pointLocal = eyeLocal + directionLocal * distanceMetres - centerLocal;
        const float64 x = pointLocal.X / halfSupportLocal.X;
        const float64 y = pointLocal.Y / halfSupportLocal.Y;
        const float64 z = pointLocal.Z / halfSupportLocal.Z;
        const float64 shape = (1 - x * x) * (1 - y * y) * (1 - z * z);
        return shape * shape * (1 + x * y * z) * 0.5;
    };
    const float64 step = (support.Far - support.Near) / REFERENCE_STEPS;
    float64 integratedDensity = evaluateDensity(support.Near) + evaluateDensity(support.Far);
    for (usize index = 1; index < REFERENCE_STEPS; ++index)
    {
        const float64 distanceMetres = support.Near + static_cast<float64>(index) * step;
        const float64 simpsonWeight = index % 2 == 0 ? 2 : 4;
        integratedDensity += simpsonWeight * evaluateDensity(distanceMetres);
    }
    const float64 extinction = static_cast<float64>(clouds.ExtinctionPerMetre) * static_cast<float64>(clouds.Density);
    return std::exp(-extinction * integratedDensity * step / 3);
}

inline renderer::CloudLayerDescription MakeCloudLayer(float32 extinctionPerMetre)
{
    renderer::CloudLayerDescription clouds;
    clouds.IsEnabled = true;
    clouds.BaseHeightMetres = CLOUD_BASE_METRES;
    clouds.ThicknessMetres = CLOUD_THICKNESS_METRES;
    clouds.SizeXMetres = CLOUD_SIZE_METRES;
    clouds.SizeZMetres = CLOUD_SIZE_METRES;
    clouds.EdgeFadeMetres = 0;
    clouds.Density = 1;
    clouds.ExtinctionPerMetre = extinctionPerMetre;
    return clouds;
}
// The slab is CLOUD_REGION_DEPTH_METRES deep along Z, split at z = 0:
// Regions[1] (z >= 0) faces a camera on the +Z side and Regions[0] lies behind it. The camera sits at the slab's
// middle height, CLOUD_REGION_GAP_METRES outside its +Z face, and the Sun is off so only the view ray's extinction
// and the test source terms act.
inline constexpr float32 CLOUD_REGION_HALF_DEPTH_METRES = 400;
inline constexpr float32 CLOUD_REGION_GAP_METRES = 500;
inline constexpr float32 CLOUD_REGION_EYE_HEIGHT_METRES = CLOUD_BASE_METRES + CLOUD_THICKNESS_METRES / 2;
inline constexpr usize CLOUD_FRONT_REGION = 1;
inline constexpr usize CLOUD_BACK_REGION = 0;

struct CloudRegionExtinction final
{
    float32 FrontPerMetre;
    float32 BackPerMetre;
};

inline renderer::CloudLayerDescription MakeCloudRegions(CloudRegionExtinction extinction)
{
    renderer::CloudLayerDescription clouds = MakeCloudLayer(0);
    clouds.SizeZMetres = 2 * CLOUD_REGION_HALF_DEPTH_METRES;
    clouds.SingleScatteringAlbedo = 0;
    clouds.TestField.IsEnabled = true;
    clouds.TestField.SplitNormalLocal = {0, 0, 1};
    clouds.TestField.SplitOffsetMetres = 0;
    clouds.TestField.Regions[CLOUD_FRONT_REGION].ExtinctionPerMetre = extinction.FrontPerMetre;
    clouds.TestField.Regions[CLOUD_BACK_REGION].ExtinctionPerMetre = extinction.BackPerMetre;
    return clouds;
}

inline float64 GetCloudChannel(math::Vector3 value, usize channel)
{
    return static_cast<float64>(channel == 0 ? value.X : (channel == 1 ? value.Y : value.Z));
}

/// The clustered default graph with one emissive triangle facing +Z along the central ray. The Sun starts dark
/// to isolate cloud attenuation and test source radiance. Tests can supply their own Sun and move the backdrop.
struct CloudBackdropScene final
{
    GraphGpuFixture Fixture;
    core::UniquePtr<renderer::RenderGraphPackage> Package;
    StaticArray<math::Vector3, VERTEX_COUNT> Normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    uint32 MaterialIndex = 0;
    renderer::SceneShaderMaterial Material;
    renderer::SceneShaderInputs Inputs;
    uint64 Revision = 0;
    uint64 ContentRevision = 1;

    explicit CloudBackdropScene(uint32 width = WIDTH,
                                uint32 height = HEIGHT,
                                bool shouldEnableGpuTiming = false,
                                float32 toneMappingExposure = 0)
        : Fixture({}, { .Width = width, .Height = height }, shouldEnableGpuTiming),
          Package(LoadPackage({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"}))
    {
        const renderer::RenderGraphPrograms programs =
            Package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
        renderer::RenderGraphPlan plan = Package->GetPlan();
        namespace format = ludus::content::render_graph_format;
        StaticArray<format::Pass, format::MAX_PASSES> passes;
        if (toneMappingExposure > 0)
        {
            REQUIRE(plan.Passes.GetSize() <= passes.GetSize());
            for (usize index = 0; index < plan.Passes.GetSize(); ++index)
            {
                passes[index] = plan.Passes[index];
                if (passes[index].Program == format::Technique::ColorAndDepth)
                {
                    passes[index].ToneMappingExposure = toneMappingExposure;
                }
            }
            plan.Passes = {passes.GetData(), plan.Passes.GetSize()};
        }
        REQUIRE(PollAtmosphereGraph(Fixture,
                                    Fixture.Graph.Initialize(Fixture.Device, plan, programs, nullptr, width, height)) ==
                rhi::RasterStatus::Ready);
        constexpr float32 TRIANGLE_HALF_SIZE_METRES = 50;
        constexpr float32 FULL_FRAME_TRIANGLE_HALF_SIZE_METRES = 240;
        const float32 halfSizeMetres =
            width == WIDTH ? TRIANGLE_HALF_SIZE_METRES : FULL_FRAME_TRIANGLE_HALF_SIZE_METRES;
        Fixture.Positions = {
            {{-halfSizeMetres, -halfSizeMetres, 0}, {halfSizeMetres, -halfSizeMetres, 0}, {0, halfSizeMetres, 0}}};
        Fixture.Meshes[0].Geometry.Normals = Normals.GetData();
        Fixture.Meshes[0].MaterialBindings = {&MaterialIndex, 1};
        Material.BaseColor = {};
        Material.ShouldRegisterRasterMeshLight = false;
        Inputs.Materials = {&Material, 1};
        renderer::ViewDescription& camera = Fixture.Cameras[0];
        camera.Atmosphere.IsEnabled = true;
        camera.Atmosphere.ShouldLightScene = true;
        camera.Atmosphere.SolarIlluminance = {};
        camera.Atmosphere.DirectionToSunWorld = {0, 1, 0};
    }

    renderer::ViewDescription& GetCamera()
    {
        return Fixture.Cameras[0];
    }

    /// Place the backdrop distanceMetres along the camera's central ray with the given emission.
    void SetBackdrop(math::Vector3 directionWorld, float32 distanceMetres, math::Vector3 emission)
    {
        Fixture.Items[0].MeshToWorld.Translation = GetCamera().CameraPosition + directionWorld * distanceMetres;
        Material.Emission = emission;
        ++ContentRevision;
    }

    void Prepare(const renderer::CloudLayerDescription& clouds)
    {
        GetCamera().Atmosphere.Clouds = clouds;
        renderer::RenderGraphReport report;
        REQUIRE(PollAtmosphereGraph(Fixture,
                                    Fixture.Graph.Update({Fixture.Meshes.GetData(), Fixture.Meshes.GetSize()},
                                                         {Fixture.Items.GetData(), Fixture.Items.GetSize()},
                                                         {&GetCamera(), 1},
                                                         ++Revision,
                                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                         report,
                                                         &Inputs,
                                                         ContentRevision)) == rhi::RasterStatus::Ready);
    }

    /// Draw with the given layer and return the frame.
    const StaticArray<uint8, PIXEL_BYTES>& Draw(const renderer::CloudLayerDescription& clouds)
    {
        Prepare(clouds);
        ReadAtmosphereFrame(Fixture);
        return Fixture.Pixels;
    }
};

/// Air transmittance from the eye (world metres, anchor at the origin) to distanceMetres along a unit ray.
inline float64
ComputeCloudAirTransmittance(math::Vector3 eyeWorld, math::Vector3d rayWorld, float64 distanceMetres, usize channel)
{
    constexpr usize AIR_STEPS = 2048;
    constexpr usize AIR_SOLAR_STEPS = 16;
    const math::Vector3d eyeKilometres{static_cast<float64>(eyeWorld.X) / CLOUD_METRES_PER_KILOMETRE,
                                       EARTH_GROUND_RADIUS_KILOMETRES +
                                           static_cast<float64>(eyeWorld.Y) / CLOUD_METRES_PER_KILOMETRE,
                                       static_cast<float64>(eyeWorld.Z) / CLOUD_METRES_PER_KILOMETRE};
    return IntegrateEarthSkySegment(eyeKilometres,
                                    rayWorld,
                                    {0, 1, 0},
                                    channel,
                                    distanceMetres / CLOUD_METRES_PER_KILOMETRE,
                                    AIR_STEPS,
                                    AIR_SOLAR_STEPS)
        .Transmittance;
}
} // namespace ludus::graphics::renderer::testing
