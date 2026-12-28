#include "character_motion.h"
#include "character_script.h"
#include "mesh_simplifier.h"

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdio>
#include <limits>

// Skinned level error away from the bind pose (#1181): the shipped distant level and two offline simplifications at its
// triangle budget, one judged in the bind pose only and one in several bent poses. Record and decision:
// docs/architecture/skeletal-animation.md, "Distant level deformation".
namespace
{
using namespace ludus::character_demo;
using namespace ludus::character_demo::testing;
using ludus::animation::AnimationStatus;
using ludus::content::procedural::HumanSkinLevel;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::StaticArray;
using ludus::foundation::uint8;
namespace math = ludus::foundation::math;
using Palette = Array<math::Affine3>;

constexpr usize CORNERS = 3;
constexpr uint64 LEFT_SHOULDER_ID = 6;
constexpr uint64 LEFT_ELBOW_ID = 7;
constexpr uint64 LEFT_WRIST_ID = 8;
constexpr uint64 RIGHT_SHOULDER_ID = 10;
constexpr uint64 RIGHT_ELBOW_ID = 11;
constexpr uint64 LEFT_HIP_ID = 14;
constexpr uint64 LEFT_KNEE_ID = 15;
constexpr uint64 RIGHT_HIP_ID = 18;
constexpr uint64 RIGHT_KNEE_ID = 19;
constexpr math::Vector3 BEND{1, 0, 0};
constexpr math::Vector3 TWIST{0, 1, 0};

struct JointTurn final
{
    uint64 JointId = 0;
    math::Vector3 Axis;
    float32 Radians = 0;
};
struct Candidate final
{
    const char* Name = "";
    /// Vertices the triangles index, skinned with this level's influences.
    const HumanSkinLevel* SourceOrNull = nullptr;
    usize SourceLevel = 0;
    Array<uint32> Indices;
};
struct Deviation final
{
    float32 Largest = 0;    ///< Metres, over both directions.
    float32 Mean = 0;       ///< Metres, the larger of both directions' means.
    float32 Silhouette = 0; ///< Largest mean outline displacement over the views, in metres.
};

PosedPositions Skin(const HumanSkinLevel& level, BorrowedView<const math::Affine3> palette)
{
    PosedPositions positions;
    REQUIRE(positions.TryResize(level.Positions.GetSize()) == true);
    for (usize i = 0; i < positions.GetSize(); ++i)
    {
        math::Vector3 sum{};
        for (usize k = 0; k < level.Vertices[i].Palette.GetSize(); ++k)
        {
            sum = sum + math::TransformPoint(palette[level.Vertices[i].Palette[k]], level.Positions[i]) *
                            level.Vertices[i].Weights[k];
        }
        positions[i] = sum;
    }
    return positions;
}
StaticArray<Palette, 2> MakePalettes(const ludus::content::procedural::HumanRig& rig,
                                     BorrowedView<const JointTurn> turns)
{
    ludus::animation::LocalPose local;
    ludus::animation::ComponentPose component;
    REQUIRE(ludus::animation::TryPrepareLocalPose(rig.Skeleton, local) == AnimationStatus::Success);
    REQUIRE(ludus::animation::TryPrepareComponentPose(rig.Skeleton, component) == AnimationStatus::Success);
    for (const JointTurn& turn : turns)
    {
        uint32 joint = 0;
        REQUIRE(rig.Skeleton.TryFindJointIndex(turn.JointId, joint) == AnimationStatus::Success);
        math::TransformTRS transform = local.GetJoints()[joint];
        math::Quaternion rotation;
        REQUIRE(math::TryFromAxisAngle(turn.Axis, turn.Radians, rotation) == math::MathStatus::Success);
        REQUIRE(math::TryNormalize(transform.Rotation * rotation, transform.Rotation) == math::MathStatus::Success);
        REQUIRE(local.TrySetJoint(joint, transform) == AnimationStatus::Success);
    }
    REQUIRE(ludus::animation::TryEvaluateComponentPose(rig.Skeleton, local, component) == AnimationStatus::Success);
    StaticArray<Palette, 2> palettes;
    for (usize level = 0; level < palettes.GetSize(); ++level)
    {
        const ludus::animation::SkinBinding& binding = rig.Levels[level].Binding;
        REQUIRE(palettes[level].TryResize(binding.GetPaletteSize()) == true);
        REQUIRE(ludus::animation::TryComputeSkinningPalette(binding,
                                                            component,
                                                            {palettes[level].GetData(), palettes[level].GetSize()}) ==
                AnimationStatus::Success);
    }
    return palettes;
}
float32 GetDistanceSquared(math::Vector3 point, math::Vector3 a, math::Vector3 b, math::Vector3 c)
{
    // Closest point by Voronoi region, after Ericson, "Real-Time Collision Detection", 2005, section 5.1.5.
    const math::Vector3 ab = b - a;
    const math::Vector3 ac = c - a;
    const float32 d1 = math::Dot(ab, point - a);
    const float32 d2 = math::Dot(ac, point - a);
    const float32 d3 = math::Dot(ab, point - b);
    const float32 d4 = math::Dot(ac, point - b);
    const float32 d5 = math::Dot(ab, point - c);
    const float32 d6 = math::Dot(ac, point - c);
    const float32 va = d3 * d6 - d5 * d4;
    const float32 vb = d5 * d2 - d1 * d6;
    const float32 vc = d1 * d4 - d3 * d2;
    math::Vector3 closest;
    if (d1 <= 0 && d2 <= 0)
    {
        closest = a;
    }
    else if (d3 >= 0 && d4 <= d3)
    {
        closest = b;
    }
    else if (d6 >= 0 && d5 <= d6)
    {
        closest = c;
    }
    else if (vc <= 0 && d1 >= 0 && d3 <= 0)
    {
        closest = a + ab * (d1 / (d1 - d3));
    }
    else if (vb <= 0 && d2 >= 0 && d6 <= 0)
    {
        closest = a + ac * (d2 / (d2 - d6));
    }
    else if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0)
    {
        closest = b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
    }
    else
    {
        const float32 scale = 1 / (va + vb + vc);
        closest = a + ab * (vb * scale) + ac * (vc * scale);
    }
    return math::Dot(point - closest, point - closest);
}
/// One-sided distance from samples on one surface to the other: largest and mean.
void MeasureSurface(const PosedPositions& from,
                    BorrowedView<const uint32> fromIndices,
                    const PosedPositions& into,
                    BorrowedView<const uint32> intoIndices,
                    float32& inoutLargest,
                    float32& inoutMean)
{
    // Corners, edge midpoints and the centroid of every triangle.
    constexpr StaticArray<math::Vector3, 7> SAMPLES{{{1, 0, 0},
                                                     {0, 1, 0},
                                                     {0, 0, 1},
                                                     {0.5F, 0.5F, 0},
                                                     {0, 0.5F, 0.5F},
                                                     {0.5F, 0, 0.5F},
                                                     {1.0F / 3, 1.0F / 3, 1.0F / 3}}};
    float64 sum = 0;
    usize count = 0;
    for (usize i = 0; i < fromIndices.GetSize(); i += CORNERS)
    {
        for (const math::Vector3& weights : SAMPLES)
        {
            const math::Vector3 point = from[fromIndices[i]] * weights.X + from[fromIndices[i + 1]] * weights.Y +
                                        from[fromIndices[i + 2]] * weights.Z;
            float32 nearest = std::numeric_limits<float32>::max();
            for (usize j = 0; j < intoIndices.GetSize(); j += CORNERS)
            {
                nearest = math::Min(nearest,
                                    GetDistanceSquared(point,
                                                       into[intoIndices[j]],
                                                       into[intoIndices[j + 1]],
                                                       into[intoIndices[j + 2]]));
            }
            const float32 distance = math::Sqrt(nearest);
            inoutLargest = math::Max(inoutLargest, distance);
            sum += static_cast<float64>(distance);
            ++count;
        }
    }
    inoutMean = math::Max(inoutMean, static_cast<float32>(sum / static_cast<float64>(count)));
}
constexpr usize GRID = 640;
constexpr float32 CELL_METRES = 0.004F;
Array<uint8> Rasterize(const PosedPositions& positions, BorrowedView<const uint32> indices, float32 yaw)
{
    Array<uint8> covered;
    REQUIRE(covered.TryResize(GRID * GRID) == true);
    const math::Vector3 right{std::cos(yaw), 0, -std::sin(yaw)};
    const auto project = [&](uint32 vertex) {
        return math::Vector2{math::Dot(positions[vertex], right) / CELL_METRES + GRID * 0.5F,
                             (positions[vertex].Y + 0.2F) / CELL_METRES};
    };
    for (usize i = 0; i < indices.GetSize(); i += CORNERS)
    {
        const math::Vector2 a = project(indices[i]);
        const math::Vector2 b = project(indices[i + 1]);
        const math::Vector2 c = project(indices[i + 2]);
        const float32 area = math::Cross(b - a, c - a);
        const usize left = static_cast<usize>(math::Max(math::Min(a.X, math::Min(b.X, c.X)), 0.0F));
        const usize low = static_cast<usize>(math::Max(math::Min(a.Y, math::Min(b.Y, c.Y)), 0.0F));
        const float32 high = math::Max(a.Y, math::Max(b.Y, c.Y));
        const float32 far = math::Max(a.X, math::Max(b.X, c.X));
        for (usize y = low; y < GRID && static_cast<float32>(y) <= high; ++y)
        {
            for (usize x = left; x < GRID && static_cast<float32>(x) <= far; ++x)
            {
                const math::Vector2 p{static_cast<float32>(x) + 0.5F, static_cast<float32>(y) + 0.5F};
                const bool isInside = math::Cross(b - a, p - a) * area >= 0 && math::Cross(c - b, p - b) * area >= 0 &&
                                      math::Cross(a - c, p - c) * area >= 0 && area != 0;
                covered[y * GRID + x] = isInside == true ? uint8{1} : covered[y * GRID + x];
            }
        }
    }
    return covered;
}
/// Changed area over outline length: the mean displacement of the outline, in metres.
float32 MeasureSilhouette(const Array<uint8>& reference, const Array<uint8>& other)
{
    usize changed = 0;
    usize outline = 0;
    for (usize i = GRID; i < reference.GetSize(); ++i)
    {
        changed += reference[i] != other[i] ? 1 : 0;
        outline += reference[i] != reference[i - 1] || reference[i] != reference[i - GRID] ? 1 : 0;
    }
    REQUIRE(outline > 0);
    return static_cast<float32>(changed) / static_cast<float32>(outline) * CELL_METRES;
}
Deviation Measure(const ludus::content::procedural::HumanRig& rig,
                  const Candidate& candidate,
                  const StaticArray<BorrowedView<const math::Affine3>, 2>& palettes)
{
    const HumanSkinLevel& full = rig.Levels[0];
    const PosedPositions reference = Skin(full, palettes[0]);
    const PosedPositions posed = Skin(*candidate.SourceOrNull, palettes[candidate.SourceLevel]);
    const BorrowedView<const uint32> referenceIndices{full.Indices.GetData(), full.Indices.GetSize()};
    const BorrowedView<const uint32> indices{candidate.Indices.GetData(), candidate.Indices.GetSize()};
    Deviation deviation;
    MeasureSurface(reference, referenceIndices, posed, indices, deviation.Largest, deviation.Mean);
    MeasureSurface(posed, indices, reference, referenceIndices, deviation.Largest, deviation.Mean);
    constexpr StaticArray<float32, 3> YAWS{{0, 0.7853982F, 1.5707963F}};
    for (const float32 yaw : YAWS)
    {
        deviation.Silhouette =
            math::Max(deviation.Silhouette,
                      MeasureSilhouette(Rasterize(reference, referenceIndices, yaw), Rasterize(posed, indices, yaw)));
    }
    return deviation;
}
StaticArray<BorrowedView<const math::Affine3>, 2> Borrow(const StaticArray<Palette, 2>& palettes)
{
    return {{{palettes[0].GetData(), palettes[0].GetSize()}, {palettes[1].GetData(), palettes[1].GetSize()}}};
}
} // namespace

TEST_CASE("The distant level's deformation error against same-budget simplifications", "[character-demo][lod]")
{
    CharacterAssets assets;
    REQUIRE(TryLoadCharacter(LUDUS_CHARACTER_ASSETS, "builds/neutral.json", assets) == true);
    CharacterMotion motion;
    REQUIRE(motion.TryPrepare(ludus::foundation::Move(assets)) == true);
    const ludus::content::procedural::HumanRig& rig = motion.GetRig();
    const HumanSkinLevel& full = rig.Levels[0];
    const usize budget = rig.Levels[1].Indices.GetSize() / CORNERS;

    // Training poses for the pose-aware candidate. None of the measured poses below is among them.
    const StaticArray<StaticArray<JointTurn, 4>, 4> training{{
        {{{LEFT_ELBOW_ID, BEND, 1.6F},
          {RIGHT_ELBOW_ID, BEND, 1.6F},
          {LEFT_KNEE_ID, BEND, -1.6F},
          {RIGHT_KNEE_ID, BEND, -1.6F}}},
        {{{LEFT_HIP_ID, BEND, 1.0F},
          {RIGHT_HIP_ID, BEND, -0.5F},
          {LEFT_SHOULDER_ID, BEND, 0.8F},
          {RIGHT_SHOULDER_ID, BEND, -0.6F}}},
        {{{LEFT_HIP_ID, BEND, -0.5F},
          {RIGHT_HIP_ID, BEND, 1.0F},
          {LEFT_SHOULDER_ID, BEND, -0.6F},
          {RIGHT_SHOULDER_ID, BEND, 0.8F}}},
        {{{LEFT_ELBOW_ID, BEND, 0.8F},
          {RIGHT_ELBOW_ID, BEND, 0.8F},
          {LEFT_KNEE_ID, BEND, -0.8F},
          {RIGHT_KNEE_ID, BEND, -0.8F}}},
    }};
    Array<PosedPositions> trainingPositions;
    REQUIRE(trainingPositions.TryAdd(Skin(full, Borrow(MakePalettes(rig, {}))[0])) == true);
    for (const StaticArray<JointTurn, 4>& turns : training)
    {
        const StaticArray<Palette, 2> palettes = MakePalettes(rig, {turns.GetData(), turns.GetSize()});
        REQUIRE(trainingPositions.TryAdd(Skin(full, Borrow(palettes)[0])) == true);
    }
    StaticArray<Candidate, 3> candidates{{
        { .Name = "shipped rings", .SourceOrNull = &rig.Levels[1], .SourceLevel = 1, .Indices = {} },
        { .Name = "bind quadrics", .SourceOrNull = &full, .Indices = {} },
        { .Name = "pose quadrics", .SourceOrNull = &full, .Indices = {} },
    }};
    for (const uint32 index : rig.Levels[1].Indices)
    {
        REQUIRE(candidates[0].Indices.TryAdd(index) == true);
    }
    const BorrowedView<const uint32> fullIndices{full.Indices.GetData(), full.Indices.GetSize()};
    REQUIRE(TrySimplify({trainingPositions.GetData(), 1}, fullIndices, budget, candidates[1].Indices) == true);
    REQUIRE(TrySimplify({trainingPositions.GetData(), trainingPositions.GetSize()},
                        fullIndices,
                        budget,
                        candidates[2].Indices) == true);
    for (const Candidate& candidate : candidates)
    {
        CHECK(candidate.Indices.GetSize() / CORNERS <= budget);
        CHECK(candidate.Indices.GetSize() / CORNERS + 2 > budget);
    }

    struct Row final
    {
        const char* Name = "";
        StaticArray<Deviation, 3> Results{};
    };
    Array<Row> rows;
    const auto measure = [&](const char* name, const StaticArray<BorrowedView<const math::Affine3>, 2>& palettes) {
        Row row{ .Name = name };
        for (usize i = 0; i < candidates.GetSize(); ++i)
        {
            row.Results[i] = Measure(rig, candidates[i], palettes);
        }
        REQUIRE(rows.TryAdd(row) == true);
    };
    const StaticArray<JointTurn, 1> bentElbow{{{LEFT_ELBOW_ID, BEND, 2.3F}}};
    const StaticArray<JointTurn, 1> bentKnee{{{LEFT_KNEE_ID, BEND, -2.2F}}};
    const StaticArray<JointTurn, 2> twist{{{LEFT_SHOULDER_ID, TWIST, 0.9F}, {LEFT_WRIST_ID, TWIST, 1.2F}}};
    measure("bind", Borrow(MakePalettes(rig, {})));
    measure("elbow bent 132 degrees", Borrow(MakePalettes(rig, {bentElbow.GetData(), bentElbow.GetSize()})));
    measure("knee bent 126 degrees", Borrow(MakePalettes(rig, {bentKnee.GetData(), bentKnee.GetSize()})));
    measure("held-out arm twist", Borrow(MakePalettes(rig, {twist.GetData(), twist.GetSize()})));
    struct ScriptTick final
    {
        uint64 Tick = 0;
        const char* Name = "";
    };
    constexpr StaticArray<ScriptTick, 4> TICKS{{{150, "walk"}, {300, "run"}, {610, "walk and aim"}, {700, "aim"}}};
    for (const ScriptTick& moment : TICKS)
    {
        while (motion.GetReport().Tick < moment.Tick)
        {
            REQUIRE(motion.TryTick(GetScriptedInput(motion.GetReport().Tick)) == true);
        }
        measure(moment.Name, {{motion.GetPalette(0), motion.GetPalette(1)}});
    }
    constexpr float32 MILLIMETRES = 1000;
    std::printf("%-24s %-14s %10s %10s %12s\n", "pose", "candidate", "largest", "mean", "outline (mm)");
    for (const Row& row : rows)
    {
        for (usize i = 0; i < candidates.GetSize(); ++i)
        {
            const Deviation& result = row.Results[i];
            std::printf("%-24s %-14s %10.2f %10.2f %12.2f\n",
                        row.Name,
                        candidates[i].Name,
                        static_cast<float64>(result.Largest * MILLIMETRES),
                        static_cast<float64>(result.Mean * MILLIMETRES),
                        static_cast<float64>(result.Silhouette * MILLIMETRES));
        }
    }
    // The shipped level stays inside the rig's declared limit in every measured pose, which is what the switch size
    // uses. Bind-pose quadrics lose that limit once a limb bends, and adding bent poses recovers it.
    float32 worstShipped = 0;
    float32 worstBind = 0;
    float32 worstPosed = 0;
    for (const Row& row : rows)
    {
        worstShipped = math::Max(worstShipped, row.Results[0].Largest);
        worstBind = math::Max(worstBind, row.Results[1].Largest);
        worstPosed = math::Max(worstPosed, row.Results[2].Largest);
    }
    const float32 limit = static_cast<float32>(rig.Tolerances.LevelDistance);
    CHECK(worstShipped < limit);
    CHECK(worstBind > limit);
    CHECK(worstPosed < worstShipped);
}

TEST_CASE("Both mesh levels move alike on every tick, so either switch keeps motion vectors", "[character-demo][lod]")
{
    CharacterAssets assets;
    REQUIRE(TryLoadCharacter(LUDUS_CHARACTER_ASSETS, "builds/neutral.json", assets) == true);
    CharacterMotion motion;
    REQUIRE(motion.TryPrepare(ludus::foundation::Move(assets)) == true);
    const HumanSkinLevel& full = motion.GetRig().Levels[0];
    const HumanSkinLevel& distant = motion.GetRig().Levels[1];
    for (const HumanSkinLevel* levelOrNull : {&full, &distant})
    {
        for (const ludus::content::procedural::HumanSkinVertex& vertex : levelOrNull->Vertices)
        {
            float32 sum = 0;
            for (const float32 weight : vertex.Weights)
            {
                sum += weight;
            }
            REQUIRE(math::Abs(sum - 1) < ludus::foundation::float32{1e-5F});
        }
    }
    PosedPositions previousFull = Skin(full, motion.GetPalette(0));
    PosedPositions previousDistant = Skin(distant, motion.GetPalette(1));
    float32 worst = 0;
    constexpr uint64 TICKS = 700;
    for (uint64 tick = 0; tick < TICKS; ++tick)
    {
        REQUIRE(motion.TryTick(GetScriptedInput(tick)) == true);
        PosedPositions nextFull = Skin(full, motion.GetPalette(0));
        PosedPositions nextDistant = Skin(distant, motion.GetPalette(1));
        for (usize i = 0; i < nextDistant.GetSize(); ++i)
        {
            const uint32 source = distant.SourceVertices[i];
            const math::Vector3 fullMotion = nextFull[source] - previousFull[source];
            worst = math::Max(worst, math::Length(nextDistant[i] - previousDistant[i] - fullMotion));
        }
        previousFull = ludus::foundation::Move(nextFull);
        previousDistant = ludus::foundation::Move(nextDistant);
    }
    constexpr float32 MOTION_METRES = 1e-5F;
    CHECK(worst < MOTION_METRES);
}
