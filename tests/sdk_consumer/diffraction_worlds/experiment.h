#pragma once
#include "../../../modules/graphics/renderer/tests/wave_screens_reference.h"
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/graphics/renderer/optical_slice.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>

#include <string_view>
namespace diffraction
{
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
using parsing::JsonValue;
using renderer::VirtualDetectorCell;
using renderer::VirtualDetectorRecord;
using renderer::VirtualDetectorStatus;
using Cells = Array<VirtualDetectorCell>;
using Status = rhi::RasterStatus;
constexpr logging::LogCategory LOG_DIFFRACTION{"Diffraction"};
constexpr uint32 EXTENT = 64;
constexpr usize SCENE_BYTES = usize{16} * 1024 * 1024;
constexpr usize QUAD_VERTICES = 4;
constexpr usize QUAD_INDICES = 6;
constexpr StaticArray<uint32, QUAD_INDICES> INDICES{{0, 1, 2, 0, 2, 3}};
using Powers = StaticArray<renderer::OpticalPower, LUDUS_SLICE_METHOD_COUNT>;

/// Identity that one screen edge must have in the renderer.
struct Boundary final
{
    uint64 SourceId = 0;
    uint32 BoundaryId = 0;
};
struct Experiment final
{
    StaticArray<renderer::AnalyticSurface, wave_test::MAX_SCREENS> Surfaces;
    usize SurfaceCount = 0;
    /// One for each of Reference.Screens.
    StaticArray<Boundary, wave_test::MAX_SCREENS> Boundaries{};
    renderer::DirectLight Light;
    renderer::VirtualDetector Detector;
    wave_test::ScreenBench Reference;
    renderer::RenderGraphMesh Blocker;
    renderer::RenderGraphItem Item;
    usize MeshCount = 0;
    float32 MaskThreshold = 0;
    renderer::BoundedField Field;
    static constexpr usize MATERIAL_COUNT = 3;
    StaticArray<renderer::SceneShaderMaterial, MATERIAL_COUNT> Materials{};
    bool HasField = false;
    bool HasLight = false;
    bool HasDetector = false;
};

struct Placement final
{
    math::Vector3d PositionWorld{};
    float64 TurnDegrees = 0;
};
struct GraphRun final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    renderer::RenderGraphActivation Activation;
    usize UniformCount = 0;
    usize ResourceCount = 0;
    uint64 Revision = 0;
};

bool Refuse(std::string_view reason) noexcept;
bool ReadNumber(JsonValue values, std::string_view key, float64& outNumber) noexcept;
math::Vector3 ToFloat(math::Vector3d value) noexcept;
bool ReadMember(JsonValue components,
                const Placement& placement,
                uint64 sourceId,
                Experiment& inoutExperiment) noexcept;
renderer::SceneShaderInputs MakeInputs(const Experiment& experiment) noexcept;
bool CheckMeasurement(const renderer::OpticalConnection& selected, const renderer::OpticalPower& slice) noexcept;
bool CheckSlice(GraphRun& inoutRun, const Experiment& experiment, const Powers& powers) noexcept;
bool RenderAccepted(GraphRun& inoutRun) noexcept;
bool DrawRecords(GraphRun& inoutRun,
                 const Experiment& experiment,
                 const renderer::ViewDescription& camera,
                 usize capacity,
                 usize bytes,
                 Array<uint8>& outBytes) noexcept;
bool RunMixed(GraphRun& inoutRun, const Experiment& saved, bool isOptical) noexcept;
} // namespace diffraction
