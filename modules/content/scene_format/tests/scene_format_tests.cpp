// Header self-sufficiency and layout contract for Ludus::SceneFormat.

#include <ludus/content/scene_format/conductor_spectrum.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/scene_format/material.h>
#include <ludus/content/scene_format/material_program.h>
#include <ludus/content/scene_format/planar_mask.h>
#include <ludus/content/scene_format/terrain_layers.h>

#include <ludus/foundation/base/types.h>

#include <limits>

#include <catch2/catch_test_macros.hpp>

namespace format = ludus::content::scene_format;
using ludus::foundation::uint32;
using ludus::foundation::uint8;
using ludus::foundation::usize;

TEST_CASE("LUSCN record layouts match the wire format", "[scene_format]")
{
    REQUIRE(format::MAGIC.size() == 8);
    REQUIRE(format::MAGIC.back() == '\0');
    REQUIRE(sizeof(format::Header) == 68);
    REQUIRE(sizeof(format::VertexRecord) == 32);
    REQUIRE(sizeof(format::ObjectRecord) == 56);
    REQUIRE(format::NO_TEXTURE == 0xFFFFFFFFU);
}

TEST_CASE("Material capabilities decide pass requirements without model names", "[scene_format][materials]")
{
    using format::MaterialModel;
    const format::MaterialRequirement restricted = format::FIXED_DIMENSION_REFLECTION_REQUIREMENT;
    // The restricted sampler admits exactly the models the former model-name predicate listed.
    CHECK(format::SupportsFixedDimensionReflection(MaterialModel::MetallicRoughness) == true);
    CHECK(format::SupportsFixedDimensionReflection(MaterialModel::Diffuse) == true);
    CHECK(format::SupportsFixedDimensionReflection(MaterialModel::Conductor) == true);
    CHECK(format::SupportsFixedDimensionReflection(MaterialModel::DiffuseConductorMix) == true);
    CHECK(format::SupportsFixedDimensionReflection(MaterialModel::CoatedDiffuse) == false);
    CHECK(format::SupportsFixedDimensionReflection(MaterialModel::Dielectric) == false);
    CHECK(format::SupportsFixedDimensionReflection(MaterialModel::ThinDielectric) == false);
    CHECK(format::SupportsFixedDimensionReflection(MaterialModel::Unresolved) == false);
    CHECK(format::SupportsFixedDimensionReflection(MaterialModel::ProjectBrdf) == false);
    CHECK(format::GetMaterialCapabilities(MaterialModel::Unresolved) == 0);
    CHECK(format::SatisfiesMaterialRequirement(format::GetMaterialCapabilities(MaterialModel::CoatedDiffuse),
                                               restricted) == false);
    CHECK(format::SatisfiesMaterialRequirement(format::GetMaterialCapabilities(MaterialModel::CoatedDiffuse),
                                               format::MaterialRequirement{}) == true);

    format::MaterialScattering program = { .Model = MaterialModel::ProjectBrdf, .CoatingThickness = 0 };
    CHECK(format::SupportsFixedDimensionReflection(program) == false);
    program.CoatingThickness = 1;
    CHECK(format::SupportsFixedDimensionReflection(program) == true);
    CHECK(format::GetMaterialCapabilities(program) == (format::LUDUS_MATERIAL_CAPABILITY_CONTINUOUS_REFLECTION |
                                                       format::LUDUS_MATERIAL_CAPABILITY_FIXED_DIMENSION_SAMPLER));
    // A declared sampler does not hide a transport event the restricted estimator cannot consume.
    const format::MaterialCapabilityBits walking =
        format::GetMaterialCapabilities(program) | format::LUDUS_MATERIAL_CAPABILITY_INTERNAL_WALK;
    CHECK(format::SatisfiesMaterialRequirement(walking, restricted) == false);
}

namespace
{
/// A diffuse lobe weighted by one minus metallic, and a conductor weighted by metallic with
/// roughness from the surface: the built-in Mix written as a closure program.
format::MaterialProgram MakeMixProgram()
{
    using format::MaterialProgramOpcode;
    format::MaterialProgram program;
    program.InstructionCount = 3;
    program.Instructions[0] =
    {
        .Opcode = MaterialProgramOpcode::SurfaceInput,
        .Destination = 0,
        .OperandA = static_cast<ludus::foundation::uint8>(format::MaterialProgramInput::Metallic),
    };
    program.Instructions[1] = { .Opcode = MaterialProgramOpcode::OneMinus, .Destination = 1, .OperandA = 0 };
    program.Instructions[2] =
    {
        .Opcode = MaterialProgramOpcode::SurfaceInput,
        .Destination = 2,
        .OperandA = static_cast<ludus::foundation::uint8>(format::MaterialProgramInput::Roughness),
    };
    program.LobeCount = 2;
    program.Lobes[0] =
    {
        .Operation = format::MaterialLobeOperation::Diffuse,
        .WeightRegister = 1,
        .RoughnessRegister = format::NO_MATERIAL_PROGRAM_REGISTER,
    };
    program.Lobes[1] =
    {
        .Operation = format::MaterialLobeOperation::Conductor,
        .WeightRegister = 0,
        .RoughnessRegister = 2,
        .Eta = {{0.2F, 0.9F, 1.1F}},
        .K = {{3.9F, 2.4F, 2.2F}},
    };
    return program;
}
} // namespace

TEST_CASE("Closure programs validate every operand, slot and parameter", "[scene_format][materials]")
{
    const format::MaterialProgram valid = MakeMixProgram();
    REQUIRE(format::IsMaterialProgramValid(valid) == true);
    CHECK(sizeof(format::MaterialProgram) == format::MATERIAL_PROGRAM_BYTES);
    CHECK(format::GetMaterialProgramCapabilities(valid) == (format::LUDUS_MATERIAL_CAPABILITY_CONTINUOUS_REFLECTION |
                                                            format::LUDUS_MATERIAL_CAPABILITY_FIXED_DIMENSION_SAMPLER));
    CHECK(format::SatisfiesMaterialRequirement(format::GetMaterialProgramCapabilities(valid),
                                               format::FIXED_DIMENSION_REFLECTION_REQUIREMENT) == true);

    format::MaterialProgram program = valid;
    program.Version = 2;
    CHECK(format::IsMaterialProgramValid(program) == false);
    program = valid;
    // Register 3 is read before any instruction writes it.
    program.Instructions[1].OperandA = 3;
    CHECK(format::IsMaterialProgramValid(program) == false);
    program = valid;
    constexpr ludus::foundation::uint8 UNKNOWN_TAG = 200;
    program.Instructions[1].Opcode = static_cast<format::MaterialProgramOpcode>(UNKNOWN_TAG);
    CHECK(format::IsMaterialProgramValid(program) == false);
    program = valid;
    program.Instructions[0].OperandA = UNKNOWN_TAG;
    CHECK(format::IsMaterialProgramValid(program) == false);
    program = valid;
    program.Instructions[1].Reserved[0] = 1;
    CHECK(format::IsMaterialProgramValid(program) == false);
    program = valid;
    program.Instructions[3].Destination = 1;
    CHECK(format::IsMaterialProgramValid(program) == false);
    program = valid;
    program.Instructions[1].Destination = format::MAX_MATERIAL_PROGRAM_REGISTERS;
    CHECK(format::IsMaterialProgramValid(program) == false);
    program = valid;
    program.Instructions[0] = { .Opcode = format::MaterialProgramOpcode::Constant, .Destination = 0, .OperandA = 0 };
    CHECK(format::IsMaterialProgramValid(program) == false);
    program.ConstantCount = 1;
    program.Constants[0] = {{0.5F, 0.5F, 0.5F, 0}};
    CHECK(format::IsMaterialProgramValid(program) == true);
    program.Constants[0][1] = std::numeric_limits<format::float32>::quiet_NaN();
    CHECK(format::IsMaterialProgramValid(program) == false);
    program.Constants[0][1] = format::MAX_MATERIAL_PROGRAM_CONSTANT * 2;
    CHECK(format::IsMaterialProgramValid(program) == false);
    program = valid;
    program.Constants[1][0] = 1;
    CHECK(format::IsMaterialProgramValid(program) == false);

    program = valid;
    program.Lobes[0].RoughnessRegister = 2;
    CHECK(format::IsMaterialProgramValid(program) == false);
    program = valid;
    program.Lobes[1].RoughnessRegister = format::NO_MATERIAL_PROGRAM_REGISTER;
    CHECK(format::IsMaterialProgramValid(program) == false);
    program = valid;
    program.Lobes[1].Eta[0] = 0;
    CHECK(format::IsMaterialProgramValid(program) == false);
    program = valid;
    program.Lobes[0].Power = 1;
    CHECK(format::IsMaterialProgramValid(program) == false);
    program = valid;
    program.Lobes[1].Operation = format::MaterialLobeOperation::CosinePower;
    CHECK(format::IsMaterialProgramValid(program) == false);
    program.Lobes[1].Eta = {};
    program.Lobes[1].K = {};
    program.Lobes[1].Power = format::LUDUS_PROJECT_BRDF_MAX_POWER;
    CHECK(format::IsMaterialProgramValid(program) == true);
    program.Lobes[1].Power = format::LUDUS_PROJECT_BRDF_MAX_POWER + 1;
    CHECK(format::IsMaterialProgramValid(program) == false);
    // Oren-Nayar reads its sigma register and no conductor or cosine-power parameter.
    program = valid;
    program.Lobes[1].Operation = format::MaterialLobeOperation::OrenNayar;
    CHECK(format::IsMaterialProgramValid(program) == false);
    program.Lobes[1].Eta = {};
    program.Lobes[1].K = {};
    CHECK(format::IsMaterialProgramValid(program) == true);
    CHECK(format::GetMaterialProgramCapabilities(program) ==
          (format::LUDUS_MATERIAL_CAPABILITY_CONTINUOUS_REFLECTION |
           format::LUDUS_MATERIAL_CAPABILITY_FIXED_DIMENSION_SAMPLER));
    program.Lobes[1].Power = 1;
    CHECK(format::IsMaterialProgramValid(program) == false);
    program.Lobes[1].Power = 0;
    program.Lobes[1].RoughnessRegister = format::NO_MATERIAL_PROGRAM_REGISTER;
    CHECK(format::IsMaterialProgramValid(program) == false);
    program = valid;
    program.Lobes[2].WeightRegister = 1;
    CHECK(format::IsMaterialProgramValid(program) == false);
    program = valid;
    program.LobeCount = 0;
    CHECK(format::IsMaterialProgramValid(program) == false);
    program = valid;
    program.Lobes[0].Operation = static_cast<format::MaterialLobeOperation>(UNKNOWN_TAG);
    CHECK(format::IsMaterialProgramValid(program) == false);
}

TEST_CASE("Closure-program materials keep default scattering and take the program's capabilities",
          "[scene_format][materials]")
{
    format::MaterialScattering scattering;
    scattering.Model = format::MaterialModel::Program;
    CHECK(format::IsStoredMaterialScatteringValid(scattering) == true);
    CHECK(format::IsMaterialScatteringValid(scattering) == true);
    // The model alone guarantees nothing; the program declares the capabilities.
    CHECK(format::GetMaterialCapabilities(scattering) == 0);
    CHECK(format::SupportsFixedDimensionReflection(scattering) == false);
    const format::MaterialProgram program = MakeMixProgram();
    CHECK(format::SupportsFixedDimensionReflection(scattering, program) == true);
    format::MaterialScattering coated;
    coated.Model = format::MaterialModel::CoatedDiffuse;
    CHECK(format::SupportsFixedDimensionReflection(coated, program) == false);
    CHECK(format::GetMaterialModelBundleVersion(format::MaterialModel::Program) == format::VERSION_11);
    CHECK(format::IsSupportedVersion(format::VERSION_11) == true);
    // Its scattering fields keep their defaults, so equal programs cook to equal bytes.
    scattering.Eta[0] = 2;
    CHECK(format::IsStoredMaterialScatteringValid(scattering) == false);
    scattering = {};
    scattering.Model = format::MaterialModel::Program;
    scattering.CoatingThickness = 1;
    CHECK(format::IsMaterialScatteringValid(scattering) == false);
}

TEST_CASE("Triangle bake charts are deterministic, guttered and capacity bounded", "[scene_format]")
{
    format::BakeChartLayout layout;
    REQUIRE(format::TryMakeBakeChartLayout(5, layout) == true);
    REQUIRE(layout.Width == 16);
    REQUIRE(layout.Height == 8);
    REQUIRE(layout.TriangleCount == 5);
    format::float32 u = -1;
    format::float32 v = -1;
    REQUIRE(format::TryGetBakeChartUv(layout, 4, 0, u, v) == true);
    REQUIRE(u == 1.5F / 16);
    REQUIRE(v == 5.5F / 8);
    REQUIRE(format::TryGetBakeChartUv(layout, 4, 1, u, v) == true);
    REQUIRE(u == 2.5F / 16);
    REQUIRE(format::TryGetBakeChartUv(layout, 4, 2, u, v) == true);
    REQUIRE(v == 6.5F / 8);
    REQUIRE(format::TryGetBakeChartUv(layout, 5, 0, u, v) == false);
    REQUIRE(u == 1.5F / 16);
    REQUIRE(v == 6.5F / 8);
    REQUIRE(format::TryMakeBakeChartLayout(0, layout) == false);
    REQUIRE(layout.TriangleCount == 5);
    constexpr format::uint32 MAX_TRIANGLES = (format::MAX_BAKE_CHART_DIMENSION / format::BAKE_CHART_TILE_PIXELS) *
                                             (format::MAX_BAKE_CHART_DIMENSION / format::BAKE_CHART_TILE_PIXELS);
    REQUIRE(format::TryMakeBakeChartLayout(MAX_TRIANGLES, layout) == true);
    REQUIRE(layout.Width == format::MAX_BAKE_CHART_DIMENSION);
    REQUIRE(layout.Height == format::MAX_BAKE_CHART_DIMENSION);
    REQUIRE(format::TryMakeBakeChartLayout(MAX_TRIANGLES + 1, layout) == false);
    REQUIRE(layout.TriangleCount == MAX_TRIANGLES);
}

TEST_CASE("Hair cards store strand controls in LUSCN v13 and reflect as metallic/roughness",
          "[scene_format][materials][hair]")
{
    format::HairCardParameters parameters;
    parameters.StrandDirectionDegrees = 90;
    parameters.PrimaryShiftDegrees = -8;
    parameters.SecondaryShiftDegrees = 12;
    parameters.PrimaryWeight = 0.25F;
    parameters.SecondaryWeight = 0.5F;
    const format::MaterialScattering scattering = format::MakeHairCardScattering(parameters);
    CHECK(scattering.Model == format::MaterialModel::HairCard);
    CHECK(format::IsHairCardValid(scattering) == true);
    CHECK(format::IsMaterialScatteringValid(scattering) == true);
    CHECK(format::IsStoredMaterialScatteringValid(scattering) == true);
    const format::HairCardParameters read = format::GetHairCardParameters(scattering);
    CHECK(read.StrandDirectionDegrees == 90);
    CHECK(read.PrimaryShiftDegrees == -8);
    CHECK(read.SecondaryShiftDegrees == 12);
    CHECK(read.PrimaryWeight == 0.25F);
    CHECK(read.SecondaryWeight == 0.5F);
    CHECK(format::GetMaterialModelBundleVersion(format::MaterialModel::HairCard) == format::VERSION_13);
    CHECK(format::IsSupportedVersion(format::VERSION_13) == true);
    CHECK(format::SupportsFixedDimensionReflection(scattering) == true);
    // Ray and reference evaluators receive the metallic/roughness lobes; other models pass through.
    CHECK(format::GetSurfaceReflectionScattering(scattering).Model == format::MaterialModel::MetallicRoughness);
    format::MaterialScattering conductor;
    conductor.Model = format::MaterialModel::Conductor;
    conductor.AlphaU = 0.25F;
    conductor.AlphaV = 0.25F;
    CHECK(format::GetSurfaceReflectionScattering(conductor).AlphaU == 0.25F);
    CHECK(format::GetHairCardParameters(conductor).StrandDirectionDegrees == 0);
    // Every control is range checked, including non-finite values.
    const auto isValidWith = [&](auto edit) {
        format::HairCardParameters changed = parameters;
        edit(changed);
        return format::IsHairCardValid(format::MakeHairCardScattering(changed));
    };
    CHECK(isValidWith([](format::HairCardParameters& inoutValue) { inoutValue.StrandDirectionDegrees = 180; }) == true);
    CHECK(isValidWith([](format::HairCardParameters& inoutValue) { inoutValue.StrandDirectionDegrees = 181; }) ==
          false);
    CHECK(isValidWith([](format::HairCardParameters& inoutValue) {
              inoutValue.StrandDirectionDegrees = std::numeric_limits<format::float32>::quiet_NaN();
          }) == false);
    CHECK(isValidWith([](format::HairCardParameters& inoutValue) {
              inoutValue.PrimaryShiftDegrees = format::MAX_HAIR_CARD_SHIFT_DEGREES + 1;
          }) == false);
    CHECK(isValidWith([](format::HairCardParameters& inoutValue) {
              inoutValue.SecondaryShiftDegrees = -format::MAX_HAIR_CARD_SHIFT_DEGREES - 1;
          }) == false);
    CHECK(isValidWith([](format::HairCardParameters& inoutValue) { inoutValue.PrimaryWeight = -0.5F; }) == false);
    CHECK(isValidWith([](format::HairCardParameters& inoutValue) {
              inoutValue.SecondaryWeight = std::numeric_limits<format::float32>::infinity();
          }) == false);
    // Unused slots keep their defaults so equal controls cook to equal bytes.
    format::MaterialScattering changed = scattering;
    changed.K[2] = 1;
    CHECK(format::IsHairCardValid(changed) == false);
    changed = scattering;
    changed.AlphaU = 0.5F;
    CHECK(format::IsMaterialScatteringValid(changed) == false);
}

TEST_CASE("Medium interfaces store absorption in LUSCN v12 and are never surfaces", "[scene_format][materials][medium]")
{
    format::MaterialScattering scattering;
    scattering.Model = format::MaterialModel::MediumInterface;
    scattering.K = {{0.5F, 1, 2}};
    CHECK(format::IsMediumInterfaceValid(scattering) == true);
    CHECK(format::IsStoredMaterialScatteringValid(scattering) == true);
    // Surface evaluators reject it: it neither scatters nor occludes.
    CHECK(format::IsMaterialScatteringValid(scattering) == false);
    CHECK(format::GetMaterialCapabilities(scattering) == 0);
    CHECK(format::GetMaterialModelBundleVersion(format::MaterialModel::MediumInterface) == format::VERSION_12);
    CHECK(format::IsSupportedVersion(format::VERSION_12) == true);
    // Vacuum is admitted; negative, nonfinite and oversized absorption is not.
    scattering.K = {};
    CHECK(format::IsStoredMaterialScatteringValid(scattering) == true);
    for (const format::float32 invalid : {-1.0F,
                                          std::numeric_limits<format::float32>::quiet_NaN(),
                                          format::MAX_MEDIUM_ABSORPTION_PER_WORLD * 2,
                                          std::numeric_limits<format::float32>::infinity()})
    {
        scattering.K = {{0, invalid, 0}};
        CHECK(format::IsStoredMaterialScatteringValid(scattering) == false);
    }
    // Every other field is the index-matched default.
    scattering.K = {};
    scattering.Eta = {{1.5F, 1.5F, 1.5F}};
    CHECK(format::IsStoredMaterialScatteringValid(scattering) == false);
    scattering = {};
    scattering.Model = format::MaterialModel::MediumInterface;
    scattering.AlphaU = .5F;
    CHECK(format::IsStoredMaterialScatteringValid(scattering) == false);
}

TEST_CASE("Skin stores scattering distances in LUSCN v14 and reflects like metallic-roughness",
          "[scene_format][materials][skin]")
{
    format::MaterialScattering scattering;
    scattering.Model = format::MaterialModel::Skin;
    scattering.K = {{0.012F, 0.006F, 0.003F}};
    CHECK(format::IsMaterialScatteringValid(scattering) == true);
    CHECK(format::IsStoredMaterialScatteringValid(scattering) == true);
    // The surface reflection is the metallic-roughness dielectric, so fixed-dimension estimators accept it.
    CHECK(format::GetMaterialCapabilities(scattering) ==
          format::GetMaterialCapabilities(format::MaterialModel::MetallicRoughness));
    CHECK(format::SupportsFixedDimensionReflection(scattering) == true);
    CHECK(format::GetMaterialModelBundleVersion(format::MaterialModel::Skin) == format::VERSION_14);
    CHECK(format::IsSupportedVersion(format::VERSION_14) == true);
    // Ray and reference evaluators receive the metallic/roughness dielectric lobes.
    CHECK(format::GetSurfaceReflectionScattering(scattering).Model == format::MaterialModel::MetallicRoughness);
    // Zero distance is admitted: it reproduces the unfiltered metallic-roughness lighting.
    scattering.K = {};
    CHECK(format::IsMaterialScatteringValid(scattering) == true);
    scattering.K = {{format::MAX_SKIN_SCATTERING_DISTANCE, 0, 0}};
    CHECK(format::IsMaterialScatteringValid(scattering) == true);
    for (const format::float32 invalid : {-0.001F,
                                          std::numeric_limits<format::float32>::quiet_NaN(),
                                          format::MAX_SKIN_SCATTERING_DISTANCE * 2,
                                          std::numeric_limits<format::float32>::infinity()})
    {
        scattering.K = {{0, 0, invalid}};
        CHECK(format::IsMaterialScatteringValid(scattering) == false);
    }
    // Every other field keeps its default, so equal skin materials cook to equal bytes.
    scattering.K = {};
    scattering.Eta = {{1.4F, 1.4F, 1.4F}};
    CHECK(format::IsMaterialScatteringValid(scattering) == false);
    scattering = {};
    scattering.Model = format::MaterialModel::Skin;
    scattering.AlphaU = .5F;
    scattering.AlphaV = .5F;
    CHECK(format::IsMaterialScatteringValid(scattering) == false);
    scattering = {};
    scattering.Model = format::MaterialModel::Skin;
    scattering.CoatingThickness = 0;
    CHECK(format::IsMaterialScatteringValid(scattering) == false);
}

TEST_CASE("Coated conductors store a coat and a conductor alpha in LUSCN v15 and declare an internal walk",
          "[scene_format][materials][coating]")
{
    format::MaterialScattering scattering;
    scattering.Model = format::MaterialModel::CoatedConductor;
    scattering.Eta = {{0.2F, 0.92F, 1.1F}};
    scattering.K = {{3.9F, 2.45F, 2.14F}};
    scattering.AlphaU = 0.05F; // The coat.
    scattering.AlphaV = 0.3F;  // The conductor beneath it.
    CHECK(format::IsMaterialScatteringValid(scattering) == true);
    CHECK(format::IsStoredMaterialScatteringValid(scattering) == true);
    CHECK(format::IsCoatedModel(format::MaterialModel::CoatedConductor) == true);
    CHECK(format::IsCoatedModel(format::MaterialModel::CoatedDiffuse) == true);
    CHECK(format::IsCoatedModel(format::MaterialModel::Conductor) == false);
    CHECK(format::HasRoughConductorLobe(format::MaterialModel::CoatedConductor) == false);
    // The layer has the coated-diffuse contract: continuous reflection estimated by an internal walk. Restricted
    // fixed-dimension estimators therefore identify the internal walk and the missing fixed sampler.
    const format::MaterialCapabilityBits capabilities = format::GetMaterialCapabilities(scattering);
    CHECK(capabilities == format::GetMaterialCapabilities(format::MaterialModel::CoatedDiffuse));
    CHECK((capabilities & format::LUDUS_MATERIAL_CAPABILITY_INTERNAL_WALK) != 0);
    CHECK((capabilities & format::LUDUS_MATERIAL_CAPABILITY_FIXED_DIMENSION_SAMPLER) == 0);
    CHECK(format::SupportsFixedDimensionReflection(scattering) == false);
    CHECK(format::SatisfiesMaterialRequirement(capabilities, format::MaterialRequirement{}) == true);
    CHECK(format::GetMaterialModelBundleVersion(format::MaterialModel::CoatedConductor) == format::VERSION_15);
    CHECK(format::IsSupportedVersion(format::VERSION_15) == true);
    CHECK(format::IsSupportedVersion(format::VERSION_18) == true);
    CHECK(format::IsSupportedVersion(format::VERSION_19) == true);
    CHECK(format::IsSupportedVersion(format::VERSION_20) == true);
    CHECK(format::IsSupportedVersion(format::VERSION_21) == true);
    CHECK(format::IsSupportedVersion(format::VERSION_22) == true);
    CHECK(format::IsSupportedVersion(format::VERSION_23) == true);
    CHECK(format::IsSupportedVersion(format::VERSION_24) == true);
    CHECK(format::IsSupportedVersion(format::VERSION_25) == true);
    CHECK(format::IsSupportedVersion(format::VERSION_26) == true);
    CHECK(format::IsSupportedVersion(format::VERSION_27) == true);
    CHECK(format::IsSupportedVersion(format::VERSION_27 + 1) == false);
    CHECK(format::AreLightFlagsValid(format::VERSION_26, format::LIGHT_DIRECTIONAL, format::LIGHT_ENABLED) == true);
    CHECK(format::AreLightFlagsValid(format::VERSION_26, format::LIGHT_DIRECTIONAL, format::LIGHT_FLAGS) == false);
    CHECK(format::AreLightFlagsValid(format::VERSION_27, format::LIGHT_DIRECTIONAL, format::LIGHT_FLAGS) == true);
    CHECK(format::AreLightFlagsValid(format::VERSION_27, format::LIGHT_POINT, format::LIGHT_ANGULAR_RADIUS) == false);
    CHECK(format::AreLightFlagsValid(format::VERSION_27, format::LIGHT_DIRECTIONAL, format::LIGHT_FLAGS + 1) == false);
    CHECK(format::HasFoliage(format::VERSION_23) == false);
    CHECK(format::HasFoliage(format::VERSION_24) == true);
    CHECK(format::HasTerrainLayerMaps(format::VERSION_21) == false);
    CHECK(format::HasTerrainLayerMaps(format::VERSION_22) == true);
    CHECK(format::HasAnalyticSurfaces(format::VERSION_20) == false);
    CHECK(format::HasAnalyticSurfaces(format::VERSION_21) == true);
    CHECK(format::IsAnalyticSurfaceKind(format::VERSION_20, format::ANALYTIC_PLANE) == false);
    CHECK(format::IsAnalyticSurfaceKind(format::VERSION_21, format::ANALYTIC_PLANE) == true);
    CHECK(format::IsAnalyticSurfaceKind(format::VERSION_22, format::ANALYTIC_HALF_PLANE) == false);
    CHECK(format::IsAnalyticSurfaceKind(format::VERSION_23, format::ANALYTIC_HALF_PLANE) == true);
    CHECK(format::IsAnalyticSurfaceKind(format::VERSION_23, format::ANALYTIC_HALF_PLANE + 1) == false);
    CHECK(format::IsAnalyticSurfaceKind(format::VERSION_24, format::ANALYTIC_PLANAR_MASK) == false);
    CHECK(format::IsAnalyticSurfaceKind(format::VERSION_25, format::ANALYTIC_PLANAR_MASK) == true);
    CHECK(format::IsAnalyticSurfaceKind(format::VERSION_25, format::ANALYTIC_PLANAR_MASK + 1) == false);
    CHECK(format::AreMaterialEmissionFlagsValid(format::VERSION_17, format::EMISSION_DISPLAY_ONLY, 0, true) == false);
    CHECK(format::AreMaterialEmissionFlagsValid(format::VERSION_18, format::EMISSION_DISPLAY_ONLY, 0, true) == true);
    CHECK(format::AreMaterialEmissionFlagsValid(format::VERSION_18, format::EMISSION_DISPLAY_ONLY, 1, true) == false);
    CHECK(format::AreMaterialEmissionFlagsValid(format::VERSION_18,
                                                format::EMISSION_DISPLAY_ONLY | format::EMISSION_HAS_POWER,
                                                0,
                                                true) == false);
    CHECK(format::LAST_MATERIAL_MODEL == format::MaterialModel::AnisotropicMetal);
    // Each alpha, the coat index, the thickness and the conductor constants keep the shared bounds.
    for (const format::float32 invalid : {0.0F, 1.5F, std::numeric_limits<format::float32>::quiet_NaN()})
    {
        format::MaterialScattering changed = scattering;
        changed.AlphaU = invalid;
        CHECK(format::IsMaterialScatteringValid(changed) == false);
        changed = scattering;
        changed.AlphaV = invalid;
        CHECK(format::IsMaterialScatteringValid(changed) == false);
    }
    format::MaterialScattering changed = scattering;
    changed.CoatingThickness = -1;
    CHECK(format::IsMaterialScatteringValid(changed) == false);
    changed = scattering;
    changed.K[1] = -1;
    CHECK(format::IsMaterialScatteringValid(changed) == false);
    changed = scattering;
    changed.Eta[2] = 0;
    CHECK(format::IsMaterialScatteringValid(changed) == false);
}

TEST_CASE("Dielectrics declare dispersion as an index n_d and an Abbe number", "[scene_format][materials][dielectric]")
{
    using ludus::foundation::float64;
    const auto magnitude = [](float64 value) { return value < 0 ? -value : value; };
    // pbrt-v4's glass-F11 as the pbrt importers declare it.
    constexpr format::DielectricDispersion FLINT{ .IndexD = 1.784743F, .AbbeNumber = 25.7F };
    for (const format::MaterialModel model : {format::MaterialModel::Dielectric, format::MaterialModel::ThinDielectric})
    {
        CAPTURE(static_cast<format::uint32>(model));
        const format::MaterialScattering scattering = format::MakeDielectricScattering(model, FLINT);
        CHECK(format::IsMaterialScatteringValid(scattering) == true);
        CHECK(format::IsStoredMaterialScatteringValid(scattering) == true);
        // n_d fills every Eta channel and V_d is K[0]; the declaration reads back unchanged.
        CHECK(scattering.Eta[0] == FLINT.IndexD);
        CHECK(scattering.Eta[2] == FLINT.IndexD);
        CHECK(scattering.K[0] == FLINT.AbbeNumber);
        CHECK(format::GetDielectricDispersion(scattering).IndexD == FLINT.IndexD);
        CHECK(format::GetDielectricDispersion(scattering).AbbeNumber == FLINT.AbbeNumber);
        CHECK(format::GetMaterialCapabilities(scattering) == format::GetMaterialCapabilities(model));
    }
    // Other models carry no dispersion.
    format::MaterialScattering conductor;
    conductor.Model = format::MaterialModel::Conductor;
    conductor.K = {{3, 3, 3}};
    CHECK(format::GetDielectricDispersion(conductor).AbbeNumber == 0);
    // The Cauchy equation n = A + B / lambda^2 through n_d with n_F - n_C = (n_d - 1) / V_d, checked in float64
    // against its defining properties rather than its expression.
    const auto index = [&](format::float32 nanometers) {
        return static_cast<float64>(format::ComputeDielectricIndex(FLINT, nanometers));
    };
    const float64 indexD = static_cast<float64>(FLINT.IndexD);
    constexpr float64 INDEX_TOLERANCE = 1e-6;
    CHECK(magnitude(index(format::LUDUS_DIELECTRIC_D_LINE_NANOMETERS) - indexD) <= INDEX_TOLERANCE);
    CHECK(magnitude(index(format::LUDUS_DIELECTRIC_F_LINE_NANOMETERS) -
                    index(format::LUDUS_DIELECTRIC_C_LINE_NANOMETERS) -
                    (indexD - 1) / static_cast<float64>(FLINT.AbbeNumber)) <= INDEX_TOLERANCE);
    // (n - A) lambda^2 is the same constant B at every wavelength; normal dispersion makes blue refract more.
    const float64 lineD = static_cast<float64>(format::LUDUS_DIELECTRIC_D_LINE_NANOMETERS);
    const float64 cauchyA = indexD - (index(400) - indexD) / (lineD * lineD / (400.0 * 400.0) - 1);
    const float64 cauchyB = (index(400) - cauchyA) * 400.0 * 400.0;
    for (const format::float32 nanometers : {380.0F, 486.1327F, 550.0F, 656.2725F, 780.0F})
    {
        CAPTURE(nanometers);
        const float64 wavelength = static_cast<float64>(nanometers);
        CHECK(magnitude((index(nanometers) - cauchyA) * wavelength * wavelength - cauchyB) <= cauchyB * 1e-4);
    }
    CHECK(index(380) > index(550));
    CHECK(index(550) > index(780));
    // RGB transport (zero wavelength) and a nondispersive index both use n_d.
    CHECK(format::ComputeDielectricIndex(FLINT, 0) == FLINT.IndexD);
    CHECK(format::ComputeDielectricIndex({ .IndexD = 1.5F, .AbbeNumber = 0 }, 400) == 1.5F);
    // Admission: an Abbe number in [MIN, MAX] above an index of one, or zero; K[1..2] stay zero.
    CHECK(format::IsDielectricDispersionValid({ .IndexD = 1.5F, .AbbeNumber = format::MIN_DIELECTRIC_ABBE_NUMBER }) ==
          true);
    CHECK(format::IsDielectricDispersionValid({ .IndexD = 1.5F, .AbbeNumber = format::MAX_DIELECTRIC_ABBE_NUMBER }) ==
          true);
    CHECK(format::IsDielectricDispersionValid({ .IndexD = 0.8F, .AbbeNumber = 0 }) == true);
    for (const format::DielectricDispersion invalid : {
             format::DielectricDispersion{ .IndexD = 1.5F, .AbbeNumber = format::MIN_DIELECTRIC_ABBE_NUMBER * 0.5F },
             format::DielectricDispersion{ .IndexD = 1.5F, .AbbeNumber = format::MAX_DIELECTRIC_ABBE_NUMBER * 2 },
             format::DielectricDispersion{ .IndexD = 1.5F, .AbbeNumber = -30 },
             format::DielectricDispersion
             {
                 .IndexD = 1.5F,
                 .AbbeNumber = std::numeric_limits<format::float32>::quiet_NaN(),
             },
             format::DielectricDispersion{ .IndexD = 0.8F, .AbbeNumber = 30 },
             format::DielectricDispersion{ .IndexD = 1, .AbbeNumber = 30 },
         })
    {
        CAPTURE(invalid.IndexD, invalid.AbbeNumber);
        CHECK(format::IsDielectricDispersionValid(invalid) == false);
        CHECK(format::IsMaterialScatteringValid(
                  format::MakeDielectricScattering(format::MaterialModel::Dielectric, invalid)) == false);
    }
    format::MaterialScattering stray = format::MakeDielectricScattering(format::MaterialModel::Dielectric, FLINT);
    stray.K[1] = 1;
    CHECK(format::IsMaterialScatteringValid(stray) == false);
}

TEST_CASE("Material program decode rejects invalid extents without replacing the output", "[scene_format][materials]")
{
    const format::MaterialProgram original = MakeMixProgram();
    format::MaterialProgramBytes bytes{};
    format::EncodeMaterialProgram(original, bytes);

    format::MaterialProgram decoded{};
    REQUIRE(format::DecodeMaterialProgram(bytes, decoded) == true);
    REQUIRE(decoded.LobeCount == original.LobeCount);
    REQUIRE(decoded.InstructionCount == original.InstructionCount);

    format::MaterialProgram preserved = original;
    preserved.LobeCount = 1;
    REQUIRE_FALSE(format::DecodeMaterialProgram({nullptr, bytes.GetSize()}, preserved));
    REQUIRE_FALSE(format::DecodeMaterialProgram({bytes.GetData(), bytes.GetSize() - 1}, preserved));
    REQUIRE_FALSE(format::DecodeMaterialProgram({}, preserved));
    format::MaterialProgramBytes preservedBytes{};
    format::EncodeMaterialProgram(preserved, preservedBytes);
    format::MaterialProgram expected = original;
    expected.LobeCount = 1;
    format::MaterialProgramBytes expectedBytes{};
    format::EncodeMaterialProgram(expected, expectedBytes);
    CHECK(preservedBytes == expectedBytes);
}

TEST_CASE("An eye validates its cornea and ordered globe extents in LUSCN v16", "[scene_format][materials][eye]")
{
    const format::EyeParameters defaults;
    const format::MaterialScattering eye = format::MakeEyeScattering(defaults);
    CHECK(format::GetEyeParameters(eye) == defaults);
    CHECK(format::IsStoredMaterialScatteringValid(eye) == true);
    CHECK(format::GetMaterialModelBundleVersion(eye.Model) == format::VERSION_16);
    CHECK(format::IsSupportedVersion(format::VERSION_16) == true);
    CHECK(format::RequiresZeroMetallic(eye.Model) == true);
    CHECK(format::GetSurfaceReflectionScattering(eye).Model == format::MaterialModel::MetallicRoughness);

    format::EyeParameters parameters = defaults;
    parameters.CorneaIndex = 1;
    parameters.Wetness = 0;
    CHECK(format::IsEyeParametersValid(parameters) == true);
    parameters.CorneaIndex = 0.99F;
    CHECK(format::IsEyeParametersValid(parameters) == false);
    parameters = defaults;
    parameters.LimbusRadius = parameters.IrisRadius;
    CHECK(format::IsStoredMaterialScatteringValid(format::MakeEyeScattering(parameters)) == false);
    parameters = defaults;
    parameters.IrisDepth = std::numeric_limits<format::float32>::quiet_NaN();
    CHECK(format::IsEyeParametersValid(parameters) == false);
}

TEST_CASE("Measured conductor spectra reproduce their tabulated indices",
          "[scene_format][materials][conductor-spectrum]")
{
    using format::ConductorSpectrum;
    using ludus::foundation::uint32;
    const ConductorSpectrum measured[] = {
        ConductorSpectrum::Silver,
        ConductorSpectrum::Aluminium,
        ConductorSpectrum::Gold,
        ConductorSpectrum::Copper,
    };
    REQUIRE(static_cast<uint32>(format::LAST_CONDUCTOR_SPECTRUM) == format::LUDUS_CONDUCTOR_SPECTRUM_MEASURED_COUNT);
    uint32 total = 0;
    for (const ConductorSpectrum spectrum : measured)
    {
        const uint32 tag = static_cast<uint32>(spectrum);
        CAPTURE(tag);
        const uint32 first = format::LUDUS_CONDUCTOR_SPECTRUM_FIRST_SAMPLE[tag - 1];
        const uint32 count = format::LUDUS_CONDUCTOR_SPECTRUM_SAMPLES[tag - 1];
        // The spectra are stored back to back, each within the search bound.
        CHECK(first == total);
        CHECK(count >= 2);
        CHECK(count <= format::LUDUS_CONDUCTOR_SPECTRUM_MAX_SAMPLES);
        total += count;
        // Each table brackets the spectral sensor's range with strictly increasing wavelengths.
        CHECK(format::LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[first] <=
              format::LUDUS_CONDUCTOR_SPECTRUM_MINIMUM_NANOMETERS);
        CHECK(format::LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[first + count - 1] >=
              format::LUDUS_CONDUCTOR_SPECTRUM_MAXIMUM_NANOMETERS);
        CHECK(format::LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[first + 1] >
              format::LUDUS_CONDUCTOR_SPECTRUM_MINIMUM_NANOMETERS);
        CHECK(format::LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[first + count - 2] <
              format::LUDUS_CONDUCTOR_SPECTRUM_MAXIMUM_NANOMETERS);
        for (uint32 sample = first; sample < first + count; ++sample)
        {
            CAPTURE(sample);
            const format::float32 wavelength = format::LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[sample];
            if (sample > first)
            {
                CHECK(wavelength > format::LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[sample - 1]);
            }
            CHECK(format::LUDUS_CONDUCTOR_SPECTRUM_REAL[sample] > 0);
            CHECK(format::LUDUS_CONDUCTOR_SPECTRUM_EXTINCTION[sample] > 0);
            // Every tabulated pair is reproduced exactly at its wavelength.
            const format::ConductorIndex index = format::ComputeConductorSpectrumIndex(spectrum, wavelength);
            CHECK(index.Real == format::LUDUS_CONDUCTOR_SPECTRUM_REAL[sample]);
            CHECK(index.Extinction == format::LUDUS_CONDUCTOR_SPECTRUM_EXTINCTION[sample]);
            if (sample + 1 < first + count)
            {
                // Halfway between two samples lies the mean of their indices.
                const format::float32 next = format::LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[sample + 1];
                const format::ConductorIndex middle =
                    format::ComputeConductorSpectrumIndex(spectrum, (wavelength + next) * 0.5F);
                constexpr format::float32 INTERPOLATION_TOLERANCE = 1e-5F;
                const format::float32 realMean = (format::LUDUS_CONDUCTOR_SPECTRUM_REAL[sample] +
                                                  format::LUDUS_CONDUCTOR_SPECTRUM_REAL[sample + 1]) *
                                                 0.5F;
                const format::float32 extinctionMean = (format::LUDUS_CONDUCTOR_SPECTRUM_EXTINCTION[sample] +
                                                        format::LUDUS_CONDUCTOR_SPECTRUM_EXTINCTION[sample + 1]) *
                                                       0.5F;
                CHECK(middle.Real - realMean <= INTERPOLATION_TOLERANCE);
                CHECK(realMean - middle.Real <= INTERPOLATION_TOLERANCE);
                CHECK(middle.Extinction - extinctionMean <= INTERPOLATION_TOLERANCE);
                CHECK(extinctionMean - middle.Extinction <= INTERPOLATION_TOLERANCE);
            }
        }
        // Outside its samples a table holds its end values.
        CHECK(format::ComputeConductorSpectrumIndex(spectrum, 100).Real ==
              format::LUDUS_CONDUCTOR_SPECTRUM_REAL[first]);
        CHECK(format::ComputeConductorSpectrumIndex(spectrum, 2000).Extinction ==
              format::LUDUS_CONDUCTOR_SPECTRUM_EXTINCTION[first + count - 1]);
        // A material naming the spectrum stores its index at the declared channel wavelengths for RGB transport.
        format::MaterialScattering conductor;
        conductor.Model = format::MaterialModel::Conductor;
        conductor.IndexSpectrum = spectrum;
        format::SetConductorSpectrumRgbIndex(spectrum, conductor);
        CHECK(conductor.Eta[0] ==
              format::ComputeConductorSpectrumIndex(spectrum, format::LUDUS_CONDUCTOR_SPECTRUM_RED_NANOMETERS).Real);
        CHECK(conductor.K[1] ==
              format::ComputeConductorSpectrumIndex(spectrum, format::LUDUS_CONDUCTOR_SPECTRUM_GREEN_NANOMETERS)
                  .Extinction);
        CHECK(conductor.Eta[2] ==
              format::ComputeConductorSpectrumIndex(spectrum, format::LUDUS_CONDUCTOR_SPECTRUM_BLUE_NANOMETERS).Real);
        CHECK(conductor.IndexSpectrum == spectrum);
        CHECK(format::IsMaterialScatteringValid(conductor) == true);
        CHECK(format::GetMaterialScatteringBundleVersion(conductor) == format::VERSION_19);
    }
    CHECK(total == format::LUDUS_CONDUCTOR_SPECTRUM_SAMPLE_COUNT);
    // Spot values of the published tables (Johnson and Christy 1972; Rakic 1995).
    CHECK(format::ComputeConductorSpectrumIndex(ConductorSpectrum::Copper, 659.5F).Real == 0.22F);
    CHECK(format::ComputeConductorSpectrumIndex(ConductorSpectrum::Gold, 548.6F).Extinction == 2.455F);
    CHECK(format::ComputeConductorSpectrumIndex(ConductorSpectrum::Aluminium, 563.57F).Real == 1.0728F);
    CHECK(format::ComputeConductorSpectrumIndex(ConductorSpectrum::Silver, 413.3F).Extinction == 2.275F);
    // No spectrum is the default index.
    CHECK(format::ComputeConductorSpectrumIndex(ConductorSpectrum::None, 550).Real == 1);
    CHECK(format::ComputeConductorSpectrumIndex(ConductorSpectrum::None, 550).Extinction == 0);
}

TEST_CASE("Only rough conductor lobes name a measured index spectrum", "[scene_format][materials][conductor-spectrum]")
{
    using format::ConductorSpectrum;
    using format::MaterialModel;
    format::MaterialScattering scattering;
    scattering.Model = MaterialModel::Conductor;
    scattering.Eta = {{0.2F, 0.9F, 1.1F}};
    scattering.K = {{3.9F, 2.4F, 2.2F}};
    scattering.AlphaU = 0.1F;
    scattering.AlphaV = 0.1F;
    // An RGB-authored conductor keeps version 7 and has no spectrum record before version 19.
    CHECK(format::IsMaterialScatteringValid(scattering) == true);
    CHECK(format::GetMaterialScatteringBundleVersion(scattering) == format::VERSION_7);
    CHECK(format::HasConductorSpectrumRecord(format::VERSION_18, MaterialModel::Conductor) == false);
    CHECK(format::HasConductorSpectrumRecord(format::VERSION_19, MaterialModel::Conductor) == true);
    CHECK(format::HasConductorSpectrumRecord(format::VERSION_19, MaterialModel::DiffuseConductorMix) == true);
    CHECK(format::HasConductorSpectrumRecord(format::VERSION_19, MaterialModel::CoatedConductor) == false);
    CHECK(format::HasConductorSpectrumRecord(format::VERSION_19, MaterialModel::Diffuse) == false);
    scattering.IndexSpectrum = ConductorSpectrum::Gold;
    CHECK(format::IsIndexSpectrumValid(scattering) == true);
    CHECK(format::IsMaterialScatteringValid(scattering) == true);
    scattering.Model = MaterialModel::DiffuseConductorMix;
    CHECK(format::IsMaterialScatteringValid(scattering) == true);
    CHECK(format::GetMaterialScatteringBundleVersion(scattering) == format::VERSION_19);
    for (const MaterialModel other : {MaterialModel::Diffuse,
                                      MaterialModel::CoatedConductor,
                                      MaterialModel::AnisotropicMetal,
                                      MaterialModel::MetallicRoughness})
    {
        CAPTURE(static_cast<format::uint32>(other));
        format::MaterialScattering changed = scattering;
        changed.Model = other;
        CHECK(format::IsIndexSpectrumValid(changed) == false);
        CHECK(format::IsMaterialScatteringValid(changed) == false);
    }
    format::MaterialScattering glass = format::MakeDielectricScattering(MaterialModel::Dielectric, {});
    glass.IndexSpectrum = ConductorSpectrum::Copper;
    CHECK(format::IsMaterialScatteringValid(glass) == false);
    format::MaterialScattering medium;
    medium.Model = MaterialModel::MediumInterface;
    CHECK(format::IsMediumInterfaceValid(medium) == true);
    medium.IndexSpectrum = ConductorSpectrum::Silver;
    CHECK(format::IsMediumInterfaceValid(medium) == false);
    // Tags past the last measured spectrum are rejected.
    CHECK(format::IsConductorSpectrumTagValid(format::LUDUS_CONDUCTOR_SPECTRUM_MEASURED_COUNT) == true);
    CHECK(format::IsConductorSpectrumTagValid(format::LUDUS_CONDUCTOR_SPECTRUM_MEASURED_COUNT + 1) == false);
    scattering.Model = MaterialModel::Conductor;
    scattering.IndexSpectrum = static_cast<ConductorSpectrum>(format::LUDUS_CONDUCTOR_SPECTRUM_MEASURED_COUNT + 1);
    CHECK(format::IsMaterialScatteringValid(scattering) == false);
}

namespace
{
constexpr format::TerrainLayerDimensions TERRAIN_DIMENSIONS
{
    .CellsX = 4,
    .CellsZ = 2,
    .CellsPerPatch = 2,
    .LayerCount = 2,
    .MacroWidth = 3,
    .MacroHeight = 2,
};
constexpr usize TERRAIN_CONTROL_BYTES = usize{format::GetTerrainControlWidth(TERRAIN_DIMENSIONS)} *
                                        format::GetTerrainControlHeight(TERRAIN_DIMENSIONS) *
                                        format::TERRAIN_LAYER_TEXEL_BYTES;
using TerrainControl = ludus::foundation::StaticArray<uint8, TERRAIN_CONTROL_BYTES>;

constexpr usize GetTerrainControlOffset(uint32 column, uint32 row)
{
    return (usize{row} * format::GetTerrainControlWidth(TERRAIN_DIMENSIONS) + column) *
           format::TERRAIN_LAYER_TEXEL_BYTES;
}

/// Two patches: the first blends both layers, the second stores the second layer alone in its first channel.
TerrainControl MakeTerrainControl()
{
    TerrainControl control{};
    ludus::foundation::StaticArray<uint8, LUDUS_TERRAIN_CONTROL_HEADER_TEXELS * format::TERRAIN_LAYER_TEXEL_BYTES>
        header{};
    format::WriteTerrainControlHeader(TERRAIN_DIMENSIONS, header);
    for (usize index = 0; index < header.GetSize(); ++index)
    {
        control[index] = header[index];
    }
    for (uint32 layer = 0; layer < TERRAIN_DIMENSIONS.LayerCount; ++layer)
    {
        control[GetTerrainControlOffset(layer * LUDUS_TERRAIN_CONTROL_LAYER_TEXELS, LUDUS_TERRAIN_CONTROL_LAYER_ROW)] =
            128;
    }
    const usize palette = GetTerrainControlOffset(0, LUDUS_TERRAIN_CONTROL_PALETTE_ROW);
    control[palette] = 1;
    control[palette + 1] = 2;
    control[palette + format::TERRAIN_LAYER_TEXEL_BYTES] = 2;
    for (uint32 row = 0; row < format::GetTerrainWeightHeight(TERRAIN_DIMENSIONS); ++row)
    {
        for (uint32 column = 0; column < format::GetTerrainWeightWidth(TERRAIN_DIMENSIONS); ++column)
        {
            const usize weights = GetTerrainControlOffset(column, LUDUS_TERRAIN_CONTROL_WEIGHT_ROW + row);
            const bool isFirstPatch = column <= TERRAIN_DIMENSIONS.CellsPerPatch;
            control[weights] = isFirstPatch == true ? 100 : 255;
            control[weights + 1] = isFirstPatch == true ? 155 : 0;
        }
    }
    return control;
}

bool TryReadTerrain(const TerrainControl& control, format::TerrainLayerDimensions& outDimensions)
{
    return format::TryReadTerrainControl({control.GetData(), control.GetSize()},
                                         format::GetTerrainControlWidth(TERRAIN_DIMENSIONS),
                                         format::GetTerrainControlHeight(TERRAIN_DIMENSIONS),
                                         outDimensions);
}
} // namespace

TEST_CASE("A planar mask lists openings in order without contact", "[scene_format][planar-mask]")
{
    using format::PlanarMask;
    using format::PlanarMaskError;
    constexpr PlanarMask DOUBLE_SLIT =
    {
        .OpeningCount = 2,
        .Openings = {{-3, -1}, {1, 3}},
    };
    constexpr format::PlanarMaskBoundaries BOUNDARIES = format::GetPlanarMaskBoundaries(DOUBLE_SLIT);
    STATIC_REQUIRE(BOUNDARIES.Count == format::MAX_PLANAR_MASK_BOUNDARIES);
    CHECK(BOUNDARIES.IsOpenBelow == false);
    CHECK(BOUNDARIES.ValuesLocal[0] == -3);
    CHECK(BOUNDARIES.ValuesLocal[3] == 3);
    CHECK(format::IsPlanarMaskOpen(BOUNDARIES, -2) == true);
    CHECK(format::IsPlanarMaskOpen(BOUNDARIES, 0) == false);
    CHECK(format::IsPlanarMaskOpen(BOUNDARIES, 2) == true);
    CHECK(format::IsPlanarMaskOpen(BOUNDARIES, 4) == false);
    // Each boundary is opaque from both sides.
    for (const format::float32 boundary : BOUNDARIES.ValuesLocal)
    {
        CHECK(format::IsPlanarMaskOpen(BOUNDARIES, static_cast<format::float64>(boundary)) == false);
    }

    // A knife ignores the end that it does not have, whatever is stored there.
    PlanarMask knife =
    {
        .OpeningCount = 1,
        .Flags = format::PLANAR_MASK_OPEN_BELOW,
        .Openings = {{std::numeric_limits<format::float32>::quiet_NaN(), 5}},
    };
    REQUIRE(format::FindPlanarMaskProblem(knife).Error == PlanarMaskError::None);
    CHECK(format::GetPlanarMaskBoundaries(knife).Count == 1);
    CHECK(format::IsPlanarMaskOpen(format::GetPlanarMaskBoundaries(knife), -1000) == true);
    CHECK(format::IsPlanarMaskOpen(format::GetPlanarMaskBoundaries(knife), 6) == false);
    knife = { .OpeningCount = 1, .Flags = format::PLANAR_MASK_OPEN_ABOVE, .Openings = {{5, 0}} };
    CHECK(format::IsPlanarMaskOpen(format::GetPlanarMaskBoundaries(knife), 6) == true);
    CHECK(format::IsPlanarMaskOpen(format::GetPlanarMaskBoundaries(knife), 4) == false);

    const auto check = [](const PlanarMask& mask, PlanarMaskError error, format::uint32 opening) {
        const format::PlanarMaskProblem problem = format::FindPlanarMaskProblem(mask);
        CHECK(problem.Error == error);
        CHECK(problem.Opening == opening);
        CHECK(format::GetPlanarMaskBoundaries(mask).Count == 0);
    };
    constexpr format::float32 INFINITE_COORDINATE = std::numeric_limits<format::float32>::infinity();
    check({}, PlanarMaskError::OpeningCount, 0);
    check({ .OpeningCount = format::MAX_PLANAR_MASK_OPENINGS + 1 }, PlanarMaskError::OpeningCount, 0);
    check({ .OpeningCount = 1, .Flags = 4, .Openings = {{0, 1}} }, PlanarMaskError::OpeningCount, 0);
    check({ .OpeningCount = 1, .Openings = {{1, -1}} }, PlanarMaskError::Inverted, 0);
    check({ .OpeningCount = 1, .Openings = {{1, 1}} }, PlanarMaskError::Inverted, 0);
    check({ .OpeningCount = 1, .Openings = {{0, INFINITE_COORDINATE}} }, PlanarMaskError::Coordinate, 0);
    check({ .OpeningCount = 2, .Openings = {{-3, -1}, {-2, 3}} }, PlanarMaskError::Overlapping, 1);
    check({ .OpeningCount = 2, .Openings = {{1, 3}, {-3, -1}} }, PlanarMaskError::Overlapping, 1);
    check({ .OpeningCount = 2, .Openings = {{-3, -1}, {-1, 3}} }, PlanarMaskError::Touching, 1);
    check({ .OpeningCount = 1, .Flags = format::PLANAR_MASK_OPEN_BELOW | format::PLANAR_MASK_OPEN_ABOVE },
          PlanarMaskError::NoBoundary,
          0);
}

TEST_CASE("A terrain control image declares its exact extent", "[scene_format][terrain]")
{
    CHECK(format::GetTerrainWeightWidth(TERRAIN_DIMENSIONS) == 6);
    CHECK(format::GetTerrainWeightHeight(TERRAIN_DIMENSIONS) == 3);
    CHECK(format::GetTerrainPatchCount(TERRAIN_DIMENSIONS) == 2);
    CHECK(format::GetTerrainControlWidth(TERRAIN_DIMENSIONS) == LUDUS_TERRAIN_CONTROL_MIN_WIDTH);
    CHECK(format::GetTerrainMacroRow(TERRAIN_DIMENSIONS) == LUDUS_TERRAIN_CONTROL_WEIGHT_ROW + 3);
    CHECK(format::GetTerrainAtlasHeight(4) == LUDUS_TERRAIN_LAYER_SLOT_TEXELS);
    CHECK(format::GetTerrainAtlasHeight(5) == 2 * LUDUS_TERRAIN_LAYER_SLOT_TEXELS);

    const TerrainControl control = MakeTerrainControl();
    format::TerrainLayerDimensions dimensions;
    REQUIRE(TryReadTerrain(control, dimensions) == true);
    CHECK(dimensions.CellsX == TERRAIN_DIMENSIONS.CellsX);
    CHECK(dimensions.CellsZ == TERRAIN_DIMENSIONS.CellsZ);
    CHECK(dimensions.CellsPerPatch == TERRAIN_DIMENSIONS.CellsPerPatch);
    CHECK(dimensions.LayerCount == TERRAIN_DIMENSIONS.LayerCount);
    CHECK(dimensions.MacroWidth == TERRAIN_DIMENSIONS.MacroWidth);
    CHECK(dimensions.MacroHeight == TERRAIN_DIMENSIONS.MacroHeight);

    dimensions = {};
    CHECK(format::TryReadTerrainControl({control.GetData(), control.GetSize()},
                                        format::GetTerrainControlWidth(TERRAIN_DIMENSIONS) + 1,
                                        format::GetTerrainControlHeight(TERRAIN_DIMENSIONS),
                                        dimensions) == false);
    CHECK(format::TryReadTerrainControl({control.GetData(), control.GetSize() - 1},
                                        format::GetTerrainControlWidth(TERRAIN_DIMENSIONS),
                                        format::GetTerrainControlHeight(TERRAIN_DIMENSIONS),
                                        dimensions) == false);
    CHECK(dimensions.CellsX == 0);
}

TEST_CASE("A terrain control image rejects records a shader could not resolve", "[scene_format][terrain]")
{
    const usize layer = GetTerrainControlOffset(0, LUDUS_TERRAIN_CONTROL_LAYER_ROW);
    const usize palette = GetTerrainControlOffset(0, LUDUS_TERRAIN_CONTROL_PALETTE_ROW);
    const usize weights = GetTerrainControlOffset(0, LUDUS_TERRAIN_CONTROL_WEIGHT_ROW);
    struct Mutation final
    {
        const char* Name = "";
        usize Offset = 0;
        uint8 Value = 0;
    };
    for (const Mutation& mutation : {Mutation{"magic", 0, 0},
                                     Mutation{"version", 3, 2},
                                     Mutation{"undivided cells", 4, 5},
                                     Mutation{"no layers", 10, 0},
                                     Mutation{"zero repeat", layer, 0},
                                     Mutation{"unknown projection", layer + 3, 2},
                                     Mutation{"palette past the layers", palette, 3},
                                     Mutation{"weight on an unused channel", palette + 1, 0},
                                     Mutation{"weights that do not sum to one", weights, 99}})
    {
        INFO(mutation.Name);
        TerrainControl control = MakeTerrainControl();
        control[mutation.Offset] = mutation.Value;
        format::TerrainLayerDimensions dimensions;
        CHECK(TryReadTerrain(control, dimensions) == false);
        CHECK(dimensions.CellsX == 0);
    }
}
