#include "course.h"
#include "workload.h"

#include <ludus/foundation/math/geometry.hpp>
#include <ludus/gameplay/traversal/walking_controller.h>
#include <ludus/physics/collision/queries.h>
#include <ludus/physics/collision/triangle_mesh.h>

#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
#    include "../../../modules/physics/benchmarks/workload.h"

namespace ludus::physics::collision
{
// Independent preorder walk. Require exact source corners, one owner per index and parent containment.
// The oriented variant keeps the same mesh and adds a single bounded, preallocated interval per node.
class TriangleMeshWorkload final
{
public:
    static usize GetNodeBytes(const TriangleMesh& mesh) noexcept
    {
        return mesh.GetNodeCount() * sizeof(TriangleMesh::Node);
    }

    static bool Inspect(const TriangleMesh& mesh,
                        const TriangleMeshSource& source,
                        foundation::BorrowedView<benchmark::Slab> slabs,
                        bool shouldAudit) noexcept
    {
        if (slabs.GetSize() != mesh.GetNodeCount() ||
            mesh.GetTriangleCount() != source.Indices.GetSize() / TRIANGLE_FEATURE_COUNT)
        {
            return false;
        }
        foundation::Array<uint8> seen;
        if (shouldAudit == true && seen.TryResize(mesh.GetTriangleCount(), 0) == false)
        {
            return false;
        }
        // A preorder subtree ends immediately after its right child. Verify all nodes are reachable once.
        foundation::Array<usize> ends;
        if (shouldAudit == true && ends.TryResize(mesh.GetNodeCount()) == false)
        {
            return false;
        }
        usize owned = 0;
        for (usize i = mesh.GetNodeCount(); i > 0; --i)
        {
            const usize index = i - 1;
            const TriangleMesh::Node& node = mesh.mNodes[index];
            const auto contains = [&](foundation::math::Vector3 pointMesh) {
                return node.BoundsMesh.Min.X <= pointMesh.X && pointMesh.X <= node.BoundsMesh.Max.X &&
                       node.BoundsMesh.Min.Y <= pointMesh.Y && pointMesh.Y <= node.BoundsMesh.Max.Y &&
                       node.BoundsMesh.Min.Z <= pointMesh.Z && pointMesh.Z <= node.BoundsMesh.Max.Z;
            };
            if (node.Count == 0)
            {
                if (i >= mesh.GetNodeCount() || node.Right <= i || node.Right >= mesh.GetNodeCount())
                {
                    return false;
                }
                if (shouldAudit == true)
                {
                    if (ends[i] != node.Right)
                    {
                        return false;
                    }
                    ends[index] = ends[node.Right];
                }
                const auto containsChild = [&](usize child) {
                    return contains(mesh.mNodes[child].BoundsMesh.Min) == true &&
                           contains(mesh.mNodes[child].BoundsMesh.Max) == true;
                };
                if (shouldAudit == true && (containsChild(i) == false || containsChild(node.Right) == false))
                {
                    return false;
                }
                slabs[index] = {foundation::math::Min(slabs[i].Minimum, slabs[node.Right].Minimum),
                                foundation::math::Max(slabs[i].Maximum, slabs[node.Right].Maximum)};
                continue;
            }
            if (shouldAudit == true)
            {
                ends[index] = i;
            }
            if (node.First > mesh.GetTriangleCount() || node.Count > mesh.GetTriangleCount() - node.First)
            {
                return false;
            }
            benchmark::Slab slab{2.0 * MAX_COORDINATE_METERS, -2.0 * MAX_COORDINATE_METERS};
            for (uint32 j = node.First; j < node.First + node.Count; ++j)
            {
                const TriangleMesh::Triangle& triangle = mesh.mTriangles[j];
                const uint32 id = triangle.SourceIndex;
                if (shouldAudit == true)
                {
                    if (id >= seen.GetSize() || seen[id] != 0)
                    {
                        return false;
                    }
                    seen[id] = 1;
                    ++owned;
                }
                const auto include = [&](foundation::math::Vector3 pointMesh, uint32 corner) {
                    const float64 projection = static_cast<float64>(pointMesh.Y) - pointMesh.X;
                    slab.Minimum = foundation::math::Min(slab.Minimum, projection);
                    slab.Maximum = foundation::math::Max(slab.Maximum, projection);
                    return shouldAudit == false ||
                           (contains(pointMesh) == true &&
                            pointMesh == source.PositionsMesh[source.Indices[id * TRIANGLE_FEATURE_COUNT + corner]]);
                };
                if (include(triangle.FirstMesh, 0) == false || include(triangle.SecondMesh, 1) == false ||
                    include(triangle.ThirdMesh, 2) == false)
                {
                    return false;
                }
            }
            slabs[index] = slab;
        }
        return shouldAudit == false || (owned == mesh.GetTriangleCount() && ends[0] == mesh.GetNodeCount());
    }
};
} // namespace ludus::physics::collision
#endif

namespace ludus::workload
{
namespace
{
using collision::Status;
using collision::TriangleMesh;
using collision::TriangleMeshSource;
#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
constexpr usize QUAD_INDICES = 6;
#endif
enum class Variant
{
    Original,
    Slab,
    Guide,
    Area
};

enum class Path : uint32
{
    Clearance,
    Contact,
    Touch,
    Opening,
    Appendage,
    Count
};

struct Query final
{
    collision::ConvexCastInput Cast{};
    collision::RaycastInput Ray{};
    bool ShouldHit = false;
    bool IsTouch = false;
};

Query MakeQuery(Course course, usize index) noexcept
{
    const float64 slope = IsAngled(course) == true ? 1.0 : 0.0;
    constexpr float64 RADIUS_METERS = 0.25;
    constexpr float64 PARALLEL_DROP_METERS = 0.000001;
    constexpr usize STRIDE = 37;
    constexpr usize LANES = 97;
    const Path kind = static_cast<Path>(index % static_cast<usize>(Path::Count));
    const float64 gap =
        kind == Path::Touch ? RADIUS_METERS * math::Sqrt(1 + slope * slope) : (slope == 0 ? 0.265625 : 0.375);
    const float64 z = kind == Path::Opening ? 0.0 : 0.5 + static_cast<float64>((index * STRIDE) % LANES) / 32;
    const float64 x = kind == Path::Appendage ? 17.0 : -6.0;
    const Vector3d startMesh{x, x * slope + gap, kind == Path::Appendage ? 1.0625 : z};
    const Vector3d travelMesh =
        kind >= Path::Opening ? Vector3d{0, -1, 0}
                              : Vector3d{12, 12 * slope - (kind == Path::Clearance ? PARALLEL_DROP_METERS : 0.0625), 0};
    return
    {
        .Cast =
        {
            .Shape = collision::MakeSphereShape(RADIUS_METERS),
            .PositionMesh = startMesh,
            .TranslationMesh = travelMesh,
        },
        .Ray =
        {
            .OriginMesh = startMesh,
            .DirectionMesh =
                kind == Path::Clearance ? travelMesh * (1 / math::Length(travelMesh)) : Vector3d{0, -1, 0},
            .MaxDistanceMeters = 16,
        },
        .ShouldHit = kind != Path::Clearance && kind != Path::Opening,
        .IsTouch = kind == Path::Touch,
    };
}

bool HasParity(const TriangleMesh& mesh, Query query, usize index) noexcept
{
    collision::ConvexCastResult cast;
    collision::RaycastResult ray;
    const Status castStatus = mesh.CastConvexClosest(query.Cast, cast);
    const Status rayStatus = mesh.RaycastClosest(query.Ray, ray);
    query.Cast.Traversal = collision::QueryTraversal::AllTriangles;
    query.Ray.Traversal = collision::QueryTraversal::AllTriangles;
    collision::ConvexCastResult allCast;
    collision::RaycastResult allRay;
    if (mesh.CastConvexClosest(query.Cast, allCast) != castStatus ||
        mesh.RaycastClosest(query.Ray, allRay) != rayStatus || castStatus != Status::Success ||
        rayStatus != Status::Success || cast.HasHit != query.ShouldHit || ray.HasHit != query.ShouldHit ||
        cast.HasHit != allCast.HasHit || cast.HasStartedOverlapping != allCast.HasStartedOverlapping ||
        cast.TriangleIndex != allCast.TriangleIndex || cast.Fraction != allCast.Fraction ||
        cast.HasWitness != allCast.HasWitness || cast.HasNormal != allCast.HasNormal ||
        cast.DistanceMeters != allCast.DistanceMeters || cast.NormalMesh != allCast.NormalMesh ||
        cast.WitnessPositionMesh != allCast.WitnessPositionMesh || ray.HasHit != allRay.HasHit ||
        ray.NormalMesh != allRay.NormalMesh || ray.IsFrontFace != allRay.IsFrontFace ||
        ray.TriangleIndex != allRay.TriangleIndex || ray.DistanceMeters != allRay.DistanceMeters ||
        (query.IsTouch == true && (cast.Fraction != 0 || cast.HasStartedOverlapping == true)))
    {
        std::cout << "P5 mismatch index=" << index << " cast=" << static_cast<uint32>(castStatus) << '/' << cast.HasHit
                  << '/' << cast.Fraction << " oracle=" << allCast.HasHit << '/' << allCast.Fraction
                  << " ray=" << ray.HasHit << '/' << allRay.HasHit << '\n';
        return false;
    }
    return true;
}

#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
namespace probe = physics::benchmark;

void PrintVisits(const char* name, uint64 count) noexcept
{
    std::cout << ' ' << name << "_nodes_bounds_triangles=" << probe::Visits.Nodes / count << '/'
              << probe::Visits.Bounds / count << '/' << probe::Visits.Triangles / count;
    probe::Visits = {};
}
#endif

// Explore as Player passes these same borrowed views to WalkingController::Start.
bool CheckWalk(const TriangleMeshSource& source, Course course) noexcept
{
    using gameplay::traversal::WalkingController;
    const gameplay::traversal::StaticColliderInstance instance
    {
        .PositionsMesh = source.PositionsMesh,
        .TriangleIndices = source.Indices,
    };
    WalkingController walk;
    // The angled ceiling leaves less than standing clearance over the square footprint.
    const WalkingController::StartStatus status =
        walk.Start({&instance, 1}, {-1, IsAngled(course) == true ? 0.85 : 1.61, 2});
    if (IsAngled(course) == true)
    {
        std::cout << "P5 walk_obstructed=" << (status == WalkingController::StartStatus::SpawnObstructed) << "\n";
        return status == WalkingController::StartStatus::SpawnObstructed;
    }
    if (status != WalkingController::StartStatus::Ready)
    {
        return false;
    }
    gameplay::traversal::WalkingUpdate result;
    for (uint32 i = 0; i < SECOND_TICKS; ++i)
    {
        result = walk.Advance({ .VelocityWorld = {2, 0, 0} }, TICK);
    }
    std::cout << "P5 walk=" << result.IsGrounded << " x=" << result.EyeWorld.X << " y=" << result.FeetWorld.Y << "\n";
    return result.IsGrounded == true && math::Abs(result.EyeWorld.X - 1) < 0.001 &&
           math::Abs(result.FeetWorld.Y) <= 0.0021;
}

bool RunCourse(const TriangleMeshSource& source, Course course, Variant variant, const char* label) noexcept
{
    constexpr usize COOK_RUNS = 9;
    TriangleMesh mesh;
    StaticArray<uint64, COOK_RUNS> cooks{};
    usize retained = 0;
    usize scratch = 0;
#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
    // Reset borrowed views even when an oracle check aborts the course.
    struct ResetTrial final
    {
        ~ResetTrial()
        {
            probe::Trial = {};
            probe::Visits = {};
        }
    };
    Array<probe::Slab> slabs;
    Array<Vector3d> centers;
    const ResetTrial reset;
    if (slabs.TryResize(source.Indices.GetSize() / collision::TRIANGLE_FEATURE_COUNT) == false ||
        centers.TryResize(source.Indices.GetSize() / QUAD_INDICES) == false)
    {
        return false;
    }
#endif
    for (usize run = 0; run < COOK_RUNS; ++run)
    {
        mesh = {};
        const AllocationStatistics before = ReadMemory();
        const uint64 start = NowTicks();
#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
        if (variant == Variant::Guide)
        {
            for (usize i = 0; i < centers.GetSize(); ++i)
            {
                const Vector3 a = source.PositionsMesh[source.Indices[i * QUAD_INDICES]];
                const Vector3 b = source.PositionsMesh[source.Indices[i * QUAD_INDICES + 2]];
                centers[i] = {0.5 * (a.X + b.X), 0.5 * (a.Y + b.Y), 0.5 * (a.Z + b.Z)};
            }
            probe::Trial.QuadCentersMesh = {centers.GetData(), centers.GetSize()};
        }
        probe::Trial.ShouldScoreArea = variant == Variant::Area;
#endif
        if (TriangleMesh::TryCook(source, {}, mesh).Result != Status::Success)
        {
            return false;
        }
#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
        if (variant == Variant::Slab)
        {
            if (collision::TriangleMeshWorkload::Inspect(mesh, source, {slabs.GetData(), mesh.GetNodeCount()}, false) ==
                false)
            {
                return false;
            }
            probe::Trial.Slabs = {slabs.GetData(), mesh.GetNodeCount()};
        }
#endif
        cooks[run] = NowTicks() - start;
        const AllocationStatistics after = ReadMemory();
        retained = after.LiveRequestedBytes - before.LiveRequestedBytes;
        scratch = static_cast<usize>(after.FreedBytes - before.FreedBytes);
    }
    foundation::Sort(cooks.GetData(), COOK_RUNS, [](uint64 a, uint64 b) { return a < b; });
    std::cout << "P5 mesh=" << label << " cook_ns=" << cooks[COOK_RUNS / 2] << " triangles=" << mesh.GetTriangleCount()
              << " nodes=" << mesh.GetNodeCount() << " retained=" << retained;
#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
    if (collision::TriangleMeshWorkload::Inspect(mesh, source, {slabs.GetData(), mesh.GetNodeCount()}, true) == false ||
        ((variant == Variant::Area || variant == Variant::Guide) && probe::Trial.PartitionCount == 0))
    {
        return false;
    }
    std::cout << " node_bytes=" << collision::TriangleMeshWorkload::GetNodeBytes(mesh)
              << " slab_bytes=" << probe::Trial.Slabs.GetSize() * sizeof(probe::Slab);
    scratch = math::Max(scratch, probe::Trial.StackBytes) + probe::Trial.QuadCentersMesh.GetSize() * sizeof(Vector3d);
#endif
    std::cout << " scratch=" << scratch;
    const AllocationStatistics before = ReadMemory();
    // An initial overlap rejected by policy must preserve caller output in both traversals.
    collision::ConvexCastInput overlap = MakeQuery(course, 0).Cast;
    overlap.PositionMesh.Y = IsAngled(course) == true ? overlap.PositionMesh.X : 0;
    overlap.OverlapPolicy = collision::InitialOverlapPolicy::Reject;
    collision::ConvexCastResult unchanged{ .HasHit = true, .Fraction = 0.5 };
    if (mesh.CastConvexClosest(overlap, unchanged) != Status::InitialOverlap || unchanged.HasHit == false ||
        unchanged.Fraction != 0.5)
    {
        return false;
    }
    overlap.Traversal = collision::QueryTraversal::AllTriangles;
    if (mesh.CastConvexClosest(overlap, unchanged) != Status::InitialOverlap || unchanged.HasHit == false ||
        unchanged.Fraction != 0.5)
    {
        return false;
    }
    for (usize i = 0; i < SAMPLES; ++i)
    {
        if (HasParity(mesh, MakeQuery(course, i), i) == false)
        {
            return false;
        }
    }
#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
    probe::Visits = {};
#endif
    Distribution castTime;
    Distribution rayTime;
    for (usize i = 0; i < SAMPLES; ++i)
    {
        const Query query = MakeQuery(course, i);
        const uint64 start = NowTicks();
        collision::ConvexCastResult result;
        if (mesh.CastConvexClosest(query.Cast, result) != Status::Success || result.HasHit != query.ShouldHit)
        {
            return false;
        }
        castTime.Nanoseconds[i] = NowTicks() - start;
    }
    castTime.Print("cast");
#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
    if (probe::Visits.Nodes == 0)
    {
        return false;
    }
    PrintVisits("cast", SAMPLES);
#endif
    for (usize i = 0; i < SAMPLES; ++i)
    {
        const Query query = MakeQuery(course, i);
        const uint64 start = NowTicks();
        collision::RaycastResult result;
        if (mesh.RaycastClosest(query.Ray, result) != Status::Success || result.HasHit != query.ShouldHit)
        {
            return false;
        }
        rayTime.Nanoseconds[i] = NowTicks() - start;
    }
    rayTime.Print("ray");
#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
    PrintVisits("ray", SAMPLES);
    probe::Visits.ShouldTimeTriangles = true;
    const uint64 started = NowTicks();
    for (usize i = 0; i < SAMPLES; ++i)
    {
        collision::ConvexCastResult result;
        if (mesh.CastConvexClosest(MakeQuery(course, i).Cast, result) != Status::Success)
        {
            return false;
        }
    }
    std::cout << " instrumented_narrow_total_ns=" << probe::Visits.Narrow << '/' << NowTicks() - started;
    probe::Visits = {};
    probe::Trial = {};
#endif
    std::cout << '\n';
    if (HasNoGrowth(before) == false)
    {
        return false;
    }
    if (variant == Variant::Slab || variant == Variant::Guide)
    {
        return true;
    }
#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
    probe::Trial.ShouldScoreArea = variant == Variant::Area;
#endif
    const bool canWalk = CheckWalk(source, course);
#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
    probe::Trial = {};
#endif
    return canWalk;
}
} // namespace

bool CheckMeshes() noexcept
{
    const auto check = [](Course course, const char* name) {
        Geometry geometry;
        if (geometry.Build(course) == false)
        {
            return false;
        }
        const TriangleMeshSource source = geometry.GetSource();
        std::cout << "P5 course=" << name << '\n';
        if (RunCourse(source, course, Variant::Original, "original") == false)
        {
            return false;
        }
#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
        if (RunCourse(source, course, Variant::Slab, "slab") == false ||
            RunCourse(source, course, Variant::Guide, "guide") == false ||
            RunCourse(source, course, Variant::Area, "area") == false)
        {
            return false;
        }
#endif
        return true;
    };
    return check(Course::Sparse, "sparse") == true && check(Course::Dense, "dense") == true &&
           check(Course::Corridor, "corridor") == true && check(Course::Grouped, "grouped") == true &&
           check(Course::Broad, "broad") == true;
}
} // namespace ludus::workload
