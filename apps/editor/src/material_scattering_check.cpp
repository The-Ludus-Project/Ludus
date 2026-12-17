#include "internal/material_scattering_check.h"

#include "internal/material_inspection.h"
#include "internal/world_document.h"
#include "internal/world_renderable.h"

#include <ludus/foundation/base/types.h>

#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/scene_format/material.h>
#include <ludus/content/scene_format/material_program.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/runtime/resources/scene.h>

#include <QByteArray>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

namespace ludus::editor
{
namespace
{
namespace format = content::scene_format;
namespace math = foundation::math;
namespace renderer = graphics::renderer;
using foundation::float32;
using foundation::float64;
using foundation::usize;
using graphics::rhi::RasterStatus;

// Keep the white, maximum-power project lobe within the RGB quadrature tolerance at minimum roughness.
constexpr usize COSINE_STEPS = 256;
constexpr usize AZIMUTH_STEPS = 32;
constexpr usize SAMPLE_COUNT = COSINE_STEPS * AZIMUTH_STEPS;
constexpr float32 GRAZING_COSINE = 0.1F;
constexpr usize VIEW_COUNT = 3;
constexpr foundation::StaticArray<float32, VIEW_COUNT> VIEW_COSINES{{1, 0.5F, GRAZING_COSINE}};
constexpr math::Vector3 NORMAL{0, 0, 1};
constexpr float64 POINT_TOLERANCE = 0.00001;
constexpr float64 INTEGRAL_TOLERANCE = 0.004;
constexpr foundation::int32 FLOAT32_DIGITS = 9;

QString FormatNumber(float64 value)
{
    return QString::number(value, 'g', FLOAT32_DIGITS);
}

QString FormatNumber(float32 value)
{
    return FormatNumber(static_cast<float64>(value));
}

math::Vector3d Widen(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

QString FormatRgb(math::Vector3d value)
{
    return QStringLiteral("(%1, %2, %3)").arg(FormatNumber(value.X), FormatNumber(value.Y), FormatNumber(value.Z));
}

float64 GetPeak(math::Vector3d value) noexcept
{
    return math::Max(value.X, math::Max(value.Y, value.Z));
}

struct ReflectionControl final
{
    math::Vector3d Weight{};
    float64 Sigma = 0;
    bool IsPowerMixture = false;
};

// Decode only direct operands. Never guess the result of a computed register, or treat a
// closure program's surface roughness as its Oren–Nayar sigma.
const format::MaterialProgramInstruction* FindWriterOrNull(const format::MaterialProgram& program,
                                                           foundation::uint8 destination) noexcept
{
    for (usize index = program.InstructionCount; index > 0; --index)
    {
        if (program.Instructions[index - 1].Destination == destination)
        {
            return &program.Instructions[index - 1];
        }
    }
    return nullptr;
}

bool ReadControl(const resources::SceneMaterial& material, ReflectionControl& outControl) noexcept
{
    if (material.HasSourceMaterial == false || material.SurfaceTexture != format::NO_TEXTURE ||
        material.IsAlphaMasked == true)
    {
        return false;
    }
    outControl.Weight = Widen(material.Reflectance);
    const format::MaterialModel model = material.Scattering.Model;
    if (model == format::MaterialModel::Diffuse || model == format::MaterialModel::ProjectBrdf)
    {
        outControl.IsPowerMixture = model == format::MaterialModel::ProjectBrdf;
        return true;
    }
    const format::MaterialProgram& program = material.Program;
    if (model != format::MaterialModel::Program || format::IsMaterialProgramValid(program) == false ||
        program.LobeCount != 1 || program.Lobes[0].Operation != format::MaterialLobeOperation::OrenNayar)
    {
        return false;
    }
    const format::MaterialProgramLobe& lobe = program.Lobes[0];
    const format::MaterialProgramInstruction* weightOrNull = FindWriterOrNull(program, lobe.WeightRegister);
    const format::MaterialProgramInstruction* sigmaOrNull = FindWriterOrNull(program, lobe.RoughnessRegister);
    if (weightOrNull == nullptr || sigmaOrNull == nullptr ||
        sigmaOrNull->Opcode != format::MaterialProgramOpcode::Constant)
    {
        return false;
    }
    outControl.Sigma = static_cast<float64>(
        math::Clamp(program.Constants[sigmaOrNull->OperandA][0], 0.0F, format::MAX_OREN_NAYAR_SIGMA_RADIANS));
    if (weightOrNull->Opcode == format::MaterialProgramOpcode::Constant)
    {
        const foundation::StaticArray<float32, format::MATERIAL_PROGRAM_COMPONENTS>& rgb =
            program.Constants[weightOrNull->OperandA];
        outControl.Weight = Widen({math::Max(rgb[0], 0.0F), math::Max(rgb[1], 0.0F), math::Max(rgb[2], 0.0F)});
    }
    else if (weightOrNull->Opcode != format::MaterialProgramOpcode::SurfaceInput ||
             weightOrNull->OperandA != static_cast<foundation::uint8>(format::MaterialProgramInput::BaseColor))
    {
        return false;
    }
    return GetPeak(outControl.Weight) > 0;
}

struct ExpectedResponse final
{
    math::Vector3d Value{};
    math::Vector3d Uniform{};
    float64 Density = 0;
};

// Thanks to Michael Oren and Shree K. Nayar, "Generalization of Lambert's Reflectance Model",
// SIGGRAPH '94, pp. 239–246, qualitative model (see MaterialLobeOperation::OrenNayar).
// Integrate the positive azimuth cosine analytically (area 2), splitting the polar
// integral at the view angle. The zero-sigma case is the Lambertian control.
ExpectedResponse ComputeControl(const renderer::ReferenceBsdf& surface,
                                const ReflectionControl& control,
                                math::Vector3 viewLocal,
                                math::Vector3 lightLocal) noexcept
{
    const float64 view = static_cast<float64>(viewLocal.Z);
    const float64 light = static_cast<float64>(lightLocal.Z);
    if (control.IsPowerMixture == true)
    {
        float64 total = 0;
        float64 uniform = 0;
        float64 value = 0;
        float64 density = 0;
        for (usize index = 0; index < format::PROJECT_BRDF_LOBE_COUNT; ++index)
        {
            const float64 weight = static_cast<float64>(surface.Scattering.Eta[index]);
            const float64 exponent =
                (1 - static_cast<float64>(surface.Roughness)) * static_cast<float64>(surface.Scattering.K[index]);
            const float64 reflected = weight * math::Pow(view, exponent);
            const float64 basis = (exponent + 2) * math::Pow(light, exponent) / math::kTau;
            uniform += reflected;
            value += reflected * basis;
            density += weight * basis * light;
            total += weight;
        }
        return {control.Weight * (value / total), control.Weight * (uniform / total), density / total};
    }
    // The direction sweep fixes the azimuth difference at zero.
    const float64 variance = control.Sigma * control.Sigma;
    const float64 a = 1 - static_cast<float64>(format::LUDUS_MATERIAL_PROGRAM_OREN_NAYAR_A_SCALE) * variance /
                              (variance + static_cast<float64>(format::LUDUS_MATERIAL_PROGRAM_OREN_NAYAR_A_OFFSET));
    const float64 b = static_cast<float64>(format::LUDUS_MATERIAL_PROGRAM_OREN_NAYAR_B_SCALE) * variance /
                      (variance + static_cast<float64>(format::LUDUS_MATERIAL_PROGRAM_OREN_NAYAR_B_OFFSET));
    const float64 sine = math::Sqrt(1 - view * view);
    const float64 aligned = sine * math::Sqrt(1 - light * light) / math::Max(view, light);
    constexpr float64 CUBIC_INTEGRAL_DIVISOR = 3;
    const float64 polar =
        (1 - sine * sine * sine) / (CUBIC_INTEGRAL_DIVISOR * view) + (math::Atan2(sine, view) - view * sine) / 2;
    return {control.Weight * ((a + b * aligned) / math::kPi),
            control.Weight * (a + 2 * b * sine * polar / math::kPi),
            light / math::kPi};
}

struct Hemisphere final
{
    math::Vector3d Uniform{};
    float64 Mass = 0;
    float64 MeanCosine = 0;
    float64 SampleMean = 0;
    float64 SampleError = 0;
};

bool MeasureHemisphere(const renderer::ReferenceBsdf& surface, math::Vector3 viewLocal, Hemisphere& outResult) noexcept
{
    outResult = {};
    constexpr float64 SOLID_ANGLE = math::kTau / SAMPLE_COUNT;
    // Permute the power-of-two selector strata so a lobe sees both small and large radii.
    constexpr usize SELECTOR_STRIDE = 2531;
    for (usize ring = 0; ring < COSINE_STEPS; ++ring)
    {
        const float32 cosine = (static_cast<float32>(ring) + 0.5F) / COSINE_STEPS;
        const float32 radius = math::Sqrt(1 - cosine * cosine);
        for (usize sector = 0; sector < AZIMUTH_STEPS; ++sector)
        {
            const float32 turn = (static_cast<float32>(sector) + 0.5F) / AZIMUTH_STEPS;
            const float32 angle = turn * math::kTauF;
            const math::Vector3 lightLocal{radius * math::Cos(angle), radius * math::Sin(angle), cosine};
            renderer::ReferenceBsdfEvaluation evaluation;
            if (renderer::EvaluateReferenceBsdf(surface, NORMAL, viewLocal, lightLocal, evaluation) !=
                RasterStatus::Ready)
            {
                return false;
            }
            const float64 projected = SOLID_ANGLE * static_cast<float64>(cosine);
            outResult.Uniform = outResult.Uniform + Widen(evaluation.Value) * projected;
            outResult.Mass += static_cast<float64>(evaluation.Pdf) * SOLID_ANGLE;
            outResult.MeanCosine += static_cast<float64>(evaluation.Pdf) * projected;

            const usize stratum = ((ring * AZIMUTH_STEPS + sector) * SELECTOR_STRIDE) % SAMPLE_COUNT;
            const float32 selector = (static_cast<float32>(stratum) + 0.5F) / SAMPLE_COUNT;
            renderer::ReferenceBsdfSample sample;
            renderer::ReferenceBsdfEvaluation matched;
            if (renderer::SampleReferenceBsdf(surface, NORMAL, viewLocal, {selector, cosine, turn}, sample) !=
                    RasterStatus::Ready ||
                sample.Accepted == false || sample.IsSpecular == true || sample.HasProportionalPdf == true ||
                sample.Direction.Z <= 0 ||
                renderer::EvaluateReferenceBsdf(surface, NORMAL, viewLocal, sample.Direction, matched) !=
                    RasterStatus::Ready)
            {
                return false;
            }
            outResult.SampleMean += static_cast<float64>(sample.Direction.Z) / SAMPLE_COUNT;
            const float32 error =
                math::Max(math::Abs(sample.Evaluation.Pdf - matched.Pdf), math::Abs(sample.MisPdf - matched.Pdf));
            outResult.SampleError = math::Max(outResult.SampleError, static_cast<float64>(error));
        }
    }
    return true;
}

math::Vector3 MakeDirection(float32 cosine) noexcept
{
    return {math::Sqrt(1 - cosine * cosine), 0, cosine};
}

bool CheckView(const renderer::ReferenceBsdf& surface,
               const ReflectionControl& control,
               math::Vector3 viewLocal,
               QStringList& inoutLines)
{
    Hemisphere result;
    if (MeasureHemisphere(surface, viewLocal, result) == false)
    {
        inoutLines.append(
            QStringLiteral("FAIL — evaluation or sampling rejected a reflection. Check the lobe weights and inputs."));
        return false;
    }
    const math::Vector3d uniform = ComputeControl(surface, control, viewLocal, NORMAL).Uniform;
    const bool isEnergyValid = GetPeak(result.Uniform) <= 1 + INTEGRAL_TOLERANCE;
    const bool isDensityValid = math::Abs(result.Mass - 1) <= INTEGRAL_TOLERANCE &&
                                math::Abs(result.MeanCosine - result.SampleMean) <= INTEGRAL_TOLERANCE &&
                                result.SampleError <= POINT_TOLERANCE;
    const bool isUniformValid = math::Distance(result.Uniform, uniform) <= INTEGRAL_TOLERANCE;
    inoutLines.append(QStringLiteral("\nView cosine %1 · uniform RGB %2 · control %3")
                          .arg(FormatNumber(viewLocal.Z), FormatRgb(result.Uniform), FormatRgb(uniform)));
    inoutLines.append(
        QStringLiteral("PDF mass %1 · mean cosine (integrated / sampled) %2 / %3 · max sample PDF error %4")
            .arg(FormatNumber(result.Mass),
                 FormatNumber(result.MeanCosine),
                 FormatNumber(result.SampleMean),
                 FormatNumber(result.SampleError)));
    bool isMatched = true;
    float64 reciprocityError = 0;
    for (const float32 lightCosine : VIEW_COSINES)
    {
        const math::Vector3 lightLocal = MakeDirection(lightCosine);
        renderer::ReferenceBsdfEvaluation forward;
        renderer::ReferenceBsdfEvaluation reverse;
        if (renderer::EvaluateReferenceBsdf(surface, NORMAL, viewLocal, lightLocal, forward) != RasterStatus::Ready ||
            renderer::EvaluateReferenceBsdf(surface, NORMAL, lightLocal, viewLocal, reverse) != RasterStatus::Ready)
        {
            inoutLines.append(QStringLiteral("FAIL — direction rejected. Check the surface inputs."));
            return false;
        }
        const ExpectedResponse expected = ComputeControl(surface, control, viewLocal, lightLocal);
        const math::Vector3d value = Widen(forward.Value);
        reciprocityError = math::Max(reciprocityError, math::Distance(value, Widen(reverse.Value)));
        isMatched = isMatched == true && math::Distance(value, expected.Value) <= POINT_TOLERANCE &&
                    math::Abs(static_cast<float64>(forward.Pdf) - expected.Density) <= POINT_TOLERANCE;
        inoutLines.append(QStringLiteral("Light cosine %1 · f %2 / %3 · PDF %4 / %5")
                              .arg(FormatNumber(lightCosine),
                                   FormatRgb(value),
                                   FormatRgb(expected.Value),
                                   FormatNumber(forward.Pdf),
                                   FormatNumber(expected.Density)));
    }
    const auto verdict = [](bool isValid) { return isValid == true ? QStringLiteral("pass") : QStringLiteral("FAIL"); };
    const bool isReciprocal = reciprocityError <= POINT_TOLERANCE;
    inoutLines.append(
        QStringLiteral("Response %1 · density %2 · uniform %3 · energy %4 · reciprocity %5 (max error %6)")
            .arg(verdict(isMatched),
                 verdict(isDensityValid),
                 verdict(isUniformValid),
                 verdict(isEnergyValid),
                 verdict(isReciprocal),
                 FormatNumber(reciprocityError)));
    return isMatched == true && isDensityValid == true && isUniformValid == true && isEnergyValid == true &&
           isReciprocal == true;
}
// Hash the evaluated inputs without display labels, native padding or World placement.
QString ComputeResponseRevision(const renderer::ReferenceBsdf& surface)
{
    QJsonArray inputs{static_cast<foundation::int32>(surface.Scattering.Model),
                      static_cast<float64>(surface.BaseColor.X),
                      static_cast<float64>(surface.BaseColor.Y),
                      static_cast<float64>(surface.BaseColor.Z),
                      static_cast<float64>(surface.Roughness),
                      static_cast<float64>(surface.Metallic)};
    if (surface.Scattering.Model == format::MaterialModel::ProjectBrdf)
    {
        for (usize index = 0; index < format::PROJECT_BRDF_LOBE_COUNT; ++index)
        {
            inputs.append(static_cast<float64>(surface.Scattering.Eta[index]));
            inputs.append(static_cast<float64>(surface.Scattering.K[index]));
        }
    }
    QByteArray bytes = QJsonDocument(inputs).toJson(QJsonDocument::Compact);
    if (surface.ProgramOrNull != nullptr)
    {
        format::MaterialProgramBytes program{};
        format::EncodeMaterialProgram(*surface.ProgramOrNull, program);
        bytes.append(reinterpret_cast<const char*>(program.GetData()), format::MATERIAL_PROGRAM_BYTES);
    }
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}
} // namespace

QString CheckMaterialScattering(const resources::SceneDefinition& definition, const resources::SceneMaterial& material)
{
    const format::MaterialModel model = material.Scattering.Model;
    QStringList lines{QStringLiteral("Authored model · %1").arg(DescribeMaterialModel(model))};
    ReflectionControl control;
    if (HasNeutralBaseTexture(definition, material) == false || ReadControl(material, control) == false)
    {
        lines.append(QStringLiteral("Evaluation, sampling and PDF unavailable in this check. Choose an opaque, "
                                    "untextured Diffuse, project BRDF v1 or single Oren–Nayar lobe with positive "
                                    "base colour or constant weight and constant sigma."));
        return lines.join(QLatin1Char('\n'));
    }
    const renderer::ReferenceBsdf surface
    {
        .BaseColor = material.Reflectance,
        .Metallic = material.Metallic,
        .Roughness = material.Roughness,
        .Scattering = material.Scattering,
        .ProgramOrNull = model == format::MaterialModel::Program ? &material.Program : nullptr,
    };
    lines.append(
        QStringLiteral("Linear base RGB %1 · roughness %2 · metallic %3")
            .arg(FormatRgb(Widen(surface.BaseColor)), FormatNumber(surface.Roughness), FormatNumber(surface.Metallic)));
    if (control.IsPowerMixture == true)
    {
        for (usize index = 0; index < format::PROJECT_BRDF_LOBE_COUNT; ++index)
        {
            lines.append(
                QStringLiteral("Cosine power %1 · weight %2 · power at zero roughness %3")
                    .arg(index + 1)
                    .arg(FormatNumber(surface.Scattering.Eta[index]), FormatNumber(surface.Scattering.K[index])));
        }
        lines.append(QStringLiteral("EvaluateProjectBrdf (full mixture PDF) · SampleProjectBrdf"));
    }
    else if (model == format::MaterialModel::Program)
    {
        lines.append(QStringLiteral("Oren–Nayar · linear weight %1 · sigma %2 rad")
                         .arg(FormatRgb(control.Weight), FormatNumber(control.Sigma)));
        lines.append(QStringLiteral("EvaluateMaterialProgram → EvaluateProgramLobe → EvaluateOrenNayar · "
                                    "SampleMaterialProgram · cosine PDF = light cosine / π"));
    }
    else
    {
        lines.append(QStringLiteral("Lambertian · Evaluate (Diffuse) · cosine hemisphere · PDF = light cosine / π"));
    }
    lines.prepend(QStringLiteral("Material response revision (SHA-256) · %1").arg(ComputeResponseRevision(surface)));
    lines.append(
        QStringLiteral("Backend · CPU reference, single scattering · modules/graphics/renderer/src/reference_bsdf.cpp\n"
                       "EvaluateReferenceBsdf (f, Pdf) · SampleReferenceBsdf (Evaluation.Pdf, MisPdf)\n"
                       "Raster preview · base colour and roughness approximation, excluded from checks.\n"
                       "Local +Z normal, outward directions at equal azimuth. f and PDF in sr⁻¹ (measured / control).\n"
                       "Unit incident radiance · ∫ f cos θ dω per channel ≤ 1 · ∫ PDF dω = 1 · dω = dφ d(cos θ).\n"
                       "%1 × %2 midpoint grid and %3 stratified samples per view. Absolute tolerances "
                       "(RGB Euclidean) · point and reciprocity %4 · integrals and mean cosine %5.")
            .arg(COSINE_STEPS)
            .arg(AZIMUTH_STEPS)
            .arg(SAMPLE_COUNT)
            .arg(FormatNumber(POINT_TOLERANCE), FormatNumber(INTEGRAL_TOLERANCE)));
    bool hasPassed = true;
    for (const float32 cosine : VIEW_COSINES)
    {
        if (CheckView(surface, control, MakeDirection(cosine), lines) == false)
        {
            hasPassed = false;
        }
    }
    lines.prepend(
        hasPassed == true
            ? QStringLiteral("PASS · sampled directions only")
            : QStringLiteral(
                  "FAIL · Check the marked rows. Reduce excessive lobe weights or correct the provider and reimport."));
    return lines.join(QLatin1Char('\n'));
}

QString DescribeMaterialConsumers(const WorldDocument& world, const QString& resourceId)
{
    QStringList lines;
    const QJsonArray entities = world.Draft().value(QStringLiteral("entities")).toArray();
    for (const QJsonValue value : entities)
    {
        const QJsonObject entity = value.toObject();
        const QJsonObject slot = ReadWorldSceneSlot(entity);
        const QString effective = world.GetMaterialResourceId(slot);
        if (effective != resourceId && world.GetInheritedMaterialId(slot) != resourceId)
        {
            continue;
        }
        const QJsonObject assignment = slot.value(QStringLiteral("project_brdf")).toObject();
        QString scope = QStringLiteral("shared, inherited");
        if (effective != resourceId)
        {
            scope = QStringLiteral("overridden by %1").arg(effective);
        }
        else if (assignment.contains(QStringLiteral("roughness")) == true)
        {
            scope = QStringLiteral("slot roughness override");
        }
        else if (assignment.isEmpty() == false)
        {
            scope = QStringLiteral("explicit assignment, shared parameters");
        }
        else if (slot.contains(QStringLiteral("coating")) == true || slot.contains(QStringLiteral("skin")) == true ||
                 slot.contains(QStringLiteral("hair_card")) == true || slot.contains(QStringLiteral("eye")) == true)
        {
            scope = QStringLiteral("slot override");
        }
        lines.append(QStringLiteral("%1 · %2 · %3")
                         .arg(entity.value(QStringLiteral("name")).toString(), scope, world.GetEntityKey(entity)));
    }
    return lines.join(QLatin1Char('\n'));
}
} // namespace ludus::editor
