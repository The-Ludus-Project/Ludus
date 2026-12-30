#include <ludus/content/procedural/character/human_body.h>
#include <ludus/content/procedural/character/human_dialogue.h>
#include <ludus/content/procedural/character/human_face.h>

#include "human_test_support.h"

#include <ludus/content/content.h>
#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <string_view>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::content::procedural;
using namespace ludus::content::procedural::human_test;
using ludus::content::Bytes;
using ludus::content::ReadFile;
using ludus::content::Status;
using ludus::foundation::Array;
using ludus::foundation::float64;
using ludus::foundation::StaticArray;
using ludus::foundation::math::Abs;
using ludus::foundation::math::Vector3d;

constexpr GenerationCacheLimits LIMITS{16, usize{1} << 20U};
constexpr usize TRACE_CAPACITY = 8;
constexpr usize STAGE_COUNT = 3;
/// The cook and the authoring model add the same stored offsets; they differ only by rounding.
constexpr float64 MEASUREMENT_METRES = 1e-9;
/// Nine scalar measurements, then width and height for the front, three-quarter and profile cameras.
constexpr usize MEASUREMENT_COUNT = 15;

using Measurements = StaticArray<float64, MEASUREMENT_COUNT>;

// Expected values from the authoring model, which evaluates face.json and face-targets.json independently of the
// cook. Order: eye separation, left and right globe radius, left and right lid gap, lip gap, mouth width, nose
// projection, jaw width, then front, three-quarter and profile view width and height. Faces A and B differ in every
// symmetric identity control; the asymmetric face raises only the left eye and droops only the right lid. The
// held-out pose (blink 0.6, jaw-open 0.7) is in no pose test.
constexpr Measurements NEUTRAL_NEUTRAL{{0.066,
                                        0.012020815280,
                                        0.012020815280,
                                        0.01072,
                                        0.01072,
                                        0,
                                        0.048,
                                        0.046,
                                        0.134,
                                        0.178,
                                        0.22,
                                        0.191461888928,
                                        0.22,
                                        0.232,
                                        0.22}};
constexpr Measurements NEUTRAL_BLINK{{0.066,
                                      0.012020815280,
                                      0.012020815280,
                                      0.000299,
                                      0.000299,
                                      0,
                                      0.048,
                                      0.046,
                                      0.134,
                                      0.178,
                                      0.22,
                                      0.191461888928,
                                      0.22,
                                      0.232,
                                      0.22}};
constexpr Measurements NEUTRAL_JAW_OPEN{{0.066,
                                         0.012020815280,
                                         0.012020815280,
                                         0.01072,
                                         0.01072,
                                         0.012434,
                                         0.048,
                                         0.046,
                                         0.134,
                                         0.178,
                                         0.22,
                                         0.191461888928,
                                         0.22,
                                         0.232,
                                         0.22}};
constexpr Measurements NEUTRAL_HELD_OUT{{0.066,
                                         0.012020815280,
                                         0.012020815280,
                                         0.0044674,
                                         0.0044674,
                                         0.0087038,
                                         0.048,
                                         0.046,
                                         0.134,
                                         0.178,
                                         0.22,
                                         0.191461888928,
                                         0.22,
                                         0.232,
                                         0.22}};
constexpr Measurements A_NEUTRAL{{0.0724,
                                  0.012020815280,
                                  0.012020815280,
                                  0.01162,
                                  0.01162,
                                  0,
                                  0.048,
                                  0.0508,
                                  0.128,
                                  0.178,
                                  0.22,
                                  0.193158945203,
                                  0.22,
                                  0.2368,
                                  0.22}};
constexpr Measurements A_BLINK{{0.0724,
                                0.012020815280,
                                0.012020815280,
                                0.000299,
                                0.000299,
                                0,
                                0.048,
                                0.0508,
                                0.128,
                                0.178,
                                0.22,
                                0.193158945203,
                                0.22,
                                0.2368,
                                0.22}};
constexpr Measurements A_JAW_OPEN{{0.0724,
                                   0.012020815280,
                                   0.012020815280,
                                   0.01162,
                                   0.01162,
                                   0.012434,
                                   0.048,
                                   0.0508,
                                   0.128,
                                   0.178,
                                   0.22,
                                   0.193158945203,
                                   0.22,
                                   0.2368,
                                   0.22}};
constexpr Measurements A_HELD_OUT{{0.0724,
                                   0.012020815280,
                                   0.012020815280,
                                   0.0048274,
                                   0.0048274,
                                   0.0087038,
                                   0.048,
                                   0.0508,
                                   0.128,
                                   0.178,
                                   0.22,
                                   0.193158945203,
                                   0.22,
                                   0.2368,
                                   0.22}};
constexpr Measurements B_NEUTRAL{{0.0612,
                                  0.012020815280,
                                  0.012020815280,
                                  0.00922,
                                  0.00922,
                                  0,
                                  0.048,
                                  0.0404,
                                  0.1448,
                                  0.178,
                                  0.22,
                                  0.192170409923,
                                  0.22,
                                  0.2264,
                                  0.22}};
constexpr Measurements B_BLINK{{0.0612,
                                0.012020815280,
                                0.012020815280,
                                0.000299,
                                0.000299,
                                0,
                                0.048,
                                0.0404,
                                0.1448,
                                0.178,
                                0.22,
                                0.192170409923,
                                0.22,
                                0.2264,
                                0.22}};
constexpr Measurements B_JAW_OPEN{{0.0612,
                                   0.012020815280,
                                   0.012020815280,
                                   0.00922,
                                   0.00922,
                                   0.012434,
                                   0.048,
                                   0.0404,
                                   0.1448,
                                   0.178,
                                   0.22,
                                   0.192170409923,
                                   0.22,
                                   0.2264,
                                   0.22}};
constexpr Measurements B_HELD_OUT{{0.0612,
                                   0.012020815280,
                                   0.012020815280,
                                   0.0038674,
                                   0.0038674,
                                   0.0087038,
                                   0.048,
                                   0.0404,
                                   0.1448,
                                   0.178,
                                   0.22,
                                   0.192170409923,
                                   0.22,
                                   0.2264,
                                   0.22}};
constexpr Measurements ASYMMETRIC_NEUTRAL{{0.066043621948,
                                           0.012020815280,
                                           0.012020815280,
                                           0.01072,
                                           0.00502,
                                           0,
                                           0.048,
                                           0.046,
                                           0.134,
                                           0.178,
                                           0.22,
                                           0.191461888928,
                                           0.22,
                                           0.232,
                                           0.22}};
constexpr Measurements ASYMMETRIC_BLINK{{0.066043621948,
                                         0.012020815280,
                                         0.012020815280,
                                         0.000299,
                                         0.000299,
                                         0,
                                         0.048,
                                         0.046,
                                         0.134,
                                         0.178,
                                         0.22,
                                         0.191461888928,
                                         0.22,
                                         0.232,
                                         0.22}};
constexpr Measurements ASYMMETRIC_JAW_OPEN{{0.066043621948,
                                            0.012020815280,
                                            0.012020815280,
                                            0.01072,
                                            0.00502,
                                            0.012434,
                                            0.048,
                                            0.046,
                                            0.134,
                                            0.178,
                                            0.22,
                                            0.191461888928,
                                            0.22,
                                            0.232,
                                            0.22}};
constexpr Measurements ASYMMETRIC_HELD_OUT{{0.066043621948,
                                            0.012020815280,
                                            0.012020815280,
                                            0.0044674,
                                            0.0021874,
                                            0.0087038,
                                            0.048,
                                            0.046,
                                            0.134,
                                            0.178,
                                            0.22,
                                            0.191461888928,
                                            0.22,
                                            0.232,
                                            0.22}};

/// Measurements of one face at rest, under the blink and jaw-open pose tests and under the held-out pose.
struct ExpectedFace final
{
    std::string_view Name;
    const Measurements* Neutral;
    const Measurements* Blink;
    const Measurements* JawOpen;
    const Measurements* HeldOut;
};

/// The rest lid gap, the upper-lid droop at full weight, the closed-lid contact distance and the gap the opening
/// target adds per unit
/// (metres): the crossed pair repairs where the opened gap reaches contact, eye-opening = -0.24.
constexpr float64 REST_LID_GAP = 0.01072;
constexpr float64 LID_DROOP = 0.0095;
constexpr float64 LID_CONTACT = 0.0005;
constexpr float64 LID_TRAVEL = 0.003;
constexpr float64 CROSSED_REPAIR = (LID_CONTACT + LID_DROOP - REST_LID_GAP) / LID_TRAVEL;
/// Lip-to-teeth depth at rest, minimum clearance and the injected teeth advance per unit of nose-length (metres).
constexpr float64 REST_TEETH_DEPTH = 0.009;
constexpr float64 MINIMUM_TEETH_CLEARANCE = 0.003;
constexpr float64 TEETH_ADVANCE = 0.01;
constexpr float64 TEETH_REPAIR = (REST_TEETH_DEPTH - MINIMUM_TEETH_CLEARANCE) / TEETH_ADVANCE;
/// Raising the left eye by 0.8 of its 3 mm target.
constexpr float64 LEFT_EYE_RAISE = 0.8 * 0.003;
constexpr float64 BISECTION_METRES = 1e-9;
constexpr std::string_view FACE_TARGETS_SHA = "0ecc1d88f6ca16ab08fe0e1d002d7182c11804d435c175a192b49c7e359880e6";

Measurements ToArray(const HumanFaceMeasurements& m)
{
    return {{m.EyeSeparation,
             m.LeftGlobeRadius,
             m.RightGlobeRadius,
             m.LeftLidGap,
             m.RightLidGap,
             m.LipGap,
             m.MouthWidth,
             m.NoseProjection,
             m.JawWidth,
             m.Views[0].Width,
             m.Views[0].Height,
             m.Views[1].Width,
             m.Views[1].Height,
             m.Views[2].Width,
             m.Views[2].Height}};
}

void CheckMeasurements(const HumanFaceMeasurements& actual, const Measurements& expected)
{
    const Measurements values = ToArray(actual);
    for (usize i = 0; i < MEASUREMENT_COUNT; ++i)
    {
        INFO("measurement " << i << " = " << values[i] << ", expected " << expected[i]);
        CHECK(Abs(values[i] - expected[i]) <= MEASUREMENT_METRES);
    }
}

bool AreEqual(const Array<uint8>& left, const Array<uint8>& right)
{
    bool isEqual = left.GetSize() == right.GetSize();
    for (usize i = 0; isEqual == true && i < left.GetSize(); ++i)
    {
        isEqual = left[i] == right[i];
    }
    return isEqual;
}

struct FaceCook final
{
    MemoryGenerationCacheStore Store{LIMITS};
    GenerationCoordinator Coordinator{Store};
    GenerationTrace Trace{TRACE_CAPACITY};
    HumanFace Face;
    HumanFaceReport Report;

    GenerationStatus Run(std::string_view family,
                         std::string_view mesh,
                         std::string_view face,
                         std::string_view targets,
                         std::string_view recipe)
    {
        Trace.Clear();
        const HumanFaceInputs inputs
        {
            .Family = Borrow(family),
            .Mesh = Borrow(mesh),
            .Face = Borrow(face),
            .Targets = Borrow(targets),
            .Recipe = Borrow(recipe),
        };
        return TryCookHumanFace(inputs, Coordinator, Trace, Face, Report);
    }

    void CheckOutcomes(GenerationStageOutcome identity, GenerationStageOutcome poses, GenerationStageOutcome definition)
    {
        REQUIRE(Trace.GetRecords().GetSize() == STAGE_COUNT);
        CHECK(Trace.GetRecords()[0].Outcome == identity);
        CHECK(Trace.GetRecords()[1].Outcome == poses);
        CHECK(Trace.GetRecords()[2].Outcome == definition);
    }
};

struct NeutralFace
{
    Bytes Family;
    Bytes Mesh;
    Bytes Shape;
    Bytes Targets;
    FaceCook Session;

    NeutralFace()
    {
        REQUIRE(ReadFile(".", "family.json", MAX_HUMAN_MANIFEST_BYTES, Family) == Status::Ok);
        REQUIRE(ReadFile(".", "mesh.json", MAX_HUMAN_MESH_BYTES, Mesh) == Status::Ok);
        REQUIRE(ReadFile(".", "face.json", MAX_HUMAN_FACE_BYTES, Shape) == Status::Ok);
        REQUIRE(ReadFile(".", "face-targets.json", MAX_HUMAN_FACE_TARGETS_BYTES, Targets) == Status::Ok);
    }

    /// Read faces/NAME.json.
    static Bytes ReadRecipe(std::string_view name)
    {
        Bytes recipe;
        const Bytes path = Replace("faces/NAME.json", "NAME", name);
        REQUIRE(ReadFile(".", View(path), MAX_HUMAN_FACE_RECIPE_BYTES, recipe) == Status::Ok);
        return recipe;
    }

    /// Read poses/NAME.json.
    static Bytes ReadPose(std::string_view name)
    {
        Bytes pose;
        const Bytes path = Replace("poses/NAME.json", "NAME", name);
        REQUIRE(ReadFile(".", View(path), MAX_HUMAN_FACE_POSE_BYTES, pose) == Status::Ok);
        return pose;
    }

    [[nodiscard]] HumanFaceInputs GetInputs(std::string_view recipe) const
    {
        return
        {
            .Family = Borrow(View(Family)),
            .Mesh = Borrow(View(Mesh)),
            .Face = Borrow(View(Shape)),
            .Targets = Borrow(View(Targets)),
            .Recipe = Borrow(recipe),
        };
    }

    GenerationStatus Run(std::string_view recipe)
    {
        return Session.Run(View(Family), View(Mesh), View(Shape), View(Targets), recipe);
    }

    GenerationStatus Pose(std::string_view recipe, std::string_view pose, HumanFacePose& outPose)
    {
        return TryPoseHumanFace(GetInputs(recipe), Borrow(pose), Session.Face, outPose, Session.Report);
    }

    void
    CheckRejected(std::string_view face, std::string_view targets, std::string_view recipe, GenerationStatus expected)
    {
        const GenerationDigest accepted = Session.Coordinator.GetAccepted().Digest;
        const uint64 revision = Session.Coordinator.GetAcceptedRevision();
        const GenerationDigest identity = Session.Face.Identity;
        REQUIRE(Session.Run(View(Family), View(Mesh), face, targets, recipe) == expected);
        CHECK(Session.Coordinator.GetAcceptedRevision() == revision);
        CHECK(Session.Coordinator.GetAccepted().Digest == accepted);
        CHECK(Session.Face.Identity == identity);
    }

    void CheckRejected(std::string_view recipe, GenerationStatus expected)
    {
        CheckRejected(View(Shape), View(Targets), recipe, expected);
    }

    /// Replace text in face-targets.json and record the edited targets' SHA-256 in face.json.
    void Retarget(std::string_view before, std::string_view after, Bytes& outFace, Bytes& outTargets) const
    {
        outTargets = Replace(View(Targets), before, after);
        outFace = Replace(View(Shape), FACE_TARGETS_SHA, View(FormatSha(Borrow(View(outTargets)))));
    }
};

constexpr usize COMBINED_STAGES = STAGE_COUNT + 2;
/// H1 displacements round to micrometres. Two measured endpoints can each move by one unit.
constexpr float64 COMBINED_METRES = 2e-6;
constexpr float64 NEUTRAL_STATURE = 1.76;

struct CombinedFace : NeutralFace
{
    Bytes Body;
    Bytes BodyTargets;

    CombinedFace()
    {
        REQUIRE(ReadFile(".", "body.json", MAX_HUMAN_BODY_BYTES, Body) == Status::Ok);
        REQUIRE(ReadFile(".", "targets.json", MAX_HUMAN_TARGETS_BYTES, BodyTargets) == Status::Ok);
    }

    static Bytes ReadBuild(std::string_view name)
    {
        Bytes recipe;
        const Bytes path = Replace("builds/NAME.json", "NAME", name);
        REQUIRE(ReadFile(".", View(path), MAX_HUMAN_RECIPE_BYTES, recipe) == Status::Ok);
        return recipe;
    }

    [[nodiscard]] HumanFaceInputs Combine(const Bytes& build, std::string_view recipe) const
    {
        HumanFaceInputs inputs = GetInputs(recipe);
        inputs.Body = Borrow(View(Body));
        inputs.BodyTargets = Borrow(View(BodyTargets));
        inputs.BodyRecipe = Borrow(View(build));
        return inputs;
    }

    GenerationStatus Cook(const HumanFaceInputs& inputs)
    {
        Session.Trace.Clear();
        return TryCookHumanFace(inputs, Session.Coordinator, Session.Trace, Session.Face, Session.Report);
    }
};

void CheckScaledFace(const HumanFaceMeasurements& actual, const Measurements& expected, float64 scale)
{
    const Measurements values = ToArray(actual);
    for (usize i = 0; i < MEASUREMENT_COUNT; ++i)
    {
        INFO("measurement " << i << " = " << values[i] << ", expected " << expected[i] * scale);
        CHECK(Abs(values[i] - expected[i] * scale) <= COMBINED_METRES);
    }
}

TEST_CASE_METHOD(CombinedFace, "Body and face share one surface through identity, test poses and transient poses")
{
    const Bytes heldOut = ReadPose("held-out");
    const Bytes rest = ReadPose("neutral");
    const auto check = [&](std::string_view buildName, const ExpectedFace& expected, float64 stature) {
        const Bytes build = ReadBuild(buildName);
        const Bytes recipe = ReadRecipe(expected.Name);
        const HumanFaceInputs inputs = Combine(build, View(recipe));
        REQUIRE(Cook(inputs) == GenerationStatus::Success);
        const HumanFace& face = Session.Face;
        CHECK(face.Topology == ParseDigest(NEUTRAL_TRIANGLES));
        CHECK(face.Topology == face.Body.Topology);
        CHECK(face.Positions != face.Body.Positions);
        CHECK(Abs(face.Body.Measurements.Stature - stature) <= MEASUREMENT_METRES);
        const float64 scale = stature / NEUTRAL_STATURE;
        CheckScaledFace(face.Measurements, *expected.Neutral, scale);
        REQUIRE(face.PoseTestCount == 2);
        CheckScaledFace(face.PoseTests[0].Measurements, *expected.Blink, scale);
        CheckScaledFace(face.PoseTests[1].Measurements, *expected.JawOpen, scale);
        HumanFacePose pose;
        REQUIRE(TryPoseHumanFace(inputs, Borrow(View(rest)), face, pose, Session.Report) == GenerationStatus::Success);
        CHECK(pose.Positions == face.Positions);
        REQUIRE(TryPoseHumanFace(inputs, Borrow(View(heldOut)), face, pose, Session.Report) ==
                GenerationStatus::Success);
        CheckScaledFace(pose.Measurements, *expected.HeldOut, scale);
        const HumanFaceQuality& transient = pose.Quality;
        for (const HumanFaceQuality* quality :
             {&face.Quality, &face.PoseTests[0].Quality, &face.PoseTests[1].Quality, &transient})
        {
            CHECK(quality->MaximumSeamDisplacement == 0);
            CHECK(quality->MaximumTransitionStretch <= 0.35);
            CHECK(quality->MaximumAnchorDrift <= 0.008);
            CHECK(quality->NewIntersections == 0);
        }
    };
    check("tall", {"a", &A_NEUTRAL, &A_BLINK, &A_JAW_OPEN, &A_HELD_OUT}, 1.96);
    check("short", {"b", &B_NEUTRAL, &B_BLINK, &B_JAW_OPEN, &B_HELD_OUT}, 1.56);
    CHECK(Session.Coordinator.GetAcceptedRevision() == 2);
}

TEST_CASE_METHOD(CombinedFace, "Zero controls reproduce each separate cook and leg length only translates the head")
{
    const Bytes neutral = ReadBuild("neutral");
    const Bytes recipe = ReadRecipe("a");
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    const HumanFace saved = Session.Face;
    REQUIRE(Cook(Combine(neutral, View(recipe))) == GenerationStatus::Success);
    CHECK(Session.Face.Identity == saved.Identity);
    CHECK(Session.Face.Poses == saved.Poses);
    CHECK(Session.Face.Positions == saved.Positions);

    const Bytes mixed = ReadBuild("held-out");
    REQUIRE(Cook(Combine(mixed, View(ReadRecipe("neutral")))) == GenerationStatus::Success);
    const HumanBodyInputs bodyInputs{Borrow(View(Family)),
                                     Borrow(View(Mesh)),
                                     Borrow(View(Body)),
                                     Borrow(View(BodyTargets)),
                                     Borrow(View(mixed))};
    FaceCook separate;
    HumanBody body;
    HumanBodyReport report;
    REQUIRE(TryCookHumanBody(bodyInputs, separate.Coordinator, separate.Trace, body, report) ==
            GenerationStatus::Success);
    CHECK(Session.Face.Positions == body.Positions);
    CHECK(Session.Face.Body.Surface == body.Surface);
    CHECK(Session.Face.Body.Definition == body.Definition);
    CHECK(Session.Face.Quality.MaximumTransitionStretch == 0);

    REQUIRE(Cook(Combine(mixed, View(recipe))) == GenerationStatus::Success);
    const float64 scale = 1.86 / NEUTRAL_STATURE;
    CheckScaledFace(Session.Face.Measurements, A_NEUTRAL, scale);
    const float64 translation = 0.75 * 0.08 * scale;
    for (usize i = 0; i < HUMAN_FACE_FEATURE_COUNT; ++i)
    {
        const Vector3d expected = saved.Features[i] * scale + Vector3d{0, translation, 0};
        CHECK(ludus::foundation::math::Distance(Session.Face.Features[i], expected) <= COMBINED_METRES);
    }
}

TEST_CASE_METHOD(CombinedFace, "Combined recipes replay cold and warm and material changes only rebind definitions")
{
    const Bytes build = ReadBuild("held-out");
    const Bytes recipe = ReadRecipe("a");
    REQUIRE(Cook(Combine(build, View(recipe))) == GenerationStatus::Success);
    const GenerationDigest digest = Session.Coordinator.GetAccepted().Digest;
    StaticArray<Array<uint8>, COMBINED_STAGES> original{};
    REQUIRE(Session.Coordinator.GetAccepted().Products.GetSize() == COMBINED_STAGES);
    for (usize i = 0; i < COMBINED_STAGES; ++i)
    {
        REQUIRE(original[i].TryAddRange(Session.Coordinator.GetAccepted().Products[i].Bytes.AsView()) == true);
    }
    const Bytes reorderedBuild =
        Copy(R"({"measurements":{},"controls":{"soft-tissue":0.6,"muscularity":0.4,"shoulder-breadth":-0.5,)"
             R"("arm-length":-0.5,"leg-length":0.75,"height":0.5},"schema":1})");
    HumanFaceInputs reordered =
        Combine(reorderedBuild,
                R"({"controls":{"lip-fullness":0.5,"cheek-fullness":0.2,"jaw-width":-0.5,"nose-length":0.6,)"
                R"("eye-opening":0.3,"eye-spacing":0.8},"schema":1})");
    const auto replay = [&](FaceCook& inoutCook, GenerationStageOutcome expected) {
        inoutCook.Trace.Clear();
        REQUIRE(TryCookHumanFace(reordered, inoutCook.Coordinator, inoutCook.Trace, inoutCook.Face, inoutCook.Report) ==
                GenerationStatus::Success);
        const GenerationManifest& result = inoutCook.Coordinator.GetAccepted();
        CHECK(result.Digest == digest);
        REQUIRE(result.Products.GetSize() == COMBINED_STAGES);
        REQUIRE(inoutCook.Trace.GetRecords().GetSize() == COMBINED_STAGES);
        for (usize i = 0; i < COMBINED_STAGES; ++i)
        {
            CHECK(AreEqual(result.Products[i].Bytes, original[i]) == true);
            CHECK(inoutCook.Trace.GetRecords()[i].Outcome == expected);
        }
    };
    FaceCook cold;
    replay(cold, GenerationStageOutcome::Executed);
    replay(Session, GenerationStageOutcome::CacheHit);

    const Bytes material = Replace(View(Family), "untextured-v1", "untextured-v2");
    reordered.Family = Borrow(View(material));
    REQUIRE(Cook(reordered) == GenerationStatus::Success);
    REQUIRE(Session.Trace.GetRecords().GetSize() == COMBINED_STAGES);
    for (usize i = 0; i < COMBINED_STAGES; ++i)
    {
        const bool isDefinition = i == 1 || i == COMBINED_STAGES - 1;
        CHECK(Session.Trace.GetRecords()[i].Outcome ==
              (isDefinition == true ? GenerationStageOutcome::Executed : GenerationStageOutcome::CacheHit));
    }
    const Bytes tall = ReadBuild("tall");
    reordered.BodyRecipe = Borrow(View(tall));
    REQUIRE(Cook(reordered) == GenerationStatus::Success);
    REQUIRE(Session.Trace.GetRecords().GetSize() == COMBINED_STAGES);
    for (usize i = 0; i < COMBINED_STAGES; ++i)
    {
        CHECK(Session.Trace.GetRecords()[i].Outcome == GenerationStageOutcome::Executed);
    }
}

TEST_CASE_METHOD(CombinedFace, "A failed body or shaped neck check preserves the whole accepted character")
{
    const Bytes build = ReadBuild("short");
    const Bytes recipe = ReadRecipe("b");
    HumanFaceInputs inputs = Combine(build, View(recipe));
    REQUIRE(Cook(inputs) == GenerationStatus::Success);
    const GenerationDigest accepted = Session.Coordinator.GetAccepted().Digest;
    const HumanFace saved = Session.Face;
    const Bytes strict =
        Replace(View(Shape), R"("maximumTransitionStretch": 0.35)", R"("maximumTransitionStretch": 0.1)");
    inputs.Face = Borrow(View(strict));
    const Bytes tall = ReadBuild("tall");
    inputs.BodyRecipe = Borrow(View(tall));
    REQUIRE(Cook(inputs) == GenerationStatus::ConstraintFailed);
    CHECK(Session.Report.Issue == HumanFaceIssue::StretchedTransition);
    CHECK(Session.Report.Value > 0.1);
    CHECK(Session.Report.PoseTest.Length == 0);
    CHECK(Session.Coordinator.GetAccepted().Digest == accepted);
    CHECK(Session.Face.Body.Surface == saved.Body.Surface);
    inputs.Face = Borrow(View(Shape));
    HumanFacePose pose;
    const Bytes rest = ReadPose("neutral");
    REQUIRE(TryPoseHumanFace(inputs, Borrow(View(rest)), saved, pose, Session.Report) ==
            GenerationStatus::ConstraintFailed);
    CHECK(Session.Report.Issue == HumanFaceIssue::IdentityMismatch);
    inputs.BodyRecipe = Borrow(R"({"schema":1,"controls":{"height":2},"measurements":{}})");
    REQUIRE(Cook(inputs) == GenerationStatus::InvalidInput);
    CHECK(Session.Report.Issue == HumanFaceIssue::RejectedBody);
    CHECK(Session.Report.Body.Issue == HumanBodyIssue::ControlOutOfRange);
    inputs.BodyRecipe = {};
    REQUIRE(Cook(inputs) == GenerationStatus::InvalidInput);
    CHECK(Session.Report.Issue == HumanFaceIssue::RejectedBody);
    CHECK(Session.Coordinator.GetAcceptedRevision() == 1);
    CHECK(Session.Coordinator.GetAccepted().Digest == accepted);
    CHECK(Session.Face.Body.Surface == saved.Body.Surface);
    CHECK(Session.Face.Identity == saved.Identity);
}

TEST_CASE_METHOD(NeutralFace, "A neutral recipe reproduces the H0 head and its measured features")
{
    REQUIRE(Run(View(ReadRecipe("neutral"))) == GenerationStatus::Success);
    Session.CheckOutcomes(GenerationStageOutcome::Executed,
                          GenerationStageOutcome::Executed,
                          GenerationStageOutcome::Executed);
    const HumanFace& face = Session.Face;
    CHECK(face.Positions == ParseDigest(NEUTRAL_POSITIONS));
    CHECK(face.Topology == ParseDigest(NEUTRAL_TRIANGLES));
    CHECK(face.ControlCount == 10);
    CheckMeasurements(face.Measurements, NEUTRAL_NEUTRAL);
    CHECK(face.Quality.MinimumAreaRatio == 1);
    CHECK(face.Quality.MaximumAreaRatio == 1);
    CHECK(face.Quality.MaximumAnchorDrift == 0);
    CHECK(face.Quality.MaximumSeamDisplacement == 0);
    CHECK(face.Quality.NewIntersections == 0);
    CHECK(face.Quality.MinimumTeethClearance >= MINIMUM_TEETH_CLEARANCE);
    REQUIRE(face.PoseTestCount == 2);
    CHECK(face.PoseTests[0].PoseTest.View() == "blink");
    CHECK(face.PoseTests[1].PoseTest.View() == "jaw-open");
    CheckMeasurements(face.PoseTests[0].Measurements, NEUTRAL_BLINK);
    CheckMeasurements(face.PoseTests[1].Measurements, NEUTRAL_JAW_OPEN);
    const Vector3d left = face.Features[static_cast<usize>(HumanFaceFeature::LeftGlobe)];
    const Vector3d right = face.Features[static_cast<usize>(HumanFaceFeature::RightGlobe)];
    CHECK(left.X == -right.X);
    CHECK(left.Y == right.Y);
    CHECK(left.Z == right.Z);
}

TEST_CASE_METHOD(NeutralFace, "Distinct and asymmetric faces match independent measurements at fixed cameras")
{
    const StaticArray<ExpectedFace, 4> faces{{
        {"neutral", &NEUTRAL_NEUTRAL, &NEUTRAL_BLINK, &NEUTRAL_JAW_OPEN, &NEUTRAL_HELD_OUT},
        {"a", &A_NEUTRAL, &A_BLINK, &A_JAW_OPEN, &A_HELD_OUT},
        {"b", &B_NEUTRAL, &B_BLINK, &B_JAW_OPEN, &B_HELD_OUT},
        {"asymmetric", &ASYMMETRIC_NEUTRAL, &ASYMMETRIC_BLINK, &ASYMMETRIC_JAW_OPEN, &ASYMMETRIC_HELD_OUT},
    }};
    const Bytes heldOut = ReadPose("held-out");
    StaticArray<HumanFace, 4> cooked{};
    for (usize i = 0; i < faces.GetSize(); ++i)
    {
        INFO("face " << faces[i].Name);
        const Bytes recipe = ReadRecipe(faces[i].Name);
        REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
        cooked[i] = Session.Face;
        CheckMeasurements(Session.Face.Measurements, *faces[i].Neutral);
        REQUIRE(Session.Face.PoseTestCount == 2);
        CheckMeasurements(Session.Face.PoseTests[0].Measurements, *faces[i].Blink);
        CheckMeasurements(Session.Face.PoseTests[1].Measurements, *faces[i].JawOpen);
        HumanFacePose pose;
        REQUIRE(Pose(View(recipe), View(heldOut), pose) == GenerationStatus::Success);
        CheckMeasurements(pose.Measurements, *faces[i].HeldOut);
        CHECK(pose.IdentityPositions == Session.Face.Positions);
        CHECK(pose.Quality.NewIntersections == 0);
    }

    // Two distinct identities differ in every camera that sees their depth, and in their features' projections.
    const HumanFace& a = cooked[1];
    const HumanFace& b = cooked[2];
    CHECK(a.Identity != b.Identity);
    CHECK(a.Positions != b.Positions);
    CHECK(a.Measurements.Views[static_cast<usize>(HumanFaceCamera::Profile)].Width >
          b.Measurements.Views[static_cast<usize>(HumanFaceCamera::Profile)].Width);
    for (usize camera = 0; camera < HUMAN_FACE_CAMERA_COUNT; ++camera)
    {
        const HumanFaceCamera view = static_cast<HumanFaceCamera>(camera);
        usize differences = 0;
        for (usize feature = 0; feature < HUMAN_FACE_FEATURE_COUNT; ++feature)
        {
            const Vector3d projectedA = ProjectHumanFacePoint(a.Features[feature], view);
            const Vector3d projectedB = ProjectHumanFacePoint(b.Features[feature], view);
            differences += projectedA.X != projectedB.X || projectedA.Y != projectedB.Y ? 1 : 0;
        }
        INFO("camera " << camera);
        CHECK(differences > 0);
    }

    // The asymmetric edit raises only the left eye: front projections of mirrored features differ in height by the
    // raise, while the right eye matches the neutral face.
    const HumanFace& neutral = cooked[0];
    const HumanFace& asymmetric = cooked[3];
    for (HumanFaceFeature feature : {HumanFaceFeature::LeftGlobe,
                                     HumanFaceFeature::LeftInnerCanthus,
                                     HumanFaceFeature::LeftOuterCanthus,
                                     HumanFaceFeature::LeftLowerLid})
    {
        const usize index = static_cast<usize>(feature);
        const Vector3d raised = ProjectHumanFacePoint(asymmetric.Features[index], HumanFaceCamera::Front);
        const Vector3d rest = ProjectHumanFacePoint(neutral.Features[index], HumanFaceCamera::Front);
        CHECK(Abs(raised.Y - rest.Y - LEFT_EYE_RAISE) <= MEASUREMENT_METRES);
        CHECK(raised.X == rest.X);
    }
    for (HumanFaceFeature feature :
         {HumanFaceFeature::RightGlobe, HumanFaceFeature::RightInnerCanthus, HumanFaceFeature::RightOuterCanthus})
    {
        const usize index = static_cast<usize>(feature);
        CHECK(asymmetric.Features[index].X == neutral.Features[index].X);
        CHECK(asymmetric.Features[index].Y == neutral.Features[index].Y);
        CHECK(asymmetric.Features[index].Z == neutral.Features[index].Z);
    }

    // Neck continuity: no face edits the neck, so the seam stays put and the transition band stays within its limit.
    for (const HumanFace& face : cooked)
    {
        CHECK(face.Quality.MaximumSeamDisplacement == 0);
        CHECK(face.Quality.MaximumTransitionStretch <= 0.35);
        CHECK(face.Quality.MinimumLidClearance >= 0);
        CHECK(face.Quality.MaximumLidClearance <= 0.004);
    }
}

TEST_CASE("Fixed cameras project front, three-quarter and profile views")
{
    const Vector3d point{0.1, 1.5, 0.2};
    const Vector3d front = ProjectHumanFacePoint(point, HumanFaceCamera::Front);
    CHECK(front.X == point.X);
    CHECK(front.Y == point.Y);
    const Vector3d profile = ProjectHumanFacePoint(point, HumanFaceCamera::Profile);
    CHECK(profile.X == -point.Z);
    CHECK(profile.Y == point.Y);
    const Vector3d quarter = ProjectHumanFacePoint(point, HumanFaceCamera::ThreeQuarter);
    const float64 halfRoot = 0.70710678118654752;
    CHECK(Abs(quarter.X - ((point.X - point.Z) * halfRoot)) <= MEASUREMENT_METRES);
    CHECK(quarter.Y == point.Y);
}

TEST_CASE_METHOD(NeutralFace, "A transient expression returns to the same saved identity")
{
    const Bytes recipe = ReadRecipe("a");
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    const HumanFace saved = Session.Face;
    const uint64 revision = Session.Coordinator.GetAcceptedRevision();
    const GenerationDigest accepted = Session.Coordinator.GetAccepted().Digest;

    HumanFacePose blink;
    REQUIRE(Pose(View(recipe), View(ReadPose("blink")), blink) == GenerationStatus::Success);
    CheckMeasurements(blink.Measurements, A_BLINK);
    REQUIRE(blink.ExpressionCount == 2);
    CHECK(blink.Expressions[0] == 1);
    CHECK(blink.Expressions[1] == 0);
    // A blink moves only the lid features; the jaw-open shape also moves the chin vertices.
    CHECK(blink.Positions == saved.Positions);
    CHECK(blink.Features[static_cast<usize>(HumanFaceFeature::LeftUpperLid)].Y <
          saved.Features[static_cast<usize>(HumanFaceFeature::LeftUpperLid)].Y);
    HumanFacePose jaw;
    REQUIRE(Pose(View(recipe), View(ReadPose("jaw-open")), jaw) == GenerationStatus::Success);
    CheckMeasurements(jaw.Measurements, A_JAW_OPEN);
    CHECK(jaw.Positions != saved.Positions);
    CHECK(jaw.Quality.MinimumTeethClearance >= MINIMUM_TEETH_CLEARANCE);
    HumanFacePose rest;
    REQUIRE(Pose(View(recipe), View(ReadPose("neutral")), rest) == GenerationStatus::Success);
    CHECK(rest.Positions == saved.Positions);
    CHECK(rest.IdentityPositions == saved.Positions);
    CheckMeasurements(rest.Measurements, A_NEUTRAL);

    // Posing never publishes: the accepted face is untouched and a re-cook reuses every stage.
    CHECK(Session.Coordinator.GetAcceptedRevision() == revision);
    CHECK(Session.Coordinator.GetAccepted().Digest == accepted);
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    Session.CheckOutcomes(GenerationStageOutcome::CacheHit,
                          GenerationStageOutcome::CacheHit,
                          GenerationStageOutcome::CacheHit);
    CHECK(Session.Face.Identity == saved.Identity);
    CHECK(Session.Face.Definition == saved.Definition);

    // A pose that names an identity control, an unknown or out-of-range expression, or another identity is refused.
    HumanFacePose rejected;
    const HumanFaceReport& report = Session.Report;
    CHECK(Pose(View(recipe), R"({"schema":1,"expressions":{"eye-spacing":1}})", rejected) ==
          GenerationStatus::InvalidInput);
    CHECK(report.Issue == HumanFaceIssue::ControlInPose);
    CHECK(report.Document == HumanFaceDocument::Pose);
    CHECK(report.FirstControl.View() == "eye-spacing");
    CHECK(Pose(View(recipe), R"({"schema":1,"expressions":{"smile":1}})", rejected) == GenerationStatus::InvalidInput);
    CHECK(report.Issue == HumanFaceIssue::UnknownExpression);
    CHECK(report.FirstControl.View() == "smile");
    CHECK(Pose(View(recipe), R"({"schema":1,"expressions":{"blink":1.5}})", rejected) ==
          GenerationStatus::InvalidInput);
    CHECK(report.Issue == HumanFaceIssue::ExpressionOutOfRange);
    CHECK(report.FirstControl.View() == "blink");
    CHECK(report.HasRepair == true);
    CHECK(report.RepairValue == 1);
    CHECK(Pose(View(ReadRecipe("b")), View(ReadPose("blink")), rejected) == GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanFaceIssue::IdentityMismatch);
}

TEST_CASE_METHOD(NeutralFace, "A crossed eyelid names both controls and the repair that clears it")
{
    REQUIRE(Run(View(ReadRecipe("asymmetric"))) == GenerationStatus::Success);
    CheckRejected(R"({"schema":1,"controls":{"eye-opening":-1,"left-lid-droop":1}})",
                  GenerationStatus::ConstraintFailed);
    const HumanFaceReport& report = Session.Report;
    CHECK(report.Issue == HumanFaceIssue::CrossedEyelid);
    CHECK(report.Document == HumanFaceDocument::Recipe);
    CHECK(report.Feature.View() == "left-upper-lid");
    CHECK(report.FirstControl.View() == "left-lid-droop");
    CHECK(report.SecondControl.View() == "eye-opening");
    REQUIRE(report.HasRepair == true);
    CHECK(report.RepairControl.View() == "eye-opening");
    CHECK(Abs(report.RepairValue - CROSSED_REPAIR) <= BISECTION_METRES);
    CHECK(report.RepairValue >= CROSSED_REPAIR);

    // Each control alone is legal, and the reported repair passes.
    REQUIRE(Run(R"({"schema":1,"controls":{"eye-opening":-1}})") == GenerationStatus::Success);
    REQUIRE(Run(R"({"schema":1,"controls":{"left-lid-droop":1}})") == GenerationStatus::Success);
    REQUIRE(Run(R"({"schema":1,"controls":{"eye-opening":-0.2399,"left-lid-droop":1}})") == GenerationStatus::Success);
    CHECK(Session.Face.Quality.MinimumLidClearance >= 0);
}

TEST_CASE_METHOD(NeutralFace, "Teeth through the lips and a misplaced anchor name the offending control")
{
    REQUIRE(Run(View(ReadRecipe("neutral"))) == GenerationStatus::Success);
    const HumanFaceReport& report = Session.Report;
    const Bytes nose = Copy(R"({"schema":1,"controls":{"nose-length":1}})");

    // A nose target that also pushes the upper teeth forward 1 cm crosses the lip clearance at 0.6.
    Bytes face;
    Bytes targets;
    Retarget(R"("features": {})", R"("features": {"upper-teeth": [0, 0, 0.01]})", face, targets);
    CheckRejected(View(face), View(targets), View(nose), GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanFaceIssue::TeethThroughLips);
    CHECK(report.Feature.View() == "upper-teeth");
    CHECK(report.FirstControl.View() == "nose-length");
    REQUIRE(report.HasRepair == true);
    CHECK(report.RepairControl.View() == "nose-length");
    CHECK(Abs(report.RepairValue - TEETH_REPAIR) <= BISECTION_METRES);

    // A jaw-open target that leaves the lower teeth behind its jaw drifts from its attachment; the expression is
    // named and no identity repair exists.
    Retarget(R"(, "lower-teeth": [0, -0.011263, -0.005097])", "", face, targets);
    CheckRejected(View(face), View(targets), View(ReadRecipe("neutral")), GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanFaceIssue::MisplacedAnchor);
    CHECK(report.Feature.View() == "lower-teeth");
    CHECK(report.PoseTest.View() == "jaw-open");
    CHECK(report.FirstControl.View() == "jaw-open");
    CHECK(report.Value > report.Limit);
    CHECK(report.HasRepair == false);
}

TEST_CASE_METHOD(NeutralFace, "Material and expression edits reuse the identity stage")
{
    const Bytes recipe = ReadRecipe("b");
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    const HumanFace saved = Session.Face;

    const Bytes material = Replace(View(Family), "\"untextured-v1\"", "\"untextured-v2\"");
    REQUIRE(Session.Run(View(material), View(Mesh), View(Shape), View(Targets), View(recipe)) ==
            GenerationStatus::Success);
    Session.CheckOutcomes(GenerationStageOutcome::CacheHit,
                          GenerationStageOutcome::CacheHit,
                          GenerationStageOutcome::Executed);
    CHECK(Session.Face.Identity == saved.Identity);
    CHECK(Session.Face.Poses == saved.Poses);
    CHECK(Session.Face.Definition != saved.Definition);

    // Editing a pose test changes the expression checks only.
    const Bytes poseTest =
        Replace(View(Shape), R"("expressions": {"jaw-open": 1})", R"("expressions": {"jaw-open": 0.8})");
    REQUIRE(Session.Run(View(Family), View(Mesh), View(poseTest), View(Targets), View(recipe)) ==
            GenerationStatus::Success);
    Session.CheckOutcomes(GenerationStageOutcome::CacheHit,
                          GenerationStageOutcome::Executed,
                          GenerationStageOutcome::Executed);
    CHECK(Session.Face.Identity == saved.Identity);
    CHECK(Session.Face.Positions == saved.Positions);
    CHECK(Session.Face.Poses != saved.Poses);
}

TEST_CASE_METHOD(NeutralFace, "Reordered recipes and face documents replay byte-for-byte on a cold and warm cache")
{
    REQUIRE(Run(View(ReadRecipe("a"))) == GenerationStatus::Success);
    const GenerationDigest digest = Session.Coordinator.GetAccepted().Digest;
    StaticArray<Array<uint8>, STAGE_COUNT> original{};
    REQUIRE(Session.Coordinator.GetAccepted().Products.GetSize() == STAGE_COUNT);
    for (usize i = 0; i < STAGE_COUNT; ++i)
    {
        REQUIRE(original[i].TryAddRange(Session.Coordinator.GetAccepted().Products[i].Bytes.AsView()));
    }

    const Bytes reorderedRecipe =
        Copy(R"({"controls":{"lip-fullness":0.5,"cheek-fullness":0.2,"jaw-width":-0.5,"nose-length":0.6,)"
             R"("eye-opening":0.3,"eye-spacing":0.8},"schema":1})");
    const Bytes swapped = Replace(View(Shape),
                                  R"("lidContactMetres": 0.0005,
    "lipContactMetres": 0.0005,)",
                                  R"("lipContactMetres": 0.0005,
    "lidContactMetres": 0.0005,)");
    const Bytes reordered = Replace(View(swapped),
                                    R"("blink": {"minimum": 0, "maximum": 1},
    "jaw-open": {"minimum": 0, "maximum": 1})",
                                    R"("jaw-open": {"minimum": 0, "maximum": 1},
    "blink": {"minimum": 0, "maximum": 1})");
    const auto replay = [&](FaceCook& inoutCook, GenerationStageOutcome expected) {
        REQUIRE(inoutCook.Run(View(Family), View(Mesh), View(reordered), View(Targets), View(reorderedRecipe)) ==
                GenerationStatus::Success);
        inoutCook.CheckOutcomes(expected, expected, expected);
        const GenerationManifest& result = inoutCook.Coordinator.GetAccepted();
        CHECK(result.Digest == digest);
        REQUIRE(result.Products.GetSize() == STAGE_COUNT);
        for (usize i = 0; i < STAGE_COUNT; ++i)
        {
            CHECK(AreEqual(result.Products[i].Bytes, original[i]) == true);
        }
    };
    FaceCook cold;
    replay(cold, GenerationStageOutcome::Executed);
    replay(Session, GenerationStageOutcome::CacheHit);

    // Changing the order of the controls themselves is a different face document, not a reorder.
    const Bytes controlOrder = Replace(View(Shape),
                                       R"("controlOrder": ["eye-spacing", "eye-opening",)",
                                       R"("controlOrder": ["eye-opening", "eye-spacing",)");
    REQUIRE(Session.Run(View(Family), View(Mesh), View(controlOrder), View(Targets), View(reorderedRecipe)) ==
            GenerationStatus::Success);
    CHECK(Session.Coordinator.GetAccepted().Digest != digest);
}

TEST_CASE_METHOD(NeutralFace, "Invalid face inputs preserve the accepted face and explain the repair")
{
    const Bytes recipe = ReadRecipe("a");
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    const HumanFaceReport& report = Session.Report;

    CheckRejected(R"({"schema":1,"controls":{"eye-spacing":1.5}})", GenerationStatus::InvalidInput);
    CHECK(report.Issue == HumanFaceIssue::ControlOutOfRange);
    CHECK(report.FirstControl.View() == "eye-spacing");
    CHECK(report.SupportedMinimum == -1);
    CHECK(report.SupportedMaximum == 1);
    CHECK(report.HasRepair == true);
    CHECK(report.RepairValue == 1);
    CheckRejected(R"({"schema":1,"controls":{"smile":1}})", GenerationStatus::InvalidInput);
    CHECK(report.Issue == HumanFaceIssue::UnknownControl);
    CHECK(report.FirstControl.View() == "smile");
    CheckRejected(R"({"schema":1,"controls":{"blink":1}})", GenerationStatus::InvalidInput);
    CHECK(report.Issue == HumanFaceIssue::ExpressionInRecipe);
    CHECK(report.Document == HumanFaceDocument::Recipe);
    CHECK(report.FirstControl.View() == "blink");
    CheckRejected(R"({"schema":2,"controls":{}})", GenerationStatus::InvalidInput);
    CHECK(report.Issue == HumanFaceIssue::InvalidDocument);
    CHECK(report.Document == HumanFaceDocument::Recipe);
    CheckRejected(R"({"schema":1,"controls":{"eye-spacing":NaN}})", GenerationStatus::InvalidInput);

    Bytes oversized;
    REQUIRE(oversized.Resize(MAX_HUMAN_FACE_RECIPE_BYTES + 1));
    for (usize i = 0; i < oversized.Data().size(); ++i)
    {
        oversized.Data()[i] = static_cast<uint8>(' ');
    }
    CheckRejected(View(oversized), GenerationStatus::CapacityExceeded);
    CHECK(report.Document == HumanFaceDocument::Recipe);

    // Targets edited after the face recorded their SHA-256 are stale, as is a face for another topology.
    const Bytes target = Replace(View(Targets), "0.008]", "0.009]");
    CheckRejected(View(Shape), View(target), View(recipe), GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanFaceIssue::StaleTargets);
    CHECK(report.Document == HumanFaceDocument::Targets);
    const Bytes topology = Replace(View(Shape), NEUTRAL_TRIANGLES, NEUTRAL_POSITIONS);
    CheckRejected(View(topology), View(Targets), View(recipe), GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanFaceIssue::StaleTargets);
    CHECK(report.Document == HumanFaceDocument::Face);

    const auto rejectFace = [&](std::string_view before, std::string_view after) {
        INFO(before << " -> " << after);
        const Bytes face = Replace(View(Shape), before, after);
        CheckRejected(View(face), View(Targets), View(recipe), GenerationStatus::InvalidInput);
        CHECK(report.Issue == HumanFaceIssue::InvalidDocument);
        CHECK(report.Document == HumanFaceDocument::Face);
    };
    rejectFace("\"schema\": 1", "\"schema\": 2");
    rejectFace(R"("expressionOrder": ["blink", "jaw-open"])", R"("expressionOrder": ["blink", "eye-spacing"])");
    rejectFace(R"("blink": {"control": "blink")", R"("blink": {"control": "smile")");
    rejectFace(R"("lids": "closed")", R"("lids": "ajar")");
    rejectFace(R"("nose-tip": 130)", R"("nose-tip": 4000)");
    rejectFace(R"("maximumLidClearanceMetres": 0.004)", R"("maximumLidClearanceMetres": -1)");
    rejectFace(R"("attachment": [131, 141]})", R"("attachment": [131, 141, 142, 143, 155]})");

    const auto rejectTargets = [&](std::string_view before, std::string_view after) {
        INFO(before << " -> " << after);
        Bytes face;
        Bytes targets;
        Retarget(before, after, face, targets);
        CheckRejected(View(face), View(targets), View(recipe), GenerationStatus::InvalidInput);
        CHECK(report.Issue == HumanFaceIssue::InvalidDocument);
        CHECK(report.Document == HumanFaceDocument::Targets);
    };
    // Outside the head region, beyond the offset limit, or moving the neck transition beyond its own limit.
    rejectTargets(R"("vertices": [130, 131, 141])", R"("vertices": [12, 131, 141])");
    rejectTargets(R"([[0, -0.003, 0.008],)", R"([[0, -0.003, 0.03],)");
    rejectTargets(R"("lower-lip": [0, -0.012434, -0.004739])", R"("chin": [0, -0.012434, -0.004739])");
}

TEST_CASE_METHOD(NeutralFace,
                 "Hesitation closes the actual lids and lips on two identities through a turn",
                 "[dialogue]")
{
    using enum HumanFaceFeature;
    const Bytes clip = ReadPose("hesitation");
    for (std::string_view name : {"a", "b"})
    {
        const Bytes recipe = ReadRecipe(name);
        REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
        const HumanFaceInputs inputs = GetInputs(View(recipe));
        const HumanFace saved = Session.Face;
        const GenerationDigest accepted = Session.Coordinator.GetAccepted().Digest;
        HumanDialoguePose first;
        REQUIRE(TrySampleHumanDialogue(inputs, saved, Borrow(View(clip)), 0, first, Session.Report) ==
                GenerationStatus::Success);
        REQUIRE(first.LastFrame == 60);
        HumanDialoguePose pose;
        for (uint32 half = 0; half <= 2 * first.LastFrame; ++half)
        {
            const float64 frame = half * 0.5;
            CAPTURE(name, frame);
            REQUIRE(TrySampleHumanDialogue(inputs, saved, Borrow(View(clip)), frame, pose, Session.Report) ==
                    GenerationStatus::Success);
            const auto point = [&](HumanFaceFeature feature) { return pose.Features[static_cast<usize>(feature)]; };
            CHECK(pose.Quality.MaximumSeamDisplacement == 0);
            CHECK(pose.Quality.MaximumTransitionStretch <= 0.35);
            CHECK(pose.Quality.MinimumTeethClearance >= 0.003);
            CHECK(pose.Quality.NewIntersections == 0);
            CHECK(pose.Measurements.LipGap >= 0);
            CHECK(pose.Measurements.LeftLidGap >= 0);
            CHECK(pose.Measurements.RightLidGap >= 0);
            CHECK(point(UpperTeeth).Y == 1.584);
            if (frame >= 15 && frame <= 17)
            {
                CHECK(point(LeftUpperLid) == point(LeftLowerLid));
                CHECK(point(RightUpperLid) == point(RightLowerLid));
            }
            if (frame >= 26 && frame <= 34)
            {
                CHECK(point(UpperLip) == point(LowerLip));
                CHECK(point(LowerTeeth).Y < 1.577);
            }
            if (frame == 8)
            {
                CHECK(pose.LeftIris.Y < point(LeftGlobe).Y);
                CHECK(pose.RightIris.Y < point(RightGlobe).Y);
                CHECK(pose.LeftBrow.Y > pose.RightBrow.Y);
                CHECK(Abs(pose.Measurements.LipGap - 0.0043519) <= MEASUREMENT_METRES);
                CHECK(Abs(pose.Measurements.MouthWidth - 0.0432) < 0.0005);
            }
            if (frame == 46)
            {
                CHECK(Abs(point(LeftMouthCorner).Y - 1.584125) <= MEASUREMENT_METRES);
                CHECK(Abs(point(RightMouthCorner).Y - 1.5819) <= MEASUREMENT_METRES);
            }
        }
        REQUIRE(pose.Points.GetSize() == first.Points.GetSize());
        for (usize i = 0; i < first.Points.GetSize(); ++i)
        {
            CHECK(pose.Points[i] == first.Points[i]);
        }
        for (usize i = 0; i < HUMAN_FACE_FEATURE_COUNT; ++i)
        {
            CHECK(first.Features[i] == saved.Features[i]);
            CHECK(pose.Features[i] == saved.Features[i]);
        }
        CHECK(pose.LeftIris == first.LeftIris);
        CHECK(pose.RightIris == first.RightIris);
        CHECK(pose.LeftBrow == first.LeftBrow);
        CHECK(pose.RightBrow == first.RightBrow);
        CHECK(Session.Coordinator.GetAccepted().Digest == accepted);
    }
}

TEST_CASE_METHOD(NeutralFace,
                 "A head turn composes once with local dialogue and failed edits preserve the sample",
                 "[dialogue]")
{
    const Bytes recipe = ReadRecipe("a");
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    const HumanFaceInputs inputs = GetInputs(View(recipe));
    HumanDialoguePose pose;
    const auto sample = [&](std::string_view clip) {
        return TrySampleHumanDialogue(inputs, Session.Face, Borrow(clip), 0.5, pose, Session.Report);
    };
    // Halfway to a wink and a 4 mm rise, with no turn.
    REQUIRE(
        sample(R"({"mapping":1,"lastFrame":1,"curves":{"left-lid":[[0,0],[1,1]],"left-corner":[[0,0],[1,0.8]]}})") ==
        GenerationStatus::Success);
    CHECK(Abs(pose.Measurements.LeftLidGap - 0.00581) <= MEASUREMENT_METRES);
    CHECK(pose.Measurements.RightLidGap == Session.Face.Measurements.RightLidGap);
    const usize corner = static_cast<usize>(HumanFaceFeature::LeftMouthCorner);
    CHECK(Abs(pose.Features[corner].Y - 1.582) <= MEASUREMENT_METRES);
    const Vector3d local = pose.Features[corner];
    const Vector3d nose = pose.Points[130];
    REQUIRE(sample(R"({"mapping":1,"lastFrame":1,"curves":{"yaw-degrees":[[0,8]]}})") == GenerationStatus::Success);
    const Vector3d turned = pose.Points[130];
    CHECK(turned.X > nose.X);
    CHECK(pose.Measurements.LeftLidGap == Session.Face.Measurements.LeftLidGap);
    REQUIRE(
        sample(
            R"({"mapping":1,"lastFrame":1,"curves":{"yaw-degrees":[[0,8]],"left-lid":[[0,0.5]],"left-corner":[[0,0.4]]}})") ==
        GenerationStatus::Success);
    CHECK(pose.Points[130] == turned);
    // Independent 8-degree rotation about the neck loop centre (0, 1.54, 0.002).
    constexpr float64 COSINE = 0.9902680687415704;
    constexpr float64 SINE = 0.13917310096006544;
    const Vector3d expected{COSINE * local.X + SINE * (local.Z - 0.002),
                            local.Y,
                            0.002 + COSINE * (local.Z - 0.002) - SINE * local.X};
    CHECK(ludus::foundation::math::Distance(pose.Features[corner], expected) <= MEASUREMENT_METRES);
    const Vector3d accepted = pose.Features[corner];
    REQUIRE(sample(R"({"mapping":1,"lastFrame":1,"curves":{"sneer":[[0,1]]}})") == GenerationStatus::InvalidInput);
    CHECK(Session.Report.Issue == HumanFaceIssue::UnknownExpression);
    CHECK(Session.Report.FirstControl.View() == "sneer");
    REQUIRE(sample(R"({"mapping":1,"lastFrame":1,"curves":{"jaw-open":[[0,0],[1,1.1]]}})") ==
            GenerationStatus::InvalidInput);
    CHECK(Session.Report.Issue == HumanFaceIssue::ExpressionOutOfRange);
    CHECK(Session.Report.Element == 1);
    for (std::string_view bad : {R"({"mapping":2,"lastFrame":1,"curves":{}})",
                                 R"({"mapping":1,"lastFrame":1,"curves":{"aim-y":[[0,0],[0,1]]}})",
                                 R"({"mapping":1,"lastFrame":1,"curves":{"lip-fullness":[[0,1]]}})",
                                 R"({"mapping":1,"lastFrame":1,"curves":{"left-brow":[[2,1]]}})"})
    {
        CHECK(sample(bad) == GenerationStatus::InvalidInput);
        CHECK(pose.Features[corner] == accepted);
        CHECK(pose.Points[130] == turned);
    }
    const Bytes edited = Replace(View(recipe), R"("eye-opening": 0.3)", R"("eye-opening": 0.5)");
    REQUIRE(TrySampleHumanDialogue(GetInputs(View(edited)),
                                   Session.Face,
                                   Borrow(View(ReadPose("hesitation"))),
                                   0,
                                   pose,
                                   Session.Report) == GenerationStatus::ConstraintFailed);
    CHECK(Session.Report.Issue == HumanFaceIssue::IdentityMismatch);
    CHECK(pose.Features[corner] == accepted);
}
} // namespace
