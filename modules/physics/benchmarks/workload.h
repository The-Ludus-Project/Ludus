#pragma once

// Private instrumentation for a single owner replay. Never installed or compiled into default SDK builds.
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>

namespace ludus::physics::benchmark
{
using foundation::float64;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;
using foundation::time::NowTicks;

struct Stages final
{
    uint64 Detection = 0;
    uint64 Simulation = 0;
    uint64 Publication = 0;
    uint64 SphereClosest = 0;
    uint64 SphereCalls = 0;
};

struct Traversal final
{
    uint64 Nodes = 0;
    uint64 Bounds = 0;
    uint64 Triangles = 0;
    uint64 Narrow = 0;
    bool ShouldTimeTriangles = false;
};

struct Slab final
{
    float64 Minimum = 0;
    float64 Maximum = 0;
};

struct Experiment final
{
    foundation::BorrowedView<const foundation::math::Vector3d> QuadCentersMesh{};
    foundation::BorrowedView<const Slab> Slabs{};
    bool ShouldScoreArea = false;
    usize PartitionCount = 0;
    usize StackBytes = 0;
};

inline thread_local Experiment Trial;
inline thread_local Stages Times;
inline thread_local Traversal Visits;
} // namespace ludus::physics::benchmark
