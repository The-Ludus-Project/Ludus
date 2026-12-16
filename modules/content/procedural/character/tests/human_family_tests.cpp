#include <ludus/content/procedural/character/human_family.h>

#include <ludus/content/content.h>
#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <string_view>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::content::procedural;
using ludus::content::Bytes;
using ludus::content::ReadFile;
using ludus::content::Status;
using ludus::foundation::Array;
using ludus::foundation::math::Abs;
using ludus::foundation::math::Vector3d;

constexpr GenerationCacheLimits LIMITS{8, 8192};
constexpr usize TRACE_CAPACITY = 8;
constexpr ludus::foundation::float64 ERROR_METRES = 1e-9;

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
  "jointOrder":["root"],"guides":{"root":{"parent":"","position":[0,0,0]}},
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

struct Cook final
{
    MemoryGenerationCacheStore Store{LIMITS};
    GenerationCoordinator Coordinator{Store};
    GenerationTrace Trace{TRACE_CAPACITY};
    HumanInspection Inspection;

    GenerationStatus Run(std::string_view manifest, std::string_view mesh)
    {
        return TryCookHumanFamily({reinterpret_cast<const uint8*>(manifest.data()), manifest.size()},
                                  {reinterpret_cast<const uint8*>(mesh.data()), mesh.size()},
                                  Coordinator,
                                  Trace,
                                  Inspection);
    }

    void CheckRejected(std::string_view manifest, std::string_view mesh, GenerationStatus expected)
    {
        const GenerationDigest accepted = Coordinator.GetAccepted().Digest;
        const uint64 revision = Coordinator.GetAcceptedRevision();
        const HumanInspection previous = Inspection;
        REQUIRE(Run(manifest, mesh) == expected);
        CHECK(Coordinator.GetAcceptedRevision() == revision);
        CHECK(Coordinator.GetAccepted().Digest == accepted);
        CHECK(Inspection.Stature == previous.Stature);
        CHECK(Inspection.LeftEye == previous.LeftEye);
    }
};

TEST_CASE("A hand-measured triangle interpolates three weights in family space")
{
    Cook cook;
    REQUIRE(cook.Run(TRIANGLE_FAMILY, TRIANGLE) == GenerationStatus::Success);
    CHECK(cook.Inspection.Stature == 2);
    CHECK(cook.Inspection.ShoulderBreadth == 1);
    CHECK(Abs(cook.Inspection.LeftEye.X - 0.1) <= ERROR_METRES);
    CHECK(Abs(cook.Inspection.LeftEye.Y - 1.6) <= ERROR_METRES);
    CHECK(Abs(cook.Inspection.EyeSeparation - 0.2) <= ERROR_METRES);
}

TEST_CASE("A new source hash cannot authorize changed correspondence, connectivity or UVs")
{
    Cook cook;
    REQUIRE(cook.Run(TRIANGLE_FAMILY, TRIANGLE) == GenerationStatus::Success);
    const auto check =
        [&](std::string_view before, std::string_view after, GenerationStatus expected, std::string_view digest) {
            const Bytes mesh = Replace(TRIANGLE, before, after);
            const Bytes manifest =
                Replace(TRIANGLE_FAMILY, "ed687174fc9d01a10f8e92ffb6c44f9d0cb63c80b9d5f076c77fec37b589bf22", digest);
            cook.CheckRejected(manifest.String(), mesh.String(), expected);
        };
    check("[-1,0,0],[1,0,0]",
          "[1,0,0],[-1,0,0]",
          GenerationStatus::ConstraintFailed,
          "580d2dc4653450106e8786a6ff07553ac8b84ffbe76bd7d890b9f81d3d3f17b5");
    check("[0,1,2]",
          "[0,2,1]",
          GenerationStatus::ConstraintFailed,
          "9db95456aa17107d27e8c0fab86ea79ed41eb16c330e6b6c3c621a207a7b97f1");
    check("[0,1]]",
          "[1,1]]",
          GenerationStatus::ConstraintFailed,
          "d32de1fbbe2167758ef98e8bcba95ec9a6b4eb3029cf099c8ccf04d0087f1315");
    check("[0,1,2]",
          "[0,0,2]",
          GenerationStatus::InvalidInput,
          "5fee92f1f1a033fb938829b3eb5e8516d6caf1c45b9781632921b52ba925ed11");
}

struct NeutralFamily
{
    Bytes Manifest;
    Bytes Mesh;
    Cook Session;

    NeutralFamily()
    {
        REQUIRE(ReadFile(".", "family.json", MAX_HUMAN_MANIFEST_BYTES, Manifest) == Status::Ok);
        REQUIRE(ReadFile(".", "mesh.json", MAX_HUMAN_MESH_BYTES, Mesh) == Status::Ok);
        REQUIRE(Session.Run(Manifest.String(), Mesh.String()) == GenerationStatus::Success);
    }
};

TEST_CASE_METHOD(NeutralFamily, "The neutral adult matches independent A-pose dimensions in metres")
{
    const HumanInspection& inspection = Session.Inspection;
    CHECK(inspection.Crown == Vector3d{0, 1.76, 0});
    CHECK(inspection.Sole == Vector3d{0.127, 0, 0.04});
    CHECK(inspection.LeftShoulder == Vector3d{0.2, 1.455, 0});
    CHECK(inspection.RightShoulder == Vector3d{-0.2, 1.455, 0});
    CHECK(Abs(inspection.LeftEye.X - 0.033) <= ERROR_METRES);
    CHECK(Abs(inspection.RightEye.X + 0.033) <= ERROR_METRES);
    CHECK(Abs(inspection.LeftEye.Y - 1.65) <= ERROR_METRES);
    CHECK(Abs(inspection.RightEye.Y - 1.65) <= ERROR_METRES);
    CHECK(Abs(inspection.LeftEye.Z - 0.10244975) <= ERROR_METRES);
    CHECK(Abs(inspection.RightEye.Z - 0.10244975) <= ERROR_METRES);
    CHECK(Abs(inspection.Stature - 1.76) <= ERROR_METRES);
    CHECK(Abs(inspection.ShoulderBreadth - 0.4) <= ERROR_METRES);
    CHECK(Abs(inspection.EyeSeparation - 0.066) <= ERROR_METRES);
}

TEST_CASE_METHOD(NeutralFamily, "Reordered family records replay byte-for-byte on a cold and warm cache")
{
    const GenerationManifest& accepted = Session.Coordinator.GetAccepted();
    const GenerationDigest digest = accepted.Digest;
    Array<uint8> original;
    REQUIRE(original.TryAddRange(accepted.Products[0].Bytes));
    const Bytes landmarks = Replace(Manifest.String(),
                                    R"("crown": {
      "triangle": 344,
      "weights": [0, 0, 1]
    },
    "sole": {
      "triangle": 516,
      "weights": [0, 0, 1]
    })",
                                    R"("sole":{"triangle":516,"weights":[0,0,1]},
    "crown":{"triangle": 344,
      "weights": [0, 0, 1]})");
    const Bytes reordered = Replace(landmarks.String(),
                                    R"("triangle": 344,
      "weights": [0, 0, 1])",
                                    R"("weights":[0,0,1],"triangle":344)");
    const Bytes shuffled = Replace(reordered.String(),
                                   R"("scalp": "crown",
    "left-eye": "left-eye")",
                                   R"("left-eye":"left-eye","scalp":"crown")");
    const auto replay = [&](Cook& inoutCook, GenerationStageOutcome expected) {
        inoutCook.Trace.Clear();
        REQUIRE(inoutCook.Run(shuffled.String(), Mesh.String()) == GenerationStatus::Success);
        REQUIRE(inoutCook.Trace.GetRecords().GetSize() == 1);
        CHECK(inoutCook.Trace.GetRecords()[0].Outcome == expected);
        const GenerationManifest& result = inoutCook.Coordinator.GetAccepted();
        CHECK(result.Digest == digest);
        const Array<uint8>& bytes = result.Products[0].Bytes;
        REQUIRE(bytes.GetSize() == original.GetSize());
        for (usize i = 0; i < original.GetSize(); ++i)
        {
            REQUIRE(bytes[i] == original[i]);
        }
    };
    Cook cold;
    replay(cold, GenerationStageOutcome::Executed);
    replay(Session, GenerationStageOutcome::CacheHit);
}

TEST_CASE_METHOD(NeutralFamily, "Invalid family edits preserve the last accepted human and report")
{
    const auto reject = [&](std::string_view before,
                            std::string_view after,
                            GenerationStatus expected = GenerationStatus::InvalidInput) {
        const Bytes changed = Replace(Manifest.String(), before, after);
        Session.CheckRejected(changed.String(), Mesh.String(), expected);
    };
    reject("\"schema\": 1", "\"schema\": 2");
    reject("\"units\": \"m\"", "\"units\": \"cm\"");
    reject("\"license\"", "\"unknown\"");
    reject("\"crown\":", "\"sole\":");
    reject("\"spine\",", "\"pelvis\",");
    reject("\"parent\": \"pelvis\"", "\"parent\": \"spine\"");
    reject("\"scalp\": \"crown\"", "\"scalp\": \"unknown\"");
    reject("106, 107", "106, 108");
    reject("106, 107", "0, 107", GenerationStatus::ConstraintFailed);
    reject("0.25, 0, 0.75", "-0.25, 0, 1.25");
    reject("0.25, 0, 0.75", "0.25, 0, 0.74");
    reject("0.25, 0, 0.75", "0.25, NaN, 0.75");
    reject("\"triangle\": 344", "\"triangle\": 1000");
    reject("\"triangle\": 156", "\"triangle\": 168", GenerationStatus::ConstraintFailed);
    const Bytes stale = Replace(Mesh.String(), "0.0835", "0.0836");
    Session.CheckRejected(Manifest.String(), stale.String(), GenerationStatus::ConstraintFailed);
    Bytes oversized;
    REQUIRE(oversized.Resize(MAX_HUMAN_MESH_BYTES + 1));
    Session.CheckRejected(Manifest.String(), oversized.String(), GenerationStatus::CapacityExceeded);
    Session.CheckRejected(oversized.String(), Mesh.String(), GenerationStatus::CapacityExceeded);
    REQUIRE(Session.Run(Manifest.String(), Mesh.String()) == GenerationStatus::Success);
}
} // namespace
