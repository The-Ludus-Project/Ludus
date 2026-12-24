#pragma once

// Fixture and independent kinematics shared by the H5 rig and motion suites. The oracle composes poses and skins in
// float64 from the joint records and clip samples; it reads no inverse bind, palette or component pose.

#include "human_test_support.h"

#include <ludus/content/content.h>
#include <ludus/content/procedural/character/human_motion.h>
#include <ludus/content/procedural/character/human_rig.h>
#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <string_view>

#include <catch2/catch_test_macros.hpp>

namespace ludus::content::procedural::human_test
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::float32;
using foundation::float64;
using foundation::math::Quaternion;
using foundation::math::TransformTRS;
using foundation::math::Vector3;
using foundation::math::Vector3d;

inline constexpr GenerationCacheLimits RIG_CACHE_LIMITS{32, usize{1} << 21U};
/// Surface, body definition, weights, skeleton, binding and rig definition.
inline constexpr usize RIG_STAGES = 6;
inline constexpr usize WEIGHT_RECORD = 2;
inline constexpr usize FULL_LEVEL = 0;
inline constexpr usize DISTANT_LEVEL = 1;
/// The skin digest recorded in `rig.json`.
inline constexpr std::string_view SKIN_SHA = "990af78bc8c5255b000380202add6f60651ac841d080e4a90a53483e80528ed3";

inline Vector3d Widen(Vector3 value)
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

/// A rigid transform in float64, written out rather than shared with the engine's pose code.
struct Rigid final
{
    Vector3d X{1, 0, 0};
    Vector3d Y{0, 1, 0};
    Vector3d Z{0, 0, 1};
    Vector3d Origin;
};

inline Vector3d TurnVector(const Rigid& frame, Vector3d value)
{
    return (frame.X * value.X) + (frame.Y * value.Y) + (frame.Z * value.Z);
}

inline Vector3d MovePoint(const Rigid& frame, Vector3d value)
{
    return TurnVector(frame, value) + frame.Origin;
}

inline Rigid MakeRigid(const TransformTRS& local)
{
    float64 x = static_cast<float64>(local.Rotation.X);
    float64 y = static_cast<float64>(local.Rotation.Y);
    float64 z = static_cast<float64>(local.Rotation.Z);
    float64 w = static_cast<float64>(local.Rotation.W);
    const float64 scale = 1 / foundation::math::Sqrt((x * x) + (y * y) + (z * z) + (w * w));
    x *= scale;
    y *= scale;
    z *= scale;
    w *= scale;
    return
    {
        .X = {1 - (2 * ((y * y) + (z * z))), 2 * ((x * y) + (w * z)), 2 * ((x * z) - (w * y))},
        .Y = {2 * ((x * y) - (w * z)), 1 - (2 * ((x * x) + (z * z))), 2 * ((y * z) + (w * x))},
        .Z = {2 * ((x * z) + (w * y)), 2 * ((y * z) - (w * x)), 1 - (2 * ((x * x) + (y * y)))},
        .Origin = Widen(local.Translation),
    };
}

/// Undo a rigid transform on a point.
inline Vector3d MoveBack(const Rigid& frame, Vector3d value)
{
    const Vector3d offset = value - frame.Origin;
    return {Dot(frame.X, offset), Dot(frame.Y, offset), Dot(frame.Z, offset)};
}

/// Compose parent-local transforms down the hierarchy.
inline Array<Rigid> ComposePose(const animation::Skeleton& skeleton, const Array<TransformTRS>& locals)
{
    const BorrowedView<const animation::SkeletonJointRecord> joints = skeleton.GetJoints();
    Array<Rigid> pose;
    for (usize j = 0; j < joints.GetSize(); ++j)
    {
        const Rigid local = MakeRigid(locals[j]);
        if (joints[j].ParentIndex == animation::NO_PARENT_JOINT)
        {
            pose.Add(local);
            continue;
        }
        const Rigid& parent = pose[joints[j].ParentIndex];
        pose.Add(
        {
            .X = TurnVector(parent, local.X),
            .Y = TurnVector(parent, local.Y),
            .Z = TurnVector(parent, local.Z),
            .Origin = MovePoint(parent, local.Origin),
        });
    }
    return pose;
}

inline Array<TransformTRS> ReadRest(const animation::Skeleton& skeleton)
{
    Array<TransformTRS> locals;
    for (const animation::SkeletonJointRecord& joint : skeleton.GetJoints())
    {
        locals.Add(joint.RestLocal);
    }
    return locals;
}

/// Skin one vertex: every influence moves the bind position from its joint's rest frame to its posed frame.
inline Vector3d
SkinVertex(const HumanSkinLevel& level, const Array<Rigid>& rest, usize vertex, const Array<Rigid>& pose)
{
    Vector3d sum;
    for (usize i = 0; i < MAX_HUMAN_INFLUENCES; ++i)
    {
        const uint32 joint = level.Binding.GetJointIndices()[level.Vertices[vertex].Palette[i]];
        const Vector3d local = MoveBack(rest[joint], Widen(level.Positions[vertex]));
        sum = sum + (MovePoint(pose[joint], local) * static_cast<float64>(level.Vertices[vertex].Weights[i]));
    }
    return sum;
}

inline uint32 FindJoint(const HumanRig& rig, std::string_view name)
{
    uint32 found = animation::NO_PARENT_JOINT;
    for (usize j = 0; j < rig.Joints.GetSize(); ++j)
    {
        if (rig.Joints[j].View() == name)
        {
            found = static_cast<uint32>(j);
        }
    }
    REQUIRE(found != animation::NO_PARENT_JOINT);
    return found;
}

inline bool AreEqual(BorrowedView<const uint8> left, BorrowedView<const uint8> right)
{
    bool isEqual = left.GetSize() == right.GetSize();
    for (usize i = 0; i < left.GetSize() && isEqual == true; ++i)
    {
        isEqual = left[i] == right[i];
    }
    return isEqual;
}

/// One coordinator with its accepted rig.
struct RigCook final
{
    MemoryGenerationCacheStore Store{RIG_CACHE_LIMITS};
    GenerationCoordinator Coordinator{Store};
    GenerationTrace Trace{RIG_STAGES};
    HumanRig Rig;
    HumanRigReport Report;
};

/// The neutral-human documents. Tests edit copies.
struct RigFixture
{
    Bytes Family;
    Bytes Mesh;
    Bytes Shape;
    Bytes Targets;
    Bytes Manifest;
    Bytes Skin;

    RigFixture()
    {
        REQUIRE(ReadFile(".", "family.json", MAX_HUMAN_MANIFEST_BYTES, Family) == Status::Ok);
        REQUIRE(ReadFile(".", "mesh.json", MAX_HUMAN_MESH_BYTES, Mesh) == Status::Ok);
        REQUIRE(ReadFile(".", "body.json", MAX_HUMAN_BODY_BYTES, Shape) == Status::Ok);
        REQUIRE(ReadFile(".", "targets.json", MAX_HUMAN_TARGETS_BYTES, Targets) == Status::Ok);
        REQUIRE(ReadFile(".", "rig.json", MAX_HUMAN_RIG_BYTES, Manifest) == Status::Ok);
        REQUIRE(ReadFile(".", "rig-skin.json", MAX_HUMAN_SKIN_BYTES, Skin) == Status::Ok);
    }

    static Bytes ReadBuild(std::string_view name)
    {
        Bytes recipe;
        const Bytes path = Replace("builds/NAME.json", "NAME", name);
        REQUIRE(ReadFile(".", View(path), MAX_HUMAN_RECIPE_BYTES, recipe) == Status::Ok);
        return recipe;
    }

    static Bytes ReadMotion(std::string_view name)
    {
        Bytes motion;
        const Bytes path = Replace("motions/NAME.json", "NAME", name);
        REQUIRE(ReadFile(".", View(path), MAX_HUMAN_MOTION_BYTES, motion) == Status::Ok);
        return motion;
    }

    GenerationStatus
    Run(RigCook& inoutCook, std::string_view recipe, std::string_view manifest, std::string_view skin) const
    {
        inoutCook.Trace.Clear();
        const HumanRigInputs inputs
        {
            .Body =
            {
                .Family = Borrow(View(Family)),
                .Mesh = Borrow(View(Mesh)),
                .Body = Borrow(View(Shape)),
                .Targets = Borrow(View(Targets)),
                .Recipe = Borrow(recipe),
            },
            .Rig = Borrow(manifest),
            .Skin = Borrow(skin),
        };
        return TryCookHumanRig(inputs, inoutCook.Coordinator, inoutCook.Trace, inoutCook.Rig, inoutCook.Report);
    }

    GenerationStatus Run(RigCook& inoutCook, std::string_view recipe) const
    {
        return Run(inoutCook, recipe, View(Manifest), View(Skin));
    }

    /// Cook a stored build, which must succeed.
    void Build(RigCook& inoutCook, std::string_view name) const
    {
        const Bytes recipe = ReadBuild(name);
        REQUIRE(Run(inoutCook, View(recipe)) == GenerationStatus::Success);
    }
};
} // namespace ludus::content::procedural::human_test
