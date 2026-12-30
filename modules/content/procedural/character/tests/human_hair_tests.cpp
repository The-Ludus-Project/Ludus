#include <ludus/content/procedural/character/human_hair.h>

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
using ludus::content::ResourcePath;
using ludus::content::Status;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::StaticArray;
using namespace ludus::foundation::math;

constexpr GenerationCacheLimits FACE_LIMITS{4, usize{1} << 20U};
constexpr GenerationCacheLimits HAIR_LIMITS{32, usize{16} << 20U};
/// In plan order: one fit per region, one check per region, the texture and the definition.
constexpr usize STAGE_COUNT = 10;
constexpr usize TRACE_CAPACITY = 10;
constexpr usize COMPONENTS = 3;
constexpr usize RGBA = 4;
/// Region indices in HumanHairRegion order.
constexpr usize SCALP = 0;
constexpr usize LASHES = 2;
constexpr usize FACIAL_HAIR = 3;
/// Float32 positions round the binary64 placement to less than this.
constexpr float64 POSITION_METRES = 1e-6;

using Outcomes = StaticArray<GenerationStageOutcome, STAGE_COUNT>;
using Meshes = StaticArray<HumanHairMesh, HUMAN_HAIR_REGION_COUNT>;
constexpr GenerationStageOutcome HIT = GenerationStageOutcome::CacheHit;
constexpr GenerationStageOutcome RAN = GenerationStageOutcome::Executed;

Bytes Load(std::string_view path)
{
    Bytes bytes;
    INFO(path);
    REQUIRE(ReadFile(".", path, MAX_HUMAN_HAIR_PART_BYTES, bytes) == Status::Ok);
    return bytes;
}

Bytes LoadHairstyle(std::string_view name)
{
    return Load(View(Replace("hairstyles/NAME.json", "NAME", name)));
}

Vector3d ReadPoint(const Array<float32>& values, usize index)
{
    return {static_cast<float64>(values[index * COMPONENTS]),
            static_cast<float64>(values[(index * COMPONENTS) + 1]),
            static_cast<float64>(values[(index * COMPONENTS) + 2])};
}

/// The committed fixture, an accepted face and one hair coordinator.
struct GeneratedHair
{
    Bytes Family = Load("family.json");
    Bytes Mesh = Load("mesh.json");
    Bytes FaceManifest = Load("face.json");
    Bytes Targets = Load("face-targets.json");
    Bytes FaceRecipe = Load("faces/a.json");
    Bytes Surface = Load("surface.json");
    Bytes Layout = Load("surface-mesh.json");
    Bytes Library = Load("hair.json");
    Array<ResourcePath> Names;
    Array<Bytes> FileBytes;
    Array<HumanHairFile> Files;
    MemoryGenerationCacheStore FaceStore{FACE_LIMITS};
    GenerationCoordinator FaceCoordinator{FaceStore};
    HumanFace Face;
    MemoryGenerationCacheStore Store{HAIR_LIMITS};
    GenerationCoordinator Coordinator{Store};
    GenerationTrace Trace{TRACE_CAPACITY};
    HumanHair Hair;
    HumanHairReport Report;

    GeneratedHair()
    {
        REQUIRE(TryListHumanHairFiles(Borrow(View(Library)), Names, Report) == GenerationStatus::Success);
        REQUIRE(FileBytes.TryResize(Names.GetSize()));
        for (usize i = 0; i < Names.GetSize(); ++i)
        {
            FileBytes[i] = Load(Names[i].View());
            REQUIRE(Files.TryAdd({Names[i].View(), Borrow(View(FileBytes[i]))}));
        }
        CookFace();
    }

    [[nodiscard]] HumanFaceInputs GetFaceInputs() const
    {
        return {Borrow(View(Family)),
                Borrow(View(Mesh)),
                Borrow(View(FaceManifest)),
                Borrow(View(Targets)),
                Borrow(View(FaceRecipe))};
    }

    void CookFace()
    {
        GenerationTrace trace{TRACE_CAPACITY};
        HumanFaceReport report;
        REQUIRE(TryCookHumanFace(GetFaceInputs(), FaceCoordinator, trace, Face, report) == GenerationStatus::Success);
    }

    void UseFace(std::string_view path)
    {
        FaceRecipe = Load(path);
        CookFace();
    }

    [[nodiscard]] HumanHairInputs GetInputs(std::string_view recipe) const
    {
        return {GetFaceInputs(),
                Borrow(View(Surface)),
                Borrow(View(Layout)),
                Borrow(View(Library)),
                {Files.GetData(), Files.GetSize()},
                Borrow(recipe)};
    }

    GenerationStatus Run(const HumanHairInputs& inputs)
    {
        Trace.Clear();
        const GenerationStatus status = TryCookHumanHair(inputs, Face, Coordinator, Trace, Hair, Report);
        UNSCOPED_INFO("status " << static_cast<int>(status) << ", issue " << static_cast<int>(Report.Issue)
                                << ", document " << static_cast<int>(Report.Document) << ", region "
                                << static_cast<int>(Report.Region) << ", style " << Report.Style.View() << ", pose "
                                << Report.Pose.View() << ", card " << Report.Card << " row " << Report.Row << ", value "
                                << Report.Value << ", limit " << Report.Limit << ", file " << Report.File.View());
        return status;
    }

    GenerationStatus Run(std::string_view recipe)
    {
        return Run(GetInputs(recipe));
    }

    void CheckOutcomes(const Outcomes& expected) const
    {
        REQUIRE(Trace.GetRecords().GetSize() == STAGE_COUNT);
        for (usize i = 0; i < STAGE_COUNT; ++i)
        {
            INFO("stage index " << i);
            CHECK(Trace.GetRecords()[i].Outcome == expected[i]);
        }
    }

    /// Run a recipe that must fail twice with one report, and check that the accepted hair survives both attempts.
    void CheckRejected(std::string_view recipe, GenerationStatus status, HumanHairIssue issue)
    {
        const uint64 revision = Coordinator.GetAcceptedRevision();
        const GenerationDigest digest = Coordinator.GetAccepted().Digest;
        const HumanHair saved = Hair;
        HumanHairReport first;
        for (usize attempt = 0; attempt < 2; ++attempt)
        {
            CHECK(Run(recipe) == status);
            CHECK(Report.Issue == issue);
            CHECK(Coordinator.GetAcceptedRevision() == revision);
            CHECK(Coordinator.GetAccepted().Digest == digest);
            CHECK(Hair.Definition == saved.Definition);
            CHECK(Hair.Regions[SCALP].Style.View() == saved.Regions[SCALP].Style.View());
            if (attempt == 0)
            {
                first = Report;
            }
        }
        CHECK(Report.Card == first.Card);
        CHECK(Report.Row == first.Row);
        CHECK(Report.Value == first.Value);
        CHECK(Report.RepairStyle.View() == first.RepairStyle.View());
        CHECK(Report.RepairHairline.View() == first.RepairHairline.View());
    }

    /// Replace text in a supplied file and record its new digest in the library.
    void EditFile(usize index, std::string_view before, std::string_view after)
    {
        const Bytes digest = FormatSha(Files[index].Bytes);
        FileBytes[index] = Replace(View(FileBytes[index]), before, after);
        Files[index].Bytes = Borrow(View(FileBytes[index]));
        Library = Replace(View(Library), View(digest), View(FormatSha(Files[index].Bytes)));
    }

    [[nodiscard]] Meshes ReadMeshes() const
    {
        Meshes meshes;
        for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
        {
            REQUIRE(TryReadHumanHairMesh(Coordinator.GetAccepted(), static_cast<HumanHairRegion>(i), meshes[i]));
        }
        return meshes;
    }

    [[nodiscard]] Meshes Pose(const Bytes& recipe, std::string_view pose)
    {
        Meshes meshes;
        const Bytes bytes = Load(pose);
        INFO(pose);
        REQUIRE(TryPoseHumanHair(GetInputs(View(recipe)), Borrow(View(bytes)), Face, meshes, Report) ==
                GenerationStatus::Success);
        return meshes;
    }

    /// The H3 skin mesh in an expression: the surface a viewer sees, built by the appearance path.
    [[nodiscard]] HumanSlotMesh PoseSkin(std::string_view pose) const
    {
        Array<ResourcePath> names;
        HumanAppearanceReport report;
        REQUIRE(TryListHumanMaps(Borrow(View(Surface)), names, report) == GenerationStatus::Success);
        Array<Bytes> mapBytes;
        Array<HumanMapInput> maps;
        REQUIRE(mapBytes.TryResize(names.GetSize()));
        for (usize i = 0; i < names.GetSize(); ++i)
        {
            REQUIRE(ReadFile(".", names[i].View(), MAX_HUMAN_MAP_BYTES, mapBytes[i]) == Status::Ok);
            REQUIRE(maps.TryAdd({names[i].View(), Borrow(View(mapBytes[i]))}));
        }
        const Bytes recipe = Load("appearances/plain.json");
        const Bytes poseBytes = Load(pose);
        StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT> slots;
        REQUIRE(TryPoseHumanAppearance({GetFaceInputs(),
                                        Borrow(View(Surface)),
                                        Borrow(View(Layout)),
                                        {maps.GetData(), maps.GetSize()},
                                        Borrow(View(recipe))},
                                       Borrow(View(poseBytes)),
                                       Face,
                                       slots,
                                       report) == GenerationStatus::Success);
        return slots[static_cast<usize>(HumanSlot::Skin)];
    }
};

/// The generalized winding number of the skin about a point: near one inside the head and near zero outside, even with
/// the open neck. It shares no code with the pseudonormal test of the cook.
float64 MeasureWinding(const HumanSlotMesh& skin, Vector3d query)
{
    // Thanks to A. Van Oosterom and J. Strackee, "The Solid Angle of a Plane Triangle", IEEE Transactions on Biomedical
    // Engineering BME-30(2), 1983, pp. 125-126, https://doi.org/10.1109/TBME.1983.325207, for the angle of one face.
    float64 total = 0;
    for (usize i = 0; i < skin.Indices.GetSize(); i += COMPONENTS)
    {
        const Vector3d a = ReadPoint(skin.Positions, skin.Indices[i]) - query;
        const Vector3d b = ReadPoint(skin.Positions, skin.Indices[i + 1]) - query;
        const Vector3d c = ReadPoint(skin.Positions, skin.Indices[i + 2]) - query;
        const float64 lengthA = Length(a);
        const float64 lengthB = Length(b);
        const float64 lengthC = Length(c);
        const float64 denominator =
            (lengthA * lengthB * lengthC) + (Dot(a, b) * lengthC) + (Dot(b, c) * lengthA) + (Dot(c, a) * lengthB);
        total += 2 * Atan2(Dot(a, Cross(b, c)), denominator);
    }
    return total / (4 * kPi);
}

/// Distance to a dense sampling of the skin: never below the true distance and at most SAMPLE_METRES above it.
constexpr float64 SAMPLE_METRES = 0.0015;
float64 MeasureSampledDistance(const HumanSlotMesh& skin, Vector3d query)
{
    constexpr usize STEPS = 16;
    float64 best = 1;
    for (usize i = 0; i < skin.Indices.GetSize(); i += COMPONENTS)
    {
        const Vector3d a = ReadPoint(skin.Positions, skin.Indices[i]);
        const Vector3d b = ReadPoint(skin.Positions, skin.Indices[i + 1]);
        const Vector3d c = ReadPoint(skin.Positions, skin.Indices[i + 2]);
        if (Length(a - query) - Length(b - a) - Length(c - a) > best)
        {
            continue;
        }
        for (usize u = 0; u <= STEPS; ++u)
        {
            for (usize v = 0; u + v <= STEPS; ++v)
            {
                const Vector3d point =
                    a + ((b - a) * (static_cast<float64>(u) / STEPS)) + ((c - a) * (static_cast<float64>(v) / STEPS));
                best = Min(best, Length(point - query));
            }
        }
    }
    return best;
}

/// Every root is checked, and one vertex in this many; the stride shares no factor with the fixture cards' vertex
/// counts.
constexpr usize VERTEX_STRIDE = 11;

/// Check roots and clearance of fitted meshes against the H3 skin.
void CheckClearance(const Meshes& meshes, const HumanSlotMesh& skin, const HumanHair& hair)
{
    for (usize region = 0; region < HUMAN_HAIR_REGION_COUNT; ++region)
    {
        const HumanHairMesh& mesh = meshes[region];
        const HumanHairLimits& limits = hair.Regions[region].Limits;
        INFO("region " << region);
        for (const HumanHairCard& card : mesh.Cards)
        {
            const usize corner = usize{card.SkinTriangle} * COMPONENTS;
            const Vector3d root = (ReadPoint(skin.Positions, skin.Indices[corner]) * card.Weights.X) +
                                  (ReadPoint(skin.Positions, skin.Indices[corner + 1]) * card.Weights.Y) +
                                  (ReadPoint(skin.Positions, skin.Indices[corner + 2]) * card.Weights.Z);
            REQUIRE(Length(card.Root - root) <= POSITION_METRES);
            REQUIRE(Abs(Dot(Cross(card.AxisX, card.AxisY), card.AxisZ) - 1) <= POSITION_METRES);
        }
        float64 deepest = 0;
        for (usize vertex = 0; vertex < mesh.Mesh.Positions.GetSize() / COMPONENTS; vertex += VERTEX_STRIDE)
        {
            const Vector3d point = ReadPoint(mesh.Mesh.Positions, vertex) + mesh.Mesh.Origin;
            if (MeasureWinding(skin, point) > 0.5)
            {
                deepest = Max(deepest, MeasureSampledDistance(skin, point));
            }
        }
        CHECK(deepest <= Max(limits.RootPenetration, limits.CardPenetration) + SAMPLE_METRES);
    }
}

/// Mean height of a mesh's vertices.
float64 MeasureHeight(const HumanHairMesh& mesh)
{
    float64 total = 0;
    const usize count = mesh.Mesh.Positions.GetSize() / COMPONENTS;
    for (usize i = 0; i < count; ++i)
    {
        total += ReadPoint(mesh.Mesh.Positions, i).Y + mesh.Mesh.Origin.Y;
    }
    return total / static_cast<float64>(count);
}

bool AreMeshesEqual(const HumanHairMesh& first, const HumanHairMesh& second)
{
    bool isEqual = first.Mesh.Positions.GetSize() == second.Mesh.Positions.GetSize();
    for (usize i = 0; isEqual == true && i < first.Mesh.Positions.GetSize(); ++i)
    {
        isEqual = first.Mesh.Positions[i] == second.Mesh.Positions[i];
    }
    return isEqual;
}
} // namespace

TEST_CASE_METHOD(GeneratedHair,
                 "Two hairstyles and an optional beard fit two heads through a blink and an open jaw",
                 "[hair]")
{
    for (std::string_view face : {"faces/a.json", "faces/b.json"})
    {
        UseFace(face);
        for (std::string_view style : {"cropped-beard", "bob"})
        {
            INFO(face << " " << style);
            const Bytes recipe = LoadHairstyle(style);
            REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
            CHECK(Report.Issue == HumanHairIssue::None);
            CHECK(Hair.FacePositions == Face.Positions);
            for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
            {
                const HumanHairAssignment& region = Hair.Regions[i];
                INFO("region " << i);
                CHECK(region.IsExcluded == (style == "bob" && i == FACIAL_HAIR));
                if (region.IsExcluded == true)
                {
                    CHECK(region.CardCount == 0);
                    CHECK(region.FitCount == 0);
                    continue;
                }
                CHECK(region.CardCount > 0);
                REQUIRE(region.FitCount == 3);
                CHECK(region.Fits[1].Pose.View() == "blink");
                CHECK(region.Fits[2].Pose.View() == "jaw-open");
                for (usize fit = 0; fit < region.FitCount; ++fit)
                {
                    const HumanHairFit& measured = region.Fits[fit];
                    CHECK(measured.RootGap <= region.Limits.RootGap);
                    CHECK(measured.RootPenetration <= region.Limits.RootPenetration);
                    CHECK(measured.CardPenetration <= region.Limits.CardPenetration);
                    CHECK(measured.EyePenetration <= region.Limits.EyePenetration);
                    for (float64 reach : measured.Silhouette)
                    {
                        CHECK(reach <= region.Limits.Silhouette);
                    }
                }
            }
            CheckClearance(ReadMeshes(), PoseSkin("poses/neutral.json"), Hair);
            CheckClearance(Pose(recipe, "poses/blink.json"), PoseSkin("poses/blink.json"), Hair);
            CheckClearance(Pose(recipe, "poses/jaw-open.json"), PoseSkin("poses/jaw-open.json"), Hair);
        }
    }
}

TEST_CASE_METHOD(GeneratedHair, "A full beard fits every committed face with the lips closed", "[hair]")
{
    // At the corner of the mouth, the closed lips are two sheets that touch in an edge. The normals of one sheet alone
    // put the end of a card there under the skin, although it stands 7.5 mm off it.
    const Bytes authored = LoadHairstyle("cropped-beard");
    const Bytes recipe = Replace(View(authored), "short-beard", "full-beard");
    for (std::string_view face : {"faces/neutral.json", "faces/a.json", "faces/b.json", "faces/asymmetric.json"})
    {
        INFO(face);
        UseFace(face);
        REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
        CHECK(Hair.Regions[FACIAL_HAIR].Style.View() == "full-beard");
        CheckClearance(ReadMeshes(), PoseSkin("poses/neutral.json"), Hair);
    }
}

TEST_CASE_METHOD(GeneratedHair, "Lashes follow a blink, a beard follows the jaw and scalp hair stays put", "[hair]")
{
    const Bytes recipe = LoadHairstyle("cropped-beard");
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    const GenerationDigest digest = Coordinator.GetAccepted().Digest;
    const Meshes accepted = ReadMeshes();
    const Meshes rest = Pose(recipe, "poses/neutral.json");
    const Meshes blink = Pose(recipe, "poses/blink.json");
    const Meshes jaw = Pose(recipe, "poses/jaw-open.json");
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        INFO("region " << i);
        CHECK(AreMeshesEqual(rest[i], accepted[i]) == true);
        CHECK(AreMeshesEqual(blink[i], accepted[i]) == (i != LASHES));
        CHECK(AreMeshesEqual(jaw[i], accepted[i]) == (i != FACIAL_HAIR));
    }
    // A closing lid turns the lashes down; the opening jaw lowers the beard on average, with the moustache still.
    constexpr float64 LASH_DROP_METRES = 0.002;
    constexpr float64 BEARD_DROP_METRES = 0.001;
    CHECK(MeasureHeight(rest[LASHES]) - MeasureHeight(blink[LASHES]) > LASH_DROP_METRES);
    CHECK(MeasureHeight(rest[FACIAL_HAIR]) - MeasureHeight(jaw[FACIAL_HAIR]) > BEARD_DROP_METRES);
    for (usize i = 0; i < rest[LASHES].Cards.GetSize(); ++i)
    {
        const HumanHairCard& open = rest[LASHES].Cards[i];
        const HumanHairCard& closed = blink[LASHES].Cards[i];
        CHECK(open.Frame != HumanHairFrame::Surface);
        CHECK(closed.SkinTriangle == open.SkinTriangle);
        CHECK(closed.AxisX.Y < open.AxisX.Y);
    }
    CHECK(Coordinator.GetAccepted().Digest == digest);

    // An invalid expression reports the face repair and leaves the meshes alone.
    Meshes untouched = Pose(recipe, "poses/jaw-open.json");
    CHECK(TryPoseHumanHair(GetInputs(View(recipe)),
                           Borrow(R"({"schema":1,"expressions":{"blink":1.5}})"),
                           Face,
                           untouched,
                           Report) == GenerationStatus::InvalidInput);
    CHECK(Report.Issue == HumanHairIssue::InvalidAppearance);
    CHECK(Report.Appearance.Face.Issue == HumanFaceIssue::ExpressionOutOfRange);
    CHECK(Report.Appearance.Face.RepairValue == 1);
    CHECK(AreMeshesEqual(untouched[FACIAL_HAIR], jaw[FACIAL_HAIR]) == true);
}

TEST_CASE_METHOD(GeneratedHair,
                 "A dye edit reuses the fitted geometry and a jaw edit refits only what it moves",
                 "[hair]")
{
    const Bytes brown = LoadHairstyle("cropped-beard");
    REQUIRE(Run(View(brown)) == GenerationStatus::Success);
    CheckOutcomes({{RAN, RAN, RAN, RAN, RAN, RAN, RAN, RAN, RAN, RAN}});
    const HumanHair saved = Hair;
    const Meshes before = ReadMeshes();
    REQUIRE(Run(View(LoadHairstyle("cropped-beard-grey"))) == GenerationStatus::Success);
    CheckOutcomes({{HIT, HIT, HIT, HIT, HIT, HIT, HIT, HIT, HIT, RAN}});
    CHECK(Hair.Definition != saved.Definition);
    CHECK(Hair.Texture == saved.Texture);
    CHECK(Hair.Regions[SCALP].Dye.View() == "grey");
    CHECK(Hair.Regions[LASHES].Dye.View() == "black");
    CHECK(Hair.Regions[SCALP].BaseColor.X != saved.Regions[SCALP].BaseColor.X);
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        CHECK(Hair.Regions[i].Mesh == saved.Regions[i].Mesh);
    }

    // Locking a style is a recorded choice, not a new fit.
    const Bytes locked = Replace(View(brown), "\"locked\": false", "\"locked\": true");
    REQUIRE(Run(View(locked)) == GenerationStatus::Success);
    CheckOutcomes({{HIT, HIT, HIT, HIT, HIT, HIT, HIT, HIT, HIT, RAN}});
    CHECK(Hair.Regions[SCALP].IsLocked == true);

    // A wider jaw refits the beard, and every region is measured against the new skin.
    FaceRecipe = Replace(View(FaceRecipe), "\"jaw-width\": -0.5", "\"jaw-width\": 0.5");
    CookFace();
    REQUIRE(Run(View(locked)) == GenerationStatus::Success);
    CheckOutcomes({{HIT, HIT, HIT, RAN, RAN, RAN, RAN, RAN, HIT, RAN}});
    CHECK(Hair.Regions[SCALP].Mesh == saved.Regions[SCALP].Mesh);
    CHECK(Hair.Regions[FACIAL_HAIR].Mesh != saved.Regions[FACIAL_HAIR].Mesh);
    CHECK(Hair.Regions[FACIAL_HAIR].Style.View() == "short-beard");
    const Meshes after = ReadMeshes();
    REQUIRE(after[FACIAL_HAIR].Cards.GetSize() == before[FACIAL_HAIR].Cards.GetSize());
    float64 farthest = 0;
    for (usize i = 0; i < after[FACIAL_HAIR].Cards.GetSize(); ++i)
    {
        const HumanHairCard& moved = after[FACIAL_HAIR].Cards[i];
        const HumanHairCard& original = before[FACIAL_HAIR].Cards[i];
        CHECK(moved.SkinTriangle == original.SkinTriangle);
        farthest = Max(farthest, Length(moved.Root - original.Root));
    }
    constexpr float64 MOVED_METRES = 0.003;
    CHECK(farthest > MOVED_METRES);
    CheckClearance(after, PoseSkin("poses/neutral.json"), Hair);
}

TEST_CASE_METHOD(GeneratedHair, "An incompatible hairline is diagnosed without dropping a locked style", "[hair]")
{
    REQUIRE(Run(View(LoadHairstyle("bob"))) == GenerationStatus::Success);
    const Bytes receding = LoadHairstyle("receding-bob");
    CheckRejected(View(receding), GenerationStatus::ConstraintFailed, HumanHairIssue::IncompatibleHairline);
    CHECK(Report.Document == HumanHairDocument::Recipe);
    CHECK(Report.Region == HumanHairRegion::Scalp);
    CHECK(Report.Style.View() == "bob");
    CHECK(Report.IsLocked == true);
    CHECK(Report.Hairline.View() == "receding");
    CHECK(Report.Coverage.View() == "temples");
    CHECK(Report.RepairHairline.View() == "full");
    CHECK(Report.RepairStyle.View().empty() == true);
    CHECK(Hair.Regions[SCALP].Style.View() == "bob");
    CHECK(Trace.GetRecords().GetSize() == 0);

    // The offered hairline keeps the locked style.
    REQUIRE(Run(View(Replace(View(receding), "\"receding\"", "\"full\""))) == GenerationStatus::Success);
    CHECK(Hair.Regions[SCALP].Style.View() == "bob");

    // An unlocked style may be replaced instead, and the offered one fits.
    const Bytes unlocked = Replace(View(receding), "\"locked\": true", "\"locked\": false");
    CheckRejected(View(unlocked), GenerationStatus::ConstraintFailed, HumanHairIssue::IncompatibleHairline);
    CHECK(Report.IsLocked == false);
    REQUIRE(Report.RepairStyle.View() == "cropped");
    REQUIRE(Run(View(Replace(View(unlocked), "\"bob\"", "\"cropped\""))) == GenerationStatus::Success);
    CHECK(Hair.Hairline.View() == "receding");
}

TEST_CASE_METHOD(GeneratedHair, "Conflicting styles offer to replace only an unlocked one", "[hair]")
{
    REQUIRE(Run(View(LoadHairstyle("cropped-beard"))) == GenerationStatus::Success);
    const Bytes both = Replace(View(LoadHairstyle("bob")),
                               "{\"excluded\": true}",
                               R"({"style": "full-beard", "fitRevision": 1, "locked": false, "dye": "auburn"})");
    CheckRejected(View(both), GenerationStatus::ConstraintFailed, HumanHairIssue::ConflictingStyles);
    CHECK(Report.Region == HumanHairRegion::FacialHair);
    CHECK(Report.Style.View() == "full-beard");
    CHECK(Report.OtherRegion == HumanHairRegion::Scalp);
    CHECK(Report.OtherStyle.View() == "bob");
    REQUIRE(Report.RepairStyle.View() == "short-beard");
    CHECK(Run(View(Replace(View(both), "full-beard", "short-beard"))) == GenerationStatus::Success);

    const std::string_view beard = R"("full-beard", "fitRevision": 1, "locked": false)";
    const std::string_view lockedBeard = R"("full-beard", "fitRevision": 1, "locked": true)";
    const Bytes bothLocked = Replace(View(both), beard, lockedBeard);
    CheckRejected(View(bothLocked), GenerationStatus::ConstraintFailed, HumanHairIssue::ConflictingStyles);
    CHECK(Report.IsLocked == true);
    CHECK(Report.RepairStyle.View().empty() == true);
    const Bytes beardLocked = Replace(View(bothLocked), "\"locked\": true", "\"locked\": false");
    CheckRejected(View(beardLocked), GenerationStatus::ConstraintFailed, HumanHairIssue::ConflictingStyles);
    CHECK(Report.Region == HumanHairRegion::Scalp);
    CHECK(Report.Style.View() == "bob");
    CHECK(Report.OtherStyle.View() == "full-beard");
    CHECK(Report.RepairStyle.View() == "cropped");
}

TEST_CASE_METHOD(GeneratedHair, "Accepted hair replays byte for byte and keeps explicit exclusions", "[hair]")
{
    const Bytes recipe = LoadHairstyle("bob");
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    const GenerationDigest digest = Coordinator.GetAccepted().Digest;
    CHECK(Hair.Regions[FACIAL_HAIR].IsExcluded == true);
    CHECK(Hair.Regions[FACIAL_HAIR].Style.View().empty() == true);
    const Meshes meshes = ReadMeshes();
    CHECK(meshes[FACIAL_HAIR].Cards.IsEmpty() == true);
    CHECK(meshes[FACIAL_HAIR].Mesh.Positions.IsEmpty() == true);
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        CHECK(meshes[i].Cards.GetSize() == Hair.Regions[i].CardCount);
        CHECK(meshes[i].Mesh.Positions.GetSize() == usize{Hair.Regions[i].VertexCount} * COMPONENTS);
        CHECK(meshes[i].Mesh.Indices.GetSize() == usize{Hair.Regions[i].TriangleCount} * COMPONENTS);
    }

    MemoryGenerationCacheStore coldStore(HAIR_LIMITS);
    GenerationCoordinator cold(coldStore);
    GenerationTrace trace(TRACE_CAPACITY);
    HumanHair replayed;
    REQUIRE(TryCookHumanHair(GetInputs(View(recipe)), Face, cold, trace, replayed, Report) ==
            GenerationStatus::Success);
    CHECK(cold.GetAccepted().Digest == digest);
    CHECK(replayed.Definition == Hair.Definition);

    // Replaying after a failure and after another recipe reproduces the accepted manifest from the cache.
    CheckRejected(View(LoadHairstyle("receding-bob")),
                  GenerationStatus::ConstraintFailed,
                  HumanHairIssue::IncompatibleHairline);
    REQUIRE(Run(View(LoadHairstyle("cropped-beard"))) == GenerationStatus::Success);
    CHECK(Coordinator.GetAccepted().Digest != digest);
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    CHECK(Coordinator.GetAccepted().Digest == digest);
    CheckOutcomes({{HIT, HIT, HIT, HIT, HIT, HIT, HIT, HIT, HIT, HIT}});

    // Bare regions still have to be a decision: every region may be excluded, none may be missing.
    const std::string_view excluded =
        R"({"schema":1,"hairline":"full","scalp":{"excluded":true},"brows":)"
        R"({"excluded":true},"lashes":{"excluded":true},"facial-hair":{"excluded":true}})";
    REQUIRE(Run(excluded) == GenerationStatus::Success);
    for (const HumanHairAssignment& region : Hair.Regions)
    {
        CHECK(region.IsExcluded == true);
        CHECK(region.CardCount == 0);
    }
    CheckRejected(View(Replace(excluded, R"("brows":{"excluded":true},)", "")),
                  GenerationStatus::InvalidInput,
                  HumanHairIssue::InvalidDocument);
    CheckRejected(View(Replace(excluded, R"("brows":{"excluded":true})", R"("brows":{"excluded":false})")),
                  GenerationStatus::InvalidInput,
                  HumanHairIssue::InvalidDocument);

    HumanHairTexture texture;
    REQUIRE(TryReadHumanHairTexture(Coordinator.GetAccepted(), texture));
    REQUIRE(texture.Texels.GetSize() == usize{texture.Size} * texture.Size * RGBA);
    usize opaque = 0;
    for (usize i = RGBA - 1; i < texture.Texels.GetSize(); i += RGBA)
    {
        opaque += static_cast<float64>(texture.Texels[i]) >= Hair.AlphaCutoff * 255 ? 1 : 0;
    }
    CHECK(opaque > texture.Texels.GetSize() / RGBA / 10);
    CHECK(opaque < texture.Texels.GetSize() / RGBA);
}

TEST_CASE_METHOD(GeneratedHair, "Invalid recipes and stale fits explain the repair", "[hair]")
{
    const Bytes recipe = LoadHairstyle("cropped-beard");
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    const auto reject =
        [&](std::string_view before, std::string_view after, GenerationStatus status, HumanHairIssue issue) {
            INFO(before << " -> " << after);
            CheckRejected(View(Replace(View(recipe), before, after)), status, issue);
            CHECK(Report.Document == HumanHairDocument::Recipe);
        };
    reject("\"cropped\"", "\"mohawk\"", GenerationStatus::InvalidInput, HumanHairIssue::UnknownStyle);
    CHECK(Report.Region == HumanHairRegion::Scalp);
    CHECK(Report.Style.View() == "mohawk");
    CHECK(Report.RepairStyle.View() == "cropped");
    reject("\"short-lashes\"", "\"fine-brows\"", GenerationStatus::InvalidInput, HumanHairIssue::UnknownStyle);
    CHECK(Report.Region == HumanHairRegion::Lashes);
    CHECK(Report.RepairStyle.View() == "short-lashes");
    reject("\"brown\"", "\"teal\"", GenerationStatus::InvalidInput, HumanHairIssue::UnknownDye);
    CHECK(Report.Dye.View() == "teal");
    CHECK(Report.RepairDye.View() == "black");
    reject("\"full\"", "\"widow\"", GenerationStatus::InvalidInput, HumanHairIssue::UnknownHairline);
    CHECK(Report.Hairline.View() == "widow");
    CHECK(Report.RepairHairline.View() == "full");
    reject("\"fitRevision\": 1", "\"fitRevision\": 4", GenerationStatus::ConstraintFailed, HumanHairIssue::StaleFit);
    CHECK(Report.Style.View() == "cropped");
    CHECK(Report.Value == 4);
    CHECK(Report.RepairRevision == 1);
    reject("\"schema\": 1", "\"schema\": 2", GenerationStatus::InvalidInput, HumanHairIssue::InvalidDocument);
    reject("\"locked\": false", "\"locked\": 0", GenerationStatus::InvalidInput, HumanHairIssue::InvalidDocument);
    Bytes oversized;
    REQUIRE(oversized.Resize(MAX_HUMAN_HAIR_RECIPE_BYTES + 1));
    CheckRejected(View(oversized), GenerationStatus::CapacityExceeded, HumanHairIssue::None);

    // The accepted face must be the one the inputs describe.
    const Bytes saved = Copy(View(FaceRecipe));
    FaceRecipe = Load("faces/b.json");
    CheckRejected(View(recipe), GenerationStatus::ConstraintFailed, HumanHairIssue::InvalidAppearance);
    CHECK(Report.Appearance.Face.Issue == HumanFaceIssue::IdentityMismatch);
    FaceRecipe = Copy(View(saved));
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
}

TEST_CASE_METHOD(GeneratedHair, "Stale libraries and missing or changed files keep the accepted hair", "[hair]")
{
    const Bytes recipe = LoadHairstyle("cropped-beard");
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    const Bytes original = Copy(View(Library));
    const auto rejectLibrary =
        [&](std::string_view before, std::string_view after, GenerationStatus status, HumanHairIssue issue) {
            INFO(before << " -> " << after);
            Library = Replace(View(original), before, after);
            CheckRejected(View(recipe), status, issue);
            Library = Copy(View(original));
        };
    const auto rejectDocument = [&](std::string_view before, std::string_view after) {
        rejectLibrary(before, after, GenerationStatus::InvalidInput, HumanHairIssue::InvalidDocument);
        CHECK(Report.Document == HumanHairDocument::Library);
    };
    rejectLibrary("\"faceRevision\": 1",
                  "\"faceRevision\": 2",
                  GenerationStatus::ConstraintFailed,
                  HumanHairIssue::StaleLibrary);
    rejectLibrary(View(FormatSha(Borrow(View(Layout)))),
                  NEUTRAL_POSITIONS,
                  GenerationStatus::ConstraintFailed,
                  HumanHairIssue::StaleLibrary);
    CHECK(Report.Document == HumanHairDocument::Library);
    rejectDocument("hair/cropped.json", "../cropped.json");
    rejectDocument("\"temples\": [540, 558]", "\"temples\": [540, 540]");
    rejectDocument("\"temples\": [540, 558]", "\"temples\": [540, 7999]");
    rejectDocument("\"conflicts\": [\"full-beard\"]", "\"conflicts\": []");
    rejectDocument("\"excludes\": [\"temples\"]", "\"excludes\": [\"ears\"]");
    rejectDocument("\"alphaCutoff\": 0.5", "\"alphaCutoff\": 1.5");
    rejectLibrary("\"encoding\": \"srgb\"",
                  "\"encoding\": \"linear\"",
                  GenerationStatus::ConstraintFailed,
                  HumanHairIssue::InvalidMap);
    CHECK(Report.File.View() == "maps/hair-shade.pgm");

    // Files the recipe does not use may be absent; the others are named.
    for (HumanHairFile& file : Files)
    {
        const std::string_view name = file.File;
        INFO(name);
        file.File = "other.json";
        const bool isUsed = name == "hair/cropped.json" || name == "hair/natural-brows.json" ||
                            name == "hair/short-lashes.json" || name == "hair/short-beard.json" ||
                            name.starts_with("maps/");
        if (isUsed == true)
        {
            CheckRejected(View(recipe), GenerationStatus::ConstraintFailed, HumanHairIssue::MissingFile);
            CHECK(Report.File.View() == name);
        }
        else
        {
            CHECK(Run(View(recipe)) == GenerationStatus::Success);
        }
        file.File = name;
    }

    // A changed part is refused until the library records it; an anchor outside the declared coverage never is.
    const BorrowedView<const uint8> saved = Files[0].Bytes;
    const Bytes changed = Replace(View(FileBytes[0]), "\"schema\": 1", "\"schema\":  1");
    REQUIRE(Files[0].File == "hair/cropped.json");
    Files[0].Bytes = Borrow(View(changed));
    CheckRejected(View(recipe), GenerationStatus::ConstraintFailed, HumanHairIssue::ChangedFile);
    CHECK(Report.Style.View() == "cropped");
    Files[0].Bytes = saved;
    EditFile(0, "[[", "[[1,1,0,0,0,0,1],[0,0,0,0.001,0,0],[0,0,0.01,0.001,0,0]],\n[[");
    CheckRejected(View(recipe), GenerationStatus::InvalidInput, HumanHairIssue::InvalidDocument);
    CHECK(Report.Document == HumanHairDocument::Part);
}

TEST_CASE_METHOD(GeneratedHair,
                 "Every authored limit rejects a worse fit, names the card and offers a style that fits",
                 "[hair]")
{
    const Bytes recipe = LoadHairstyle("cropped-beard");
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    const HumanHair accepted = Hair;
    const Bytes original = Copy(View(Library));
    const auto tighten = [&](std::string_view region, std::string_view field, HumanHairIssue issue) {
        // Zero the field of one region's tolerance record.
        const std::string_view library = View(original);
        const usize tolerances = library.find("\"tolerances\"");
        const usize record = library.find(region, tolerances);
        const usize value = library.find(field, record) + field.size() + 3;
        const usize end = library.find_first_of(",}", value);
        INFO(region << " " << field);
        Bytes edited;
        const std::string_view head = library.substr(0, value);
        const std::string_view tail = library.substr(end);
        REQUIRE(edited.Resize(head.size() + 1 + tail.size()));
        for (usize i = 0; i < edited.Data().size(); ++i)
        {
            edited.Data()[i] = static_cast<uint8>(i < head.size()    ? head[i]
                                                  : i == head.size() ? '0'
                                                                     : tail[i - head.size() - 1]);
        }
        Library = Copy(View(edited));
        CheckRejected(View(recipe), GenerationStatus::ConstraintFailed, issue);
        CHECK(Report.Limit == 0);
        CHECK(Report.Value > 0);
        CHECK(Report.Document == HumanHairDocument::Part);
        Library = Copy(View(original));
    };
    tighten("\"scalp\"", "maximumRootPenetrationMetres", HumanHairIssue::RootPenetration);
    CHECK(Report.Style.View() == "cropped");
    CHECK(Report.Value == accepted.Regions[SCALP].Fits[0].RootPenetration);
    CHECK(Report.Row == 0);
    CHECK(Report.Pose.View().empty() == true);
    CHECK(Report.RepairStyle.View().empty() == true);
    tighten("\"lashes\"", "maximumCardPenetrationMetres", HumanHairIssue::CardPenetration);
    CHECK(Report.Region == HumanHairRegion::Lashes);
    tighten("\"lashes\"", "maximumEyePenetrationMetres", HumanHairIssue::EyePenetration);
    tighten("\"scalp\"", "maximumSilhouetteMetres", HumanHairIssue::Silhouette);
    CHECK(Report.Value <= 0.03);

    // Lift one brow card off the skin: its root floats. The other style fits, so it is the repair unless locked.
    const std::string_view brows = View(FileBytes[2]);
    REQUIRE(Files[2].File == "hair/natural-brows.json");
    const usize root = brows.find("],[", brows.find("[[")) + 3;
    const Bytes row = Copy(brows.substr(root, brows.find(',', brows.find(',', brows.find(',', root) + 1) + 1) - root));
    EditFile(2, View(row), "0,0,0.01");
    CheckRejected(View(recipe), GenerationStatus::ConstraintFailed, HumanHairIssue::RootGap);
    CHECK(Report.Style.View() == "natural-brows");
    CHECK(Report.Card == 0);
    CHECK(Report.Row == 0);
    CHECK(Abs(Report.Value - 0.01) < 0.0005);
    REQUIRE(Report.RepairStyle.View() == "fine-brows");
    REQUIRE(Run(View(Replace(View(recipe), "natural-brows", "fine-brows"))) == GenerationStatus::Success);
    const Bytes locked = Replace(View(recipe),
                                 R"("natural-brows", "fitRevision": 1, "locked": false)",
                                 R"("natural-brows", "fitRevision": 1, "locked": true)");
    CheckRejected(View(locked), GenerationStatus::ConstraintFailed, HumanHairIssue::RootGap);
    CHECK(Report.IsLocked == true);
    CHECK(Report.RepairStyle.View().empty() == true);
}

TEST_CASE_METHOD(GeneratedHair, "A collapsed root triangle is diagnosed instead of losing a strand direction", "[hair]")
{
    const Bytes recipe = LoadHairstyle("cropped-beard");
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    // Give layout vertex 13 the face vertex of its neighbour 12: the triangle under the first brow card has no area.
    const Bytes digest = FormatSha(Borrow(View(Layout)));
    Layout = Replace(View(Layout),
                     "[0.5345832,0.2757913,0,0,5.91e-05,142,0.470219619,143,0.424542437,154,0.105237944]",
                     "[0.5345832,0.2757913,0,0,0.0001093,142,0.304640069,143,0.500905566,154,0.194454365]");
    const Bytes collapsed = FormatSha(Borrow(View(Layout)));
    Surface = Replace(View(Surface), View(digest), View(collapsed));
    Library = Replace(View(Library), View(digest), View(collapsed));
    CheckRejected(View(recipe), GenerationStatus::ConstraintFailed, HumanHairIssue::DegenerateFrame);
    CHECK(Report.Style.View() == "natural-brows");
    CHECK(Report.Card == 0);
    CHECK(Report.Value < Report.Limit);
}

TEST_CASE("An empty manifest holds no hair", "[hair]")
{
    MemoryGenerationCacheStore store(HAIR_LIMITS);
    const GenerationCoordinator coordinator(store);
    HumanHairMesh mesh;
    HumanHairTexture texture;
    CHECK(TryReadHumanHairMesh(coordinator.GetAccepted(), HumanHairRegion::Scalp, mesh) == false);
    CHECK(TryReadHumanHairTexture(coordinator.GetAccepted(), texture) == false);
    CHECK(GetHumanHairRegionId(HumanHairRegion::FacialHair) == "facial-hair");
    CHECK(GetHumanHairSlotName(HumanHairRegion::Scalp) == "Hair");
    CHECK(GetHumanHairRegionId(static_cast<HumanHairRegion>(9)).empty() == true);
}
