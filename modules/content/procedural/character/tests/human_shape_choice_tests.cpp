// What the neutral adult lets a person change, and how two recipes are checked before they are cooked. The surfaces
// they lead to are covered by human_body_tests.cpp and human_face_tests.cpp.

#include "human_test_support.h"

#include <ludus/content/procedural/character/human_shape_choice.h>

#include <ludus/content/content.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <string_view>

namespace ludus::content::procedural::human_test
{
namespace
{
using foundation::Array;
using foundation::StaticArray;

constexpr std::string_view EMPTY_BUILD = R"({"schema":1,"controls":{},"measurements":{}})";
constexpr std::string_view EMPTY_FACE = R"({"schema":1,"controls":{}})";

Bytes Read(std::string_view path)
{
    Bytes bytes;
    REQUIRE(ReadFile(".", path, MAX_HUMAN_TARGETS_BYTES, bytes) == Status::Ok);
    return bytes;
}

const HumanShapeControl& Find(const Array<HumanShapeControl>& controls, std::string_view id)
{
    for (const HumanShapeControl& control : controls)
    {
        if (control.Id.View() == id)
        {
            return control;
        }
    }
    FAIL("No control named " << id);
    return controls[0];
}

struct Adult
{
    Bytes Family = Read("family.json");
    Bytes Mesh = Read("mesh.json");
    Bytes Face = Read("face.json");
    Bytes FaceTargets = Read("face-targets.json");
    Bytes Body = Read("body.json");
    Bytes BodyTargets = Read("targets.json");
    HumanShapeControls Controls;
    HumanFaceReport Report;

    GenerationStatus List(std::string_view build, std::string_view face)
    {
        const HumanFaceInputs inputs
        {
            .Family = Borrow(View(Family)),
            .Mesh = Borrow(View(Mesh)),
            .Face = Borrow(View(Face)),
            .Targets = Borrow(View(FaceTargets)),
            .Recipe = Borrow(face),
            .Body = Borrow(View(Body)),
            .BodyTargets = Borrow(View(BodyTargets)),
            .BodyRecipe = Borrow(build),
        };
        return TryReadHumanShapeControls(inputs, Controls, Report);
    }
};
} // namespace

TEST_CASE_METHOD(Adult, "Shape controls list every authored control with its range and resolved value", "[shape]")
{
    const Bytes build = Read("builds/held-out.json");
    const Bytes face = Read("faces/b.json");
    REQUIRE(List(View(build), View(face)) == GenerationStatus::Success);
    CHECK(Report.Issue == HumanFaceIssue::None);

    constexpr StaticArray<std::string_view, 6> BODY_CONTROLS{
        {"height", "leg-length", "arm-length", "shoulder-breadth", "muscularity", "soft-tissue"}};
    REQUIRE(Controls.Body.GetSize() == BODY_CONTROLS.GetSize());
    for (usize i = 0; i < BODY_CONTROLS.GetSize(); ++i)
    {
        CHECK(Controls.Body[i].Id.View() == BODY_CONTROLS[i]);
        CHECK(Controls.Body[i].Measurement.View().empty() == true);
    }
    CHECK(Find(Controls.Body, "leg-length").Value == 0.75);
    CHECK(Find(Controls.Body, "leg-length").Minimum == -1);
    CHECK(Find(Controls.Body, "soft-tissue").Minimum == 0);
    CHECK(Find(Controls.Body, "soft-tissue").Maximum == 1);

    // Ten identity controls; the two expressions belong to a pose, not to the person.
    REQUIRE(Controls.Face.GetSize() == 10);
    CHECK(Controls.Face[0].Id.View() == "eye-spacing");
    CHECK(Find(Controls.Face, "jaw-width").Value == 0.9);
    CHECK(Find(Controls.Face, "left-lid-droop").Value == 0);
}

TEST_CASE_METHOD(Adult, "A measured control shows the value its request resolves to", "[shape]")
{
    REQUIRE(List(R"({"schema":1,"controls":{"muscularity":0.25},"measurements":{"stature":1.85}})", EMPTY_FACE) ==
            GenerationStatus::Success);
    const HumanShapeControl& height = Find(Controls.Body, "height");
    CHECK(height.Measurement.View() == "stature");
    CHECK(foundation::math::Abs(height.Value - 0.45) <= 1e-3);
    CHECK(Find(Controls.Body, "muscularity").Measurement.View().empty() == true);
}

TEST_CASE_METHOD(Adult, "A face on the neutral body lists no body controls", "[shape]")
{
    Body = {};
    BodyTargets = {};
    REQUIRE(List({}, EMPTY_FACE) == GenerationStatus::Success);
    CHECK(Controls.Body.IsEmpty() == true);
    CHECK(Controls.Face.GetSize() == 10);
}

TEST_CASE_METHOD(Adult, "A rejected shape keeps the listed controls and carries the repair", "[shape]")
{
    REQUIRE(List(EMPTY_BUILD, EMPTY_FACE) == GenerationStatus::Success);
    const usize bodyCount = Controls.Body.GetSize();

    CHECK(List(R"({"schema":1,"controls":{"muscularity":0.9,"soft-tissue":0.8},"measurements":{}})", EMPTY_FACE) ==
          GenerationStatus::ConstraintFailed);
    CHECK(Report.Issue == HumanFaceIssue::RejectedBody);
    CHECK(Report.Body.Issue == HumanBodyIssue::IncompatibleControls);
    CHECK(Report.Body.RepairControl.View() == "soft-tissue");
    CHECK(foundation::math::Abs(Report.Body.RepairValue - 0.6) <= 1e-12);

    CHECK(List(EMPTY_BUILD, R"({"schema":1,"controls":{"jaw-width":1.5}})") == GenerationStatus::InvalidInput);
    CHECK(Report.Issue == HumanFaceIssue::ControlOutOfRange);
    CHECK(Report.RepairControl.View() == "jaw-width");
    CHECK(Report.RepairValue == 1);

    CHECK(List(EMPTY_BUILD, R"({"schema":1,"controls":{"brow-height":0.5}})") == GenerationStatus::InvalidInput);
    CHECK(Report.Issue == HumanFaceIssue::UnknownControl);
    CHECK(Controls.Body.GetSize() == bodyCount);
    CHECK(Find(Controls.Body, "muscularity").Value == 0);
}
} // namespace ludus::content::procedural::human_test
