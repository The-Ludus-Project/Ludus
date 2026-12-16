#include <ludus/content/procedural/character/human_body.h>

#include <ludus/content/content.h>
#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <bit>
#include <string_view>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::content::procedural;
using ludus::content::Bytes;
using ludus::content::ReadFile;
using ludus::content::Status;
using ludus::foundation::Array;
using ludus::foundation::float64;
using ludus::foundation::StaticArray;
using ludus::foundation::math::Abs;

constexpr GenerationCacheLimits LIMITS{16, usize{1} << 20U};
constexpr usize TRACE_CAPACITY = 8;
/// Targets store offsets to the micrometre; stored and analytic shapes differ by at most about 1.1e-6 m.
constexpr float64 STORED_OFFSET_METRES = 5e-6;
constexpr usize MEASUREMENT_COUNT = 13;
constexpr usize HEX_DIGITS = 16;
constexpr usize HEX_BITS = 4;
constexpr std::string_view HEX = "0123456789abcdef";
constexpr std::string_view NEUTRAL_POSITIONS = "242b75c27a13052d726323443205b6e642c2b8606f8426da191cea3df0f6d1d1";
constexpr std::string_view NEUTRAL_TRIANGLES = "7bb82c27a63f39ba1672f3c0a0150767627862f8f6d379613043700b39cbd813";

using Measurements = StaticArray<float64, MEASUREMENT_COUNT>;

// Expected values from the authoring model, which composes the analytic shape fields on the neutral mesh and then
// scales by the height control: (1 + h s)(p + sum w d(p)). The cook instead adds the stored, rounded targets and the
// height correctives. Order: stature, shoulder breadth, eye separation, left and right arm, left and right leg,
// chest, waist and hip girth, silhouette width, depth and height.
constexpr Measurements NEUTRAL{{1.760000000,
                                0.400000000,
                                0.066000000,
                                0.547151019,
                                0.547151019,
                                0.808423389,
                                0.808423389,
                                0.946631894,
                                0.762924265,
                                0.944481225,
                                0.928000000,
                                0.331000000,
                                1.760000000}};
constexpr Measurements SHORT{{1.560000000,
                              0.354545455,
                              0.058500000,
                              0.484974767,
                              0.484974767,
                              0.716557095,
                              0.716557095,
                              0.839060088,
                              0.676228326,
                              0.837153813,
                              0.822545455,
                              0.293386364,
                              1.560000000}};
constexpr Measurements TALL{{1.960000000,
                             0.445454545,
                             0.073500000,
                             0.609327272,
                             0.609327272,
                             0.900289684,
                             0.900289684,
                             1.054203700,
                             0.849620204,
                             1.051808637,
                             1.033454545,
                             0.368613636,
                             1.960000000}};
// Height 0.5, leg length 0.75, arm length -0.5, shoulder breadth -0.5, muscularity 0.4, soft tissue 0.6: no single
// control or pair, so it checks the targets, correctives and response curve together.
constexpr Measurements HELD_OUT{{1.923409091,
                                 0.391022727,
                                 0.069750000,
                                 0.546346343,
                                 0.546346343,
                                 0.910167008,
                                 0.910167008,
                                 0.970558309,
                                 0.913584804,
                                 1.102641200,
                                 0.914940518,
                                 0.365025000,
                                 1.923409091}};

/// Uniform scale of the stature target at full weight: 0.2 m on a 1.76 m neutral stature.
constexpr float64 STATURE_SCALE = 0.2 / 1.76;

std::string_view View(const Bytes& bytes)
{
    return bytes.String();
}

ludus::foundation::BorrowedView<const uint8> Borrow(std::string_view text)
{
    return {reinterpret_cast<const uint8*>(text.data()), text.size()};
}

GenerationDigest ParseDigest(std::string_view hex)
{
    GenerationDigest digest;
    REQUIRE(hex.size() == GENERATION_DIGEST_BYTES * 2);
    for (usize i = 0; i < GENERATION_DIGEST_BYTES; ++i)
    {
        digest.Data[i] = static_cast<uint8>((HEX.find(hex[i * 2]) << HEX_BITS) | HEX.find(hex[(i * 2) + 1]));
    }
    return digest;
}

void FormatDigest(const GenerationDigest& digest, Bytes& outText)
{
    REQUIRE(outText.Resize(GENERATION_DIGEST_BYTES * 2));
    for (usize i = 0; i < GENERATION_DIGEST_BYTES; ++i)
    {
        outText.Data()[i * 2] = static_cast<uint8>(HEX[digest.Data[i] / HEX_DIGITS]);
        outText.Data()[(i * 2) + 1] = static_cast<uint8>(HEX[digest.Data[i] % HEX_DIGITS]);
    }
}

Bytes Replace(std::string_view source, std::string_view before, std::string_view after)
{
    const usize offset = source.find(before);
    REQUIRE(offset != std::string_view::npos);
    Bytes result;
    REQUIRE(result.Resize(source.size() - before.size() + after.size()));
    usize index = 0;
    for (std::string_view part : {source.substr(0, offset), after, source.substr(offset + before.size())})
    {
        for (char character : part)
        {
            result.Data()[index++] = static_cast<uint8>(character);
        }
    }
    return result;
}

Bytes Copy(std::string_view text)
{
    Bytes result;
    REQUIRE(result.Resize(text.size()));
    for (usize i = 0; i < text.size(); ++i)
    {
        result.Data()[i] = static_cast<uint8>(text[i]);
    }
    return result;
}

Measurements ToArray(const HumanBodyMeasurements& m)
{
    return {{m.Stature,
             m.ShoulderBreadth,
             m.EyeSeparation,
             m.LeftArmLength,
             m.RightArmLength,
             m.LeftLegLength,
             m.RightLegLength,
             m.ChestGirth,
             m.WaistGirth,
             m.HipGirth,
             m.SilhouetteWidth,
             m.SilhouetteDepth,
             m.SilhouetteHeight}};
}

void CheckMeasurements(const HumanBodyMeasurements& actual, const Measurements& expected)
{
    const Measurements values = ToArray(actual);
    for (usize i = 0; i < MEASUREMENT_COUNT; ++i)
    {
        INFO("measurement " << i << " = " << values[i] << ", expected " << expected[i]);
        CHECK(Abs(values[i] - expected[i]) <= STORED_OFFSET_METRES);
    }
}

struct BodyCook final
{
    MemoryGenerationCacheStore Store{LIMITS};
    GenerationCoordinator Coordinator{Store};
    GenerationTrace Trace{TRACE_CAPACITY};
    HumanBody Body;
    HumanBodyReport Report;

    GenerationStatus Run(std::string_view family,
                         std::string_view mesh,
                         std::string_view body,
                         std::string_view targets,
                         std::string_view recipe)
    {
        Trace.Clear();
        const HumanBodyInputs inputs
        {
            .Family = Borrow(family),
            .Mesh = Borrow(mesh),
            .Body = Borrow(body),
            .Targets = Borrow(targets),
            .Recipe = Borrow(recipe),
        };
        return TryCookHumanBody(inputs, Coordinator, Trace, Body, Report);
    }
};

struct NeutralBody
{
    Bytes Family;
    Bytes Mesh;
    Bytes Shape;
    Bytes Targets;
    BodyCook Session;

    NeutralBody()
    {
        REQUIRE(ReadFile(".", "family.json", MAX_HUMAN_MANIFEST_BYTES, Family) == Status::Ok);
        REQUIRE(ReadFile(".", "mesh.json", MAX_HUMAN_MESH_BYTES, Mesh) == Status::Ok);
        REQUIRE(ReadFile(".", "body.json", MAX_HUMAN_BODY_BYTES, Shape) == Status::Ok);
        REQUIRE(ReadFile(".", "targets.json", MAX_HUMAN_TARGETS_BYTES, Targets) == Status::Ok);
    }

    Bytes ReadBuild(std::string_view name)
    {
        Bytes recipe;
        Bytes path = Replace("builds/NAME.json", "NAME", name);
        REQUIRE(ReadFile(".", View(path), MAX_HUMAN_RECIPE_BYTES, recipe) == Status::Ok);
        return recipe;
    }

    GenerationStatus Run(BodyCook& inoutCook, std::string_view recipe)
    {
        return inoutCook.Run(View(Family), View(Mesh), View(Shape), View(Targets), recipe);
    }

    GenerationStatus Run(std::string_view recipe)
    {
        return Run(Session, recipe);
    }

    void CheckRejected(std::string_view family,
                       std::string_view body,
                       std::string_view targets,
                       std::string_view recipe,
                       GenerationStatus expected)
    {
        const GenerationDigest accepted = Session.Coordinator.GetAccepted().Digest;
        const uint64 revision = Session.Coordinator.GetAcceptedRevision();
        const GenerationDigest positions = Session.Body.Positions;
        REQUIRE(Session.Run(family, View(Mesh), body, targets, recipe) == expected);
        CHECK(Session.Coordinator.GetAcceptedRevision() == revision);
        CHECK(Session.Coordinator.GetAccepted().Digest == accepted);
        CHECK(Session.Body.Positions == positions);
    }

    void CheckRejected(std::string_view recipe, GenerationStatus expected)
    {
        CheckRejected(View(Family), View(Shape), View(Targets), recipe, expected);
    }
};

TEST_CASE_METHOD(NeutralBody, "Zero controls reproduce the neutral mesh, its topology and H0 measurements")
{
    const Bytes recipe = ReadBuild("neutral");
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    const HumanBody& body = Session.Body;
    CHECK(body.Positions == ParseDigest(NEUTRAL_POSITIONS));
    CHECK(body.Topology == ParseDigest(NEUTRAL_TRIANGLES));
    CHECK(body.ControlCount == 6);
    CheckMeasurements(body.Measurements, NEUTRAL);
    CHECK(body.Measurements.Stature == 1.76);
    CHECK(body.Quality.MinimumAreaRatio == 1);
    CHECK(body.Quality.MaximumAreaRatio == 1);
    CHECK(body.Quality.MaximumSeamStretch == 0);
    CHECK(body.Quality.MaximumGuideDrift == 0);
    CHECK(body.Quality.NewIntersections == 0);
    CHECK(Session.Report.Issue == HumanBodyIssue::None);
}

TEST_CASE_METHOD(NeutralBody, "Short, tall and held-out builds match independent measurements within tolerance")
{
    const auto check = [&](std::string_view build, const Measurements& expected) {
        INFO(build);
        const Bytes recipe = ReadBuild(build);
        REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
        CheckMeasurements(Session.Body.Measurements, expected);
        const HumanBodyQuality& quality = Session.Body.Quality;
        CHECK(quality.NewIntersections == 0);
        CHECK(quality.MinimumAreaRatio >= 0.5);
        CHECK(quality.MaximumAreaRatio <= 2.5);
        CHECK(quality.MinimumNormalAlignment >= 0.8);
        CHECK(quality.MaximumSeamStretch <= 0.15);
        CHECK(quality.MaximumGuideDrift <= 0.05);
        CHECK(quality.MinimumBoneLength >= 0.05);
        CHECK(Session.Body.Topology == ParseDigest(NEUTRAL_TRIANGLES));
        CHECK((Session.Body.Positions == ParseDigest(NEUTRAL_POSITIONS)) == false);
    };
    check("short", SHORT);
    check("tall", TALL);
    check("held-out", HELD_OUT);
    // Hand-derived: the stature target scales the body about the sole plane by 0.2 m / 1.76 m.
    CHECK(Abs(Session.Body.Measurements.Stature - ((1.76 + (0.75 * 0.08)) * (1 + (0.5 * STATURE_SCALE)))) <=
          STORED_OFFSET_METRES);
    CHECK(Abs(Session.Body.Measurements.ShoulderBreadth - ((0.4 - 0.03) * (1 + (0.5 * STATURE_SCALE)))) <=
          STORED_OFFSET_METRES);
}

TEST_CASE_METHOD(NeutralBody, "A requested stature resolves through the calibrated height control")
{
    REQUIRE(Run(R"({"schema":1,"controls":{},"measurements":{"stature":1.85}})") == GenerationStatus::Success);
    CHECK(Abs(Session.Body.Measurements.Stature - 1.85) <= 1e-9);
    CHECK(Abs(Session.Body.Controls[0] - 0.45) <= STORED_OFFSET_METRES);

    // With longer legs the same height control reaches further, so 2.0 m becomes reachable.
    CheckRejected(R"({"schema":1,"controls":{},"measurements":{"stature":2.0}})", GenerationStatus::ConstraintFailed);
    CHECK(Session.Report.Issue == HumanBodyIssue::UnreachableMeasurement);
    CHECK(Session.Report.FirstControl.View() == "height");
    CHECK(Session.Report.Measurement.View() == "stature");
    CHECK(Abs(Session.Report.SupportedMinimum - 1.56) <= STORED_OFFSET_METRES);
    CHECK(Abs(Session.Report.SupportedMaximum - 1.96) <= STORED_OFFSET_METRES);
    CHECK(Session.Report.HasRepair == true);
    CHECK(Session.Report.RepairControl.View() == "height");
    CHECK(Session.Report.RepairValue == 1);
    REQUIRE(Run(R"({"schema":1,"controls":{"leg-length":1},"measurements":{"stature":2.0}})") ==
            GenerationStatus::Success);
    CHECK(Abs(Session.Body.Measurements.Stature - 2.0) <= 1e-9);

    CheckRejected(R"({"schema":1,"controls":{"height":0.2},"measurements":{"stature":1.8}})",
                  GenerationStatus::InvalidInput);
    CHECK(Session.Report.Issue == HumanBodyIssue::DuplicateRequest);
    CHECK(Session.Report.FirstControl.View() == "height");
    CheckRejected(R"({"schema":1,"controls":{},"measurements":{"waist-girth":0.8}})", GenerationStatus::InvalidInput);
    CHECK(Session.Report.Issue == HumanBodyIssue::UnknownMeasurement);
    CHECK(Session.Report.Measurement.View() == "waist-girth");
    CheckRejected(R"({"schema":1,"controls":{},"measurements":{"inseam":0.8}})", GenerationStatus::InvalidInput);
    CHECK(Session.Report.Issue == HumanBodyIssue::UnknownMeasurement);
    CHECK(Session.Report.Measurement.View() == "inseam");
}

TEST_CASE_METHOD(NeutralBody, "An individually legal but incompatible pair names both controls and a repair")
{
    REQUIRE(Run(R"({"schema":1,"controls":{"muscularity":1},"measurements":{}})") == GenerationStatus::Success);
    REQUIRE(Run(R"({"schema":1,"controls":{"soft-tissue":1},"measurements":{}})") == GenerationStatus::Success);
    CheckRejected(R"({"schema":1,"controls":{"soft-tissue":1,"muscularity":1},"measurements":{}})",
                  GenerationStatus::ConstraintFailed);
    const HumanBodyReport& report = Session.Report;
    CHECK(report.Issue == HumanBodyIssue::IncompatibleControls);
    CHECK(report.Document == HumanBodyDocument::Recipe);
    CHECK(report.FirstControl.View() == "muscularity");
    CHECK(report.SecondControl.View() == "soft-tissue");
    CHECK(report.Value == 2);
    CHECK(report.Limit == 1.5);
    CHECK(report.HasRepair == true);
    CHECK(report.RepairControl.View() == "soft-tissue");
    CHECK(report.RepairValue == 0.5);
    REQUIRE(Run(R"({"schema":1,"controls":{"soft-tissue":0.5,"muscularity":1},"measurements":{}})") ==
            GenerationStatus::Success);
    CHECK(Session.Body.Quality.NewIntersections == 0);
}

TEST_CASE_METHOD(NeutralBody, "A material-only change reuses the shaped surface and rebinds the definition")
{
    const Bytes recipe = ReadBuild("held-out");
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    const HumanBody accepted = Session.Body;
    const Bytes material = Replace(View(Family), "\"untextured-v1\"", "\"untextured-v2\"");
    REQUIRE(Session.Run(View(material), View(Mesh), View(Shape), View(Targets), View(recipe)) ==
            GenerationStatus::Success);
    REQUIRE(Session.Trace.GetRecords().GetSize() == 2);
    CHECK(Session.Trace.GetRecords()[0].Outcome == GenerationStageOutcome::CacheHit);
    CHECK(Session.Trace.GetRecords()[1].Outcome == GenerationStageOutcome::Executed);
    CHECK(Session.Body.Surface == accepted.Surface);
    CHECK(Session.Body.Positions == accepted.Positions);
    CHECK((Session.Body.Definition == accepted.Definition) == false);

    const Bytes edited = Replace(View(recipe), "\"soft-tissue\": 0.6", "\"soft-tissue\": 0.5");
    REQUIRE(Session.Run(View(material), View(Mesh), View(Shape), View(Targets), View(edited)) ==
            GenerationStatus::Success);
    REQUIRE(Session.Trace.GetRecords().GetSize() == 2);
    CHECK(Session.Trace.GetRecords()[0].Outcome == GenerationStageOutcome::Executed);
    CHECK(Session.Trace.GetRecords()[1].Outcome == GenerationStageOutcome::Executed);
    CHECK((Session.Body.Surface == accepted.Surface) == false);
    CHECK(Session.Body.Topology == accepted.Topology);
}

TEST_CASE_METHOD(NeutralBody, "Reordered recipes and manifests replay byte-for-byte on a cold and warm cache")
{
    const Bytes recipe = ReadBuild("held-out");
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    const GenerationManifest& accepted = Session.Coordinator.GetAccepted();
    const GenerationDigest digest = accepted.Digest;
    Array<uint8> original;
    REQUIRE(original.TryAddRange(accepted.Products[0].Bytes));
    const Bytes reorderedRecipe =
        Copy(R"({"measurements":{},"controls":{"soft-tissue":0.6,"muscularity":0.4,"shoulder-breadth":-0.5,)"
             R"("arm-length":-0.5,"leg-length":0.75,"height":0.5},"schema":1})");
    const Bytes swapped = Replace(View(Shape),
                                  R"("minimumAreaRatio": 0.5,
    "maximumAreaRatio": 2.5,)",
                                  R"("maximumAreaRatio": 2.5, "minimumAreaRatio": 0.5,)");
    const Bytes reordered = Replace(View(swapped),
                                    R"("chest": [60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71],
    "waist": [36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47],)",
                                    R"("waist": [36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47],
    "chest": [60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71],)");
    const auto replay = [&](BodyCook& inoutCook, GenerationStageOutcome expected) {
        REQUIRE(inoutCook.Run(View(Family), View(Mesh), View(reordered), View(Targets), View(reorderedRecipe)) ==
                GenerationStatus::Success);
        REQUIRE(inoutCook.Trace.GetRecords().GetSize() == 2);
        CHECK(inoutCook.Trace.GetRecords()[0].Outcome == expected);
        CHECK(inoutCook.Trace.GetRecords()[1].Outcome == expected);
        const GenerationManifest& result = inoutCook.Coordinator.GetAccepted();
        CHECK(result.Digest == digest);
        const Array<uint8>& bytes = result.Products[0].Bytes;
        REQUIRE(bytes.GetSize() == original.GetSize());
        bool isEqual = true;
        for (usize i = 0; i < original.GetSize(); ++i)
        {
            isEqual = isEqual == true && bytes[i] == original[i];
        }
        CHECK(isEqual == true);
    };
    BodyCook cold;
    replay(cold, GenerationStageOutcome::Executed);
    replay(Session, GenerationStageOutcome::CacheHit);
}

TEST_CASE_METHOD(NeutralBody, "Invalid shape inputs preserve the accepted person and explain the repair")
{
    const Bytes recipe = ReadBuild("tall");
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    const HumanBodyReport& report = Session.Report;

    CheckRejected(R"({"schema":1,"controls":{"height":1.5},"measurements":{}})", GenerationStatus::InvalidInput);
    CHECK(report.Issue == HumanBodyIssue::ControlOutOfRange);
    CHECK(report.FirstControl.View() == "height");
    CHECK(report.SupportedMinimum == -1);
    CHECK(report.SupportedMaximum == 1);
    CHECK(report.RepairValue == 1);
    CheckRejected(R"({"schema":1,"controls":{"waist":1},"measurements":{}})", GenerationStatus::InvalidInput);
    CHECK(report.Issue == HumanBodyIssue::UnknownControl);
    CHECK(report.FirstControl.View() == "waist");
    CheckRejected(R"({"schema":2,"controls":{},"measurements":{}})", GenerationStatus::InvalidInput);
    CHECK(report.Issue == HumanBodyIssue::InvalidDocument);
    CHECK(report.Document == HumanBodyDocument::Recipe);
    CheckRejected(R"({"schema":1,"controls":{"height":NaN},"measurements":{}})", GenerationStatus::InvalidInput);

    // A target edited after the body recorded its SHA-256 is stale, as is a body authored for another topology.
    const Bytes target = Replace(View(Targets), "0.022727", "0.022728");
    CheckRejected(View(Family), View(Shape), View(target), View(recipe), GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanBodyIssue::StaleTargets);
    CHECK(report.Document == HumanBodyDocument::Targets);
    const Bytes topology = Replace(View(Shape), NEUTRAL_TRIANGLES, NEUTRAL_POSITIONS);
    CheckRejected(View(Family), View(topology), View(Targets), View(recipe), GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanBodyIssue::StaleTargets);
    CHECK(report.Document == HumanBodyDocument::Body);
    const Bytes revision = Replace(View(Shape), "\"familyRevision\": 1", "\"familyRevision\": 2");
    CheckRejected(View(Family), View(revision), View(Targets), View(recipe), GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanBodyIssue::StaleTargets);

    const auto rejectBody = [&](std::string_view before, std::string_view after) {
        INFO(before << " -> " << after);
        const Bytes body = Replace(View(Shape), before, after);
        CheckRejected(View(Family), View(body), View(Targets), View(recipe), GenerationStatus::InvalidInput);
        CHECK(report.Issue == HumanBodyIssue::InvalidDocument);
        CHECK(report.Document == HumanBodyDocument::Body);
    };
    rejectBody("\"schema\": 1", "\"schema\": 2");
    rejectBody("[[0, 0], [1, 1]]", "[[0.5, 0], [1, 1]]");
    rejectBody("[[-1, -1], [0, 0], [1, 1]]", "[[-1, -1], [1, 1]]");
    rejectBody("[[0, 0], [0.5, 0.35], [1, 1]]", "[[0, 0], [0.5, 0.35], [1, 1.5]]");
    rejectBody("\"targets\": [\"stature\", \"long-legs\"]", "\"targets\": [\"stature\", \"stature\"]");
    rejectBody("\"maximumSum\": 1.5", "\"maximumSum\": -1");
    rejectBody("\"stature\": \"height\"", "\"stature\": \"girth\"");
    rejectBody("60, 61, 62", "60, 75, 62");
    rejectBody("\"minimumAreaRatio\": 0.5", "\"minimumAreaRatio\": 2");

    const auto rejectTargets = [&](std::string_view before, std::string_view after) {
        INFO(before << " -> " << after);
        const Bytes targets = Replace(View(Targets), before, after);
        Bytes digest;
        GenerationDigest actual = ComputeGenerationDigest({targets.Data().data(), targets.Data().size()});
        FormatDigest(actual, digest);
        const Bytes body =
            Replace(View(Shape), "ff9847851488f83b256c5affaa8ee6f408967b389207dfcc81570ad65e5692c4", View(digest));
        CheckRejected(View(Family), View(body), View(targets), View(recipe), GenerationStatus::InvalidInput);
        CHECK(report.Issue == HumanBodyIssue::InvalidDocument);
        CHECK(report.Document == HumanBodyDocument::Targets);
    };
    rejectTargets("        0, 1, 2, 3,", "        1, 0, 2, 3,");
    rejectTargets("\"pelvis\": [0, 0.105682, 0]", "\"pelvis\": [0, 0.3, 0]");
    rejectTargets("\"pelvis\": [0, 0.105682, 0]", "\"hip\": [0, 0.105682, 0]");
    rejectTargets("\"stature\": {", "\"height\": {");

    Bytes oversized;
    REQUIRE(oversized.Resize(MAX_HUMAN_RECIPE_BYTES + 1));
    CheckRejected(View(oversized), GenerationStatus::CapacityExceeded);
    CHECK(report.Document == HumanBodyDocument::Recipe);
    const Bytes family = Replace(View(Family), "\"schema\": 1", "\"schema\": 2");
    CheckRejected(View(family), View(Shape), View(Targets), View(recipe), GenerationStatus::InvalidInput);
    CHECK(report.Document == HumanBodyDocument::Family);
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    CHECK(report.Issue == HumanBodyIssue::None);
}

// A one-triangle family with the twelve limb guides the body measures, all at the triangle's apex height.
constexpr std::string_view TRIANGLE =
    R"({"positions":[[-1,0,0],[1,0,0],[0,2,0]],"triangles":[[0,1,2]],"uv":[[0,0],[1,0],[0,1]]})";
constexpr std::string_view TRIANGLE_FAMILY = R"json({
  "schema":1,"family":"triangle","revision":1,"source":"test","sourceRevision":1,
  "attribution":"Ludus","license":"MIT","units":"m","material":"plain",
  "space":"right-handed +Y up +Z forward +X person-left",
  "rest":"A-pose, mesh to family identity, joint translations in family space, identity rotations",
  "sourceSha256":"ed687174fc9d01a10f8e92ffb6c44f9d0cb63c80b9d5f076c77fec37b589bf22",
  "positionsSha256":"f3ebf7a2dbce35ae0a41c2583160f3e158aefa79aea150a89ff1c1b63571c761",
  "trianglesSha256":"ad5dc1478de06a4c2728ea528bd9361a4b945e92a414bf4d180cedaaeaa5f4cc",
  "uvSha256":"b76a51d51658b8961adb4b08f1563f132b3152f68e705e85cb3b0047239de35a",
  "jointOrder":["root","left-shoulder","left-elbow","left-wrist","right-shoulder","right-elbow","right-wrist",
                "left-hip","left-knee","left-ankle","right-hip","right-knee","right-ankle"],
  "guides":{"root":{"parent":"","position":[0,0.5,0]},
    "left-shoulder":{"parent":"root","position":[0.1,0.5,0]},
    "left-elbow":{"parent":"left-shoulder","position":[0.2,0.5,0]},
    "left-wrist":{"parent":"left-elbow","position":[0.3,0.5,0]},
    "right-shoulder":{"parent":"root","position":[-0.1,0.5,0]},
    "right-elbow":{"parent":"right-shoulder","position":[-0.2,0.5,0]},
    "right-wrist":{"parent":"right-elbow","position":[-0.3,0.5,0]},
    "left-hip":{"parent":"root","position":[0.1,0.4,0]},
    "left-knee":{"parent":"left-hip","position":[0.1,0.3,0]},
    "left-ankle":{"parent":"left-knee","position":[0.1,0.2,0]},
    "right-hip":{"parent":"root","position":[-0.1,0.4,0]},
    "right-knee":{"parent":"right-hip","position":[-0.1,0.3,0]},
    "right-ankle":{"parent":"right-knee","position":[-0.1,0.2,0]}},
  "landmarks":{
    "crown":{"triangle":0,"weights":[0,0,1]},
    "sole":{"triangle":0,"weights":[0.5,0.5,0]},
    "left-shoulder":{"triangle":0,"weights":[0,0.5,0.5]},
    "right-shoulder":{"triangle":0,"weights":[0.5,0,0.5]},
    "left-eye":{"triangle":0,"weights":[0.05,0.15,0.8]},
    "right-eye":{"triangle":0,"weights":[0.15,0.05,0.8]}},
  "seams":{"neck":[0,1,2]},
  "anchors":{"scalp":"crown","left-eye":"left-eye","right-eye":"right-eye"}
})json";
// Each target lowers the apex by 1.5 m. Alone the triangle keeps a quarter of its area; together the apex passes
// below the base and the triangle turns over.
constexpr std::string_view DROP_TARGETS = R"({"schema":1,"shapes":{
  "drop-a":{"vertices":[2],"offsets":[[0,-1.5,0]],"guides":{}},
  "drop-b":{"vertices":[2],"offsets":[[0,-1.5,0]],"guides":{}}}})";
constexpr std::string_view DROP_BODY = R"({"schema":1,"body":"triangle/body","revision":1,"family":"triangle",
  "familyRevision":1,"trianglesSha256":"ad5dc1478de06a4c2728ea528bd9361a4b945e92a414bf4d180cedaaeaa5f4cc",
  "targetsSha256":"TARGETS","attribution":"Ludus","license":"MIT",
  "controlOrder":["a","b"],"controls":{"a":{"minimum":0,"maximum":1},"b":{"minimum":0,"maximum":1}},
  "targetOrder":["drop-a","drop-b"],
  "targets":{"drop-a":{"control":"a","response":[[0,0],[1,1]]},"drop-b":{"control":"b","response":[[0,0],[1,1]]}},
  "correctiveOrder":[],"correctives":{},"exclusions":[],"calibration":{},
  "girths":{"chest":[0,1,2],"waist":[0,1,2],"hip":[0,1,2]},
  "tolerances":{"maximumOffsetMetres":2,"minimumAreaRatio":0.2,"maximumAreaRatio":2,"minimumNormalAlignment":0.5,
    "maximumSeamStretch":1,"maximumGuideDriftMetres":5,"minimumBoneMetres":0,"measurementMetres":0.0001}})";

TEST_CASE("A pair that fails only in combination is diagnosed geometrically with a measured repair")
{
    Bytes digest;
    FormatDigest(ComputeGenerationDigest(Borrow(DROP_TARGETS)), digest);
    const Bytes body = Replace(DROP_BODY, "TARGETS", View(digest));
    BodyCook cook;
    const auto run = [&](std::string_view recipe) {
        return cook.Run(TRIANGLE_FAMILY, TRIANGLE, View(body), DROP_TARGETS, recipe);
    };
    REQUIRE(run(R"({"schema":1,"controls":{"a":1},"measurements":{}})") == GenerationStatus::Success);
    CHECK(Abs(cook.Body.Quality.MinimumAreaRatio - 0.25) <= 1e-12);
    CHECK(cook.Body.Measurements.Stature == 0.5);
    REQUIRE(run(R"({"schema":1,"controls":{"b":1},"measurements":{}})") == GenerationStatus::Success);
    const uint64 revision = cook.Coordinator.GetAcceptedRevision();

    REQUIRE(run(R"({"schema":1,"controls":{"a":1,"b":1},"measurements":{}})") == GenerationStatus::ConstraintFailed);
    CHECK(cook.Coordinator.GetAcceptedRevision() == revision);
    const HumanBodyReport& report = cook.Report;
    CHECK(report.Issue == HumanBodyIssue::InvertedTriangle);
    CHECK(report.Element == 0);
    CHECK(report.Value == -1);
    CHECK(report.Limit == 0.5);
    CHECK(report.FirstControl.View() == "a");
    CHECK(report.SecondControl.View() == "b");
    REQUIRE(report.HasRepair == true);
    CHECK(report.RepairControl.View() == "b");
    // The apex must stay at least 0.4 m above the base for 20% of the neutral area: 2 - 1.5 - 1.5 b >= 0.4.
    CHECK(report.RepairValue <= 1.0 / 15);
    CHECK(Abs(report.RepairValue - (1.0 / 15)) <= 1e-9);
    REQUIRE(run(R"({"schema":1,"controls":{"a":1,"b":0.066666},"measurements":{}})") == GenerationStatus::Success);
    REQUIRE(run(R"({"schema":1,"controls":{"a":1,"b":0.0667},"measurements":{}})") ==
            GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanBodyIssue::CollapsedTriangle);
}

// A second, separate triangle slides along -X through the first one's plane. Its near edge enters the first
// triangle when it has moved 1.5 m, at three quarters of the control.
constexpr std::string_view SLIDE_MESH = R"({"positions":[[-1,0,0],[1,0,0],[0,2,0],[2,1,-1],[2,1,1],[2.5,1.2,0]],)"
                                        R"("triangles":[[0,1,2],[3,4,5]],"uv":[[0,0],[1,0],[0,1],[0,0],[1,0],[0,1]]})";
constexpr std::string_view SLIDE_TARGETS = R"({"schema":1,"shapes":{
  "slide":{"vertices":[3,4,5],"offsets":[[-2,0,0],[-2,0,0],[-2,0,0]],"guides":{}}}})";
constexpr std::string_view SLIDE_BODY = R"({"schema":1,"body":"triangle/slide","revision":1,"family":"triangle",
  "familyRevision":1,"trianglesSha256":"TRIANGLES","targetsSha256":"TARGETS","attribution":"Ludus","license":"MIT",
  "controlOrder":["slide"],"controls":{"slide":{"minimum":0,"maximum":1}},
  "targetOrder":["slide"],"targets":{"slide":{"control":"slide","response":[[0,0],[1,1]]}},
  "correctiveOrder":[],"correctives":{},"exclusions":[],"calibration":{},
  "girths":{"chest":[0,1,2],"waist":[0,1,2],"hip":[0,1,2]},
  "tolerances":{"maximumOffsetMetres":3,"minimumAreaRatio":0.2,"maximumAreaRatio":2,"minimumNormalAlignment":0.5,
    "maximumSeamStretch":1,"maximumGuideDriftMetres":5,"minimumBoneMetres":0,"measurementMetres":0.0001}})";

Bytes FormatSha(ludus::foundation::BorrowedView<const uint8> bytes)
{
    Bytes text;
    FormatDigest(ComputeGenerationDigest(bytes), text);
    return text;
}

TEST_CASE("A shape that creates a new self-intersection is rejected at its first contact")
{
    GenerationByteWriter positions;
    for (float64 value : {-1.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 2.0, 0.0, 2.0, 1.0, -1.0, 2.0, 1.0, 1.0, 2.5, 1.2, 0.0})
    {
        positions.WriteUInt64(std::bit_cast<uint64>(value));
    }
    GenerationByteWriter triangles;
    for (uint32 index : {0U, 1U, 2U, 3U, 4U, 5U})
    {
        triangles.WriteUInt32(index);
    }
    GenerationByteWriter uv;
    for (float64 value : {0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 0.0, 0.0, 1.0})
    {
        uv.WriteUInt64(std::bit_cast<uint64>(value));
    }
    const Bytes trianglesSha = FormatSha(triangles.GetBytes());
    Bytes family = Replace(TRIANGLE_FAMILY,
                           "ed687174fc9d01a10f8e92ffb6c44f9d0cb63c80b9d5f076c77fec37b589bf22",
                           View(FormatSha(Borrow(SLIDE_MESH))));
    family = Replace(View(family),
                     "f3ebf7a2dbce35ae0a41c2583160f3e158aefa79aea150a89ff1c1b63571c761",
                     View(FormatSha(positions.GetBytes())));
    family =
        Replace(View(family), "ad5dc1478de06a4c2728ea528bd9361a4b945e92a414bf4d180cedaaeaa5f4cc", View(trianglesSha));
    family = Replace(View(family),
                     "b76a51d51658b8961adb4b08f1563f132b3152f68e705e85cb3b0047239de35a",
                     View(FormatSha(uv.GetBytes())));
    Bytes body = Replace(SLIDE_BODY, "TRIANGLES", View(trianglesSha));
    body = Replace(View(body), "TARGETS", View(FormatSha(Borrow(SLIDE_TARGETS))));
    BodyCook cook;
    const auto run = [&](std::string_view recipe) {
        return cook.Run(View(family), SLIDE_MESH, View(body), SLIDE_TARGETS, recipe);
    };
    REQUIRE(run(R"({"schema":1,"controls":{"slide":0.7},"measurements":{}})") == GenerationStatus::Success);
    CHECK(cook.Body.Quality.NewIntersections == 0);
    REQUIRE(run(R"({"schema":1,"controls":{"slide":1},"measurements":{}})") == GenerationStatus::ConstraintFailed);
    const HumanBodyReport& report = cook.Report;
    CHECK(report.Issue == HumanBodyIssue::SelfIntersection);
    CHECK(report.Element == 0);
    CHECK(report.OtherElement == 1);
    CHECK(report.FirstControl.View() == "slide");
    CHECK(report.SecondControl.Length == 0);
    REQUIRE(report.HasRepair == true);
    CHECK(report.RepairControl.View() == "slide");
    CHECK(report.RepairValue <= 0.75);
    CHECK(Abs(report.RepairValue - 0.75) <= 1e-9);
}
} // namespace
