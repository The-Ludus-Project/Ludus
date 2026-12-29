#include "internal/viewport_walk_collision.h"

#include "internal/render_scene.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/gameplay/traversal/walking_controller.h>

namespace ludus::editor
{
using namespace foundation;

namespace
{
using StartStatus = gameplay::traversal::WalkingController::StartStatus;

/// Borrow the scene's Static Collider meshes; the scene keeps their storage alive.
StartStatus CollectStaticColliders(const RenderScene& scene,
                                   Array<gameplay::traversal::StaticColliderInstance>& outInstances) noexcept
{
    if (scene.Definition != nullptr && scene.Definition->Meshes.GetSize() != static_cast<usize>(scene.Meshes.size()))
    {
        return StartStatus::GeometryUnavailable;
    }
    for (const PreviewObject& object : scene.Objects)
    {
        if (scene.StaticColliderEntityIds.contains(object.Id) == false)
        {
            continue;
        }
        if (object.Mesh < 0 || object.Mesh >= scene.Meshes.size())
        {
            return StartStatus::GeometryUnavailable;
        }
        uint32 grid = 0;
        if (object.IsVoxelChunkMesh == true)
        {
            for (qsizetype index = 0; index < scene.Voxels.size(); ++index)
            {
                if (scene.Voxels[index].Id == object.Id)
                {
                    grid = static_cast<uint32>(index + 1);
                    break;
                }
            }
            if (grid == 0)
            {
                return StartStatus::GeometryUnavailable;
            }
        }
        const gameplay::traversal::StaticColliderInstance instance
        {
            .PositionsMesh = GetRenderSceneMeshPositions(scene, object.Mesh),
            .TriangleIndices = GetRenderSceneMeshIndices(scene, object.Mesh),
            .MeshToWorld = object.Transform,
            .VoxelGrid = grid,
        };
        if (outInstances.TryAdd(instance) == false)
        {
            return StartStatus::GeometryUnavailable;
        }
    }
    return StartStatus::Ready;
}
} // namespace

StartStatus StartWorldWalk(const RenderScene& scene,
                           math::Vector3d eyeWorld,
                           gameplay::traversal::WalkingController& inoutWalk) noexcept
{
    Array<gameplay::traversal::StaticColliderInstance> instances;
    const StartStatus collected = CollectStaticColliders(scene, instances);
    if (collected != StartStatus::Ready)
    {
        return collected;
    }
    return inoutWalk.Start({instances.GetData(), instances.GetSize()}, eyeWorld);
}

StartStatus RefreshWorldWalk(const RenderScene& scene, gameplay::traversal::WalkingController& inoutWalk) noexcept
{
    Array<gameplay::traversal::StaticColliderInstance> instances;
    const StartStatus collected = CollectStaticColliders(scene, instances);
    return collected == StartStatus::Ready ? inoutWalk.ReplaceStaticGeometry(instances.AsView()) : collected;
}

StartStatus CookWorldWalk(const RenderScene& scene, gameplay::traversal::WalkingController& inoutWalk) noexcept
{
    Array<gameplay::traversal::StaticColliderInstance> instances;
    const StartStatus collected = CollectStaticColliders(scene, instances);
    if (collected != StartStatus::Ready)
    {
        return collected;
    }
    return inoutWalk.Cook({instances.GetData(), instances.GetSize()});
}
} // namespace ludus::editor
