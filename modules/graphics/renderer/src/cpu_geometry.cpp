#include "internal/cpu_geometry.hpp"
#include "internal/visibility_buffer.h"

#include <ludus/content/render_graph_format/runtime_package.h>
#include <ludus/foundation/math/transform.hpp>

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
namespace format = content::render_graph_format;
using namespace render_graph_cpu;

namespace
{
constexpr uint32 ROW_COUNT = 4;
constexpr uint32 POSITION_CHANNELS = 3;
constexpr uint32 COLOR_LOCATION = format::STATIC_INPUT_COUNT - 1;
constexpr uint32 PRIMITIVE_LOCATION = format::STATIC_INPUT_COUNT;
constexpr uint32 INSTANCE_LOCATION = format::VISIBILITY_INPUT_COUNT - 1;
constexpr uint32 ROW_BYTES = sizeof(math::Vector4);
struct Instance final
{
    math::Matrix4 Rows;
    math::Vector4 Color;
    math::Vector2 DrawInstance;
};
constexpr StaticArray<CpuVertexAttribute, format::VISIBILITY_INPUT_COUNT> ATTRIBUTES{{
    {0, 0, 0, POSITION_CHANNELS},
    {1, 1, 0, ROW_COUNT},
    {2, 1, ROW_BYTES, ROW_COUNT},
    {ROW_COUNT - 1, 1, 2 * ROW_BYTES, ROW_COUNT},
    {ROW_COUNT, 1, (ROW_COUNT - 1) * ROW_BYTES, ROW_COUNT},
    {COLOR_LOCATION, 1, sizeof(math::Matrix4), ROW_COUNT},
    {PRIMITIVE_LOCATION, 0, sizeof(math::Vector3), 2},
    {INSTANCE_LOCATION, 1, sizeof(math::Matrix4) + ROW_BYTES, 2},
}};

template <typename Value>
[[nodiscard]] CpuGraphStatus
Upload(CpuResourceStore& inoutStore, const Array<Value>& data, CpuVertexStream& outStream) noexcept
{
    CpuResource resource;
    const usize bytes = data.GetSize() * sizeof(Value);
    CpuGraphStatus status = inoutStore.CreateBuffer(bytes, resource);
    if (status == CpuGraphStatus::Success)
    {
        CpuResourceVersion version;
        status = inoutStore.Write(resource, {reinterpret_cast<const uint8*>(data.GetData()), bytes}, version);
        if (status == CpuGraphStatus::Success)
        {
            outStream = { .Resource = resource, .ReadVersion = version.Version, .Stride = sizeof(Value) };
        }
    }
    return status;
}
} // namespace

CpuGraphStatus CpuGeometry::Prepare(CpuResourceStore& inoutStore,
                                    const RenderGraphSceneDescription& scene,
                                    const ViewDescription& camera,
                                    usize budget) noexcept
{
    if (scene.Items.IsValid() == false || scene.Meshes.IsValid() == false ||
        scene.Items.GetSize() > budget / sizeof(Instance) || scene.Meshes.GetSize() > budget / sizeof(CpuVertexStream))
    {
        return CpuGraphStatus::InvalidArgument;
    }
    Array<CpuVertexStream> meshes;
    Array<Instance> instances;
    if (meshes.TryResize(scene.Meshes.GetSize()) == false || instances.TryResize(scene.Items.GetSize()) == false ||
        Items.TryResize(scene.Items.GetSize()) == false)
    {
        return CpuGraphStatus::OutOfMemory;
    }
    for (usize index = 0; index < scene.Items.GetSize(); ++index)
    {
        const RenderGraphItem& item = scene.Items[index];
        if (item.IsIntentionallyExcluded == true || item.MeshIndex >= meshes.GetSize() ||
            item.Coverage != RenderGraphMaterial::Opaque || item.FoliageOrNull != nullptr ||
            scene.Meshes[item.MeshIndex].Layout != RenderGraphLayout::Static || item.Uniforms.IsEmpty() == false)
        {
            return CpuGraphStatus::UnsupportedOperation;
        }
        CpuVertexStream& stream = meshes[item.MeshIndex];
        if (stream.ReadVersion == CPU_NO_VERSION)
        {
            const MeshDescription& mesh = scene.Meshes[item.MeshIndex].Geometry;
            Array<VisibilityVertex> vertices;
            Array<uint32> indices;
            const rhi::RasterStatus result = ExpandVisibilityGeometry({mesh.Positions, mesh.VertexCount},
                                                                      {mesh.Indices, mesh.IndexCount},
                                                                      budget,
                                                                      vertices,
                                                                      indices);
            if (result != rhi::RasterStatus::Ready)
            {
                return result == rhi::RasterStatus::CapacityExceeded ? CpuGraphStatus::BudgetExceeded
                                                                     : CpuGraphStatus::InvalidArgument;
            }
            const CpuGraphStatus status = Upload(inoutStore, vertices, stream);
            if (status != CpuGraphStatus::Success)
            {
                return status;
            }
        }
        Items[index][0] = stream;
        const float32 identity = static_cast<float32>(index);
        instances[index] = {math::Transpose(camera.WorldToClip * math::ToMatrix4(item.MeshToWorld)),
                            item.Material.Color,
                            {identity, identity}};
    }
    if (instances.IsEmpty() == true)
    {
        return CpuGraphStatus::Success;
    }
    CpuVertexStream stream;
    const CpuGraphStatus status = Upload(inoutStore, instances, stream);
    stream.IsPerInstance = true;
    for (Streams& streams : Items)
    {
        streams[1] = stream;
    }
    return status;
}

CpuGraphStatus CpuGeometry::MakeDraws(const RenderGraphSceneDescription& scene,
                                      const CpuGraphOperation& operation,
                                      Array<CpuRasterDraw>& outDraws) const noexcept
{
    if (operation.VertexOrNull == nullptr)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    usize inputCount = 0;
    for (const format::CpuStageFieldRecord& field : operation.VertexOrNull->GetStageFields())
    {
        if (field.Direction == format::CpuStageDirection::Input)
        {
            ++inputCount;
        }
    }
    if (inputCount != format::STATIC_INPUT_COUNT && inputCount != format::VISIBILITY_INPUT_COUNT)
    {
        return CpuGraphStatus::IncompatibleKernel;
    }
    if (inputCount == format::VISIBILITY_INPUT_COUNT && Items.GetSize() > VISIBILITY_MAX_INSTANCE_COUNT)
    {
        return CpuGraphStatus::BudgetExceeded;
    }
    if (outDraws.TryResize(Items.GetSize()) == false)
    {
        return CpuGraphStatus::OutOfMemory;
    }
    for (usize index = 0; index < Items.GetSize(); ++index)
    {
        const MeshDescription& mesh = scene.Meshes[scene.Items[index].MeshIndex].Geometry;
        // ExpandVisibilityGeometry emits one vertex per corner, already in index order.
        outDraws[index] =
        {
            .VertexOrNull = operation.VertexOrNull,
            .FragmentOrNull = operation.FragmentOrNull,
            .Streams = {Items[index].GetData(), Items[index].GetSize()},
            .Attributes = {ATTRIBUTES.GetData(), inputCount},
            .VertexCount = static_cast<uint32>(mesh.IndexCount),
            .FirstInstance = static_cast<uint32>(index),
            .State = operation.Raster,
        };
    }
    return CpuGraphStatus::Success;
}
} // namespace ludus::graphics::renderer::internal
