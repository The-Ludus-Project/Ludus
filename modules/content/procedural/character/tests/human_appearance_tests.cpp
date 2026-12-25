#include <ludus/content/procedural/character/human_appearance.h>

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
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::StaticArray;
using ludus::foundation::math::Abs;
using ludus::foundation::math::Vector3d;

constexpr GenerationCacheLimits FACE_LIMITS{4, usize{1} << 20U};
constexpr GenerationCacheLimits APPEARANCE_LIMITS{24, usize{16} << 20U};
constexpr usize STAGE_COUNT = 8;
constexpr usize TRACE_CAPACITY = 8;
constexpr usize COMPONENTS = 3;
/// Texels per side of the committed skin maps.
constexpr usize MAP_SIZE = 512;
/// Stages in plan order.
constexpr usize LAYOUT_STAGE = 0;
constexpr usize GEOMETRY_STAGE = 1;
constexpr usize COLOR_STAGE = 2;
constexpr usize NORMAL_STAGE = 4;
constexpr usize DEFINITION_STAGE = 7;
/// Float32 positions round the authored binary64 values to less than this.
constexpr float64 POSITION_METRES = 1e-6;
/// The generator paints the mole on the person's left cheek and the birthmark across the seam behind the neck.
constexpr Vector3d CHEEK_MOLE{0.0545, 1.607, 0.0862};
constexpr Vector3d NAPE_MARK{0, 1.6, -0.09};

using Outcomes = StaticArray<GenerationStageOutcome, STAGE_COUNT>;
constexpr GenerationStageOutcome HIT = GenerationStageOutcome::CacheHit;
constexpr GenerationStageOutcome RAN = GenerationStageOutcome::Executed;

usize GetIndex(HumanSlot slot)
{
    return static_cast<usize>(slot);
}

Bytes Load(std::string_view path)
{
    Bytes bytes;
    INFO(path);
    REQUIRE(ReadFile(".", path, MAX_HUMAN_MAP_BYTES, bytes) == Status::Ok);
    return bytes;
}

Bytes LoadAppearance(std::string_view name)
{
    ResourcePath path;
    Bytes text = Replace("appearances/NAME.json", "NAME", name);
    REQUIRE(path.Set(View(text)));
    return Load(path.View());
}

/// The committed fixture, an accepted face and one appearance coordinator.
struct GeneratedHuman
{
    Bytes Family = Load("family.json");
    Bytes Mesh = Load("mesh.json");
    Bytes FaceManifest = Load("face.json");
    Bytes Targets = Load("face-targets.json");
    Bytes Recipe = Load("faces/a.json");
    Bytes Surface = Load("surface.json");
    Bytes Layout = Load("surface-mesh.json");
    Array<ResourcePath> Files;
    Array<Bytes> MapBytes;
    Array<HumanMapInput> Maps;
    MemoryGenerationCacheStore FaceStore{FACE_LIMITS};
    GenerationCoordinator FaceCoordinator{FaceStore};
    HumanFace Face;
    MemoryGenerationCacheStore Store{APPEARANCE_LIMITS};
    GenerationCoordinator Coordinator{Store};
    GenerationTrace Trace{TRACE_CAPACITY};
    HumanAppearance Appearance;
    HumanAppearanceReport Report;

    GeneratedHuman()
    {
        REQUIRE(TryListHumanMaps(Borrow(View(Surface)), Files, Report) == GenerationStatus::Success);
        REQUIRE(MapBytes.TryResize(Files.GetSize()));
        for (usize i = 0; i < Files.GetSize(); ++i)
        {
            MapBytes[i] = Load(Files[i].View());
            REQUIRE(Maps.TryAdd({Files[i].View(), Borrow(View(MapBytes[i]))}));
        }
        CookFace(View(Recipe));
    }

    [[nodiscard]] HumanFaceInputs GetFaceInputs(std::string_view recipe) const
    {
        return {Borrow(View(Family)),
                Borrow(View(Mesh)),
                Borrow(View(FaceManifest)),
                Borrow(View(Targets)),
                Borrow(recipe)};
    }

    void CookFace(std::string_view recipe)
    {
        GenerationTrace trace{TRACE_CAPACITY};
        HumanFaceReport report;
        REQUIRE(TryCookHumanFace(GetFaceInputs(recipe), FaceCoordinator, trace, Face, report) ==
                GenerationStatus::Success);
    }

    [[nodiscard]] HumanAppearanceInputs GetInputs(std::string_view appearance) const
    {
        return {GetFaceInputs(View(Recipe)),
                Borrow(View(Surface)),
                Borrow(View(Layout)),
                {Maps.GetData(), Maps.GetSize()},
                Borrow(appearance)};
    }

    GenerationStatus Run(const HumanAppearanceInputs& inputs)
    {
        Trace.Clear();
        const GenerationStatus status = TryCookHumanAppearance(inputs, Face, Coordinator, Trace, Appearance, Report);
        UNSCOPED_INFO("issue " << static_cast<int>(Report.Issue) << ", element " << Report.Element << "/"
                               << Report.OtherElement << ", value " << Report.Value << ", limit " << Report.Limit
                               << ", map " << Report.Map.View());
        return status;
    }

    GenerationStatus Run(std::string_view appearance)
    {
        return Run(GetInputs(appearance));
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

    /// Run inputs that must fail and check that the accepted appearance survives, then replay the same failure.
    void CheckRejected(const HumanAppearanceInputs& inputs, GenerationStatus status, HumanAppearanceIssue issue)
    {
        const uint64 revision = Coordinator.GetAcceptedRevision();
        const GenerationDigest digest = Coordinator.GetAccepted().Digest;
        const HumanAppearance saved = Appearance;
        for (usize attempt = 0; attempt < 2; ++attempt)
        {
            CHECK(Run(inputs) == status);
            CHECK(Report.Issue == issue);
            CHECK(Coordinator.GetAcceptedRevision() == revision);
            CHECK(Coordinator.GetAccepted().Digest == digest);
            CHECK(Appearance.Definition == saved.Definition);
            CHECK(Appearance.Slots[0].Choice.View() == saved.Slots[0].Choice.View());
            CHECK(Appearance.Slots[0].ColorTexture == saved.Slots[0].ColorTexture);
        }
    }

    [[nodiscard]] HumanSlotMesh ReadMesh(HumanSlot slot) const
    {
        HumanSlotMesh mesh;
        REQUIRE(TryReadHumanSlotMesh(Coordinator.GetAccepted(), slot, mesh));
        return mesh;
    }

    [[nodiscard]] HumanTextureImage ReadTexture(HumanTexture texture) const
    {
        HumanTextureImage image;
        REQUIRE(TryReadHumanTexture(Coordinator.GetAccepted(), texture, image));
        return image;
    }
};

Vector3d ReadPoint(const Array<float32>& values, usize index)
{
    return {static_cast<float64>(values[index * COMPONENTS]),
            static_cast<float64>(values[(index * COMPONENTS) + 1]),
            static_cast<float64>(values[(index * COMPONENTS) + 2])};
}

/// One texel, widened so that differences cannot wrap.
struct Texel final
{
    int Red = 0;
    int Green = 0;
    int Blue = 0;
};

/// A normalised image position; V runs down the image.
struct ImagePoint final
{
    float64 U = 0;
    float64 V = 0;
};

Texel ReadTexel(const HumanTextureImage& image, ImagePoint point)
{
    const usize column = static_cast<usize>(point.U * image.Size);
    const usize row = static_cast<usize>(point.V * image.Size);
    const usize offset = ((row * image.Size) + column) * COMPONENTS;
    return {image.Texels[offset], image.Texels[offset + 1], image.Texels[offset + 2]};
}

/// The colour a World viewer sees at the skin point closest to a position: interpolate the UV of every triangle.
Texel ReadSkinColor(const HumanSlotMesh& skin, const HumanTextureImage& image, Vector3d target)
{
    constexpr usize STEPS = 24;
    float64 best = 1;
    float64 bestU = 0;
    float64 bestV = 0;
    for (usize triangle = 0; triangle < skin.Indices.GetSize(); triangle += COMPONENTS)
    {
        for (usize i = 0; i <= STEPS; ++i)
        {
            for (usize j = 0; i + j <= STEPS; ++j)
            {
                const StaticArray<float64, COMPONENTS> weights{{static_cast<float64>(i) / STEPS,
                                                                static_cast<float64>(j) / STEPS,
                                                                static_cast<float64>(STEPS - i - j) / STEPS}};
                Vector3d point;
                float64 u = 0;
                float64 v = 0;
                for (usize corner = 0; corner < COMPONENTS; ++corner)
                {
                    const usize vertex = skin.Indices[triangle + corner];
                    point = point + (ReadPoint(skin.Positions, vertex) * weights[corner]);
                    u += weights[corner] * static_cast<float64>(skin.TextureCoordinates[vertex * 2]);
                    v += weights[corner] * static_cast<float64>(skin.TextureCoordinates[(vertex * 2) + 1]);
                }
                const float64 distance = Length(point - target);
                if (distance < best)
                {
                    best = distance;
                    bestU = u;
                    bestV = v;
                }
            }
        }
    }
    return ReadTexel(image, {bestU, bestV});
}

float64 ComputeVolume(const HumanSlotMesh& mesh)
{
    float64 volume = 0;
    for (usize i = 0; i < mesh.Indices.GetSize(); i += COMPONENTS)
    {
        volume +=
            Dot(ReadPoint(mesh.Positions, mesh.Indices[i]),
                Cross(ReadPoint(mesh.Positions, mesh.Indices[i + 1]), ReadPoint(mesh.Positions, mesh.Indices[i + 2]))) /
            6;
    }
    return volume;
}

/// Replace text in the layout and keep the surface's digests current, so only the edited property is wrong.
void EditLayout(const GeneratedHuman& human,
                std::string_view before,
                std::string_view after,
                Bytes& outSurface,
                Bytes& outLayout)
{
    outLayout = Replace(View(human.Layout), before, after);
    outSurface = Replace(View(human.Surface),
                         View(FormatSha(Borrow(View(human.Layout)))),
                         View(FormatSha(Borrow(View(outLayout)))));
}

TEST_CASE_METHOD(GeneratedHuman, "The marked portrait fills every slot at the right place, side and scale")
{
    REQUIRE(Run(View(LoadAppearance("marked"))) == GenerationStatus::Success);
    CHECK(Report.Issue == HumanAppearanceIssue::None);
    CheckOutcomes({{RAN, RAN, RAN, RAN, RAN, RAN, RAN, RAN}});
    CHECK(Appearance.FacePositions == Face.Positions);
    CHECK(Appearance.UvRevision.View() == "skin-atlas-v1");
    CHECK(Appearance.EyeUvRevision.View() == "eye-front-projection-v1");
    CHECK(GetHumanSlotName(HumanSlot::LeftEye) == "Eye left");
    const StaticArray<std::string_view, HUMAN_SLOT_COUNT> choices{
        {"tone-2", "blue-marked", "hazel", "natural", "rose"}};
    for (usize i = 0; i < HUMAN_SLOT_COUNT; ++i)
    {
        INFO("slot " << i);
        CHECK(Appearance.Slots[i].Choice.View() == choices[i]);
        CHECK(Appearance.Slots[i].VertexCount > 0);
        const HumanSlotMesh mesh = ReadMesh(static_cast<HumanSlot>(i));
        CHECK(mesh.Positions.GetSize() == usize{Appearance.Slots[i].VertexCount} * COMPONENTS);
        CHECK(mesh.Indices.GetSize() == usize{Appearance.Slots[i].TriangleCount} * COMPONENTS);
    }

    INFO("metres per UV " << Appearance.Quality.MinimumMetresPerUv << " to " << Appearance.Quality.MaximumMetresPerUv
                          << ", seams " << Appearance.Quality.SeamEdges << ", colour seam "
                          << Appearance.Quality.ColorSeam << ", roughness seam " << Appearance.Quality.RoughnessSeam
                          << ", normal seam " << Appearance.Quality.NormalSeamDegrees << " degrees, alignment "
                          << Appearance.Quality.MinimumNormalAlignment);
    CHECK(Appearance.Quality.SeamEdges > 0);
    CHECK(Appearance.Quality.ColorSeam > 0);
    CHECK(Appearance.Quality.ColorSeam <= 0.01);
    CHECK(Appearance.Quality.RoughnessSeam <= 0.03);
    CHECK(Appearance.Quality.NormalSeamDegrees <= 2);

    // Real scale: the skin keeps the family's height, the scattering distance stays in metres and each globe sits at
    // its H2 centre with its H2 radius.
    const HumanSlotMesh skin = ReadMesh(HumanSlot::Skin);
    float64 crown = 0;
    float64 sole = 1;
    for (usize i = 0; i < Appearance.Slots[0].VertexCount; ++i)
    {
        const Vector3d point = ReadPoint(skin.Positions, i);
        crown = point.Y > crown ? point.Y : crown;
        sole = point.Y < sole ? point.Y : sole;
        CHECK(Abs(Length(ReadPoint(skin.Normals, i)) - 1) <= POSITION_METRES);
    }
    CHECK(Abs(crown - 1.76) <= POSITION_METRES);
    CHECK(Abs(sole) <= POSITION_METRES);
    CHECK(Appearance.Slots[0].ScatteringDistance.X == 0.001425);
    CHECK(Appearance.Slots[GetIndex(HumanSlot::Teeth)].ScatteringDistance.X == 0);
    const HumanSlotMesh left = ReadMesh(HumanSlot::LeftEye);
    const HumanSlotMesh right = ReadMesh(HumanSlot::RightEye);
    CHECK(left.Origin.X == Face.Features[static_cast<usize>(HumanFaceFeature::LeftGlobe)].X);
    CHECK(left.Origin.X > 0);
    CHECK(right.Origin.X == Face.Features[static_cast<usize>(HumanFaceFeature::RightGlobe)].X);
    CHECK(right.Origin.X < 0);
    CHECK(Abs(Length(ReadPoint(left.Positions, 0)) - Face.Measurements.LeftGlobeRadius) <= POSITION_METRES);

    // Sidedness and eye orientation: outward triangles, the corneal pole at +Z and the texture's right at +X.
    CHECK(ComputeVolume(left) > 0);
    CHECK(ComputeVolume(right) > 0);
    CHECK(ComputeVolume(skin) > 0);
    CHECK(ReadPoint(left.Positions, 0).Z > 0);
    for (usize i = 0; i < Appearance.Slots[GetIndex(HumanSlot::LeftEye)].VertexCount; ++i)
    {
        const Vector3d normal = ReadPoint(left.Normals, i);
        const float64 u = static_cast<float64>(left.TextureCoordinates[i * 2]);
        const float64 v = static_cast<float64>(left.TextureCoordinates[(i * 2) + 1]);
        REQUIRE(Abs(u - (0.5 + (0.5 * normal.X))) <= POSITION_METRES);
        REQUIRE(Abs(v - (0.5 - (0.5 * normal.Y))) <= POSITION_METRES);
    }

    // The left iris carries its orange mark at (+0.26, -0.20) of the globe radius and nowhere mirrored; the right iris
    // is another texture.
    const HumanTextureImage iris = ReadTexture(HumanTexture::LeftIris);
    CHECK(iris.IsSrgb == true);
    const Texel mark = ReadTexel(iris, {0.63, 0.60});
    CHECK(mark.Red > mark.Blue + 80);
    const Texel mirroredX = ReadTexel(iris, {0.37, 0.60});
    CHECK(mirroredX.Blue > mirroredX.Red);
    const Texel mirroredY = ReadTexel(iris, {0.63, 0.40});
    CHECK(mirroredY.Blue > mirroredY.Red);
    CHECK(Appearance.Slots[GetIndex(HumanSlot::LeftEye)].ColorTexture !=
          Appearance.Slots[GetIndex(HumanSlot::RightEye)].ColorTexture);

    // The cheek mole shows on the person's left side only, and the birthmark reaches both sides of the back seam.
    const HumanTextureImage color = ReadTexture(HumanTexture::SkinColor);
    CHECK(color.IsSrgb == true);
    const Texel mole = ReadSkinColor(skin, color, CHEEK_MOLE);
    const Texel other = ReadSkinColor(skin, color, {-CHEEK_MOLE.X, CHEEK_MOLE.Y, CHEEK_MOLE.Z});
    INFO("mole " << mole.Red << ", mirrored " << other.Red);
    CHECK(mole.Red + 30 < other.Red);
    const Texel clear = ReadSkinColor(skin, color, {0.05, 1.6, -0.07});
    for (float64 side : {-0.004, 0.004})
    {
        const Texel nape = ReadSkinColor(skin, color, {side, NAPE_MARK.Y, NAPE_MARK.Z});
        INFO("nape " << nape.Red << ", clear " << clear.Red);
        CHECK(nape.Red + 30 < clear.Red);
    }

    // Data maps stay linear, and roughness is packed for a glTF metallic-roughness slot.
    const HumanTextureImage roughness = ReadTexture(HumanTexture::SkinRoughness);
    CHECK(roughness.IsSrgb == false);
    CHECK(roughness.Texels[2] == 0);
    CHECK(ReadTexture(HumanTexture::SkinNormal).IsSrgb == false);
}

TEST_CASE_METHOD(GeneratedHuman, "A pigment edit reuses the geometry, the rig inputs and the other textures")
{
    REQUIRE(Run(View(LoadAppearance("marked"))) == GenerationStatus::Success);
    const HumanAppearance marked = Appearance;
    const HumanSlotMesh before = ReadMesh(HumanSlot::Skin);
    REQUIRE(Run(View(LoadAppearance("marked-dark"))) == GenerationStatus::Success);
    CheckOutcomes({{HIT, HIT, RAN, HIT, HIT, HIT, HIT, RAN}});
    CHECK(Appearance.Geometry == marked.Geometry);
    CHECK(Appearance.Rig == marked.Rig);
    CHECK(Appearance.FacePositions == marked.FacePositions);
    CHECK(Appearance.Definition != marked.Definition);
    CHECK(Appearance.Slots[0].ColorTexture != marked.Slots[0].ColorTexture);
    CHECK(Appearance.Slots[0].RoughnessTexture == marked.Slots[0].RoughnessTexture);
    CHECK(Appearance.Slots[0].NormalTexture == marked.Slots[0].NormalTexture);
    CHECK(Appearance.Slots[0].ScatteringDistance.X != marked.Slots[0].ScatteringDistance.X);
    for (usize i = 0; i < HUMAN_SLOT_COUNT; ++i)
    {
        CHECK(Appearance.Slots[i].Mesh == marked.Slots[i].Mesh);
    }
    const HumanSlotMesh after = ReadMesh(HumanSlot::Skin);
    REQUIRE(after.Positions.GetSize() == before.Positions.GetSize());
    for (usize i = 0; i < after.Positions.GetSize(); ++i)
    {
        REQUIRE(after.Positions[i] == before.Positions[i]);
    }
    const int light = ReadSkinColor(before, ReadTexture(HumanTexture::SkinColor), {0, 1.7, 0.1}).Red;
    CHECK(light < 140);

    // Each remaining choice reaches only its own slot.
    const Bytes eyes = Replace(View(LoadAppearance("marked-dark")), "\"left\": \"blue-marked\"", "\"left\": \"brown\"");
    REQUIRE(Run(View(eyes)) == GenerationStatus::Success);
    CheckOutcomes({{HIT, HIT, HIT, HIT, HIT, RAN, HIT, RAN}});
    const Bytes teeth = Replace(View(eyes), "\"natural\"", "\"bright\"");
    REQUIRE(Run(View(teeth)) == GenerationStatus::Success);
    CheckOutcomes({{HIT, HIT, HIT, HIT, HIT, HIT, HIT, RAN}});
}

TEST_CASE_METHOD(GeneratedHuman, "Appearance is independent of the face shape and replays byte for byte")
{
    const Bytes recipe = LoadAppearance("marked");
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    const HumanAppearance saved = Appearance;
    const GenerationDigest digest = Coordinator.GetAccepted().Digest;

    // A reordered recipe with a cold cache reproduces the same accepted manifest; a warm cache reruns nothing.
    const Bytes reordered =
        Copy(R"({"gums":"rose","teeth":"natural","eyes":{"right":"hazel","left":"blue-marked"},"skin":{"details":)"
             R"({"birthmarks":1,"freckles":0.8,"flush":0.6},"tone":"tone-2"},"schema":1})");
    REQUIRE(Run(View(reordered)) == GenerationStatus::Success);
    CheckOutcomes({{HIT, HIT, HIT, HIT, HIT, HIT, HIT, HIT}});
    CHECK(Coordinator.GetAccepted().Digest == digest);
    MemoryGenerationCacheStore coldStore(APPEARANCE_LIMITS);
    GenerationCoordinator cold(coldStore);
    GenerationTrace trace(TRACE_CAPACITY);
    HumanAppearance replayed;
    REQUIRE(TryCookHumanAppearance(GetInputs(View(reordered)), Face, cold, trace, replayed, Report) ==
            GenerationStatus::Success);
    CHECK(cold.GetAccepted().Digest == digest);
    for (usize i = 0; i < HUMAN_SLOT_COUNT; ++i)
    {
        CHECK(replayed.Slots[i].Mesh == saved.Slots[i].Mesh);
        CHECK(replayed.Slots[i].ColorTexture == saved.Slots[i].ColorTexture);
    }

    // Another face changes the geometry, not the UV layout or any texture.
    Recipe = Load("faces/b.json");
    CookFace(View(Recipe));
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    CheckOutcomes({{HIT, RAN, HIT, HIT, HIT, HIT, HIT, RAN}});
    CHECK(Appearance.Slots[0].Mesh != saved.Slots[0].Mesh);
    CHECK(Appearance.Slots[0].ColorTexture == saved.Slots[0].ColorTexture);
    CHECK(Appearance.Rig != saved.Rig);

    // The accepted face must be the one the inputs describe.
    Recipe = Load("faces/a.json");
    CheckRejected(GetInputs(View(recipe)), GenerationStatus::ConstraintFailed, HumanAppearanceIssue::InvalidFace);
    CHECK(Report.Document == HumanAppearanceDocument::Face);
    CHECK(Report.Face.Issue == HumanFaceIssue::IdentityMismatch);
}

TEST_CASE_METHOD(GeneratedHuman, "Every fixture face and appearance passes the surface limits")
{
    for (std::string_view face : {"faces/neutral.json", "faces/a.json", "faces/b.json", "faces/asymmetric.json"})
    {
        Recipe = Load(face);
        CookFace(View(Recipe));
        for (std::string_view appearance : {"marked", "marked-dark", "plain"})
        {
            INFO(face << " " << appearance);
            CHECK(Run(View(LoadAppearance(appearance))) == GenerationStatus::Success);
            CHECK(Appearance.Quality.MinimumNormalAlignment > 0);
        }
    }
}

TEST_CASE_METHOD(GeneratedHuman, "An open jaw moves the lower teeth and keeps the accepted appearance")
{
    const Bytes recipe = LoadAppearance("marked");
    REQUIRE(Run(View(recipe)) == GenerationStatus::Success);
    const GenerationDigest digest = Coordinator.GetAccepted().Digest;
    const HumanAppearanceInputs inputs = GetInputs(View(recipe));
    StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT> rest;
    StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT> open;
    REQUIRE(TryPoseHumanAppearance(inputs, Borrow(View(Load("poses/neutral.json"))), Face, rest, Report) ==
            GenerationStatus::Success);
    REQUIRE(TryPoseHumanAppearance(inputs, Borrow(View(Load("poses/jaw-open.json"))), Face, open, Report) ==
            GenerationStatus::Success);
    const HumanSlotMesh accepted = ReadMesh(HumanSlot::Teeth);
    const HumanSlotMesh& restTeeth = rest[GetIndex(HumanSlot::Teeth)];
    const HumanSlotMesh& openTeeth = open[GetIndex(HumanSlot::Teeth)];
    REQUIRE(restTeeth.Positions.GetSize() == accepted.Positions.GetSize());
    REQUIRE(openTeeth.Positions.GetSize() == accepted.Positions.GetSize());
    float64 lowest = 0;
    float64 highest = -1;
    for (usize i = 0; i < accepted.Positions.GetSize() / COMPONENTS; ++i)
    {
        REQUIRE(restTeeth.Positions[i * COMPONENTS] == accepted.Positions[i * COMPONENTS]);
        const float64 drop = ReadPoint(openTeeth.Positions, i).Y - ReadPoint(restTeeth.Positions, i).Y;
        lowest = drop < lowest ? drop : lowest;
        highest = drop > highest ? drop : highest;
    }
    // The lower arch follows the jaw by the H2 displacement; the upper arch stays on the skull.
    CHECK(Abs(lowest + 0.011263) <= POSITION_METRES);
    CHECK(highest == 0);
    CHECK(Coordinator.GetAccepted().Digest == digest);

    const HumanAppearanceIssue none = HumanAppearanceIssue::None;
    CHECK(Report.Issue == none);
    CHECK(TryPoseHumanAppearance(inputs, Borrow(R"({"schema":1,"expressions":{"blink":1.5}})"), Face, open, Report) ==
          GenerationStatus::InvalidInput);
    CHECK(Report.Issue == HumanAppearanceIssue::InvalidFace);
    CHECK(Report.Face.Issue == HumanFaceIssue::ExpressionOutOfRange);
    CHECK(Report.Face.RepairValue == 1);
}

TEST_CASE_METHOD(GeneratedHuman,
                 "A missing, changed or mismatched map keeps the accepted appearance and names its repair")
{
    const Bytes marked = LoadAppearance("marked");
    REQUIRE(Run(View(marked)) == GenerationStatus::Success);
    const Bytes darker = LoadAppearance("marked-dark");

    // Hide one map at a time by renaming the supplied file.
    const auto rejectWithout = [&](std::string_view file) {
        INFO(file);
        for (HumanMapInput& map : Maps)
        {
            if (map.File == file)
            {
                const std::string_view name = map.File;
                map.File = "maps/other.pgm";
                CheckRejected(GetInputs(View(darker)),
                              GenerationStatus::ConstraintFailed,
                              HumanAppearanceIssue::MissingMap);
                map.File = name;
            }
        }
        CHECK(Report.Document == HumanAppearanceDocument::Map);
        CHECK(Report.File.View() == file);
    };
    rejectWithout("maps/skin-normal.ppm");
    CHECK(Report.Slot == HumanSlot::Skin);
    CHECK(Report.HasRepair == false);
    rejectWithout("maps/iris-hazel.ppm");
    CHECK(Report.Slot == HumanSlot::RightEye);
    rejectWithout("maps/skin-freckles.pgm");
    CHECK(Report.Map.View() == "skin-freckles");
    REQUIRE(Report.HasRepair == true);
    CHECK(Report.RepairChoice.View() == "freckles");
    CHECK(Report.RepairValue == 0);

    // The named repair works while the file stays missing, and unused maps are never required.
    const Bytes repaired = Replace(View(darker), "\"freckles\": 0.8", "\"freckles\": 0");
    Array<HumanMapInput> available;
    for (const HumanMapInput& map : Maps)
    {
        if (map.File != "maps/skin-freckles.pgm" && map.File != "maps/iris-brown.ppm")
        {
            REQUIRE(available.TryAdd(map));
        }
    }
    HumanAppearanceInputs inputs = GetInputs(View(repaired));
    inputs.Maps = {available.GetData(), available.GetSize()};
    REQUIRE(Run(inputs) == GenerationStatus::Success);

    // A map painted for another UV layout, declared with the wrong encoding, or edited after the surface recorded it.
    const Bytes original = Copy(View(Surface));
    Surface = Replace(View(original),
                      R"("file": "maps/skin-birthmarks.pgm", "uvRevision": "skin-atlas-v1")",
                      R"("file": "maps/skin-birthmarks.pgm", "uvRevision": "skin-atlas-v0")");
    CheckRejected(GetInputs(View(marked)), GenerationStatus::ConstraintFailed, HumanAppearanceIssue::WrongUvRevision);
    CHECK(Report.ExpectedUvRevision.View() == "skin-atlas-v1");
    CHECK(Report.FoundUvRevision.View() == "skin-atlas-v0");
    CHECK(Report.File.View() == "maps/skin-birthmarks.pgm");
    REQUIRE(Report.HasRepair == true);
    CHECK(Report.RepairChoice.View() == "birthmarks");
    CHECK(Run(View(Replace(View(marked), "\"birthmarks\": 1", "\"birthmarks\": 0"))) == GenerationStatus::Success);
    Surface = Replace(View(original),
                      R"("file": "maps/iris-hazel.ppm", "uvRevision": "eye-front-projection-v1")",
                      R"("file": "maps/iris-hazel.ppm", "uvRevision": "skin-atlas-v1")");
    CheckRejected(GetInputs(View(marked)), GenerationStatus::ConstraintFailed, HumanAppearanceIssue::WrongUvRevision);
    CHECK(Report.ExpectedUvRevision.View() == "eye-front-projection-v1");
    CHECK(Report.HasRepair == false);
    Surface = Replace(View(original),
                      R"("uvRevision": "skin-atlas-v1", "encoding": "linear", "size": 512, "channels": 3)",
                      R"("uvRevision": "skin-atlas-v1", "encoding": "srgb", "size": 512, "channels": 3)");
    CheckRejected(GetInputs(View(marked)), GenerationStatus::ConstraintFailed, HumanAppearanceIssue::WrongEncoding);
    CHECK(Report.Map.View() == "skin-normal");
    Surface = Copy(View(original));
    for (usize i = 0; i < MapBytes.GetSize(); ++i)
    {
        if (Files[i].View() == "maps/skin-roughness.pgm")
        {
            MapBytes[i].Data()[MapBytes[i].Data().size() - 1] ^= 1U;
        }
    }
    CheckRejected(GetInputs(View(marked)), GenerationStatus::ConstraintFailed, HumanAppearanceIssue::ChangedMap);
    CHECK(Report.Map.View() == "skin-roughness");
}

TEST_CASE_METHOD(GeneratedHuman, "Invalid recipes and stale surfaces explain the repair")
{
    const Bytes marked = LoadAppearance("marked");
    REQUIRE(Run(View(marked)) == GenerationStatus::Success);
    const auto rejectRecipe = [&](std::string_view before, std::string_view after, HumanAppearanceIssue issue) {
        INFO(before << " -> " << after);
        CheckRejected(GetInputs(View(Replace(View(marked), before, after))), GenerationStatus::InvalidInput, issue);
        CHECK(Report.Document == HumanAppearanceDocument::Recipe);
    };
    rejectRecipe("tone-2", "tone-9", HumanAppearanceIssue::UnknownChoice);
    CHECK(Report.Choice.View() == "tone-9");
    CHECK(Report.RepairChoice.View() == "tone-1");
    rejectRecipe("\"hazel\"", "\"violet\"", HumanAppearanceIssue::UnknownChoice);
    CHECK(Report.Slot == HumanSlot::RightEye);
    CHECK(Report.RepairChoice.View() == "blue-marked");
    rejectRecipe("\"flush\"", "\"tattoo\"", HumanAppearanceIssue::UnknownChoice);
    CHECK(Report.Choice.View() == "tattoo");
    CHECK(Report.RepairChoice.View().empty() == true);
    rejectRecipe("\"flush\": 0.6", "\"flush\": 1.6", HumanAppearanceIssue::StrengthOutOfRange);
    CHECK(Report.Value == 1.6);
    CHECK(Report.Limit == 1);
    CHECK(Report.RepairChoice.View() == "flush");
    CHECK(Report.RepairValue == 1);
    rejectRecipe("\"flush\": 0.6", "\"flush\": -0.1", HumanAppearanceIssue::StrengthOutOfRange);
    CHECK(Report.RepairValue == 0);
    rejectRecipe("\"schema\": 1", "\"schema\": 2", HumanAppearanceIssue::InvalidDocument);
    rejectRecipe("\"teeth\": \"natural\",", "", HumanAppearanceIssue::InvalidDocument);
    rejectRecipe("\"teeth\": \"natural\"", "\"teeth\": 1", HumanAppearanceIssue::InvalidDocument);
    Bytes oversized;
    REQUIRE(oversized.Resize(MAX_HUMAN_APPEARANCE_BYTES + 1));
    CheckRejected(GetInputs(View(oversized)), GenerationStatus::CapacityExceeded, HumanAppearanceIssue::None);

    const Bytes original = Copy(View(Surface));
    const auto rejectSurface = [&](std::string_view before, std::string_view after, HumanAppearanceIssue issue) {
        INFO(before << " -> " << after);
        Surface = Replace(View(original), before, after);
        const GenerationStatus status = issue == HumanAppearanceIssue::StaleSurface ? GenerationStatus::ConstraintFailed
                                                                                    : GenerationStatus::InvalidInput;
        CheckRejected(GetInputs(View(marked)), status, issue);
        CHECK(Report.Document == HumanAppearanceDocument::Surface);
        Surface = Copy(View(original));
    };
    rejectSurface("\"faceRevision\": 1", "\"faceRevision\": 2", HumanAppearanceIssue::StaleSurface);
    rejectSurface(NEUTRAL_TRIANGLES, NEUTRAL_POSITIONS, HumanAppearanceIssue::StaleSurface);
    rejectSurface("\"normalMap\": \"skin-normal\"", "\"normalMap\": \"none\"", HumanAppearanceIssue::InvalidDocument);
    rejectSurface("maps/skin-flush.pgm", "../skin-flush.pgm", HumanAppearanceIssue::InvalidDocument);
    rejectSurface("\"baseColor\": [0.72, 0.51, 0.41]",
                  "\"baseColor\": [1.72, 0.51, 0.41]",
                  HumanAppearanceIssue::InvalidDocument);
    rejectSurface("[0.0015, 0.00094, 0.00057]", "[1.5, 0.94, 0.57]", HumanAppearanceIssue::InvalidDocument);
    rejectSurface("\"irisRadius\": 0.43", "\"irisRadius\": 0.6", HumanAppearanceIssue::InvalidDocument);

    Layout = Replace(View(Layout), "\"triangles\"", " \"triangles\"");
    CheckRejected(GetInputs(View(marked)), GenerationStatus::ConstraintFailed, HumanAppearanceIssue::StaleSurface);
    CHECK(Report.Document == HumanAppearanceDocument::SurfaceMesh);
}

TEST_CASE_METHOD(GeneratedHuman, "UV layout and seam failures name the element and keep the accepted appearance")
{
    const Bytes marked = LoadAppearance("marked");
    REQUIRE(Run(View(marked)) == GenerationStatus::Success);
    const Bytes original = Copy(View(Surface));

    // Erase the birthmark on one side of the seam behind the neck and record the new digest: only the seam is wrong.
    usize birthmarks = 0;
    while (Files[birthmarks].View() != "maps/skin-birthmarks.pgm")
    {
        ++birthmarks;
    }
    Bytes& map = MapBytes[birthmarks];
    const Bytes savedMap = Copy(View(map));
    const usize header = map.Data().size() - (MAP_SIZE * MAP_SIZE);
    for (usize texel = 0; texel < MAP_SIZE * MAP_SIZE; ++texel)
    {
        if (texel % MAP_SIZE >= MAP_SIZE * 3 / 4)
        {
            map.Data()[header + texel] = 0;
        }
    }
    Surface = Replace(View(original), View(FormatSha(Borrow(View(savedMap)))), View(FormatSha(Borrow(View(map)))));
    CheckRejected(GetInputs(View(marked)), GenerationStatus::ConstraintFailed, HumanAppearanceIssue::UvSeam);
    CHECK(Trace.GetRecords()[COLOR_STAGE].Outcome == GenerationStageOutcome::Failed);
    CHECK(Report.Value > Report.Limit);
    CHECK(Report.Map.View() == "skin-birthmarks");
    CHECK(Report.RepairChoice.View() == "birthmarks");
    CHECK(Run(View(Replace(View(marked), "\"birthmarks\": 1", "\"birthmarks\": 0"))) == GenerationStatus::Success);
    for (usize i = 0; i < map.Data().size(); ++i)
    {
        map.Data()[i] = savedMap.Data()[i];
    }
    Surface = Replace(View(original), "\"maximumNormalSeamDegrees\": 2", "\"maximumNormalSeamDegrees\": 0");
    CheckRejected(GetInputs(View(marked)), GenerationStatus::ConstraintFailed, HumanAppearanceIssue::UvSeam);
    CHECK(Trace.GetRecords()[NORMAL_STAGE].Outcome == GenerationStageOutcome::Failed);
    CHECK(Report.Map.View() == "skin-normal");
    CHECK(Report.HasRepair == false);
    Surface = Replace(View(original), "\"maximumMetresPerUv\": 7", "\"maximumMetresPerUv\": 1.0");
    CheckRejected(GetInputs(View(marked)), GenerationStatus::ConstraintFailed, HumanAppearanceIssue::UvScale);
    CHECK(Trace.GetRecords()[LAYOUT_STAGE].Outcome == GenerationStageOutcome::Failed);
    CHECK(Report.Limit == 1);
    Surface = Replace(View(original), "\"minimumNormalAlignment\": 0", "\"minimumNormalAlignment\": 1");
    CheckRejected(GetInputs(View(marked)), GenerationStatus::ConstraintFailed, HumanAppearanceIssue::InvertedSurface);
    CHECK(Trace.GetRecords()[GEOMETRY_STAGE].Outcome == GenerationStageOutcome::Failed);

    // Turning the first skin triangle over mirrors its UVs; repeating it covers the same texels twice.
    // Layout is replaced below, so every view must refer to this copy.
    const Bytes savedLayout = Copy(View(Layout));
    const std::string_view layout = View(savedLayout);
    const std::string_view key = "\"triangles\": [\n";
    const usize begin = layout.find(key) + key.size();
    const std::string_view first = layout.substr(begin, layout.find(']', begin) + 1 - begin);
    const usize comma = first.find(',');
    const usize second = first.find(',', comma + 1);
    const usize open = first.find('[');
    Bytes turned = Replace("[B,A,C]", "A", first.substr(open + 1, comma - open - 1));
    turned = Replace(View(turned), "B", first.substr(comma + 1, second - comma - 1));
    turned = Replace(View(turned), "C", first.substr(second + 1, first.size() - second - 2));
    Surface = Copy(View(original));
    Bytes surface;
    Bytes edited;
    EditLayout(*this, first, View(turned), surface, edited);
    Surface = Copy(View(surface));
    Layout = Copy(View(edited));
    CheckRejected(GetInputs(View(marked)), GenerationStatus::ConstraintFailed, HumanAppearanceIssue::MirroredUv);
    CHECK(Report.Document == HumanAppearanceDocument::SurfaceMesh);
    CHECK(Report.Element == 0);
    Surface = Copy(View(original));
    Layout = Copy(View(savedLayout));
    const Bytes twice = Replace(View(Replace("FIRST,\nSECOND", "FIRST", first)), "SECOND", first);
    EditLayout(*this, first, View(twice), surface, edited);
    Surface = Copy(View(surface));
    Layout = Copy(View(edited));
    CheckRejected(GetInputs(View(marked)), GenerationStatus::ConstraintFailed, HumanAppearanceIssue::OverlappingUv);
    CHECK(Report.Element == 0);
    CHECK(Report.OtherElement == 1);

    // Back on the committed files, the accepted appearance is reproduced from the cache.
    Surface = Copy(View(original));
    Layout = Copy(View(savedLayout));
    REQUIRE(Run(View(marked)) == GenerationStatus::Success);
    CHECK(Trace.GetRecords()[DEFINITION_STAGE].Outcome == GenerationStageOutcome::CacheHit);
}

TEST_CASE("An empty manifest holds no slot meshes or textures")
{
    MemoryGenerationCacheStore store(APPEARANCE_LIMITS);
    const GenerationCoordinator coordinator(store);
    HumanSlotMesh mesh;
    HumanTextureImage image;
    CHECK(TryReadHumanSlotMesh(coordinator.GetAccepted(), HumanSlot::Skin, mesh) == false);
    CHECK(TryReadHumanTexture(coordinator.GetAccepted(), HumanTexture::SkinColor, image) == false);
    CHECK(mesh.Positions.IsEmpty() == true);
}
} // namespace
