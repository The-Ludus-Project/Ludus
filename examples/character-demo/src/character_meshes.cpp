#include "character_meshes.h"

#include "character_motion.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/geometry.hpp>

namespace ludus::character_demo
{
namespace
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::StaticArray;
namespace math = foundation::math;
constexpr usize AXES = 3;
constexpr usize FACE_CORNERS = 4;
constexpr usize TRIANGLE_CORNERS = 3;
/// Two triangles over the corners 0 (-,-), 1 (+,-), 2 (-,+) and 3 (+,+).
constexpr usize FACE_INDEX_COUNT = TRIANGLE_CORNERS * 2;
constexpr StaticArray<uint32, FACE_INDEX_COUNT> FACE_INDICES{{0, 1, 3, 0, 3, 2}};

struct Box final
{
    math::Vector3 Center;
    math::Vector3 HalfSize;
};
math::Vector3 MakeAxis(usize axis, float32 length) noexcept
{
    return {axis == 0 ? length : 0, axis == 1 ? length : 0, axis == 2 ? length : 0};
}
float32 GetComponent(math::Vector3 value, usize axis) noexcept
{
    return axis == 0 ? value.X : (axis == 1 ? value.Y : value.Z);
}
/// Append the face of a box on one side (1 or -1) of an axis.
[[nodiscard]] bool TryAddFace(const Box& box, usize axis, float32 side, PropMesh& inoutMesh) noexcept
{
    const math::Vector3 normal = MakeAxis(axis, side);
    const math::Vector3 across = MakeAxis((axis + 1) % AXES, 1);
    const math::Vector3 along = math::Cross(normal, across);
    const uint32 first = static_cast<uint32>(inoutMesh.Positions.GetSize());
    const float32 halfAcross = math::Abs(math::Dot(box.HalfSize, across));
    const float32 halfAlong = GetComponent(box.HalfSize, (axis + 2) % AXES);
    bool isAdded = true;
    for (usize corner = 0; corner < FACE_CORNERS; ++corner)
    {
        const float32 u = (corner & 1U) != 0 ? 1.0F : -1.0F;
        const float32 v = (corner & 2U) != 0 ? 1.0F : -1.0F;
        const math::Vector3 position = box.Center + normal * GetComponent(box.HalfSize, axis) +
                                       across * (u * halfAcross) + along * (v * halfAlong);
        isAdded = isAdded == true && inoutMesh.Positions.TryAdd(position) == true &&
                  inoutMesh.Normals.TryAdd(normal) == true && inoutMesh.Uvs.TryAdd({u * halfAcross, v * halfAlong});
    }
    for (const uint32 index : FACE_INDICES)
    {
        isAdded = isAdded == true && inoutMesh.Indices.TryAdd(first + index) == true;
    }
    return isAdded;
}
bool TryAddBox(const Box& box, PropMesh& inoutMesh) noexcept
{
    bool isAdded = true;
    for (usize axis = 0; axis < AXES; ++axis)
    {
        isAdded = isAdded == true && TryAddFace(box, axis, 1, inoutMesh) == true &&
                  TryAddFace(box, axis, -1, inoutMesh) == true;
    }
    return isAdded;
}
constexpr usize TOOL_BOX_COUNT = 5;
constexpr StaticArray<Box, TOOL_BOX_COUNT> TOOL_BOXES{{
    {{0, -0.01F, 0}, {0.014F, 0.055F, 0.018F}},                     // Main grip.
    {{0, -0.005F, TOOL_FORE_GRIP_METRES}, {0.014F, 0.05F, 0.018F}}, // Fore grip.
    {{0, 0.075F, 0.12F}, {0.03F, 0.032F, 0.24F}},                   // Body.
    {{0, 0.08F, 0.46F}, {0.018F, 0.018F, 0.12F}},                   // Emitter.
    {{0, 0.06F, -0.2F}, {0.022F, 0.045F, 0.09F}},                   // Shoulder rest.
}};
} // namespace

bool TryComputeNormals(BorrowedView<const math::Vector3> positions,
                       BorrowedView<const uint32> indices,
                       Array<math::Vector3>& outNormals) noexcept
{
    outNormals.Clear();
    if (outNormals.TryResize(positions.GetSize()) == false)
    {
        return false;
    }
    for (usize corner = 0; corner + 2 < indices.GetSize(); corner += TRIANGLE_CORNERS)
    {
        const math::Vector3 origin = positions[indices[corner]];
        const math::Vector3 weighted =
            math::Cross(positions[indices[corner + 1]] - origin, positions[indices[corner + 2]] - origin);
        for (usize i = 0; i < TRIANGLE_CORNERS; ++i)
        {
            math::Vector3& normal = outNormals[indices[corner + i]];
            normal = normal + weighted;
        }
    }
    for (math::Vector3& normal : outNormals)
    {
        if (math::TryNormalize(normal, normal) != math::MathStatus::Success)
        {
            normal = {0, 1, 0};
        }
    }
    return true;
}
bool TryMakeTool(PropMesh& outMesh) noexcept
{
    outMesh = {};
    bool isMade = true;
    for (const Box& box : TOOL_BOXES)
    {
        isMade = isMade == true && TryAddBox(box, outMesh) == true;
    }
    return isMade;
}
bool TryMakeFloor(float32 halfExtent, PropMesh& outMesh) noexcept
{
    outMesh = {};
    return TryAddFace({{0, 0, 0}, {halfExtent, 0, halfExtent}}, 1, 1, outMesh);
}
} // namespace ludus::character_demo
