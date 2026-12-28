// Inspectable single-actor control for the native RT3 replay. No reference transport or GPU packing changes.
// Thanks to Timo Aila, Tero Karras and Samuli Laine, On Quality Metrics of Bounding Volume Hierarchies,
// HPG 2013, sections 1–2, equations 1, 3 and 4, for SAH, endpoint overlap and leaf count variability.
// https://research.nvidia.com/sites/default/files/pubs/2013-09_On-Quality-Metrics/aila2013hpg_paper.pdf
// Here box traversal and triangle intersection have unit cost. The measured rays are the fixture's own.
#include "../src/internal/reference_data.h"
#include "dynamic_motion.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/ray_triangle.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/time/time.hpp>

namespace
{
using namespace ludus::testing::dynamic;
using namespace ludus::foundation;
namespace internal = ludus::graphics::renderer::internal;
using Scene = internal::ReferenceSceneData;
using Node = internal::ReferenceBvhNode;
using Bounds = math::Aabb3;
[[maybe_unused]] constexpr logging::LogCategory LOG_TREE{"RT3-software"};
constexpr usize ROTATION_LIMIT = 16;
constexpr usize CLASSES = 3;
constexpr usize NO_HIT = ~usize{0};
enum class Method : uint8
{
    Rebuild,
    Refit,
    Rotate
};

Bounds GetBounds(const internal::ReferenceTriangle& triangle)
{
    Bounds bounds = math::EmptyAabb3();
    for (const math::Vector3 point : triangle.Positions)
    {
        bounds = math::Merge(bounds, {point, point});
    }
    return bounds;
}
float64 GetArea(const Bounds& bounds)
{
    const math::Vector3 size = bounds.Max - bounds.Min;
    return 2 * static_cast<float64>(size.X * size.Y + size.Y * size.Z + size.Z * size.X);
}

Bounds Refit(Scene& inoutScene, uint32 index)
{
    Node& node = inoutScene.Nodes[index];
    if (node.Count == 0)
    {
        const Bounds left = Refit(inoutScene, node.Left);
        node.Bounds = math::Merge(left, Refit(inoutScene, node.Right));
    }
    else
    {
        node.Bounds = math::EmptyAabb3();
        for (usize i = node.First; i < node.First + node.Count; ++i)
        {
            node.Bounds = math::Merge(node.Bounds, GetBounds(inoutScene.Triangles[inoutScene.Order[i]]));
        }
    }
    return node.Bounds;
}

// Thanks to Daniel Kopta et al., Fast, Effective BVH Updates for Animated Scenes, I3D 2012, figure 1 and
// section 2, https://hwrt.cs.utah.edu/papers/hwrt_rotations.pdf. One postorder pass, only child/grandchild
// exchanges, no leaf splitting. A swap preserves the root box and changes just one child's area.
void Rotate(Scene& inoutScene, uint32 index, usize& inoutChanges)
{
    Node& root = inoutScene.Nodes[index];
    if (root.Count != 0 || inoutChanges == ROTATION_LIMIT)
    {
        return;
    }
    Rotate(inoutScene, root.Left, inoutChanges);
    Rotate(inoutScene, root.Right, inoutChanges);
    if (inoutChanges == ROTATION_LIMIT)
    {
        return;
    }
    float64 best = 0;
    uint32* siblingOrNull = nullptr;
    uint32* grandchildOrNull = nullptr;
    Node* parentOrNull = nullptr;
    for (const bool isLeft : {true, false})
    {
        Node& child = inoutScene.Nodes[isLeft == true ? root.Left : root.Right];
        uint32& sibling = isLeft == true ? root.Right : root.Left;
        if (child.Count != 0)
        {
            continue;
        }
        for (const bool isFirst : {true, false})
        {
            const Bounds combined = math::Merge(inoutScene.Nodes[sibling].Bounds,
                                                inoutScene.Nodes[isFirst == true ? child.Right : child.Left].Bounds);
            const float64 saving = GetArea(child.Bounds) - GetArea(combined);
            if (saving > best)
            {
                best = saving;
                siblingOrNull = &sibling;
                grandchildOrNull = isFirst == true ? &child.Left : &child.Right;
                parentOrNull = &child;
            }
        }
    }
    if (parentOrNull != nullptr && siblingOrNull != nullptr && grandchildOrNull != nullptr)
    {
        const uint32 raised = *grandchildOrNull;
        *grandchildOrNull = *siblingOrNull;
        *siblingOrNull = raised;
        parentOrNull->Bounds =
            math::Merge(inoutScene.Nodes[parentOrNull->Left].Bounds, inoutScene.Nodes[parentOrNull->Right].Bounds);
        ++inoutChanges;
    }
}

struct Quality final
{
    float64 Sah = 0;
    float64 Overlap = 0;
    StaticArray<bool, TRIANGLES> Seen{};
};
usize Inspect(const Scene& scene, uint32 index, usize depth, Quality& inoutQuality)
{
    LUDUS_REQUIRE(depth <= internal::REFERENCE_BVH_MAX_DEPTH);
    const Node& node = scene.Nodes[index];
    usize owned = node.Count;
    Bounds bounds = math::EmptyAabb3();
    if (node.Count == 0)
    {
        owned = Inspect(scene, node.Left, depth + 1, inoutQuality);
        owned += Inspect(scene, node.Right, depth + 1, inoutQuality);
        bounds = math::Merge(scene.Nodes[node.Left].Bounds, scene.Nodes[node.Right].Bounds);
    }
    else
    {
        LUDUS_REQUIRE(node.Count <= internal::REFERENCE_BVH_MAX_LEAF_PRIMITIVES);
        for (usize i = node.First; i < node.First + node.Count; ++i)
        {
            const usize primitive = scene.Order[i];
            LUDUS_REQUIRE(inoutQuality.Seen[primitive] == false);
            inoutQuality.Seen[primitive] = true;
            bounds = math::Merge(bounds, GetBounds(scene.Triangles[primitive]));
        }
    }
    LUDUS_REQUIRE(node.Bounds.Min == bounds.Min && node.Bounds.Max == bounds.Max);
    // Equal-area triangles on a lattice. Every pose shifts by an integral number of cells, so a node
    // contains either the whole triangle or none of its area. Subtract the node's own surfaces.
    usize enclosed = 0;
    for (const internal::ReferenceTriangle& triangle : scene.Triangles)
    {
        const Bounds combined = math::Merge(bounds, GetBounds(triangle));
        if (combined.Min == bounds.Min && combined.Max == bounds.Max)
        {
            ++enclosed;
        }
    }
    LUDUS_REQUIRE(enclosed >= owned);
    const float64 cost = node.Count == 0 ? 1 : node.Count;
    inoutQuality.Sah += cost * GetArea(bounds) / GetArea(scene.Bounds);
    inoutQuality.Overlap += cost * static_cast<float64>(enclosed - owned) / TRIANGLES;
    return owned;
}

struct Probe final
{
    math::Ray3 Ray{};
    bool IsVisibility = false;
    usize Primitive = NO_HIT;
    float32 Distance = RAY_HEIGHT * 2;
    usize Nodes = 0;
    usize Leaves = 0;
    usize Tests = 0;
};
void TestTriangle(const Scene& scene, usize primitive, Probe& inoutProbe)
{
    ++inoutProbe.Tests;
    const internal::ReferenceTriangle& triangle = scene.Triangles[primitive];
    float32 distance = 0;
    math::Vector2 weights;
    if (math::TryIntersectRayTriangle(inoutProbe.Ray.Origin,
                                      inoutProbe.Ray.Direction,
                                      triangle.Positions[0],
                                      triangle.Positions[1],
                                      triangle.Positions[2],
                                      distance,
                                      weights) == true &&
        distance < inoutProbe.Distance)
    {
        inoutProbe.Primitive = primitive;
        inoutProbe.Distance = distance;
    }
}
void Visit(const Scene& scene, uint32 index, Probe& inoutProbe)
{
    ++inoutProbe.Nodes;
    const Node& node = scene.Nodes[index];
    math::RayHit hit;
    LUDUS_REQUIRE(math::TryRayAabb(inoutProbe.Ray, node.Bounds, {0, static_cast<float64>(inoutProbe.Distance)}, hit) ==
                  math::MathStatus::Success);
    if (hit.Result == math::HitResult::Miss)
    {
        return;
    }
    if (node.Count == 0)
    {
        Visit(scene, node.Left, inoutProbe);
        if (inoutProbe.IsVisibility == false || inoutProbe.Primitive == NO_HIT)
        {
            Visit(scene, node.Right, inoutProbe);
        }
        return;
    }
    ++inoutProbe.Leaves;
    for (usize i = node.First; i < node.First + node.Count; ++i)
    {
        TestTriangle(scene, scene.Order[i], inoutProbe);
        if (inoutProbe.IsVisibility == true && inoutProbe.Primitive != NO_HIT)
        {
            break;
        }
    }
}

uint64 Measure(const Scene& scene, const Rays& rays, usize group)
{
    StaticArray<Probe, TRIANGLES> probes{};
    for (usize lane = 0; lane < TRIANGLES; ++lane)
    {
        const rhi::RayInput& input = rays[MOVING * TRIANGLES + lane];
        probes[lane].Ray.Origin = {input.Origin[0], input.Origin[1], input.Origin[2]};
        probes[lane].IsVisibility = group == 1;
        if (group == 2)
        {
            // Deterministic non-coherent secondary directions, still crossing the actor.
            const float32 slope = (static_cast<float32>((lane * 37) % 19) - 9) * 0.015F;
            probes[lane].Ray.Direction = {slope, -slope * 0.5F, -1};
        }
    }
    const uint64 start = time::NowTicks();
    for (Probe& probe : probes)
    {
        Visit(scene, 0, probe);
    }
    const uint64 elapsed = time::NowTicks() - start;
    [[maybe_unused]] usize nodes = 0;
    [[maybe_unused]] usize tests = 0;
    float64 leaves = 0;
    float64 squared = 0;
    for (const Probe& probe : probes)
    {
        Probe expected;
        expected.Ray = probe.Ray;
        for (usize i = 0; i < TRIANGLES; ++i)
        {
            TestTriangle(scene, i, expected);
        }
        LUDUS_REQUIRE((probe.Primitive == NO_HIT) == (expected.Primitive == NO_HIT));
        if (probe.IsVisibility == false)
        {
            LUDUS_REQUIRE(probe.Primitive == expected.Primitive &&
                          math::Abs(probe.Distance - expected.Distance) <= TOLERANCE_METRES);
        }
        nodes += probe.Nodes;
        tests += probe.Tests;
        leaves += static_cast<float64>(probe.Leaves);
        squared += static_cast<float64>(probe.Leaves * probe.Leaves);
    }
    const float64 mean = leaves / TRIANGLES;
    [[maybe_unused]] const float64 deviation = math::Sqrt(math::Max(0.0, squared / TRIANGLES - mean * mean));
    LUDUS_LOG_INFO(LOG_TREE, "rays {} {} {} {} {}", group, nodes, tests, deviation, elapsed);
    return elapsed;
}

usize GetTreeBytes(const Scene& scene)
{
    return scene.Nodes.GetCapacity() * sizeof(Node) + scene.Order.GetCapacity() * sizeof(uint32) +
           scene.Triangles.GetCapacity() * sizeof(internal::ReferenceTriangle);
}
void Run(Method method)
{
    Motion motion(nullptr);
    Rays rays;
    FillRays(rays);
    Scene accepted;
    for (const Step step :
         {Step::Initial, Step::Small, Step::Overlap, Step::Rest, Step::Separate, Step::HeldOut, Step::Return})
    {
        static_cast<void>(motion.Apply(step, Route::Refit, 1));
        Scene candidate;
        LUDUS_REQUIRE(candidate.Triangles.TryResize(TRIANGLES) == true);
        for (usize i = 0; i < TRIANGLES; ++i)
        {
            internal::ReferenceTriangle& triangle = candidate.Triangles[i];
            triangle.Area = 0.5F * SIDE * SIDE;
            triangle.Primitive = static_cast<uint32>(i);
            for (usize corner = 0; corner < CORNERS; ++corner)
            {
                const usize vertex = i * CORNERS + corner;
                SkinnedVertex posed;
                const SkinnedVertex bind{ .Position = motion.Positions[vertex] + motion.Deltas[vertex] };
                LUDUS_REQUIRE(TrySkinVertex(motion.Skin[vertex], motion.Palette, bind, posed) == true);
                triangle.Positions[corner] = posed.Position;
            }
        }
        const bool shouldBuild = step == Step::Initial || method == Method::Rebuild;
        const uint64 start = time::NowTicks();
        if (shouldBuild == true)
        {
            LUDUS_REQUIRE(internal::BuildReferenceBvh(candidate) == rhi::RasterStatus::Ready);
        }
        else
        {
            LUDUS_REQUIRE(candidate.Nodes.TryAddRange(accepted.Nodes) == true &&
                          candidate.Order.TryAddRange(accepted.Order) == true);
            candidate.Bounds = Refit(candidate, 0);
        }
        [[maybe_unused]] const uint64 updated = time::NowTicks();
        usize changes = 0;
        if (shouldBuild == false && method == Method::Rotate)
        {
            Rotate(candidate, 0, changes);
        }
        [[maybe_unused]] const uint64 repaired = time::NowTicks();
        if (method == Method::Rotate && step == Step::HeldOut)
        {
            LUDUS_REQUIRE(changes > 0 && changes <= ROTATION_LIMIT);
        }
        [[maybe_unused]] const usize live = GetTreeBytes(candidate) + GetTreeBytes(accepted);
        [[maybe_unused]] const usize scratch = shouldBuild == true ? TRIANGLES * sizeof(uint32) : 0;
        accepted = Move(candidate);
        [[maybe_unused]] const uint64 published = time::NowTicks();
        Quality quality;
        LUDUS_REQUIRE(Inspect(accepted, 0, 0, quality) == TRIANGLES);
        [[maybe_unused]] uint64 trace = 0;
        for (usize group = 0; group < CLASSES; ++group)
        {
            trace += Measure(accepted, rays, group);
        }
        LUDUS_LOG_INFO(LOG_TREE,
                       "tree {} {} {} {} {} {} {} {} {} {} {} {}",
                       static_cast<uint32>(method),
                       static_cast<uint32>(step),
                       changes,
                       quality.Sah,
                       quality.Overlap,
                       updated - start,
                       repaired - updated,
                       published - repaired,
                       trace,
                       published - start + trace,
                       live,
                       scratch);
    }
}
} // namespace

int main()
{
    logging::LogConfig settings;
    settings.Mode = logging::LogMode::Synchronous;
    settings.EnableFile = false;
    static_cast<void>(logging::LogSystem::Initialize(settings));
    Run(Method::Rebuild);
    Run(Method::Refit);
    Run(Method::Rotate);
    logging::LogSystem::Shutdown();
    return 0;
}
