#include <ludus/content/scene_source/scene_source.h>

#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace
{
using ludus::content::scene_source::ApertureQuads;
using ludus::content::scene_source::ApertureShape;
using ludus::content::scene_source::BuildApertureQuads;
using ludus::content::scene_source::IsApertureShapeValid;
using ludus::content::scene_source::IsSceneSourcePrefix;
using ludus::content::scene_source::MAX_SCENE_SOURCE_LIGHTS;
using ludus::content::scene_source::ParseSceneSource;
using ludus::content::scene_source::SceneSource;
using ludus::content::scene_source::SceneSourceError;
using ludus::content::scene_source::SceneSourceStatus;
using ludus::content::scene_source::SourceLightKind;
using ludus::content::scene_source::SourceMaterialModel;
using ludus::content::scene_source::SourceObject;
using ludus::foundation::float64;
using ludus::foundation::uint32;
using ludus::foundation::usize;
namespace math = ludus::foundation::math;

constexpr std::string_view MATERIALS = R"("materials": [
    {"name": "Wall", "model": "diffuse", "base_color": [0.8, 0.5, 0.25]},
    {"name": "Light", "model": "metallic_roughness", "base_color": [0, 0, 0], "metallic": 0.25, "roughness": 0.5,
     "emission": {"radiance": [6, 5, 4], "two_sided": true}}
  ])";

/// A valid two-object document; `objects` replaces the object list.
std::string MakeDocument(std::string_view objects)
{
    std::string text = R"({
  "format": "ludus.scene",
  "version": 1,
  "name": "Test room",
  "description": "A wall and a light.",
  "camera": {"eye": [0, 0, 3.4], "target": [0, 0, -1], "up": [0, 1, 0], "vertical_fov_degrees": 45},
  )";
    text += MATERIALS;
    text += ",\n  \"objects\": ";
    text += objects;
    text += "\n}\n";
    return text;
}

constexpr std::string_view VALID_OBJECTS = R"([
    {"name": "Wall", "material": "Wall", "positions": [[-1, -1, -1], [1, -1, -1], [1, 1, -1], [-1, 1, -1]],
     "polygons": [[0, 1, 2, 3]]},
    {"name": "Light", "material": "Light",
     "positions": [[-0.5, 1, -0.5], [0.5, 1, -0.5], [0.5, 1, 0.5], [0, 1, 0.75], [-0.5, 1, 0.5]],
     "polygons": [[0, 4, 3, 2, 1]]}
  ])";

/// Parse text that must fail with `expected`, and check that the output scene is untouched.
void RequireFailure(const std::string& text, SceneSourceStatus expected, std::string_view messagePart)
{
    SceneSource scene;
    REQUIRE(scene.Name.TryAssign("unchanged") == ludus::foundation::StringStatus::Ok);
    SceneSourceError error;
    const SceneSourceStatus status = ParseSceneSource(text, scene, error);
    INFO(error.Message.View());
    CHECK(status == expected);
    CHECK(error.Status == expected);
    CHECK(error.Message.View().find(messagePart) != std::string_view::npos);
    CHECK(scene.Name.GetView() == "unchanged");
    CHECK(scene.Materials.IsEmpty() == true);
}

/// The valid document with `lights` as its light list.
std::string MakeLitDocument(std::string_view lights)
{
    std::string text = MakeDocument(VALID_OBJECTS);
    const usize end = text.rfind('}');
    REQUIRE(end != std::string::npos);
    text.insert(end, std::string(",\n  \"lights\": ") + std::string(lights) + "\n");
    return text;
}

constexpr std::string_view POINT_LIGHT =
    R"({"name": "Point", "type": "point", "position": [0, 0, 0.5], "intensity": [9, 4.5, 0]})";

/// Replace the first occurrence of `from` in the valid document.
std::string ReplaceInValid(std::string_view from, std::string_view to)
{
    std::string text = MakeDocument(VALID_OBJECTS);
    const usize at = text.find(from);
    REQUIRE(at != std::string::npos);
    text.replace(at, from.size(), to);
    return text;
}
} // namespace

TEST_CASE("Scene source reads materials, objects and the camera", "[scene-source]")
{
    const std::string text = MakeDocument(VALID_OBJECTS);
    SceneSource scene;
    SceneSourceError error;
    REQUIRE(ParseSceneSource(text, scene, error) == SceneSourceStatus::Success);
    CHECK(scene.Name.GetView() == "Test room");
    CHECK(scene.Description.GetView() == "A wall and a light.");

    REQUIRE(scene.Materials.GetSize() == 2);
    CHECK(scene.Materials[0].Name.GetView() == "Wall");
    CHECK(scene.Materials[0].Model == SourceMaterialModel::Diffuse);
    CHECK(scene.Materials[0].BaseColor == math::Vector3d{0.8, 0.5, 0.25});
    CHECK(scene.Materials[0].Metallic == 0.0);
    CHECK(scene.Materials[0].Roughness == 1.0);
    CHECK(scene.Materials[0].EmittedRadiance == math::Vector3d{});
    CHECK(scene.Materials[1].Model == SourceMaterialModel::MetallicRoughness);
    CHECK(scene.Materials[1].Metallic == 0.25);
    CHECK(scene.Materials[1].Roughness == 0.5);
    CHECK(scene.Materials[1].EmittedRadiance == math::Vector3d{6, 5, 4});
    CHECK(scene.Materials[1].IsEmissionTwoSided == true);

    REQUIRE(scene.Objects.GetSize() == 2);
    CHECK(scene.Objects[0].Name.GetView() == "Wall");
    CHECK(scene.Objects[0].Material == 0);
    REQUIRE(scene.Objects[0].PositionsWorld.GetSize() == 4);
    CHECK(scene.Objects[0].PositionsWorld[2] == math::Vector3d{1, 1, -1});
    REQUIRE(scene.Objects[0].PolygonVertexCounts.GetSize() == 1);
    CHECK(scene.Objects[0].PolygonVertexCounts[0] == 4);
    CHECK(scene.Objects[1].Material == 1);
    REQUIRE(scene.Objects[1].PolygonIndices.GetSize() == 5);
    CHECK(scene.Objects[1].PolygonIndices[1] == uint32{4});

    CHECK(scene.Camera.IsPresent == true);
    CHECK(scene.Camera.EyeWorld == math::Vector3d{0, 0, 3.4});
    CHECK(scene.Camera.TargetWorld == math::Vector3d{0, 0, -1});
    CHECK(scene.Camera.VerticalFovRadians == math::DegreesToRadians(45.0));
}

TEST_CASE("Scene source Mix requires a weight and valid rough conductor parameters", "[scene-source][mix]")
{
    constexpr std::string_view MODEL = R"("model": "diffuse")";
    RequireFailure(ReplaceInValid(MODEL, R"("model":"mix","conductor":{"alpha":0.1,"eta":[1,1,1],"k":[2,2,2]})"),
                   SceneSourceStatus::Malformed,
                   "weight");
    RequireFailure(
        ReplaceInValid(MODEL, R"("model":"mix","weight":1.1,"conductor":{"alpha":0.1,"eta":[1,1,1],"k":[2,2,2]})"),
        SceneSourceStatus::InvalidValue,
        "weight");
    RequireFailure(
        ReplaceInValid(MODEL, R"("model":"mix","weight":0.5,"conductor":{"alpha":0.1,"eta":[0,1,1],"k":[2,2,2]})"),
        SceneSourceStatus::InvalidValue,
        "conductor.eta");
}

TEST_CASE("Scene source Mix may name a measured conductor index spectrum", "[scene-source][mix]")
{
    namespace format = ludus::content::scene_format;
    constexpr std::string_view MODEL = R"("model": "diffuse")";
    SceneSource scene;
    SceneSourceError error;
    const SceneSourceStatus status = ParseSceneSource(
        ReplaceInValid(MODEL, R"("model":"mix","weight":1,"conductor":{"alpha":0.1,"index_spectrum":"copper"})"),
        scene,
        error);
    INFO(error.Message.View());
    REQUIRE(status == SceneSourceStatus::Success);
    const ludus::content::scene_source::SourceRoughConductor& conductor = scene.Materials[0].Conductor;
    CHECK(conductor.IndexSpectrum == format::ConductorSpectrum::Copper);
    // Eta and k are the measured index at the RGB read wavelengths, for RGB transport.
    format::MaterialScattering copper;
    format::SetConductorSpectrumRgbIndex(format::ConductorSpectrum::Copper, copper);
    CHECK(conductor.Eta == math::Vector3d{static_cast<float64>(copper.Eta[0]),
                                          static_cast<float64>(copper.Eta[1]),
                                          static_cast<float64>(copper.Eta[2])});
    CHECK(conductor.Extinction == math::Vector3d{static_cast<float64>(copper.K[0]),
                                                 static_cast<float64>(copper.K[1]),
                                                 static_cast<float64>(copper.K[2])});
    // RGB-authored conductors keep no spectrum.
    REQUIRE(
        ParseSceneSource(
            ReplaceInValid(MODEL, R"("model":"mix","weight":1,"conductor":{"alpha":0.1,"eta":[1,1,1],"k":[2,2,2]})"),
            scene,
            error) == SceneSourceStatus::Success);
    CHECK(scene.Materials[0].Conductor.IndexSpectrum == format::ConductorSpectrum::None);

    RequireFailure(
        ReplaceInValid(MODEL, R"("model":"mix","weight":1,"conductor":{"alpha":0.1,"index_spectrum":"tin"})"),
        SceneSourceStatus::InvalidValue,
        "conductor.index_spectrum");
    RequireFailure(
        ReplaceInValid(MODEL, R"("model":"mix","weight":1,"conductor":{"alpha":0.1,"index_spectrum":"none"})"),
        SceneSourceStatus::InvalidValue,
        "conductor.index_spectrum");
    RequireFailure(ReplaceInValid(MODEL, R"("model":"mix","weight":1,"conductor":{"alpha":0.1,"index_spectrum":3})"),
                   SceneSourceStatus::Malformed,
                   "conductor.index_spectrum");
    // The spectrum replaces eta and k rather than accompanying them.
    RequireFailure(ReplaceInValid(MODEL,
                                  R"("model":"mix","weight":1,
                                     "conductor":{"alpha":0.1,"index_spectrum":"gold","eta":[1,1,1],"k":[2,2,2]})"),
                   SceneSourceStatus::Malformed,
                   "conductor.eta");
    // A coated conductor's index stays RGB-authored.
    RequireFailure(ReplaceInValid(MODEL, R"("model":"coated_conductor","coat":{"alpha":0.05,"eta":1.5,"thickness":0.01},
                                     "conductor":{"alpha":0.1,"index_spectrum":"gold"})"),
                   SceneSourceStatus::Malformed,
                   "conductor.index_spectrum");
}

TEST_CASE("Scene source checks the versioned project BRDF program", "[scene-source][project-brdf]")
{
    constexpr std::string_view MATERIAL = R"("name": "Wall", "model": "diffuse")";
    RequireFailure(ReplaceInValid(MATERIAL, R"("name":"demo/wall","model":"project_brdf","roughness":0.35,
                                  "brdf":{"version":2,"weights":[0.25,0.5,0.25],"powers":[0,4,12]})"),
                   SceneSourceStatus::InvalidValue,
                   "brdf.version");
    RequireFailure(ReplaceInValid(MATERIAL, R"("name":"demo/wall","model":"project_brdf","roughness":0.35,
                                  "brdf":{"version":1,"weights":[0,0,0],"powers":[0,4,12]})"),
                   SceneSourceStatus::InvalidValue,
                   "brdf.weights");
    RequireFailure(ReplaceInValid(MATERIAL, R"("name":"demo/wall","model":"project_brdf","roughness":0.35,
                                  "brdf":{"version":1,"weights":[0.25,0.5,0.25],"powers":[0,4,33]})"),
                   SceneSourceStatus::InvalidValue,
                   "brdf.powers");
}

TEST_CASE("Scene source reads hair cards and checks their strand controls", "[scene-source][hair]")
{
    namespace format = ludus::content::scene_format;
    constexpr std::string_view MATERIAL = R"("name": "Wall", "model": "diffuse")";
    const std::string text = ReplaceInValid(MATERIAL, R"("name":"Wall","model":"hair_card",
        "roughness":0.4,"hair":{"strand_direction_degrees":90,"primary_shift_degrees":-6,
                                "secondary_shift_degrees":9,"primary_weight":0.2,"secondary_weight":0.15})");
    SceneSource scene;
    SceneSourceError error;
    const SceneSourceStatus status = ParseSceneSource(text, scene, error);
    INFO(error.Message.View());
    REQUIRE(status == SceneSourceStatus::Success);
    const ludus::content::scene_source::SourceMaterial& material = scene.Materials[0];
    CHECK(material.Model == SourceMaterialModel::HairCard);
    CHECK(material.Roughness == 0.4);
    CHECK(material.HairCard.StrandDirectionDegrees == 90);
    CHECK(material.HairCard.PrimaryShiftDegrees == -6);
    CHECK(material.HairCard.SecondaryShiftDegrees == 9);
    CHECK(material.HairCard.PrimaryWeight == 0.2F);
    CHECK(material.HairCard.SecondaryWeight == 0.15F);
    // Omitted controls keep the documented defaults.
    const std::string defaults = ReplaceInValid(MATERIAL, R"("name":"Wall","model":"hair_card")");
    REQUIRE(ParseSceneSource(defaults, scene, error) == SceneSourceStatus::Success);
    CHECK(scene.Materials[0].HairCard.PrimaryShiftDegrees == format::DEFAULT_HAIR_CARD_PRIMARY_SHIFT_DEGREES);
    CHECK(scene.Materials[0].HairCard.SecondaryWeight == format::DEFAULT_HAIR_CARD_SECONDARY_WEIGHT);
    RequireFailure(ReplaceInValid(MATERIAL, R"("name":"Wall","model":"hair_card",
                                  "hair":{"strand_direction_degrees":200})"),
                   SceneSourceStatus::InvalidValue,
                   "hair.strand_direction_degrees");
    RequireFailure(ReplaceInValid(MATERIAL, R"("name":"Wall","model":"hair_card",
                                  "hair":{"primary_shift_degrees":-45})"),
                   SceneSourceStatus::InvalidValue,
                   "hair.primary_shift_degrees");
    RequireFailure(ReplaceInValid(MATERIAL, R"("name":"Wall","model":"hair_card",
                                  "hair":{"secondary_weight":2})"),
                   SceneSourceStatus::InvalidValue,
                   "hair.secondary_weight");
    RequireFailure(ReplaceInValid(MATERIAL, R"("name":"Wall","model":"hair_card",
                                  "metallic":0.5)"),
                   SceneSourceStatus::InvalidValue,
                   "metallic");
    RequireFailure(ReplaceInValid(MATERIAL, R"("name":"Wall","model":"diffuse","hair":{})"),
                   SceneSourceStatus::InvalidValue,
                   "hair");
}

TEST_CASE("Scene source compiles closure programs into bounded register code", "[scene-source][program]")
{
    namespace format = ludus::content::scene_format;
    constexpr std::string_view MATERIAL = R"("name": "Wall", "model": "diffuse")";
    // A rusted metal: the diffuse rust weight is one minus the conductor weight; an unused
    // parameter is dropped, and equal inline constants share one slot.
    const std::string text = ReplaceInValid(MATERIAL, R"("name":"Wall","model":"program","metallic":0.75,
        "roughness":0.4,"program":{"version":1,
          "parameters":[{"name":"metal","input":"metallic"},
                        {"name":"rust","one_minus":"metal"},
                        {"name":"unused","add":[1,2]},
                        {"name":"tint","multiply":["rust",[0.6,0.3,0.1]]},
                        {"name":"rough","input":"roughness"},
                        {"name":"sheen_weight","lerp":[0,0.25,"rust"]}],
          "lobes":[{"operation":"diffuse","weight":"tint"},
                   {"operation":"conductor","weight":"metal","roughness":"rough","eta":[0.2,0.9,1.1],
                    "k":[3.9,2.4,2.2]},
                   {"operation":"cosine_power","weight":"sheen_weight","roughness":"rough","power":8}]})");
    SceneSource scene;
    SceneSourceError error;
    const SceneSourceStatus status = ParseSceneSource(text, scene, error);
    INFO(error.Message.View());
    REQUIRE(status == SceneSourceStatus::Success);
    const ludus::content::scene_source::SourceMaterial& material = scene.Materials[0];
    CHECK(material.Model == SourceMaterialModel::Program);
    CHECK(material.Metallic == 0.75);
    CHECK(material.Roughness == 0.4);
    const format::MaterialProgram& program = material.Program;
    REQUIRE(format::IsMaterialProgramValid(program) == true);
    // metal, rust, tint constant, tint, rough, two lerp constants and the lerp; "unused" and its
    // constants are dropped.
    CHECK(program.InstructionCount == 8);
    CHECK(program.ConstantCount == 3);
    REQUIRE(program.LobeCount == 3);
    CHECK(program.Lobes[0].Operation == format::MaterialLobeOperation::Diffuse);
    CHECK(program.Lobes[0].RoughnessRegister == format::NO_MATERIAL_PROGRAM_REGISTER);
    CHECK(program.Lobes[1].Operation == format::MaterialLobeOperation::Conductor);
    CHECK(program.Lobes[1].K[0] == 3.9F);
    CHECK(program.Lobes[2].Operation == format::MaterialLobeOperation::CosinePower);
    CHECK(program.Lobes[2].Power == 8);
    CHECK(program.Lobes[1].RoughnessRegister == program.Lobes[2].RoughnessRegister);
    CHECK(format::GetMaterialProgramCapabilities(program) ==
          (format::LUDUS_MATERIAL_CAPABILITY_CONTINUOUS_REFLECTION |
           format::LUDUS_MATERIAL_CAPABILITY_FIXED_DIMENSION_SAMPLER));
    // No register is read before it is written, and each live value keeps its own register.
    for (uint32 index = 0; index < program.InstructionCount; ++index)
    {
        CHECK(program.Instructions[index].Destination < format::MAX_MATERIAL_PROGRAM_REGISTERS);
    }
}

TEST_CASE("Scene source reads an Oren-Nayar lobe whose roughness is sigma in radians", "[scene-source][program]")
{
    namespace format = ludus::content::scene_format;
    constexpr std::string_view MATERIAL = R"("name": "Wall", "model": "diffuse")";
    const std::string text = ReplaceInValid(MATERIAL, R"("name":"Wall","model":"program","program":{"version":1,
          "parameters":[{"name":"albedo","input":"base_color"},{"name":"sigma","constant":0.5}],
          "lobes":[{"operation":"oren_nayar","weight":"albedo","roughness":"sigma"}]})");
    SceneSource scene;
    SceneSourceError error;
    const SceneSourceStatus status = ParseSceneSource(text, scene, error);
    INFO(error.Message.View());
    REQUIRE(status == SceneSourceStatus::Success);
    const format::MaterialProgram& program = scene.Materials[0].Program;
    REQUIRE(format::IsMaterialProgramValid(program) == true);
    REQUIRE(program.LobeCount == 1);
    CHECK(program.Lobes[0].Operation == format::MaterialLobeOperation::OrenNayar);
    REQUIRE(program.Lobes[0].RoughnessRegister < format::MAX_MATERIAL_PROGRAM_REGISTERS);
    CHECK(program.Constants[0][0] == 0.5F);
    CHECK(format::SupportsFixedDimensionReflection({ .Model = format::MaterialModel::Program }, program) == true);
    // Sigma is required, and the conductor and cosine-power parameters do not apply.
    const auto lobe = [MATERIAL](std::string_view body) {
        return ReplaceInValid(MATERIAL,
                              std::string(R"("name":"P","model":"program","program":{"version":1,"lobes":[)") +
                                  std::string(body) + "]}");
    };
    RequireFailure(lobe(R"({"operation":"oren_nayar","weight":1})"),
                   SceneSourceStatus::InvalidValue,
                   "program.lobes[0].roughness: is required");
    RequireFailure(lobe(R"({"operation":"oren_nayar","weight":1,"roughness":0.2,"power":4})"),
                   SceneSourceStatus::InvalidValue,
                   "program.lobes[0].power: does not apply");
    RequireFailure(lobe(R"({"operation":"oren","weight":1})"),
                   SceneSourceStatus::InvalidValue,
                   "cosine_power or oren_nayar");
}

TEST_CASE("Scene source shares equal inline constants between lobes", "[scene-source][program]")
{
    namespace format = ludus::content::scene_format;
    std::string lobes;
    for (usize i = 0; i < format::MAX_MATERIAL_PROGRAM_LOBES; ++i)
    {
        lobes += i == 0 ? "" : ",";
        lobes += R"({"operation":"conductor","weight":0.125,"roughness":0.5,"eta":[1,1,1],"k":[1,1,1]})";
    }
    const std::string text =
        ReplaceInValid(R"("name": "Wall", "model": "diffuse")",
                       R"("name":"Wall","model":"program","program":{"version":1,"lobes":[)" + lobes + "]}");
    SceneSource scene;
    SceneSourceError error;
    const SceneSourceStatus status = ParseSceneSource(text, scene, error);
    INFO(error.Message.View());
    REQUIRE(status == SceneSourceStatus::Success);
    // Sixteen inline operands become two values: one weight and one roughness register.
    CHECK(scene.Materials[0].Program.InstructionCount == 2);
    CHECK(scene.Materials[0].Program.ConstantCount == 2);
    CHECK(scene.Materials[0].Program.LobeCount == format::MAX_MATERIAL_PROGRAM_LOBES);
}

TEST_CASE("Scene source rejects closure programs it cannot compile", "[scene-source][program]")
{
    constexpr std::string_view MATERIAL = R"("name": "Wall", "model": "diffuse")";
    const auto program = [MATERIAL](std::string_view body) {
        return ReplaceInValid(MATERIAL, std::string(R"("name":"P","model":"program","program":)") + std::string(body));
    };
    RequireFailure(program(R"({"version":2,"lobes":[{"operation":"diffuse","weight":1}]})"),
                   SceneSourceStatus::InvalidValue,
                   "program.version");
    RequireFailure(program(R"({"version":1,"lobes":[]})"), SceneSourceStatus::Malformed, "program.lobes");
    RequireFailure(program(R"({"version":1,"lobes":[{"operation":"glass","weight":1}]})"),
                   SceneSourceStatus::InvalidValue,
                   "program.lobes[0].operation");
    RequireFailure(program(R"({"version":1,"lobes":[{"operation":"conductor","weight":1,"eta":[1,1,1],
                               "k":[1,1,1]}]})"),
                   SceneSourceStatus::InvalidValue,
                   "program.lobes[0].roughness: is required");
    RequireFailure(program(R"({"version":1,"lobes":[{"operation":"diffuse","weight":1,"power":4}]})"),
                   SceneSourceStatus::InvalidValue,
                   "program.lobes[0].power: does not apply");
    RequireFailure(program(R"({"version":1,"lobes":[{"operation":"diffuse","weight":"missing"}]})"),
                   SceneSourceStatus::UnresolvedReference,
                   "program.lobes[0].weight: names no earlier parameter");
    RequireFailure(program(R"({"version":1,"parameters":[{"name":"a","add":["a",1]}],
                               "lobes":[{"operation":"diffuse","weight":"a"}]})"),
                   SceneSourceStatus::UnresolvedReference,
                   "program.parameters[0].add[0]");
    RequireFailure(program(R"({"version":1,"parameters":[{"name":"a","constant":1},{"name":"a","constant":2}],
                               "lobes":[{"operation":"diffuse","weight":"a"}]})"),
                   SceneSourceStatus::InvalidValue,
                   "program.parameters[1].name: repeats");
    RequireFailure(program(R"({"version":1,"parameters":[{"name":"a","constant":1,"input":"metallic"}],
                               "lobes":[{"operation":"diffuse","weight":"a"}]})"),
                   SceneSourceStatus::InvalidValue,
                   "define exactly one of");
    RequireFailure(program(R"({"version":1,"parameters":[{"name":"a","input":"opacity"}],
                               "lobes":[{"operation":"diffuse","weight":"a"}]})"),
                   SceneSourceStatus::InvalidValue,
                   "program.parameters[0].input");
    RequireFailure(program(R"({"version":1,"parameters":[{"name":"a","lerp":[0,1]}],
                               "lobes":[{"operation":"diffuse","weight":"a"}]})"),
                   SceneSourceStatus::Malformed,
                   "three operands");
    RequireFailure(program(R"({"version":1,"lobes":[{"operation":"diffuse","weight":20000}]})"),
                   SceneSourceStatus::InvalidValue,
                   "program.lobes[0].weight");
    RequireFailure(ReplaceInValid(MATERIAL, R"("name":"P","model":"diffuse","program":{"version":1})"),
                   SceneSourceStatus::InvalidValue,
                   "program requires the program model");
    RequireFailure(ReplaceInValid(MATERIAL, R"("name":"P","model":"program")"),
                   SceneSourceStatus::Malformed,
                   "program: missing member");

    // Nine lobes exceed the lobe limit.
    std::string lobes;
    for (usize i = 0; i < 9; ++i)
    {
        lobes += i == 0 ? "" : ",";
        lobes += R"({"operation":"diffuse","weight":1})";
    }
    RequireFailure(program(R"({"version":1,"lobes":[)" + lobes + "]}"), SceneSourceStatus::Limit, "at most 8 lobes");
    // Eight lobe weights from a chain of sums, and one roughness read at the end, keep nine
    // values live from two constants.
    std::string chain = R"({"name":"r","constant":0.5},{"name":"x0","constant":0.1})";
    lobes.clear();
    for (usize i = 1; i <= 8; ++i)
    {
        const std::string name = "x" + std::to_string(i);
        chain += R"(,{"name":")" + name + R"(","add":["x)" + std::to_string(i - 1) + R"(","x0"]})";
        lobes += i == 1 ? "" : ",";
        lobes +=
            i < 8 ? R"({"operation":"diffuse","weight":")" + name + "\"}"
                  : R"({"operation":"conductor","weight":")" + name + R"(","roughness":"r","eta":[1,1,1],"k":[1,1,1]})";
    }
    RequireFailure(program(R"({"version":1,"parameters":[)" + chain + R"(],"lobes":[)" + lobes + "]}"),
                   SceneSourceStatus::Limit,
                   "live at once");
    // A chain of sums keeps few values live but loads nine distinct constants.
    std::string parameters = R"({"name":"s0","constant":1})";
    for (usize i = 1; i < 9; ++i)
    {
        parameters += R"(,{"name":"s)" + std::to_string(i) + R"(","add":["s)" + std::to_string(i - 1) + R"(",)" +
                      std::to_string(i + 1) + "]}";
    }
    RequireFailure(program(R"({"version":1,"parameters":[)" + parameters +
                           R"(],"lobes":[{"operation":"diffuse","weight":"s8"}]})"),
                   SceneSourceStatus::Limit,
                   "distinct constants");
}

TEST_CASE("Scene source camera, description and emission are optional", "[scene-source]")
{
    const std::string text = R"({"format": "ludus.scene", "version": 1, "name": "Bare",
        "materials": [{"name": "Grey", "model": "metallic_roughness", "base_color": [0.5, 0.5, 0.5]}],
        "objects": [{"name": "Triangle", "material": "Grey", "positions": [[0, 0, 0], [1, 0, 0], [0, 1, 0]],
                     "polygons": [[0, 1, 2]]}]})";
    SceneSource scene;
    SceneSourceError error;
    REQUIRE(ParseSceneSource(text, scene, error) == SceneSourceStatus::Success);
    CHECK(scene.Camera.IsPresent == false);
    CHECK(scene.Description.IsEmpty() == true);
    CHECK(scene.Materials[0].Metallic == 0.0);
    CHECK(scene.Materials[0].Roughness == 1.0);
    CHECK(scene.Materials[0].EmittedRadiance == math::Vector3d{});
    CHECK(scene.Materials[0].IsEmissionTwoSided == false);
    CHECK(scene.Lights.IsEmpty() == true);
}

TEST_CASE("Scene source reads point lights", "[scene-source][light]")
{
    const std::string text = MakeLitDocument(std::string("[") + std::string(POINT_LIGHT) +
                                             R"(, {"name": "Fill", "type": "point", "position": [-1, 2, 3],
                                                   "intensity": [0, 0, 1000000]}])");
    SceneSource scene;
    SceneSourceError error;
    INFO(error.Message.View());
    REQUIRE(ParseSceneSource(text, scene, error) == SceneSourceStatus::Success);
    REQUIRE(scene.Lights.GetSize() == 2);
    CHECK(scene.Lights[0].Name.GetView() == "Point");
    CHECK(scene.Lights[0].Kind == SourceLightKind::Point);
    CHECK(scene.Lights[0].PositionWorld == math::Vector3d{0, 0, 0.5});
    CHECK(scene.Lights[0].IntensityRgb == math::Vector3d{9, 4.5, 0});
    CHECK(scene.Lights[1].PositionWorld == math::Vector3d{-1, 2, 3});
    CHECK(scene.Lights[1].IntensityRgb == math::Vector3d{0, 0, 1000000});
    // The lights add to the polygon emitters rather than replacing them.
    CHECK(scene.Objects.GetSize() == 2);

    SceneSource empty;
    REQUIRE(ParseSceneSource(MakeLitDocument("[]"), empty, error) == SceneSourceStatus::Success);
    CHECK(empty.Lights.IsEmpty() == true);
}

TEST_CASE("Scene source rejects invalid lights", "[scene-source][light]")
{
    RequireFailure(MakeLitDocument(R"({"name": "Point"})"), SceneSourceStatus::Malformed, "lights: must be an array");
    RequireFailure(
        MakeLitDocument(R"([{"name": "Spot", "type": "spot", "position": [0, 0, 0], "intensity": [1, 1, 1]}])"),
        SceneSourceStatus::InvalidValue,
        "lights[0].type: must be \"point\"; for an area light, give a polygon object an emitting material");
    RequireFailure(MakeLitDocument(R"([{"name": "Point", "type": "point", "intensity": [1, 1, 1]}])"),
                   SceneSourceStatus::Malformed,
                   "lights[0].position: missing member");
    RequireFailure(
        MakeLitDocument(
            R"([{"name": "Point", "type": "point", "position": [0, 0, 0], "intensity": [1, 1, 1], "range": 2}])"),
        SceneSourceStatus::Malformed,
        "lights[0].range: unknown member");
    RequireFailure(
        MakeLitDocument(R"([{"name": "Point", "type": "point", "position": [0, 0, 0], "intensity": [1, -1, 1]}])"),
        SceneSourceStatus::InvalidValue,
        "lights[0].intensity[1]: must be in [0, 1000000] per channel");
    RequireFailure(
        MakeLitDocument(R"([{"name": "Point", "type": "point", "position": [0, 0, 0], "intensity": [1e7, 1, 1]}])"),
        SceneSourceStatus::InvalidValue,
        "lights[0].intensity[0]: must be in [0, 1000000] per channel");
    RequireFailure(
        MakeLitDocument(R"([{"name": "Point", "type": "point", "position": [0, 0, 2e6], "intensity": [1, 1, 1]}])"),
        SceneSourceStatus::InvalidValue,
        "lights[0].position[2]: is out of range");
    RequireFailure(MakeLitDocument(std::string("[") + std::string(POINT_LIGHT) + ", " + std::string(POINT_LIGHT) + "]"),
                   SceneSourceStatus::InvalidValue,
                   "lights[1].name: repeats a light name");

    std::string lights = "[";
    for (usize i = 0; i <= MAX_SCENE_SOURCE_LIGHTS; ++i)
    {
        lights += i == 0 ? "" : ", ";
        lights += R"({"name": "Light )" + std::to_string(i) +
                  R"(", "type": "point", "position": [0, 0, 0], "intensity": [1, 1, 1]})";
    }
    lights += ']';
    RequireFailure(MakeLitDocument(lights), SceneSourceStatus::Limit, "lights: has more than 128 lights");
}

TEST_CASE("Scene source rejects malformed envelopes and members", "[scene-source]")
{
    RequireFailure("{not json", SceneSourceStatus::Malformed, "not valid JSON");
    RequireFailure("[]", SceneSourceStatus::Malformed, "must be an object");
    RequireFailure(ReplaceInValid(R"("format": "ludus.scene",)", R"("format": "ludus.world",)"),
                   SceneSourceStatus::UnsupportedVersion,
                   "first member");
    RequireFailure(ReplaceInValid(R"("version": 1)", R"("version": 2)"), SceneSourceStatus::UnsupportedVersion, "1");
    // The format member must come first, so a prefix check classifies every valid file.
    RequireFailure(ReplaceInValid(R"("format": "ludus.scene",
  "version": 1,)",
                                  R"("version": 1,
  "format": "ludus.scene",)"),
                   SceneSourceStatus::UnsupportedVersion,
                   "first member");
    RequireFailure(ReplaceInValid(R"("name": "Test room",)", R"("name": "Test room", "units": "feet",)"),
                   SceneSourceStatus::Malformed,
                   "units: unknown member");
    RequireFailure(ReplaceInValid(R"("name": "Test room",)", ""), SceneSourceStatus::Malformed, "name: missing member");
    RequireFailure(ReplaceInValid(R"("name": "Test room",)", R"("name": "Test room", "name": "Again",)"),
                   SceneSourceStatus::Malformed,
                   "repeats a member");
    RequireFailure(ReplaceInValid(R"("name": "Test room",)", R"("name": "",)"),
                   SceneSourceStatus::InvalidValue,
                   "name: must not be empty");
}

TEST_CASE("Scene source rejects out-of-range materials and cameras", "[scene-source]")
{
    RequireFailure(ReplaceInValid("[0.8, 0.5, 0.25]", "[1.5, 0.5, 0.25]"),
                   SceneSourceStatus::InvalidValue,
                   "materials[0].base_color[0]: is out of range");
    RequireFailure(ReplaceInValid("[0.8, 0.5, 0.25]", "[0.8, 0.5]"),
                   SceneSourceStatus::Malformed,
                   "materials[0].base_color: must be an array of three numbers");
    RequireFailure(ReplaceInValid(R"("model": "diffuse",)", R"("model": "diffuse", "roughness": 0.5,)"),
                   SceneSourceStatus::Malformed,
                   "materials[0].roughness: applies to metallic_roughness only");
    RequireFailure(ReplaceInValid(R"("model": "diffuse")", R"("model": "phong")"),
                   SceneSourceStatus::InvalidValue,
                   "materials[0].model");
    RequireFailure(ReplaceInValid("[6, 5, 4]", "[6, -5, 4]"),
                   SceneSourceStatus::InvalidValue,
                   "materials[1].emission.radiance[1]: is out of range");
    RequireFailure(ReplaceInValid(R"("two_sided": true)", R"("two_sided": 1)"),
                   SceneSourceStatus::Malformed,
                   "materials[1].emission.two_sided: must be a boolean");
    RequireFailure(ReplaceInValid(R"({"name": "Light", "model")", R"({"name": "Wall", "model")"),
                   SceneSourceStatus::InvalidValue,
                   "materials[1].name: repeats a material name");
    RequireFailure(ReplaceInValid(R"("vertical_fov_degrees": 45)", R"("vertical_fov_degrees": 180)"),
                   SceneSourceStatus::InvalidValue,
                   "camera.vertical_fov_degrees");
    RequireFailure(ReplaceInValid(R"("target": [0, 0, -1])", R"("target": [0, 0, 3.4])"),
                   SceneSourceStatus::InvalidValue,
                   "camera.target: must differ from eye");
    RequireFailure(ReplaceInValid(R"("up": [0, 1, 0])", R"("up": [0, 0, 2])"),
                   SceneSourceStatus::InvalidValue,
                   "camera.up");
}

TEST_CASE("Scene source cameras take a physical block instead of or beside a field of view", "[scene-source][physical]")
{
    namespace camera = ludus::gameplay::camera;
    constexpr std::string_view FOV = R"("vertical_fov_degrees": 45)";
    SceneSource scene;
    SceneSourceError error;
    REQUIRE(ParseSceneSource(MakeDocument(VALID_OBJECTS), scene, error) == SceneSourceStatus::Success);
    CHECK(scene.Camera.HasPhysicalSettings == false);

    // A focal length replaces the field of view: 2 atan(12 / 50) behind a 24 mm high sensor.
    REQUIRE(ParseSceneSource(
                ReplaceInValid(FOV, R"("physical": {"lens": {"focal_length_mm": 50, "focus_distance": "infinity"}})"),
                scene,
                error) == SceneSourceStatus::Success);
    CHECK(scene.Camera.HasPhysicalSettings == true);
    CHECK(scene.Camera.Physical.Lens.Authority == camera::CameraFieldOfViewAuthority::FocalLength);
    CHECK(scene.Camera.Physical.Lens.IsFocusedAtInfinity == true);
    CHECK(math::Abs(scene.Camera.VerticalFovRadians - 2 * math::Atan2(12.0, 50.0)) < 1e-6);

    // Without a focal length the block adds aperture, shutter and exposure to the authored field of view.
    REQUIRE(
        ParseSceneSource(ReplaceInValid(FOV, R"("vertical_fov_degrees": 45, "physical": {"lens": {"f_number": 1.4}})"),
                         scene,
                         error) == SceneSourceStatus::Success);
    CHECK(scene.Camera.HasPhysicalSettings == true);
    CHECK(scene.Camera.Physical.Lens.FNumber == 1.4F);
    CHECK(scene.Camera.Physical.Lens.VerticalFov ==
          static_cast<ludus::foundation::float32>(scene.Camera.VerticalFovRadians));
    CHECK(math::Abs(scene.Camera.VerticalFovRadians - math::DegreesToRadians(45.0)) < 1e-12);

    RequireFailure(ReplaceInValid(FOV, R"("vertical_fov_degrees": 45, "physical": {"lens": {"focal_length_mm": 50}})"),
                   SceneSourceStatus::InvalidValue,
                   "camera.physical.lens.focal_length_mm: conflicts with the camera's vertical_fov_degrees; remove one "
                   "of the two");
    RequireFailure(ReplaceInValid(FOV, R"("physical": {})"),
                   SceneSourceStatus::Malformed,
                   "camera.physical.lens.focal_length_mm: is missing; add it, or give the camera a "
                   "vertical_fov_degrees");
    RequireFailure(ReplaceInValid(FOV, R"("vertical_fov_degrees": 45, "physical": {"lens": {"f_number": 0}})"),
                   SceneSourceStatus::InvalidValue,
                   "camera.physical.lens.f_number: 0 is outside 0.1 to 1000");
    RequireFailure(ReplaceInValid(FOV, R"("vertical_fov_degrees": 45, "physical": 3)"),
                   SceneSourceStatus::Malformed,
                   "camera.physical: must be an object");
    RequireFailure(ReplaceInValid(R"(, "vertical_fov_degrees": 45)", ""),
                   SceneSourceStatus::Malformed,
                   "camera.vertical_fov_degrees: missing member");
}

TEST_CASE("Scene source rejects unresolved references and invalid polygons", "[scene-source]")
{
    RequireFailure(ReplaceInValid(R"("material": "Wall")", R"("material": "Floor")"),
                   SceneSourceStatus::UnresolvedReference,
                   "objects[0].material: names no declared material");
    RequireFailure(ReplaceInValid(R"({"name": "Light", "material")", R"({"name": "Wall", "material")"),
                   SceneSourceStatus::InvalidValue,
                   "objects[1].name: repeats an object name");
    RequireFailure(ReplaceInValid("[[0, 1, 2, 3]]", "[[0, 1, 4]]"),
                   SceneSourceStatus::InvalidGeometry,
                   "objects[0].polygons[0][2]: names no position");
    RequireFailure(ReplaceInValid("[[0, 1, 2, 3]]", "[[0, 1]]"),
                   SceneSourceStatus::InvalidGeometry,
                   "objects[0].polygons[0]: must have 3 to 64 corners");
    RequireFailure(ReplaceInValid("[[0, 1, 2, 3]]", "[[0, 1, -2]]"),
                   SceneSourceStatus::Malformed,
                   "objects[0].polygons[0][2]: must be a nonnegative integer");
    // A repeated corner and a self-intersecting (bow-tie) order.
    for (const std::string_view polygon : {std::string_view("[[0, 1, 1, 2]]"), std::string_view("[[0, 2, 1, 3]]")})
    {
        INFO(polygon);
        RequireFailure(ReplaceInValid("[[0, 1, 2, 3]]", polygon),
                       SceneSourceStatus::InvalidGeometry,
                       "objects[0].polygons[0]: must be planar and strictly convex");
    }
    RequireFailure(ReplaceInValid("[-1, 1, -1]]", "[-1, 1, -0.9]]"),
                   SceneSourceStatus::InvalidGeometry,
                   "objects[0].polygons[0]: must be planar and strictly convex");
    // A reflex corner: the light's pentagon with its fourth corner pushed inside.
    RequireFailure(ReplaceInValid("[0, 1, 0.75]", "[0, 1, 0.25]"),
                   SceneSourceStatus::InvalidGeometry,
                   "objects[1].polygons[0]: must be planar and strictly convex");
    // Three collinear corners.
    RequireFailure(ReplaceInValid("[0, 1, 0.75]", "[0, 1, 0.5]"),
                   SceneSourceStatus::InvalidGeometry,
                   "objects[1].polygons[0]: must be planar and strictly convex");
    RequireFailure(ReplaceInValid("[-1, -1, -1], [1, -1, -1]", "[-1, -1, -1], [1e7, -1, -1]"),
                   SceneSourceStatus::InvalidValue,
                   "objects[0].positions[1][0]: is out of range");
}

constexpr std::string_view APERTURE_OBJECTS = R"([
    {"name": "Wall", "material": "Wall", "positions": [[-1, -1, -1], [1, -1, -1], [1, 1, -1], [-1, 1, -1]],
     "polygons": [[0, 1, 2, 3]]},
    {"name": "Slit", "material": "Wall",
     "aperture": {"center": [0, 0, 0], "normal": [0, 0, 1], "up": [0, 1, 0], "screen_width": 3,
                  "screen_height": 3, "slit_length": 0.8, "opening": 0.05}}
  ])";

/// Replace the first occurrence of `from` in the aperture document.
std::string ReplaceInAperture(std::string_view from, std::string_view to)
{
    std::string text = MakeDocument(APERTURE_OBJECTS);
    const usize at = text.find(from);
    REQUIRE(at != std::string::npos);
    text.replace(at, from.size(), to);
    return text;
}

TEST_CASE("Scene source expands an aperture into the screen around its slit", "[scene-source][aperture]")
{
    SceneSource scene;
    SceneSourceError error;
    REQUIRE(ParseSceneSource(MakeDocument(APERTURE_OBJECTS), scene, error) == SceneSourceStatus::Success);
    CHECK(scene.Objects[0].Aperture.IsPresent == false);
    const SourceObject& slit = scene.Objects[1];
    REQUIRE(slit.Aperture.IsPresent == true);
    CHECK(slit.Aperture.CenterWorld == math::Vector3d{});
    CHECK(slit.Aperture.NormalWorld == math::Vector3d{0, 0, 1});
    CHECK(slit.Aperture.UpWorld == math::Vector3d{0, 1, 0});
    CHECK(slit.Aperture.Shape.ScreenWidth == 3.0);
    CHECK(slit.Aperture.Shape.SlitLength == 0.8);
    CHECK(slit.Aperture.Shape.Opening == 0.05);
    // Left, right, above and below the slit: the corners a hand-written screen lists, exactly.
    REQUIRE(slit.PolygonVertexCounts.GetSize() == 4);
    REQUIRE(slit.PositionsWorld.GetSize() == 16);
    const math::Vector3d expected[] = {
        {-1.5, -1.5, 0},
        {-0.025, -1.5, 0},
        {-0.025, 1.5, 0},
        {-1.5, 1.5, 0},
        {0.025, -1.5, 0},
        {1.5, -1.5, 0},
        {1.5, 1.5, 0},
        {0.025, 1.5, 0},
        {-0.025, 0.4, 0},
        {0.025, 0.4, 0},
        {0.025, 1.5, 0},
        {-0.025, 1.5, 0},
        {-0.025, -1.5, 0},
        {0.025, -1.5, 0},
        {0.025, -0.4, 0},
        {-0.025, -0.4, 0},
    };
    for (usize i = 0; i < slit.PositionsWorld.GetSize(); ++i)
    {
        INFO(i);
        CHECK(slit.PositionsWorld[slit.PolygonIndices[i]] == expected[i]);
    }
}

TEST_CASE("Scene source places an aperture in its own frame", "[scene-source][aperture]")
{
    // Facing +x with the slit along +z: across the slit is Cross(up, normal) = +y.
    const std::string text = ReplaceInAperture(R"("center": [0, 0, 0], "normal": [0, 0, 1], "up": [0, 1, 0])",
                                               R"("center": [1, 2, 3], "normal": [2, 0, 0], "up": [0, 0, 1])");
    SceneSource scene;
    SceneSourceError error;
    REQUIRE(ParseSceneSource(text, scene, error) == SceneSourceStatus::Success);
    const SourceObject& slit = scene.Objects[1];
    CHECK(slit.Aperture.NormalWorld == math::Vector3d{1, 0, 0});
    // The first corner of the left quad: x = -1.5 across, y = -1.5 along.
    CHECK(slit.PositionsWorld[0] == math::Vector3d{1, 0.5, 1.5});
}

TEST_CASE("Scene source aperture opening may close the slit", "[scene-source][aperture]")
{
    SceneSource scene;
    SceneSourceError error;
    REQUIRE(ParseSceneSource(ReplaceInAperture(R"("opening": 0.05)", R"("opening": 0)"), scene, error) ==
            SceneSourceStatus::Success);
    // Only the two halves remain; they meet at the closed slit.
    CHECK(scene.Objects[1].PolygonVertexCounts.GetSize() == 2);
    REQUIRE(ParseSceneSource(ReplaceInAperture(R"("slit_length": 0.8)", R"("slit_length": 3)"), scene, error) ==
            SceneSourceStatus::Success);
    CHECK(scene.Objects[1].PolygonVertexCounts.GetSize() == 2);
}

TEST_CASE("Scene source rejects invalid apertures", "[scene-source][aperture]")
{
    RequireFailure(ReplaceInAperture(R"("opening": 0.05)", R"("opening": 3)"),
                   SceneSourceStatus::InvalidValue,
                   "objects[1].aperture.opening: must be at least 0 and less than screen_width");
    RequireFailure(ReplaceInAperture(R"("opening": 0.05)", R"("opening": -0.01)"),
                   SceneSourceStatus::InvalidValue,
                   "aperture.opening");
    RequireFailure(ReplaceInAperture(R"("slit_length": 0.8)", R"("slit_length": 4)"),
                   SceneSourceStatus::InvalidValue,
                   "objects[1].aperture.slit_length: must be positive and at most screen_height");
    RequireFailure(ReplaceInAperture(R"("screen_width": 3)", R"("screen_width": 0)"),
                   SceneSourceStatus::InvalidValue,
                   "objects[1].aperture.screen_width: is out of range");
    // The camera has an "up" too; replace the aperture's, which follows its normal.
    RequireFailure(
        ReplaceInAperture(R"("normal": [0, 0, 1], "up": [0, 1, 0])", R"("normal": [0, 0, 1], "up": [0, 1, 0.5])"),
        SceneSourceStatus::InvalidValue,
        "objects[1].aperture.up: must be perpendicular to the normal");
    RequireFailure(ReplaceInAperture(R"("normal": [0, 0, 1])", R"("normal": [0, 0, 0])"),
                   SceneSourceStatus::InvalidValue,
                   "objects[1].aperture.normal: must not be zero");
    RequireFailure(ReplaceInAperture(R"("center": [0, 0, 0])", R"("center": [999999, 0, 0])"),
                   SceneSourceStatus::InvalidValue,
                   "beyond the coordinate limit");
    RequireFailure(ReplaceInAperture(R"("opening": 0.05)", R"("opening": 0.05, "thickness": 0.01)"),
                   SceneSourceStatus::Malformed,
                   "objects[1].aperture.thickness: unknown member");
    RequireFailure(ReplaceInAperture(R"("material": "Wall",
     "aperture")",
                                     R"("material": "Wall", "polygons": [[0, 1, 2]],
     "aperture")"),
                   SceneSourceStatus::Malformed,
                   "an aperture object has no positions or polygons");
    RequireFailure(ReplaceInValid(R"("polygons": [[0, 1, 2, 3]])", R"("unused": 0)"),
                   SceneSourceStatus::Malformed,
                   "unknown member");
    RequireFailure(ReplaceInValid(R"(,
     "polygons": [[0, 1, 2, 3]])",
                                  ""),
                   SceneSourceStatus::Malformed,
                   "objects[0].polygons: missing member");
}

TEST_CASE("Aperture quads skip the parts a slit leaves without area", "[scene-source][aperture]")
{
    ApertureQuads quads;
    CHECK(BuildApertureQuads(
              {
                  .ScreenWidth = 1,
                  .ScreenHeight = 1,
                  .SlitLength = 0.5,
                  .Opening = 0.1,
              },
              quads) == true);
    CHECK(quads.Count == 4);
    CHECK(quads.Quads[2][0] == math::Vector3d{-0.05, 0.25, 0});
    CHECK(BuildApertureQuads({ .ScreenWidth = 1, .ScreenHeight = 1, .SlitLength = 1, .Opening = 0.1 }, quads) == true);
    CHECK(quads.Count == 2);
    const ApertureQuads before = quads;
    const ApertureShape invalid{ .ScreenWidth = 1, .ScreenHeight = 1, .SlitLength = 0.5, .Opening = 1 };
    CHECK(IsApertureShapeValid(invalid) == false);
    CHECK(BuildApertureQuads(invalid, quads) == false);
    CHECK(quads.Count == before.Count);
}

TEST_CASE("Scene source prefix detection needs the leading format member", "[scene-source]")
{
    CHECK(IsSceneSourcePrefix(MakeDocument(VALID_OBJECTS).substr(0, 40)) == true);
    CHECK(IsSceneSourcePrefix("{\"format\":\"ludus.scene\"") == true);
    CHECK(IsSceneSourcePrefix(" \n{ \"format\" :\t\"ludus.scene\", \"version\": 1") == true);
    CHECK(IsSceneSourcePrefix("{\"format\": \"ludus.scenery\"}") == false);
    CHECK(IsSceneSourcePrefix("{\"format\": \"ludus.scene") == false);
    CHECK(IsSceneSourcePrefix("{\"version\": 1, \"format\": \"ludus.scene\"}") == false);
    CHECK(IsSceneSourcePrefix("{\"asset\": {\"version\": \"2.0\"}}") == false);
    CHECK(IsSceneSourcePrefix("") == false);
}

TEST_CASE("Scene source reads one homogeneous absorbing medium interface", "[scene-source][medium]")
{
    constexpr std::string_view MODEL = R"({"name": "Wall", "model": "diffuse", "base_color": [0.8, 0.5, 0.25]})";
    constexpr std::string_view INK =
        R"({"name": "Wall", "model": "medium_interface", "medium": {"type": "homogeneous", "absorption": [0.5, 1, 2]}})";
    SceneSource scene;
    SceneSourceError error;
    REQUIRE(ParseSceneSource(ReplaceInValid(MODEL, INK), scene, error) == SceneSourceStatus::Success);
    CHECK(scene.Materials[0].Model == SourceMaterialModel::MediumInterface);
    CHECK(scene.Materials[0].MediumAbsorptionPerWorld == math::Vector3d{0.5, 1, 2});
    // Unsupported media are named as such, before their type-specific members are checked.
    RequireFailure(
        ReplaceInValid(
            MODEL,
            R"({"name": "Wall", "model": "medium_interface", "medium": {"type": "grid", "density": "fog.vdb"}})"),
        SceneSourceStatus::InvalidValue,
        "medium.type: is an unsupported medium type");
    RequireFailure(ReplaceInValid(MODEL,
                                  R"({"name": "Wall", "model": "medium_interface",
                                      "medium": {"type": "homogeneous", "absorption": [1, 1, 1], "scattering": [1, 1, 1]}})"),
                   SceneSourceStatus::Malformed,
                   "scattering");
    RequireFailure(ReplaceInValid(MODEL,
                                  R"({"name": "Wall", "model": "medium_interface",
                                      "medium": {"type": "homogeneous", "absorption": [-1, 1, 1]}})"),
                   SceneSourceStatus::InvalidValue,
                   "medium.absorption[0]");
    // A medium boundary has no surface terms.
    RequireFailure(ReplaceInValid(MODEL,
                                  R"({"name": "Wall", "model": "medium_interface", "base_color": [1, 1, 1],
                                      "medium": {"type": "homogeneous", "absorption": [1, 1, 1]}})"),
                   SceneSourceStatus::Malformed,
                   "base_color");
    // One bounded medium per scene.
    constexpr std::string_view LIGHT =
        R"({"name": "Light", "model": "metallic_roughness", "base_color": [0, 0, 0], "metallic": 0.25, "roughness": 0.5,
     "emission": {"radiance": [6, 5, 4], "two_sided": true}})";
    std::string twoMedia = ReplaceInValid(MODEL, INK);
    const usize light = twoMedia.find(LIGHT);
    REQUIRE(light != std::string::npos);
    twoMedia.replace(
        light,
        LIGHT.size(),
        R"({"name": "Light", "model": "medium_interface", "medium": {"type": "homogeneous", "absorption": [1, 1, 1]}})");
    RequireFailure(twoMedia, SceneSourceStatus::InvalidValue, "declares a second medium");
}

TEST_CASE("Scene source reads skin scattering distances", "[scene-source][skin]")
{
    constexpr std::string_view MODEL = R"({"name": "Wall", "model": "diffuse", "base_color": [0.8, 0.5, 0.25]})";
    SceneSource scene;
    SceneSourceError error;
    REQUIRE(ParseSceneSource(ReplaceInValid(MODEL,
                                            R"({"name": "Wall", "model": "skin", "base_color": [0.8, 0.5, 0.4],
                                                "roughness": 0.45, "scattering_distance": [0.012, 0.006, 0.003]})"),
                             scene,
                             error) == SceneSourceStatus::Success);
    CHECK(scene.Materials[0].Model == SourceMaterialModel::Skin);
    CHECK(scene.Materials[0].ScatteringDistance == math::Vector3d{0.012, 0.006, 0.003});
    CHECK(scene.Materials[0].Roughness == 0.45);
    CHECK(scene.Materials[0].Metallic == 0.0);
    // The distance is required, so a zero spread is a deliberate authored value.
    RequireFailure(ReplaceInValid(MODEL, R"({"name": "Wall", "model": "skin", "base_color": [0.8, 0.5, 0.4]})"),
                   SceneSourceStatus::Malformed,
                   "scattering_distance: missing member");
    RequireFailure(ReplaceInValid(MODEL,
                                  R"({"name": "Wall", "model": "skin", "base_color": [0.8, 0.5, 0.4],
                                      "scattering_distance": [0.012, -0.006, 0.003]})"),
                   SceneSourceStatus::InvalidValue,
                   "scattering_distance[1]");
    RequireFailure(ReplaceInValid(MODEL,
                                  R"({"name": "Wall", "model": "skin", "base_color": [0.8, 0.5, 0.4],
                                      "scattering_distance": [0.5, 0, 0]})"),
                   SceneSourceStatus::InvalidValue,
                   "scattering_distance[0]");
    // Skin is a dielectric, and only skin scatters.
    RequireFailure(ReplaceInValid(MODEL,
                                  R"({"name": "Wall", "model": "skin", "base_color": [0.8, 0.5, 0.4], "metallic": 0,
                                      "scattering_distance": [0, 0, 0]})"),
                   SceneSourceStatus::InvalidValue,
                   "skin is a dielectric");
    RequireFailure(ReplaceInValid(MODEL,
                                  R"({"name": "Wall", "model": "diffuse", "base_color": [0.8, 0.5, 0.4],
                                      "scattering_distance": [0, 0, 0]})"),
                   SceneSourceStatus::InvalidValue,
                   "scattering_distance requires the skin model");
}

TEST_CASE("Scene source reads a coated conductor's coat and conductor", "[scene-source][coated-conductor]")
{
    constexpr std::string_view MODEL = R"({"name": "Wall", "model": "diffuse", "base_color": [0.8, 0.5, 0.25]})";
    const auto makePaint = [](std::string_view coat, std::string_view conductor) {
        std::string material = R"({"name": "Wall", "model": "coated_conductor", "base_color": [1, 0.77, 0.34],
                                   "roughness": 0.3)";
        if (coat.empty() == false)
        {
            material += R"(, "coat": )";
            material += coat;
        }
        if (conductor.empty() == false)
        {
            material += R"(, "conductor": )";
            material += conductor;
        }
        material += '}';
        return material;
    };
    constexpr std::string_view COAT = R"({"alpha": 0.05, "eta": 1.5, "thickness": 0.01})";
    constexpr std::string_view GOLD = R"({"alpha": 0.09, "eta": [0.143, 0.374, 1.442], "k": [3.983, 2.385, 1.603]})";
    SceneSource scene;
    SceneSourceError error;
    REQUIRE(ParseSceneSource(ReplaceInValid(MODEL, makePaint(COAT, GOLD)), scene, error) == SceneSourceStatus::Success);
    const ludus::content::scene_source::SourceMaterial& paint = scene.Materials[0];
    CHECK(paint.Model == SourceMaterialModel::CoatedConductor);
    CHECK(paint.Coat.Alpha == 0.05);
    CHECK(paint.Coat.Eta == 1.5);
    CHECK(paint.Coat.Thickness == 0.01);
    CHECK(paint.Conductor.Alpha == 0.09);
    CHECK(paint.Conductor.Eta == math::Vector3d{0.143, 0.374, 1.442});
    CHECK(paint.Conductor.Extinction == math::Vector3d{3.983, 2.385, 1.603});
    // Base colour, metallic and roughness are the raster approximation; metallic defaults to a metal.
    CHECK(paint.Metallic == 1.0);
    CHECK(paint.Roughness == 0.3);
    // An index-matched coat (index 1, thickness 0) is the bare-conductor control.
    REQUIRE(ParseSceneSource(ReplaceInValid(MODEL, makePaint(R"({"alpha": 0.05, "eta": 1, "thickness": 0})", GOLD)),
                             scene,
                             error) == SceneSourceStatus::Success);
    CHECK(scene.Materials[0].Coat.Eta == 1.0);

    // Both layers are required, and each invalid field names its repair.
    RequireFailure(ReplaceInValid(MODEL, makePaint({}, GOLD)), SceneSourceStatus::Malformed, "coat: missing member");
    RequireFailure(ReplaceInValid(MODEL, makePaint(COAT, {})),
                   SceneSourceStatus::Malformed,
                   "conductor: missing member");
    RequireFailure(ReplaceInValid(MODEL, makePaint(R"({"alpha": 0.05, "eta": 1.5})", GOLD)),
                   SceneSourceStatus::Malformed,
                   "coat.thickness: missing member");
    RequireFailure(ReplaceInValid(MODEL, makePaint(R"({"alpha": 0.0005, "eta": 1.5, "thickness": 0.01})", GOLD)),
                   SceneSourceStatus::InvalidValue,
                   "coat.alpha: must be in [0.001, 1]; a smoother coat needs a delta interface, so use 0.001");
    RequireFailure(ReplaceInValid(MODEL, makePaint(R"({"alpha": 0.05, "eta": 0.8, "thickness": 0.01})", GOLD)),
                   SceneSourceStatus::InvalidValue,
                   "coat.eta: must be in [1, 10000]; use 1.5 for a clear varnish or 1 for no coat");
    RequireFailure(ReplaceInValid(MODEL, makePaint(R"({"alpha": 0.05, "eta": 1.5, "thickness": -0.1})", GOLD)),
                   SceneSourceStatus::InvalidValue,
                   "coat.thickness: must be in [0, 10000]; use 0 for a coat that absorbs nothing");
    RequireFailure(ReplaceInValid(MODEL, makePaint(COAT, R"({"alpha": 0, "eta": [1, 1, 1], "k": [2, 2, 2]})")),
                   SceneSourceStatus::InvalidValue,
                   "conductor.alpha: must be in [0.0001, 1]; use 0.0001 for a mirror-like conductor");
    RequireFailure(ReplaceInValid(MODEL, makePaint(COAT, R"({"alpha": 0.1, "eta": [0, 1, 1], "k": [2, 2, 2]})")),
                   SceneSourceStatus::InvalidValue,
                   "conductor.eta: requires positive RGB indices");
    RequireFailure(ReplaceInValid(MODEL, makePaint(COAT, R"({"alpha": 0.1, "eta": [1, 1, 1], "k": [2, -2, 2]})")),
                   SceneSourceStatus::InvalidValue,
                   "conductor.k[1]: must be in [0, 10000]; use 0 for a nonabsorbing index");
    // The coat belongs to the coated conductor, the conductor also to the mix.
    RequireFailure(ReplaceInValid(MODEL,
                                  R"({"name": "Wall", "model": "diffuse", "base_color": [0.8, 0.5, 0.4],
                                      "coat": {"alpha": 0.05, "eta": 1.5, "thickness": 0.01}})"),
                   SceneSourceStatus::InvalidValue,
                   "coat requires the coated_conductor model");
    RequireFailure(ReplaceInValid(MODEL,
                                  R"({"name": "Wall", "model": "diffuse", "base_color": [0.8, 0.5, 0.4],
                                      "conductor": {"alpha": 0.1, "eta": [1, 1, 1], "k": [2, 2, 2]}})"),
                   SceneSourceStatus::InvalidValue,
                   "conductor requires the mix or coated_conductor model");
}

TEST_CASE("Scene source reads and validates the typed eye controls", "[scene-source][eye]")
{
    constexpr std::string_view ORIGINAL = R"({"name": "Wall", "model": "diffuse", "base_color": [0.8, 0.5, 0.25]})";
    constexpr std::string_view EYE =
        R"({"name": "Wall", "model": "eye", "base_color": [1, 1, 1], "eye": {
              "cornea_index": 1, "iris_radius": 0.43, "limbus_radius": 0.95, "iris_depth": 0.24, "wetness": 0.65
            }})";
    SceneSource scene;
    SceneSourceError error;
    std::string text = ReplaceInValid(ORIGINAL, EYE);
    REQUIRE(ParseSceneSource(text, scene, error) == SceneSourceStatus::Success);
    CHECK(scene.Materials[0].Model == SourceMaterialModel::Eye);
    CHECK(scene.Materials[0].Eye.CorneaIndex == 1);
    CHECK(scene.Materials[0].Eye.LimbusRadius == 0.95F);
    constexpr std::string_view VALID_LIMBUS = "0.95";
    const usize field = text.find(VALID_LIMBUS);
    REQUIRE(field != std::string::npos);
    text.replace(field, VALID_LIMBUS.size(), "0.42");
    RequireFailure(text, SceneSourceStatus::InvalidValue, "eye.limbus_radius");
}
