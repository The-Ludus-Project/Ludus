#pragma once

// Scenes and expected records of the environment sampling fixture (environment_sampling_cases.h), shared by the CPU
// kernel test and the GPU graph test. Expected densities come from the CPU distribution (EvaluateEnvironmentPdf), which
// reads neither the packed tickets nor the shader. Test-only.

#include "../src/internal/environment_data.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>

namespace ludus::graphics::renderer::testing
{
/// The environment that lights an EnvironmentSamplingScene.
enum class SampledEnvironment : foundation::uint8
{
    /// A tinted map on the fixture's texel grid with lit polar rows, a black row, black texels and a bright texel
    /// beside the longitude seam that holds nearly half of the power.
    Map,
    /// The same grid without any radiance, which keeps the uniform proposal.
    BlackMap,
    /// One radiance in every direction.
    Constant,
};

/// One case's record, as the fixture's EnvironmentSamplingRecord lays it out.
struct EnvironmentSamplingRecord final
{
    foundation::math::Vector4 Drawn;
    foundation::math::Vector4 Incident;
    foundation::math::Vector4 Probe;
    foundation::StaticArray<foundation::uint32, 4> State;
};

/// A black triangle under one environment, which is the scene's only light. Its descriptions borrow this object's
/// arrays, so it is neither copied nor moved.
struct EnvironmentSamplingScene final
{
    static constexpr foundation::usize CORNER_COUNT = 3;
    foundation::StaticArray<foundation::math::Vector3, CORNER_COUNT> PositionsWorld{{{-1, 0, 0}, {1, 0, 0}, {0, 1, 0}}};
    foundation::StaticArray<foundation::uint32, CORNER_COUNT> Indices{{0, 1, 2}};
    foundation::Array<foundation::math::Vector3> Pixels;
    foundation::StaticArray<RenderGraphMesh, 1> Meshes{};
    foundation::StaticArray<RenderGraphItem, 1> Items{};
    SceneShaderMaterial Material;
    SceneShaderInputs Inputs;
    SampledEnvironment Kind = SampledEnvironment::Map;

    explicit EnvironmentSamplingScene(SampledEnvironment kind);
    EnvironmentSamplingScene(const EnvironmentSamplingScene&) = delete;
    EnvironmentSamplingScene& operator=(const EnvironmentSamplingScene&) = delete;
};

/// Check every case: the drawn direction's density and radiance, the probes' densities, that a ray leaving along a
/// probe reports the same density, that no draw reaches a black texel, and the drawn histogram against the CPU
/// distribution.
/// @param records One record per case, in case order.
void CheckEnvironmentSamplingRecords(const foundation::Array<EnvironmentSamplingRecord>& records,
                                     const EnvironmentSamplingScene& scene);
} // namespace ludus::graphics::renderer::testing
