#include "internal/reference_coating.h"
#include "internal/reference_dielectric.h"
#include <ludus/graphics/renderer/deferred_layout.h>
#include <ludus/graphics/renderer/hair_card.hpp>
#include <ludus/graphics/renderer/rain.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/renderer/views.hpp>

#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/stable_sort.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/status.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/profiling/profiling.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>

#include <atomic>
#include <cstddef>
#include <new>

#include "internal/environment_data.h"
#include "internal/foliage.h"
#include "internal/gpu_preview_data.h"
#include "internal/light_cluster_texture.h"
#include "internal/ltc_table_data.h"
#include "internal/mesh_ranges.h"
#include "internal/mesh_upload.h"
#include "internal/motion_pass.h"
#include "internal/probe_volume.h"
#include "internal/raster_mesh_light_shadows.h"
#include "internal/reference_data.h"
#include "internal/render_graph_deferred.h"
#include "internal/render_graph_ordered.h"
#include "internal/render_graph_ray.h"
#include "internal/sdr_compositor.h"
#include "internal/skin_pose_table.h"
#include "internal/terrain_levels.h"
#include "internal/terrain_normals.h"
#include "internal/uniform_set_table.h"
#include "internal/visibility_buffer.h"

#include "../shaders/foliage_wind_layout.h"
#include "../shaders/skinning_layout.h"

// Slot tables of the LUSL recipes the renderer binds, generated from the recipe sources
// (ludus_generate_renderer_shader_slots; docs/architecture/shading-language.md#resources-and-bindings).
#include "renderer_composite_slots.h"
#include "renderer_grid_slots.h"
#if defined(LUDUS_RENDERER_CLEAR_GLASS_SHADERS)
#    include "renderer_clear_glass_slots.h"
#endif

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace math = foundation::math;
using Status = rhi::RasterStatus;
using content::render_graph_format::CameraTraversal;
namespace internal
{
struct Access final
{
    static EnvironmentData* GetEnvironment(const EnvironmentMap* mapOrNull) noexcept
    {
        return mapOrNull != nullptr ? mapOrNull->mDataOrNull : nullptr;
    }
    static uint64 Owner(SkinPose value) noexcept
    {
        return value.mOwner;
    }
    static uint64 Generation(SkinPose value) noexcept
    {
        return value.mGeneration;
    }
    static usize Slot(SkinPose value) noexcept
    {
        return value.mSlot;
    }
    template <typename T>
    static uint64 Owner(T value) noexcept
    {
        return value.Owner;
    }
    template <typename T>
    static uint64 Generation(T value) noexcept
    {
        return value.Generation;
    }
    template <typename T>
    static usize Slot(T value) noexcept
    {
        return value.Slot;
    }
    struct Identity final
    {
        uint64 Owner, Generation;
        usize Slot;
    };
    template <typename T>
    static T Make(Identity identity) noexcept
    {
        T value;
        value.Owner = identity.Owner;
        value.Generation = identity.Generation;
        value.Slot = static_cast<uint32>(identity.Slot);
        return value;
    }
    static SkinPose MakeSkinPose(Identity identity) noexcept
    {
        SkinPose value;
        value.mOwner = identity.Owner;
        value.mGeneration = identity.Generation;
        value.mSlot = static_cast<uint32>(identity.Slot);
        return value;
    }
};
} // namespace internal
namespace
{
using internal::Access;
constexpr usize NO_MATERIAL = ~usize{0}, NO_SHADOW = ~usize{0};
/// Most shadow faces, each a raster pass, drawn in one frame.
constexpr uint32 MAX_MESH_LIGHT_SHADOW_FACES_PER_FRAME = 64;
constexpr uint64 TRIANGLE_INDEX_COUNT = internal::CORNERS_PER_TRIANGLE;
/// Rows of an instance's mesh-to-clip transform, and of its mesh-to-world affine rows.
constexpr usize CLIP_ROW_COUNT = 4;
constexpr usize WORLD_ROW_COUNT = 3;
/// Packet/item marker for a flat draw using the bound program's zero-filled default uniforms.
constexpr usize NO_UNIFORM = ~usize{0};
/// Item/packet marker for rigid geometry.
constexpr usize NO_SKIN_POSE = ~usize{0};
/// Fine and coarse representations of a scene item.
constexpr usize ITEM_LEVEL_COUNT = 2;
/// Influence and palette buffers a skinned lit vertex stage reads.
constexpr usize SKIN_BINDING_COUNT = 2;
/// Vertex storage buffers skinning needs: influences and the current and previous palettes of the motion pass.
constexpr uint32 SKIN_VERTEX_STORAGE_COUNT = 3;
constexpr usize LIT_SHADOW_OFFSET = FORWARD_SHADOW_OFFSET;
constexpr usize CLUSTER_SHADOW_OFFSET = CLUSTERED_SHADOW_OFFSET;
constexpr usize LIT_BYTES = FORWARD_SURFACE_OFFSET;
constexpr usize CLUSTER_GRID_OFFSET = CLUSTERED_GRID_OFFSET;
constexpr usize CLUSTER_BYTES = CLUSTERED_SURFACE_OFFSET;
constexpr usize AUTHORED_PARAMETER_BYTES = LUDUS_AUTHORED_PARAMETER_WORDS * sizeof(math::Vector4);
// Authored, IrradianceSh, HairStrand, HairHighlights and SkinScattering.
constexpr usize AUTHORED_MEMBER_COUNT = 5;
constexpr usize CLUSTER_LIGHT_WORD_COUNT = static_cast<usize>(CLUSTERED_LIGHT_COUNT) * FORWARD_LIGHT_WORDS;
constexpr usize LIGHT_GRID_ROW_COUNT = CLUSTERED_GRID_ROWS;
constexpr usize LEGACY_LIGHT_PARAMETER_BYTES = LIT_BYTES + sizeof(math::Vector4) + AUTHORED_PARAMETER_BYTES;
// Owner-thread scratch is charged to Limits::HostBytes. Keeping large reflected
// layouts here avoids overflowing the browser's default 64 KiB call stack.
struct LitMaterialParameters final
{
    math::Vector4 Tint;
    math::Vector4 UvTransform;
    math::Vector4 Options;
    math::Vector4 Pbr;
    math::Vector4 Emission;
    math::Vector4 EnvironmentIrradiance;
    math::Vector4 EnvironmentRadiance;
    math::Vector4 BakeScale;
    math::Vector4 BakeUv;
    StaticArray<math::Vector4, CLUSTER_LIGHT_WORD_COUNT> Lights{};
    StaticArray<math::Vector4, SHADOW_DATA_WORDS> ShadowData{};
    StaticArray<math::Vector4, LIGHT_GRID_ROW_COUNT> GridRows{};
    math::Vector4 GridMinimum{};
    math::Vector4 GridScale{};
    math::Vector4 SurfaceMap{};
    math::Vector4 Authored{};
    StaticArray<math::Vector4, internal::ENVIRONMENT_SH_COUNT> IrradianceSh{};
    math::Vector4 HairStrand{};
    math::Vector4 HairHighlights{};
    math::Vector4 SkinScattering{};
};
static_assert(sizeof(LitMaterialParameters) == CLUSTER_BYTES + sizeof(math::Vector4) + AUTHORED_PARAMETER_BYTES);
struct LitMaterialScratch final
{
    LitMaterialParameters Parameters{};
    StaticArray<uint8, LEGACY_LIGHT_PARAMETER_BYTES> Legacy{};
    LightSelection Selection{};
};
using ShadowRegionScratch = StaticArray<ShadowRegion, SHADOW_REGION_CAPACITY>;
constexpr uint64 LAST_ID = ~uint64{0};
// An explicit Initialize reserves identity; no resource registration at static initialization.
std::atomic<uint64> gNextOwner{1};
uint64 ReserveOwner() noexcept
{
    auto next = gNextOwner.load(std::memory_order_relaxed);
    while (next != LAST_ID)
    {
        if (gNextOwner.compare_exchange_weak(next, next + 1, std::memory_order_relaxed))
        {
            return next;
        }
    }
    return 0;
}
bool ValidCapacities(const Limits& limits) noexcept
{
    constexpr uint32 invalid = ~uint32{0};
    const uint32 counts[]{limits.Meshes,
                          limits.Snapshots,
                          limits.Views,
                          limits.Objects,
                          limits.Presentations,
                          limits.MaterialPrograms,
                          limits.Materials,
                          limits.ShadowAtlases,
                          limits.UniformSets,
                          limits.SkinPoses};
    for (const auto count : counts)
    {
        if (count == 0 || count == invalid)
        {
            return false;
        }
    }
    // Mesh reference counters cover primary and LOD references in every snapshot.
    return limits.HostBytes != 0 && uint64(limits.Objects) * limits.Snapshots <= invalid / 2 &&
           // Snapshot references include prepared views, atlases and four RT1 captures.
           uint64(limits.Views) + limits.ShadowAtlases + 4 <= invalid;
}
bool Accepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}
Status RendererAdmission(rhi::DeviceHandle device, bool mutation = true) noexcept
{
    // Every renderer operation starts here, including each step of a reference capture.
    bool isFrameOpen = false;
    switch (rhi::GetDeviceStatus(device, isFrameOpen))
    {
        case rhi::DeviceStatus::Ready:
            return mutation == true && isFrameOpen == true ? Status::InvalidState : Status::Ready;
        case rhi::DeviceStatus::InvalidHandle:
            return Status::InvalidHandle;
        case rhi::DeviceStatus::DeviceLost:
            return Status::DeviceLost;
        case rhi::DeviceStatus::Pending:
            return Status::NotReady;
        default:
            return Status::Failed;
    }
}
/// Largest world-unit distance a debug depth range may name (matches the camera-position bound
/// plus a full scene span), keeping the packed per-instance floats finite and ordered.
constexpr float32 MAX_DEBUG_DEPTH_DISTANCE = 10000000.0F;
/// Accepted scene lighting exposure multiplier.
constexpr float32 MIN_EXPOSURE = 0.000001F;
constexpr float32 MAX_EXPOSURE = 1000;
/// The output pass's flags word is backdrop + ANTIALIASING_FLAG_SCALE * mode (renderer_output.lusl).
constexpr float32 ANTIALIASING_FLAG_SCALE = 2;
/// The output flags as the shader reads them: bit 0 the backdrop, the bits above the antialiasing mode.
float32 GetOutputFlags(const LightingOutput& lighting) noexcept
{
    return (lighting.HasBackdrop == true ? 1.0F : 0.0F) +
           ANTIALIASING_FLAG_SCALE * static_cast<float32>(static_cast<uint8>(lighting.Antialiasing));
}
/// Smallest perceptual roughness a lit surface accepts; lower values alias badly.
constexpr float32 MIN_ROUGHNESS = 0.045F;
/// Pipeline variants a scene program compiles: lit programs without HDR need fewer.
constexpr uint32 LDR_LIT_PROGRAM_VARIANT_COUNT = 3;
constexpr uint32 PROGRAM_VARIANT_COUNT = 6;
/// Snapshot items per frustum-culling group.
constexpr usize CULL_GROUP_ITEM_COUNT = 16;
/// Output composite fragment bindings: uniforms, source texture and sampler.
constexpr usize OUTPUT_FRAGMENT_BINDING_COUNT = 3;
bool IsDebugDepthRangeValid(math::Vector2 range) noexcept
{
    return math::IsFinite(range) == true && ((range.X == 0 && range.Y == 0) || (range.X >= 0 && range.X < range.Y &&
                                                                                range.Y <= MAX_DEBUG_DEPTH_DISTANCE));
}
static_assert(static_cast<uint32>(MaterialDebugView::LightCount) == MATERIAL_DEBUG_VIEW_LIGHT_COUNT);
static_assert(static_cast<uint32>(MaterialDebugView::Wireframe) == MATERIAL_DEBUG_VIEW_WIREFRAME);
static_assert(static_cast<uint32>(MaterialDebugView::OpaqueWireframe) == MATERIAL_DEBUG_VIEW_OPAQUE_WIREFRAME);
static_assert(static_cast<uint32>(MaterialDebugView::BaseColor) == MATERIAL_DEBUG_VIEW_BASE_COLOR);
bool ValidColor(math::Vector4 color) noexcept
{
    return math::IsFinite(color) && color.X >= 0 && color.X <= 1 && color.Y >= 0 && color.Y <= 1 && color.Z >= 0 &&
           color.Z <= 1 && color.W >= 0 && color.W <= 1;
}
/// Room of a changing mesh: a share of its elements and a minimum, so that small edits rarely need new buffers.
constexpr usize CHANGING_MESH_ROOM_DIVISOR = 8;
constexpr usize CHANGING_MESH_MINIMUM_ROOM = 1536;
usize GetChangingCapacity(usize count, usize limit) noexcept
{
    return math::Min(limit, count + math::Max(count / CHANGING_MESH_ROOM_DIVISOR, CHANGING_MESH_MINIMUM_ROOM));
}
struct SlotIdentity
{
    uint64 Generation = 1;
    bool Used = false;
    bool Owned = false;
};
template <typename T>
Status FreeSlot(const T* slots, usize count, usize& output) noexcept
{
    bool exhausted = false;
    for (usize i = 0; i < count; ++i)
    {
        if (slots[i].Used == false)
        {
            if (slots[i].Generation != LAST_ID)
            {
                output = i;
                return Status::Ready;
            }
            exhausted = true;
        }
    }
    return exhausted ? Status::IdentityExhausted : Status::CapacityExceeded;
}
template <typename T, typename Handle>
T* Resolve(T* slots, usize count, uint64 owner, Handle handle) noexcept
{
    const auto index = Access::Slot(handle);
    if (Access::Owner(handle) != owner || index >= count)
    {
        return nullptr;
    }
    auto& slot = slots[index];
    return slot.Used && slot.Owned && slot.Generation == Access::Generation(handle) ? &slot : nullptr;
}
template <typename T>
Status FreeSlot(const Array<T>& slots, usize& output) noexcept
{
    return FreeSlot(slots.GetData(), slots.GetSize(), output);
}
template <typename T, usize N>
Status FreeSlot(const T (&slots)[N], usize& output) noexcept
{
    return FreeSlot(slots, N, output);
}
template <typename T, typename Handle>
T* Resolve(Array<T>& slots, uint64 owner, Handle handle) noexcept
{
    return Resolve(slots.GetData(), slots.GetSize(), owner, handle);
}
template <typename T, usize N, typename Handle>
T* Resolve(T (&slots)[N], uint64 owner, Handle handle) noexcept
{
    return Resolve(slots, N, owner, handle);
}
void Retire(SlotIdentity& slot) noexcept
{
    slot.Used = slot.Owned = false;
    ++slot.Generation; // LAST_ID slots are never admitted, so retirement cannot wrap.
}
math::Matrix4 Matrix(const math::Affine3& transform) noexcept
{
    return {{math::Vector4{transform.Columns[0].X, transform.Columns[0].Y, transform.Columns[0].Z, 0},
             math::Vector4{transform.Columns[1].X, transform.Columns[1].Y, transform.Columns[1].Z, 0},
             math::Vector4{transform.Columns[2].X, transform.Columns[2].Y, transform.Columns[2].Z, 0},
             math::Vector4{transform.Translation.X, transform.Translation.Y, transform.Translation.Z, 1}}};
}
using internal::Vertex;
using internal::VisibilityVertex;
struct Instance final
{
    math::Vector4 Rows[4];
    math::Vector4 Color;
    math::Vector4 WorldRows[3], NormalRows[3], Eye;
};
namespace composite_slots = ludus::shaders::renderer_composite::slots;
/// renderer_composite's fragment bindings: the image and its sampler.
constexpr usize COMPOSITE_BINDING_COUNT = 2;
constexpr usize FLAT_STREAM_COUNT = 2;
constexpr usize FLAT_ATTRIBUTE_COUNT = 6;
constexpr StaticArray<rhi::RasterVertexStream, FLAT_STREAM_COUNT> FLAT_STREAMS{{
    {sizeof(Vertex), false},
    {sizeof(Instance), true},
}};
constexpr StaticArray<rhi::RasterVertexAttribute, FLAT_ATTRIBUTE_COUNT> FLAT_ATTRIBUTES{{
    {0, 0, 0, rhi::RasterVertexFormat::Float3},
    {1, 1, 0, rhi::RasterVertexFormat::Float4},
    {2, 1, sizeof(math::Vector4), rhi::RasterVertexFormat::Float4},
    {3, 1, 2 * sizeof(math::Vector4), rhi::RasterVertexFormat::Float4},
    {4, 1, 3 * sizeof(math::Vector4), rhi::RasterVertexFormat::Float4},
    {5, 1, 4 * sizeof(math::Vector4), rhi::RasterVertexFormat::Float4},
}};
// Analytic grid pipelines read the same buffers through twelve attributes: position, the four
// world-to-clip rows, then the instance's colour, world and normal rows (see renderer_grid.lusl).
constexpr usize GRID_ATTRIBUTE_COUNT = 12;
constexpr usize GRID_COLOR_OFFSET = 4 * sizeof(math::Vector4);
constexpr usize GRID_WORLD_ROWS_OFFSET = 5 * sizeof(math::Vector4);
constexpr usize GRID_NORMAL_ROWS_OFFSET = 8 * sizeof(math::Vector4);
namespace grid_locations = ludus::shaders::renderer_grid::locations;
constexpr StaticArray<rhi::RasterVertexAttribute, GRID_ATTRIBUTE_COUNT> GRID_ATTRIBUTES{{
    {grid_locations::INPUT_POSITION_WORLD, 0, 0, rhi::RasterVertexFormat::Float3},
    {grid_locations::INPUT_ROW0, 1, 0, rhi::RasterVertexFormat::Float4},
    {grid_locations::INPUT_ROW1, 1, sizeof(math::Vector4), rhi::RasterVertexFormat::Float4},
    {grid_locations::INPUT_ROW2, 1, 2 * sizeof(math::Vector4), rhi::RasterVertexFormat::Float4},
    {grid_locations::INPUT_ROW3, 1, 3 * sizeof(math::Vector4), rhi::RasterVertexFormat::Float4},
    {grid_locations::INPUT_MINOR_COLOR, 1, GRID_COLOR_OFFSET, rhi::RasterVertexFormat::Float4},
    {grid_locations::INPUT_MAJOR_SPACING, 1, GRID_WORLD_ROWS_OFFSET, rhi::RasterVertexFormat::Float4},
    {grid_locations::INPUT_AXIS_U, 1, GRID_WORLD_ROWS_OFFSET + sizeof(math::Vector4), rhi::RasterVertexFormat::Float4},
    {grid_locations::INPUT_AXIS_V,
     1,
     GRID_WORLD_ROWS_OFFSET + 2 * sizeof(math::Vector4),
     rhi::RasterVertexFormat::Float4},
    {grid_locations::INPUT_CENTER, 1, GRID_NORMAL_ROWS_OFFSET, rhi::RasterVertexFormat::Float4},
    {grid_locations::INPUT_AXIS_COLOR_U,
     1,
     GRID_NORMAL_ROWS_OFFSET + sizeof(math::Vector4),
     rhi::RasterVertexFormat::Float4},
    {grid_locations::INPUT_AXIS_COLOR_V,
     1,
     GRID_NORMAL_ROWS_OFFSET + 2 * sizeof(math::Vector4),
     rhi::RasterVertexFormat::Float4},
}};
constexpr usize VISIBILITY_ATTRIBUTE_COUNT = 8;
constexpr usize VISIBILITY_PRIMITIVE_LOCATION = 6;
constexpr usize VISIBILITY_INSTANCE_LOCATION = 7;
constexpr StaticArray<rhi::RasterVertexStream, FLAT_STREAM_COUNT> VISIBILITY_STREAMS{{
    {sizeof(VisibilityVertex), false},
    {sizeof(Instance), true},
}};
constexpr StaticArray<rhi::RasterVertexAttribute, VISIBILITY_ATTRIBUTE_COUNT> VISIBILITY_ATTRIBUTES{{
    {0, 0, 0, rhi::RasterVertexFormat::Float3},
    {1, 1, 0, rhi::RasterVertexFormat::Float4},
    {2, 1, sizeof(math::Vector4), rhi::RasterVertexFormat::Float4},
    {3, 1, 2 * sizeof(math::Vector4), rhi::RasterVertexFormat::Float4},
    {4, 1, 3 * sizeof(math::Vector4), rhi::RasterVertexFormat::Float4},
    {5, 1, 4 * sizeof(math::Vector4), rhi::RasterVertexFormat::Float4},
    {VISIBILITY_PRIMITIVE_LOCATION, 0, sizeof(math::Vector3), rhi::RasterVertexFormat::Float2},
    {VISIBILITY_INSTANCE_LOCATION, 1, sizeof(Instance) - sizeof(math::Vector4), rhi::RasterVertexFormat::Float2},
}};
/// Grid resources are private to one immutable prepared view; RHI retires submitted uses.
struct WorldGridBuffers final
{
    rhi::DeviceHandle Device{};
    rhi::BufferHandle Vertices{};
    rhi::BufferHandle Indices{};
    rhi::BufferHandle Instances{};
    /// Axis ribbons drawn with the flat pipelines, always the first instances.
    uint32 Count = 0;
    usize PipelineCount = 0;
    /// One analytic plane instance follows the ribbons, with its own four corners after the ribbon quad.
    bool IsAnalytic = false;
    ~WorldGridBuffers() noexcept
    {
        static_cast<void>(rhi::Destroy(Device, Vertices));
        static_cast<void>(rhi::Destroy(Device, Indices));
        static_cast<void>(rhi::Destroy(Device, Instances));
    }
};
constexpr usize WORLD_GRID_VERTEX_COUNT = 4;
constexpr usize ANALYTIC_GRID_FOURTH_CORNER = 3;
constexpr usize WORLD_GRID_INDEX_COUNT = 6;
constexpr usize WORLD_GRID_PIPELINE_COUNT = 6;
constexpr usize WORLD_GRID_TARGET_VARIANTS = 2;
constexpr usize WORLD_GRID_UNORM_PIPELINE = 2;
constexpr usize WORLD_GRID_HDR_PIPELINE = 4;
constexpr usize WORLD_GRID_MATRIX_ROWS = 4;
/// Owner-thread scratch, charged to the renderer's host budget instead of the browser stack.
template <usize Capacity>
struct RibbonScratch final
{
    StaticArray<WorldGridLine, Capacity> Lines{};
    StaticArray<Instance, Capacity> Instances{};
};
using WorldGridScratch = RibbonScratch<WORLD_GRID_LINE_CAPACITY>;
using RainScratch = RibbonScratch<WORLD_GRID_LINE_CAPACITY + MAX_RAIN_PARTICLES>;
constexpr usize WORLD_GRID_ANALYTIC_VERTEX_COUNT = 2 * WORLD_GRID_VERTEX_COUNT;
/// Packs the plane into the instance fields renderer_grid.lusl reads; the ribbons precede it.
Instance PackWorldGridPlane(const math::Matrix4& worldToClip, const WorldGridPlane& plane) noexcept
{
    Instance instance{};
    for (usize row = 0; row < WORLD_GRID_MATRIX_ROWS; ++row)
    {
        instance.Rows[row] = {worldToClip.At(row, 0),
                              worldToClip.At(row, 1),
                              worldToClip.At(row, 2),
                              worldToClip.At(row, WORLD_GRID_MATRIX_ROWS - 1)};
    }
    instance.Color = {plane.MinorColor.X, plane.MinorColor.Y, plane.MinorColor.Z, plane.LinePixels};
    instance.WorldRows[0] = {plane.MajorColor.X, plane.MajorColor.Y, plane.MajorColor.Z, plane.SpacingWorld};
    instance.WorldRows[1] = {plane.HorizontalWorld.X,
                             plane.HorizontalWorld.Y,
                             plane.HorizontalWorld.Z,
                             plane.FadeStartWorld};
    instance.WorldRows[2] = {plane.VerticalWorld.X, plane.VerticalWorld.Y, plane.VerticalWorld.Z, plane.ExtentWorld};
    instance.NormalRows[0] = {plane.CenterWorld.X, plane.CenterWorld.Y, plane.CenterWorld.Z, plane.AxisPixels};
    instance.NormalRows[1] = {plane.HorizontalAxisColor.X, plane.HorizontalAxisColor.Y, plane.HorizontalAxisColor.Z, 0};
    instance.NormalRows[2] = {plane.VerticalAxisColor.X, plane.VerticalAxisColor.Y, plane.VerticalAxisColor.Z, 0};
    return instance;
}
template <usize Capacity>
Status PrepareWorldGridBuffers(rhi::DeviceHandle device,
                               const ViewDescription& description,
                               bool isAnalytic,
                               RibbonScratch<Capacity>& inoutScratch,
                               core::UniquePtr<WorldGridBuffers>& outBuffers) noexcept
{
    usize count = 0;
    float32 spacing = 0;
    if (BuildWorldGridLines(description, {inoutScratch.Lines.GetData(), WORLD_GRID_LINE_CAPACITY}, count, spacing) ==
        false)
    {
        return Status::InvalidDescription;
    }
    isAnalytic = isAnalytic == true && count != 0;
    WorldGridPlane plane;
    if (isAnalytic == true)
    {
        bool isVisible = false;
        if (BuildWorldGridPlane(description, plane, isVisible) == false || isVisible == false)
        {
            return Status::InvalidDescription;
        }
        // The plane draws every line on it, axes included; only the axis off the plane stays a ribbon.
        inoutScratch.Lines[0] = inoutScratch.Lines[count - WORLD_GRID_AXIS_COUNT + plane.NormalAxisIndex];
        count = 1;
    }
    if constexpr (Capacity > WORLD_GRID_LINE_CAPACITY)
    {
        count += BuildRainRibbons(description.Rain,
                                  description.CameraPosition,
                                  {inoutScratch.Lines.GetData() + count, MAX_RAIN_PARTICLES});
    }
    if (count == 0)
    {
        return Status::Ready;
    }
    core::UniquePtr<WorldGridBuffers> candidate;
    candidate.Reset(new (std::nothrow) WorldGridBuffers);
    if (candidate.Get() == nullptr)
    {
        return Status::OutOfMemory;
    }
    candidate->Device = device;
    StaticArray<Vertex, WORLD_GRID_ANALYTIC_VERTEX_COUNT> vertices{};
    vertices[0].Position = {-1, -1, 0};
    vertices[1].Position = {1, -1, 0};
    vertices[2].Position = {1, 1, 0};
    vertices[WORLD_GRID_VERTEX_COUNT - 1].Position = {-1, 1, 0};
    if (isAnalytic == true)
    {
        const math::Vector3 alongWorld = plane.HorizontalWorld * plane.ExtentWorld;
        const math::Vector3 acrossWorld = plane.VerticalWorld * plane.ExtentWorld;
        vertices[WORLD_GRID_VERTEX_COUNT].Position = plane.CenterWorld - alongWorld - acrossWorld;
        vertices[WORLD_GRID_VERTEX_COUNT + 1].Position = plane.CenterWorld + alongWorld - acrossWorld;
        vertices[WORLD_GRID_VERTEX_COUNT + 2].Position = plane.CenterWorld + alongWorld + acrossWorld;
        vertices[WORLD_GRID_VERTEX_COUNT + ANALYTIC_GRID_FOURTH_CORNER].Position =
            plane.CenterWorld - alongWorld + acrossWorld;
        inoutScratch.Instances[count] = PackWorldGridPlane(description.WorldToClip, plane);
        candidate->IsAnalytic = true;
    }
    const usize vertexBytes =
        (isAnalytic == true ? WORLD_GRID_ANALYTIC_VERTEX_COUNT : WORLD_GRID_VERTEX_COUNT) * sizeof(Vertex);
    constexpr StaticArray<uint32, WORLD_GRID_INDEX_COUNT> INDICES{0, 1, 2, 2, ANALYTIC_GRID_FOURTH_CORNER, 0};
    for (usize i = 0; i < count; ++i)
    {
        const WorldGridLine& line = inoutScratch.Lines[i];
        const math::Vector3 alongWorld = (line.EndWorld - line.StartWorld) * 0.5F;
        const math::Vector3 centerWorld = (line.StartWorld + line.EndWorld) * 0.5F;
        const math::Affine3 transformWorld{{alongWorld, line.HalfWidthWorld, {}}, centerWorld};
        const math::Matrix4 meshToClip = description.WorldToClip * math::ToMatrix4(transformWorld);
        Instance& instance = inoutScratch.Instances[i];
        instance = {};
        for (usize row = 0; row < WORLD_GRID_MATRIX_ROWS; ++row)
        {
            instance.Rows[row] = {meshToClip.At(row, 0),
                                  meshToClip.At(row, 1),
                                  meshToClip.At(row, 2),
                                  meshToClip.At(row, WORLD_GRID_MATRIX_ROWS - 1)};
        }
        instance.Color = line.Color;
    }
    Status status = rhi::CreateBuffer(device,
                                      {rhi::BufferRole::Vertex, vertexBytes},
                                      {reinterpret_cast<const uint8*>(vertices.GetData()), vertexBytes},
                                      candidate->Vertices);
    if (Accepted(status) == false)
    {
        return status;
    }
    bool isPending = status == Status::Pending;
    status = rhi::CreateBuffer(device,
                               {rhi::BufferRole::Index32, sizeof(INDICES)},
                               {reinterpret_cast<const uint8*>(INDICES.GetData()), sizeof(INDICES)},
                               candidate->Indices);
    if (Accepted(status) == false)
    {
        return status;
    }
    isPending = isPending == true || status == Status::Pending;
    const usize bytes = (count + (isAnalytic == true ? 1 : 0)) * sizeof(Instance);
    status = rhi::CreateBuffer(device,
                               {rhi::BufferRole::Vertex, bytes},
                               {reinterpret_cast<const uint8*>(inoutScratch.Instances.GetData()), bytes},
                               candidate->Instances);
    if (Accepted(status) == false)
    {
        return status;
    }
    candidate->Count = static_cast<uint32>(count);
    outBuffers = Move(candidate);
    return isPending == true || status == Status::Pending ? Status::Pending : Status::Ready;
}
static_assert(sizeof(math::Vector3) == 12 && sizeof(Vertex) == LUDUS_AUTHORED_VERTEX_BYTES && sizeof(Instance) == 192);
struct Rect final
{
    float64 Left = -1, Bottom = -1, Right = 1, Top = 1;
};
Rect ProjectBounds(const math::Aabb3& bounds, const math::Matrix4& matrix, bool reverse = false) noexcept
{
    Rect result{1e300, 1e300, -1e300, -1e300};
    for (usize corner = 0; corner < 8; ++corner)
    {
        const float64 point[4]{static_cast<float64>((corner & 1) != 0 ? bounds.Max.X : bounds.Min.X),
                               static_cast<float64>((corner & 2) != 0 ? bounds.Max.Y : bounds.Min.Y),
                               static_cast<float64>((corner & 4) != 0 ? bounds.Max.Z : bounds.Min.Z),
                               1};
        float64 clip[4]{};
        for (usize row = 0; row < 4; ++row)
        {
            for (usize column = 0; column < 4; ++column)
            {
                clip[row] += static_cast<float64>(matrix.At(row, column)) * point[column];
            }
        }
        // Near-plane crossings conservatively block ordering. Projection division is setup-only.
        if (clip[3] <= 1e-6 || (reverse ? clip[3] - clip[2] <= 0 : clip[2] <= 0))
        {
            return {};
        }
        const auto x = clip[0] / clip[3], y = clip[1] / clip[3];
        if (x < result.Left)
        {
            result.Left = x;
        }
        if (x > result.Right)
        {
            result.Right = x;
        }
        if (y < result.Bottom)
        {
            result.Bottom = y;
        }
        if (y > result.Top)
        {
            result.Top = y;
        }
    }
    return result;
}
bool Overlap(const Rect& left, const Rect& right) noexcept
{
    constexpr float64 slack = 1e-5;
    return left.Right + slack >= right.Left && right.Right + slack >= left.Left && left.Top + slack >= right.Bottom &&
           right.Top + slack >= left.Bottom;
}
struct Candidate final
{
    usize Item = 0, MeshSlot = 0, MaterialSlot = NO_MATERIAL;
    usize UniformSlot = NO_UNIFORM;
    bool Coarse = false;
    internal::TerrainRange Terrain;
    Rect Bounds;
    float64 BoundsDepth = 0;
    Instance Data;
};
struct MeshLess final
{
    bool operator()(const Candidate& left, const Candidate& right) const noexcept
    {
        if (left.MaterialSlot != right.MaterialSlot)
        {
            return left.MaterialSlot < right.MaterialSlot;
        }
        return left.UniformSlot != right.UniformSlot ? left.UniformSlot < right.UniformSlot
                                                     : left.MeshSlot < right.MeshSlot;
    }
};
/// Checks the three images of a layered terrain against the extents its dimensions declare. Ready admits them.
[[nodiscard]] Status ValidateTerrainMaps(rhi::DeviceHandle device, const LitMaterialDescription& description) noexcept
{
    const content::scene_format::TerrainLayerDimensions& dimensions = description.TerrainDimensions;
    if (content::scene_format::AreTerrainLayerDimensionsValid(dimensions) == false ||
        description.CliffRepeatMetres != 0 || rhi::IsNull(description.EmissionMap) == false ||
        description.Surface.Sampler.Filter != rhi::RasterFilter::Linear ||
        (description.Surface.UvTransform == math::Vector4{1, 1, 0, 0}) == false)
    {
        return Status::InvalidDescription;
    }
    struct TerrainMap final
    {
        rhi::TextureHandle Texture{};
        rhi::RasterFormat Format = rhi::RasterFormat::Rgba8Unorm;
        uint32 Width = 0;
        uint32 Height = 0;
    };
    const uint32 atlasHeight = content::scene_format::GetTerrainAtlasHeight(dimensions.LayerCount);
    const TerrainMap color{description.Surface.Texture,
                           rhi::RasterFormat::Rgba8Srgb,
                           LUDUS_TERRAIN_LAYER_ATLAS_WIDTH,
                           atlasHeight};
    const TerrainMap surface{description.SurfaceMap,
                             rhi::RasterFormat::Rgba8Unorm,
                             LUDUS_TERRAIN_LAYER_ATLAS_WIDTH,
                             atlasHeight};
    const TerrainMap control{description.TerrainControlMap,
                             rhi::RasterFormat::Rgba8Unorm,
                             content::scene_format::GetTerrainControlWidth(dimensions),
                             content::scene_format::GetTerrainControlHeight(dimensions)};
    constexpr usize TERRAIN_MAP_COUNT = 3;
    const StaticArray<TerrainMap, TERRAIN_MAP_COUNT> maps{{color, surface, control}};
    for (const TerrainMap& map : maps)
    {
        if (rhi::IsNull(map.Texture) == true)
        {
            return Status::InvalidDescription;
        }
        rhi::TextureDescription texture;
        Status status = rhi::GetTextureDescription(device, map.Texture, texture);
        if (status != Status::Ready)
        {
            return status;
        }
        if (texture.Format != map.Format || texture.Width != map.Width || texture.Height != map.Height ||
            texture.Attachment == true || texture.Dimension != rhi::TextureDimension::D2)
        {
            return Status::InvalidDescription;
        }
        status = rhi::GetStatus(device, map.Texture);
        if (status != Status::Ready)
        {
            return status == Status::Pending ? Status::NotReady : status;
        }
    }
    return Status::Ready;
}
/// Packs a layered terrain into words that only hair, eye, cliff, coat and skin materials use otherwise.
void PackTerrainLayers(const LitMaterialDescription& description, LitMaterialParameters& inoutParameters) noexcept
{
    const content::scene_format::TerrainLayerDimensions& dimensions = description.TerrainDimensions;
    const math::Vector3 originWorld = description.CliffOriginWorld;
    // Negative W tags the terrain payload; a cliff stores a positive inverse repeat there.
    inoutParameters.HairHighlights = {originWorld.X, originWorld.Y, originWorld.Z, -1};
    inoutParameters.HairStrand = {0,
                                  static_cast<float32>(dimensions.CellsX),
                                  static_cast<float32>(dimensions.CellsZ),
                                  static_cast<float32>(dimensions.CellsPerPatch)};
    // W stays zero: it selects a skin profile, and the coat trial reads XYZ only for clear-coated materials.
    inoutParameters.SkinScattering = {
        1 / static_cast<float32>(content::scene_format::GetTerrainControlWidth(dimensions)),
        1 / static_cast<float32>(content::scene_format::GetTerrainControlHeight(dimensions)),
        1 / static_cast<float32>(content::scene_format::GetTerrainAtlasHeight(dimensions.LayerCount)),
        0};
    inoutParameters.UvTransform = {static_cast<float32>(dimensions.MacroWidth),
                                   static_cast<float32>(dimensions.MacroHeight),
                                   0,
                                   0};
}
} // namespace
usize GetRigidVertexBytes() noexcept
{
    return sizeof(Vertex);
}

usize GetViewInstanceBytes() noexcept
{
    return sizeof(Instance);
}

struct Renderer::State final
{
    struct MeshRecord final : SlotIdentity
    {
        core::UniquePtr<internal::ReferenceMeshData> Reference;
        rhi::BufferHandle Vertices{}, Indices{};
        uint32 VertexCount = 0, IndexCount = 0, References = 0;
        /// Elements the buffers of a changing mesh hold; zero for a fixed mesh.
        uint32 VertexCapacity = 0;
        uint32 IndexCapacity = 0;
        /// Skinned meshes only: the influence buffer and one bind-mesh box per palette entry.
        rhi::BufferHandle Influences{};
        Array<math::Aabb3> SkinBounds;
        [[nodiscard]] bool IsSkinned() const noexcept
        {
            return SkinBounds.IsEmpty() == false;
        }
        bool HasNormals = false;
        Array<math::Aabb3> Blocks;
        internal::TerrainLevels Levels;
        math::Aabb3 Bounds;
    };
    struct Item final
    {
        SceneItem Input;
        usize MeshSlot = 0, MaterialSlot = NO_MATERIAL;
        usize UniformSlot = NO_UNIFORM;
        /// Fine and coarse poses of a skinned item, and the material resources bound with each one's palette.
        StaticArray<usize, ITEM_LEVEL_COUNT> SkinPoseSlots{NO_SKIN_POSE, NO_SKIN_POSE};
        StaticArray<rhi::BindingSetHandle, ITEM_LEVEL_COUNT> SkinBindings{};
        math::Aabb3 Bounds;
    };
    struct SnapshotRecord final : SlotIdentity
    {
        usize RootCount = 0;
        usize PartCount = 0;
        Array<Item> Items;
        Array<math::Aabb3> Groups;
        Array<bool> HasGroup;
        uint32 ReceiverCount = 0;
        /// Produce a transient ordered index stream in the sort workspace. No packet consumes a partial prefix.
        [[nodiscard]] Status PrepareCandidates(const ViewDescription& description,
                                               const math::Frustum& frustum,
                                               BorrowedView<Candidate> outScratch,
                                               CameraPreparationReport& inoutReport) const noexcept;
        usize Count = 0;
        uint32 References = 0;
    };
    struct Packet final
    {
        usize MeshSlot = 0, First = 0;
        uint32 Count = 0;
        Layer Pass = Layer::Opaque;
        usize MaterialSlot = NO_MATERIAL;
        usize UniformSlot = NO_UNIFORM;
        internal::TerrainRange Terrain;
        /// A skinned packet draws one item with these bindings instead of its material's.
        usize SkinPoseSlot = NO_SKIN_POSE;
        rhi::BindingSetHandle SkinBindings{};
        /// True when the packet uses a foliage-wind shader and owns FoliageWindBindings.
        bool HasFoliageWind = false;
        rhi::BindingSetHandle FoliageWindBindings{};
    };
    struct ViewRecord final : SlotIdentity
    {
        rhi::BufferHandle Instances{};
        core::UniquePtr<WorldGridBuffers> Grid;
        rhi::UploadTicket Upload{};
        bool UploadOwned = false;
        rhi::CommandBatch Retry{};
        bool HasRetry = false;
        usize SnapshotSlot = 0, Visible = 0, DrawCount = 0;
        DepthConvention Depth = DepthConvention::Conventional;
        bool ShouldRenderWater = false;
        bool ShouldRenderGlass = false;
        Array<internal::FoliageChoice> Choices;
        Array<Packet> Packets;
        rhi::BufferHandle FoliageWindBuffer{};
        bool HasFoliageWindBuffer = false;
        Array<rhi::BindingSetHandle> FoliageWindBindingSets;
        internal::VisibleRanges VisibleBlocks;
        usize RangePacket = 0;
        /// DrawMotionView's instances cover packets below MotionCount.
        rhi::BufferHandle MotionInstances{};
        usize MotionCount = 0;
        bool HasMotion = false;
    };
    struct PresentationRecord final : SlotIdentity
    {
        rhi::BufferHandle Vertices{};
        rhi::TextureViewHandle Texture{};
        rhi::BindingSetHandle Bindings{};
        ViewMapping Mapping;
        uint32 Phase = 0;
        Status Setup = Status::Pending;
        bool Lighting = false, Encode = false;
        bool IsSdr = false;
        rhi::RasterTarget SdrTarget = rhi::RasterTarget::Surface;
        rhi::BufferHandle OutputParameters[2]{};
        rhi::BindingSetHandle OutputBindings[2]{};
    };
    struct ProgramRecord final : SlotIdentity
    {
        rhi::RasterShaderHandle Vertex{};
        rhi::RasterShaderHandle Fragment{};
        rhi::RasterShaderHandle ShadowFragment{};
        rhi::RasterShaderHandle DepthFragment{};
        rhi::RasterShaderHandle GBufferFragment{};
        /// GBufferFragment without the alpha-coverage discard, for opaque materials; null in older packages.
        rhi::RasterShaderHandle OpaqueGBufferFragment{};
        /// Conventional and reverse-Z depth pipelines of each G-buffer fragment.
        static constexpr usize GBUFFER_PIPELINE_COUNT = 2;
        StaticArray<rhi::RasterPipelineHandle, GBUFFER_PIPELINE_COUNT> GBufferPipelines{};
        StaticArray<rhi::RasterPipelineHandle, GBUFFER_PIPELINE_COUNT> OpaqueGBufferPipelines{};
        bool HasGBuffer = false;
        bool HasOpaqueGBuffer = false;
        rhi::BindingLayoutHandle Layout{};
        rhi::TextureHandle White{};
        rhi::RasterPipelineHandle ShadowPipeline{};
        /// Conventional (Less) and reverse-Z (Greater) depth prepass pipelines, indexed like GBufferPipelines.
        static constexpr usize DEPTH_PIPELINE_COUNT = 2;
        StaticArray<rhi::RasterPipelineHandle, DEPTH_PIPELINE_COUNT> DepthPipelines{};
        /// Shadow coverage with color writes disabled, using the color pass vertex and material bindings.
        StaticArray<rhi::RasterPipelineHandle, DEPTH_PIPELINE_COUNT> MaskedDepthPipelines{};
        bool Lit = false;
        bool Hdr = false;
        bool Clustered = false;
        bool HasSurfaceMapProfile = false;
        bool HasAuthoredProfile = false;
        bool IsBakeBindingOmitted = false;
        /// The vertex stage reads influences and a palette, which each snapshot item binds.
        bool IsSkinned = false;
        /// The vertex stage reads per-instance foliage wind records at LUDUS_FOLIAGE_WIND_BINDING.
        bool IsFoliageWind = false;
        uint32 VariantCount = 6;
        static constexpr usize REQUEST_CAPACITY =
            PROGRAM_VARIANT_COUNT + 1 + 2 * DEPTH_PIPELINE_COUNT + 2 * GBUFFER_PIPELINE_COUNT;
        StaticArray<rhi::PipelineRequest, REQUEST_CAPACITY> Requests{};
        bool HasDepthPrepass = false;
        /// Colour variants and the depth prepass; shadow and G-buffer pipelines always fill.
        rhi::RasterFillMode FillMode = rhi::RasterFillMode::Solid;
        rhi::RasterPipelineHandle Pipelines[6]{};
        uint32 References = 0;
        uint32 Phase = 0;
        Status Setup = Status::Pending;
    };
    struct MaterialRecord final : SlotIdentity
    {
        core::UniquePtr<internal::ReferenceSurfaceData> Reference;
        rhi::BufferHandle Parameters{};
        rhi::SamplerHandle Sampler{};
        rhi::TextureViewHandle Texture{};
        rhi::BindingSetHandle Bindings{};
        usize ProgramSlot = 0;
        uint32 References = 0;
        MaterialAlpha Alpha = MaterialAlpha::Opaque;
        bool BindingCreated = false;
        Status Setup = Status::Pending;
        bool Lit = false;
        bool HasBake = false;
        bool HasProbeVolume = false;
        bool Clustered = false;
        /// One-based skin profile slot of a Skin material with a nonzero scattering distance, which the clustered
        /// deferred profile spreads; zero for every other material.
        uint32 SkinProfile = 0;
        float32 ClearGlassIndex = 0;
        bool IsThinGlass = false;
        bool IsRasterWater = false;

        [[nodiscard]] bool ShouldDrawTransmission(const ViewRecord& view) const noexcept
        {
            return IsRasterWater == true ? view.ShouldRenderWater
                                         : view.ShouldRenderGlass == true && ClearGlassIndex > 0;
        }
        math::Vector3 GlassReflectionRadiance{};
        bool ClusterViewCreated = false;
        rhi::TextureHandle ClusterTexture{};
        rhi::TextureViewHandle ClusterView{};
        usize ParameterSize = 48;
        usize ShadowSlot = NO_SHADOW;
        rhi::TextureViewHandle BakeTexture{};
        rhi::TextureViewHandle ShadowTexture{};
        rhi::TextureViewHandle SurfaceTexture{};
        internal::EnvironmentData* EnvironmentOrNull = nullptr;
        rhi::TextureViewHandle EnvironmentTexture{};
        rhi::TextureViewHandle EmissionTexture{};
        rhi::SamplerHandle ShadowSampler{};
        BakedLighting Bake;
    };
    struct ShadowRecord final : SlotIdentity
    {
        rhi::TextureHandle Texture{};
        StaticArray<PreparedView, SHADOW_REGION_CAPACITY> Views{};
        StaticArray<ShadowRegion, SHADOW_REGION_CAPACITY> Regions{};
        usize Count = 0, SnapshotSlot = 0;
        uint32 Width = 0, Height = 0, References = 0;
        bool Rendered = false, Failed = false;
        usize LastReceiverSlot = 0;
        uint64 LastReceiverGeneration = 0;
        bool HasMatchingCasters = false;
    };
    Array<ShadowRecord> Shadows;
    Status LightingSetup = Status::NotReady;
    uint32 LightingPhase = 0;
    bool Hdr = false;
    rhi::RasterShaderHandle OutputVertex{}, OutputFragment{}, FlatShadowFragment{};
    rhi::BindingLayoutHandle OutputLayout{};
    rhi::RasterPipelineHandle OutputPipelines[2]{}, HdrFlat[3]{}, FlatShadow{};
    Array<ProgramRecord> Programs;
    Array<MaterialRecord> Materials;
    /// One distinct skin scattering distance, shared by the live materials that reference it.
    struct SkinProfileRecord final
    {
        math::Vector3 Distance{};
        uint32 References = 0;
    };
    StaticArray<SkinProfileRecord, DEFERRED_MAX_SKIN_PROFILES> SkinProfiles{};
    Array<PresentationRecord> Presentations;
    internal::SdrCompositor SdrPresentation;
    rhi::RasterShaderHandle CompositeVertex{}, CompositeFragment{};
    rhi::BindingLayoutHandle CompositeLayout{};
    rhi::SamplerHandle CompositeSampler{};
    rhi::BufferHandle CompositeIndices{};
    rhi::RasterPipelineHandle SurfaceReverse{}, TargetOpaque{}, TargetReverse{}, TargetOverlay{}, Composite{};
    rhi::RasterTarget ViewOffscreenTarget = rhi::RasterTarget::Rgba8Unorm;
    Status ViewsSetup = Status::NotReady;
    uint32 ViewsPhase = 0;
    uint64 Owner = 0;
    rhi::DeviceHandle Device;
    rhi::RasterShaderHandle Vertex{}, Fragment{};
    rhi::BindingLayoutHandle Layout{};
    rhi::BindingSetHandle Bindings{};
    /// Bound flat program layout (empty when unbound), its zero-filled defaults and per-draw sets.
    internal::FlatUniformLayout FlatUniforms;
    bool HasVisibilityInputs = false;
    bool IsTransparent = false;
    rhi::BufferHandle DefaultUniforms{};
    internal::UniformSetTable UniformSets;
    internal::SkinPoseTable SkinPoses;
    [[nodiscard]] LUDUS_INLINE rhi::BufferHandle GetDrawVertices(const MeshRecord& mesh, usize pose) const noexcept
    {
        return SkinPoses.HasCompute() == true && pose != NO_SKIN_POSE ? SkinPoses.GetVertices(pose) : mesh.Vertices;
    }
    internal::MotionPass Motion;
    Array<internal::MotionInstance> MotionInstances;
    rhi::RasterPipelineHandle Opaque{}, Overlay{};
    uint32 Phase = 0;
    Status Setup = Status::Pending;
    Array<MeshRecord> MeshRecords;
    Array<SnapshotRecord> SnapshotRecords;
    Array<ViewRecord> ViewRecords;
    // Reserved once: PrepareView must fit the browser's default 64 KiB stack.
    struct RootIndex final
    {
        uint32 ItemIndex;
        uint32 Placement;
        bool IsCoarse;
    };
    Array<RootIndex> Order;
    Array<Candidate> Candidates, Scratch;
    Array<Instance> Instances;
    Array<math::FrustumRelation> GroupRelations;
    core::UniquePtr<WorldGridScratch> GridScratch;
    core::UniquePtr<RainScratch> RainRibbons;
    StaticArray<rhi::RasterPipelineHandle, WORLD_GRID_PIPELINE_COUNT> GridPipelines{};
    StaticArray<bool, WORLD_GRID_PIPELINE_COUNT> HasGridPipelines{};
    rhi::RasterShaderHandle AnalyticGridVertex{};
    rhi::RasterShaderHandle AnalyticGridFragment{};
    bool HasAnalyticGrid = false;
    StaticArray<rhi::RasterPipelineHandle, WORLD_GRID_PIPELINE_COUNT> AnalyticGridPipelines{};
    StaticArray<bool, WORLD_GRID_PIPELINE_COUNT> HasAnalyticGridPipelines{};
    Status PrepareGridPipelines() noexcept;
    Status PrepareAnalyticGridPipelines() noexcept;
    [[nodiscard]] Status GetAnalyticGridShaderStatus() const noexcept;
    Limits Capacities;
    usize HostBytes = 0;
    Status ReserveStorage(const Limits&) noexcept;
    /// Every resource a material binds, in the order its program's layout declares them.
    usize DescribeMaterialBindings(
        const MaterialRecord& material,
        StaticArray<rhi::RasterBindingResource, rhi::RASTER_BINDING_COUNT>& outResources) const noexcept;
    /// Validate an item's skinning against its meshes and material, and replace its bounds with the posed ones.
    Status AdmitSkinnedItem(const SceneItem& item, Item& inoutItem) noexcept;
    /// Bind each skinned level's influences and palette beside the item's material resources.
    Status CreateSkinBindings(Item& inoutItem) noexcept;
    void DestroySkinBindings(Item& inoutItem) const noexcept;
    Status PrepareMotionInstances(const SnapshotRecord& snapshot,
                                  const ViewDescription& description,
                                  usize opaqueCount,
                                  ViewRecord& inoutView) noexcept;
    Status MakeInstance(Snapshot handle,
                        const Item& item,
                        const math::Affine3& transform,
                        const ViewDescription& description,
                        math::Vector3 cameraForward,
                        float32 debugDepthOffset,
                        Instance& outInstance) noexcept;
    Status AppendFoliage(Snapshot handle,
                         const SnapshotRecord& snapshot,
                         const ViewDescription& description,
                         const math::Frustum& frustum,
                         float32 debugDepthOffset,
                         math::Vector3 cameraForward,
                         usize opaqueCount,
                         ViewRecord& inoutView,
                         ViewReport& inoutReport) noexcept;
    core::UniquePtr<LightClusters> ClusterScratch;
    core::UniquePtr<LitMaterialScratch> LitScratch;
    core::UniquePtr<ShadowRegionScratch> ShadowScratch;
    core::UniquePtr<internal::ReferenceState> Reference;
    core::UniquePtr<internal::GpuPreviewState> GpuPreview;
    void DropGpuPreview(usize) noexcept;
    void RetireGpuPreviews() noexcept;
    void ClearGpuPreview() noexcept;
    Status PrepareReferenceMesh(const MeshDescription&,
                                const internal::Vertex*,
                                core::UniquePtr<internal::ReferenceMeshData>&) noexcept;
    Status PrepareReferenceSurface(const MaterialDescription&,
                                   const LitMaterialDescription*,
                                   core::UniquePtr<internal::ReferenceSurfaceData>&) noexcept;
    Status BuildReferenceJob(usize,
                             const ReferenceCaptureDescription&,
                             core::UniquePtr<internal::ReferenceJob>&,
                             bool gpuSetup = false) noexcept;
    usize RemainingReferenceRayBytes(Status&) noexcept;
    void DropReferenceCapture(usize) noexcept;
    void ClearReference() noexcept;
    ~State()
    {
        ClearGpuPreview();
        ClearReference();
        for (rhi::RasterPipelineHandle pipeline : GridPipelines)
        {
            static_cast<void>(rhi::Destroy(Device, pipeline));
        }
        for (rhi::RasterPipelineHandle pipeline : AnalyticGridPipelines)
        {
            static_cast<void>(rhi::Destroy(Device, pipeline));
        }
        static_cast<void>(rhi::Destroy(Device, AnalyticGridFragment));
        static_cast<void>(rhi::Destroy(Device, AnalyticGridVertex));
        for (usize i = 0; i < ViewRecords.GetSize(); ++i)
        {
            if (ViewRecords[i].Used)
            {
                DropView(i);
            }
        }
        for (usize i = 0; i < SnapshotRecords.GetSize(); ++i)
        {
            auto& scene = SnapshotRecords[i];
            if (scene.Used)
            {
                scene.Owned = false;
                DropSnapshot(i);
            }
        }
        for (auto& mesh : MeshRecords)
        {
            if (mesh.Used)
            {
                static_cast<void>(rhi::Destroy(Device, mesh.Vertices));
                static_cast<void>(rhi::Destroy(Device, mesh.Indices));
                static_cast<void>(rhi::Destroy(Device, mesh.Influences));
            }
        }
        for (usize i = 0; i < Materials.GetSize(); ++i)
        {
            if (Materials[i].Used)
            {
                Materials[i].Owned = false;
                DropMaterial(i);
            }
        }
        for (usize i = 0; i < Programs.GetSize(); ++i)
        {
            if (Programs[i].Used)
            {
                Programs[i].Owned = false;
                DropProgram(i);
            }
        }
        for (usize i = 0; i < Shadows.GetSize(); ++i)
        {
            if (Shadows[i].Used)
            {
                Shadows[i].Owned = false;
                DropShadow(i);
            }
        }
        for (auto pipeline : OutputPipelines)
        {
            static_cast<void>(rhi::Destroy(Device, pipeline));
        }
        for (auto pipeline : HdrFlat)
        {
            static_cast<void>(rhi::Destroy(Device, pipeline));
        }
        static_cast<void>(rhi::Destroy(Device, FlatShadow));
        static_cast<void>(rhi::Destroy(Device, OutputLayout));
        static_cast<void>(rhi::Destroy(Device, OutputVertex));
        static_cast<void>(rhi::Destroy(Device, OutputFragment));
        static_cast<void>(rhi::Destroy(Device, FlatShadowFragment));
        for (auto& presentation : Presentations)
        {
            if (presentation.Used)
            {
                DropPresentation(presentation);
            }
        }
        SdrPresentation.Reset(Device);
        const rhi::RasterPipelineHandle extra[]{SurfaceReverse, TargetOpaque, TargetReverse, TargetOverlay, Composite};
        for (auto pipeline : extra)
        {
            static_cast<void>(rhi::Destroy(Device, pipeline));
        }
        static_cast<void>(rhi::Destroy(Device, CompositeIndices));
        static_cast<void>(rhi::Destroy(Device, CompositeSampler));
        static_cast<void>(rhi::Destroy(Device, CompositeLayout));
        static_cast<void>(rhi::Destroy(Device, CompositeFragment));
        static_cast<void>(rhi::Destroy(Device, CompositeVertex));
        static_cast<void>(rhi::Destroy(Device, Overlay));
        static_cast<void>(rhi::Destroy(Device, Opaque));
        UniformSets.Clear(Device);
        Motion.Clear(Device);
        SkinPoses.Clear(Device);
        static_cast<void>(rhi::Destroy(Device, DefaultUniforms));
        static_cast<void>(rhi::Destroy(Device, Bindings));
        static_cast<void>(rhi::Destroy(Device, Layout));
        static_cast<void>(rhi::Destroy(Device, Fragment));
        static_cast<void>(rhi::Destroy(Device, Vertex));
    }
    void DropProgram(usize index) noexcept
    {
        auto& p = Programs[index];
        if (p.Owned == false && p.References == 0)
        {
            for (auto& request : p.Requests)
            {
                static_cast<void>(rhi::Release(Device, request));
            }
            static_cast<void>(rhi::Destroy(Device, p.ShadowFragment));
            static_cast<void>(rhi::Destroy(Device, p.DepthFragment));
            static_cast<void>(rhi::Destroy(Device, p.GBufferFragment));
            static_cast<void>(rhi::Destroy(Device, p.OpaqueGBufferFragment));
            static_cast<void>(rhi::Destroy(Device, p.White));
            static_cast<void>(rhi::Destroy(Device, p.Layout));
            static_cast<void>(rhi::Destroy(Device, p.Fragment));
            static_cast<void>(rhi::Destroy(Device, p.Vertex));
            const auto generation = p.Generation + 1;
            p = {};
            p.Generation = generation;
        }
    }
    void DropMaterial(usize index) noexcept
    {
        auto& m = Materials[index];
        if (m.Owned == false && m.References == 0)
        {
            static_cast<void>(rhi::Destroy(Device, m.Bindings));
            static_cast<void>(rhi::Destroy(Device, m.Texture));
            static_cast<void>(rhi::Destroy(Device, m.Sampler));
            static_cast<void>(rhi::Destroy(Device, m.Parameters));
            static_cast<void>(rhi::Destroy(Device, m.BakeTexture));
            static_cast<void>(rhi::Destroy(Device, m.SurfaceTexture));
            static_cast<void>(rhi::Destroy(Device, m.EnvironmentTexture));
            internal::ReleaseEnvironment(m.EnvironmentOrNull);
            static_cast<void>(rhi::Destroy(Device, m.EmissionTexture));
            static_cast<void>(rhi::Destroy(Device, m.ShadowTexture));
            static_cast<void>(rhi::Destroy(Device, m.ShadowSampler));
            static_cast<void>(rhi::Destroy(Device, m.ClusterView));
            static_cast<void>(rhi::Destroy(Device, m.ClusterTexture));
            if (m.ShadowSlot != NO_SHADOW)
            {
                --Shadows[m.ShadowSlot].References;
                DropShadow(m.ShadowSlot);
            }
            --Programs[m.ProgramSlot].References;
            DropProgram(m.ProgramSlot);
            if (m.SkinProfile != 0)
            {
                --SkinProfiles[m.SkinProfile - 1].References;
            }
            if (m.Reference && Reference)
            {
                Reference->CpuBytes -= sizeof(internal::ReferenceSurfaceData);
            }
            m.Reference.Reset();
            const auto generation = m.Generation + 1;
            m = {};
            m.Generation = generation;
        }
    }
    /// One-based slot of the skin profile for a Skin scattering's distance: the live profile with that distance, else
    /// the first free one. Zero when the scattering has no distance, and when all DEFERRED_MAX_SKIN_PROFILES are taken.
    [[nodiscard]] uint32 FindSkinProfile(const content::scene_format::MaterialScattering& scattering) const noexcept
    {
        const math::Vector3 distance{scattering.K[0], scattering.K[1], scattering.K[2]};
        if (scattering.Model != content::scene_format::MaterialModel::Skin || distance == math::Vector3{})
        {
            return 0;
        }
        uint32 free = 0;
        for (usize slot = 0; slot < SkinProfiles.GetSize(); ++slot)
        {
            if (SkinProfiles[slot].References != 0 && SkinProfiles[slot].Distance == distance)
            {
                return static_cast<uint32>(slot) + 1;
            }
            if (free == 0 && SkinProfiles[slot].References == 0)
            {
                free = static_cast<uint32>(slot) + 1;
            }
        }
        return free;
    }
    void DropShadow(usize index) noexcept
    {
        auto& shadow = Shadows[index];
        if (shadow.Owned == false && shadow.References == 0)
        {
            for (usize i = 0; i < shadow.Count; ++i)
            {
                if (Resolve(ViewRecords, Owner, shadow.Views[i]) != nullptr)
                {
                    DropView(Access::Slot(shadow.Views[i]));
                }
            }
            static_cast<void>(rhi::Destroy(Device, shadow.Texture));
            --SnapshotRecords[shadow.SnapshotSlot].References;
            DropSnapshot(shadow.SnapshotSlot);
            const auto generation = shadow.Generation + 1;
            shadow = {};
            shadow.Generation = generation;
        }
    }
    [[nodiscard]] bool SameCasters(const SnapshotRecord& a, usize right) const noexcept
    {
        LUDUS_PROFILE_SCOPE(RendererCompareShadowCasters);
        const auto& b = SnapshotRecords[right];
        usize ca = 0, cb = 0;
        for (usize i = 0; i < a.Count; ++i)
        {
            ca += a.Items[i].Input.Pass == Layer::Opaque ? 1U : 0U;
        }
        for (usize i = 0; i < b.Count; ++i)
        {
            cb += b.Items[i].Input.Pass == Layer::Opaque ? 1U : 0U;
        }
        if (ca != cb)
        {
            return false;
        }
        for (usize i = 0; i < a.Count; ++i)
        {
            const auto& x = a.Items[i];
            if (x.Input.Pass != Layer::Opaque)
            {
                continue;
            }
            bool found = false;
            for (usize j = 0; j < b.Count; ++j)
            {
                const auto& y = b.Items[j];
                if (y.Input.Pass != Layer::Opaque || x.Input.SourceId != y.Input.SourceId)
                {
                    continue;
                }
                if (x.MeshSlot != y.MeshSlot || x.Input.Transform != y.Input.Transform ||
                    x.SkinPoseSlots[0] != y.SkinPoseSlots[0] ||
                    x.Input.FoliageOrNull.Get() != y.Input.FoliageOrNull.Get())
                {
                    return false;
                }
                const auto ax = x.MaterialSlot == NO_MATERIAL ? MaterialAlpha::Opaque : Materials[x.MaterialSlot].Alpha;
                const auto ay = y.MaterialSlot == NO_MATERIAL ? MaterialAlpha::Opaque : Materials[y.MaterialSlot].Alpha;
                if (ax != ay || (ax == MaterialAlpha::Masked && x.MaterialSlot != y.MaterialSlot))
                {
                    return false;
                }
                found = true;
                break;
            }
            if (found == false)
            {
                return false;
            }
        }
        return true;
    }
    // Thanks to Tobias Persson, "Simple Parallel Rendering" (Our Machinery), for the idea of
    // avoiding repeated object visits. Here the shared work is an exact caster-set comparison.
    // https://ruby0x1.github.io/machinery_blog_archive/post/simple-parallel-rendering/index.html#a-cleaner-approach
    [[nodiscard]] bool HasMatchingShadowCasters(usize shadowSlot, Snapshot receivers) noexcept
    {
        ShadowRecord& atlas = Shadows[shadowSlot];
        const usize receiverSlot = Access::Slot(receivers);
        const uint64 receiverGeneration = Access::Generation(receivers);
        if (atlas.LastReceiverSlot != receiverSlot || atlas.LastReceiverGeneration != receiverGeneration)
        {
            atlas.HasMatchingCasters = SameCasters(SnapshotRecords[atlas.SnapshotSlot], receiverSlot);
            atlas.LastReceiverSlot = receiverSlot;
            atlas.LastReceiverGeneration = receiverGeneration;
        }
        return atlas.HasMatchingCasters;
    }
    void DropPresentation(PresentationRecord& presentation) noexcept
    {
        for (auto& set : presentation.OutputBindings)
        {
            static_cast<void>(rhi::Destroy(Device, set));
        }
        for (auto& buffer : presentation.OutputParameters)
        {
            static_cast<void>(rhi::Destroy(Device, buffer));
        }
        static_cast<void>(rhi::Destroy(Device, presentation.Bindings));
        static_cast<void>(rhi::Destroy(Device, presentation.Texture));
        static_cast<void>(rhi::Destroy(Device, presentation.Vertices));
        Retire(presentation);
    }
    void DropMesh(usize index) noexcept
    {
        auto& mesh = MeshRecords[index];
        if (mesh.Owned == false && mesh.References == 0)
        {
            static_cast<void>(rhi::Destroy(Device, mesh.Vertices));
            static_cast<void>(rhi::Destroy(Device, mesh.Indices));
            static_cast<void>(rhi::Destroy(Device, mesh.Influences));
            mesh.Influences = {};
            HostBytes -= mesh.SkinBounds.GetCapacity() * sizeof(math::Aabb3);
            mesh.SkinBounds = {};
            if (mesh.Reference && Reference)
            {
                Reference->CpuBytes -= mesh.Reference->CpuBytes;
            }
            mesh.Reference.Reset();
            HostBytes -= mesh.Blocks.GetCapacity() * sizeof(math::Aabb3);
            mesh.Blocks = {};
            Retire(mesh);
        }
    }
    void DropSnapshot(usize index) noexcept
    {
        auto& scene = SnapshotRecords[index];
        if (scene.Owned == false && scene.References == 0)
        {
            for (usize i = 0; i < scene.Count; ++i)
            {
                scene.Items[i].Input.FoliageOrNull = nullptr;
                const auto coarse = scene.Items[i].Input.LodGeometry;
                if (Access::Owner(coarse) != 0)
                {
                    --MeshRecords[Access::Slot(coarse)].References;
                    DropMesh(Access::Slot(coarse));
                }
                const auto mesh = scene.Items[i].MeshSlot;
                --MeshRecords[mesh].References;
                DropMesh(mesh);
                const auto material = scene.Items[i].MaterialSlot;
                if (material != NO_MATERIAL)
                {
                    --Materials[material].References;
                    DropMaterial(material);
                }
                if (scene.Items[i].UniformSlot != NO_UNIFORM)
                {
                    UniformSets.Unretain(Device, scene.Items[i].UniformSlot);
                }
                DestroySkinBindings(scene.Items[i]);
                for (usize& pose : scene.Items[i].SkinPoseSlots)
                {
                    if (pose != NO_SKIN_POSE)
                    {
                        SkinPoses.Unretain(Device, pose);
                        pose = NO_SKIN_POSE;
                    }
                }
            }
            Retire(scene);
        }
    }
    void DropView(usize index) noexcept
    {
        auto& view = ViewRecords[index];
        if (view.HasRetry)
        {
            static_cast<void>(rhi::DiscardCommands(Device, view.Retry));
        }
        if (view.UploadOwned)
        {
            static_cast<void>(rhi::Release(Device, view.Upload));
            view.UploadOwned = false;
        }
        if (view.Visible != 0)
        {
            static_cast<void>(rhi::Destroy(Device, view.Instances));
        }
        static_cast<void>(rhi::Destroy(Device, view.MotionInstances));
        view.MotionInstances = {};
        view.HasMotion = false;
        for (rhi::BindingSetHandle& windBinding : view.FoliageWindBindingSets)
        {
            static_cast<void>(rhi::Destroy(Device, windBinding));
        }
        static_cast<void>(view.FoliageWindBindingSets.TryResize(0));
        if (view.HasFoliageWindBuffer == true)
        {
            static_cast<void>(rhi::Destroy(Device, view.FoliageWindBuffer));
            view.FoliageWindBuffer = {};
            view.HasFoliageWindBuffer = false;
        }
        if (view.Grid.Get() != nullptr)
        {
            HostBytes -= sizeof(WorldGridBuffers);
            view.Grid.Reset();
        }
        auto& scene = SnapshotRecords[view.SnapshotSlot];
        --scene.References;
        DropSnapshot(view.SnapshotSlot);
        view.HasRetry = false;
        Retire(view);
    }
};
Status Renderer::State::SnapshotRecord::PrepareCandidates(const ViewDescription& description,
                                                          const math::Frustum& frustum,
                                                          BorrowedView<Candidate> outScratch,
                                                          CameraPreparationReport& inoutReport) const noexcept
{
    LUDUS_PROFILE_SCOPE(RendererPrepareCameraCandidates);
    inoutReport.Capacity =
        static_cast<uint32>(math::Min<usize>(description.Preparation.Capacity, outScratch.GetSize()));
    constexpr usize CAPACITY = content::render_graph_format::CameraPreparationPlan::BATCH_CAPACITY;
    StaticArray<CameraGeometry, CAPACITY> receivers{};
    StaticArray<usize, CAPACITY> indices{};
    usize cursor = 0;
    while (cursor < Count)
    {
        usize live = 0;
        while (cursor < Count && live < CAPACITY)
        {
            const usize index = cursor++;
            const Item& item = Items[index];
            if (item.Input.Pass == Layer::Opaque && item.Input.FoliageOrNull.Get() == nullptr)
            {
                indices[live] = index;
                receivers[live++] = {item.Input.SourceId, item.Bounds};
            }
        }
        StaticArray<bool, CAPACITY> retained{};
        if (live > 0 && description.SelectCameraGeometryOrNull != nullptr)
        {
            description.SelectCameraGeometryOrNull({receivers.GetData(), live},
                                                   frustum,
                                                   description.CullMargin,
                                                   {retained.GetData(), live});
        }
        for (usize index = 0; index < live; ++index)
        {
            // Qualify even a program's rejections. An unsafe proposal cannot silently remove a receiver.
            const CameraGeometry& geometry = receivers[index];
            math::FrustumRelation relation;
            ++inoutReport.BoundsTests;
            if (math::TryClassifyAabb(frustum, geometry.BoundsWorld, description.CullMargin, relation) !=
                math::MathStatus::Success)
            {
                return Status::InvalidDescription;
            }
            if (relation == math::FrustumRelation::Outside)
            {
                continue;
            }
            const bool isMissed = description.SelectCameraGeometryOrNull != nullptr && retained[index] == false;
            if (isMissed == true || inoutReport.Retained == inoutReport.Capacity)
            {
                if (isMissed == true)
                {
                    inoutReport.FirstFalseNegative = geometry;
                }
                else
                {
                    inoutReport.HasOverflow = true;
                }
                inoutReport.Retained = 0;
                return Status::Ready;
            }
            outScratch[inoutReport.Retained++].Item = indices[index];
        }
    }
    return Status::Ready;
}
Status Renderer::State::ReserveStorage(const Limits& limits) noexcept
{
    usize bytes = sizeof(State);
    const usize groups =
        usize(limits.Objects) / CULL_GROUP_ITEM_COUNT + (limits.Objects % CULL_GROUP_ITEM_COUNT != 0 ? 1U : 0U);
    const auto charge = [&bytes](usize count, usize width) noexcept {
        usize requested = 0;
        return TryMultiply(count, width, requested) && TryAdd(bytes, requested, bytes);
    };
    usize snapshotItems = 0, snapshotGroups = 0, viewPackets = 0;
    if (TryMultiply(usize(limits.Snapshots), usize(limits.Objects), snapshotItems) == false ||
        TryMultiply(usize(limits.Snapshots), groups, snapshotGroups) == false ||
        TryMultiply(usize(limits.Views), usize(limits.Objects), viewPackets) == false ||
        charge(limits.Meshes, sizeof(MeshRecord)) == false ||
        charge(limits.Snapshots, sizeof(SnapshotRecord)) == false ||
        charge(limits.Views, sizeof(ViewRecord)) == false ||
        charge(limits.Materials, sizeof(MaterialRecord)) == false ||
        charge(limits.MaterialPrograms, sizeof(ProgramRecord)) == false ||
        charge(limits.ShadowAtlases, sizeof(ShadowRecord)) == false ||
        charge(limits.Presentations, sizeof(PresentationRecord)) == false ||
        charge(snapshotItems, sizeof(Item)) == false ||
        charge(snapshotGroups, sizeof(math::Aabb3) + sizeof(bool)) == false ||
        charge(viewPackets, sizeof(Packet)) == false ||
        charge(limits.Objects, 2 * sizeof(Candidate) + sizeof(Instance)) == false ||
        charge(groups, sizeof(math::FrustumRelation)) == false ||
        TryAdd(bytes, internal::UniformSetTable::GetHostBytes(limits.UniformSets, FlatUniforms.BufferBytes), bytes) ==
            false ||
        TryAdd(bytes, internal::SkinPoseTable::GetHostBytes(limits.SkinPoses), bytes) == false ||
        bytes > limits.HostBytes)
    {
        return Status::CapacityExceeded;
    }
    // Exact reservations avoid geometric slack and growth overlap; addresses stay
    // stable for the renderer lifetime. PrepareView reuses these CPU workspaces.
    const auto reserve = []<typename T>(Array<T>& values, usize count) noexcept {
        return values.TryEnsureCapacity(count) && values.TryResize(count);
    };
    if (reserve(MeshRecords, limits.Meshes) == false || reserve(SnapshotRecords, limits.Snapshots) == false ||
        reserve(ViewRecords, limits.Views) == false || reserve(Materials, limits.Materials) == false ||
        reserve(Programs, limits.MaterialPrograms) == false || reserve(Shadows, limits.ShadowAtlases) == false ||
        reserve(Presentations, limits.Presentations) == false || reserve(Candidates, limits.Objects) == false ||
        reserve(Scratch, limits.Objects) == false || reserve(Instances, limits.Objects) == false ||
        reserve(GroupRelations, groups) == false ||
        UniformSets.Reserve(limits.UniformSets, FlatUniforms.BufferBytes) == false ||
        SkinPoses.Reserve(limits.SkinPoses) == false)
    {
        return Status::OutOfMemory;
    }
    for (auto& snapshot : SnapshotRecords)
    {
        if (reserve(snapshot.Items, limits.Objects) == false || reserve(snapshot.Groups, groups) == false ||
            reserve(snapshot.HasGroup, groups) == false)
        {
            return Status::OutOfMemory;
        }
    }
    for (auto& view : ViewRecords)
    {
        if (reserve(view.Packets, limits.Objects) == false)
        {
            return Status::OutOfMemory;
        }
    }
    Capacities = limits;
    HostBytes = bytes;
    return Status::Ready;
}
Renderer::Renderer() noexcept = default;
Renderer::~Renderer() = default;
Limits Renderer::GetLimits() noexcept
{
    return {};
}
Limits Renderer::GetConfiguredLimits() const noexcept
{
    return mState ? mState->Capacities : Limits{};
}
usize Renderer::GetHostBytes() const noexcept
{
    return mState ? mState->HostBytes : 0;
}
void Renderer::Reset() noexcept
{
    mState.Reset();
}
Status Renderer::Initialize(rhi::DeviceHandle device,
                            const rhi::RasterShaderDescription& vertex,
                            const rhi::RasterShaderDescription& fragment,
                            const Limits& limits) noexcept
{
    return initializeFlat(device, vertex, fragment, limits, false);
}
Status Renderer::initializeFlat(rhi::DeviceHandle device,
                                const rhi::RasterShaderDescription& vertex,
                                const rhi::RasterShaderDescription& fragment,
                                const Limits& limits,
                                bool isTransparent) noexcept
{
    if (mState.Get() != nullptr)
    {
        return Status::InvalidState;
    }
    if (ValidCapacities(limits) == false)
    {
        return Status::InvalidDescription;
    }
    rhi::RasterCapabilities capabilities;
    auto status = rhi::GetRasterCapabilities(device, capabilities);
    if (status != Status::Ready)
    {
        return status;
    }
    if (capabilities.DrawsPerFrame < limits.Objects || capabilities.ResourcesPerKind < 16)
    {
        return Status::Unsupported;
    }
    internal::FlatUniformLayout uniforms;
    if (vertex.Artifact.Stage != rhi::ShaderStage::Vertex || fragment.Artifact.Stage != rhi::ShaderStage::Fragment ||
        (vertex.Inputs.GetSize() != FLAT_ATTRIBUTE_COUNT && vertex.Inputs.GetSize() != VISIBILITY_ATTRIBUTE_COUNT) ||
        fragment.Inputs.IsEmpty() == false ||
        internal::MergeFlatUniformLayout({vertex.Bindings.GetDataOrNull(), vertex.Bindings.GetSize()},
                                         {fragment.Bindings.GetDataOrNull(), fragment.Bindings.GetSize()},
                                         capabilities.UniformOffsetAlignment,
                                         capabilities.MaxUniformRange,
                                         uniforms) == false)
    {
        return Status::InvalidDescription;
    }
    for (usize i = 0; i < vertex.Inputs.GetSize(); ++i)
    {
        if (vertex.Inputs[i].Location != i ||
            vertex.Inputs[i].Format != (i == 0                     ? rhi::RasterVertexFormat::Float3
                                        : i < FLAT_ATTRIBUTE_COUNT ? rhi::RasterVertexFormat::Float4
                                                                   : rhi::RasterVertexFormat::Float2))
        {
            return Status::InvalidDescription;
        }
    }
    auto* state = new (std::nothrow) State;
    if (state == nullptr)
    {
        return Status::OutOfMemory;
    }
    mState.Reset(state);
    state->Device = device;
    state->FlatUniforms = uniforms;
    state->IsTransparent = isTransparent;
    state->HasVisibilityInputs = vertex.Inputs.GetSize() == VISIBILITY_ATTRIBUTE_COUNT;
    status = state->ReserveStorage(limits);
    if (status != Status::Ready)
    {
        Reset();
        return status;
    }
    state->Owner = ReserveOwner();
    if (state->Owner == 0)
    {
        Reset();
        return Status::IdentityExhausted;
    }
    status = rhi::CreateRasterShader(device, vertex, state->Vertex);
    if (Accepted(status))
    {
        status = rhi::CreateRasterShader(device, fragment, state->Fragment);
    }
    if (Accepted(status) == false)
    {
        Reset();
        return status;
    }
    status = Poll();
    if (Accepted(status) == false)
    {
        Reset();
    }
    return status;
}
Status Renderer::Poll() noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    auto& state = *mState;
    if (state.Setup != Status::Pending)
    {
        return state.Setup;
    }
    const StaticArray<rhi::RasterVertexStream, FLAT_STREAM_COUNT>& streams =
        state.HasVisibilityInputs == true ? VISIBILITY_STREAMS : FLAT_STREAMS;
    const rhi::RasterVertexAttribute* attributes =
        state.HasVisibilityInputs == true ? VISIBILITY_ATTRIBUTES.GetData() : FLAT_ATTRIBUTES.GetData();
    const usize attributeCount = state.HasVisibilityInputs == true ? VISIBILITY_ATTRIBUTE_COUNT : FLAT_ATTRIBUTE_COUNT;
    for (;;)
    {
        Status status = Status::Ready;
        switch (state.Phase)
        {
            case 0:
                status = rhi::GetStatus(state.Device, state.Vertex);
                if (status == Status::Ready)
                {
                    status = rhi::GetStatus(state.Device, state.Fragment);
                }
                if (status == Status::Ready)
                {
                    status = rhi::CreateBindingLayout(state.Device,
                                                      {state.FlatUniforms.Bindings.GetData(), state.FlatUniforms.Count},
                                                      state.Layout);
                    if (Accepted(status) && state.FlatUniforms.Count != 0)
                    {
                        status =
                            state.UniformSets.CreateDefault(state.Device, state.FlatUniforms, state.DefaultUniforms);
                    }
                    ++state.Phase;
                }
                break;
            case 1:
                status = rhi::GetStatus(state.Device, state.Layout);
                if (status == Status::Ready && state.FlatUniforms.Count != 0)
                {
                    status = rhi::GetStatus(state.Device, state.DefaultUniforms);
                }
                if (status == Status::Ready)
                {
                    state.FlatUniforms.Handle = state.Layout;
                    status = state.FlatUniforms.Count == 0
                                 ? rhi::CreateBindingSet(state.Device, state.Layout, {}, state.Bindings)
                                 : internal::CreateFlatUniformBindings(state.Device,
                                                                       state.FlatUniforms,
                                                                       state.DefaultUniforms,
                                                                       state.Bindings);
                    ++state.Phase;
                }
                break;
            case 2:
                status = rhi::GetStatus(state.Device, state.Bindings);
                if (status == Status::Ready)
                {
                    status = rhi::CreateRasterPipeline(state.Device,
                                                       {state.Vertex,
                                                        state.Fragment,
                                                        state.Layout,
                                                        {streams.GetData(), streams.GetSize()},
                                                        {attributes, attributeCount},
                                                        true,
                                                        state.IsTransparent,
                                                        rhi::RasterTarget::Surface,
                                                        state.IsTransparent == false},
                                                       state.Opaque);
                    ++state.Phase;
                }
                break;
            case 3:
                status = rhi::GetStatus(state.Device, state.Opaque);
                if (status == Status::Ready)
                {
                    status = rhi::CreateRasterPipeline(state.Device,
                                                       {state.Vertex,
                                                        state.Fragment,
                                                        state.Layout,
                                                        {streams.GetData(), streams.GetSize()},
                                                        {attributes, attributeCount},
                                                        false,
                                                        true},
                                                       state.Overlay);
                    ++state.Phase;
                }
                break;
            default:
                status = rhi::GetStatus(state.Device, state.Overlay);
                if (status == Status::Ready)
                {
                    state.Setup = Status::Ready;
                }
                break;
        }
        if (status == Status::Pending)
        {
            return status;
        }
        if (status != Status::Ready)
        {
            state.Setup = status;
            return status;
        }
        if (state.Setup == Status::Ready)
        {
            return Status::Ready;
        }
    }
}
Status Renderer::InitializeGrid(const rhi::RasterShaderDescription& vertex,
                                const rhi::RasterShaderDescription& fragment) noexcept
{
    if (mState.Get() == nullptr || mState->Setup != Status::Ready)
    {
        return Status::NotReady;
    }
    State& state = *mState;
    if (state.HasAnalyticGrid == true)
    {
        return Status::InvalidState;
    }
    if (state.HasVisibilityInputs == true || state.FlatUniforms.Count != 0)
    {
        return Status::Unsupported;
    }
    if (vertex.Artifact.Stage != rhi::ShaderStage::Vertex || fragment.Artifact.Stage != rhi::ShaderStage::Fragment ||
        vertex.Inputs.GetSize() != GRID_ATTRIBUTE_COUNT || vertex.Bindings.IsEmpty() == false ||
        fragment.Inputs.IsEmpty() == false || fragment.Bindings.IsEmpty() == false)
    {
        return Status::InvalidDescription;
    }
    for (usize i = 0; i < GRID_ATTRIBUTE_COUNT; ++i)
    {
        if (vertex.Inputs[i].Location != GRID_ATTRIBUTES[i].Location ||
            vertex.Inputs[i].Format != GRID_ATTRIBUTES[i].Format)
        {
            return Status::InvalidDescription;
        }
    }
    Status status = rhi::CreateRasterShader(state.Device, vertex, state.AnalyticGridVertex);
    if (Accepted(status))
    {
        status = rhi::CreateRasterShader(state.Device, fragment, state.AnalyticGridFragment);
    }
    if (Accepted(status) == false)
    {
        static_cast<void>(rhi::Destroy(state.Device, state.AnalyticGridVertex));
        static_cast<void>(rhi::Destroy(state.Device, state.AnalyticGridFragment));
        state.AnalyticGridVertex = {};
        state.AnalyticGridFragment = {};
        return status;
    }
    state.HasAnalyticGrid = true;
    return state.GetAnalyticGridShaderStatus();
}
Status Renderer::InitializeViews(const rhi::RasterShaderDescription& vertex,
                                 const rhi::RasterShaderDescription& fragment) noexcept
{
    return initializeViews(vertex, fragment, rhi::RasterTarget::Rgba8Unorm);
}
Status Renderer::initializeViews(const rhi::RasterShaderDescription& vertex,
                                 const rhi::RasterShaderDescription& fragment,
                                 rhi::RasterTarget offscreenTarget) noexcept
{
    if (mState.Get() == nullptr || mState->Setup != Status::Ready)
    {
        return Status::NotReady;
    }
    auto& s = *mState;
    if (s.ViewsSetup != Status::NotReady)
    {
        return Status::InvalidState;
    }
    if (vertex.Artifact.Stage != rhi::ShaderStage::Vertex || fragment.Artifact.Stage != rhi::ShaderStage::Fragment ||
        vertex.Inputs.GetSize() != 1 ||
        vertex.Inputs[0].Location != ludus::shaders::renderer_composite::locations::INPUT_POSITION_UV ||
        vertex.Inputs[0].Format != rhi::RasterVertexFormat::Float4 || vertex.Bindings.IsEmpty() == false ||
        fragment.Inputs.IsEmpty() == false || fragment.Bindings.GetSize() != COMPOSITE_BINDING_COUNT)
    {
        return Status::InvalidDescription;
    }
    const auto& texture = fragment.Bindings[0];
    const auto& sampler = fragment.Bindings[1];
    if (texture.Binding != composite_slots::IMAGE || texture.Kind != rhi::RasterBindingKind::Texture2D ||
        texture.Visibility != rhi::RasterVisibility::Fragment || sampler.Binding != composite_slots::IMAGE_SAMPLER ||
        sampler.Kind != rhi::RasterBindingKind::Sampler || sampler.Visibility != rhi::RasterVisibility::Fragment ||
        texture.MinSize != 0 || sampler.MinSize != 0)
    {
        return Status::InvalidDescription;
    }
    auto status = rhi::CreateRasterShader(s.Device, vertex, s.CompositeVertex);
    if (Accepted(status))
    {
        status = rhi::CreateRasterShader(s.Device, fragment, s.CompositeFragment);
    }
    if (Accepted(status) == false)
    {
        static_cast<void>(rhi::Destroy(s.Device, s.CompositeVertex));
        static_cast<void>(rhi::Destroy(s.Device, s.CompositeFragment));
        s.CompositeVertex = {};
        s.CompositeFragment = {};
        return status;
    }
    s.ViewOffscreenTarget = offscreenTarget;
    s.ViewsSetup = Status::Pending;
    return PollViews();
}
Status Renderer::PollViews() noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    auto& s = *mState;
    if (s.ViewsSetup != Status::Pending)
    {
        return s.ViewsSetup;
    }
    const StaticArray<rhi::RasterVertexStream, FLAT_STREAM_COUNT>& streams =
        mState->HasVisibilityInputs == true ? VISIBILITY_STREAMS : FLAT_STREAMS;
    const rhi::RasterVertexAttribute* attributes =
        mState->HasVisibilityInputs == true ? VISIBILITY_ATTRIBUTES.GetData() : FLAT_ATTRIBUTES.GetData();
    const usize attributeCount =
        mState->HasVisibilityInputs == true ? VISIBILITY_ATTRIBUTE_COUNT : FLAT_ATTRIBUTE_COUNT;
    const rhi::RasterVertexStream quadStreams[]{{16, false}};
    const rhi::RasterVertexAttribute quadAttributes[]{
        {ludus::shaders::renderer_composite::locations::INPUT_POSITION_UV, 0, 0, rhi::RasterVertexFormat::Float4}};
    for (;;)
    {
        auto status = Status::Ready;
        if (s.ViewsPhase == 0)
        {
            status = rhi::GetStatus(s.Device, s.CompositeVertex);
            if (status == Status::Ready)
            {
                status = rhi::GetStatus(s.Device, s.CompositeFragment);
            }
            if (status == Status::Ready)
            {
                const rhi::RasterBinding entries[]{
                    {composite_slots::IMAGE, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
                    {composite_slots::IMAGE_SAMPLER,
                     rhi::RasterBindingKind::Sampler,
                     rhi::RasterVisibility::Fragment,
                     0}};
                status = rhi::CreateBindingLayout(s.Device, entries, s.CompositeLayout);
                if (Accepted(status))
                {
                    status = rhi::CreateSampler(s.Device, {}, s.CompositeSampler);
                }
                const uint32 indices[]{0, 1, 2, 2, 3, 0};
                if (Accepted(status))
                {
                    status = rhi::CreateBuffer(s.Device,
                                               {rhi::BufferRole::Index32, sizeof(indices)},
                                               {reinterpret_cast<const uint8*>(indices), sizeof(indices)},
                                               s.CompositeIndices);
                }
                ++s.ViewsPhase;
            }
        }
        else if (s.ViewsPhase == 1)
        {
            status = rhi::GetStatus(s.Device, s.CompositeLayout);
            if (status == Status::Ready)
            {
                status = rhi::GetStatus(s.Device, s.CompositeSampler);
            }
            if (status == Status::Ready)
            {
                status = rhi::GetStatus(s.Device, s.CompositeIndices);
            }
            if (status == Status::Ready)
            {
                rhi::RasterPipelineDescription description{s.Vertex,
                                                           s.Fragment,
                                                           s.Layout,
                                                           {streams.GetData(), streams.GetSize()},
                                                           {attributes, attributeCount},
                                                           true};
                description.Blend = s.IsTransparent;
                description.DepthWrite = s.IsTransparent == false;
                description.DepthCompare = rhi::RasterDepthCompare::Greater;
                status = rhi::CreateRasterPipeline(s.Device, description, s.SurfaceReverse);
                ++s.ViewsPhase;
            }
        }
        else if (s.ViewsPhase >= 2 && s.ViewsPhase <= 4)
        {
            const rhi::RasterPipelineHandle previous[]{s.SurfaceReverse, s.TargetOpaque, s.TargetReverse};
            status = rhi::GetStatus(s.Device, previous[s.ViewsPhase - 2]);
            if (status == Status::Ready)
            {
                rhi::RasterPipelineDescription description{s.Vertex,
                                                           s.Fragment,
                                                           s.Layout,
                                                           {streams.GetData(), streams.GetSize()},
                                                           {attributes, attributeCount},
                                                           s.ViewsPhase != 4,
                                                           s.ViewsPhase == 4};
                description.Target = s.ViewOffscreenTarget;
                if (s.IsTransparent == true)
                {
                    description.Blend = true;
                    description.DepthWrite = false;
                }
                if (s.ViewsPhase == 3)
                {
                    description.DepthCompare = rhi::RasterDepthCompare::Greater;
                }
                rhi::RasterPipelineHandle* targets[]{&s.TargetOpaque, &s.TargetReverse, &s.TargetOverlay};
                status = rhi::CreateRasterPipeline(s.Device, description, *targets[s.ViewsPhase - 2]);
                ++s.ViewsPhase;
            }
        }
        else if (s.ViewsPhase == 5)
        {
            status = rhi::GetStatus(s.Device, s.TargetOverlay);
            if (status == Status::Ready)
            {
                status = rhi::CreateRasterPipeline(
                    s.Device,
                    {s.CompositeVertex, s.CompositeFragment, s.CompositeLayout, quadStreams, quadAttributes},
                    s.Composite);
                ++s.ViewsPhase;
            }
        }
        else
        {
            status = rhi::GetStatus(s.Device, s.Composite);
            if (status == Status::Ready)
            {
                s.ViewsSetup = Status::Ready;
            }
        }
        if (status == Status::Pending)
        {
            return status;
        }
        if (status != Status::Ready)
        {
            s.ViewsSetup = status;
            return status;
        }
        if (s.ViewsSetup == Status::Ready)
        {
            return Status::Ready;
        }
    }
}
/// NotReady without InitializeGrid, Pending while either stage is being created, else their worst status.
Status Renderer::State::GetAnalyticGridShaderStatus() const noexcept
{
    if (HasAnalyticGrid == false)
    {
        return Status::NotReady;
    }
    const Status vertex = rhi::GetStatus(Device, AnalyticGridVertex);
    const Status fragment = rhi::GetStatus(Device, AnalyticGridFragment);
    if (vertex == Status::Ready && fragment == Status::Ready)
    {
        return Status::Ready;
    }
    return vertex == Status::Pending || fragment == Status::Pending ? Status::Pending
           : vertex != Status::Ready                                ? vertex
                                                                    : fragment;
}
Status Renderer::State::PrepareAnalyticGridPipelines() noexcept
{
    const StaticArray<rhi::RasterVertexStream, FLAT_STREAM_COUNT>& streams = FLAT_STREAMS;
    const StaticArray<rhi::RasterVertexAttribute, GRID_ATTRIBUTE_COUNT>& attributes = GRID_ATTRIBUTES;
    bool isPending = false;
    const usize count = Hdr == true ? WORLD_GRID_PIPELINE_COUNT : WORLD_GRID_HDR_PIPELINE;
    for (usize i = 0; i < count; ++i)
    {
        Status status;
        if (HasAnalyticGridPipelines[i] == false)
        {
            rhi::RasterPipelineDescription pipeline{AnalyticGridVertex,
                                                    AnalyticGridFragment,
                                                    Layout,
                                                    {streams.GetData(), streams.GetSize()},
                                                    {attributes.GetData(), attributes.GetSize()},
                                                    true};
            pipeline.Blend = true;
            pipeline.Target = i < WORLD_GRID_UNORM_PIPELINE ? rhi::RasterTarget::Surface
                              : i < WORLD_GRID_HDR_PIPELINE ? rhi::RasterTarget::Rgba8Unorm
                                                            : rhi::RasterTarget::Rgba16Float;
            pipeline.DepthWrite = false;
            pipeline.DepthCompare =
                i % WORLD_GRID_TARGET_VARIANTS == 0 ? rhi::RasterDepthCompare::Less : rhi::RasterDepthCompare::Greater;
            status = rhi::CreateRasterPipeline(Device, pipeline, AnalyticGridPipelines[i]);
            HasAnalyticGridPipelines[i] = Accepted(status);
        }
        else
        {
            status = rhi::GetStatus(Device, AnalyticGridPipelines[i]);
        }
        if (Accepted(status) == false)
        {
            return status;
        }
        isPending = isPending == true || status == Status::Pending;
    }
    return isPending == true ? Status::Pending : Status::Ready;
}
Status Renderer::State::PrepareGridPipelines() noexcept
{
    if (HasVisibilityInputs == true)
    {
        return Status::Unsupported;
    }
    const StaticArray<rhi::RasterVertexStream, FLAT_STREAM_COUNT>& streams = FLAT_STREAMS;
    const StaticArray<rhi::RasterVertexAttribute, FLAT_ATTRIBUTE_COUNT>& attributes = FLAT_ATTRIBUTES;
    bool isPending = false;
    const usize count = Hdr == true ? WORLD_GRID_PIPELINE_COUNT : WORLD_GRID_HDR_PIPELINE;
    for (usize i = 0; i < count; ++i)
    {
        Status status;
        if (HasGridPipelines[i] == false)
        {
            rhi::RasterPipelineDescription pipeline{Vertex,
                                                    Fragment,
                                                    Layout,
                                                    {streams.GetData(), streams.GetSize()},
                                                    {attributes.GetData(), attributes.GetSize()},
                                                    true};
            pipeline.Target = i < WORLD_GRID_UNORM_PIPELINE ? rhi::RasterTarget::Surface
                              : i < WORLD_GRID_HDR_PIPELINE ? rhi::RasterTarget::Rgba8Unorm
                                                            : rhi::RasterTarget::Rgba16Float;
            // Grid ribbons have alpha one. Rain shares their depth test and blends premultiplied coverage.
            pipeline.Blend = true;
            pipeline.DepthWrite = false;
            pipeline.DepthCompare =
                i % WORLD_GRID_TARGET_VARIANTS == 0 ? rhi::RasterDepthCompare::Less : rhi::RasterDepthCompare::Greater;
            status = rhi::CreateRasterPipeline(Device, pipeline, GridPipelines[i]);
            HasGridPipelines[i] = Accepted(status);
        }
        else
        {
            status = rhi::GetStatus(Device, GridPipelines[i]);
        }
        if (Accepted(status) == false)
        {
            return status;
        }
        isPending = isPending == true || status == Status::Pending;
    }
    return isPending == true ? Status::Pending : Status::Ready;
}
Status Renderer::AppendVisibilityView(PreparedView handle,
                                      rhi::OrderedGraph& inoutGraph,
                                      const rhi::RasterPassDescription& attachment,
                                      rhi::GraphVersion previous,
                                      rhi::GraphVersion& outWritten) noexcept
{
    const Status status = GetStatus(handle);
    if (status != Status::Ready)
    {
        return status;
    }
    State& state = *mState;
    const State::ViewRecord& view = state.ViewRecords[Access::Slot(handle)];
    // Both aspects clear a new pair, or both load the pair an earlier producer wrote.
    const bool isLoaded = attachment.ColorLoad == rhi::RasterLoad::Load;
    if (state.HasVisibilityInputs == false || view.Grid.Get() != nullptr ||
        view.Depth != DepthConvention::Conventional ||
        (attachment.ColorLoad != rhi::RasterLoad::Clear && isLoaded == false) ||
        attachment.DepthLoad != attachment.ColorLoad || attachment.ColorStore != rhi::RasterStore::Store ||
        attachment.DepthStore != rhi::RasterStore::Store)
    {
        return Status::Unsupported;
    }
    const bool hasUniforms = state.FlatUniforms.Count != 0;
    Array<internal::VisibilityDraw> draws;
    if (draws.TryResize(view.DrawCount) == false)
    {
        return Status::OutOfMemory;
    }
    for (usize index = 0; index < view.DrawCount; ++index)
    {
        const State::Packet& packet = view.Packets[index];
        if (packet.Pass != Layer::Opaque || packet.MaterialSlot != NO_MATERIAL ||
            (hasUniforms == false && packet.UniformSlot != NO_UNIFORM))
        {
            return Status::Unsupported;
        }
        const State::MeshRecord& mesh = state.MeshRecords[packet.MeshSlot];
        draws[index] = {mesh.Vertices,
                        mesh.Indices,
                        mesh.VertexCount,
                        mesh.IndexCount,
                        packet.First,
                        packet.Count,
                        packet.MeshSlot};
        if (hasUniforms == true)
        {
            // A bound program reads each draw's uniform set, or the zero-filled defaults without one.
            const bool hasSet = packet.UniformSlot != NO_UNIFORM;
            draws[index].Bindings = hasSet == true ? state.UniformSets.GetBindings(packet.UniformSlot) : state.Bindings;
            draws[index].Uniforms =
                hasSet == true ? state.UniformSets.GetBuffer(packet.UniformSlot) : state.DefaultUniforms;
            draws[index].HasUniforms = true;
        }
    }
    internal::VisibilityCommands commands{{draws.GetData(), draws.GetSize()},
                                          view.Instances,
                                          view.Visible,
                                          sizeof(Instance),
                                          state.TargetOpaque,
                                          state.Bindings,
                                          attachment};
    commands.UniformLayoutOrNull = hasUniforms == true ? &state.FlatUniforms : nullptr;
    return internal::AppendVisibilityCommands(state.Device, inoutGraph, commands, previous, outWritten);
}
Status Renderer::measureOpaqueView(PreparedView handle, OpaqueViewCost& outCost) const noexcept
{
    const Status status = GetStatus(handle);
    if (status != Status::Ready)
    {
        return status;
    }
    const State& state = *mState;
    if (state.ViewsSetup != Status::Ready)
    {
        return Status::NotReady;
    }
    const State::ViewRecord& view = state.ViewRecords[Access::Slot(handle)];
    // The ordered lowering records the view's scene draws only. A world grid is an editor overlay, not authored
    // content, so it is left out rather than refusing every editor view; DrawView still draws it.
    if (state.HasVisibilityInputs == true)
    {
        return Status::Unsupported;
    }
    uint32 buffers = view.DrawCount == 0 ? 0 : 1;
    for (usize index = 0; index < view.DrawCount; ++index)
    {
        const State::Packet& packet = view.Packets[index];
        if (packet.Pass != Layer::Opaque || packet.MaterialSlot != NO_MATERIAL || packet.UniformSlot != NO_UNIFORM)
        {
            return Status::Unsupported;
        }
        bool isCounted = false;
        for (usize earlier = 0; earlier < index && isCounted == false; ++earlier)
        {
            isCounted = view.Packets[earlier].MeshSlot == packet.MeshSlot;
        }
        // Every distinct mesh imports its vertex and index buffers once.
        buffers += isCounted == true ? 0 : 2;
    }
    outCost = {static_cast<uint32>(view.DrawCount), buffers};
    return Status::Ready;
}
Status Renderer::describeOpaqueView(PreparedView handle, internal::OrderedViewDraws& outDraws) const noexcept
{
    OpaqueViewCost cost;
    const Status admitted = measureOpaqueView(handle, cost);
    if (admitted != Status::Ready)
    {
        return admitted;
    }
    const State& state = *mState;
    const State::ViewRecord& view = state.ViewRecords[Access::Slot(handle)];
    Array<internal::VisibilityDraw> draws;
    if (draws.TryResize(view.DrawCount) == false)
    {
        return Status::OutOfMemory;
    }
    for (usize index = 0; index < view.DrawCount; ++index)
    {
        const State::Packet& packet = view.Packets[index];
        const State::MeshRecord& mesh = state.MeshRecords[packet.MeshSlot];
        draws[index] = {mesh.Vertices,
                        mesh.Indices,
                        mesh.VertexCount,
                        mesh.IndexCount,
                        packet.First,
                        packet.Count,
                        packet.MeshSlot};
    }
    const bool isReverse = view.Depth == DepthConvention::ReverseZ;
    outDraws.Draws.Swap(draws);
    outDraws.Instances = view.Instances;
    outDraws.InstanceCount = view.Visible;
    outDraws.InstanceStride = sizeof(Instance);
    outDraws.VertexStride = sizeof(Vertex);
    outDraws.Pipeline = isReverse == true ? state.TargetReverse : state.TargetOpaque;
    outDraws.Bindings = state.Bindings;
    outDraws.ClearDepth = isReverse == true ? 0.0F : 1.0F;
    return Status::Ready;
}
Status Renderer::getDeferredMaterial(PreparedView handle, internal::DeferredMaterialBindings& outBindings) noexcept
{
    const Status ready = GetStatus(handle);
    if (ready != Status::Ready)
    {
        return ready;
    }
    State& state = *mState;
    const State::ViewRecord& view = state.ViewRecords[Access::Slot(handle)];
    outBindings = {};
    // The first chart material, else the first opaque packet's material, supplies the resolve's light words.
    usize selected = view.DrawCount;
    for (usize index = 0; index < view.DrawCount; ++index)
    {
        const State::Packet& packet = view.Packets[index];
        if (packet.Pass != Layer::Opaque)
        {
            continue;
        }
        if (selected == view.DrawCount)
        {
            selected = index;
        }
        if (packet.MaterialSlot != NO_MATERIAL && state.Materials[packet.MaterialSlot].HasBake == true)
        {
            selected = index;
            break;
        }
    }
    if (selected < view.DrawCount)
    {
        const State::Packet& packet = view.Packets[selected];
        if (packet.MaterialSlot == NO_MATERIAL)
        {
            return Status::Unsupported;
        }
        const State::MaterialRecord& material = state.Materials[packet.MaterialSlot];
        if (material.Clustered == false || state.Programs[material.ProgramSlot].HasGBuffer == false)
        {
            return Status::Unsupported;
        }
        const StaticArray<rhi::TextureViewHandle, CLUSTERED_AUTHORED_BINDING_COUNT> textures{
            {{},
             material.Texture,
             {},
             material.BakeTexture,
             material.ShadowTexture,
             {},
             material.ClusterView,
             material.SurfaceTexture,
             material.EnvironmentTexture,
             {},
             material.EmissionTexture}};
        const StaticArray<rhi::SamplerHandle, CLUSTERED_AUTHORED_BINDING_COUNT> samplers{
            {{},
             {},
             material.Sampler,
             {},
             {},
             material.ShadowSampler,
             {},
             {},
             {},
             material.EnvironmentOrNull != nullptr ? material.EnvironmentOrNull->Sampler : material.Sampler,
             {}}};
        for (usize slot = 0; slot < CLUSTERED_AUTHORED_BINDING_COUNT; ++slot)
        {
            outBindings.Resources[slot].Binding = static_cast<uint32>(slot);
            outBindings.Resources[slot].Texture = textures[slot];
            outBindings.Resources[slot].Sampler = samplers[slot];
        }
        outBindings.Resources[0].Buffer = material.Parameters;
        outBindings.Resources[0].Size = material.ParameterSize;
        outBindings.HasMaterial = true;
    }
    for (usize index = 0; index < view.DrawCount && outBindings.HasMaterial == true; ++index)
    {
        const State::Packet& packet = view.Packets[index];
        if (packet.Pass == Layer::Opaque && packet.MaterialSlot != NO_MATERIAL)
        {
            const State::MaterialRecord& material = state.Materials[packet.MaterialSlot];
            outBindings.HasSkin = outBindings.HasSkin == true || material.SkinProfile != 0;
            outBindings.HasBakedIrradiance =
                outBindings.HasBakedIrradiance == true || material.HasBake == true || material.HasProbeVolume == true;
            if (material.ShouldDrawTransmission(view) == true)
            {
                outBindings.HasClearGlass = true;
                outBindings.GlassReflectionRadiance = material.GlassReflectionRadiance;
            }
        }
    }
    for (usize slot = 0; slot < state.SkinProfiles.GetSize(); ++slot)
    {
        const math::Vector3 distance = state.SkinProfiles[slot].Distance;
        outBindings.SkinProfiles[slot] = {distance.X, distance.Y, distance.Z, 0};
    }
    return Status::Ready;
}
Status Renderer::prepareClearGlass([[maybe_unused]] internal::ClearGlassTarget& inoutTarget,
                                   [[maybe_unused]] internal::ClearGlassExtent extent,
                                   [[maybe_unused]] const rhi::RasterPipelineDescription& lighting) noexcept
{
#if defined(LUDUS_RENDERER_CLEAR_GLASS_SHADERS)
    namespace locations = ludus::shaders::renderer_clear_glass::locations;
    constexpr usize WORD_BYTES = sizeof(math::Vector4);
    const rhi::RasterVertexAttribute attributes[]{
        {locations::INPUT_POSITION_MESH, 0, offsetof(Vertex, Position), rhi::RasterVertexFormat::Float3},
        {locations::INPUT_MESH_TO_CLIP_ROW0, 1, offsetof(Instance, Rows), rhi::RasterVertexFormat::Float4},
        {locations::INPUT_MESH_TO_CLIP_ROW1, 1, offsetof(Instance, Rows) + WORD_BYTES, rhi::RasterVertexFormat::Float4},
        {locations::INPUT_MESH_TO_CLIP_ROW2,
         1,
         offsetof(Instance, Rows) + 2 * WORD_BYTES,
         rhi::RasterVertexFormat::Float4},
        {locations::INPUT_MESH_TO_CLIP_ROW3,
         1,
         offsetof(Instance, Rows) + (CLIP_ROW_COUNT - 1) * WORD_BYTES,
         rhi::RasterVertexFormat::Float4},
        {locations::INPUT_NORMAL_MESH, 0, offsetof(Vertex, Normal), rhi::RasterVertexFormat::Float3},
        {locations::INPUT_NORMAL_MESH_TO_WORLD_ROW0,
         1,
         offsetof(Instance, NormalRows),
         rhi::RasterVertexFormat::Float4},
        {locations::INPUT_NORMAL_MESH_TO_WORLD_ROW1,
         1,
         offsetof(Instance, NormalRows) + WORD_BYTES,
         rhi::RasterVertexFormat::Float4},
        {locations::INPUT_NORMAL_MESH_TO_WORLD_ROW2,
         1,
         offsetof(Instance, NormalRows) + 2 * WORD_BYTES,
         rhi::RasterVertexFormat::Float4},
    };
    return inoutTarget.Prepare(mState->Device,
                               extent,
                               lighting,
                               {FLAT_STREAMS.GetData(), FLAT_STREAMS.GetSize()},
                               attributes);
#else
    return Status::Unsupported;
#endif
}
Status Renderer::drawClearGlass(PreparedView handle,
                                rhi::RasterPipelineHandle pipeline,
                                rhi::BindingSetHandle bindings) noexcept
{
    const State& state = *mState;
    const State::ViewRecord& view = state.ViewRecords[Access::Slot(handle)];
    for (usize index = 0; index < view.DrawCount; ++index)
    {
        const State::Packet& packet = view.Packets[index];
        if (packet.Pass == Layer::Opaque && packet.MaterialSlot != NO_MATERIAL &&
            state.Materials[packet.MaterialSlot].ShouldDrawTransmission(view) == true)
        {
            const State::MeshRecord& mesh = state.MeshRecords[packet.MeshSlot];
            const rhi::RasterVertexSlice slices[]{
                {state.GetDrawVertices(mesh, packet.SkinPoseSlot), 0, mesh.VertexCount * sizeof(Vertex)},
                {view.Instances, packet.First * sizeof(Instance), packet.Count * sizeof(Instance)},
            };
            const Status status = rhi::DrawIndexed(
                state.Device,
                {pipeline, bindings, slices, mesh.Indices, 0, mesh.IndexCount, mesh.VertexCount, packet.Count});
            if (status != Status::Ready)
            {
                return status;
            }
        }
    }
    return Status::Ready;
}
Status Renderer::DrawView(PreparedView handle, const rhi::RasterPassDescription& description) noexcept
{
    return drawView(handle, description, DrawMode::Color);
}
Status Renderer::DrawDepthView(PreparedView handle, const rhi::RasterPassDescription& description) noexcept
{
    return drawView(handle, description, DrawMode::Depth);
}
Status Renderer::drawView(PreparedView handle, const rhi::RasterPassDescription& description, DrawMode mode) noexcept
{
    const bool isDepthOnly = mode == DrawMode::Depth;
    const bool shouldOmitGlass = mode == DrawMode::GBufferWithoutGlass;
    const bool isGBuffer = mode == DrawMode::GBuffer || shouldOmitGlass == true;
    const bool areOverlaysOnly = mode == DrawMode::Overlays;
    auto status = GetStatus(handle);
    if (status != Status::Ready)
    {
        return status;
    }
    if (mState->ViewsSetup != Status::Ready)
    {
        return Status::NotReady;
    }
    auto& s = *mState;
    auto& view = s.ViewRecords[Access::Slot(handle)];
    if (areOverlaysOnly == true)
    {
        bool hasOverlays = view.Grid.Get() != nullptr;
        for (usize index = 0; index < view.DrawCount; ++index)
        {
            hasOverlays = hasOverlays == true || view.Packets[index].Pass != Layer::Opaque;
        }
        if (hasOverlays == false)
        {
            return Status::Ready;
        }
    }
    auto pass = description;
    pass.ClearDepth = view.Depth == DepthConvention::ReverseZ ? 0.0F : 1.0F;
    const bool isSurface = rhi::IsNull(description.Color) == true && description.ColorCount == 0;
    bool isHdr = isGBuffer;
    const bool isFlatHdrTarget = s.ViewOffscreenTarget == rhi::RasterTarget::Rgba16Float;
    if (isGBuffer == true && (description.ColorCount != DEFERRED_TARGET_COUNT || description.Colors == nullptr))
    {
        return Status::InvalidDescription;
    }
    if (isSurface == false && isGBuffer == false)
    {
        rhi::TextureDescription texture;
        const auto targetStatus = rhi::GetTextureDescription(s.Device, description.Color, texture);
        if (targetStatus != Status::Ready)
        {
            return targetStatus;
        }
        isHdr = texture.Format == rhi::RasterFormat::Rgba16Float;
        if (texture.Attachment == false || (texture.Format != rhi::RasterFormat::Rgba8Unorm && isHdr == false) ||
            (isHdr == true && isFlatHdrTarget == false && s.LightingSetup != Status::Ready) ||
            (isHdr == false && isFlatHdrTarget == true))
        {
            return Status::Unsupported;
        }
    }
    if (isDepthOnly == true && (isSurface == true || isHdr == true))
    {
        return Status::Unsupported;
    }
    for (usize i = 0; i < view.DrawCount; ++i)
    {
        const auto slot = view.Packets[i].MaterialSlot;
        if (isGBuffer == true && view.Packets[i].Pass == Layer::Opaque &&
            (slot == NO_MATERIAL ||
             (s.Materials[slot].Alpha != MaterialAlpha::Opaque && s.Materials[slot].Alpha != MaterialAlpha::Masked) ||
             s.Programs[s.Materials[slot].ProgramSlot].HasGBuffer == false))
        {
            return Status::Unsupported;
        }
        if (isDepthOnly == true && view.Packets[i].Pass == Layer::Opaque &&
            (slot == NO_MATERIAL ||
             (s.Materials[slot].Alpha != MaterialAlpha::Opaque && s.Materials[slot].Alpha != MaterialAlpha::Masked) ||
             s.Programs[s.Materials[slot].ProgramSlot].HasDepthPrepass == false))
        {
            return Status::Unsupported;
        }
        if (slot != NO_MATERIAL &&
            ((s.Materials[slot].Lit && isSurface == true) || (s.Materials[slot].Lit == false && isHdr == true)))
        {
            return Status::Unsupported;
        }
    }
    status = rhi::BeginRasterPass(s.Device, pass);
    if (status != Status::Ready)
    {
        return status;
    }
    bool hasDrawnGrid = false;
    const auto drawGrid = [&]() noexcept {
        hasDrawnGrid = true;
        if (view.Grid.Get() == nullptr)
        {
            return Status::Ready;
        }
        const WorldGridBuffers& grid = *view.Grid;
        const rhi::RasterVertexSlice slices[]{{grid.Vertices, 0, WORLD_GRID_VERTEX_COUNT * sizeof(Vertex)},
                                              {grid.Instances, 0, grid.Count * sizeof(Instance)}};
        const usize target = isHdr == true       ? WORLD_GRID_HDR_PIPELINE
                             : isSurface == true ? 0
                                                 : WORLD_GRID_UNORM_PIPELINE;
        const usize reverse = view.Depth == DepthConvention::ReverseZ ? 1 : 0;
        if (grid.IsAnalytic == true)
        {
            // The plane is drawn first so the axis ribbon crosses over its lines.
            const rhi::RasterVertexSlice planeSlices[]{
                {grid.Vertices, WORLD_GRID_VERTEX_COUNT * sizeof(Vertex), WORLD_GRID_VERTEX_COUNT * sizeof(Vertex)},
                {grid.Instances, grid.Count * sizeof(Instance), sizeof(Instance)}};
            const Status plane = rhi::DrawIndexed(s.Device,
                                                  {s.AnalyticGridPipelines[target + reverse],
                                                   s.Bindings,
                                                   planeSlices,
                                                   grid.Indices,
                                                   0,
                                                   WORLD_GRID_INDEX_COUNT,
                                                   WORLD_GRID_VERTEX_COUNT,
                                                   1});
            if (plane != Status::Ready)
            {
                return plane;
            }
        }
        return rhi::DrawIndexed(s.Device,
                                {s.GridPipelines[target + reverse],
                                 s.Bindings,
                                 slices,
                                 grid.Indices,
                                 0,
                                 WORLD_GRID_INDEX_COUNT,
                                 WORLD_GRID_VERTEX_COUNT,
                                 grid.Count});
    };
    // The G-buffer draws opaque materials first, through the fragment without the coverage discard when the program
    // has one, then alpha-masked materials. Thanks to Apple, "Optimize Metal Performance for Apple silicon Macs",
    // WWDC20 session 10632, https://developer.apple.com/videos/play/wwdc2020/10632/: a fragment function containing a
    // discard produces "feedback" fragments, and hidden-surface removal works best with opaque draws first, then
    // feedback. A pipeline whose fragment merely contains the discard is affected, so opaque materials need their own.
    const usize roundCount = isGBuffer == true || isDepthOnly == true ? 2 : 1;
    for (usize round = 0; round < roundCount; ++round)
    {
        for (usize i = 0; i < view.DrawCount; ++i)
        {
            const State::Packet& packet = view.Packets[i];
            if (((isDepthOnly == true || isGBuffer == true) && packet.Pass != Layer::Opaque) ||
                (areOverlaysOnly == true && packet.Pass == Layer::Opaque))
            {
                continue;
            }
            if (shouldOmitGlass == true && packet.MaterialSlot != NO_MATERIAL &&
                s.Materials[packet.MaterialSlot].ShouldDrawTransmission(view) == true)
            {
                continue;
            }
            const bool isOpaqueMaterial =
                packet.MaterialSlot != NO_MATERIAL && s.Materials[packet.MaterialSlot].Alpha == MaterialAlpha::Opaque;
            if ((isGBuffer == true || isDepthOnly == true) && (round == 0) != isOpaqueMaterial)
            {
                continue;
            }
            if (packet.Pass == Layer::Overlay && hasDrawnGrid == false)
            {
                status = drawGrid();
                if (status != Status::Ready)
                {
                    return status;
                }
            }
            const State::MeshRecord& mesh = s.MeshRecords[packet.MeshSlot];
            const rhi::RasterVertexSlice slices[]{
                {s.GetDrawVertices(mesh, packet.SkinPoseSlot),
                 0,
                 mesh.VertexCount * (s.HasVisibilityInputs == true ? sizeof(VisibilityVertex) : sizeof(Vertex))},
                {view.Instances, packet.First * sizeof(Instance), packet.Count * sizeof(Instance)}};
            const rhi::RasterPipelineHandle opaque =
                isHdr == true && isFlatHdrTarget == false
                    ? (view.Depth == DepthConvention::ReverseZ ? s.HdrFlat[1] : s.HdrFlat[0])
                : isSurface == true ? (view.Depth == DepthConvention::ReverseZ ? s.SurfaceReverse : s.Opaque)
                                    : (view.Depth == DepthConvention::ReverseZ ? s.TargetReverse : s.TargetOpaque);
            const rhi::RasterPipelineHandle overlay = isHdr == true && isFlatHdrTarget == false
                                                          ? s.HdrFlat[2]
                                                          : (isSurface == true ? s.Overlay : s.TargetOverlay);
            rhi::RasterPipelineHandle pipeline = packet.Pass == Layer::Opaque ? opaque : overlay;
            rhi::BindingSetHandle bindings =
                packet.UniformSlot != NO_UNIFORM ? s.UniformSets.GetBindings(packet.UniformSlot) : s.Bindings;
            if (packet.MaterialSlot != NO_MATERIAL)
            {
                const State::MaterialRecord& material = s.Materials[packet.MaterialSlot];
                const State::ProgramRecord& program = s.Programs[material.ProgramSlot];
                pipeline =
                    program.Pipelines[(program.Lit == true ? (isHdr == true ? LDR_LIT_PROGRAM_VARIANT_COUNT : 0)
                                                           : (isSurface == true ? 0 : LDR_LIT_PROGRAM_VARIANT_COUNT)) +
                                      (packet.Pass == Layer::Overlay             ? 2
                                       : view.Depth == DepthConvention::ReverseZ ? 1
                                                                                 : 0)];
                if (isDepthOnly == true)
                {
                    const usize depthPipeline = view.Depth == DepthConvention::ReverseZ ? 1 : 0;
                    pipeline = isOpaqueMaterial == true ? program.DepthPipelines[depthPipeline]
                                                        : program.MaskedDepthPipelines[depthPipeline];
                }
                if (isGBuffer == true)
                {
                    const usize depthPipeline = view.Depth == DepthConvention::ReverseZ ? 1 : 0;
                    pipeline = isOpaqueMaterial == true && program.HasOpaqueGBuffer == true
                                   ? program.OpaqueGBufferPipelines[depthPipeline]
                                   : program.GBufferPipelines[depthPipeline];
                }
                bindings = packet.HasFoliageWind == true ? packet.FoliageWindBindings
                           : packet.SkinPoseSlot != NO_SKIN_POSE && s.SkinPoses.HasCompute() == false
                               ? packet.SkinBindings
                               : material.Bindings;
            }
            if (isGBuffer == true && i == view.RangePacket && view.VisibleBlocks.Count != 0)
            {
                for (usize range = 0; range < view.VisibleBlocks.Count; ++range)
                {
                    const internal::IndexRange span = view.VisibleBlocks.Ranges[range];
                    status = rhi::DrawIndexed(s.Device,
                                              {pipeline,
                                               bindings,
                                               slices,
                                               mesh.Indices,
                                               span.First * sizeof(uint32),
                                               span.End - span.First,
                                               mesh.VertexCount,
                                               packet.Count});
                    if (status != Status::Ready)
                    {
                        return status;
                    }
                }
                continue;
            }
            status = rhi::DrawIndexed(s.Device,
                                      {pipeline,
                                       bindings,
                                       slices,
                                       mesh.Indices,
                                       packet.Terrain.Offset,
                                       packet.Terrain.Count == 0 ? mesh.IndexCount : packet.Terrain.Count,
                                       mesh.VertexCount,
                                       packet.Count});
            if (status != Status::Ready)
            {
                return status;
            }
        }
    }
    return isDepthOnly == true || isGBuffer == true || hasDrawnGrid == true ? Status::Ready : drawGrid();
}
Status
Renderer::PreparePresentation(rhi::TextureHandle source, const ViewMapping& mapping, Presentation& output) noexcept
{
    return preparePresentationData(source, mapping, nullptr, output);
}
Status Renderer::PrepareLightingPresentation(rhi::TextureHandle source,
                                             const ViewMapping& mapping,
                                             const LightingOutput& lighting,
                                             Presentation& output) noexcept
{
    return preparePresentationData(source, mapping, &lighting, output);
}
Status Renderer::PrepareSdrPresentation(rhi::TextureHandle source,
                                        const ViewMapping& mapping,
                                        PresentationTransfer transfer,
                                        rhi::RasterTarget target,
                                        Presentation& outPresentation) noexcept
{
    if ((transfer != PresentationTransfer::Linear && transfer != PresentationTransfer::Srgb) ||
        (target != rhi::RasterTarget::Surface && target != rhi::RasterTarget::Rgba8Unorm &&
         target != rhi::RasterTarget::Rgba8Srgb))
    {
        return Status::InvalidDescription;
    }
    return preparePresentationData(source, mapping, nullptr, outPresentation, &transfer, target);
}
Status Renderer::preparePresentationData(rhi::TextureHandle source,
                                         const ViewMapping& mapping,
                                         const LightingOutput* lightingOrNull,
                                         Presentation& outPresentation,
                                         const PresentationTransfer* transferOrNull,
                                         rhi::RasterTarget target) noexcept
{
    if (mState.Get() == nullptr || mState->ViewsSetup != Status::Ready)
    {
        return Status::NotReady;
    }
    if (Access::Owner(outPresentation) != 0)
    {
        return Status::InvalidState;
    }
    State& s = *mState;
    if (lightingOrNull != nullptr && s.LightingSetup != Status::Ready)
    {
        return Status::NotReady;
    }
    if (lightingOrNull != nullptr &&
        (math::IsFinite(lightingOrNull->Exposure) == false || lightingOrNull->Exposure < MIN_EXPOSURE ||
         lightingOrNull->Exposure > MAX_EXPOSURE || lightingOrNull->Antialiasing > SpatialAntialiasing::Balanced))
    {
        return Status::InvalidDescription;
    }
    ViewMapping resolved;
    auto status =
        ResolveViewMapping(mapping.Screen, mapping.Region, mapping.DrawableWidth, mapping.DrawableHeight, resolved);
    if (status != Status::Ready)
    {
        return status;
    }
    rhi::TextureDescription description;
    status = rhi::GetTextureDescription(s.Device, source, description);
    if (status != Status::Ready)
    {
        return status;
    }
    const bool isSdr = transferOrNull != nullptr;
    const bool canSampleFloat =
        lightingOrNull != nullptr || (isSdr == true && *transferOrNull == PresentationTransfer::Linear);
    if (description.Attachment == false ||
        (description.Format != rhi::RasterFormat::Rgba8Unorm &&
         (canSampleFloat == false || description.Format != rhi::RasterFormat::Rgba16Float)))
    {
        return Status::Unsupported;
    }
    // Logical dimensions define the sampled image's aspect. Rendering resolution is independent.
    if (static_cast<float64>(description.Width) * static_cast<float64>(resolved.Screen.Height) !=
        static_cast<float64>(description.Height) * static_cast<float64>(resolved.Screen.Width))
    {
        return Status::InvalidDescription;
    }
    usize index = 0;
    status = FreeSlot(s.Presentations, index);
    if (status != Status::Ready)
    {
        return status;
    }
    if (isSdr == true)
    {
        const Status pipeline = s.SdrPresentation.Prepare(s.Device, target);
        if (Accepted(pipeline) == false)
        {
            return pipeline;
        }
    }
    auto& p = s.Presentations[index];
    p.Mapping = resolved;
    p.Lighting = lightingOrNull != nullptr;
    p.Encode = lightingOrNull != nullptr && lightingOrNull->Encode;
    p.IsSdr = isSdr;
    p.SdrTarget = target;
    p.Phase = 0;
    p.Setup = Status::Pending;
    const auto sx = resolved.ClipTransform.At(0, 0), sy = resolved.ClipTransform.At(1, 1);
    const math::Vector4 vertices[]{{-sx, -sy, 0, 1}, {sx, -sy, 1, 1}, {sx, sy, 1, 0}, {-sx, sy, 0, 0}};
    status = rhi::CreateBuffer(s.Device,
                               {rhi::BufferRole::Vertex, sizeof(vertices)},
                               {reinterpret_cast<const uint8*>(vertices), sizeof(vertices)},
                               p.Vertices);
    if (Accepted(status))
    {
        status = rhi::CreateTextureView(s.Device, source, p.Texture);
    }
    if (Accepted(status) == true && (lightingOrNull != nullptr || isSdr == true))
    {
        for (usize mode = 0; mode < 2 && Accepted(status) == true; ++mode)
        {
            math::Vector4 parameters;
            if (isSdr == true)
            {
                // The two snapshots match UNORM and sRGB writes, respectively.
                parameters = {mode == 0 && *transferOrNull == PresentationTransfer::Linear ? 1.0F : 0.0F,
                              mode != 0 && *transferOrNull == PresentationTransfer::Srgb ? 1.0F : 0.0F,
                              0,
                              0};
            }
            else
            {
                parameters = {lightingOrNull->Exposure,
                              lightingOrNull->ToneMap == true ? static_cast<float32>(lightingOrNull->Curve) : 0.0F,
                              mode != 0 && lightingOrNull->Encode == true ? 1.0F : 0.0F,
                              GetOutputFlags(*lightingOrNull)};
            }
            status = rhi::CreateBuffer(s.Device,
                                       {rhi::BufferRole::Uniform, sizeof(parameters)},
                                       {reinterpret_cast<const uint8*>(&parameters), sizeof(parameters)},
                                       p.OutputParameters[mode]);
        }
    }
    if (Accepted(status) == false)
    {
        for (rhi::BufferHandle& buffer : p.OutputParameters)
        {
            static_cast<void>(rhi::Destroy(s.Device, buffer));
        }
        static_cast<void>(rhi::Destroy(s.Device, p.Texture));
        static_cast<void>(rhi::Destroy(s.Device, p.Vertices));
        p.Texture = {};
        p.Vertices = {};
        return status;
    }
    p.Used = p.Owned = true;
    outPresentation = Access::Make<Presentation>({s.Owner, p.Generation, index});
    status = GetStatus(outPresentation);
    if (Accepted(status) == false)
    {
        static_cast<void>(Release(outPresentation));
    }
    return status;
}
Status Renderer::GetStatus(Presentation handle) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    auto& s = *mState;
    auto* p = Resolve(s.Presentations, s.Owner, handle);
    if (p == nullptr)
    {
        return Status::InvalidHandle;
    }
    if (p->Setup != Status::Pending)
    {
        return p->Setup;
    }
    auto status = rhi::GetStatus(s.Device, p->Vertices);
    if (status == Status::Ready)
    {
        status = rhi::GetStatus(s.Device, p->Texture);
    }
    if (status != Status::Ready)
    {
        if (status != Status::Pending)
        {
            p->Setup = status;
        }
        return status;
    }
    if (p->IsSdr == true)
    {
        status = s.SdrPresentation.Prepare(s.Device, p->SdrTarget);
        if (status != Status::Ready)
        {
            if (status != Status::Pending)
            {
                p->Setup = status;
            }
            return status;
        }
    }
    if (p->Lighting == true || p->IsSdr == true)
    {
        for (usize mode = 0; mode < 2; ++mode)
        {
            status = rhi::GetStatus(s.Device, p->OutputParameters[mode]);
            if (status != Status::Ready)
            {
                if (status != Status::Pending)
                {
                    p->Setup = status;
                }
                return status;
            }
        }
        while (p->Phase < 2)
        {
            const usize mode = p->Phase;
            if (p->IsSdr == true)
            {
                status = s.SdrPresentation.Bind(s.Device,
                                                p->Texture,
                                                s.CompositeSampler,
                                                p->OutputParameters[mode],
                                                p->OutputBindings[mode]);
            }
            else
            {
                const rhi::RasterBindingResource resources[]{
                    {0, p->OutputParameters[mode], 0, sizeof(math::Vector4), {}, {}},
                    {1, {}, 0, 0, p->Texture, {}},
                    {2, {}, 0, 0, {}, s.CompositeSampler}};
                status = rhi::CreateBindingSet(s.Device, s.OutputLayout, resources, p->OutputBindings[mode]);
            }
            if (Accepted(status) == false)
            {
                return p->Setup = status;
            }
            ++p->Phase;
            if (status == Status::Pending)
            {
                return status;
            }
        }
        for (auto set : p->OutputBindings)
        {
            status = rhi::GetStatus(s.Device, set);
            if (status != Status::Ready)
            {
                if (status != Status::Pending)
                {
                    p->Setup = status;
                }
                return status;
            }
        }
    }
    else
    {
        if (p->Phase == 0)
        {
            const rhi::RasterBindingResource resources[]{
                { .Binding = composite_slots::IMAGE, .Texture = p->Texture },
                { .Binding = composite_slots::IMAGE_SAMPLER, .Sampler = s.CompositeSampler },
            };
            status = rhi::CreateBindingSet(s.Device, s.CompositeLayout, resources, p->Bindings);
            if (Accepted(status) == false)
            {
                return p->Setup = status;
            }
            p->Phase = 1;
        }
        status = rhi::GetStatus(s.Device, p->Bindings);
    }
    if (status != Status::Pending)
    {
        p->Setup = status;
    }
    return status;
}
Status Renderer::DrawPresentation(Presentation handle) noexcept
{
    return DrawPresentation(handle, { .ColorLoad = rhi::RasterLoad::Load });
}

Status Renderer::DrawPresentation(Presentation handle, const rhi::RasterPassDescription& description) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    State& state = *mState;
    const State::PresentationRecord* presentationOrNull = Resolve(state.Presentations, state.Owner, handle);
    if (presentationOrNull == nullptr)
    {
        return Status::InvalidHandle;
    }
    const State::PresentationRecord& presentation = *presentationOrNull;
    const bool isSurface = rhi::IsNull(description.Color);
    if (presentation.Lighting == true || description.ColorCount != 0 ||
        isSurface != (presentation.SdrTarget == rhi::RasterTarget::Surface))
    {
        return Status::InvalidDescription;
    }
    if (presentation.Setup != Status::Ready)
    {
        return presentation.Setup == Status::Pending ? Status::NotReady : presentation.Setup;
    }
    const rhi::FrameInfo frame = rhi::GetFrameInfo();
    if (frame.Width == 0 || frame.Height == 0)
    {
        return Status::InvalidState;
    }

    uint32 width = frame.Width;
    uint32 height = frame.Height;
    bool hasSrgbAttachment = frame.Encoding == rhi::SurfaceEncoding::Srgb;
    if (isSurface == false)
    {
        rhi::TextureDescription destination;
        const Status status = rhi::GetTextureDescription(state.Device, description.Color, destination);
        if (status != Status::Ready)
        {
            return status;
        }
        hasSrgbAttachment = presentation.SdrTarget == rhi::RasterTarget::Rgba8Srgb;
        const rhi::RasterFormat expectedFormat =
            hasSrgbAttachment == true ? rhi::RasterFormat::Rgba8Srgb : rhi::RasterFormat::Rgba8Unorm;
        if (destination.Attachment == false || destination.Format != expectedFormat || destination.SampleCount != 1)
        {
            return Status::InvalidDescription;
        }
        width = destination.Width;
        height = destination.Height;
    }
    if (width != presentation.Mapping.DrawableWidth || height != presentation.Mapping.DrawableHeight)
    {
        return Status::NotReady;
    }

    rhi::RasterPassDescription pass = description;
    pass.Viewport = presentation.Mapping.Viewport;
    pass.Scissor = presentation.Mapping.Region;
    pass.UseViewport = pass.UseScissor = true;
    const Status status = rhi::BeginRasterPass(state.Device, pass);
    if (status != Status::Ready)
    {
        return status;
    }
    constexpr usize VERTEX_COUNT = 4;
    constexpr usize INDEX_COUNT = 6;
    const rhi::RasterVertexSlice vertices[]{{presentation.Vertices, 0, VERTEX_COUNT * sizeof(math::Vector4)}};
    const rhi::RasterPipelineHandle pipeline =
        presentation.IsSdr == true ? state.SdrPresentation.GetPipeline(presentation.SdrTarget) : state.Composite;
    const rhi::BindingSetHandle bindings = presentation.IsSdr == true
                                               ? presentation.OutputBindings[hasSrgbAttachment == true ? 1 : 0]
                                               : presentation.Bindings;
    return rhi::DrawIndexed(state.Device,
                            {pipeline, bindings, vertices, state.CompositeIndices, 0, INDEX_COUNT, VERTEX_COUNT});
}
Status Renderer::DrawLightingPresentation(Presentation handle, const rhi::RasterPassDescription& description) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    auto& s = *mState;
    const auto* p = Resolve(s.Presentations, s.Owner, handle);
    if (p == nullptr)
    {
        return Status::InvalidHandle;
    }
    if (p->Lighting == false)
    {
        return Status::InvalidDescription;
    }
    if (p->Setup != Status::Ready)
    {
        return p->Setup == Status::Pending ? Status::NotReady : p->Setup;
    }
    const auto frame = rhi::GetFrameInfo();
    if (frame.Width == 0 || frame.Height == 0)
    {
        return Status::InvalidState;
    }
    const bool surface = rhi::IsNull(description.Color);
    uint32 width = frame.Width, height = frame.Height;
    if (surface == false)
    {
        rhi::TextureDescription target;
        const auto status = rhi::GetTextureDescription(s.Device, description.Color, target);
        if (status != Status::Ready)
        {
            return status;
        }
        if (target.Attachment == false || target.Format != rhi::RasterFormat::Rgba8Unorm)
        {
            return Status::Unsupported;
        }
        width = target.Width;
        height = target.Height;
    }
    if (width != p->Mapping.DrawableWidth || height != p->Mapping.DrawableHeight)
    {
        return Status::NotReady;
    }
    auto pass = description;
    pass.UseViewport = pass.UseScissor = true;
    pass.Viewport = p->Mapping.Viewport;
    pass.Scissor = p->Mapping.Region;
    const auto status = rhi::BeginRasterPass(s.Device, pass);
    if (status != Status::Ready)
    {
        return status;
    }
    const usize mode = p->Encode && (surface == false || frame.Encoding == rhi::SurfaceEncoding::Unorm) ? 1U : 0U;
    const rhi::RasterVertexSlice vertices[]{{p->Vertices, 0, 4 * sizeof(math::Vector4)}};
    return rhi::DrawIndexed(
        s.Device,
        {s.OutputPipelines[surface ? 0 : 1], p->OutputBindings[mode], vertices, s.CompositeIndices, 0, 6, 4});
}
Status Renderer::Release(Presentation& handle) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    auto* p = Resolve(mState->Presentations, mState->Owner, handle);
    if (p == nullptr)
    {
        return Status::InvalidHandle;
    }
    mState->DropPresentation(*p);
    handle = {};
    return Status::Ready;
}

Status Renderer::PrewarmMaterialProgram(const rhi::RasterShaderDescription& vertex,
                                        const rhi::RasterShaderDescription& fragment,
                                        MaterialProgram& output) noexcept
{
    return prewarmProgram(vertex, fragment, nullptr, output);
}
Status Renderer::PrewarmLitProgram(const rhi::RasterShaderDescription& vertex,
                                   const rhi::RasterShaderDescription& fragment,
                                   const rhi::RasterShaderDescription& shadowFragment,
                                   MaterialProgram& outProgram,
                                   const rhi::RasterShaderDescription* depthOrNull,
                                   rhi::RasterFillMode fillMode) noexcept
{
    return prewarmProgram(vertex, fragment, &shadowFragment, outProgram, depthOrNull, nullptr, nullptr, fillMode);
}
namespace
{
rhi::RasterBinding MakeSkinBinding(uint32 slot) noexcept
{
    rhi::RasterBinding binding;
    binding.Binding = slot;
    binding.Kind = rhi::RasterBindingKind::StorageRead;
    binding.Visibility = rhi::RasterVisibility::Vertex;
    binding.MinSize = sizeof(math::Vector4);
    return binding;
}
/// Whether a vertex stage declares exactly the influence and palette buffers of renderer_skinning.luslh.
template <typename Bindings>
bool AreSkinBindingsValid(const Bindings& bindings) noexcept
{
    uint32 found = 0;
    for (const rhi::RasterBinding& binding : bindings)
    {
        if (binding.Kind != rhi::RasterBindingKind::StorageRead ||
            binding.Visibility != rhi::RasterVisibility::Vertex || binding.MinSize != sizeof(math::Vector4))
        {
            return false;
        }
        found |= binding.Binding == LUDUS_SKIN_INFLUENCE_BINDING ? 1U
                 : binding.Binding == LUDUS_SKIN_PALETTE_BINDING ? 2U
                                                                 : 0U;
    }
    return bindings.GetSize() == SKIN_BINDING_COUNT && found == (1U << SKIN_BINDING_COUNT) - 1;
}
bool CanReadSkinBuffers(rhi::DeviceHandle device) noexcept
{
    rhi::DeviceInfo info;
    return rhi::GetDeviceInfo(device, info) == rhi::DeviceStatus::Ready &&
           info.Profile.RasterStorage.MaxVertexStorageBuffers >= SKIN_VERTEX_STORAGE_COUNT;
}
constexpr uint32 FOLIAGE_WIND_VERTEX_STORAGE_COUNT = 1;
rhi::RasterBinding MakeFoliageWindBinding() noexcept
{
    rhi::RasterBinding binding;
    binding.Binding = LUDUS_FOLIAGE_WIND_BINDING;
    binding.Kind = rhi::RasterBindingKind::StorageRead;
    binding.Visibility = rhi::RasterVisibility::Vertex;
    binding.MinSize = sizeof(math::Vector4);
    return binding;
}
template <typename Bindings>
bool AreFoliageWindBindingsValid(const Bindings& bindings) noexcept
{
    if (bindings.GetSize() != FOLIAGE_WIND_VERTEX_STORAGE_COUNT)
    {
        return false;
    }
    const rhi::RasterBinding& binding = bindings[0];
    return binding.Binding == LUDUS_FOLIAGE_WIND_BINDING && binding.Kind == rhi::RasterBindingKind::StorageRead &&
           binding.Visibility == rhi::RasterVisibility::Vertex && binding.MinSize == sizeof(math::Vector4);
}
bool CanReadFoliageWindBuffers(rhi::DeviceHandle device) noexcept
{
    rhi::DeviceInfo info;
    return rhi::GetDeviceInfo(device, info) == rhi::DeviceStatus::Ready &&
           info.Profile.RasterStorage.MaxVertexStorageBuffers >= FOLIAGE_WIND_VERTEX_STORAGE_COUNT;
}
usize GetFoliageWindStorageAlignment(rhi::DeviceHandle device) noexcept
{
    rhi::DeviceInfo info;
    if (rhi::GetDeviceInfo(device, info) == rhi::DeviceStatus::Ready &&
        info.Profile.Compute.StorageOffsetAlignment > sizeof(math::Vector4))
    {
        return info.Profile.Compute.StorageOffsetAlignment;
    }
    return sizeof(math::Vector4);
}
usize AlignUp(usize value, usize alignment) noexcept
{
    if (alignment <= 1)
    {
        return value;
    }
    const usize remainder = value % alignment;
    return remainder == 0 ? value : value + (alignment - remainder);
}
} // namespace
Status Renderer::prewarmProgram(const rhi::RasterShaderDescription& vertex,
                                const rhi::RasterShaderDescription& fragment,
                                const rhi::RasterShaderDescription* shadowOrNull,
                                MaterialProgram& outProgram,
                                const rhi::RasterShaderDescription* depthOrNull,
                                const rhi::RasterShaderDescription* gBufferOrNull,
                                const rhi::RasterShaderDescription* opaqueGBufferOrNull,
                                rhi::RasterFillMode fillMode) noexcept
{
    constexpr usize PLAIN_BINDING_COUNT = 3;
    constexpr usize CLUSTER_BINDING_COUNT = 8;
    constexpr usize AUTHORED_BINDING_COUNT = 3;
    constexpr usize LIT_BINDING_COUNT = 6;
    constexpr usize PLAIN_MEMBER_COUNT = 3;
    constexpr usize LIT_MEMBER_COUNT = FORWARD_HEADER_WORDS + 2;
    constexpr usize CLUSTER_MEMBER_COUNT = LIT_MEMBER_COUNT + CLUSTERED_GRID_ROWS;
    constexpr usize PLAIN_VERTEX_ATTRIBUTE_COUNT = 7;
    constexpr usize LIT_VERTEX_ATTRIBUTE_COUNT = 16;
    constexpr usize WORD_BYTES = sizeof(math::Vector4);
    const bool isLit = shadowOrNull != nullptr;
    if (static_cast<uint8>(fillMode) > static_cast<uint8>(rhi::RasterFillMode::Lines) ||
        (fillMode == rhi::RasterFillMode::Lines &&
         (isLit == false || gBufferOrNull != nullptr || opaqueGBufferOrNull != nullptr)))
    {
        return Status::InvalidDescription;
    }
    if (depthOrNull != nullptr &&
        (shadowOrNull == nullptr || depthOrNull->Artifact.Stage != rhi::ShaderStage::Fragment ||
         depthOrNull->Inputs.IsEmpty() == false || depthOrNull->Bindings.IsEmpty() == false ||
         depthOrNull->UniformMembers.IsEmpty() == false))
    {
        return Status::InvalidDescription;
    }
    const bool isFoliageWind =
        vertex.Bindings.IsEmpty() == false && AreFoliageWindBindingsValid(vertex.Bindings) == true;
    const bool isSkinned = vertex.Bindings.IsEmpty() == false && isFoliageWind == false;
    if (isSkinned == true && (isLit == false || AreSkinBindingsValid(vertex.Bindings) == false))
    {
        return Status::InvalidDescription;
    }
    bool hasSurfaceMapProfile = false;
    bool hasAuthoredProfile = false;
    for (const rhi::RasterUniformMember& member : fragment.UniformMembers)
    {
        hasSurfaceMapProfile = hasSurfaceMapProfile || member.Name == "SurfaceMap";
        hasAuthoredProfile = hasAuthoredProfile || member.Name == "Authored";
    }
    if (hasSurfaceMapProfile == true && isLit == false)
    {
        return Status::InvalidDescription;
    }
    const bool isClustered =
        isLit == true &&
        fragment.Bindings.GetSize() ==
            (hasAuthoredProfile == true ? CLUSTER_BINDING_COUNT + AUTHORED_BINDING_COUNT : CLUSTER_BINDING_COUNT);
    if (gBufferOrNull != nullptr && (isClustered == false || hasAuthoredProfile == false || depthOrNull == nullptr ||
                                     gBufferOrNull->Artifact.Stage != rhi::ShaderStage::Fragment))
    {
        return Status::InvalidDescription;
    }
    if (opaqueGBufferOrNull != nullptr &&
        (gBufferOrNull == nullptr || opaqueGBufferOrNull->Artifact.Stage != rhi::ShaderStage::Fragment))
    {
        return Status::InvalidDescription;
    }
    const usize bindingCount = (isClustered == true ? CLUSTER_BINDING_COUNT
                                : isLit == true     ? LIT_BINDING_COUNT + (hasSurfaceMapProfile == true ? 1 : 0)
                                                    : PLAIN_BINDING_COUNT) +
                               (hasAuthoredProfile == true ? AUTHORED_BINDING_COUNT : 0);
    const bool isBakeBindingOmitted = isLit == true && isClustered == false && hasAuthoredProfile == true &&
                                      fragment.Bindings.GetSize() == bindingCount - 1;
    const usize actualBindingCount = bindingCount - (isBakeBindingOmitted == true ? 1 : 0);
    const usize memberCount = (isClustered == true ? CLUSTER_MEMBER_COUNT
                               : isLit == true     ? LIT_MEMBER_COUNT
                                                   : PLAIN_MEMBER_COUNT) +
                              (hasSurfaceMapProfile ? 1U : 0U) + (hasAuthoredProfile ? AUTHORED_MEMBER_COUNT : 0U);
    if (mState.Get() == nullptr || mState->Setup != Status::Ready ||
        (isLit == true && mState->LightingSetup != Status::Ready))
    {
        return Status::NotReady;
    }
    if (Access::Owner(outProgram) != 0)
    {
        return Status::InvalidState;
    }
    if (vertex.Artifact.Stage != rhi::ShaderStage::Vertex || fragment.Artifact.Stage != rhi::ShaderStage::Fragment ||
        vertex.Inputs.GetSize() != (isLit == true ? LIT_VERTEX_ATTRIBUTE_COUNT : PLAIN_VERTEX_ATTRIBUTE_COUNT) ||
        vertex.UniformMembers.IsEmpty() == false || fragment.Inputs.IsEmpty() == false ||
        fragment.Bindings.GetSize() != actualBindingCount || fragment.UniformMembers.GetSize() != memberCount)
    {
        return Status::InvalidDescription;
    }
    for (usize i = 0; i < (isLit == true ? LIT_VERTEX_ATTRIBUTE_COUNT : PLAIN_VERTEX_ATTRIBUTE_COUNT); ++i)
    {
        const rhi::RasterVertexFormat format = (hasAuthoredProfile && i == 13) ? rhi::RasterVertexFormat::Float2
                                               : (i == 0 || i == 7)            ? rhi::RasterVertexFormat::Float3
                                               : (i == 6 || i == 15)           ? rhi::RasterVertexFormat::Float2
                                                                               : rhi::RasterVertexFormat::Float4;
        if (vertex.Inputs[i].Location != i || vertex.Inputs[i].Format != format)
        {
            return Status::InvalidDescription;
        }
    }
    const usize byteSize = (isClustered == true ? CLUSTER_BYTES
                            : isLit == true     ? LIT_BYTES
                                                : PLAIN_MEMBER_COUNT * WORD_BYTES) +
                           (hasSurfaceMapProfile == true ? WORD_BYTES : 0) +
                           (hasAuthoredProfile ? AUTHORED_PARAMETER_BYTES : 0U);
    rhi::RasterBinding expected[]{
        {0, rhi::RasterBindingKind::UniformBuffer, rhi::RasterVisibility::Fragment, byteSize},
        {1, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
        {2, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0},
        {3, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
        {4, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
        {5, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0},
        {6, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
        {7,
         hasSurfaceMapProfile ? rhi::RasterBindingKind::Texture2D : rhi::RasterBindingKind::Sampler,
         rhi::RasterVisibility::Fragment,
         0},
        {8, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
        {9, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0},
        {10, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0}};
    for (usize i = 0; i < bindingCount; ++i)
    {
        if (isBakeBindingOmitted == true && i == BAKE_TEXTURE_BINDING)
        {
            continue;
        }
        bool found = false;
        rhi::RasterBinding& required = expected[i];
        if (hasAuthoredProfile && i >= bindingCount - 3)
        {
            required.Kind = i == bindingCount - 2 ? rhi::RasterBindingKind::Sampler : rhi::RasterBindingKind::Texture2D;
        }
        for (const rhi::RasterBinding& binding : fragment.Bindings)
        {
            found |= binding.Binding == required.Binding && binding.Kind == required.Kind &&
                     binding.Visibility == required.Visibility && binding.MinSize == required.MinSize;
        }
        if (found == false)
        {
            return Status::InvalidDescription;
        }
    }
    const char* names[]{"Tint",
                        "UvTransform",
                        "Options",
                        "Pbr",
                        "Emission",
                        "EnvironmentIrradiance",
                        "EnvironmentRadiance",
                        "BakeScale",
                        "BakeUv",
                        "Lights",
                        "ShadowData",
                        "GridRows",
                        "GridMinimum",
                        "GridScale"};
    for (usize i = 0; i < (isClustered == true ? CLUSTER_MEMBER_COUNT
                           : isLit == true     ? LIT_MEMBER_COUNT
                                               : PLAIN_MEMBER_COUNT);
         ++i)
    {
        const usize offset = i == FORWARD_HEADER_WORDS + 1
                                 ? (isClustered == true ? CLUSTER_SHADOW_OFFSET : LIT_SHADOW_OFFSET)
                             : i == 11 ? CLUSTER_GRID_OFFSET
                             : i == 12 ? CLUSTER_GRID_OFFSET + 3 * sizeof(math::Vector4)
                             : i == 13 ? CLUSTER_GRID_OFFSET + 4 * sizeof(math::Vector4)
                                       : i * 16;
        const auto shape =
            i == 9 || i == 10 || i == 11 ? rhi::RasterUniformShape::Float4Array : rhi::RasterUniformShape::Float4;
        bool found = false;
        for (const auto& member : fragment.UniformMembers)
        {
            found |= member.Binding == 0 && member.Name == names[i] && member.Offset == offset && member.Shape == shape;
        }
        if (found == false)
        {
            return Status::InvalidDescription;
        }
    }
    if (hasSurfaceMapProfile)
    {
        bool hasSurfaceMap = false;
        for (const rhi::RasterUniformMember& member : fragment.UniformMembers)
        {
            hasSurfaceMap = hasSurfaceMap || (member.Binding == 0 && member.Name == "SurfaceMap" &&
                                              member.Offset == (isClustered == true ? CLUSTER_BYTES : LIT_BYTES) &&
                                              member.Shape == rhi::RasterUniformShape::Float4);
        }
        if (hasSurfaceMap == false)
        {
            return Status::InvalidDescription;
        }
    }
    if (hasAuthoredProfile == true)
    {
        const usize authoredOffset = (isClustered == true ? CLUSTER_BYTES : LIT_BYTES) + WORD_BYTES;
        constexpr usize HAIR_STRAND_WORD = 1 + internal::ENVIRONMENT_SH_COUNT;
        const StaticArray<const char*, AUTHORED_MEMBER_COUNT> authoredNames{
            {"Authored", "IrradianceSh", "HairStrand", "HairHighlights", "SkinScattering"}};
        const StaticArray<usize, AUTHORED_MEMBER_COUNT> authoredWords{
            {0, 1, HAIR_STRAND_WORD, HAIR_STRAND_WORD + 1, HAIR_STRAND_WORD + LUDUS_HAIR_CARD_PARAMETER_WORDS}};
        for (usize index = 0; index < AUTHORED_MEMBER_COUNT; ++index)
        {
            const rhi::RasterUniformShape shape =
                index == 1 ? rhi::RasterUniformShape::Float4Array : rhi::RasterUniformShape::Float4;
            bool found = false;
            for (const rhi::RasterUniformMember& member : fragment.UniformMembers)
            {
                found = found ||
                        (member.Binding == 0 && member.Name == authoredNames[index] &&
                         member.Offset == authoredOffset + authoredWords[index] * WORD_BYTES && member.Shape == shape);
            }
            if (found == false)
            {
                return Status::InvalidDescription;
            }
        }
    }
    if (isLit == true)
    {
        if (shadowOrNull->Artifact.Stage != rhi::ShaderStage::Fragment || shadowOrNull->Inputs.IsEmpty() == false ||
            shadowOrNull->Bindings.GetSize() != PLAIN_BINDING_COUNT ||
            shadowOrNull->UniformMembers.GetSize() != fragment.UniformMembers.GetSize())
        {
            return Status::InvalidDescription;
        }
        for (usize i = 0; i < 3; ++i)
        {
            bool found = false;
            for (const rhi::RasterBinding& binding : shadowOrNull->Bindings)
            {
                found |= binding.Binding == expected[i].Binding && binding.Kind == expected[i].Kind &&
                         binding.MinSize == expected[i].MinSize && binding.Visibility == expected[i].Visibility;
            }
            if (found == false)
            {
                return Status::InvalidDescription;
            }
        }
        for (const auto& expectedMember : fragment.UniformMembers)
        {
            bool found = false;
            for (const rhi::RasterUniformMember& member : shadowOrNull->UniformMembers)
            {
                found |= member.Binding == expectedMember.Binding && member.Name == expectedMember.Name &&
                         member.Offset == expectedMember.Offset && member.Shape == expectedMember.Shape;
            }
            if (found == false)
            {
                return Status::InvalidDescription;
            }
        }
        rhi::RasterCapabilities caps;
        const auto ready = rhi::GetRasterCapabilities(mState->Device, caps);
        if (ready != Status::Ready)
        {
            return ready;
        }
        if (caps.MaxVertexAttributes < LIT_VERTEX_ATTRIBUTE_COUNT || caps.MaxUniformRange < byteSize ||
            (fillMode == rhi::RasterFillMode::Lines && caps.HasLineFill == false))
        {
            return Status::Unsupported;
        }
        if (isSkinned == true && CanReadSkinBuffers(mState->Device) == false)
        {
            return Status::Unsupported;
        }
    }
    if (isFoliageWind == true && CanReadFoliageWindBuffers(mState->Device) == false)
    {
        return Status::Unsupported;
    }
    auto& s = *mState;
    usize slot = 0;
    auto status = FreeSlot(s.Programs, slot);
    if (status != Status::Ready)
    {
        return status;
    }
    auto& p = s.Programs[slot];
    p.Used = p.Owned = true;
    p.Lit = isLit;
    p.Clustered = isClustered;
    p.HasDepthPrepass = depthOrNull != nullptr;
    p.FillMode = fillMode;
    p.HasGBuffer = gBufferOrNull != nullptr;
    p.HasOpaqueGBuffer = opaqueGBufferOrNull != nullptr;
    p.HasSurfaceMapProfile = hasSurfaceMapProfile;
    p.HasAuthoredProfile = hasAuthoredProfile;
    p.IsBakeBindingOmitted = isBakeBindingOmitted;
    p.IsSkinned = isSkinned;
    p.IsFoliageWind = isFoliageWind;
    p.Hdr = isLit == true && s.Hdr;
    p.VariantCount = isLit == true && p.Hdr == false ? LDR_LIT_PROGRAM_VARIANT_COUNT : PROGRAM_VARIANT_COUNT;
    status = rhi::CreateRasterShader(s.Device, vertex, p.Vertex);
    if (Accepted(status))
    {
        status = rhi::CreateRasterShader(s.Device, fragment, p.Fragment);
    }
    if (Accepted(status) == true && isLit == true)
    {
        status = rhi::CreateRasterShader(s.Device, *shadowOrNull, p.ShadowFragment);
    }
    if (Accepted(status))
    {
        if (isBakeBindingOmitted == true)
        {
            for (usize index = BAKE_TEXTURE_BINDING; index < actualBindingCount; ++index)
            {
                expected[index] = expected[index + 1];
            }
        }
        StaticArray<rhi::RasterBinding, rhi::RASTER_BINDING_COUNT> layout;
        usize layoutCount = 0;
        for (; layoutCount < actualBindingCount; ++layoutCount)
        {
            layout[layoutCount] = expected[layoutCount];
        }
        if (isSkinned == true)
        {
            layout[layoutCount++] = MakeSkinBinding(LUDUS_SKIN_INFLUENCE_BINDING);
            layout[layoutCount++] = MakeSkinBinding(LUDUS_SKIN_PALETTE_BINDING);
        }
        else if (isFoliageWind == true)
        {
            layout[layoutCount++] = MakeFoliageWindBinding();
        }
        status = rhi::CreateBindingLayout(s.Device, {layout.GetData(), layoutCount}, p.Layout);
    }
    if (Accepted(status) == true && depthOrNull != nullptr)
    {
        status = rhi::CreateRasterShader(s.Device, *depthOrNull, p.DepthFragment);
    }
    if (Accepted(status) == true && gBufferOrNull != nullptr)
    {
        status = rhi::CreateRasterShader(s.Device, *gBufferOrNull, p.GBufferFragment);
    }
    if (Accepted(status) == true && opaqueGBufferOrNull != nullptr)
    {
        status = rhi::CreateRasterShader(s.Device, *opaqueGBufferOrNull, p.OpaqueGBufferFragment);
    }
    const uint8 white[]{255, 255, 255, 255};
    rhi::TextureDescription texture{1, 1, rhi::RasterFormat::Rgba8Unorm};
    texture.AsyncUpload = true;
    if (Accepted(status))
    {
        status = rhi::CreateTexture(s.Device, texture, {white, 4}, p.White);
    }
    if (Accepted(status) == false)
    {
        p.Owned = false;
        s.DropProgram(slot);
        return status;
    }
    const auto handle = Access::Make<MaterialProgram>({s.Owner, p.Generation, slot});
    status = GetStatus(handle);
    if (Accepted(status) == false)
    {
        p.Owned = false;
        s.DropProgram(slot);
        return status;
    }
    outProgram = handle;
    return status;
}
namespace
{
/// Append a pipeline handle, null when not yet created, while capacity remains.
void AppendPipeline(rhi::RasterPipelineHandle pipeline,
                    BorrowedView<rhi::RasterPipelineHandle> outPipelines,
                    usize& inoutCount) noexcept
{
    if (inoutCount < outPipelines.GetSize())
    {
        outPipelines[inoutCount++] = pipeline;
    }
}
} // namespace
usize Renderer::getStagePipelines(BorrowedView<rhi::RasterPipelineHandle> outPipelines) const noexcept
{
    if (mState.Get() == nullptr)
    {
        return 0;
    }
    const State& s = *mState;
    usize count = 0;
    for (const rhi::RasterPipelineHandle pipeline :
         {s.Opaque, s.Overlay, s.SurfaceReverse, s.TargetOpaque, s.TargetReverse, s.TargetOverlay})
    {
        AppendPipeline(pipeline, outPipelines, count);
    }
    return count;
}
usize Renderer::getProgramPipelines(MaterialProgram program,
                                    BorrowedView<rhi::RasterPipelineHandle> outPipelines) const noexcept
{
    if (mState.Get() == nullptr)
    {
        return 0;
    }
    State& s = *mState;
    const State::ProgramRecord* recordOrNull = Resolve(s.Programs, s.Owner, program);
    if (recordOrNull == nullptr)
    {
        return 0;
    }
    usize count = 0;
    for (const rhi::RasterPipelineHandle pipeline : recordOrNull->Pipelines)
    {
        AppendPipeline(pipeline, outPipelines, count);
    }
    AppendPipeline(recordOrNull->ShadowPipeline, outPipelines, count);
    for (const rhi::RasterPipelineHandle pipeline : recordOrNull->DepthPipelines)
    {
        AppendPipeline(pipeline, outPipelines, count);
    }
    for (const rhi::RasterPipelineHandle pipeline : recordOrNull->MaskedDepthPipelines)
    {
        AppendPipeline(pipeline, outPipelines, count);
    }
    for (const rhi::RasterPipelineHandle pipeline : recordOrNull->GBufferPipelines)
    {
        AppendPipeline(pipeline, outPipelines, count);
    }
    for (const rhi::RasterPipelineHandle pipeline : recordOrNull->OpaqueGBufferPipelines)
    {
        AppendPipeline(pipeline, outPipelines, count);
    }
    return count;
}
Status Renderer::GetStatus(MaterialProgram handle) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    auto& s = *mState;
    auto* p = Resolve(s.Programs, s.Owner, handle);
    if (p == nullptr)
    {
        return Status::InvalidHandle;
    }
    rhi::RasterCapabilities caps;
    const auto device = rhi::GetRasterCapabilities(s.Device, caps);
    if (device != Status::Ready)
    {
        return device;
    }
    if (p->Setup != Status::Pending)
    {
        return p->Setup;
    }
    const Status prerequisites[]{rhi::GetStatus(s.Device, p->Vertex),
                                 rhi::GetStatus(s.Device, p->Fragment),
                                 rhi::GetStatus(s.Device, p->Layout),
                                 rhi::GetStatus(s.Device, p->White)};
    for (auto ready : prerequisites)
    {
        if (ready != Status::Ready)
        {
            if (ready != Status::Pending)
            {
                p->Setup = ready;
            }
            return ready;
        }
    }
    if (p->Lit)
    {
        const auto shadow = rhi::GetStatus(s.Device, p->ShadowFragment);
        if (shadow != Status::Ready)
        {
            return shadow;
        }
    }
    // Thanks to Khronos, "Pipeline Cache", Vulkan Guide (Pipeline Cache chapter),
    // https://docs.vulkan.org/guide/latest/pipeline_cache.html: make expensive
    // driver creation a prewarm obligation. We reuse R2's field-comparing cache;
    // no persisted driver blob or unbounded permutation cache is introduced.
    const StaticArray<rhi::RasterVertexStream, FLAT_STREAM_COUNT>& streams = FLAT_STREAMS;
    rhi::RasterVertexAttribute attributes[]{{0, 0, 0, rhi::RasterVertexFormat::Float3},
                                            {1, 1, 0, rhi::RasterVertexFormat::Float4},
                                            {2, 1, 16, rhi::RasterVertexFormat::Float4},
                                            {3, 1, 32, rhi::RasterVertexFormat::Float4},
                                            {4, 1, 48, rhi::RasterVertexFormat::Float4},
                                            {5, 1, 64, rhi::RasterVertexFormat::Float4},
                                            {6, 0, 12, rhi::RasterVertexFormat::Float2},
                                            {7, 0, 20, rhi::RasterVertexFormat::Float3},
                                            {8, 1, 80, rhi::RasterVertexFormat::Float4},
                                            {9, 1, 96, rhi::RasterVertexFormat::Float4},
                                            {10, 1, 112, rhi::RasterVertexFormat::Float4},
                                            {11, 1, 128, rhi::RasterVertexFormat::Float4},
                                            {12, 1, 144, rhi::RasterVertexFormat::Float4},
                                            {13, 1, 160, rhi::RasterVertexFormat::Float4},
                                            {14, 1, 176, rhi::RasterVertexFormat::Float4},
                                            {15, 0, 32, rhi::RasterVertexFormat::Float2}};
    if (p->HasAuthoredProfile == true)
    {
        attributes[11] = {11, 0, LUDUS_AUTHORED_TANGENT_OFFSET, rhi::RasterVertexFormat::Float4};
        attributes[12] = {12, 0, LUDUS_AUTHORED_COLOR_OFFSET, rhi::RasterVertexFormat::Float4};
        attributes[13] = {13, 0, LUDUS_AUTHORED_UV1_OFFSET, rhi::RasterVertexFormat::Float2};
    }
    constexpr uint32 GBUFFER_PIPELINE_COUNT = static_cast<uint32>(State::ProgramRecord::GBUFFER_PIPELINE_COUNT);
    const uint32 gBufferPhaseCount = (p->HasGBuffer == true ? GBUFFER_PIPELINE_COUNT : 0U) +
                                     (p->HasOpaqueGBuffer == true ? GBUFFER_PIPELINE_COUNT : 0U);
    const uint32 firstMaskedDepthPhase =
        p->VariantCount + (p->Lit == true ? 1U : 0U) +
        (p->HasDepthPrepass == true ? static_cast<uint32>(State::ProgramRecord::DEPTH_PIPELINE_COUNT) : 0U) +
        gBufferPhaseCount;
    const uint32 total =
        firstMaskedDepthPhase +
        (p->HasDepthPrepass == true ? static_cast<uint32>(State::ProgramRecord::DEPTH_PIPELINE_COUNT) : 0U);
    // G-buffer requests follow the conventional opaque prepass: alpha-tested pipelines, then opaque pipelines.
    // The reverse-Z opaque prepass follows them; the masked depth pair is appended to preserve earlier indices.
    const uint32 firstGBufferPhase = p->VariantCount + 2;
    const uint32 reverseDepthPhase = firstGBufferPhase + gBufferPhaseCount;
    const auto getGBufferPipeline = [p](uint32 gBufferIndex) noexcept -> rhi::RasterPipelineHandle& {
        return gBufferIndex < GBUFFER_PIPELINE_COUNT ? p->GBufferPipelines[gBufferIndex]
                                                     : p->OpaqueGBufferPipelines[gBufferIndex - GBUFFER_PIPELINE_COUNT];
    };
    while (p->Phase <= total)
    {
        if (p->Phase != 0)
        {
            const auto ready = rhi::GetStatus(s.Device, p->Requests[p->Phase - 1]);
            if (ready != Status::Ready)
            {
                if (ready != Status::Pending)
                {
                    p->Setup = ready;
                }
                return ready;
            }
            const Status acquired = rhi::GetRequestedPipeline(
                s.Device,
                p->Requests[p->Phase - 1],
                p->Phase > firstMaskedDepthPhase    ? p->MaskedDepthPipelines[p->Phase - 1 - firstMaskedDepthPhase]
                : p->Phase <= p->VariantCount       ? p->Pipelines[p->Phase - 1]
                : p->Phase == p->VariantCount + 1   ? p->ShadowPipeline
                : p->Phase == p->VariantCount + 2   ? p->DepthPipelines[0]
                : p->Phase == reverseDepthPhase + 1 ? p->DepthPipelines[1]
                                                    : getGBufferPipeline(p->Phase - 1 - firstGBufferPhase));
            if (acquired != Status::Ready)
            {
                return p->Setup = acquired;
            }
        }
        if (p->Phase == total)
        {
            return p->Setup = Status::Ready;
        }
        const auto variant = p->Phase % 3;
        rhi::RasterPipelineDescription description{p->Vertex,
                                                   p->Fragment,
                                                   p->Layout,
                                                   {streams.GetData(), streams.GetSize()},
                                                   {attributes, p->Lit ? 16U : 7U},
                                                   variant != 2,
                                                   variant == 2};
        description.Target = p->Lit ? (p->Phase < 3 ? rhi::RasterTarget::Rgba8Unorm : rhi::RasterTarget::Rgba16Float)
                                    : (p->Phase < 3 ? rhi::RasterTarget::Surface : rhi::RasterTarget::Rgba8Unorm);
        description.DepthWrite = variant != 2;
        description.DepthCompare = variant == 1 ? rhi::RasterDepthCompare::Greater : rhi::RasterDepthCompare::Less;
        description.FillMode = p->FillMode;
        // After a prepass the colour draw meets its own depth: the comparison must admit equality in both conventions.
        if (p->HasDepthPrepass == true && variant == 0)
        {
            description.DepthCompare = rhi::RasterDepthCompare::LessEqual;
        }
        if (p->HasDepthPrepass == true && variant == 1)
        {
            description.DepthCompare = rhi::RasterDepthCompare::GreaterEqual;
        }
        if (p->Lit && p->Phase == p->VariantCount)
        {
            description.Fragment = p->ShadowFragment;
            description.FillMode = rhi::RasterFillMode::Solid;
            description.Target = rhi::RasterTarget::Rgba8Unorm;
            description.Depth = description.DepthWrite = true;
            description.Blend = false;
            description.DepthCompare = rhi::RasterDepthCompare::Less;
        }
        if (p->HasDepthPrepass == true && (p->Phase == p->VariantCount + 1 || p->Phase == reverseDepthPhase))
        {
            const Status ready = rhi::GetStatus(s.Device, p->DepthFragment);
            if (ready != Status::Ready)
            {
                return ready;
            }
            description.Fragment = p->DepthFragment;
            description.ShouldWriteColor = false;
            description.Target = rhi::RasterTarget::Rgba8Unorm;
            description.Depth = true;
            description.DepthWrite = true;
            description.Blend = false;
            description.DepthCompare =
                p->Phase == reverseDepthPhase ? rhi::RasterDepthCompare::Greater : rhi::RasterDepthCompare::Less;
        }
        if (p->HasDepthPrepass == true && p->Phase >= firstMaskedDepthPhase)
        {
            // The shadow fragment already owns identical base-texture, cutoff and vertex-alpha coverage.
            // Retain the color vertex/instances, use raster depth, and disable its encoded shadow color output.
            const Status ready = rhi::GetStatus(s.Device, p->ShadowFragment);
            if (ready != Status::Ready)
            {
                return ready;
            }
            description.Fragment = p->ShadowFragment;
            description.ShouldWriteColor = false;
            description.Target = rhi::RasterTarget::Rgba8Unorm;
            description.Depth = true;
            description.DepthWrite = true;
            description.Blend = false;
            description.DepthCompare =
                p->Phase == firstMaskedDepthPhase ? rhi::RasterDepthCompare::Less : rhi::RasterDepthCompare::Greater;
        }
        if (p->HasGBuffer == true && p->Phase >= firstGBufferPhase && p->Phase < reverseDepthPhase)
        {
            const uint32 gBufferIndex = p->Phase - firstGBufferPhase;
            const rhi::RasterShaderHandle fragment =
                gBufferIndex < GBUFFER_PIPELINE_COUNT ? p->GBufferFragment : p->OpaqueGBufferFragment;
            const Status ready = rhi::GetStatus(s.Device, fragment);
            if (ready != Status::Ready)
            {
                return ready;
            }
            static constexpr StaticArray<rhi::RasterFormat, DEFERRED_TARGET_COUNT> FORMATS{
                {rhi::RasterFormat::Rgba16Float, rhi::RasterFormat::Rgba16Float, rhi::RasterFormat::Rgba16Float}};
            description.Fragment = fragment;
            description.FillMode = rhi::RasterFillMode::Solid;
            description.Target = rhi::RasterTarget::Rgba16Float;
            description.ColorFormats = {FORMATS.GetData(), FORMATS.GetSize()};
            description.Depth = true;
            description.DepthWrite = true;
            description.Blend = false;
            description.DepthCompare = gBufferIndex % GBUFFER_PIPELINE_COUNT == 0
                                           ? rhi::RasterDepthCompare::LessEqual
                                           : rhi::RasterDepthCompare::GreaterEqual;
        }
        const auto requested = rhi::RequestPipeline(s.Device, description, p->Requests[p->Phase]);
        if (Accepted(requested) == false)
        {
            return p->Setup = requested;
        }
        ++p->Phase;
        if (requested == Status::Pending)
        {
            return requested;
        }
    }
    return p->Setup;
}
Status Renderer::Release(MaterialProgram& handle) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    auto* p = Resolve(mState->Programs, mState->Owner, handle);
    if (p == nullptr)
    {
        return Status::InvalidHandle;
    }
    p->Owned = false;
    mState->DropProgram(Access::Slot(handle));
    handle = {};
    return Status::Ready;
}
Status Renderer::CreateMaterial(MaterialProgram program,
                                const MaterialDescription& description,
                                MaterialVersion& output) noexcept
{
    const math::Vector4 parameters[]{
        description.Tint,
        description.UvTransform,
        {description.AlphaCutoff, description.Lod, static_cast<float32>(description.Alpha), 0}};
    return CreateMaterialData(program,
                              description,
                              reinterpret_cast<const uint8*>(parameters),
                              sizeof(parameters),
                              nullptr,
                              output);
}
Status Renderer::CreateMaterialData(MaterialProgram program,
                                    const MaterialDescription& description,
                                    const uint8* bytes,
                                    usize size,
                                    const LitMaterialDescription* lighting,
                                    MaterialVersion& output,
                                    const LightClusters* clusters) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::NotReady;
    }
    if (Access::Owner(output) != 0)
    {
        return Status::InvalidState;
    }
    auto status = GetStatus(program);
    if (status != Status::Ready)
    {
        return status == Status::Pending ? Status::NotReady : status;
    }
    if (ValidColor(description.Tint) == false || math::IsFinite(description.UvTransform) == false ||
        static_cast<uint8>(description.Alpha) > 2 || math::IsFinite(description.AlphaCutoff) == false ||
        description.AlphaCutoff < 0 || description.AlphaCutoff > 1 ||
        (description.Alpha == MaterialAlpha::Opaque && description.Tint.W != 1))
    {
        return Status::InvalidDescription;
    }
    auto& s = *mState;
    if (s.Programs[Access::Slot(program)].Lit != (lighting != nullptr))
    {
        return Status::InvalidDescription;
    }
    const auto source =
        rhi::IsNull(description.Texture) ? s.Programs[Access::Slot(program)].White : description.Texture;
    rhi::TextureDescription texture;
    status = rhi::GetTextureDescription(s.Device, source, texture);
    if (status != Status::Ready)
    {
        return status;
    }
    if (texture.Format != rhi::RasterFormat::Rgba8Unorm && texture.Format != rhi::RasterFormat::Rgba8Srgb)
    {
        return Status::InvalidDescription;
    }
    if (math::IsFinite(description.Lod) == false ||
        (description.Lod != -1 &&
         (description.Lod < 0 || description.Lod > static_cast<float32>(texture.MipLevels - 1))))
    {
        return Status::InvalidDescription;
    }
    usize slot = 0;
    status = FreeSlot(s.Materials, slot);
    if (status != Status::Ready)
    {
        return status;
    }
    core::UniquePtr<internal::ReferenceSurfaceData> referenceSurface;
    if (s.Reference)
    {
        status = s.PrepareReferenceSurface(description, lighting, referenceSurface);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    auto& m = s.Materials[slot];
    if (referenceSurface)
    {
        s.Reference->CpuBytes += sizeof(internal::ReferenceSurfaceData);
    }
    m.Reference = core::Move(referenceSurface);
    m.Used = m.Owned = true;
    m.ProgramSlot = Access::Slot(program);
    m.Alpha = description.Alpha;
    ++s.Programs[m.ProgramSlot].References;
    m.Lit = lighting != nullptr;
    m.Clustered = clusters != nullptr;
    // createLitMaterial found the same slot for the parameters; nothing between changed the profiles.
    m.SkinProfile = lighting != nullptr ? s.FindSkinProfile(lighting->Scattering) : 0;
    m.ClearGlassIndex = 0;
    m.IsThinGlass = false;
    m.IsRasterWater = lighting != nullptr && m.Alpha == MaterialAlpha::Opaque && lighting->IsRasterWater == true;
    m.GlassReflectionRadiance = m.IsRasterWater == true ? lighting->EnvironmentRadiance : math::Vector3{};
    if (lighting != nullptr && m.IsRasterWater == false && m.Alpha == MaterialAlpha::Opaque &&
        content::scene_format::IsDielectricModel(lighting->Scattering.Model) == true)
    {
        m.ClearGlassIndex = lighting->Scattering.Eta[0];
        m.IsThinGlass = lighting->Scattering.Model == content::scene_format::MaterialModel::ThinDielectric;
        m.GlassReflectionRadiance = lighting->EnvironmentRadiance;
    }
    if (m.SkinProfile != 0)
    {
        State::SkinProfileRecord& profile = s.SkinProfiles[m.SkinProfile - 1];
        profile.Distance = {lighting->Scattering.K[0], lighting->Scattering.K[1], lighting->Scattering.K[2]};
        ++profile.References;
    }
    m.ParameterSize = size;
    if (lighting != nullptr)
    {
        m.EnvironmentOrNull = Access::GetEnvironment(lighting->EnvironmentOrNull);
        internal::RetainEnvironment(m.EnvironmentOrNull);
        m.Bake = lighting->Bake;
        m.HasBake = rhi::IsNull(lighting->Bake.Texture) == false;
        m.HasProbeVolume = rhi::IsNull(lighting->ProbeVolume.Texture) == false;
        if (Access::Owner(lighting->Shadows) != 0)
        {
            m.ShadowSlot = Access::Slot(lighting->Shadows);
            ++s.Shadows[m.ShadowSlot].References;
        }
    }
    status = rhi::CreateBuffer(s.Device, {rhi::BufferRole::Uniform, size}, {bytes, size}, m.Parameters);
    if (Accepted(status))
    {
        status = rhi::CreateSampler(s.Device, description.Sampler, m.Sampler);
    }
    if (Accepted(status))
    {
        status = rhi::CreateTextureView(s.Device, source, m.Texture);
    }
    if (Accepted(status) && lighting != nullptr)
    {
        const rhi::TextureHandle probeTexture = lighting->ProbeVolume.Texture;
        const rhi::TextureHandle bakeSource =
            m.HasBake == true ? lighting->Bake.Texture
                              : (rhi::IsNull(probeTexture) == false ? probeTexture : s.Programs[m.ProgramSlot].White);
        const auto shadowSource =
            m.ShadowSlot != NO_SHADOW ? s.Shadows[m.ShadowSlot].Texture : s.Programs[m.ProgramSlot].White;
        status = rhi::CreateTextureView(s.Device, bakeSource, m.BakeTexture);
        if (Accepted(status))
        {
            status = rhi::CreateTextureView(s.Device, shadowSource, m.ShadowTexture);
        }
        if (Accepted(status))
        {
            status = rhi::CreateSampler(s.Device, {}, m.ShadowSampler);
        }
    }
    if (Accepted(status) && lighting != nullptr && s.Programs[m.ProgramSlot].HasSurfaceMapProfile)
    {
        const rhi::TextureHandle mapSource =
            rhi::IsNull(lighting->SurfaceMap) ? s.Programs[m.ProgramSlot].White : lighting->SurfaceMap;
        status = rhi::CreateTextureView(s.Device, mapSource, m.SurfaceTexture);
    }
    if (Accepted(status) && lighting != nullptr && s.Programs[m.ProgramSlot].HasAuthoredProfile)
    {
        status = rhi::CreateTextureView(s.Device,
                                        m.EnvironmentOrNull != nullptr ? m.EnvironmentOrNull->Texture
                                                                       : s.Programs[m.ProgramSlot].White,
                                        m.EnvironmentTexture);
        if (Accepted(status))
        {
            // The emission slot carries a layered terrain's control image; the two maps are mutually exclusive.
            const rhi::TextureHandle emissionSource =
                rhi::IsNull(lighting->TerrainControlMap) == false ? lighting->TerrainControlMap : lighting->EmissionMap;
            status = rhi::CreateTextureView(s.Device,
                                            rhi::IsNull(emissionSource) == true ? s.Programs[m.ProgramSlot].White
                                                                                : emissionSource,
                                            m.EmissionTexture);
        }
    }
    if (Accepted(status) && clusters != nullptr)
    {
        status = rhi::CreateTexture(
            s.Device,
            {CLUSTER_TEXTURE_EXTENT, CLUSTER_TEXTURE_EXTENT, rhi::RasterFormat::Rgba8Unorm},
            {{clusters->Texels, sizeof(clusters->Texels)}, usize{CLUSTER_TEXTURE_EXTENT} * CLUSTER_TEXEL_BYTES},
            m.ClusterTexture);
    }
    if (Accepted(status) == false)
    {
        m.Owned = false;
        s.DropMaterial(slot);
        return status;
    }
    const auto handle = Access::Make<MaterialVersion>({s.Owner, m.Generation, slot});
    status = GetStatus(handle);
    if (Accepted(status) == false)
    {
        m.Owned = false;
        s.DropMaterial(slot);
        return status;
    }
    output = handle;
    return status;
}
usize Renderer::State::DescribeMaterialBindings(
    const MaterialRecord& material,
    StaticArray<rhi::RasterBindingResource, rhi::RASTER_BINDING_COUNT>& outResources) const noexcept
{
    const ProgramRecord& program = Programs[material.ProgramSlot];
    // Slots number every binding of the profile, including an omitted bake texture.
    uint32 slot = 0;
    usize count = 0;
    const auto addTexture = [&](rhi::TextureViewHandle texture) noexcept {
        outResources[count++] = {slot++, {}, 0, 0, texture, {}};
    };
    const auto addSampler = [&](rhi::SamplerHandle sampler) noexcept {
        outResources[count++] = {slot++, {}, 0, 0, {}, sampler};
    };
    outResources[count++] = {slot++, material.Parameters, 0, material.ParameterSize, {}, {}};
    addTexture(material.Texture);
    addSampler(material.Sampler);
    if (material.Lit == true)
    {
        if (program.IsBakeBindingOmitted == true)
        {
            ++slot;
        }
        else
        {
            addTexture(material.BakeTexture);
        }
        addTexture(material.ShadowTexture);
        addSampler(material.ShadowSampler);
        if (material.Clustered == true)
        {
            addTexture(material.ClusterView);
        }
        if (program.HasSurfaceMapProfile == true)
        {
            addTexture(material.SurfaceTexture);
        }
        else if (material.Clustered == true)
        {
            addSampler(material.ShadowSampler);
        }
    }
    if (program.HasAuthoredProfile == true)
    {
        addTexture(material.EnvironmentTexture);
        addSampler(material.EnvironmentOrNull != nullptr ? material.EnvironmentOrNull->Sampler : material.Sampler);
        addTexture(material.EmissionTexture);
    }
    return count;
}
Status Renderer::GetStatus(MaterialVersion handle) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    auto& s = *mState;
    auto* m = Resolve(s.Materials, s.Owner, handle);
    if (m == nullptr)
    {
        return Status::InvalidHandle;
    }
    rhi::RasterCapabilities caps;
    const auto device = rhi::GetRasterCapabilities(s.Device, caps);
    if (device != Status::Ready)
    {
        return device;
    }
    if (m->Setup != Status::Pending)
    {
        return m->Setup;
    }
    const Status prerequisites[]{rhi::GetStatus(s.Device, m->Parameters),
                                 rhi::GetStatus(s.Device, m->Sampler),
                                 rhi::GetStatus(s.Device, m->Texture)};
    for (auto ready : prerequisites)
    {
        if (ready != Status::Ready)
        {
            if (ready != Status::Pending)
            {
                m->Setup = ready;
            }
            return ready;
        }
    }
    if (m->Lit)
    {
        const Status extras[]{rhi::GetStatus(s.Device, m->BakeTexture),
                              rhi::GetStatus(s.Device, m->ShadowTexture),
                              rhi::GetStatus(s.Device, m->ShadowSampler)};
        for (auto ready : extras)
        {
            if (ready != Status::Ready)
            {
                if (ready != Status::Pending)
                {
                    m->Setup = ready;
                }
                return ready;
            }
        }
    }
    if (s.Programs[m->ProgramSlot].HasSurfaceMapProfile)
    {
        const Status ready = rhi::GetStatus(s.Device, m->SurfaceTexture);
        if (ready != Status::Ready)
        {
            if (ready != Status::Pending)
            {
                m->Setup = ready;
            }
            return ready;
        }
    }
    if (s.Programs[m->ProgramSlot].HasAuthoredProfile == true)
    {
        const Status ready = rhi::GetStatus(s.Device, m->EnvironmentTexture);
        if (ready != Status::Ready)
        {
            return ready;
        }
        const Status emissionReady = rhi::GetStatus(s.Device, m->EmissionTexture);
        if (emissionReady != Status::Ready)
        {
            return emissionReady;
        }
    }
    if (m->Clustered)
    {
        const auto texture = rhi::GetStatus(s.Device, m->ClusterTexture);
        if (texture != Status::Ready)
        {
            if (texture != Status::Pending)
            {
                m->Setup = texture;
            }
            return texture;
        }
        if (m->ClusterViewCreated == false)
        {
            const auto created = rhi::CreateTextureView(s.Device, m->ClusterTexture, m->ClusterView);
            m->ClusterViewCreated = Accepted(created);
            if (Accepted(created) == false)
            {
                return m->Setup = created;
            }
        }
        const auto ready = rhi::GetStatus(s.Device, m->ClusterView);
        if (ready != Status::Ready)
        {
            if (ready != Status::Pending)
            {
                m->Setup = ready;
            }
            return ready;
        }
    }
    if (s.Programs[m->ProgramSlot].IsSkinned == true || s.Programs[m->ProgramSlot].IsFoliageWind == true)
    {
        // The program's layout also names vertex storage buffers, so each snapshot item or packet binds them.
        return m->Setup = Status::Ready;
    }
    if (m->BindingCreated == false)
    {
        StaticArray<rhi::RasterBindingResource, rhi::RASTER_BINDING_COUNT> resources{};
        const usize bindingCount = s.DescribeMaterialBindings(*m, resources);
        const Status created = rhi::CreateBindingSet(s.Device,
                                                     s.Programs[m->ProgramSlot].Layout,
                                                     {resources.GetData(), bindingCount},
                                                     m->Bindings);
        if (Accepted(created) == false)
        {
            return m->Setup = created;
        }
        m->BindingCreated = true;
    }
    const auto ready = rhi::GetStatus(s.Device, m->Bindings);
    if (ready != Status::Pending)
    {
        m->Setup = ready;
    }
    return ready;
}
Status Renderer::PublishMaterial(MaterialVersion& candidate, MaterialVersion& current) noexcept
{
    if (mState.Get() == nullptr ||
        (Access::Owner(candidate) == Access::Owner(current) && Access::Slot(candidate) == Access::Slot(current) &&
         Access::Generation(candidate) == Access::Generation(current)))
    {
        return Status::InvalidHandle;
    }
    auto ready = GetStatus(candidate);
    if (ready != Status::Ready)
    {
        return ready == Status::Pending ? Status::NotReady : ready;
    }
    if (Access::Owner(current) != 0)
    {
        ready = Release(current);
        if (ready != Status::Ready)
        {
            return ready;
        }
    }
    current = candidate;
    candidate = {};
    return Status::Ready;
}
Status Renderer::Release(MaterialVersion& handle) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    auto* m = Resolve(mState->Materials, mState->Owner, handle);
    if (m == nullptr)
    {
        return Status::InvalidHandle;
    }
    m->Owned = false;
    mState->DropMaterial(Access::Slot(handle));
    handle = {};
    return Status::Ready;
}

usize Renderer::GetUniformBytes() const noexcept
{
    return mState.Get() != nullptr ? mState->FlatUniforms.CallerBytes : 0;
}
Status Renderer::CreateUniformSet(BorrowedView<const uint8> bytes, UniformSet& output) noexcept
{
    if (mState.Get() == nullptr || mState->Setup != Status::Ready)
    {
        return Status::NotReady;
    }
    if (Access::Owner(output) != 0)
    {
        return Status::InvalidState;
    }
    const Status admitted = RendererAdmission(mState->Device);
    if (admitted != Status::Ready)
    {
        return admitted;
    }
    internal::UniformSetIdentity identity;
    const Status created = mState->UniformSets.Create(mState->Device, mState->FlatUniforms, bytes, identity);
    if (Accepted(created) == false)
    {
        return created;
    }
    output = Access::Make<UniformSet>({mState->Owner, identity.Generation, identity.Slot});
    return created;
}
Status Renderer::GetStatus(UniformSet handle) noexcept
{
    if (mState.Get() == nullptr || Access::Owner(handle) != mState->Owner)
    {
        return Status::InvalidHandle;
    }
    return mState->UniformSets.GetStatus(mState->Device,
                                         mState->FlatUniforms,
                                         Access::Slot(handle),
                                         Access::Generation(handle));
}
Status Renderer::Release(UniformSet& handle) noexcept
{
    if (mState.Get() == nullptr || Access::Owner(handle) != mState->Owner ||
        mState->UniformSets.IsOwned(Access::Slot(handle), Access::Generation(handle)) == false)
    {
        return Status::InvalidHandle;
    }
    mState->UniformSets.Detach(mState->Device, Access::Slot(handle));
    handle = {};
    return Status::Ready;
}

Status Renderer::CreateMesh(const MeshDescription& description, Mesh& output) noexcept
{
    return createMesh(description, MeshUse::Fixed, output);
}
bool Renderer::canUpdateMeshes() const noexcept
{
    return mState.Get() != nullptr && mState->HasVisibilityInputs == false && mState->Reference.Get() == nullptr;
}
Status Renderer::createMesh(const MeshDescription& input, MeshUse use, Mesh& outMesh) noexcept
{
    if (mState.Get() == nullptr || mState->Setup != Status::Ready)
    {
        return Status::NotReady;
    }
    if (Access::Owner(outMesh) != 0)
    {
        return Status::InvalidState;
    }
    rhi::RasterCapabilities caps;
    auto status = rhi::GetRasterCapabilities(mState->Device, caps);
    if (status != Status::Ready)
    {
        return status;
    }
    constexpr usize MAX_MESH_ELEMENT_COUNT = ~uint32{0};
    const usize vertexLimit = math::Min(MAX_MESH_ELEMENT_COUNT, caps.MaxBufferSize / sizeof(Vertex));
    if (input.Positions == nullptr || input.Indices == nullptr || input.VertexCount == 0 || input.IndexCount == 0 ||
        input.IndexCount % TRIANGLE_INDEX_COUNT != 0 || input.VertexCount > vertexLimit ||
        input.IndexCount > MAX_MESH_ELEMENT_COUNT || input.IndexCount > caps.MaxBufferSize / sizeof(uint32))
    {
        return Status::InvalidDescription;
    }
    if (input.Tangents.IsValid() == false || input.Colors.IsValid() == false ||
        input.MaterialTexcoords1.IsValid() == false ||
        (input.Tangents.IsEmpty() == false && input.Tangents.GetSize() != input.VertexCount) ||
        (input.Colors.IsEmpty() == false && input.Colors.GetSize() != input.VertexCount) ||
        (input.MaterialTexcoords1.IsEmpty() == false && input.MaterialTexcoords1.GetSize() != input.VertexCount))
    {
        return Status::InvalidDescription;
    }
    if (input.Tangents.IsEmpty() == false && input.Normals == nullptr)
    {
        return Status::InvalidDescription;
    }
    const bool isSkinned = input.SkinInfluences.GetSize() != 0;
    if (input.SkinInfluences.IsValid() == false ||
        (isSkinned == true && input.SkinInfluences.GetSize() != input.VertexCount) ||
        isSkinned != (input.SkinPaletteSize != 0))
    {
        return Status::InvalidDescription;
    }
    if (isSkinned == true && PollComputeSkinning() == Status::Pending)
    {
        return Status::NotReady;
    }
    if (isSkinned == true && (mState->HasVisibilityInputs == true || mState->Reference.Get() != nullptr ||
                              CanReadSkinBuffers(mState->Device) == false))
    {
        return Status::Unsupported;
    }
    const internal::IndexRange allVertices{0, static_cast<uint32>(input.VertexCount)};
    if (internal::AreVerticesValid(input, allVertices) == false ||
        internal::AreIndicesValid(input, {0, static_cast<uint32>(input.IndexCount)}) == false)
    {
        return Status::InvalidDescription;
    }
    const math::Aabb3 bounds = internal::ComputePositionBounds(input.Positions, allVertices);
    usize slot = 0;
    status = FreeSlot(mState->MeshRecords, slot);
    if (status != Status::Ready)
    {
        return status;
    }
    auto& mesh = mState->MeshRecords[slot];
    foundation::Array<Vertex> vertices;
    if (vertices.TryResize(input.VertexCount) == false)
    {
        return Status::OutOfMemory;
    }
    internal::WriteVertices(input, allVertices, {vertices.GetData(), vertices.GetSize()});
    Array<internal::SkinInfluenceRecord> influences;
    Array<math::Aabb3> skinBounds;
    if (isSkinned == true)
    {
        status = internal::EncodeSkinInfluences(input.SkinInfluences,
                                                {input.Positions, input.VertexCount},
                                                input.SkinPaletteSize,
                                                influences,
                                                skinBounds);
        if (status != Status::Ready)
        {
            return status;
        }
        if (skinBounds.GetCapacity() * sizeof(math::Aabb3) > mState->Capacities.HostBytes - mState->HostBytes)
        {
            return Status::CapacityExceeded;
        }
    }
    core::UniquePtr<internal::ReferenceMeshData> referenceMesh;
    if (mState->Reference)
    {
        status = mState->PrepareReferenceMesh(input, vertices.GetData(), referenceMesh);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    Array<VisibilityVertex> visibilityVertices;
    Array<uint32> visibilityIndices;
    const bool hasVisibilityInputs = mState->HasVisibilityInputs;
    if (hasVisibilityInputs == true)
    {
        status = internal::ExpandVisibilityGeometry({input.Positions, input.VertexCount},
                                                    {input.Indices, input.IndexCount},
                                                    caps.MaxBufferSize,
                                                    visibilityVertices,
                                                    visibilityIndices);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    Array<uint32> terrainIndices;
    Array<uint32> repairedIndices;
    BorrowedView<const uint32> upload{input.Indices, input.IndexCount};
    internal::TerrainLevels levels;
    if (hasVisibilityInputs == true)
    {
        upload = visibilityIndices.AsView();
    }
    else if (input.Normals != nullptr && isSkinned == false && use == MeshUse::Fixed)
    {
        const usize indexLimit = math::Min(MAX_MESH_ELEMENT_COUNT, caps.MaxBufferSize / sizeof(uint32));
        levels = internal::BuildTerrainLevels({input.Positions, input.VertexCount}, upload, indexLimit, terrainIndices);
        if (levels.Cells != 0)
        {
            upload = terrainIndices.AsView();
        }
        status = internal::RepairTerrainNormals(upload, vertexLimit, vertices, repairedIndices);
        if (status != Status::Ready)
        {
            return status;
        }
        if (repairedIndices.IsEmpty() == false)
        {
            upload = repairedIndices.AsView();
        }
    }
    const usize vertexCount = vertices.GetSize();
    const bool hasRoom = use == MeshUse::Changing && isSkinned == false && canUpdateMeshes() == true;
    Array<uint32> roomyIndices;
    if (hasRoom == true)
    {
        const usize indexLimit = math::Min(MAX_MESH_ELEMENT_COUNT, caps.MaxBufferSize / sizeof(uint32));
        const usize indexCapacity = GetChangingCapacity(input.IndexCount, indexLimit);
        // The added elements only reserve memory: no draw reads past the counts.
        if (vertices.TryResize(GetChangingCapacity(vertexCount, vertexLimit)) == false ||
            roomyIndices.TryEnsureCapacity(indexCapacity) == false || roomyIndices.TryAddRange(upload) == false ||
            roomyIndices.TryResize(indexCapacity, 0) == false)
        {
            return Status::OutOfMemory;
        }
        upload = roomyIndices.AsView();
    }
    const usize vertexBytes =
        hasVisibilityInputs == true ? input.IndexCount * sizeof(VisibilityVertex) : vertices.GetSize() * sizeof(Vertex);
    const usize indexBytes = upload.GetSize() * sizeof(uint32);
    const uint8* vertexData = hasVisibilityInputs == true ? reinterpret_cast<const uint8*>(visibilityVertices.GetData())
                                                          : reinterpret_cast<const uint8*>(vertices.GetData());
    const uint32* indexData = upload.GetDataOrNull();
    status =
        rhi::CreateBuffer(mState->Device,
                          {isSkinned == true && mState->SkinPoses.HasCompute() == true ? rhi::BufferRole::StorageVertex
                                                                                       : rhi::BufferRole::Vertex,
                           vertexBytes},
                          {vertexData, vertexBytes},
                          mesh.Vertices);
    if (Accepted(status) == false)
    {
        return status;
    }
    auto second = rhi::CreateBuffer(mState->Device,
                                    {rhi::BufferRole::Index32, indexBytes},
                                    {reinterpret_cast<const uint8*>(indexData), indexBytes},
                                    mesh.Indices);
    if (Accepted(second) == false)
    {
        static_cast<void>(rhi::Destroy(mState->Device, mesh.Vertices));
        return second;
    }
    Status third = Status::Ready;
    if (isSkinned == true)
    {
        const usize influenceBytes = influences.GetSize() * sizeof(internal::SkinInfluenceRecord);
        third = rhi::CreateBuffer(mState->Device,
                                  {rhi::BufferRole::Storage, influenceBytes},
                                  {reinterpret_cast<const uint8*>(influences.GetData()), influenceBytes},
                                  mesh.Influences);
        if (Accepted(third) == false)
        {
            static_cast<void>(rhi::Destroy(mState->Device, mesh.Vertices));
            static_cast<void>(rhi::Destroy(mState->Device, mesh.Indices));
            return third;
        }
        mState->HostBytes += skinBounds.GetCapacity() * sizeof(math::Aabb3);
    }
    mesh.SkinBounds = Move(skinBounds);
    if (referenceMesh)
    {
        mState->Reference->CpuBytes += referenceMesh->CpuBytes;
    }
    mesh.Reference = core::Move(referenceMesh);
    mesh.Used = mesh.Owned = true;
    mesh.References = 0;
    mesh.VertexCount = static_cast<uint32>(hasVisibilityInputs == true ? input.IndexCount : vertexCount);
    mesh.VertexCapacity = hasRoom == true ? static_cast<uint32>(vertices.GetSize()) : 0;
    mesh.IndexCapacity = hasRoom == true ? static_cast<uint32>(roomyIndices.GetSize()) : 0;
    mesh.IndexCount = static_cast<uint32>(input.IndexCount);
    if (hasVisibilityInputs == false && input.Normals != nullptr && isSkinned == false)
    {
        internal::BuildBlockBounds(input.Positions,
                                   input.Indices,
                                   input.IndexCount,
                                   { .AvailableBytes = mState->Capacities.HostBytes - mState->HostBytes },
                                   mesh.Blocks);
        mState->HostBytes += mesh.Blocks.GetCapacity() * sizeof(math::Aabb3);
    }
    mesh.Levels = levels;
    mesh.Bounds = bounds;
    mesh.HasNormals = input.Normals != nullptr;
    outMesh = Access::Make<Mesh>({mState->Owner, mesh.Generation, slot});
    return status == Status::Pending || second == Status::Pending || third == Status::Pending ||
                   (mesh.Reference && mesh.Reference->NativeStatus == Status::Pending)
               ? Status::Pending
               : Status::Ready;
}
Status Renderer::updateMesh(const internal::MeshUpdate& update, Mesh& inoutMesh) noexcept
{
    if (mState.Get() == nullptr || mState->Setup != Status::Ready)
    {
        return Status::NotReady;
    }
    State::MeshRecord* meshOrNull = Resolve(mState->MeshRecords, mState->Owner, inoutMesh);
    if (meshOrNull == nullptr)
    {
        return Status::InvalidHandle;
    }
    State::MeshRecord& mesh = *meshOrNull;
    const MeshDescription& input = update.Geometry;
    if (mesh.VertexCapacity == 0 || mesh.Generation + 1 == LAST_ID)
    {
        return Status::Unsupported;
    }
    if (mesh.References != 0)
    {
        return Status::InvalidState;
    }
    if (input.VertexCount > mesh.VertexCapacity || input.IndexCount > mesh.IndexCapacity)
    {
        return Status::CapacityExceeded;
    }
    if (input.VertexCount < mesh.VertexCount || input.IndexCount == 0 || input.IndexCount % TRIANGLE_INDEX_COUNT != 0 ||
        input.Positions == nullptr || input.Indices == nullptr || input.Normals == nullptr)
    {
        return Status::InvalidDescription;
    }
    usize changedVertices = 0;
    for (const internal::IndexRange& run : update.Vertices)
    {
        if (run.First >= run.End || run.End > input.VertexCount || internal::AreVerticesValid(input, run) == false)
        {
            return Status::InvalidDescription;
        }
        changedVertices += run.End - run.First;
    }
    for (const internal::IndexRange& run : update.Indices)
    {
        if (run.First >= run.End || run.End > input.IndexCount || run.First % internal::INDICES_PER_BLOCK != 0 ||
            internal::AreIndicesValid(input, run) == false)
        {
            return Status::InvalidDescription;
        }
    }
    Array<Vertex> vertices;
    Array<rhi::BufferWrite> vertexWrites;
    Array<rhi::BufferWrite> indexWrites;
    if (vertices.TryResize(changedVertices) == false ||
        vertexWrites.TryEnsureCapacity(update.Vertices.GetSize()) == false ||
        indexWrites.TryEnsureCapacity(update.Indices.GetSize()) == false)
    {
        return Status::OutOfMemory;
    }
    usize written = 0;
    for (const internal::IndexRange& run : update.Vertices)
    {
        const usize count = run.End - run.First;
        Vertex* target = vertices.GetData() + written;
        internal::WriteVertices(input, run, {target, count});
        vertexWrites.Add(
            {run.First * sizeof(Vertex), {reinterpret_cast<const uint8*>(target), count * sizeof(Vertex)}});
        written += count;
    }
    for (const internal::IndexRange& run : update.Indices)
    {
        indexWrites.Add(
            {run.First * sizeof(uint32),
             {reinterpret_cast<const uint8*>(input.Indices + run.First), (run.End - run.First) * sizeof(uint32)}});
    }
    Status status = Status::Ready;
    if (vertexWrites.IsEmpty() == false)
    {
        status = rhi::WriteIdleBuffer(mState->Device, mesh.Vertices, vertexWrites.AsView());
        if (status == Status::InvalidState || status == Status::NotReady || status == Status::Unsupported)
        {
            return status;
        }
    }
    if (status == Status::Ready && indexWrites.IsEmpty() == false)
    {
        status = rhi::WriteIdleBuffer(mState->Device, mesh.Indices, indexWrites.AsView());
        if (vertexWrites.IsEmpty() == true &&
            (status == Status::InvalidState || status == Status::NotReady || status == Status::Unsupported))
        {
            return status;
        }
    }
    if (status != Status::Ready)
    {
        // The buffers now mix two contents.
        static_cast<void>(Release(inoutMesh));
        return status;
    }
    mesh.VertexCount = static_cast<uint32>(input.VertexCount);
    mesh.IndexCount = static_cast<uint32>(input.IndexCount);
    mesh.Bounds = update.BoundsMesh;
    mState->HostBytes -= mesh.Blocks.GetCapacity() * sizeof(math::Aabb3);
    internal::UpdateBlockBounds(update,
                                { .AvailableBytes = mState->Capacities.HostBytes - mState->HostBytes },
                                mesh.Blocks);
    mState->HostBytes += mesh.Blocks.GetCapacity() * sizeof(math::Aabb3);
    // Anything that remembers the earlier content by its handle must not match the new one.
    ++mesh.Generation;
    inoutMesh = Access::Make<Mesh>({mState->Owner, mesh.Generation, Access::Slot(inoutMesh)});
    return Status::Ready;
}
Status Renderer::GetStatus(Mesh handle) const noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    const auto* mesh = Resolve(mState->MeshRecords, mState->Owner, handle);
    if (mesh == nullptr)
    {
        return Status::InvalidHandle;
    }
    auto status = rhi::GetStatus(mState->Device, mesh->Vertices);
    if (status == Status::Ready)
    {
        status = rhi::GetStatus(mState->Device, mesh->Indices);
    }
    if (status == Status::Ready && mesh->IsSkinned() == true)
    {
        status = rhi::GetStatus(mState->Device, mesh->Influences);
    }
    if (status == Status::Ready && mesh->Reference && mesh->Reference->NativeStatus == Status::Pending)
    {
        status = rhi::GetStatus(mState->Device, mesh->Reference->Geometry);
    }
    return status;
}
Status Renderer::Release(Mesh& handle) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    auto* mesh = Resolve(mState->MeshRecords, mState->Owner, handle);
    if (mesh == nullptr)
    {
        return Status::InvalidHandle;
    }
    mesh->Owned = false;
    mState->DropMesh(Access::Slot(handle));
    handle = {};
    return Status::Ready;
}
Status Renderer::InitializeComputeSkinning(const rhi::RasterShaderDescription& kernel) noexcept
{
    if (mState.Get() == nullptr || mState->Setup != Status::Ready)
    {
        return Status::NotReady;
    }
    const Status admitted = RendererAdmission(mState->Device);
    if (admitted != Status::Ready)
    {
        return admitted;
    }
    for (const State::MeshRecord& mesh : mState->MeshRecords)
    {
        if (mesh.Used == true && mesh.IsSkinned() == true)
        {
            return Status::InvalidState;
        }
    }
    return mState->SkinPoses.InitializeCompute(mState->Device, kernel);
}
Status Renderer::PollComputeSkinning() noexcept
{
    return mState.Get() == nullptr ? Status::NotReady : mState->SkinPoses.PollCompute(mState->Device);
}
Status Renderer::EncodeSkinning(SkinPose pose, rhi::SurfaceHandle surface) noexcept
{
    if (mState.Get() == nullptr || Access::Owner(pose) != mState->Owner)
    {
        return Status::InvalidHandle;
    }
    return mState->SkinPoses.Encode(mState->Device, surface, {Access::Slot(pose), Access::Generation(pose)});
}
Status Renderer::CreateSkinPose(Mesh mesh, const SkinPoseDescription& description, SkinPose& outPose) noexcept
{
    if (mState.Get() == nullptr || mState->Setup != Status::Ready)
    {
        return Status::NotReady;
    }
    if (Access::Owner(outPose) != 0)
    {
        return Status::InvalidState;
    }
    const Status admitted = RendererAdmission(mState->Device);
    if (admitted != Status::Ready)
    {
        return admitted;
    }
    const Status ready = GetStatus(mesh);
    if (ready != Status::Ready)
    {
        return ready == Status::Pending ? Status::NotReady : ready;
    }
    const State::MeshRecord& record = mState->MeshRecords[Access::Slot(mesh)];
    if (record.IsSkinned() == false)
    {
        return Status::InvalidDescription;
    }
    const SkinPose previous = description.PreviousPose;
    const bool hasPrevious = Access::Owner(previous) != 0;
    if (hasPrevious == true && Access::Owner(previous) != mState->Owner)
    {
        return Status::InvalidHandle;
    }
    if (mState->SkinPoses.HasCompute() == true ? description.PreviousPalette.IsEmpty() == false : hasPrevious == true)
    {
        return Status::InvalidDescription;
    }
    const internal::SkinPoseMesh source
    {
        .Slot = Access::Slot(mesh),
        .Generation = record.Generation,
        .Influences = record.Influences,
        .InfluenceBytes = record.VertexCount * sizeof(internal::SkinInfluenceRecord),
        .EntryBounds = record.SkinBounds.AsView(),
        .Vertices = record.Vertices,
        .VertexBytes = record.VertexCount * sizeof(Vertex),
        .Previous = {Access::Slot(previous), Access::Generation(previous)},
        .HasPrevious = hasPrevious,
    };
    internal::SkinPoseIdentity identity;
    const Status created = mState->SkinPoses.Create(mState->Device, source, description, identity);
    if (Accepted(created) == true)
    {
        outPose = Access::MakeSkinPose({mState->Owner, identity.Generation, identity.Slot});
    }
    return created;
}
Status Renderer::GetStatus(SkinPose handle) noexcept
{
    if (mState.Get() == nullptr || Access::Owner(handle) != mState->Owner)
    {
        return Status::InvalidHandle;
    }
    return mState->SkinPoses.GetStatus(mState->Device, Access::Slot(handle), Access::Generation(handle));
}
Status Renderer::Release(SkinPose& inoutHandle) noexcept
{
    if (mState.Get() == nullptr || Access::Owner(inoutHandle) != mState->Owner ||
        mState->SkinPoses.IsOwned(Access::Slot(inoutHandle), Access::Generation(inoutHandle)) == false)
    {
        return Status::InvalidHandle;
    }
    mState->SkinPoses.Detach(mState->Device, Access::Slot(inoutHandle));
    inoutHandle = {};
    return Status::Ready;
}
Status Renderer::State::AdmitSkinnedItem(const SceneItem& item, Item& inoutItem) noexcept
{
    const StaticArray<Mesh, ITEM_LEVEL_COUNT> meshes{item.Geometry, item.LodGeometry};
    const StaticArray<SkinPose, ITEM_LEVEL_COUNT> poses{item.Skin, item.LodSkin};
    const bool isSkinned = MeshRecords[inoutItem.MeshSlot].IsSkinned();
    const bool hasSkinnedProgram = inoutItem.MaterialSlot != NO_MATERIAL &&
                                   Programs[Materials[inoutItem.MaterialSlot].ProgramSlot].IsSkinned == true;
    if (item.HasPreviousTransform == true && math::IsFinite(item.PreviousTransform) == false)
    {
        return Status::InvalidDescription;
    }
    // A mismatch would draw the bind pose or read a missing palette.
    if ((isSkinned == true && SkinPoses.HasCompute() == false) != hasSkinnedProgram ||
        (isSkinned == true && inoutItem.MaterialSlot == NO_MATERIAL))
    {
        return Status::InvalidDescription;
    }
    math::Aabb3 boundsWorld = math::EmptyAabb3();
    for (usize level = 0; level < ITEM_LEVEL_COUNT; ++level)
    {
        const bool hasLevel = Access::Owner(meshes[level]) != 0;
        const bool hasPose = Access::Owner(poses[level]) != 0;
        if (hasPose != (hasLevel == true && isSkinned == true) ||
            (hasLevel == true && MeshRecords[Access::Slot(meshes[level])].IsSkinned() != isSkinned))
        {
            return Status::InvalidDescription;
        }
        if (hasPose == false)
        {
            continue;
        }
        const usize pose = Access::Slot(poses[level]);
        if (Access::Owner(poses[level]) != Owner)
        {
            return Status::InvalidHandle;
        }
        const Status ready = SkinPoses.GetStatus(Device, pose, Access::Generation(poses[level]));
        if (ready != Status::Ready)
        {
            return ready == Status::Pending ? Status::NotReady : ready;
        }
        math::Aabb3 posedWorld;
        if (SkinPoses.IsForMesh(pose, Access::Slot(meshes[level]), Access::Generation(meshes[level])) == false ||
            math::TryTransformAabb(item.Transform, SkinPoses.GetBounds(pose), posedWorld) != math::MathStatus::Success)
        {
            return Status::InvalidDescription;
        }
        boundsWorld = math::Merge(boundsWorld, posedWorld);
        inoutItem.SkinPoseSlots[level] = pose;
    }
    if (isSkinned == false)
    {
        return Status::Ready;
    }
    const MaterialRecord& material = Materials[inoutItem.MaterialSlot];
    if (material.Lit == false || item.Pass != Layer::Opaque || item.FoliageOrNull.Get() != nullptr ||
        material.HasBake == true || material.ClearGlassIndex > 0 || material.IsRasterWater == true)
    {
        return Status::Unsupported;
    }
    inoutItem.Bounds = boundsWorld;
    return Status::Ready;
}
Status Renderer::State::CreateSkinBindings(Item& inoutItem) noexcept
{
    if (SkinPoses.HasCompute() == true)
    {
        return Status::Ready;
    }
    const StaticArray<usize, ITEM_LEVEL_COUNT> meshes{inoutItem.MeshSlot, Access::Slot(inoutItem.Input.LodGeometry)};
    for (usize level = 0; level < ITEM_LEVEL_COUNT; ++level)
    {
        if (inoutItem.SkinPoseSlots[level] == NO_SKIN_POSE)
        {
            continue;
        }
        const MaterialRecord& material = Materials[inoutItem.MaterialSlot];
        const MeshRecord& mesh = MeshRecords[meshes[level]];
        StaticArray<rhi::RasterBindingResource, rhi::RASTER_BINDING_COUNT> resources{};
        usize count = DescribeMaterialBindings(material, resources);
        resources[count] = {};
        resources[count].Binding = LUDUS_SKIN_INFLUENCE_BINDING;
        resources[count].Buffer = mesh.Influences;
        resources[count].Size = mesh.VertexCount * sizeof(internal::SkinInfluenceRecord);
        ++count;
        resources[count] = {};
        resources[count].Binding = LUDUS_SKIN_PALETTE_BINDING;
        resources[count].Buffer = SkinPoses.GetPalette(inoutItem.SkinPoseSlots[level], resources[count].Size);
        ++count;
        const Status created = rhi::CreateBindingSet(Device,
                                                     Programs[material.ProgramSlot].Layout,
                                                     {resources.GetData(), count},
                                                     inoutItem.SkinBindings[level]);
        if (Accepted(created) == false)
        {
            return created;
        }
    }
    return Status::Ready;
}
void Renderer::State::DestroySkinBindings(Item& inoutItem) const noexcept
{
    for (rhi::BindingSetHandle& bindings : inoutItem.SkinBindings)
    {
        static_cast<void>(rhi::Destroy(Device, bindings));
        bindings = {};
    }
}
Status Renderer::CreateSnapshot(const SceneItem* items, usize count, Snapshot& output) noexcept
{
    if (mState.Get() == nullptr || mState->Setup != Status::Ready)
    {
        return Status::NotReady;
    }
    if (Access::Owner(output) != 0)
    {
        return Status::InvalidState;
    }
    if (count > mState->Capacities.Objects)
    {
        return Status::CapacityExceeded;
    }
    if (count != 0 && items == nullptr)
    {
        return Status::InvalidDescription;
    }
    usize slot = 0;
    auto status = FreeSlot(mState->SnapshotRecords, slot);
    if (status != Status::Ready)
    {
        return status;
    }
    auto& snapshot = mState->SnapshotRecords[slot];
    snapshot.RootCount = 0;
    snapshot.PartCount = 0;
    for (usize i = 0; i < count; ++i)
    {
        const SceneItem& item = items[i];
        if (mState->HasVisibilityInputs == true)
        {
            if (item.InstanceIndex >= VISIBILITY_MAX_INSTANCE_COUNT)
            {
                return Status::CapacityExceeded;
            }
            constexpr uint32 MAX_DRAW_INDEX = 0xffff;
            if (item.DrawIndex > MAX_DRAW_INDEX || Access::Owner(item.Surface) != 0 ||
                Access::Owner(item.LodGeometry) != 0)
            {
                return Status::Unsupported;
            }
        }
        if (item.SourceId == 0 || math::IsFinite(item.Transform) == false ||
            (item.Pass != Layer::Opaque && item.Pass != Layer::Overlay) ||
            (Access::Owner(item.Surface) == 0 &&
             (ValidColor(item.Material.Color) == false ||
              (item.Pass == Layer::Opaque && mState->IsTransparent == false && item.Material.Color.W != 1))))
        {
            return Status::InvalidDescription;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (items[j].SourceId == item.SourceId)
            {
                return Status::InvalidDescription;
            }
        }
        status = GetStatus(item.Geometry);
        if (status != Status::Ready)
        {
            return status == Status::Pending ? Status::NotReady : status;
        }
        if (Access::Owner(item.LodGeometry) != 0)
        {
            status = GetStatus(item.LodGeometry);
            if (status != Status::Ready)
            {
                return status == Status::Pending ? Status::NotReady : status;
            }
            if (item.Pass != Layer::Opaque || math::IsFinite(item.LodPixels) == false || item.LodPixels <= 0)
            {
                return Status::InvalidDescription;
            }
        }
        else if (item.LodPixels != 0 || item.PreviousLod)
        {
            return Status::InvalidDescription;
        }
        usize uniformSlot = NO_UNIFORM;
        if (Access::Owner(item.Uniforms) != 0)
        {
            if (Access::Owner(item.Uniforms) != mState->Owner || Access::Owner(item.Surface) != 0 ||
                mState->FlatUniforms.Count == 0)
            {
                return Status::InvalidDescription;
            }
            status = GetStatus(item.Uniforms);
            if (status != Status::Ready)
            {
                return status == Status::Pending ? Status::NotReady : status;
            }
            uniformSlot = Access::Slot(item.Uniforms);
        }
        usize materialSlot = NO_MATERIAL;
        if (Access::Owner(item.Surface) != 0)
        {
            status = GetStatus(item.Surface);
            if (status != Status::Ready)
            {
                return status == Status::Pending ? Status::NotReady : status;
            }
            materialSlot = Access::Slot(item.Surface);
            const auto& material = mState->Materials[materialSlot];
            if (material.Lit && (mState->MeshRecords[Access::Slot(item.Geometry)].HasNormals == false ||
                                 (Access::Owner(item.LodGeometry) != 0 &&
                                  mState->MeshRecords[Access::Slot(item.LodGeometry)].HasNormals == false)))
            {
                return Status::InvalidDescription;
            }
            math::Matrix3 normals;
            if (material.Lit && math::TryNormalMatrix(item.Transform, {}, normals) != math::MathStatus::Success)
            {
                return Status::InvalidDescription;
            }
            if (material.Lit)
            {
                for (const auto& column : normals.Columns)
                {
                    if (math::Abs(column.X) > 1e12F || math::Abs(column.Y) > 1e12F || math::Abs(column.Z) > 1e12F)
                    {
                        return Status::InvalidDescription;
                    }
                }
            }
            const auto alpha = material.Alpha;
            if ((alpha == MaterialAlpha::Painter) != (item.Pass == Layer::Overlay))
            {
                return Status::InvalidDescription;
            }
        }
        auto& destination = snapshot.Items[i];
        if (item.FoliageOrNull.Get() != nullptr)
        {
            if (item.Transform != math::Affine3::Identity() || item.Pass != Layer::Opaque ||
                mState->HasVisibilityInputs == true || mState->IsTransparent == true ||
                (materialSlot != NO_MATERIAL && (mState->Materials[materialSlot].IsRasterWater == true ||
                                                 mState->Materials[materialSlot].HasBake == true)))
            {
                return Status::Unsupported;
            }
            if (IsValidFoliageWindProfile(item.FoliageWind) == false)
            {
                return Status::InvalidDescription;
            }
            if (TryAdd(snapshot.RootCount, item.FoliageOrNull->Roots.GetSize(), snapshot.RootCount) == false ||
                snapshot.RootCount > static_cast<usize>(~uint32{0}) - count)
            {
                return Status::CapacityExceeded;
            }
            ++snapshot.PartCount;
        }
        else if (materialSlot != NO_MATERIAL &&
                 mState->Programs[mState->Materials[materialSlot].ProgramSlot].IsFoliageWind == true)
        {
            return Status::Unsupported;
        }
        destination.Input = item;
        // Retain only after the whole snapshot validates.
        destination.Input.FoliageOrNull = nullptr;
        destination.MeshSlot = Access::Slot(item.Geometry);
        destination.MaterialSlot = materialSlot;
        destination.UniformSlot = uniformSlot;
        destination.SkinPoseSlots = {NO_SKIN_POSE, NO_SKIN_POSE};
        destination.SkinBindings = {};
        if (math::TryTransformAabb(item.Transform,
                                   mState->MeshRecords[destination.MeshSlot].Bounds,
                                   destination.Bounds) != math::MathStatus::Success)
        {
            return Status::InvalidDescription;
        }
        if (Access::Owner(item.LodGeometry) != 0)
        {
            math::Aabb3 coarse;
            if (math::TryTransformAabb(item.Transform,
                                       mState->MeshRecords[Access::Slot(item.LodGeometry)].Bounds,
                                       coarse) != math::MathStatus::Success)
            {
                return Status::InvalidDescription;
            }
            auto& b = destination.Bounds;
            b.Min = {math::Min(b.Min.X, coarse.Min.X),
                     math::Min(b.Min.Y, coarse.Min.Y),
                     math::Min(b.Min.Z, coarse.Min.Z)};
            b.Max = {math::Max(b.Max.X, coarse.Max.X),
                     math::Max(b.Max.Y, coarse.Max.Y),
                     math::Max(b.Max.Z, coarse.Max.Z)};
        }
        status = mState->AdmitSkinnedItem(item, destination);
        if (status != Status::Ready)
        {
            return status;
        }
        if (materialSlot != NO_MATERIAL && mState->Materials[materialSlot].Lit)
        {
            const auto& bounds = destination.Bounds;
            if (math::Abs(bounds.Min.X) > 1000000 || math::Abs(bounds.Min.Y) > 1000000 ||
                math::Abs(bounds.Min.Z) > 1000000 || math::Abs(bounds.Max.X) > 1000000 ||
                math::Abs(bounds.Max.Y) > 1000000 || math::Abs(bounds.Max.Z) > 1000000)
            {
                return Status::InvalidDescription;
            }
        }
    }
    for (usize i = 0; i < count; ++i)
    {
        status = mState->CreateSkinBindings(snapshot.Items[i]);
        if (Accepted(status) == false)
        {
            for (usize created = 0; created <= i; ++created)
            {
                mState->DestroySkinBindings(snapshot.Items[created]);
            }
            return status;
        }
    }
    snapshot.ReceiverCount = 0;
    for (auto& used : snapshot.HasGroup)
    {
        used = false;
    }
    for (usize i = 0; i < count; ++i)
    {
        snapshot.Items[i].Input.FoliageOrNull = items[i].FoliageOrNull;
        const State::Item& item = snapshot.Items[i];
        if (item.Input.Pass == Layer::Opaque && item.Input.FoliageOrNull.Get() == nullptr)
        {
            ++snapshot.ReceiverCount;
            const usize group = i / CULL_GROUP_ITEM_COUNT;
            auto& b = snapshot.Groups[group];
            if (snapshot.HasGroup[group] == false)
            {
                b = item.Bounds;
            }
            else
            {
                b.Min = {math::Min(b.Min.X, item.Bounds.Min.X),
                         math::Min(b.Min.Y, item.Bounds.Min.Y),
                         math::Min(b.Min.Z, item.Bounds.Min.Z)};
                b.Max = {math::Max(b.Max.X, item.Bounds.Max.X),
                         math::Max(b.Max.Y, item.Bounds.Max.Y),
                         math::Max(b.Max.Z, item.Bounds.Max.Z)};
            }
            snapshot.HasGroup[group] = true;
        }
        if (Access::Owner(item.Input.LodGeometry) != 0)
        {
            ++mState->MeshRecords[Access::Slot(item.Input.LodGeometry)].References;
        }
        ++mState->MeshRecords[snapshot.Items[i].MeshSlot].References;
        if (snapshot.Items[i].MaterialSlot != NO_MATERIAL)
        {
            ++mState->Materials[snapshot.Items[i].MaterialSlot].References;
        }
        if (snapshot.Items[i].UniformSlot != NO_UNIFORM)
        {
            mState->UniformSets.Retain(snapshot.Items[i].UniformSlot);
        }
        for (const usize pose : snapshot.Items[i].SkinPoseSlots)
        {
            if (pose != NO_SKIN_POSE)
            {
                mState->SkinPoses.Retain(pose);
            }
        }
    }
    snapshot.Count = count;
    snapshot.References = 0;
    snapshot.Used = snapshot.Owned = true;
    output = Access::Make<Snapshot>({mState->Owner, snapshot.Generation, slot});
    return Status::Ready;
}
Status Renderer::Release(Snapshot& handle) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    auto* snapshot = Resolve(mState->SnapshotRecords, mState->Owner, handle);
    if (snapshot == nullptr)
    {
        return Status::InvalidHandle;
    }
    snapshot->Owned = false;
    mState->DropSnapshot(Access::Slot(handle));
    handle = {};
    return Status::Ready;
}
Status Renderer::ReplaceSnapshot(const SceneItem* items, usize count, Snapshot& current) noexcept
{
    if (mState.Get() == nullptr || Resolve(mState->SnapshotRecords, mState->Owner, current) == nullptr)
    {
        return Status::InvalidHandle;
    }
    Snapshot replacement;
    const auto status = CreateSnapshot(items, count, replacement);
    if (status != Status::Ready)
    {
        return status;
    }
    const auto released = Release(current);
    if (released != Status::Ready)
    {
        static_cast<void>(Release(replacement));
        return released;
    }
    current = replacement;
    return Status::Ready;
}
// Ordinary objects and cooked roots share the vertex layout, lighting flags and shadow matching.
Status Renderer::State::MakeInstance(Snapshot handle,
                                     const Item& item,
                                     const math::Affine3& transform,
                                     const ViewDescription& description,
                                     math::Vector3 cameraForward,
                                     float32 debugDepthOffset,
                                     Instance& outInstance) noexcept
{
    outInstance = {};
    const math::Matrix4 meshToWorld = Matrix(transform);
    const math::Matrix4 clip =
        (item.Input.Pass == Layer::Opaque ? description.WorldToClip : description.OverlayToClip) * meshToWorld;
    if (math::IsFinite(clip) == false)
    {
        return Status::InvalidDescription;
    }
    const math::Matrix4 rows = math::Transpose(clip);
    for (usize row = 0; row < CLIP_ROW_COUNT; ++row)
    {
        outInstance.Rows[row] = rows.Columns[row];
    }
    outInstance.Color = item.MaterialSlot == NO_MATERIAL ? item.Input.Material.Color : math::Vector4{1, 1, 1, 1};
    if (item.MaterialSlot != NO_MATERIAL && Materials[item.MaterialSlot].Clustered == true)
    {
        outInstance.Color.Y = description.Reference == true || description.DirectLighting == true ? 1.0F : 0.0F;
    }
    const math::Matrix4 worldRows = math::Transpose(meshToWorld);
    for (usize row = 0; row < WORLD_ROW_COUNT; ++row)
    {
        outInstance.WorldRows[row] = worldRows.Columns[row];
    }
    outInstance.Eye = {description.CameraPosition.X, description.CameraPosition.Y, description.CameraPosition.Z, 1};
    if (item.MaterialSlot != NO_MATERIAL && Materials[item.MaterialSlot].Lit == true)
    {
        const MaterialRecord& material = Materials[item.MaterialSlot];
        math::Matrix3 normal;
        if (math::TryNormalMatrix(transform, {}, normal) != math::MathStatus::Success)
        {
            return Status::InvalidDescription;
        }
        for (usize row = 0; row < WORLD_ROW_COUNT; ++row)
        {
            outInstance.NormalRows[row] = {normal.At(row, 0), normal.At(row, 1), normal.At(row, 2), 0};
        }
        // The transmission vertex layout carries optical parameters in the normal rows' spare components.
        if (material.IsRasterWater == true && description.ShouldRenderRasterWater == true)
        {
            outInstance.NormalRows[2].W = 1;
        }
        else if (description.RasterClearGlassThicknessMetres > 0 && material.ClearGlassIndex > 0)
        {
            outInstance.NormalRows[0].W = material.ClearGlassIndex;
            outInstance.NormalRows[1].W =
                material.IsThinGlass == true ? 0 : description.RasterClearGlassThicknessMetres;
        }
        // Lit programs never read Color.ZW; debug-view programs map camera distance with it.
        outInstance.Color.Z = description.DebugDepthRange.X + debugDepthOffset;
        outInstance.Color.W = description.DebugDepthRange.Y + debugDepthOffset;
        const BakedLighting& bake = material.Bake;
        outInstance.Color.X = material.HasBake == true && bake.SourceId == item.Input.SourceId &&
                                      bake.SceneRevision == item.Input.BakeSceneRevision &&
                                      bake.DependencyRevision == item.Input.BakeDependencyRevision &&
                                      bake.Transform == transform
                                  ? 1.0F
                                  : 0.0F;
        if (material.ShadowSlot != NO_SHADOW)
        {
            outInstance.Eye.W = HasMatchingShadowCasters(material.ShadowSlot, handle) == true ? 1.0F : 0.0F;
        }
    }
    if (description.OrthographicCamera == true)
    {
        outInstance.Eye.X = -cameraForward.X;
        outInstance.Eye.Y = -cameraForward.Y;
        outInstance.Eye.Z = -cameraForward.Z;
        outInstance.Eye.W += 2;
    }
    return Status::Ready;
}

Status Renderer::State::AppendFoliage(Snapshot handle,
                                      const SnapshotRecord& snapshot,
                                      const ViewDescription& description,
                                      const math::Frustum& frustum,
                                      float32 debugDepthOffset,
                                      math::Vector3 cameraForward,
                                      usize opaqueCount,
                                      ViewRecord& inoutView,
                                      ViewReport& inoutReport) noexcept
{
    using internal::FoliageChoice;
    const ViewRecord* previousOrNull = nullptr;
    if (Access::Owner(description.PreviousFoliageView) != 0)
    {
        previousOrNull = Resolve(ViewRecords, Owner, description.PreviousFoliageView);
        if (previousOrNull == nullptr || &SnapshotRecords[previousOrNull->SnapshotSlot] != &snapshot)
        {
            return Status::InvalidHandle;
        }
    }
    // Reuse bounded scratch across frames. Charge the old allocation during growth as well.
    const auto ensure = [this]<typename Element>(Array<Element>& inoutStorage, usize required) noexcept -> Status {
        if (required <= inoutStorage.GetSize())
        {
            return Status::Ready;
        }
        usize bytes = 0;
        if (TryMultiply(required, sizeof(Element), bytes) == false || bytes > Capacities.HostBytes - HostBytes)
        {
            return Status::CapacityExceeded;
        }
        const usize oldBytes = inoutStorage.GetCapacity() * sizeof(Element);
        if (inoutStorage.TryEnsureCapacity(required) == false || inoutStorage.TryResize(required) == false)
        {
            return Status::OutOfMemory;
        }
        HostBytes += bytes - oldBytes;
        return Status::Ready;
    };
    Status status = ensure(inoutView.Choices, snapshot.RootCount);
    if (status != Status::Ready)
    {
        return status;
    }
    const bool hasRequestedWind = description.FoliageWind.Mode == FoliageWindMode::Active;
    const bool canUseWindBuffers = CanReadFoliageWindBuffers(Device);
    const bool isValidWind = IsValidFoliageWind(description.FoliageWind);
    if (description.FoliageWind.Mode == FoliageWindMode::CalmFallback ||
        (hasRequestedWind == true && (canUseWindBuffers == false || isValidWind == false)))
    {
        inoutReport.IsFoliageWindCalmFallback = true;
    }
    const bool isWindEnabled = hasRequestedWind == true && canUseWindBuffers == true && isValidWind == true;
    const usize windAlignment = GetFoliageWindStorageAlignment(Device);
    usize offset = 0;
    usize submitted = 0;
    usize packets = 0;
    usize windBufferBytes = 0;
    for (usize index = 0; index < snapshot.Count; ++index)
    {
        const Item& item = snapshot.Items[index];
        if (item.Input.FoliageOrNull.Get() == nullptr)
        {
            continue;
        }
        const FoliageStand& stand = *item.Input.FoliageOrNull;
        const usize size = stand.Roots.GetSize();
        const BorrowedView<const FoliageChoice> previous =
            previousOrNull == nullptr
                ? BorrowedView<const FoliageChoice>{}
                : BorrowedView<const FoliageChoice>{previousOrNull->Choices.GetData() + offset, size};
        const float32 windMargin = isWindEnabled == true
                                       ? ComputeFoliageWindBoundsMargin(item.Input.FoliageWind, description.FoliageWind)
                                       : 0.0F;
        internal::FoliageSelection selection;
        status = internal::SelectFoliage(stand,
                                         item.Bounds,
                                         item.Input.LodPixels,
                                         frustum,
                                         description,
                                         previous,
                                         {inoutView.Choices.GetData() + offset, size},
                                         selection,
                                         windMargin);
        if (status != Status::Ready)
        {
            return status;
        }
        offset += size;
        submitted += selection.Fine + selection.Coarse;
        const usize itemPackets = description.Reference == true
                                      ? selection.Fine + selection.Coarse
                                      : usize{selection.Fine != 0} + usize{selection.Coarse != 0};
        packets += itemPackets;
        const bool hasWindProgram = item.MaterialSlot != NO_MATERIAL &&
                                    Programs[Materials[item.MaterialSlot].ProgramSlot].IsFoliageWind == true;
        if (hasWindProgram == true)
        {
            if (description.Reference == true)
            {
                const usize padded = AlignUp(sizeof(FoliageWindInstance), windAlignment);
                windBufferBytes =
                    AlignUp(windBufferBytes, windAlignment) + (selection.Fine + selection.Coarse) * padded;
            }
            else
            {
                if (selection.Fine != 0)
                {
                    windBufferBytes =
                        AlignUp(windBufferBytes, windAlignment) + selection.Fine * sizeof(FoliageWindInstance);
                }
                if (selection.Coarse != 0)
                {
                    windBufferBytes =
                        AlignUp(windBufferBytes, windAlignment) + selection.Coarse * sizeof(FoliageWindInstance);
                }
            }
        }
        else if (isWindEnabled == true && item.Input.FoliageWind.IsAnchored == false &&
                 item.Input.FoliageWind.MaximumMainBendMetres > 0)
        {
            inoutReport.IsFoliageWindCalmFallback = true;
        }
        inoutReport.LodObjects += static_cast<uint32>(selection.Coarse);
        inoutReport.CulledFoliagePages += selection.CulledPages;
    }
    const usize ordinaryCount = inoutReport.Visible;
    const usize total = ordinaryCount + submitted;
    if (submitted > Capacities.FoliageInstances || submitted > Capacities.FoliageUploadBytes / sizeof(Instance) ||
        packets > inoutView.Packets.GetSize() - inoutView.DrawCount ||
        ((inoutReport.SourceIdOutput != nullptr || inoutReport.SelectedLodOutput != nullptr ||
          inoutReport.FoliageKeysOrNull != nullptr) &&
         inoutReport.DetailCapacity < total))
    {
        return Status::CapacityExceeded;
    }
    status = ensure(Order, submitted);
    if (status != Status::Ready)
    {
        return status;
    }
    status = ensure(Instances, total);
    if (status != Status::Ready)
    {
        return status;
    }
    for (usize end = ordinaryCount; end > opaqueCount; --end)
    {
        Instances[end - 1 + submitted] = Instances[end - 1];
    }
    usize packet = inoutView.DrawCount;
    while (packet > 0 && inoutView.Packets[packet - 1].Pass == Layer::Overlay)
    {
        --packet;
        inoutView.Packets[packet + packets] = inoutView.Packets[packet];
        inoutView.Packets[packet + packets].First += submitted;
    }
    inoutView.DrawCount += packets;
    Array<uint8> windBytes;
    if (windBufferBytes != 0 && windBytes.TryResize(windBufferBytes, 0) == false)
    {
        return Status::OutOfMemory;
    }
    struct WindSlice final
    {
        usize PacketIndex = 0;
        usize MaterialSlot = NO_MATERIAL;
        usize Offset = 0;
        usize Size = 0;
    };
    Array<WindSlice> windSlices;
    usize windCursor = 0;
    usize written = 0;
    offset = 0;
    for (usize index = 0; index < snapshot.Count; ++index)
    {
        const Item& item = snapshot.Items[index];
        const SceneItem& source = item.Input;
        if (source.FoliageOrNull.Get() == nullptr)
        {
            continue;
        }
        const FoliageStand& stand = *source.FoliageOrNull;
        const bool hasWindProgram = item.MaterialSlot != NO_MATERIAL &&
                                    Programs[Materials[item.MaterialSlot].ProgramSlot].IsFoliageWind == true;
        const FoliageChoice levels[]{FoliageChoice::Fine, FoliageChoice::Coarse};
        for (const FoliageChoice level : levels)
        {
            const bool isCoarse = level == FoliageChoice::Coarse;
            const usize mesh = isCoarse == true ? Access::Slot(source.LodGeometry) : item.MeshSlot;
            const usize first = written;
            usize sliceOffset = 0;
            usize sliceCount = 0;
            for (usize root = 0; root < stand.Roots.GetSize(); ++root)
            {
                if (inoutView.Choices[offset + root] != level)
                {
                    continue;
                }
                const FoliageStand::Root& placement = stand.Roots[root];
                const math::Affine3& transform = placement.Transform;
                status = MakeInstance(handle,
                                      item,
                                      transform,
                                      description,
                                      cameraForward,
                                      debugDepthOffset,
                                      Instances[opaqueCount + written]);
                if (status != Status::Ready)
                {
                    return status;
                }
                Order[written] = {static_cast<uint32>(index), static_cast<uint32>(root), isCoarse};
                const bool isNewPacket = written == first || description.Reference == true;
                if (isNewPacket == true)
                {
                    if (hasWindProgram == true)
                    {
                        windCursor = AlignUp(windCursor, windAlignment);
                        sliceOffset = windCursor;
                        sliceCount = 0;
                        if (windSlices.TryAdd({packet, item.MaterialSlot, sliceOffset, 0}) == false)
                        {
                            return Status::OutOfMemory;
                        }
                    }
                    inoutView.Packets[packet++] = {mesh,
                                                   opaqueCount + written,
                                                   1,
                                                   Layer::Opaque,
                                                   item.MaterialSlot,
                                                   item.UniformSlot,
                                                   {},
                                                   NO_SKIN_POSE,
                                                   {},
                                                   hasWindProgram,
                                                   {}};
                }
                else
                {
                    ++inoutView.Packets[packet - 1].Count;
                }
                if (hasWindProgram == true)
                {
                    FoliageWindInstance windInstance{};
                    if (isWindEnabled == true && source.FoliageWind.IsAnchored == false)
                    {
                        const FoliageKey key{stand.Domain,
                                             placement.CellX,
                                             placement.CellZ,
                                             placement.Layer,
                                             placement.Slot};
                        const float32 distanceMetres = math::Length(transform.Translation - description.CameraPosition);
                        const float32 detailFade = ComputeFoliageDetailFade(distanceMetres, source.FoliageWind);
                        windInstance = ComputeFoliageInstanceWind(description.FoliageWind,
                                                                  source.FoliageWind,
                                                                  transform,
                                                                  key,
                                                                  detailFade);
                        if (windInstance.BendAndHeight.X != 0 || windInstance.BendAndHeight.Y != 0 ||
                            windInstance.BendAndHeight.W > 0)
                        {
                            ++inoutReport.DeformedFoliageInstances;
                            inoutReport.MaximumFoliageDisplacementMetres =
                                math::Max(inoutReport.MaximumFoliageDisplacementMetres,
                                          windInstance.DetailWaveAndLimit.W);
                        }
                    }
                    const usize writeOffset = windCursor;
                    for (usize byte = 0; byte < sizeof(FoliageWindInstance); ++byte)
                    {
                        windBytes[writeOffset + byte] = reinterpret_cast<const uint8*>(&windInstance)[byte];
                    }
                    windCursor += sizeof(FoliageWindInstance);
                    ++sliceCount;
                    windSlices[windSlices.GetSize() - 1].Size = sliceCount * sizeof(FoliageWindInstance);
                }
                ++written;
            }
        }
        offset += stand.Roots.GetSize();
    }
    if (windSlices.IsEmpty() == false)
    {
        const Status bufferStatus = rhi::CreateBuffer(Device,
                                                      {rhi::BufferRole::Storage, windBytes.GetSize()},
                                                      {windBytes.GetData(), windBytes.GetSize()},
                                                      inoutView.FoliageWindBuffer);
        if (Accepted(bufferStatus) == false)
        {
            return bufferStatus;
        }
        inoutView.HasFoliageWindBuffer = true;
        if (inoutView.FoliageWindBindingSets.TryEnsureCapacity(windSlices.GetSize()) == false)
        {
            return Status::OutOfMemory;
        }
        for (const WindSlice& slice : windSlices)
        {
            const MaterialRecord& material = Materials[slice.MaterialSlot];
            StaticArray<rhi::RasterBindingResource, rhi::RASTER_BINDING_COUNT> resources{};
            usize bindingCount = DescribeMaterialBindings(material, resources);
            resources[bindingCount] = {};
            resources[bindingCount].Binding = LUDUS_FOLIAGE_WIND_BINDING;
            resources[bindingCount].Buffer = inoutView.FoliageWindBuffer;
            resources[bindingCount].Offset = slice.Offset;
            resources[bindingCount].Size = slice.Size;
            ++bindingCount;
            rhi::BindingSetHandle bindingSet;
            const Status created = rhi::CreateBindingSet(Device,
                                                         Programs[material.ProgramSlot].Layout,
                                                         {resources.GetData(), bindingCount},
                                                         bindingSet);
            if (Accepted(created) == false)
            {
                return created;
            }
            if (inoutView.FoliageWindBindingSets.TryAdd(bindingSet) == false)
            {
                static_cast<void>(rhi::Destroy(Device, bindingSet));
                return Status::OutOfMemory;
            }
            inoutView.Packets[slice.PacketIndex].FoliageWindBindings = bindingSet;
        }
    }
    inoutReport.Visible = static_cast<uint32>(total);
    return Status::Ready;
}
Status Renderer::PrepareView(Snapshot handle,
                             const ViewDescription& description,
                             PreparedView& output,
                             ViewReport& report) noexcept
{
    LUDUS_PROFILE_SCOPE(RendererPrepareView);
    if (mState.Get() == nullptr || mState->Setup != Status::Ready)
    {
        return Status::NotReady;
    }
    if (Access::Owner(output) != 0)
    {
        return Status::InvalidState;
    }
    const auto* snapshot = Resolve(mState->SnapshotRecords, mState->Owner, handle);
    if (snapshot == nullptr)
    {
        return Status::InvalidHandle;
    }
    if (snapshot->PartCount != 0 && Access::Owner(description.PreviousFoliageView) != 0)
    {
        // Never inherit a speculative LOD decision from a pending or failed replacement.
        const Status previous = GetStatus(description.PreviousFoliageView);
        if (previous != Status::Ready)
        {
            return previous == Status::Pending ? Status::NotReady : previous;
        }
    }
    if (math::IsFinite(description.WorldToClip) == false || math::IsFinite(description.CullMargin) == false ||
        description.CullMargin < 0 || math::IsFinite(description.OverlayToClip) == false ||
        math::IsFinite(description.CameraPosition) == false ||
        math::Abs(description.CameraPosition.X) > internal::MAX_WORLD_COORDINATE ||
        math::Abs(description.CameraPosition.Y) > internal::MAX_WORLD_COORDINATE ||
        math::Abs(description.CameraPosition.Z) > internal::MAX_WORLD_COORDINATE ||
        static_cast<uint8>(description.Depth) > static_cast<uint8>(DepthConvention::ReverseZ) ||
        (description.InfiniteFar && description.Depth != DepthConvention::ReverseZ) ||
        IsDebugDepthRangeValid(description.DebugDepthRange) == false)
    {
        return Status::InvalidDescription;
    }
    if (math::IsFinite(description.MaximumTerrainErrorMetres) == false || description.MaximumTerrainErrorMetres < 0 ||
        math::IsFinite(description.LodHysteresis) == false || description.LodHysteresis < 0 ||
        description.LodHysteresis > 0.5F ||
        (description.HasPreviousCamera == true && math::IsFinite(description.PreviousWorldToClip) == false) ||
        (description.EnableLod && (description.LodWidth == 0 || description.LodHeight == 0)))
    {
        return Status::InvalidDescription;
    }
    if (description.Depth == DepthConvention::ReverseZ && mState->ViewsSetup != Status::Ready)
    {
        return Status::NotReady;
    }
    if (description.ShouldPrepareMotion == true)
    {
        const Status motion = PollMotion();
        if (motion != Status::Ready)
        {
            return motion == Status::Pending ? Status::NotReady : motion;
        }
    }
    math::Vector3 cameraForward;
    if (math::TryNormalize(description.CameraForward, cameraForward) != math::MathStatus::Success)
    {
        return Status::InvalidDescription;
    }
    // Orthographic debug depth is measured in shaders as dot(position, forward); shift the
    // camera-relative range into that frame so LinearDepth keeps its camera-distance contract.
    const float32 debugDepthOffset = description.OrthographicCamera == true &&
                                             (description.DebugDepthRange.X != 0 || description.DebugDepthRange.Y != 0)
                                         ? math::Dot(description.CameraPosition, cameraForward)
                                         : 0.0F;
    math::Frustum frustum, overlay;
    if (math::TryExtractFrustum(description.WorldToClip,
                                description.InfiniteFar ? math::FrustumMode::InfiniteReverseZPerspective
                                                        : math::FrustumMode::FinitePerspectiveOrOrthographic,
                                frustum) != math::MathStatus::Success ||
        math::TryExtractFrustum(description.OverlayToClip,
                                math::FrustumMode::FinitePerspectiveOrOrthographic,
                                overlay) != math::MathStatus::Success)
    {
        return Status::InvalidDescription;
    }
    core::UniquePtr<WorldGridBuffers> gridBuffers;
    bool isAnalyticGrid = false;
    Status gridStatus = Status::Ready;
    const bool hasRain = GetRainParticleCount(description.Rain) > 0 && description.ShouldEncodePicking == false &&
                         description.Reference == false && description.LightingView == DeferredLightingView::Final;
    if ((description.WorldGrid.IsVisible == true || hasRain == true) && description.ShadowCasters == false)
    {
        const Status analyticShaders = mState->GetAnalyticGridShaderStatus();
        if (analyticShaders == Status::Pending)
        {
            return Status::Pending;
        }
        isAnalyticGrid = description.WorldGrid.IsVisible == true && analyticShaders == Status::Ready;
        gridStatus = mState->PrepareGridPipelines();
        if (Accepted(gridStatus) == false)
        {
            return gridStatus;
        }
        if (isAnalyticGrid == true)
        {
            const Status analyticStatus = mState->PrepareAnalyticGridPipelines();
            if (Accepted(analyticStatus) == false)
            {
                return analyticStatus;
            }
            gridStatus = analyticStatus == Status::Pending ? Status::Pending : gridStatus;
        }
        const auto prepareRibbons = [&]<typename Scratch>(core::UniquePtr<Scratch>& inoutScratch) noexcept {
            const usize extraBytes = sizeof(WorldGridBuffers) + (inoutScratch.Get() == nullptr ? sizeof(Scratch) : 0);
            usize requiredHostBytes = 0;
            if (TryAdd(mState->HostBytes, extraBytes, requiredHostBytes) == false ||
                requiredHostBytes > mState->Capacities.HostBytes)
            {
                return Status::CapacityExceeded;
            }
            if (inoutScratch.Get() == nullptr)
            {
                inoutScratch.Reset(new (std::nothrow) Scratch);
                if (inoutScratch.Get() == nullptr)
                {
                    return Status::OutOfMemory;
                }
                mState->HostBytes += sizeof(Scratch);
            }
            return PrepareWorldGridBuffers(mState->Device, description, isAnalyticGrid, *inoutScratch, gridBuffers);
        };
        const Status buffers =
            hasRain == true ? prepareRibbons(mState->RainRibbons) : prepareRibbons(mState->GridScratch);
        if (Accepted(buffers) == false)
        {
            return buffers;
        }
        if (buffers == Status::Pending)
        {
            gridStatus = Status::Pending;
        }
    }
    usize slot = 0;
    auto status = FreeSlot(mState->ViewRecords, slot);
    if (status != Status::Ready)
    {
        return status;
    }
    auto& view = mState->ViewRecords[slot];
    auto& candidates = mState->Candidates;
    auto& scratch = mState->Scratch;
    usize count = 0, opaqueCount = 0;
    uint32 boundsTests = 0, culledGroups = 0;
    auto& groups = mState->GroupRelations;
    const uint64 start = description.ShouldMeasurePreparation == true ? time::NowTicks() : 0;
    CameraPreparationReport preparation;
    const bool isCamera = description.Reference == false && description.ShadowCasters == false;
    const CameraTraversal traversal =
        isCamera == true ? description.Preparation.Traversal : CameraTraversal::SharedGroups;
    if (traversal != CameraTraversal::SharedGroups && traversal != CameraTraversal::FullScan &&
        traversal != CameraTraversal::Compact)
    {
        return Status::InvalidDescription;
    }
    preparation.Traversal = traversal;
    preparation.InputCount = isCamera == true ? snapshot->ReceiverCount : 0;
    bool hasCompactList = false;
    if (traversal == CameraTraversal::Compact)
    {
        status = snapshot->PrepareCandidates(description, frustum, scratch.AsView(), preparation);
        if (status != Status::Ready)
        {
            return status;
        }
        hasCompactList = preparation.HasOverflow == false && preparation.FirstFalseNegative.SourceId == 0;
        boundsTests = preparation.BoundsTests;
    }
    const bool shouldUseGroups = description.Reference == false && traversal == CameraTraversal::SharedGroups;
    if (shouldUseGroups == true)
    {
        const usize groupCount = (snapshot->Count + CULL_GROUP_ITEM_COUNT - 1) / CULL_GROUP_ITEM_COUNT;
        for (usize i = 0; i < groupCount; ++i)
        {
            if (snapshot->HasGroup[i] == false)
            {
                continue;
            }
            if (math::TryClassifyAabb(frustum, snapshot->Groups[i], description.CullMargin, groups[i]) !=
                math::MathStatus::Success)
            {
                return Status::InvalidDescription;
            }
            culledGroups += groups[i] == math::FrustumRelation::Outside ? 1U : 0U;
        }
    }
    const Layer passes[]{Layer::Opaque, Layer::Overlay};
    for (const Layer pass : passes)
    {
        // Only the receiver loop reads the prefix. Sorting can overwrite it once this loop finishes.
        const bool shouldReadList = hasCompactList == true && pass == Layer::Opaque;
        const usize end = shouldReadList == true ? preparation.Retained : snapshot->Count;
        for (usize cursor = 0; cursor < end; ++cursor)
        {
            const usize i = shouldReadList == true ? scratch[cursor].Item : cursor;
            const State::Item& item = snapshot->Items[i];
            const bool isWaterCaster =
                item.MaterialSlot != NO_MATERIAL && mState->Materials[item.MaterialSlot].IsRasterWater == true;
            if (item.Input.FoliageOrNull.Get() != nullptr || item.Input.Pass != pass ||
                (description.ShadowCasters == true && (pass == Layer::Overlay || isWaterCaster == true)))
            {
                continue;
            }
            math::FrustumRelation relation;
            if (shouldUseGroups == true && pass == Layer::Opaque &&
                groups[i / CULL_GROUP_ITEM_COUNT] == math::FrustumRelation::Outside)
            {
                continue;
            }
            if (description.Reference == false && shouldReadList == false &&
                (pass != Layer::Opaque || shouldUseGroups == false ||
                 groups[i / CULL_GROUP_ITEM_COUNT] != math::FrustumRelation::Inside))
            {
                ++boundsTests;
                if (math::TryClassifyAabb(pass == Layer::Opaque ? frustum : overlay,
                                          item.Bounds,
                                          pass == Layer::Opaque ? description.CullMargin : 0,
                                          relation) != math::MathStatus::Success)
                {
                    return Status::InvalidDescription;
                }
                if (relation == math::FrustumRelation::Outside)
                {
                    continue;
                }
            }
            auto& candidate = candidates[count++];
            candidate.Item = i;
            candidate.MeshSlot = item.MeshSlot;
            candidate.MaterialSlot = item.MaterialSlot;
            candidate.UniformSlot = item.UniformSlot;
            candidate.Coarse = false;
            candidate.Terrain = {};
            status = mState->MakeInstance(handle,
                                          item,
                                          item.Input.Transform,
                                          description,
                                          cameraForward,
                                          debugDepthOffset,
                                          candidate.Data);
            if (status != Status::Ready)
            {
                return status;
            }
            if (mState->IsTransparent == true && pass == Layer::Opaque)
            {
                // Project the world bounds center with this view, including camera-only updates.
                const math::Vector3 centerWorld = item.Bounds.Min * 0.5F + item.Bounds.Max * 0.5F;
                const math::Vector4 centerClip =
                    description.WorldToClip * math::Vector4{centerWorld.X, centerWorld.Y, centerWorld.Z, 1};
                if (math::IsFinite(centerClip) == false)
                {
                    return Status::InvalidDescription;
                }
                // A near-plane crossing whose center lies behind the eye sorts nearest.
                const float64 depth =
                    centerClip.W > 0 ? static_cast<float64>(centerClip.Z) / static_cast<float64>(centerClip.W) : 0;
                candidate.BoundsDepth = centerClip.W <= 0                                ? 0
                                        : description.Depth == DepthConvention::ReverseZ ? 1 - depth
                                                                                         : depth;
            }
            if (pass == Layer::Overlay || mState->IsTransparent == true)
            {
                candidate.Data.Color.X *= candidate.Data.Color.W;
                candidate.Data.Color.Y *= candidate.Data.Color.W;
                candidate.Data.Color.Z *= candidate.Data.Color.W;
            }
            if (mState->HasVisibilityInputs == true)
            {
                candidate.Data.Eye = {static_cast<float32>(item.Input.DrawIndex),
                                      static_cast<float32>(item.Input.InstanceIndex),
                                      0,
                                      0};
            }
            candidate.Bounds =
                ProjectBounds(item.Bounds,
                              pass == Layer::Opaque ? description.WorldToClip : description.OverlayToClip,
                              pass == Layer::Opaque && description.Depth == DepthConvention::ReverseZ);
            if (pass == Layer::Opaque && description.Reference == false && description.ShadowCasters == false &&
                description.EnableLod && Access::Owner(item.Input.LodGeometry) != 0)
            {
                const auto pixels =
                    math::Max((candidate.Bounds.Right - candidate.Bounds.Left) * description.LodWidth,
                              (candidate.Bounds.Top - candidate.Bounds.Bottom) * description.LodHeight) *
                    0.5;
                const auto threshold = static_cast<float64>(item.Input.LodPixels) *
                                       (item.Input.PreviousLod ? 1 + static_cast<float64>(description.LodHysteresis)
                                                               : 1 - static_cast<float64>(description.LodHysteresis));
                candidate.Coarse = pixels < static_cast<float64>(threshold);
                if (candidate.Coarse)
                {
                    candidate.MeshSlot = Access::Slot(item.Input.LodGeometry);
                }
            }
            else if (pass == Layer::Opaque && description.Reference == false && description.ShadowCasters == false &&
                     description.EnableLod == true && mState->IsTransparent == false)
            {
                candidate.Terrain = internal::SelectTerrainRange(mState->MeshRecords[item.MeshSlot].Levels,
                                                                 item.Bounds,
                                                                 item.Input,
                                                                 description);
                candidate.Coarse = candidate.Terrain.Count != 0;
            }
        }
        if (pass == Layer::Opaque)
        {
            opaqueCount = count;
            if (isCamera == true)
            {
                if (description.ShouldMeasurePreparation == true)
                {
                    preparation.TraversalNanoseconds = time::NowTicks() - start;
                }
                preparation.BoundsTests = boundsTests;
                preparation.Retained = static_cast<uint32>(count);
            }
        }
    }
    // Representation/context separation follows Donald Revie, "Designing a Data-Driven Renderer",
    // GPU Pro 3, V.4, sections 4.4-4.8. Thanks for the explicit pass-context distinction;
    // Ludus uses copied concrete packets rather than the chapter's general object/XML pipeline.
    // See docs/architecture/renderer-systems-gems-review.md for consulted source details.
    if (mState->IsTransparent == true && opaqueCount > 1)
    {
        const auto drawsEarlier = [snapshot](const Candidate& left, const Candidate& right) noexcept {
            const SceneItem& first = snapshot->Items[left.Item].Input;
            const SceneItem& second = snapshot->Items[right.Item].Input;
            if (first.SortLayer != second.SortLayer)
            {
                return first.SortLayer < second.SortLayer;
            }
            return left.BoundsDepth == right.BoundsDepth ? first.SourceId < second.SourceId
                                                         : left.BoundsDepth > right.BoundsDepth;
        };
        if (StableSort(candidates.GetData(), scratch.GetData(), opaqueCount, drawsEarlier) == false)
        {
            return Status::CapacityExceeded;
        }
    }
    bool isOrdered = true;
    for (usize i = 1; mState->IsTransparent == false && i < opaqueCount; ++i)
    {
        if (MeshLess{}(candidates[i], candidates[i - 1]) == true)
        {
            isOrdered = false;
            break;
        }
    }
    // A globally ordered sequence stays unchanged by every stable subrange sort,
    // including heterogeneous batches. Avoid the quadratic overlap search in that
    // case; retain it for unordered packets to preserve equal-depth ownership.
    if (description.Reference == false && isOrdered == false)
    {
        LUDUS_PROFILE_SCOPE(RendererSortOpaquePackets);
        for (usize first = 0; first < opaqueCount;)
        {
            usize last = first + 1;
            for (; last < opaqueCount; ++last)
            {
                bool blocked = false;
                for (usize previous = first; previous < last; ++previous)
                {
                    if (Overlap(candidates[previous].Bounds, candidates[last].Bounds))
                    {
                        blocked = true;
                        break;
                    }
                }
                if (blocked)
                {
                    break;
                }
            }
            static_cast<void>(StableSort(candidates.GetData() + first, scratch.GetData(), last - first, MeshLess{}));
            first = last;
        }
    }
    if ((report.SourceIdOutput != nullptr || report.SelectedLodOutput != nullptr ||
         report.FoliageKeysOrNull != nullptr) &&
        report.DetailCapacity < count)
    {
        return Status::CapacityExceeded;
    }
    ViewReport result;
    result.FoliageKeysOrNull = report.FoliageKeysOrNull;
    result.SourceIdOutput = report.SourceIdOutput;
    result.SelectedLodOutput = report.SelectedLodOutput;
    result.DetailCapacity = report.DetailCapacity;
    result.Preparation = preparation;
    result.BoundsTests = boundsTests;
    result.CulledGroups = culledGroups;
    result.Visible = static_cast<uint32>(count);
    auto& instances = mState->Instances;
    view.DrawCount = 0;
    for (usize i = 0; i < count; ++i)
    {
        const auto& candidate = candidates[i];
        const auto& item = snapshot->Items[candidate.Item].Input;
        instances[i] = candidate.Data;
        result.LodObjects += candidate.Coarse ? 1U : 0U;
        result.TerrainErrorMetres = math::Max(result.TerrainErrorMetres, candidate.Terrain.ErrorMetres);
        result.TerrainErrorPixels = math::Max(result.TerrainErrorPixels, candidate.Terrain.ErrorPixels);
        if (candidate.MaterialSlot != NO_MATERIAL && mState->Materials[candidate.MaterialSlot].Lit)
        {
            const auto& material = mState->Materials[candidate.MaterialSlot];
            result.BakeFallbacks += material.HasBake && candidate.Data.Color.X == 0 ? 1U : 0U;
            result.ShadowFallbacks +=
                material.ShadowSlot != NO_SHADOW && (static_cast<uint32>(candidate.Data.Eye.W) & 1U) == 0 ? 1U : 0U;
        }
        const State::Item& source = snapshot->Items[candidate.Item];
        const usize level = candidate.Coarse == true ? 1 : 0;
        const bool isSkinned = source.SkinPoseSlots[0] != NO_SKIN_POSE;
        if (description.Reference == false && isSkinned == false && view.DrawCount != 0 &&
            view.Packets[view.DrawCount - 1].SkinPoseSlot == NO_SKIN_POSE &&
            view.Packets[view.DrawCount - 1].MeshSlot == candidate.MeshSlot &&
            view.Packets[view.DrawCount - 1].Terrain.Offset == candidate.Terrain.Offset &&
            view.Packets[view.DrawCount - 1].Pass == item.Pass &&
            view.Packets[view.DrawCount - 1].MaterialSlot == candidate.MaterialSlot &&
            view.Packets[view.DrawCount - 1].UniformSlot == candidate.UniformSlot)
        {
            ++view.Packets[view.DrawCount - 1].Count;
        }
        else
        {
            view.Packets[view.DrawCount++] = {candidate.MeshSlot,
                                              i,
                                              1,
                                              item.Pass,
                                              candidate.MaterialSlot,
                                              candidate.UniformSlot,
                                              candidate.Terrain,
                                              isSkinned == true ? source.SkinPoseSlots[level] : NO_SKIN_POSE,
                                              isSkinned == true ? source.SkinBindings[level] : rhi::BindingSetHandle{}};
        }
    }
    // Limit per-view work to the largest individually drawn opaque mesh. A
    // shared instance packet has multiple transforms. Block bounds describe
    // only the original indices, so preserve camera-selected terrain cuts.
    view.VisibleBlocks.Count = 0;
    if (description.Reference == false && description.ShadowCasters == false)
    {
        usize largest = 0;
        for (usize i = 0; i < view.DrawCount; ++i)
        {
            const State::Packet& packet = view.Packets[i];
            const State::MeshRecord& mesh = mState->MeshRecords[packet.MeshSlot];
            if (packet.Count == 1 && packet.Terrain.Count == 0 && packet.Pass == Layer::Opaque &&
                packet.MaterialSlot != NO_MATERIAL && mState->Materials[packet.MaterialSlot].Clustered == true &&
                mState->Materials[packet.MaterialSlot].Alpha == MaterialAlpha::Opaque &&
                mesh.Blocks.GetSize() > largest)
            {
                largest = mesh.Blocks.GetSize();
                view.RangePacket = i;
            }
        }
        if (largest > 0)
        {
            const State::Packet& packet = view.Packets[view.RangePacket];
            const State::MeshRecord& mesh = mState->MeshRecords[packet.MeshSlot];
            const SceneItem& item = snapshot->Items[candidates[packet.First].Item].Input;
            // Only spend packets saved by object culling and instancing. Keep
            // the original packet for shadows, reference and non-G-buffer draws.
            internal::FindVisibleRanges(mesh.Blocks,
                                        mesh.IndexCount,
                                        item.Transform,
                                        frustum,
                                        description.CullMargin,
                                        { .MaximumDraws = snapshot->Count - view.DrawCount + 1 },
                                        view.VisibleBlocks);
            if (internal::ShouldSplitDraw(view.VisibleBlocks, mesh.IndexCount) == false)
            {
                view.VisibleBlocks.Count = 0;
            }
        }
    }
    const usize ordinaryCount = count;
    if (snapshot->RootCount != 0)
    {
        status = mState->AppendFoliage(handle,
                                       *snapshot,
                                       description,
                                       frustum,
                                       debugDepthOffset,
                                       cameraForward,
                                       opaqueCount,
                                       view,
                                       result);
        if (status != Status::Ready)
        {
            return status;
        }
        count = result.Visible;
    }
    result.Submitted = static_cast<uint32>(snapshot->Count - snapshot->PartCount + snapshot->RootCount);
    result.Culled = result.Submitted - result.Visible;
    if (description.ShouldEncodePicking == true)
    {
        constexpr uint32 CHANNEL_BITS = 8;
        constexpr uint32 CHANNEL_MASK = (1U << CHANNEL_BITS) - 1;
        constexpr uint32 MAX_PICK_INDEX = (1U << (CHANNEL_BITS * 3)) - 1;
        if (count > MAX_PICK_INDEX)
        {
            return Status::CapacityExceeded;
        }
        if (description.WorldGrid.IsVisible == true || mState->HasVisibilityInputs == true ||
            mState->IsTransparent == true || mState->FlatUniforms.Count != 0 || ordinaryCount != opaqueCount)
        {
            return Status::Unsupported;
        }
        for (usize draw = 0; draw < view.DrawCount; ++draw)
        {
            const State::Packet& packet = view.Packets[draw];
            if (packet.MaterialSlot != NO_MATERIAL && mState->Materials[packet.MaterialSlot].Lit == true)
            {
                return Status::Unsupported;
            }
            // A negative W requests the material recipe's ID output after its usual alpha test.
            const float32 mode = packet.MaterialSlot == NO_MATERIAL ? 1.0F : -1.0F;
            for (usize i = packet.First; i < packet.First + packet.Count; ++i)
            {
                const uint32 id = static_cast<uint32>(i + 1);
                instances[i].Color = {static_cast<float32>(id & CHANNEL_MASK) / CHANNEL_MASK,
                                      static_cast<float32>((id >> CHANNEL_BITS) & CHANNEL_MASK) / CHANNEL_MASK,
                                      static_cast<float32>(id >> (2 * CHANNEL_BITS)) / CHANNEL_MASK,
                                      mode};
            }
        }
    }
    status = Status::Ready;
    if (description.ShouldPrepareMotion == true)
    {
        status = mState->PrepareMotionInstances(*snapshot, description, opaqueCount, view);
        if (Accepted(status) == false)
        {
            return status;
        }
    }
    const Status motionStatus = status;
    status = Status::Ready;
    if (count != 0)
    {
        const usize bytes = count * sizeof(Instance);
        result.InstanceBytes = bytes;
        if (description.ScheduledUpload)
        {
            status = rhi::RequestBufferUpload(mState->Device,
                                              {rhi::BufferRole::Vertex, bytes},
                                              reinterpret_cast<const uint8*>(instances.GetData()),
                                              bytes,
                                              view.Upload);
            view.UploadOwned = status == Status::Pending;
        }
        else
        {
            status = rhi::CreateBuffer(mState->Device,
                                       {rhi::BufferRole::Vertex, bytes},
                                       {reinterpret_cast<const uint8*>(instances.GetData()), bytes},
                                       view.Instances);
        }
        if (Accepted(status) == false)
        {
            static_cast<void>(rhi::Destroy(mState->Device, view.MotionInstances));
            view.MotionInstances = {};
            view.HasMotion = false;
            return status;
        }
    }
    status = motionStatus == Status::Pending ? motionStatus : status;
    view.Grid = Move(gridBuffers);
    if (view.Grid.Get() != nullptr)
    {
        mState->HostBytes += sizeof(WorldGridBuffers);
        view.Grid->PipelineCount = mState->Hdr == true ? WORLD_GRID_PIPELINE_COUNT : WORLD_GRID_HDR_PIPELINE;
    }
    view.Depth = description.Depth;
    view.ShouldRenderWater = description.ShouldRenderRasterWater;
    view.ShouldRenderGlass = description.RasterClearGlassThicknessMetres > 0;
    view.Visible = count;
    view.SnapshotSlot = Access::Slot(handle);
    ++mState->SnapshotRecords[view.SnapshotSlot].References;
    view.Used = view.Owned = true;
    view.HasRetry = false;
    result.Draws = static_cast<uint32>(view.DrawCount + (view.Grid.Get() == nullptr      ? 0
                                                         : view.Grid->IsAnalytic == true ? 2
                                                                                         : 1));
    const usize foliageCount = count - ordinaryCount;
    result.Reported = static_cast<uint32>(math::Min(count, sizeof(result.SourceIds) / sizeof(result.SourceIds[0])));
    const usize details =
        result.SourceIdOutput != nullptr || result.SelectedLodOutput != nullptr || result.FoliageKeysOrNull != nullptr
            ? count
            : result.Reported;
    for (usize i = 0; i < details; ++i)
    {
        const bool isRoot = i >= opaqueCount && i < opaqueCount + foliageCount;
        const usize ordinary = i < opaqueCount + foliageCount ? i : i - foliageCount;
        const usize itemIndex = isRoot == true ? mState->Order[i - opaqueCount].ItemIndex : candidates[ordinary].Item;
        const SceneItem& source = snapshot->Items[itemIndex].Input;
        const bool isCoarse = isRoot == true ? mState->Order[i - opaqueCount].IsCoarse : candidates[ordinary].Coarse;
        if (i < result.Reported)
        {
            result.SourceIds[i] = source.SourceId;
            result.SelectedLods[i] = isCoarse;
        }
        if (result.SourceIdOutput != nullptr)
        {
            result.SourceIdOutput[i] = source.SourceId;
        }
        if (result.SelectedLodOutput != nullptr)
        {
            result.SelectedLodOutput[i] = isCoarse;
        }
        if (result.FoliageKeysOrNull != nullptr)
        {
            FoliageKey key;
            if (isRoot == true)
            {
                const FoliageStand::Root& root = source.FoliageOrNull->Roots[mState->Order[i - opaqueCount].Placement];
                key = {source.FoliageOrNull->Domain, root.CellX, root.CellZ, root.Layer, root.Slot};
            }
            result.FoliageKeysOrNull[i] = key;
        }
    }
    report = result;
    output = Access::Make<PreparedView>({mState->Owner, view.Generation, slot});
    return gridStatus == Status::Pending ? gridStatus : status;
}
Status Renderer::GetStatus(PreparedView handle) const noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    auto* view = Resolve(mState->ViewRecords, mState->Owner, handle);
    if (view == nullptr)
    {
        return Status::InvalidHandle;
    }
    rhi::RasterCapabilities caps;
    const auto status = rhi::GetRasterCapabilities(mState->Device, caps);
    if (status != Status::Ready)
    {
        return status;
    }
    if (view->UploadOwned)
    {
        const auto upload = rhi::GetStatus(mState->Device, view->Upload);
        if (upload != Status::Ready)
        {
            return upload;
        }
        const auto taken = rhi::TakeUploadedBuffer(mState->Device, view->Upload, view->Instances);
        if (taken != Status::Ready)
        {
            return taken;
        }
        view->UploadOwned = false;
    }
    if (view->Grid.Get() != nullptr)
    {
        const usize pipelineCount = view->Grid->PipelineCount;
        for (usize i = 0; i < pipelineCount; ++i)
        {
            const Status ready = rhi::GetStatus(mState->Device, mState->GridPipelines[i]);
            if (ready != Status::Ready)
            {
                return ready;
            }
            if (view->Grid->IsAnalytic == true)
            {
                const Status analyticReady = rhi::GetStatus(mState->Device, mState->AnalyticGridPipelines[i]);
                if (analyticReady != Status::Ready)
                {
                    return analyticReady;
                }
            }
        }
        const WorldGridBuffers& grid = *view->Grid;
        const rhi::BufferHandle buffers[]{grid.Vertices, grid.Indices, grid.Instances};
        for (rhi::BufferHandle buffer : buffers)
        {
            const Status ready = rhi::GetStatus(mState->Device, buffer);
            if (ready != Status::Ready)
            {
                return ready;
            }
        }
    }
    for (usize i = 0; i < view->DrawCount; ++i)
    {
        if (view->Packets[i].SkinPoseSlot != NO_SKIN_POSE && mState->SkinPoses.HasCompute() == false)
        {
            const Status ready = rhi::GetStatus(mState->Device, view->Packets[i].SkinBindings);
            if (ready != Status::Ready)
            {
                return ready;
            }
        }
        if (view->Packets[i].HasFoliageWind == true)
        {
            const Status ready = rhi::GetStatus(mState->Device, view->Packets[i].FoliageWindBindings);
            if (ready != Status::Ready)
            {
                return ready;
            }
        }
    }
    if (view->HasFoliageWindBuffer == true)
    {
        const Status ready = rhi::GetStatus(mState->Device, view->FoliageWindBuffer);
        if (ready != Status::Ready)
        {
            return ready;
        }
    }
    if (view->HasMotion == true && view->MotionCount != 0)
    {
        const Status ready = rhi::GetStatus(mState->Device, view->MotionInstances);
        if (ready != Status::Ready)
        {
            return ready;
        }
    }
    return view->Visible == 0 ? Status::Ready : rhi::GetStatus(mState->Device, view->Instances);
}
Status Renderer::InitializeMotion(const rhi::RasterShaderDescription& rigidVertex,
                                  const rhi::RasterShaderDescription& fragment,
                                  const rhi::RasterShaderDescription* skinnedVertexOrNull) noexcept
{
    if (mState.Get() == nullptr || mState->Setup != Status::Ready)
    {
        return Status::NotReady;
    }
    State& s = *mState;
    const Status admitted = RendererAdmission(s.Device);
    if (admitted != Status::Ready)
    {
        return admitted;
    }
    rhi::RasterCapabilities capabilities;
    const Status ready = rhi::GetRasterCapabilities(s.Device, capabilities);
    if (ready != Status::Ready)
    {
        return ready;
    }
    if (skinnedVertexOrNull != nullptr && PollComputeSkinning() == Status::Pending)
    {
        return Status::NotReady;
    }
    if (capabilities.HdrColor == false || s.HasVisibilityInputs == true || s.IsTransparent == true ||
        (skinnedVertexOrNull != nullptr && CanReadSkinBuffers(s.Device) == false))
    {
        return Status::Unsupported;
    }
    usize bytes = 0;
    if (TryMultiply(usize(s.Capacities.Objects), sizeof(internal::MotionInstance), bytes) == false ||
        bytes > s.Capacities.HostBytes - s.HostBytes)
    {
        return Status::CapacityExceeded;
    }
    Array<internal::MotionInstance> instances;
    if (instances.TryEnsureCapacity(s.Capacities.Objects) == false ||
        instances.TryResize(s.Capacities.Objects) == false)
    {
        return Status::OutOfMemory;
    }
    rhi::BindingLayoutHandle skinLayout;
    if (skinnedVertexOrNull != nullptr)
    {
        const Status layout = s.SkinPoses.GetMotionLayout(s.Device, skinLayout);
        if (layout != Status::Ready)
        {
            return layout;
        }
    }
    const Status status = s.Motion.Initialize(s.Device,
                                              sizeof(Vertex),
                                              rigidVertex,
                                              skinnedVertexOrNull,
                                              fragment,
                                              skinLayout,
                                              s.SkinPoses.HasCompute());
    if (Accepted(status) == true)
    {
        s.MotionInstances = Move(instances);
        s.HostBytes += bytes;
    }
    return status;
}
Status Renderer::PollMotion() noexcept
{
    return mState.Get() == nullptr ? Status::NotReady : mState->Motion.Poll(mState->Device);
}
Status Renderer::State::PrepareMotionInstances(const SnapshotRecord& snapshot,
                                               const ViewDescription& description,
                                               usize opaqueCount,
                                               ViewRecord& inoutView) noexcept
{
    for (usize i = 0; i < opaqueCount; ++i)
    {
        const Candidate& candidate = Candidates[i];
        const Item& item = snapshot.Items[candidate.Item];
        const usize pose = item.SkinPoseSlots[candidate.Coarse == true ? 1 : 0];
        const math::Affine3& previousTransform =
            item.Input.HasPreviousTransform == true ? item.Input.PreviousTransform : item.Input.Transform;
        const math::Matrix4& previousWorldToClip =
            description.HasPreviousCamera == true ? description.PreviousWorldToClip : description.WorldToClip;
        const math::Matrix4 previousClip = previousWorldToClip * Matrix(previousTransform);
        if (math::IsFinite(previousClip) == false)
        {
            return Status::InvalidDescription;
        }
        const math::Matrix4 previousRows = math::Transpose(previousClip);
        internal::MotionInstance& instance = MotionInstances[i];
        for (usize row = 0; row < CLIP_ROW_COUNT; ++row)
        {
            instance.Rows[row] = candidate.Data.Rows[row];
            instance.PreviousRows[row] = previousRows.Columns[row];
        }
        const bool hasHistory = description.HasPreviousCamera == true && item.Input.HasPreviousTransform == true &&
                                (pose == NO_SKIN_POSE || SkinPoses.HasHistory(pose) == true);
        instance.History = {hasHistory == true ? 1.0F : 0.0F, 0, 0, 0};
    }
    Status status = Status::Ready;
    if (opaqueCount != 0)
    {
        const usize bytes = opaqueCount * sizeof(internal::MotionInstance);
        status = rhi::CreateBuffer(Device,
                                   {rhi::BufferRole::Vertex, bytes},
                                   {reinterpret_cast<const uint8*>(MotionInstances.GetData()), bytes},
                                   inoutView.MotionInstances);
    }
    inoutView.MotionCount = opaqueCount;
    inoutView.HasMotion = Accepted(status);
    return status;
}
Status Renderer::DrawMotionView(PreparedView handle, const rhi::RasterPassDescription& description) noexcept
{
    Status status = GetStatus(handle);
    if (status != Status::Ready)
    {
        return status;
    }
    const State& s = *mState;
    const State::ViewRecord& view = s.ViewRecords[Access::Slot(handle)];
    if (view.HasMotion == false)
    {
        return Status::InvalidDescription;
    }
    rhi::TextureDescription texture;
    status = rhi::GetTextureDescription(s.Device, description.Color, texture);
    if (status != Status::Ready)
    {
        return status;
    }
    if (texture.Attachment == false || texture.Format != rhi::RasterFormat::Rgba16Float)
    {
        return Status::Unsupported;
    }
    const auto hasMotion = [&s, &view](const State::Packet& packet) noexcept {
        return packet.Pass == Layer::Opaque && packet.First < view.MotionCount &&
               (packet.MaterialSlot == NO_MATERIAL || s.Materials[packet.MaterialSlot].Alpha == MaterialAlpha::Opaque);
    };
    for (usize i = 0; i < view.DrawCount; ++i)
    {
        if (hasMotion(view.Packets[i]) == true && view.Packets[i].SkinPoseSlot != NO_SKIN_POSE &&
            s.Motion.HasSkinning() == false)
        {
            return Status::Unsupported;
        }
    }
    const bool isReverse = view.Depth == DepthConvention::ReverseZ;
    rhi::RasterPassDescription pass = description;
    pass.ClearDepth = isReverse == true ? 0.0F : 1.0F;
    status = rhi::BeginRasterPass(s.Device, pass);
    for (usize i = 0; i < view.DrawCount && status == Status::Ready; ++i)
    {
        const State::Packet& packet = view.Packets[i];
        if (hasMotion(packet) == false)
        {
            continue;
        }
        const State::MeshRecord& mesh = s.MeshRecords[packet.MeshSlot];
        const bool isSkinned = packet.SkinPoseSlot != NO_SKIN_POSE;
        const rhi::RasterVertexSlice slices[]{
            {s.GetDrawVertices(mesh, packet.SkinPoseSlot), 0, mesh.VertexCount * sizeof(Vertex)},
            {view.MotionInstances,
             packet.First * sizeof(internal::MotionInstance),
             packet.Count * sizeof(internal::MotionInstance)}};
        status = rhi::DrawIndexed(
            s.Device,
            {s.Motion.GetPipeline(isSkinned, isReverse),
             isSkinned == true ? s.SkinPoses.GetMotionBindings(packet.SkinPoseSlot) : s.Motion.GetRigidBindings(),
             slices,
             mesh.Indices,
             packet.Terrain.Offset,
             packet.Terrain.Count == 0 ? mesh.IndexCount : packet.Terrain.Count,
             mesh.VertexCount,
             packet.Count});
    }
    return status;
}
Status Renderer::Submit(PreparedView handle, rhi::SurfaceHandle surface, rhi::SubmissionToken& completion) noexcept
{
    auto status = GetStatus(handle);
    if (status != Status::Ready)
    {
        return status;
    }
    auto& view = mState->ViewRecords[Access::Slot(handle)];
    for (usize i = 0; i < view.DrawCount; ++i)
    {
        const auto material = view.Packets[i].MaterialSlot;
        if (material != NO_MATERIAL && mState->Materials[material].Lit)
        {
            return Status::Unsupported;
        }
    }
    if (view.Depth != DepthConvention::Conventional)
    {
        return Status::InvalidDescription;
    }
    if (view.HasRetry == false)
    {
        status = rhi::BeginCommands(mState->Device, view.Retry);
        if (status != Status::Ready)
        {
            return status;
        }
        view.HasRetry = true;
        bool hasRecordedGrid = false;
        const auto recordGrid = [&]() noexcept {
            hasRecordedGrid = true;
            if (view.Grid.Get() == nullptr)
            {
                return Status::Ready;
            }
            const WorldGridBuffers& grid = *view.Grid;
            const rhi::RasterVertexSlice slices[]{{grid.Vertices, 0, WORLD_GRID_VERTEX_COUNT * sizeof(Vertex)},
                                                  {grid.Instances, 0, grid.Count * sizeof(Instance)}};
            if (grid.IsAnalytic == true)
            {
                const rhi::RasterVertexSlice planeSlices[]{
                    {grid.Vertices, WORLD_GRID_VERTEX_COUNT * sizeof(Vertex), WORLD_GRID_VERTEX_COUNT * sizeof(Vertex)},
                    {grid.Instances, grid.Count * sizeof(Instance), sizeof(Instance)}};
                const Status plane = rhi::RecordDraw(mState->Device,
                                                     view.Retry,
                                                     {mState->AnalyticGridPipelines[0],
                                                      mState->Bindings,
                                                      planeSlices,
                                                      grid.Indices,
                                                      0,
                                                      WORLD_GRID_INDEX_COUNT,
                                                      WORLD_GRID_VERTEX_COUNT,
                                                      1});
                if (plane != Status::Ready)
                {
                    return plane;
                }
            }
            return rhi::RecordDraw(mState->Device,
                                   view.Retry,
                                   {mState->GridPipelines[0],
                                    mState->Bindings,
                                    slices,
                                    grid.Indices,
                                    0,
                                    WORLD_GRID_INDEX_COUNT,
                                    WORLD_GRID_VERTEX_COUNT,
                                    grid.Count});
        };
        for (usize i = 0; i < view.DrawCount; ++i)
        {
            const auto& packet = view.Packets[i];
            if (packet.Pass == Layer::Overlay && hasRecordedGrid == false)
            {
                status = recordGrid();
                if (status != Status::Ready)
                {
                    break;
                }
            }
            const auto& mesh = mState->MeshRecords[packet.MeshSlot];
            const rhi::RasterVertexSlice slices[]{
                {mState->GetDrawVertices(mesh, packet.SkinPoseSlot), 0, mesh.VertexCount * sizeof(Vertex)},
                {view.Instances, packet.First * sizeof(Instance), packet.Count * sizeof(Instance)}};
            auto pipeline = packet.Pass == Layer::Opaque ? mState->Opaque : mState->Overlay;
            rhi::BindingSetHandle bindings = packet.UniformSlot != NO_UNIFORM
                                                 ? mState->UniformSets.GetBindings(packet.UniformSlot)
                                                 : mState->Bindings;
            if (packet.MaterialSlot != NO_MATERIAL)
            {
                const auto& material = mState->Materials[packet.MaterialSlot];
                pipeline = mState->Programs[material.ProgramSlot].Pipelines[packet.Pass == Layer::Opaque ? 0 : 2];
                bindings = material.Bindings;
            }
            status = rhi::RecordDraw(mState->Device,
                                     view.Retry,
                                     {pipeline,
                                      bindings,
                                      slices,
                                      mesh.Indices,
                                      packet.Terrain.Offset,
                                      packet.Terrain.Count == 0 ? mesh.IndexCount : packet.Terrain.Count,
                                      mesh.VertexCount,
                                      packet.Count});
            if (status != Status::Ready)
            {
                break;
            }
        }
        if (status == Status::Ready && hasRecordedGrid == false)
        {
            status = recordGrid();
        }
        if (status == Status::Ready)
        {
            status = rhi::FinishCommands(mState->Device, view.Retry);
        }
        if (status != Status::Ready)
        {
            static_cast<void>(rhi::DiscardCommands(mState->Device, view.Retry));
            view.HasRetry = false;
            return status;
        }
    }
    status = rhi::SubmitCommands(mState->Device, surface, view.Retry, completion);
    if (status == Status::Ready)
    {
        view.HasRetry = false;
    }
    else if (status != Status::NotReady)
    {
        static_cast<void>(rhi::DiscardCommands(mState->Device, view.Retry));
        view.HasRetry = false;
    }
    return status;
}
Status Renderer::Release(PreparedView& handle) noexcept
{
    if (mState.Get() == nullptr || Resolve(mState->ViewRecords, mState->Owner, handle) == nullptr)
    {
        return Status::InvalidHandle;
    }
    mState->DropView(Access::Slot(handle));
    handle = {};
    return Status::Ready;
}

Status Renderer::InitializeLighting(const rhi::RasterShaderDescription& outputVertex,
                                    const rhi::RasterShaderDescription& outputFragment,
                                    const rhi::RasterShaderDescription& shadowFragment) noexcept
{
    if (mState.Get() == nullptr || mState->ViewsSetup != Status::Ready)
    {
        return Status::NotReady;
    }
    auto& s = *mState;
    if (s.LightingSetup != Status::NotReady)
    {
        return Status::InvalidState;
    }
    if (outputVertex.Artifact.Stage != rhi::ShaderStage::Vertex || outputVertex.Inputs.GetSize() != 1 ||
        outputVertex.Inputs[0].Location != 0 || outputVertex.Inputs[0].Format != rhi::RasterVertexFormat::Float4 ||
        outputVertex.Bindings.IsEmpty() == false || outputFragment.Artifact.Stage != rhi::ShaderStage::Fragment ||
        outputFragment.Inputs.IsEmpty() == false ||
        outputFragment.Bindings.GetSize() != OUTPUT_FRAGMENT_BINDING_COUNT ||
        outputFragment.UniformMembers.GetSize() != 1 || outputFragment.UniformMembers[0].Binding != 0 ||
        outputFragment.UniformMembers[0].Name != "Output" || outputFragment.UniformMembers[0].Offset != 0 ||
        outputFragment.UniformMembers[0].Shape != rhi::RasterUniformShape::Float4 ||
        shadowFragment.Artifact.Stage != rhi::ShaderStage::Fragment || shadowFragment.Inputs.IsEmpty() == false ||
        shadowFragment.Bindings.IsEmpty() == false)
    {
        return Status::InvalidDescription;
    }
    const rhi::RasterBinding bindings[]{{0, rhi::RasterBindingKind::UniformBuffer, rhi::RasterVisibility::Fragment, 16},
                                        {1, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
                                        {2, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0}};
    for (const auto& expected : bindings)
    {
        bool found = false;
        for (const auto& binding : outputFragment.Bindings)
        {
            found |= binding.Binding == expected.Binding && binding.Kind == expected.Kind &&
                     binding.Visibility == expected.Visibility && binding.MinSize == expected.MinSize;
        }
        if (found == false)
        {
            return Status::InvalidDescription;
        }
    }
    rhi::RasterCapabilities caps;
    auto status = rhi::GetRasterCapabilities(s.Device, caps);
    if (status != Status::Ready)
    {
        return status;
    }
    s.Hdr = caps.HdrColor;
    status = rhi::CreateRasterShader(s.Device, outputVertex, s.OutputVertex);
    if (Accepted(status))
    {
        status = rhi::CreateRasterShader(s.Device, outputFragment, s.OutputFragment);
    }
    if (Accepted(status))
    {
        status = rhi::CreateRasterShader(s.Device, shadowFragment, s.FlatShadowFragment);
    }
    if (Accepted(status))
    {
        status = rhi::CreateBindingLayout(s.Device, bindings, s.OutputLayout);
    }
    s.LightingSetup = Accepted(status) ? Status::Pending : status;
    return Accepted(status) ? PollLighting() : status;
}
Status Renderer::PollLighting() noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::NotReady;
    }
    auto& s = *mState;
    if (s.LightingSetup != Status::Pending)
    {
        return s.LightingSetup;
    }
    const Status prerequisites[]{rhi::GetStatus(s.Device, s.OutputVertex),
                                 rhi::GetStatus(s.Device, s.OutputFragment),
                                 rhi::GetStatus(s.Device, s.FlatShadowFragment),
                                 rhi::GetStatus(s.Device, s.OutputLayout)};
    for (auto ready : prerequisites)
    {
        if (ready != Status::Ready)
        {
            if (ready != Status::Pending)
            {
                s.LightingSetup = ready;
            }
            return ready;
        }
    }
    const rhi::RasterVertexStream quadStreams[]{{16, false}};
    const rhi::RasterVertexAttribute quadAttributes[]{{0, 0, 0, rhi::RasterVertexFormat::Float4}};
    const StaticArray<rhi::RasterVertexStream, FLAT_STREAM_COUNT>& streams =
        mState->HasVisibilityInputs == true ? VISIBILITY_STREAMS : FLAT_STREAMS;
    const rhi::RasterVertexAttribute* attributes =
        mState->HasVisibilityInputs == true ? VISIBILITY_ATTRIBUTES.GetData() : FLAT_ATTRIBUTES.GetData();
    const usize attributeCount =
        mState->HasVisibilityInputs == true ? VISIBILITY_ATTRIBUTE_COUNT : FLAT_ATTRIBUTE_COUNT;
    rhi::RasterPipelineHandle* targets[]{&s.OutputPipelines[0],
                                         &s.OutputPipelines[1],
                                         &s.FlatShadow,
                                         &s.HdrFlat[0],
                                         &s.HdrFlat[1],
                                         &s.HdrFlat[2]};
    const uint32 total = s.Hdr ? 6U : 3U;
    while (s.LightingPhase <= total)
    {
        if (s.LightingPhase != 0)
        {
            const auto ready = rhi::GetStatus(s.Device, *targets[s.LightingPhase - 1]);
            if (ready != Status::Ready)
            {
                if (ready != Status::Pending)
                {
                    s.LightingSetup = ready;
                }
                return ready;
            }
        }
        if (s.LightingPhase == total)
        {
            return s.LightingSetup = Status::Ready;
        }
        const auto phase = s.LightingPhase;
        rhi::RasterPipelineDescription description;
        if (phase < 2)
        {
            description = {s.OutputVertex, s.OutputFragment, s.OutputLayout, quadStreams, quadAttributes};
            description.Target = phase == 0 ? rhi::RasterTarget::Surface : rhi::RasterTarget::Rgba8Unorm;
        }
        else
        {
            description = {s.Vertex,
                           phase == 2 ? s.FlatShadowFragment : s.Fragment,
                           s.Layout,
                           {streams.GetData(), streams.GetSize()},
                           {attributes, attributeCount},
                           phase != 5,
                           phase == 5};
            description.Target = phase == 2 ? rhi::RasterTarget::Rgba8Unorm : rhi::RasterTarget::Rgba16Float;
            description.DepthWrite = phase != 5;
            description.DepthCompare = phase == 4 ? rhi::RasterDepthCompare::Greater : rhi::RasterDepthCompare::Less;
        }
        const auto created = rhi::CreateRasterPipeline(s.Device, description, *targets[phase]);
        if (Accepted(created) == false)
        {
            return s.LightingSetup = created;
        }
        ++s.LightingPhase;
        if (created == Status::Pending)
        {
            return created;
        }
    }
    return s.LightingSetup;
}
Status Renderer::CreateLitMaterial(MaterialProgram program,
                                   const LitMaterialDescription& description,
                                   MaterialVersion& output,
                                   LightSelection& report) noexcept
{
    return createLitMaterial(program, description, output, report, nullptr);
}
Status Renderer::createLitMaterial(MaterialProgram program,
                                   const LitMaterialDescription& description,
                                   MaterialVersion& outMaterial,
                                   LightSelection& outSelection,
                                   const internal::DeferredShadowAtlas* deferredAtlasOrNull) noexcept
{
    if (mState.Get() == nullptr || mState->LightingSetup != Status::Ready)
    {
        return Status::NotReady;
    }
    const usize directionalShadowCount = deferredAtlasOrNull != nullptr ? deferredAtlasOrNull->DirectionalCount : 0;
    const usize nearShadowCount = deferredAtlasOrNull != nullptr ? deferredAtlasOrNull->NearCount : 0;
    const usize skyVisibilityCount = deferredAtlasOrNull != nullptr ? deferredAtlasOrNull->SkyCount : 0;
    const usize lightRegionCount = directionalShadowCount + nearShadowCount;
    const usize leadingShadowCount = directionalShadowCount + skyVisibilityCount;
    if (directionalShadowCount > SHADOW_REGION_CAPACITY ||
        lightRegionCount + skyVisibilityCount > SHADOW_REGION_CAPACITY ||
        (skyVisibilityCount != 0 && skyVisibilityCount != SKY_VISIBILITY_DIRECTION_COUNT) ||
        (deferredAtlasOrNull != nullptr && leadingShadowCount != 0 &&
         (deferredAtlasOrNull->WidthTexels == 0 || deferredAtlasOrNull->HeightTexels == 0)))
    {
        return Status::InvalidDescription;
    }
    auto& s = *mState;
    const auto* p = Resolve(s.Programs, s.Owner, program);
    if (p == nullptr)
    {
        return Status::InvalidHandle;
    }
    if (p->Lit == false)
    {
        return Status::InvalidDescription;
    }
    auto bounded = [](math::Vector3 value) noexcept {
        return math::IsFinite(value) && value.X >= 0 && value.Y >= 0 && value.Z >= 0 && value.X <= 10000 &&
               value.Y <= 10000 && value.Z <= 10000;
    };
    if (content::scene_format::IsMaterialScatteringValid(description.Scattering) == false ||
        (description.Scattering.Model == content::scene_format::MaterialModel::Program &&
         content::scene_format::IsMaterialProgramValid(description.Program) == false) ||
        internal::IsReferenceCoatingSupported(description.Scattering) == false ||
        internal::IsReferenceDielectricSupported(description.Scattering) == false ||
        (content::scene_format::RequiresZeroMetallic(description.Scattering.Model) == true &&
         description.Metallic != 0))
    {
        return Status::InvalidDescription;
    }
    const BakedLighting& bake = description.Bake;
    if ((p->IsBakeBindingOmitted == true && rhi::IsNull(bake.Texture) == false) ||
        description.BakedDirectLightIds.IsValid() == false ||
        description.BakedDirectLightIds.GetSize() > MAX_DIRECT_LIGHTS ||
        (description.BakedDirectLightIds.IsEmpty() == false && rhi::IsNull(bake.Texture) == true))
    {
        return Status::InvalidDescription;
    }
    const BakedGiProbeVolume& probes = description.ProbeVolume;
    const bool hasProbes = rhi::IsNull(probes.Texture) == false;
    if (hasProbes == true)
    {
        if (p->HasAuthoredProfile == false || rhi::IsNull(bake.Texture) == false ||
            IsGiProbeGridValid(probes.Grid) == false || internal::CountGiProbes(probes.Grid) == 0 ||
            bounded({probes.IrradianceScale, 0, 0}) == false)
        {
            return Status::InvalidDescription;
        }
        rhi::TextureDescription texture;
        const Status textureStatus = rhi::GetTextureDescription(s.Device, probes.Texture, texture);
        if (textureStatus != Status::Ready)
        {
            return textureStatus;
        }
        if (texture.Format != rhi::RasterFormat::Rgba8Unorm || texture.MipLevels != 1 || texture.Attachment == true ||
            HasGiProbeAtlasExtent(probes.Grid, texture.Width, texture.Height) == false)
        {
            return Status::InvalidDescription;
        }
        const Status ready = rhi::GetStatus(s.Device, probes.Texture);
        if (ready != Status::Ready)
        {
            return ready == Status::Pending ? Status::NotReady : ready;
        }
    }
    if (math::IsFinite(description.Metallic) == false || description.Metallic < 0 || description.Metallic > 1 ||
        math::IsFinite(description.Roughness) == false || description.Roughness < MIN_ROUGHNESS ||
        description.Roughness > 1 || bounded(description.Emission) == false ||
        bounded(description.EnvironmentIrradiance) == false || bounded(description.EnvironmentRadiance) == false ||
        math::IsFinite(description.EnvironmentGroundScale) == false || description.EnvironmentGroundScale < 0 ||
        description.EnvironmentGroundScale > 1 || bounded(bake.Scale) == false ||
        math::IsFinite(bake.UvTransform) == false || math::IsFinite(bake.Transform) == false)
    {
        return Status::InvalidDescription;
    }
    if (math::IsFinite(description.NormalScale) == false || description.NormalScale < 0 || description.NormalScale > 8)
    {
        return Status::InvalidDescription;
    }
    if (static_cast<uint8>(description.DebugView) > static_cast<uint8>(MaterialDebugView::BaseColor))
    {
        return Status::InvalidDescription;
    }
    if (math::IsFinite(description.CliffRepeatMetres) == false || description.CliffRepeatMetres < 0 ||
        math::IsFinite(description.CliffOriginWorld) == false)
    {
        return Status::InvalidDescription;
    }
    if (description.CliffRepeatMetres > 0)
    {
        if (math::IsFinite(1 / description.CliffRepeatMetres) == false || rhi::IsNull(description.SurfaceMap) == true ||
            description.Surface.Sampler.U != rhi::RasterAddress::Repeat ||
            description.Surface.Sampler.V != rhi::RasterAddress::Repeat)
        {
            return Status::InvalidDescription;
        }
        if (p->HasAuthoredProfile == false || description.Surface.Alpha != MaterialAlpha::Opaque ||
            description.Scattering.Model != content::scene_format::MaterialModel::MetallicRoughness ||
            description.IsRasterWater == true || rhi::IsNull(description.EmissionMap) == false)
        {
            return Status::Unsupported;
        }
    }
    const bool isTerrainLayered = rhi::IsNull(description.TerrainControlMap) == false;
    if (isTerrainLayered == true)
    {
        const Status terrain = ValidateTerrainMaps(s.Device, description);
        if (terrain != Status::Ready)
        {
            return terrain;
        }
        if (p->HasAuthoredProfile == false || description.Surface.Alpha != MaterialAlpha::Opaque ||
            description.Scattering.Model != content::scene_format::MaterialModel::MetallicRoughness ||
            description.IsRasterWater == true)
        {
            return Status::Unsupported;
        }
    }
    if (description.MaterialUvSet > 1 ||
        (description.MaterialUvSet != 0 && description.AreAuthoredInputsEnabled == false) ||
        (description.AreAuthoredInputsEnabled == true && p->HasAuthoredProfile == false) ||
        (description.EnvironmentOrNull != nullptr && p->HasAuthoredProfile == false))
    {
        return Status::Unsupported;
    }
    if (description.EnvironmentOrNull != nullptr)
    {
        const internal::EnvironmentData* environmentOrNull = Access::GetEnvironment(description.EnvironmentOrNull);
        if (environmentOrNull == nullptr ||
            rhi::GetStatus(s.Device, environmentOrNull->Texture) == Status::InvalidHandle)
        {
            return Status::InvalidDescription;
        }
        const Status ready = description.EnvironmentOrNull->GetStatus();
        if (ready != Status::Ready)
        {
            return ready == Status::Pending ? Status::NotReady : ready;
        }
    }
    if (rhi::IsNull(description.EmissionMap) == false)
    {
        if (p->HasAuthoredProfile == false)
        {
            return Status::Unsupported;
        }
        rhi::TextureDescription texture;
        const Status ready = rhi::GetTextureDescription(s.Device, description.EmissionMap, texture);
        if (ready != Status::Ready)
        {
            return ready;
        }
        if (texture.Format != rhi::RasterFormat::Rgba8Unorm && texture.Format != rhi::RasterFormat::Rgba8Srgb)
        {
            return Status::Unsupported;
        }
        if (texture.Attachment == true || texture.Dimension != rhi::TextureDimension::D2)
        {
            return Status::InvalidDescription;
        }
        const Status upload = rhi::GetStatus(s.Device, description.EmissionMap);
        if (upload != Status::Ready)
        {
            return upload == Status::Pending ? Status::NotReady : upload;
        }
    }
    if (rhi::IsNull(description.SurfaceMap) == false)
    {
        if (p->HasSurfaceMapProfile == false)
        {
            return Status::Unsupported;
        }
        rhi::TextureDescription texture;
        Status ready = rhi::GetTextureDescription(s.Device, description.SurfaceMap, texture);
        if (ready != Status::Ready)
        {
            return ready;
        }
        if (texture.Format != rhi::RasterFormat::Rgba8Unorm || texture.Attachment == true ||
            (description.Surface.Lod != -1 &&
             (description.Surface.Lod < 0 || description.Surface.Lod > static_cast<float32>(texture.MipLevels - 1))))
        {
            return Status::InvalidDescription;
        }
        ready = rhi::GetStatus(s.Device, description.SurfaceMap);
        if (ready != Status::Ready)
        {
            return ready == Status::Pending ? Status::NotReady : ready;
        }
    }
    const bool clustered = description.Clusters != nullptr;
    if (p->Clustered != clustered)
    {
        return Status::InvalidDescription;
    }
    if (clustered == true && s.ClusterScratch.Get() == nullptr)
    {
        if (sizeof(LightClusters) > s.Capacities.HostBytes - s.HostBytes)
        {
            return Status::CapacityExceeded;
        }
        LightClusters* workspaceOrNull = new (std::nothrow) LightClusters;
        if (workspaceOrNull == nullptr)
        {
            return Status::OutOfMemory;
        }
        s.ClusterScratch.Reset(workspaceOrNull);
        s.HostBytes += sizeof(LightClusters);
    }
    auto* clusters = s.ClusterScratch.Get();
    if (s.LitScratch.Get() == nullptr)
    {
        if (sizeof(LitMaterialScratch) > s.Capacities.HostBytes - s.HostBytes)
        {
            return Status::CapacityExceeded;
        }
        LitMaterialScratch* workspaceOrNull = new (std::nothrow) LitMaterialScratch;
        if (workspaceOrNull == nullptr)
        {
            return Status::OutOfMemory;
        }
        s.LitScratch.Reset(workspaceOrNull);
        s.HostBytes += sizeof(LitMaterialScratch);
    }
    LightSelection& selected = s.LitScratch->Selection;
    selected.Count = 0;
    selected.Dropped = 0;
    selected.OverflowCells = 0;
    selected.Assignments = 0;
    Status status = clustered == true ? internal::BuildLightClusterTexture(*description.Clusters,
                                                                           description.Lights,
                                                                           description.LightCount,
                                                                           *clusters)
                                      : SelectDirectLights(description.Lights, description.LightCount, selected);
    if (clustered && status == Status::Ready)
    {
        selected.Count = clusters->Count;
        selected.OverflowCells = clusters->OverflowCells;
        selected.Assignments = clusters->Assignments;
        for (usize i = 0; i < clusters->Count; ++i)
        {
            selected.Lights[i] = clusters->Lights[i];
        }
    }
    if (status != Status::Ready)
    {
        return status;
    }
    if (rhi::IsNull(bake.Texture) == false)
    {
        rhi::TextureDescription texture;
        status = rhi::GetTextureDescription(s.Device, bake.Texture, texture);
        if (status != Status::Ready)
        {
            return status;
        }
        const float32 texelX = 1 / static_cast<float32>(texture.Width),
                      texelY = 1 / static_cast<float32>(texture.Height);
        const bool hasChartFormat =
            texture.Format == rhi::RasterFormat::Rgba8Unorm ||
            (bake.AreTriangleChartsEnabled == true && texture.Format == rhi::RasterFormat::Rgba16Float);
        if (bake.SourceId == 0 || bake.SceneRevision == 0 || bake.DependencyRevision == 0 || hasChartFormat == false ||
            texture.MipLevels != 1 || texture.Attachment == true ||
            texture.Width < content::scene_format::BAKE_CHART_TILE_PIXELS ||
            texture.Height < content::scene_format::BAKE_CHART_TILE_PIXELS ||
            (bake.AreTriangleChartsEnabled == true &&
             (bake.UvTransform != math::Vector4{1, 1, 0, 0} ||
              texture.Width > content::scene_format::MAX_BAKE_CHART_DIMENSION ||
              texture.Height > content::scene_format::MAX_BAKE_CHART_DIMENSION ||
              (texture.Width & (texture.Width - 1)) != 0 || (texture.Height & (texture.Height - 1)) != 0)) ||
            (bake.AreTriangleChartsEnabled == false &&
             (bake.UvTransform.X < texelX || bake.UvTransform.Y < texelY ||
              bake.UvTransform.Z + 1e-6F < 1.5F * texelX || bake.UvTransform.W + 1e-6F < 1.5F * texelY ||
              bake.UvTransform.X + bake.UvTransform.Z > 1 - 1.5F * texelX + 1e-6F ||
              bake.UvTransform.Y + bake.UvTransform.W > 1 - 1.5F * texelY + 1e-6F)))
        {
            return Status::InvalidDescription;
        }
        status = rhi::GetStatus(s.Device, bake.Texture);
        if (status != Status::Ready)
        {
            return status == Status::Pending ? Status::NotReady : status;
        }
    }
    State::ShadowRecord* atlas = nullptr;
    if (Access::Owner(description.Shadows) != 0)
    {
        atlas = Resolve(s.Shadows, s.Owner, description.Shadows);
        if (atlas == nullptr)
        {
            return Status::InvalidHandle;
        }
        status = GetStatus(description.Shadows);
        if (status != Status::Ready)
        {
            return status == Status::Pending ? Status::NotReady : status;
        }
        if (atlas->Rendered == false)
        {
            return Status::NotReady;
        }
        for (usize region = 0; region < atlas->Count; ++region)
        {
            const auto& expected = atlas->Regions[region].Light;
            bool match = false;
            for (usize light = 0; light < selected.Count; ++light)
            {
                const auto& actual = selected.Lights[light];
                match |= actual.SourceId == expected.SourceId && actual.Kind == expected.Kind &&
                         actual.Direction == expected.Direction && actual.Position == expected.Position &&
                         actual.Range == expected.Range && actual.InnerCos == expected.InnerCos &&
                         actual.OuterCos == expected.OuterCos &&
                         actual.AngularRadiusRadians == expected.AngularRadiusRadians;
            }
            if (match == false)
            {
                return Status::InvalidDescription;
            }
        }
    }
    // Explicit vec4 packing is independently verified for every cooked target.
    LitMaterialParameters& parameters = s.LitScratch->Parameters;
    // Every member defaults to zero and the size assertion above rules out padding,
    // so value-initialization yields the same bytes as clearing the storage.
    parameters = LitMaterialParameters{};
    parameters.Tint = description.Surface.Tint;
    parameters.UvTransform = description.Surface.UvTransform;
    // Options.W is reserved by ordinary lit programs; debug-view programs read the mode from it.
    parameters.Options = {description.Surface.AlphaCutoff,
                          description.Surface.Lod,
                          static_cast<float32>(description.Surface.Alpha),
                          static_cast<float32>(description.DebugView)};
    parameters.Pbr = {description.Metallic,
                      description.Roughness,
                      static_cast<float32>(selected.Count),
                      atlas != nullptr ? static_cast<float32>(atlas->Count) : static_cast<float32>(leadingShadowCount)};
    parameters.Emission = {description.Emission.X,
                           description.Emission.Y,
                           description.Emission.Z,
                           description.IsEmissionTwoSided == true ? 1.F : 0.F};
    parameters.EnvironmentIrradiance = {description.EnvironmentIrradiance.X,
                                        description.EnvironmentIrradiance.Y,
                                        description.EnvironmentIrradiance.Z,
                                        description.EnvironmentGroundScale};
    parameters.EnvironmentRadiance = {description.EnvironmentRadiance.X,
                                      description.EnvironmentRadiance.Y,
                                      description.EnvironmentRadiance.Z,
                                      0};
    parameters.BakeScale = {bake.Scale.X,
                            bake.Scale.Y,
                            bake.Scale.Z,
                            bake.ShouldAddToEnvironment == true ? 1.0F : 0.0F};
    parameters.BakeUv = bake.UvTransform;
    if (hasProbes == true)
    {
        // Negative inverse spacing tags the mutually exclusive probe-atlas payload.
        parameters.BakeScale = {probes.Grid.OriginWorld.X,
                                probes.Grid.OriginWorld.Y,
                                probes.Grid.OriginWorld.Z,
                                -1 / probes.Grid.Spacing};
        parameters.BakeUv = {static_cast<float32>(probes.Grid.Counts[0]),
                             static_cast<float32>(probes.Grid.Counts[1]),
                             static_cast<float32>(probes.Grid.Counts[2]),
                             probes.IrradianceScale};
    }
    parameters.SurfaceMap = {description.NormalScale,
                             rhi::IsNull(description.SurfaceMap) ? 0.0F : 1.0F,
                             rhi::IsNull(description.EmissionMap) ? 0.0F : 1.0F,
                             description.ShouldBounceEmission == true ? 0.0F : 1.0F};
    parameters.Authored = {description.AreAuthoredInputsEnabled ? 1.0F : 0.0F,
                           static_cast<float32>(description.MaterialUvSet),
                           description.EnvironmentOrNull != nullptr ? 1.0F : 0.0F,
                           0};
    if (description.Scattering.Model == content::scene_format::MaterialModel::HairCard)
    {
        const HairCardShading hair =
            MakeHairCardShading(content::scene_format::GetHairCardParameters(description.Scattering));
        parameters.HairStrand = {1, hair.StrandRadians, hair.PrimaryShiftRadians, hair.SecondaryShiftRadians};
        parameters.HairHighlights = {hair.PrimaryWeight, hair.SecondaryWeight, 0, 0};
    }
    if (description.Scattering.Model == content::scene_format::MaterialModel::Eye)
    {
        const content::scene_format::EyeParameters eye =
            content::scene_format::GetEyeParameters(description.Scattering);
        // Hair and eyes are mutually exclusive. Negative cornea index selects the eye payload without
        // changing the authored parameter ABI of existing packages (positive X selects a hair card).
        parameters.HairStrand = {-eye.CorneaIndex, eye.IrisRadius, eye.LimbusRadius, eye.IrisDepth};
        parameters.HairHighlights.X = eye.Wetness;
    }
    else if (description.CliffRepeatMetres > 0)
    {
        // This authored payload is mutually exclusive with hair and eye shading. W is zero for both.
        const math::Vector3 originWorld = description.CliffOriginWorld;
        parameters.HairHighlights = {originWorld.X, originWorld.Y, originWorld.Z, 1 / description.CliffRepeatMetres};
    }
    if (isTerrainLayered == true)
    {
        PackTerrainLayers(description, parameters);
    }
    if (description.Scattering.Model == content::scene_format::MaterialModel::CoatedDiffuse &&
        description.Surface.Alpha == MaterialAlpha::Opaque)
    {
        // Keep SkinScattering.w at zero. The coat trial reads the three words that only a skin
        // material would otherwise use. Existing lit recipes still see an ordinary non-skin surface.
        parameters.SkinScattering = {description.Scattering.AlphaU,
                                     description.Scattering.CoatingEta,
                                     description.Scattering.CoatingThickness,
                                     0};
    }
    if (description.Scattering.Model == content::scene_format::MaterialModel::Skin)
    {
        // The G-buffer stores the profile slot (DEFERRED_MAX_SKIN_PROFILES); CreateMaterialData takes its reference.
        const uint32 skinProfile = s.FindSkinProfile(description.Scattering);
        const bool hasDistance =
            description.Scattering.K[0] > 0 || description.Scattering.K[1] > 0 || description.Scattering.K[2] > 0;
        if (hasDistance == true && skinProfile == 0)
        {
            return Status::CapacityExceeded;
        }
        parameters.SkinScattering = {description.Scattering.K[0],
                                     description.Scattering.K[1],
                                     description.Scattering.K[2],
                                     static_cast<float32>(skinProfile)};
    }
    if (description.EnvironmentOrNull != nullptr)
    {
        const internal::EnvironmentData& environment = *Access::GetEnvironment(description.EnvironmentOrNull);
        parameters.Authored.W = static_cast<float32>(environment.MipLevels - 1);
        for (usize coefficient = 0; coefficient < internal::ENVIRONMENT_SH_COUNT; ++coefficient)
        {
            parameters.IrradianceSh[coefficient] = environment.Irradiance[coefficient];
        }
    }
    for (usize i = 0; i < selected.Count; ++i)
    {
        const auto& light = selected.Lights[i];
        const float32 intensity = light.Intensity * light.RasterIntensityMultiplier;
        parameters.Lights[i * FORWARD_LIGHT_WORDS] = {light.Color.X * intensity,
                                                      light.Color.Y * intensity,
                                                      light.Color.Z * intensity,
                                                      static_cast<float32>(light.Kind)};
        parameters.Lights[i * 4 + 1] = {light.Position.X, light.Position.Y, light.Position.Z, light.Range};
        parameters.Lights[i * 4 + 2] = {light.Direction.X, light.Direction.Y, light.Direction.Z, light.OuterCos};
        bool shouldReplaceDiffuse = light.SourceId == bake.DirectLightId ||
                                    (bake.HasStaticAreaDirect == true &&
                                     (light.Kind == LightKind::AreaOneSided || light.Kind == LightKind::AreaTwoSided));
        for (usize bakedIndex = 0; bakedIndex < description.BakedDirectLightIds.GetSize(); ++bakedIndex)
        {
            shouldReplaceDiffuse =
                shouldReplaceDiffuse == true || light.SourceId == description.BakedDirectLightIds[bakedIndex];
        }
        parameters.Lights[i * 4 + 3] = {light.InnerCos, shouldReplaceDiffuse == true ? 1.0F : 0.0F, 0, 0};
        // The last word's Z: tangent of a directional light's angular radius, which sets its shadow penumbra.
        constexpr usize LIGHT_PARAMETER_WORD = FORWARD_LIGHT_WORDS - 1;
        parameters.Lights[i * FORWARD_LIGHT_WORDS + LIGHT_PARAMETER_WORD].Z =
            math::Sin(light.AngularRadiusRadians) / math::Cos(light.AngularRadiusRadians);
        if (deferredAtlasOrNull != nullptr)
        {
            // Clustered lights and the caster lookup both follow normalized source-ID order.
            parameters.Lights[i * FORWARD_LIGHT_WORDS + LIGHT_PARAMETER_WORD].W =
                static_cast<float32>(deferredAtlasOrNull->PunctualWords[i]);
        }
    }
    const auto packShadowRegion =
        [&](usize regionIndex, const ShadowRegion& region, float32 width, float32 height) noexcept {
            constexpr usize MATRIX_ROW_COUNT = 4;
            const usize firstWord = regionIndex * SHADOW_REGION_WORDS;
            const math::Matrix4 rows = math::Transpose(region.WorldToClip);
            for (usize row = 0; row < MATRIX_ROW_COUNT; ++row)
            {
                parameters.ShadowData[firstWord + row] = rows.Columns[row];
            }
            const rhi::RasterRectangle& rectangle = region.Interior;
            parameters.ShadowData[firstWord + MATRIX_ROW_COUNT] = {
                (static_cast<float32>(rectangle.X) + 0.5F) / width,
                (static_cast<float32>(rectangle.Y) + 0.5F) / height,
                (static_cast<float32>(rectangle.X + rectangle.Width) - 0.5F) / width,
                (static_cast<float32>(rectangle.Y + rectangle.Height) - 0.5F) / height};
            usize lightIndex = SKY_VISIBILITY_REGION_TAG;
            if (regionIndex < directionalShadowCount || atlas != nullptr)
            {
                lightIndex = 0;
                while (lightIndex < selected.Count && selected.Lights[lightIndex].SourceId != region.Light.SourceId)
                {
                    ++lightIndex;
                }
                LUDUS_ASSERT(lightIndex < selected.Count);
            }
            parameters.ShadowData[firstWord + MATRIX_ROW_COUNT + 1] = {region.Bias,
                                                                       static_cast<float32>(lightIndex),
                                                                       1 / width,
                                                                       1 / height};
        };
    if (atlas != nullptr)
    {
        for (usize i = 0; i < atlas->Count; ++i)
        {
            packShadowRegion(i,
                             atlas->Regions[i],
                             static_cast<float32>(atlas->Width),
                             static_cast<float32>(atlas->Height));
        }
    }
    else if (deferredAtlasOrNull != nullptr)
    {
        const float32 width = static_cast<float32>(deferredAtlasOrNull->WidthTexels);
        const float32 height = static_cast<float32>(deferredAtlasOrNull->HeightTexels);
        for (usize i = 0; i < leadingShadowCount; ++i)
        {
            const usize sourceIndex = i < directionalShadowCount ? i : i + nearShadowCount;
            packShadowRegion(i, deferredAtlasOrNull->Directional[sourceIndex], width, height);
        }
        if (deferredAtlasOrNull->LocalSkyCount != 0)
        {
            // Sky projections are orthographic. Their unused homogeneous rows carry the local
            // sphere and the signed UV translation between corresponding atlas squares.
            constexpr usize HOMOGENEOUS_ROW = 3;
            const usize row = directionalShadowCount * SHADOW_REGION_WORDS + HOMOGENEOUS_ROW;
            const math::Vector3 centerWorld = deferredAtlasOrNull->SkyAnchorWorld;
            parameters.ShadowData[row] = {centerWorld.X, centerWorld.Y, centerWorld.Z, -1};
            const rhi::RasterRectangle coarse = deferredAtlasOrNull->Directional[lightRegionCount].Interior;
            const rhi::RasterRectangle local =
                deferredAtlasOrNull->Directional[leadingShadowCount + nearShadowCount].Interior;
            parameters.ShadowData[row + SHADOW_REGION_WORDS] = {
                (static_cast<float32>(local.X) - static_cast<float32>(coarse.X)) / width,
                (static_cast<float32>(local.Y) - static_cast<float32>(coarse.Y)) / height,
                0,
                0};
        }
    }
    uint8* legacy = s.LitScratch->Legacy.GetData();
    std::memset(legacy, 0, s.LitScratch->Legacy.GetSize());
    if (clustered)
    {
        const auto& grid = *description.Clusters;
        const auto rows = math::Transpose(Matrix(grid.WorldToGrid));
        for (usize i = 0; i < 3; ++i)
        {
            parameters.GridRows[i] = rows.Columns[i];
        }
        parameters.GridMinimum = {grid.Bounds.Min.X, grid.Bounds.Min.Y, grid.Bounds.Min.Z, 0};
        const auto extent = grid.Bounds.Max - grid.Bounds.Min;
        parameters.GridScale = {8 / extent.X, 8 / extent.Y, 8 / extent.Z, 0};
    }
    else
    {
        std::memcpy(legacy, &parameters, 656);
        std::memcpy(legacy + LIT_SHADOW_OFFSET, parameters.ShadowData.GetData(), sizeof(parameters.ShadowData));
        std::memcpy(legacy + LIT_BYTES, &parameters.SurfaceMap, sizeof(math::Vector4) + AUTHORED_PARAMETER_BYTES);
    }
    status = CreateMaterialData(program,
                                description.Surface,
                                clustered ? reinterpret_cast<const uint8*>(&parameters) : legacy,
                                (clustered ? CLUSTER_BYTES : LIT_BYTES) + (p->HasSurfaceMapProfile ? 16U : 0U) +
                                    (p->HasAuthoredProfile ? AUTHORED_PARAMETER_BYTES : 0U),
                                &description,
                                outMaterial,
                                clustered ? clusters : nullptr);
    if (Accepted(status) == true)
    {
        outSelection = selected;
    }
    return status;
}
Status
Renderer::PrepareShadowAtlas(Snapshot handle, const ShadowAtlasDescription& description, ShadowAtlas& output) noexcept
{
    if (mState.Get() == nullptr || mState->LightingSetup != Status::Ready)
    {
        return Status::NotReady;
    }
    auto& s = *mState;
    if (Access::Owner(output) != 0)
    {
        return Status::InvalidState;
    }
    const auto* snapshot = Resolve(s.SnapshotRecords, s.Owner, handle);
    if (snapshot == nullptr)
    {
        return Status::InvalidHandle;
    }
    if (description.Count == 0 || description.Count > SHADOW_REGION_CAPACITY || description.Regions == nullptr ||
        description.Width < 4 || description.Height < 4 || description.Width > 2048 || description.Height > 2048)
    {
        return Status::InvalidDescription;
    }
    if (s.ShadowScratch.Get() == nullptr)
    {
        if (sizeof(ShadowRegionScratch) > s.Capacities.HostBytes - s.HostBytes)
        {
            return Status::CapacityExceeded;
        }
        ShadowRegionScratch* workspaceOrNull = new (std::nothrow) ShadowRegionScratch;
        if (workspaceOrNull == nullptr)
        {
            return Status::OutOfMemory;
        }
        s.ShadowScratch.Reset(workspaceOrNull);
        s.HostBytes += sizeof(ShadowRegionScratch);
    }
    ShadowRegionScratch& regions = *s.ShadowScratch;
    for (usize i = 0; i < description.Count; ++i)
    {
        regions[i] = description.Regions[i];
        auto& region = regions[i];
        LightSelection light;
        const auto status = SelectDirectLights(&region.Light, 1, light);
        if (status != Status::Ready)
        {
            return status;
        }
        region.Light = light.Lights[0];
        const bool hasCubeProjection = region.Light.Kind == LightKind::Point ||
                                       region.Light.Kind == LightKind::AreaOneSided ||
                                       region.Light.Kind == LightKind::AreaTwoSided;
        if (hasCubeProjection == true)
        {
            math::Matrix4 expectedWorldToClip;
            if (BuildPointShadowMatrix(region.Light.Position,
                                       region.CubeFace,
                                       region.NearDistance,
                                       region.Light.Range,
                                       expectedWorldToClip) != Status::Ready ||
                region.WorldToClip != expectedWorldToClip)
            {
                return Status::InvalidDescription;
            }
        }
        else if (region.CubeFace != ~uint32{0})
        {
            return Status::InvalidDescription;
        }
        const auto& r = region.Interior;
        if (math::IsFinite(region.WorldToClip) == false || math::IsFinite(region.Bias) == false || region.Bias < 0 ||
            region.Bias > 0.01F || r.X < 1 || r.Y < 1 || r.Width < 2 || r.Height < 2 || r.X >= description.Width - 1 ||
            r.Y >= description.Height - 1 || r.Width > description.Width - 1 - r.X ||
            r.Height > description.Height - 1 - r.Y)
        {
            return Status::InvalidDescription;
        }
        for (usize j = 0; j < i; ++j)
        {
            const auto& q = regions[j].Interior;
            if (r.X <= q.X + q.Width + 1 && q.X <= r.X + r.Width + 1 && r.Y <= q.Y + q.Height + 1 &&
                q.Y <= r.Y + r.Height + 1)
            {
                return Status::InvalidDescription;
            }
        }
    }
    for (usize i = 0; i < description.Count; ++i)
    {
        const ShadowRegion& region = regions[i];
        if (region.CubeFace == ~uint32{0})
        {
            continue;
        }
        uint32 faces = 0;
        for (usize j = 0; j < description.Count; ++j)
        {
            const ShadowRegion& candidate = regions[j];
            if (candidate.Light.SourceId != region.Light.SourceId)
            {
                continue;
            }
            if (candidate.CubeFace >= POINT_SHADOW_FACES || (faces & (uint32{1} << candidate.CubeFace)) != 0 ||
                candidate.Light.Kind != region.Light.Kind || candidate.Light.Position != region.Light.Position ||
                candidate.Light.Direction != region.Light.Direction || candidate.Light.Color != region.Light.Color ||
                candidate.Light.Intensity != region.Light.Intensity || candidate.Light.Range != region.Light.Range ||
                candidate.NearDistance != region.NearDistance)
            {
                return Status::InvalidDescription;
            }
            faces |= uint32{1} << candidate.CubeFace;
        }
        if (faces != (uint32{1} << POINT_SHADOW_FACES) - 1)
        {
            return Status::InvalidDescription;
        }
    }
    usize freeViews = 0;
    for (const State::ViewRecord& view : s.ViewRecords)
    {
        freeViews += view.Used == false ? 1U : 0U;
    }
    if (description.Count > freeViews)
    {
        return Status::CapacityExceeded;
    }
    for (usize i = 0; i < snapshot->Count; ++i)
    {
        const auto& item = snapshot->Items[i];
        if (item.Input.Pass == Layer::Opaque && item.MaterialSlot != NO_MATERIAL &&
            s.Materials[item.MaterialSlot].Alpha == MaterialAlpha::Masked &&
            s.Materials[item.MaterialSlot].Lit == false)
        {
            return Status::Unsupported;
        }
    }
    usize slot = 0;
    auto status = FreeSlot(s.Shadows, slot);
    if (status != Status::Ready)
    {
        return status;
    }
    auto& atlas = s.Shadows[slot];
    atlas.Used = atlas.Owned = true;
    atlas.SnapshotSlot = Access::Slot(handle);
    ++s.SnapshotRecords[atlas.SnapshotSlot].References;
    atlas.Width = description.Width;
    atlas.Height = description.Height;
    status = rhi::CreateTexture(s.Device,
                                {description.Width, description.Height, rhi::RasterFormat::Rgba8Unorm, true},
                                {},
                                atlas.Texture);
    for (usize i = 0; i < description.Count && Accepted(status); ++i)
    {
        ViewDescription view;
        view.WorldToClip = regions[i].WorldToClip;
        view.Reference = false;
        view.ShadowCasters = true;
        if (description.FoliageWindOrNull != nullptr)
        {
            view.FoliageWind = *description.FoliageWindOrNull;
            if (description.FoliageWindCameraPositionOrNull != nullptr)
            {
                view.CameraPosition = *description.FoliageWindCameraPositionOrNull;
            }
        }
        ViewReport report;
        const auto ready = PrepareView(handle, view, atlas.Views[i], report);
        if (Accepted(ready))
        {
            atlas.Regions[i] = regions[i];
            ++atlas.Count;
        }
        if (Accepted(ready) == false || ready == Status::Pending)
        {
            status = ready;
        }
    }
    if (Accepted(status) == false)
    {
        atlas.Owned = false;
        s.DropShadow(slot);
        return status;
    }
    const auto handleOut = Access::Make<ShadowAtlas>({s.Owner, atlas.Generation, slot});
    status = GetStatus(handleOut);
    if (Accepted(status) == false)
    {
        atlas.Owned = false;
        s.DropShadow(slot);
        return status;
    }
    output = handleOut;
    return status;
}
Status Renderer::GetStatus(ShadowAtlas handle) const noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    auto& s = *mState;
    const auto* atlas = Resolve(s.Shadows, s.Owner, handle);
    if (atlas == nullptr)
    {
        return Status::InvalidHandle;
    }
    if (atlas->Failed)
    {
        return Status::Failed;
    }
    auto status = rhi::GetStatus(s.Device, atlas->Texture);
    for (usize i = 0; i < atlas->Count && status == Status::Ready; ++i)
    {
        status = GetStatus(atlas->Views[i]);
    }
    return status;
}
Status Renderer::DrawShadowAtlas(ShadowAtlas handle, uint32 reservedDraws) noexcept
{
    auto status = GetStatus(handle);
    if (status != Status::Ready)
    {
        return status;
    }
    auto& s = *mState;
    auto& atlas = s.Shadows[Access::Slot(handle)];
    if (atlas.Rendered || atlas.Failed)
    {
        return Status::InvalidState;
    }
    if (rhi::GetFrameInfo().Width == 0)
    {
        return Status::InvalidState;
    }
    rhi::DeviceInfo deviceInfo;
    if (rhi::GetDeviceInfo(s.Device, deviceInfo) != rhi::DeviceStatus::Ready)
    {
        return Status::NotReady;
    }
    usize requiredDraws = reservedDraws;
    for (usize i = 0; i < atlas.Count; ++i)
    {
        requiredDraws += s.ViewRecords[Access::Slot(atlas.Views[i])].DrawCount;
    }
    if (requiredDraws > deviceInfo.Profile.Raster.DrawsPerFrame)
    {
        return Status::CapacityExceeded;
    }
    atlas.Failed = true;
    for (usize region = 0; region < atlas.Count; ++region)
    {
        rhi::RasterPassDescription pass;
        pass.DepthStore = rhi::RasterStore::Store;
        pass.Color = atlas.Texture;
        for (auto& channel : pass.Clear)
        {
            channel = 1;
        }
        pass.ClearDepth = 1;
        pass.ColorLoad = region == 0 ? rhi::RasterLoad::Clear : rhi::RasterLoad::Load;
        pass.DepthLoad = region == 0 ? rhi::RasterLoad::Clear : rhi::RasterLoad::Load;
        pass.UseViewport = pass.UseScissor = true;
        pass.Viewport = pass.Scissor = atlas.Regions[region].Interior;
        status = rhi::BeginRasterPass(s.Device, pass);
        if (status != Status::Ready)
        {
            return status;
        }
        const auto& view = s.ViewRecords[Access::Slot(atlas.Views[region])];
        for (usize i = 0; i < view.DrawCount; ++i)
        {
            const auto& packet = view.Packets[i];
            const auto& mesh = s.MeshRecords[packet.MeshSlot];
            auto pipeline = s.FlatShadow;
            auto bindings = s.Bindings;
            // Skinned (when not compute-skinned) and foliage-wind casters need their program's vertex stage;
            // its shadow fragment stores the same raster depth.
            const bool isSkinned = packet.SkinPoseSlot != NO_SKIN_POSE && s.SkinPoses.HasCompute() == false;
            const bool hasWind = packet.HasFoliageWind;
            if (packet.MaterialSlot != NO_MATERIAL && (isSkinned == true || hasWind == true ||
                                                       s.Materials[packet.MaterialSlot].Alpha == MaterialAlpha::Masked))
            {
                const auto& material = s.Materials[packet.MaterialSlot];
                pipeline = s.Programs[material.ProgramSlot].ShadowPipeline;
                bindings = hasWind == true     ? packet.FoliageWindBindings
                           : isSkinned == true ? packet.SkinBindings
                                               : material.Bindings;
            }
            const rhi::RasterVertexSlice slices[]{
                {s.GetDrawVertices(mesh, packet.SkinPoseSlot), 0, mesh.VertexCount * sizeof(Vertex)},
                {view.Instances, packet.First * sizeof(Instance), packet.Count * sizeof(Instance)}};
            status = rhi::DrawIndexed(
                s.Device,
                {pipeline, bindings, slices, mesh.Indices, 0, mesh.IndexCount, mesh.VertexCount, packet.Count});
            if (status != Status::Ready)
            {
                return status;
            }
        }
    }
    atlas.Failed = false;
    atlas.Rendered = true;
    return Status::Ready;
}
Status Renderer::prepareDeferredShadows(Snapshot snapshot,
                                        BorrowedView<const internal::MeshLightShadowCaster> casters,
                                        internal::DeferredShadowAtlas& inoutAtlas) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::NotReady;
    }
    State& s = *mState;
    const State::SnapshotRecord* snapshotOrNull = Resolve(s.SnapshotRecords, s.Owner, snapshot);
    if (snapshotOrNull == nullptr)
    {
        return Status::InvalidHandle;
    }
    if (inoutAtlas.HasPackets == false)
    {
        // Each face lists the opaque items its frustum and its caster's range reach, with instance rows projecting
        // them into the face, grouped by mesh and masked material as the view packets are.
        usize atlasRoots = 0;
        Array<Instance> instances;
        Array<internal::MeshLightShadowPacket> packets;
        Array<internal::MeshLightShadowFaceDraw> faces;
        const auto buildFace = [&](const math::Matrix4& worldToClip,
                                   rhi::RasterRectangle slot,
                                   const internal::MeshLightShadowCaster* casterOrNull,
                                   internal::MeshLightShadowFaceDraw& outDraw) noexcept -> Status {
            math::Frustum frustum;
            if (math::TryExtractFrustum(worldToClip, math::FrustumMode::FinitePerspectiveOrOrthographic, frustum) !=
                math::MathStatus::Success)
            {
                return Status::InvalidDescription;
            }
            internal::MeshLightShadowFaceDraw draw;
            usize faceRoots = 0;
            draw.Slot = slot;
            draw.FirstPacket = static_cast<uint32>(packets.GetSize());
            for (usize i = 0; i < snapshotOrNull->Count; ++i)
            {
                const State::Item& item = snapshotOrNull->Items[i];
                const bool isMasked =
                    item.MaterialSlot != NO_MATERIAL && s.Materials[item.MaterialSlot].Alpha == MaterialAlpha::Masked;
                if (item.Input.Pass != Layer::Opaque || (item.MaterialSlot != NO_MATERIAL && isMasked == false &&
                                                         s.Materials[item.MaterialSlot].Alpha != MaterialAlpha::Opaque))
                {
                    continue;
                }
                const auto appendCaster = [&](const math::Affine3& transform,
                                              const math::Aabb3& bounds) noexcept -> Status {
                    math::FrustumRelation relation;
                    if (math::TryClassifyAabb(frustum, bounds, 0, relation) != math::MathStatus::Success ||
                        relation == math::FrustumRelation::Outside)
                    {
                        return Status::Ready;
                    }
                    if (casterOrNull != nullptr)
                    {
                        const math::Vector3 positionWorld = casterOrNull->PositionWorld;
                        const math::Vector3 nearestWorld{math::Clamp(positionWorld.X, bounds.Min.X, bounds.Max.X),
                                                         math::Clamp(positionWorld.Y, bounds.Min.Y, bounds.Max.Y),
                                                         math::Clamp(positionWorld.Z, bounds.Min.Z, bounds.Max.Z)};
                        if (math::Length(nearestWorld - positionWorld) > casterOrNull->RangeMeters)
                        {
                            return Status::Ready;
                        }
                    }
                    const math::Matrix4 meshToClip = worldToClip * Matrix(transform);
                    if (math::IsFinite(meshToClip) == false)
                    {
                        return Status::InvalidDescription;
                    }
                    Instance instance{};
                    const math::Matrix4 rows = math::Transpose(meshToClip);
                    const math::Matrix4 worldRows = math::Transpose(Matrix(transform));
                    for (usize row = 0; row < CLIP_ROW_COUNT; ++row)
                    {
                        instance.Rows[row] = rows.Columns[row];
                    }
                    for (usize row = 0; row < WORLD_ROW_COUNT; ++row)
                    {
                        instance.WorldRows[row] = worldRows.Columns[row];
                    }
                    instance.Color = {1, 1, 1, 1};
                    if (casterOrNull != nullptr)
                    {
                        // A cube face stores linear depth (renderer_shadow_depth.slang, SelectShadowDepth). The flat
                        // shadow fragment rebuilds it from its rasterized depth with the near distance and range in the
                        // colour; masked shadow pipelines evaluate it exactly from the world position with the
                        // projection's clip z row.
                        instance.Color = {static_cast<float32>(LUDUS_LINEAR_SHADOW_DEPTH_TAG),
                                          casterOrNull->NearMeters,
                                          casterOrNull->RangeMeters,
                                          1};
                        // Column 2 of the transpose: the projection's clip z row.
                        instance.Eye = math::Transpose(worldToClip).Columns[2];
                    }
                    if (item.Input.FoliageOrNull.Get() != nullptr)
                    {
                        if (faceRoots >= s.Capacities.FoliageInstances ||
                            atlasRoots >= s.Capacities.FoliageUploadBytes / sizeof(Instance))
                        {
                            return Status::CapacityExceeded;
                        }
                        ++faceRoots;
                        ++atlasRoots;
                    }
                    const uint32 first = static_cast<uint32>(instances.GetSize());
                    if (instances.TryAdd(instance) == false)
                    {
                        return Status::OutOfMemory;
                    }
                    draw.Triangles += uint64{s.MeshRecords[item.MeshSlot].IndexCount} / TRIANGLE_INDEX_COUNT;
                    const bool isSkinned = item.SkinPoseSlots[0] != NO_SKIN_POSE;
                    const bool hasMaterialPipeline = isMasked == true || isSkinned == true;
                    if (isSkinned == false && packets.GetSize() > draw.FirstPacket &&
                        packets[packets.GetSize() - 1].IsSkinned == false &&
                        packets[packets.GetSize() - 1].MeshSlot == item.MeshSlot &&
                        packets[packets.GetSize() - 1].IsMasked == isMasked &&
                        (isMasked == false || packets[packets.GetSize() - 1].MaterialSlot == item.MaterialSlot))
                    {
                        ++packets[packets.GetSize() - 1].Count;
                    }
                    else if (packets.TryAdd({item.MeshSlot,
                                             hasMaterialPipeline == true ? item.MaterialSlot : 0,
                                             isMasked,
                                             first,
                                             1,
                                             isSkinned,
                                             item.SkinBindings[0],
                                             item.SkinPoseSlots[0]}) == false)
                    {
                        return Status::OutOfMemory;
                    }
                    return Status::Ready;
                };
                if (item.Input.FoliageOrNull.Get() == nullptr)
                {
                    const Status appended = appendCaster(item.Input.Transform, item.Bounds);
                    if (appended != Status::Ready)
                    {
                        return appended;
                    }
                    continue;
                }
                const FoliageStand& stand = *item.Input.FoliageOrNull;
                const float32 radius = internal::GetFoliageRadius(item.Bounds);
                for (const FoliageStand::Run& run : stand.Runs)
                {
                    math::FrustumRelation relation;
                    if (math::TryClassifyAabb(frustum, internal::GetRunBounds(run, radius), 0, relation) !=
                        math::MathStatus::Success)
                    {
                        return Status::InvalidDescription;
                    }
                    if (relation == math::FrustumRelation::Outside)
                    {
                        continue;
                    }
                    for (usize root = run.First; root < run.First + run.Count; ++root)
                    {
                        const math::Affine3& transform = stand.Roots[root].Transform;
                        math::Aabb3 bounds;
                        if (math::TryTransformAabb(transform, item.Bounds, bounds) != math::MathStatus::Success)
                        {
                            return Status::InvalidDescription;
                        }
                        const Status appended = appendCaster(transform, bounds);
                        if (appended != Status::Ready)
                        {
                            return appended;
                        }
                    }
                }
            }
            draw.PacketCount = static_cast<uint32>(packets.GetSize()) - draw.FirstPacket;
            outDraw = draw;
            return Status::Ready;
        };
        for (uint32 index = 0; index < inoutAtlas.DirectionalCount + inoutAtlas.NearCount + inoutAtlas.SkyCount +
                                           inoutAtlas.LocalSkyCount;
             ++index)
        {
            const ShadowRegion& directional = inoutAtlas.Directional[index];
            const Status status =
                buildFace(directional.WorldToClip, directional.Interior, nullptr, inoutAtlas.DirectionalDraws[index]);
            if (status != Status::Ready)
            {
                return status;
            }
        }
        for (usize index = 0; index < casters.GetSize(); ++index)
        {
            const internal::MeshLightShadowCaster& caster = casters[index];
            for (uint32 face = 0; face < MESH_LIGHT_SHADOW_FACE_COUNT; ++face)
            {
                if ((caster.FaceMask & (1U << face)) == 0)
                {
                    continue;
                }
                math::Matrix4 worldToClip;
                const Status projection = internal::MakeRasterMeshLightShadowFaceToClip(caster, face, worldToClip);
                if (projection != Status::Ready)
                {
                    return projection;
                }
                internal::MeshLightShadowFaceDraw draw;
                const Status status = buildFace(worldToClip,
                                                {caster.FaceOrigins[face].X,
                                                 caster.FaceOrigins[face].Y,
                                                 caster.GetFaceTexels(face),
                                                 caster.GetFaceTexels(face)},
                                                &caster,
                                                draw);
                if (status != Status::Ready)
                {
                    return status;
                }
                if (faces.TryAdd(draw) == false)
                {
                    return Status::OutOfMemory;
                }
            }
        }
        if (instances.IsEmpty() == false)
        {
            const usize bytes = instances.GetSize() * sizeof(Instance);
            const Status created = rhi::CreateBuffer(s.Device,
                                                     {rhi::BufferRole::Vertex, bytes},
                                                     {reinterpret_cast<const uint8*>(instances.GetData()), bytes},
                                                     inoutAtlas.Instances);
            if (Accepted(created) == false)
            {
                return created;
            }
        }
        inoutAtlas.Packets = Move(packets);
        inoutAtlas.Faces = Move(faces);
        inoutAtlas.HasPackets = true;
    }
    return inoutAtlas.Packets.IsEmpty() == true ? Status::Ready : rhi::GetStatus(s.Device, inoutAtlas.Instances);
}
Status Renderer::drawDeferredShadows(PreparedView frameView, internal::DeferredShadowAtlas& inoutAtlas) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::NotReady;
    }
    State& s = *mState;
    const State::ViewRecord* viewOrNull = Resolve(s.ViewRecords, s.Owner, frameView);
    if (viewOrNull == nullptr || rhi::IsNull(inoutAtlas.Texture) == true || inoutAtlas.HasPackets == false)
    {
        return Status::InvalidState;
    }
    inoutAtlas.Recording = inoutAtlas.Submitted;
    if (inoutAtlas.Recording.IsCleared == false)
    {
        // The far depth everywhere: faces not yet drawn read as unoccluded rather than undefined.
        rhi::RasterPassDescription clear;
        clear.Color = inoutAtlas.Texture;
        for (float32& channel : clear.Clear)
        {
            channel = 1;
        }
        clear.ClearDepth = 1;
        clear.DepthStore = rhi::RasterStore::Store;
        const Status cleared = rhi::BeginRasterPass(s.Device, clear);
        if (cleared != Status::Ready)
        {
            return cleared;
        }
        inoutAtlas.Recording.IsCleared = true;
    }
    const uint32 leadingCount =
        inoutAtlas.DirectionalCount + inoutAtlas.NearCount + inoutAtlas.SkyCount + inoutAtlas.LocalSkyCount;
    const bool shouldDrawDirectional = inoutAtlas.Recording.DrawnDirectional < leadingCount;
    if (shouldDrawDirectional == false && inoutAtlas.Recording.NextFace >= inoutAtlas.Faces.GetSize())
    {
        return Status::Ready;
    }
    rhi::DeviceInfo deviceInfo;
    if (rhi::GetDeviceInfo(s.Device, deviceInfo) != rhi::DeviceStatus::Ready)
    {
        return Status::NotReady;
    }
    // The frame view's G-buffer and overlay passes each draw at most its packets, plus the fullscreen passes.
    const usize frameDraws = 2 * viewOrNull->DrawCount + internal::SHADOW_FRAME_RESERVED_DRAWS;
    const usize drawLimit = deviceInfo.Profile.Raster.DrawsPerFrame;
    usize budget = drawLimit > frameDraws ? drawLimit - frameDraws : 0;
    uint64 triangleBudget = internal::MAX_MESH_LIGHT_SHADOW_TRIANGLES_PER_FRAME;
    const auto drawFace = [&](const internal::MeshLightShadowFaceDraw& draw) noexcept -> Status {
        if (draw.PacketCount == 0)
        {
            return Status::Ready;
        }
        rhi::RasterPassDescription pass;
        pass.Color = inoutAtlas.Texture;
        pass.ColorLoad = rhi::RasterLoad::Load;
        pass.DepthLoad = rhi::RasterLoad::Load;
        pass.DepthStore = rhi::RasterStore::Store;
        pass.UseViewport = pass.UseScissor = true;
        pass.Viewport = pass.Scissor = draw.Slot;
        Status status = rhi::BeginRasterPass(s.Device, pass);
        if (status != Status::Ready)
        {
            return status;
        }
        for (uint32 index = 0; index < draw.PacketCount; ++index)
        {
            const internal::MeshLightShadowPacket& packet = inoutAtlas.Packets[draw.FirstPacket + index];
            const State::MeshRecord& mesh = s.MeshRecords[packet.MeshSlot];
            rhi::RasterPipelineHandle pipeline = s.FlatShadow;
            rhi::BindingSetHandle bindings = s.Bindings;
            const bool hasPalette = packet.IsSkinned == true && s.SkinPoses.HasCompute() == false;
            if (packet.IsMasked == true || hasPalette == true)
            {
                const State::MaterialRecord& material = s.Materials[packet.MaterialSlot];
                pipeline = s.Programs[material.ProgramSlot].ShadowPipeline;
                bindings = hasPalette == true ? packet.SkinBindings : material.Bindings;
            }
            const rhi::RasterVertexSlice slices[]{
                {s.GetDrawVertices(mesh, packet.SkinPoseSlot), 0, mesh.VertexCount * sizeof(Vertex)},
                {inoutAtlas.Instances, packet.First * sizeof(Instance), packet.Count * sizeof(Instance)}};
            status = rhi::DrawIndexed(
                s.Device,
                {pipeline, bindings, slices, mesh.Indices, 0, mesh.IndexCount, mesh.VertexCount, packet.Count});
            if (status != Status::Ready)
            {
                return status;
            }
        }
        return Status::Ready;
    };
    // Directional and sky visibility maps come first, each whole within the draw budget; the triangle budget only
    // paces cube faces.
    bool canDrawDirectional = false;
    while (inoutAtlas.Recording.DrawnDirectional < leadingCount)
    {
        const internal::MeshLightShadowFaceDraw& draw =
            inoutAtlas.DirectionalDraws[inoutAtlas.Recording.DrawnDirectional];
        if (draw.PacketCount > budget)
        {
            break;
        }
        const Status status = drawFace(draw);
        if (status != Status::Ready)
        {
            return status;
        }
        budget -= draw.PacketCount;
        triangleBudget -= math::Min(draw.Triangles, triangleBudget);
        ++inoutAtlas.Recording.DrawnDirectional;
        canDrawDirectional = true;
    }
    for (uint32 drawnFaces = 0; inoutAtlas.Recording.NextFace < inoutAtlas.Faces.GetSize() &&
                                drawnFaces < MAX_MESH_LIGHT_SHADOW_FACES_PER_FRAME;
         ++drawnFaces)
    {
        const internal::MeshLightShadowFaceDraw& draw = inoutAtlas.Faces[inoutAtlas.Recording.NextFace];
        if (draw.PacketCount > budget ||
            ((canDrawDirectional == true || drawnFaces != 0) && draw.Triangles > triangleBudget))
        {
            break;
        }
        budget -= draw.PacketCount;
        triangleBudget -= math::Min(draw.Triangles, triangleBudget);
        ++inoutAtlas.Recording.NextFace;
        const Status status = drawFace(draw);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    return Status::Ready;
}
Status Renderer::Release(ShadowAtlas& handle) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    auto* atlas = Resolve(mState->Shadows, mState->Owner, handle);
    if (atlas == nullptr)
    {
        return Status::InvalidHandle;
    }
    atlas->Owned = false;
    mState->DropShadow(Access::Slot(handle));
    handle = {};
    return Status::Ready;
}
} // namespace ludus::graphics::renderer

#include "internal/gpu_preview_services.h"
#include "internal/reference_services.h"

namespace ludus::graphics::renderer
{
namespace internal
{
void RunGpuPreviewScenePreparation(GpuPreviewScenePreparation& inoutPreparation) noexcept
{
    LUDUS_PROFILE_SCOPE(GpuPreviewScenePreparation);
    if (inoutPreparation.IsSourcePending == true)
    {
        // The caller's retained inputs; diagnostics and World-feature tables already point at owned copies.
        inoutPreparation.IsSourcePending = false;
        const Status frozen = internal::FreezeMaterialGraphRayScene(inoutPreparation.Source,
                                                                    inoutPreparation.Capture,
                                                                    inoutPreparation.CpuRemaining,
                                                                    inoutPreparation.Scene);
        if (frozen != Status::Ready)
        {
            inoutPreparation.Result = frozen;
            return;
        }
    }
    ReferenceJob& scene = *inoutPreparation.Scene;
    SceneShaderDiagnostics& diagnostics = inoutPreparation.Diagnostics;
    const usize cpuRemaining = inoutPreparation.CpuRemaining;
    Status status = Status::Ready;
    if (scene.Info.CpuBytes > cpuRemaining)
    {
        status =
            internal::RejectSceneMemory(&diagnostics, SceneMemoryBudget::CpuScene, scene.Info.CpuBytes, cpuRemaining);
    }
    const internal::ReferenceBuildStop& stop = inoutPreparation.Stop;
    if (status == Status::Ready && inoutPreparation.IsGraphScene == true)
    {
        status = internal::FinishMaterialGraphRayScene(scene, &stop);
        if (status == Status::Ready && stop.IsRequested.load(std::memory_order_relaxed) == true)
        {
            status = Status::InvalidState;
        }
        if (status == Status::Ready &&
            ReferenceFingerprint(scene, cpuRemaining - scene.Info.CpuBytes, &diagnostics) == false)
        {
            status =
                diagnostics.ExceededBudget != SceneMemoryBudget::None ? Status::CapacityExceeded : Status::OutOfMemory;
        }
    }
    if (status == Status::Ready && stop.IsRequested.load(std::memory_order_relaxed) == true)
    {
        status = Status::InvalidState;
    }
    if (status == Status::Ready)
    {
        gGpuPreviewScenePacks.fetch_add(1, std::memory_order_acq_rel);
        status = PackGpuScene(scene,
                              inoutPreparation.ShouldPackVisibility,
                              inoutPreparation.ShouldPartitionNativeOpacity,
                              cpuRemaining - scene.Info.CpuBytes,
                              inoutPreparation.Data,
                              inoutPreparation.Texels,
                              inoutPreparation.TexelView,
                              inoutPreparation.Uniform,
                              &diagnostics);
    }
    // World-feature tables follow the scene words at an aligned offset, so each binds as its own range.
    struct WorldTableRange final
    {
        const Array<math::Vector4>* Table;
        usize* OutOffset;
        usize* OutBytes;
    };
    internal::GpuPreviewWorldTables& worldTables = inoutPreparation.WorldTables;
    constexpr usize WORLD_TABLE_COUNT = 2;
    const StaticArray<WorldTableRange, WORLD_TABLE_COUNT> ranges{{
        {&scene.AerialPerspectiveTable, &worldTables.AerialPerspectiveOffset, &worldTables.AerialPerspectiveBytes},
        {&scene.AtmosphereSkyTable, &worldTables.AtmosphereSkyOffset, &worldTables.AtmosphereSkyBytes},
    }};
    Array<math::Vector4>& data = inoutPreparation.Data;
    for (const WorldTableRange& range : ranges)
    {
        const Array<math::Vector4>& table = *range.Table;
        if (status != Status::Ready || table.IsEmpty() == true)
        {
            continue;
        }
        constexpr usize ALIGNMENT_WORDS = LUDUS_GRAPH_WORLD_TABLE_ALIGNMENT_BYTES / sizeof(math::Vector4);
        const usize offsetWords = (data.GetSize() + ALIGNMENT_WORDS - 1) / ALIGNMENT_WORDS * ALIGNMENT_WORDS;
        if (data.TryResize(offsetWords + table.GetSize()) == false)
        {
            status = Status::OutOfMemory;
            continue;
        }
        for (usize i = 0; i < table.GetSize(); ++i)
        {
            data[offsetWords + i] = table[i];
        }
        *range.OutOffset = offsetWords * sizeof(math::Vector4);
        *range.OutBytes = table.GetSize() * sizeof(math::Vector4);
    }
    inoutPreparation.Result = status;
}
} // namespace internal

Status Renderer::prepareGpuPreviewCamera(GpuPreview handle,
                                         const ViewDescription& camera,
                                         uint64 revision,
                                         const GpuPreviewCameraInputs& inputs) noexcept
{
    internal::GpuPreviewRecord* jobOrNull =
        Resolve(mState->GpuPreview->Jobs, internal::GPU_PREVIEW_JOB_COUNT, mState->Owner, handle);
    if (jobOrNull == nullptr || jobOrNull->Setup != Status::Ready || jobOrNull->Info.Pending == true ||
        jobOrNull->HasPendingCamera == true || jobOrNull->ComputeBindingsCreated == false)
    {
        return Status::NotReady;
    }
    internal::GpuPreviewRecord& job = *jobOrNull;
    if (AreExternalInputsBindable(*mState->GpuPreview,
                                  inputs.ExternalInputs,
                                  {job.GraphBuffers.GetData(), job.GraphBuffers.GetSize()},
                                  job.RayPathCapture) == false)
    {
        return Status::InvalidDescription;
    }
    StaticArray<rhi::RasterBindingResource, internal::GPU_PREVIEW_COMPUTE_BINDING_CAPACITY> bindings{};
    // The camera update replaces the uniform, the failure summary and the external inputs; every other binding is the
    // job's.
    static_cast<void>(MakeGpuComputeBindings(*mState->GpuPreview,
                                             job,
                                             job.Parameters,
                                             job.Failures,
                                             inputs.ExternalInputs,
                                             bindings));
    if (sizeof(internal::GpuPreviewUniform) > mState->GpuPreview->Options.GpuByteBudget - mState->GpuPreview->GpuBytes)
    {
        return Status::CapacityExceeded;
    }
    internal::GpuPreviewUniform uniform = job.Uniform;
    uniform.Options.Y = inputs.ToneMappingExposure;
    uniform.Sampling[internal::GPU_PREVIEW_SAMPLE_LIMIT_COMPONENT] = inputs.AccumulationSamples;
    const Status status = job.CameraUpdate.Prepare(mState->Device,
                                                   uniform,
                                                   camera,
                                                   revision,
                                                   GetGpuComputeLayout(*mState->GpuPreview, job),
                                                   {bindings.GetData(), mState->GpuPreview->ComputeBindingCount});
    job.HasPendingCamera = status == Status::Ready || status == Status::Pending;
    if (job.HasPendingCamera == true)
    {
        job.PendingExternalInputs = inputs.ExternalInputs;
        job.GpuBytes += sizeof(internal::GpuPreviewUniform);
        mState->GpuPreview->GpuBytes += sizeof(internal::GpuPreviewUniform);
    }
    else
    {
        job.CameraUpdate.Reset();
    }
    return status;
}
Status Renderer::pollGpuPreviewCamera(GpuPreview handle) noexcept
{
    return mState->GpuPreview->Jobs[Access::Slot(handle)].CameraUpdate.Poll();
}
void Renderer::commitGpuPreviewCamera(GpuPreview handle) noexcept
{
    internal::GpuPreviewRecord& job = mState->GpuPreview->Jobs[Access::Slot(handle)];
    static_cast<void>(rhi::Destroy(mState->Device, job.ComputeBindings));
    static_cast<void>(rhi::Destroy(mState->Device, job.Parameters));
    static_cast<void>(rhi::Destroy(mState->Device, job.Failures));
    job.CameraUpdate.Commit(job.Uniform, job.Parameters, job.ComputeBindings, job.Failures);
    job.ExternalInputs = job.PendingExternalInputs;
    job.PendingExternalInputs = {};
    // The bands copied the previous camera's uniform; RenderGraph prepares them again for the new one.
    internal::ReleaseGpuPreviewTiles(mState->Device, *mState->GpuPreview, job);
    job.HasPendingCamera = false;
    job.GpuBytes -= sizeof(internal::GpuPreviewUniform);
    mState->GpuPreview->GpuBytes -= sizeof(internal::GpuPreviewUniform);
    const uint32 sampleLimit = job.Uniform.Sampling[internal::GPU_PREVIEW_SAMPLE_LIMIT_COMPONENT];
    job.Info.TargetSamples = sampleLimit != 0 ? sampleLimit : job.Info.TargetSamples;
    job.Info.CompletedSamples = 0;
    job.Info.Complete = false;
}
void Renderer::discardGpuPreviewCamera(GpuPreview handle) noexcept
{
    internal::GpuPreviewRecord& job = mState->GpuPreview->Jobs[Access::Slot(handle)];
    if (job.HasPendingCamera == true)
    {
        job.GpuBytes -= sizeof(internal::GpuPreviewUniform);
        mState->GpuPreview->GpuBytes -= sizeof(internal::GpuPreviewUniform);
        job.HasPendingCamera = false;
    }
    job.PendingExternalInputs = {};
    job.CameraUpdate.Reset();
}
Status Renderer::prepareGpuPreviewTile(GpuPreview handle,
                                       const internal::GpuPreviewTileRegion& region,
                                       const VisibilityRasterPass* visibilityOrNull) noexcept
{
    internal::GpuPreviewRecord* jobOrNull =
        Resolve(mState->GpuPreview->Jobs, internal::GPU_PREVIEW_JOB_COUNT, mState->Owner, handle);
    if (jobOrNull == nullptr)
    {
        return Status::InvalidDescription;
    }
    internal::GpuPreviewRecord& job = *jobOrNull;
    internal::GpuPreviewState& state = *mState->GpuPreview;
    // Replace another band's copy; the RHI retains it until its producer retires.
    if (job.TilesOrNull.Get() != nullptr && job.TilesOrNull->Region != region)
    {
        internal::ReleaseGpuPreviewTiles(mState->Device, state, job);
    }
    if (region.IsWhole() == true)
    {
        return Status::Ready;
    }
    if (state.HasVisibilityBuffer != (visibilityOrNull != nullptr))
    {
        return Status::InvalidDescription;
    }
    // A band copies the job's bindings. Those of a job that reads a visibility buffer exist only once the producer's
    // views are attached, which the sequence does after every band is ready: attach them here for the first band.
    // Polling advances pending bindings and reports a failed setup.
    Status attached = PollGpuJob(mState->Device, state, job);
    if (attached == Status::Ready && visibilityOrNull != nullptr)
    {
        attached = PrepareVisibilityInput(mState->Device, state, job, *visibilityOrNull);
    }
    if (attached != Status::Ready)
    {
        return attached;
    }
    if (job.HasPendingCamera == true || job.ComputeBindingsCreated == false)
    {
        return Status::NotReady;
    }
    if (job.TilesOrNull.Get() == nullptr)
    {
        if (sizeof(internal::GpuPreviewUniform) > state.Options.GpuByteBudget - state.GpuBytes)
        {
            return Status::CapacityExceeded;
        }
        internal::GpuPreviewTiles* allocationOrNull = new (std::nothrow) internal::GpuPreviewTiles;
        if (allocationOrNull == nullptr)
        {
            return Status::OutOfMemory;
        }
        core::UniquePtr<internal::GpuPreviewTiles> tiles{allocationOrNull};
        tiles->Region = region;
        internal::GpuPreviewUniform uniform = job.Uniform;
        internal::SetGpuPreviewTile(uniform, region);
        const Status created =
            rhi::CreateBuffer(mState->Device,
                              {rhi::BufferRole::Uniform, sizeof(internal::GpuPreviewUniform)},
                              {reinterpret_cast<const uint8*>(&uniform), sizeof(internal::GpuPreviewUniform)},
                              tiles->Parameters);
        if (created != Status::Ready && created != Status::Pending)
        {
            return created;
        }
        job.TilesOrNull = Move(tiles);
        job.GpuBytes += sizeof(internal::GpuPreviewUniform);
        state.GpuBytes += sizeof(internal::GpuPreviewUniform);
    }
    internal::GpuPreviewTiles& tiles = *job.TilesOrNull;
    if (tiles.HasBindings == false)
    {
        const Status ready = rhi::GetStatus(mState->Device, tiles.Parameters);
        if (ready != Status::Ready)
        {
            return ready;
        }
        StaticArray<rhi::RasterBindingResource, internal::GPU_PREVIEW_COMPUTE_BINDING_CAPACITY> bindings{};
        const usize bindingCount =
            MakeGpuComputeBindings(state, job, tiles.Parameters, job.Failures, job.ExternalInputs, bindings);
        const Status bound = rhi::CreateBindingSet(mState->Device,
                                                   GetGpuComputeLayout(state, job),
                                                   {bindings.GetData(), bindingCount},
                                                   tiles.Bindings);
        if (bound != Status::Ready && bound != Status::Pending)
        {
            internal::ReleaseGpuPreviewTiles(mState->Device, state, job);
            return bound;
        }
        tiles.HasBindings = true;
    }
    return rhi::GetStatus(mState->Device, tiles.Bindings);
}
Status Renderer::getGpuPreviewFailures(GpuPreview handle, rhi::BufferHandle& outBuffer) const noexcept
{
    const internal::GpuPreviewRecord& job = mState->GpuPreview->Jobs[Access::Slot(handle)];
    if (mState->GpuPreview->HasFailureSummary == false)
    {
        return Status::Unsupported;
    }
    if (job.Setup != Status::Ready || job.Failures == rhi::BufferHandle{})
    {
        return Status::NotReady;
    }
    outBuffer = job.Failures;
    return Status::Ready;
}
uint32 Renderer::getGpuPreviewLightCount(GpuPreview handle) const noexcept
{
    const internal::GpuPreviewRecord& job = mState->GpuPreview->Jobs[Access::Slot(handle)];
    constexpr usize EMITTER_COUNT = 2;
    constexpr usize ANALYTIC_LIGHT_COUNT = 3;
    return job.Uniform.Counts[EMITTER_COUNT] + job.Uniform.Counts[ANALYTIC_LIGHT_COUNT];
}
} // namespace ludus::graphics::renderer

namespace ludus::graphics::renderer::internal
{
rhi::RasterStatus
RenderGraphRayPass::GetAccumulation(Renderer& inoutRenderer, GpuPreview preview, rhi::BufferHandle& outBuffer) noexcept
{
    if (inoutRenderer.mState.Get() == nullptr || inoutRenderer.mState->GpuPreview.Get() == nullptr)
    {
        return rhi::RasterStatus::InvalidState;
    }
    GpuPreviewRecord* recordOrNull =
        Resolve(inoutRenderer.mState->GpuPreview->Jobs, GPU_PREVIEW_JOB_COUNT, inoutRenderer.mState->Owner, preview);
    if (recordOrNull == nullptr)
    {
        return rhi::RasterStatus::InvalidHandle;
    }
    if (recordOrNull->Info.Pending == true)
    {
        return rhi::RasterStatus::NotReady;
    }
    outBuffer = recordOrNull->Accumulation;
    return rhi::RasterStatus::Ready;
}
#if defined(LUDUS_RENDERER_TEST_READBACK)
rhi::RasterStatus RenderGraphRayPass::EnableOpacityPartitioningForTesting(Renderer& inoutRenderer) noexcept
{
    if (inoutRenderer.mState.Get() == nullptr || inoutRenderer.mState->GpuPreview.Get() == nullptr)
    {
        return rhi::RasterStatus::InvalidState;
    }
    GpuPreviewState& state = *inoutRenderer.mState->GpuPreview;
    if (state.HasNativeRayQueries == false)
    {
        return rhi::RasterStatus::Unsupported;
    }
    for (const GpuPreviewSceneRecord& scene : state.Scenes)
    {
        if (scene.References != 0)
        {
            return rhi::RasterStatus::InvalidState;
        }
    }
    state.ShouldPartitionNativeOpacity = true;
    return rhi::RasterStatus::Ready;
}
bool RenderGraphRayPass::HasMixedOpacityRangesForTesting(const Renderer& renderer, GpuPreview preview) noexcept
{
    if (renderer.mState.Get() == nullptr || renderer.mState->GpuPreview.Get() == nullptr)
    {
        return false;
    }
    const GpuPreviewRecord* recordOrNull =
        Resolve(renderer.mState->GpuPreview->Jobs, GPU_PREVIEW_JOB_COUNT, renderer.mState->Owner, preview);
    return recordOrNull != nullptr && (recordOrNull->Uniform.Sampling[2] & LUDUS_GPU_PREVIEW_MIXED_OPACITY_FLAG) != 0;
}
rhi::RasterStatus RenderGraphRayPass::GetAccumulationForTesting(Renderer& inoutRenderer,
                                                                GpuPreview preview,
                                                                rhi::BufferHandle& outBuffer) noexcept
{
    return GetAccumulation(inoutRenderer, preview, outBuffer);
}
#endif
} // namespace ludus::graphics::renderer::internal
