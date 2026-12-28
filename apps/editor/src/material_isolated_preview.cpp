#include "internal/material_isolated_preview.h"

#include "internal/material_inspection.h"
#include "internal/render_scene.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/runtime/resources/scene.h>

#include <QColor>
#include <QJsonArray>
#include <QJsonValue>
#include <QRgb>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string_view>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace math = foundation::math;
namespace format = content::scene_format;

constexpr int32 MIN_PREVIEW_EXTENT = 64;
constexpr int32 MAX_PREVIEW_EXTENT = 320;
constexpr float32 PREVIEW_PI = 3.14159265358979323846F;
constexpr float32 HALF_SUM_EPSILON = 1.0e-12F;
constexpr float32 VISIBILITY_EPSILON = 1.0e-6F;
constexpr float32 NORMALIZE_EPSILON = 1.0e-8F;
constexpr float32 DIELECTRIC_F0 = 0.04F;
constexpr float32 ENVIRONMENT_MEAN_COSINE = 2.0F / 3.0F;
constexpr float32 SRGB_LINEAR_THRESHOLD = 0.0031308F;
constexpr float32 SRGB_LINEAR_SCALE = 12.92F;
constexpr float32 SRGB_EXPONENT = 1.0F / 2.4F;
constexpr float32 SRGB_OFFSET = 0.055F;
constexpr float32 SRGB_SCALE = 1.055F;
constexpr float32 CHANNEL_MAX_BYTE = 255.0F;
constexpr float32 SPHERE_RADIUS = 0.82F;
constexpr float32 PLANE_HALF_EXTENT = 0.78F;
constexpr float32 PLANE_TILT_RADIANS = 0.38F;
constexpr float32 BACKGROUND_LINEAR = 0.06F;
constexpr float32 BACKGROUND_ALPHA_BYTE = 255.0F;
constexpr float32 MESH_FIT_EXTENT = 1.45F;
constexpr float32 MESH_ROTATE_Y_RADIANS = 0.48F;
constexpr float32 MESH_ROTATE_X_RADIANS = 0.28F;
constexpr float32 LIGHT_DIRECTION_EPSILON = 1.0e-6F;
constexpr float32 CAMERA_Z = 2.6F;
constexpr float32 CAMERA_FOV_TAN = 0.42F;
constexpr float32 MIN_COAT_ALPHA = 0.001F;
constexpr float32 DEFAULT_COAT_ALPHA = 0.1F;
constexpr float32 DEFAULT_COAT_ETA = 1.5F;
constexpr float32 DEFAULT_CONDUCTOR_ETA = 1.0F;
constexpr float32 DEFAULT_CONDUCTOR_K = 2.0F;
constexpr float32 NEUTRAL_KEY_RADIANCE = 2.4F;
constexpr float32 NEUTRAL_FILL_RADIANCE = 0.45F;
constexpr float32 NEUTRAL_ENVIRONMENT = 0.18F;
constexpr math::Vector3 NEUTRAL_KEY_DIRECTION{0.45F, 0.58F, 0.68F};
constexpr math::Vector3 NEUTRAL_FILL_DIRECTION{-0.65F, 0.25F, 0.72F};
constexpr float32 TONE_MAP_HIGHLIGHT_OFFSET = 1.0F;
constexpr float32 PLANE_VIEW_PERSPECTIVE = 0.25F;
constexpr float32 CONDUCTOR_DISCRIMINANT_SCALE = 4.0F;
constexpr int32 ENVIRONMENT_DISPLAY_DIGITS = 3;
constexpr qsizetype TRIANGLE_CORNER_COUNT = 3;

struct CoatingValues final
{
    float32 Alpha = DEFAULT_COAT_ALPHA;
    float32 Eta = DEFAULT_COAT_ETA;
    float32 Thickness = 0.0F;
    float32 ConductorAlpha = DEFAULT_COAT_ALPHA;
    math::Vector3 ConductorEta{DEFAULT_CONDUCTOR_ETA, DEFAULT_CONDUCTOR_ETA, DEFAULT_CONDUCTOR_ETA};
    math::Vector3 ConductorK{DEFAULT_CONDUCTOR_K, DEFAULT_CONDUCTOR_K, DEFAULT_CONDUCTOR_K};
};

[[nodiscard]] float32 ClampFloat(float32 value, float32 low, float32 high) noexcept
{
    return std::clamp(value, low, high);
}

[[nodiscard]] float32 ComputeDot(math::Vector3 left, math::Vector3 right) noexcept
{
    return left.X * right.X + left.Y * right.Y + left.Z * right.Z;
}

[[nodiscard]] math::Vector3 ComputeCross(math::Vector3 left, math::Vector3 right) noexcept
{
    return {
        left.Y * right.Z - left.Z * right.Y,
        left.Z * right.X - left.X * right.Z,
        left.X * right.Y - left.Y * right.X,
    };
}

[[nodiscard]] math::Vector3 NormalizeVector(math::Vector3 vector) noexcept
{
    const float32 lengthSquared = ComputeDot(vector, vector);
    if (std::isfinite(lengthSquared) == false || lengthSquared <= NORMALIZE_EPSILON)
    {
        return {0.0F, 0.0F, 1.0F};
    }
    const float32 inverseLength = 1.0F / std::sqrt(lengthSquared);
    return {vector.X * inverseLength, vector.Y * inverseLength, vector.Z * inverseLength};
}

[[nodiscard]] float32 ComputeFifth(float32 value) noexcept
{
    const float32 square = value * value;
    return square * square * value;
}

// Mirror of modules/graphics/renderer/shaders/dielectric.slang ComputeDielectricFresnel.
[[nodiscard]] float32 ComputeDielectricFresnel(float32 cosine, float32 eta) noexcept
{
    float32 clampedCosine = ClampFloat(cosine, -1.0F, 1.0F);
    float32 relativeEta = eta;
    if (clampedCosine < 0.0F)
    {
        relativeEta = 1.0F / eta;
        clampedCosine = -clampedCosine;
    }
    const float32 transmittedSineSquared = (1.0F - clampedCosine * clampedCosine) / (relativeEta * relativeEta);
    if (transmittedSineSquared >= 1.0F)
    {
        return 1.0F;
    }
    const float32 transmittedCosine = std::sqrt(1.0F - transmittedSineSquared);
    const float32 parallel =
        (relativeEta * clampedCosine - transmittedCosine) / (relativeEta * clampedCosine + transmittedCosine);
    const float32 perpendicular =
        (clampedCosine - relativeEta * transmittedCosine) / (clampedCosine + relativeEta * transmittedCosine);
    return (parallel * parallel + perpendicular * perpendicular) * 0.5F;
}

[[nodiscard]] float32 ComputeConductorFresnelChannel(float32 cosine, float32 eta, float32 extinction) noexcept
{
    const float32 clampedCosine = ClampFloat(cosine, 0.0F, 1.0F);
    const float32 cosineSquared = clampedCosine * clampedCosine;
    const float32 sineSquared = 1.0F - cosineSquared;
    const float32 etaSquared = eta * eta;
    const float32 extinctionSquared = extinction * extinction;
    const float32 termA = etaSquared - extinctionSquared - sineSquared;
    const float32 discriminant =
        std::sqrt(std::max(0.0F, termA * termA + CONDUCTOR_DISCRIMINANT_SCALE * etaSquared * extinctionSquared));
    const float32 a = std::sqrt(std::max(0.0F, (discriminant + termA) * 0.5F));
    const float32 perpendicularNumerator = discriminant + cosineSquared - 2.0F * a * clampedCosine;
    const float32 perpendicularDenominator = discriminant + cosineSquared + 2.0F * a * clampedCosine;
    const float32 perpendicular =
        perpendicularDenominator > VISIBILITY_EPSILON ? perpendicularNumerator / perpendicularDenominator : 1.0F;
    const float32 parallelNumerator =
        cosineSquared * discriminant + sineSquared * sineSquared - 2.0F * a * clampedCosine * sineSquared;
    const float32 parallelDenominator =
        cosineSquared * discriminant + sineSquared * sineSquared + 2.0F * a * clampedCosine * sineSquared;
    const float32 parallel =
        parallelDenominator > VISIBILITY_EPSILON ? perpendicular * (parallelNumerator / parallelDenominator) : 1.0F;
    return ClampFloat((perpendicular + parallel) * 0.5F, 0.0F, 1.0F);
}

[[nodiscard]] float32
ComputeGgxNormalDistribution(math::Vector3 normal, math::Vector3 halfDirection, float32 alphaSquared) noexcept
{
    const float32 cosineHalf = std::max(ComputeDot(normal, halfDirection), 0.0F);
    const float32 denominator = cosineHalf * cosineHalf * (alphaSquared - 1.0F) + 1.0F;
    return alphaSquared / std::max(PREVIEW_PI * denominator * denominator, VISIBILITY_EPSILON);
}

// Mirror of modules/graphics/renderer/shaders/renderer_lit.luslh ComputeClearCoatTransmission.
[[nodiscard]] float32 ComputeClearCoatTransmission(float32 cosine, float32 eta, float32 thickness) noexcept
{
    if (cosine <= 0.0F)
    {
        return 0.0F;
    }
    const float32 cosineCoat =
        eta == 1.0F ? cosine : std::sqrt(std::max(0.0F, 1.0F - (1.0F - cosine * cosine) / (eta * eta)));
    const float32 reflectance = eta == 1.0F ? 0.0F : ComputeDielectricFresnel(cosine, eta);
    const float32 absorption =
        thickness > 0.0F && cosineCoat > VISIBILITY_EPSILON ? std::exp(-thickness / cosineCoat) : 1.0F;
    return (1.0F - reflectance) * absorption;
}

// Mirror of modules/graphics/renderer/shaders/renderer_lit.luslh EvaluateClearCoat.
[[nodiscard]] math::Vector3 EvaluateClearCoat(math::Vector3 substrate,
                                              math::Vector3 normal,
                                              math::Vector3 viewDirection,
                                              math::Vector3 lightDirection,
                                              const CoatingValues& coat,
                                              float32 viewTransmission) noexcept
{
    const float32 cosineView = ComputeDot(normal, viewDirection);
    const float32 cosineLight = ComputeDot(normal, lightDirection);
    if (cosineView <= 0.0F || cosineLight <= 0.0F)
    {
        return {};
    }
    const float32 eta = coat.Eta;
    float32 interfaceReflection = 0.0F;
    if (eta != 1.0F)
    {
        const math::Vector3 halfSum{
            viewDirection.X + lightDirection.X,
            viewDirection.Y + lightDirection.Y,
            viewDirection.Z + lightDirection.Z,
        };
        if (ComputeDot(halfSum, halfSum) >= HALF_SUM_EPSILON)
        {
            const math::Vector3 halfDirection = NormalizeVector(halfSum);
            const float32 alpha = std::max(coat.Alpha, MIN_COAT_ALPHA);
            const float32 alphaSquared = alpha * alpha;
            const float32 distribution = ComputeGgxNormalDistribution(normal, halfDirection, alphaSquared);
            const float32 viewLength = std::sqrt(cosineView * cosineView * (1.0F - alphaSquared) + alphaSquared);
            const float32 lightLength = std::sqrt(cosineLight * cosineLight * (1.0F - alphaSquared) + alphaSquared);
            const float32 fresnel =
                ComputeDielectricFresnel(ClampFloat(ComputeDot(lightDirection, halfDirection), 0.0F, 1.0F), eta);
            const float32 denominator =
                std::max(cosineLight * viewLength + cosineView * lightLength, VISIBILITY_EPSILON);
            interfaceReflection = 0.5F * distribution * fresnel / denominator;
        }
    }
    const float32 substrateWeight = viewTransmission * ComputeClearCoatTransmission(cosineLight, eta, coat.Thickness);
    return {
        cosineLight * (interfaceReflection + substrate.X * substrateWeight / PREVIEW_PI),
        cosineLight * (interfaceReflection + substrate.Y * substrateWeight / PREVIEW_PI),
        cosineLight * (interfaceReflection + substrate.Z * substrateWeight / PREVIEW_PI),
    };
}

// Mirror of modules/graphics/renderer/shaders/renderer_lit.luslh EvaluateBrdf.
[[nodiscard]] math::Vector3 EvaluateLitBrdf(math::Vector3 baseColor,
                                            math::Vector3 normal,
                                            math::Vector3 viewDirection,
                                            math::Vector3 lightDirection,
                                            float32 metallic,
                                            float32 roughness) noexcept
{
    const float32 cosineView = std::max(ComputeDot(normal, viewDirection), 0.0F);
    const float32 cosineLight = std::max(ComputeDot(normal, lightDirection), 0.0F);
    const math::Vector3 halfSum{
        viewDirection.X + lightDirection.X,
        viewDirection.Y + lightDirection.Y,
        viewDirection.Z + lightDirection.Z,
    };
    if (cosineView <= 0.0F || cosineLight <= 0.0F || ComputeDot(halfSum, halfSum) < HALF_SUM_EPSILON)
    {
        return {};
    }
    const math::Vector3 halfDirection = NormalizeVector(halfSum);
    const float32 lightHalf = ClampFloat(ComputeDot(lightDirection, halfDirection), 0.0F, 1.0F);
    const float32 alpha = std::max(roughness * roughness, MIN_COAT_ALPHA);
    const float32 alphaSquared = alpha * alpha;
    const float32 distribution = ComputeGgxNormalDistribution(normal, halfDirection, alphaSquared);
    const float32 denominator =
        std::max(cosineLight * std::sqrt(cosineView * cosineView * (1.0F - alphaSquared) + alphaSquared) +
                     cosineView * std::sqrt(cosineLight * cosineLight * (1.0F - alphaSquared) + alphaSquared),
                 VISIBILITY_EPSILON);
    const float32 visibility = 0.5F / denominator;
    const float32 fresnelWeight = ComputeFifth(1.0F - lightHalf);
    const float32 f0R = DIELECTRIC_F0 + (baseColor.X - DIELECTRIC_F0) * metallic;
    const float32 f0G = DIELECTRIC_F0 + (baseColor.Y - DIELECTRIC_F0) * metallic;
    const float32 f0B = DIELECTRIC_F0 + (baseColor.Z - DIELECTRIC_F0) * metallic;
    const float32 fresnelR = f0R + (1.0F - f0R) * fresnelWeight;
    const float32 fresnelG = f0G + (1.0F - f0G) * fresnelWeight;
    const float32 fresnelB = f0B + (1.0F - f0B) * fresnelWeight;
    const float32 specularScale = distribution * visibility;
    const float32 diffuseScale = (1.0F - metallic) / PREVIEW_PI;
    return {
        cosineLight * (specularScale * fresnelR + baseColor.X * diffuseScale * (1.0F - fresnelR)),
        cosineLight * (specularScale * fresnelG + baseColor.Y * diffuseScale * (1.0F - fresnelG)),
        cosineLight * (specularScale * fresnelB + baseColor.Z * diffuseScale * (1.0F - fresnelB)),
    };
}

[[nodiscard]] math::Vector3 EvaluateConductorApproximation(math::Vector3 normal,
                                                           math::Vector3 viewDirection,
                                                           math::Vector3 lightDirection,
                                                           const CoatingValues& coat) noexcept
{
    const float32 cosineView = std::max(ComputeDot(normal, viewDirection), 0.0F);
    const float32 cosineLight = std::max(ComputeDot(normal, lightDirection), 0.0F);
    const math::Vector3 halfSum{
        viewDirection.X + lightDirection.X,
        viewDirection.Y + lightDirection.Y,
        viewDirection.Z + lightDirection.Z,
    };
    if (cosineView <= 0.0F || cosineLight <= 0.0F || ComputeDot(halfSum, halfSum) < HALF_SUM_EPSILON)
    {
        return {};
    }
    const math::Vector3 halfDirection = NormalizeVector(halfSum);
    const float32 lightHalf = ClampFloat(ComputeDot(lightDirection, halfDirection), 0.0F, 1.0F);
    const float32 alpha = std::max(coat.ConductorAlpha, MIN_COAT_ALPHA);
    const float32 alphaSquared = alpha * alpha;
    const float32 distribution = ComputeGgxNormalDistribution(normal, halfDirection, alphaSquared);
    const float32 denominator =
        std::max(cosineLight * std::sqrt(cosineView * cosineView * (1.0F - alphaSquared) + alphaSquared) +
                     cosineView * std::sqrt(cosineLight * cosineLight * (1.0F - alphaSquared) + alphaSquared),
                 VISIBILITY_EPSILON);
    const float32 visibility = 0.5F / denominator;
    const float32 specular = cosineLight * distribution * visibility;
    return {
        specular * ComputeConductorFresnelChannel(lightHalf, coat.ConductorEta.X, coat.ConductorK.X),
        specular * ComputeConductorFresnelChannel(lightHalf, coat.ConductorEta.Y, coat.ConductorK.Y),
        specular * ComputeConductorFresnelChannel(lightHalf, coat.ConductorEta.Z, coat.ConductorK.Z),
    };
}

[[nodiscard]] float32 LinearToSrgbChannel(float32 linear) noexcept
{
    const float32 clamped = ClampFloat(linear, 0.0F, 1.0F);
    if (clamped <= SRGB_LINEAR_THRESHOLD)
    {
        return clamped * SRGB_LINEAR_SCALE;
    }
    return SRGB_SCALE * std::pow(clamped, SRGB_EXPONENT) - SRGB_OFFSET;
}

[[nodiscard]] QRgb ShadeToDisplayPixel(math::Vector3 linearRadiance, float32 exposureMultiplier) noexcept
{
    const float32 safeExposure =
        std::isfinite(exposureMultiplier) == true && exposureMultiplier > 0.0F ? exposureMultiplier : 1.0F;
    // Simple Reinhard roll-off keeps highlights readable without clipping the coat lobe flat.
    const auto mapChannel = [safeExposure](float32 value) {
        const float32 exposed = std::max(0.0F, std::isfinite(value) == true ? value * safeExposure : 0.0F);
        const float32 mapped = exposed / (exposed + TONE_MAP_HIGHLIGHT_OFFSET);
        return static_cast<int>(std::lround(LinearToSrgbChannel(mapped) * CHANNEL_MAX_BYTE));
    };
    return qRgba(mapChannel(linearRadiance.X),
                 mapChannel(linearRadiance.Y),
                 mapChannel(linearRadiance.Z),
                 static_cast<int>(BACKGROUND_ALPHA_BYTE));
}

[[nodiscard]] bool ReadCoatingValues(format::MaterialModel model, const QJsonObject& coating, CoatingValues& outValues)
{
    if (IsCoatingValidForPreview(model, coating) == false)
    {
        return false;
    }
    CoatingValues result;
    result.Alpha = static_cast<float32>(coating.value(QStringLiteral("alpha")).toDouble());
    result.Eta = static_cast<float32>(coating.value(QStringLiteral("eta")).toDouble());
    result.Thickness = static_cast<float32>(coating.value(QStringLiteral("thickness")).toDouble());
    if (model == format::MaterialModel::CoatedConductor)
    {
        result.ConductorAlpha = static_cast<float32>(coating.value(QStringLiteral("conductor_alpha")).toDouble());
        const QJsonArray etaArray = coating.value(QStringLiteral("conductor_eta")).toArray();
        const QJsonArray kArray = coating.value(QStringLiteral("conductor_k")).toArray();
        result.ConductorEta = {static_cast<float32>(etaArray.at(0).toDouble()),
                               static_cast<float32>(etaArray.at(1).toDouble()),
                               static_cast<float32>(etaArray.at(2).toDouble())};
        result.ConductorK = {static_cast<float32>(kArray.at(0).toDouble()),
                             static_cast<float32>(kArray.at(1).toDouble()),
                             static_cast<float32>(kArray.at(2).toDouble())};
    }
    outValues = result;
    return true;
}

[[nodiscard]] QVector<IsolatedPreviewLight> MakeNeutralRigLights()
{
    return {
        {
            .LightKind = IsolatedPreviewLight::Kind::Directional,
            .DirectionToLight = NormalizeVector(NEUTRAL_KEY_DIRECTION),
            .RadianceRgb = {NEUTRAL_KEY_RADIANCE, NEUTRAL_KEY_RADIANCE, NEUTRAL_KEY_RADIANCE},
        },
        {
            .LightKind = IsolatedPreviewLight::Kind::Directional,
            .DirectionToLight = NormalizeVector(NEUTRAL_FILL_DIRECTION),
            .RadianceRgb = {NEUTRAL_FILL_RADIANCE, NEUTRAL_FILL_RADIANCE, NEUTRAL_FILL_RADIANCE},
        },
    };
}

[[nodiscard]] math::Vector3 ShadeSurfacePoint(const IsolatedPreviewInput& input,
                                              const CoatingValues& coat,
                                              const QVector<IsolatedPreviewLight>& lights,
                                              math::Vector3 environment,
                                              math::Vector3 normal,
                                              math::Vector3 viewDirection) noexcept
{
    const math::Vector3 unitNormal = NormalizeVector(normal);
    const math::Vector3 unitView = NormalizeVector(viewDirection);
    const float32 cosineView = std::max(ComputeDot(unitNormal, unitView), 0.0F);
    float32 viewTransmission = 0.0F;
    math::Vector3 envFresnel{};
    if (input.Profile == IsolatedPreviewProfile::ClearCoatTrial)
    {
        const float32 relativeIndex = (coat.Eta - 1.0F) / (coat.Eta + 1.0F);
        const float32 coatF0 = relativeIndex * relativeIndex;
        viewTransmission = ComputeClearCoatTransmission(cosineView, coat.Eta, coat.Thickness) / (coat.Eta * coat.Eta);
        const float32 diffuseWeight =
            viewTransmission * ComputeClearCoatTransmission(ENVIRONMENT_MEAN_COSINE, coat.Eta, coat.Thickness);
        const float32 specularEnv = coatF0 + (1.0F - coatF0) * ComputeFifth(1.0F - cosineView);
        envFresnel = {specularEnv, specularEnv, specularEnv};
        math::Vector3 total{
            environment.X * (input.BaseColorLinear.X * diffuseWeight + envFresnel.X),
            environment.Y * (input.BaseColorLinear.Y * diffuseWeight + envFresnel.Y),
            environment.Z * (input.BaseColorLinear.Z * diffuseWeight + envFresnel.Z),
        };
        for (const IsolatedPreviewLight& light : lights)
        {
            const math::Vector3 brdf = EvaluateClearCoat(input.BaseColorLinear,
                                                         unitNormal,
                                                         unitView,
                                                         light.DirectionToLight,
                                                         coat,
                                                         viewTransmission);
            total.X += brdf.X * light.RadianceRgb.X;
            total.Y += brdf.Y * light.RadianceRgb.Y;
            total.Z += brdf.Z * light.RadianceRgb.Z;
        }
        return total;
    }
    if (input.Profile == IsolatedPreviewProfile::CoatedConductorRaster)
    {
        math::Vector3 total{
            environment.X * ComputeConductorFresnelChannel(cosineView, coat.ConductorEta.X, coat.ConductorK.X),
            environment.Y * ComputeConductorFresnelChannel(cosineView, coat.ConductorEta.Y, coat.ConductorK.Y),
            environment.Z * ComputeConductorFresnelChannel(cosineView, coat.ConductorEta.Z, coat.ConductorK.Z),
        };
        for (const IsolatedPreviewLight& light : lights)
        {
            const math::Vector3 brdf =
                EvaluateConductorApproximation(unitNormal, unitView, light.DirectionToLight, coat);
            total.X += brdf.X * light.RadianceRgb.X;
            total.Y += brdf.Y * light.RadianceRgb.Y;
            total.Z += brdf.Z * light.RadianceRgb.Z;
        }
        return total;
    }
    const float32 roughness = input.Model == format::MaterialModel::CoatedDiffuse
                                  ? std::sqrt(std::max(coat.Alpha, MIN_COAT_ALPHA))
                                  : input.BaseRoughness;
    const float32 metallic = input.BaseMetallic;
    const float32 fresnelWeight = ComputeFifth(1.0F - cosineView);
    const float32 f0R = DIELECTRIC_F0 + (input.BaseColorLinear.X - DIELECTRIC_F0) * metallic;
    const float32 f0G = DIELECTRIC_F0 + (input.BaseColorLinear.Y - DIELECTRIC_F0) * metallic;
    const float32 f0B = DIELECTRIC_F0 + (input.BaseColorLinear.Z - DIELECTRIC_F0) * metallic;
    const float32 fR = f0R + (1.0F - f0R) * fresnelWeight;
    const float32 fG = f0G + (1.0F - f0G) * fresnelWeight;
    const float32 fB = f0B + (1.0F - f0B) * fresnelWeight;
    // The lit shader's hemispherical diffuse weight.
    const float32 diffuseWeight =
        (1.0F - metallic) * ludus::graphics::renderer::ComputeLitDiffuseTransmission(cosineView);
    math::Vector3 total{
        environment.X * (input.BaseColorLinear.X * diffuseWeight * (1.0F - f0R) + fR),
        environment.Y * (input.BaseColorLinear.Y * diffuseWeight * (1.0F - f0G) + fG),
        environment.Z * (input.BaseColorLinear.Z * diffuseWeight * (1.0F - f0B) + fB),
    };
    for (const IsolatedPreviewLight& light : lights)
    {
        const math::Vector3 brdf =
            EvaluateLitBrdf(input.BaseColorLinear, unitNormal, unitView, light.DirectionToLight, metallic, roughness);
        total.X += brdf.X * light.RadianceRgb.X;
        total.Y += brdf.Y * light.RadianceRgb.Y;
        total.Z += brdf.Z * light.RadianceRgb.Z;
    }
    return total;
}

[[nodiscard]] math::Vector3 RotatePointForMeshPreview(math::Vector3 point) noexcept
{
    const float32 cosY = std::cos(MESH_ROTATE_Y_RADIANS);
    const float32 sinY = std::sin(MESH_ROTATE_Y_RADIANS);
    const math::Vector3 aroundY{
        point.X * cosY + point.Z * sinY,
        point.Y,
        -point.X * sinY + point.Z * cosY,
    };
    const float32 cosX = std::cos(MESH_ROTATE_X_RADIANS);
    const float32 sinX = std::sin(MESH_ROTATE_X_RADIANS);
    return {
        aroundY.X,
        aroundY.Y * cosX - aroundY.Z * sinX,
        aroundY.Y * sinX + aroundY.Z * cosX,
    };
}

[[nodiscard]] QImage RenderShapeImage(const IsolatedPreviewInput& input,
                                      const CoatingValues& coat,
                                      const QVector<IsolatedPreviewLight>& lights,
                                      math::Vector3 environment,
                                      IsolatedPreviewShape shape,
                                      int32 extent,
                                      QVector<bool>& outCoverage)
{
    QImage image(extent, extent, QImage::Format_ARGB32);
    const QRgb background = ShadeToDisplayPixel({BACKGROUND_LINEAR, BACKGROUND_LINEAR, BACKGROUND_LINEAR}, 1.0F);
    image.fill(background);
    const usize pixelCount = static_cast<usize>(extent) * static_cast<usize>(extent);
    outCoverage.fill(false, static_cast<qsizetype>(pixelCount));
    const float32 inverseExtent = 1.0F / static_cast<float32>(extent);
    const math::Vector3 viewDirection{0.0F, 0.0F, 1.0F};

    if (shape == IsolatedPreviewShape::Sphere)
    {
        for (int32 y = 0; y < extent; ++y)
        {
            const float32 ndcY = 1.0F - (static_cast<float32>(y) + 0.5F) * 2.0F * inverseExtent;
            for (int32 x = 0; x < extent; ++x)
            {
                const float32 ndcX = (static_cast<float32>(x) + 0.5F) * 2.0F * inverseExtent - 1.0F;
                const float32 localX = ndcX / SPHERE_RADIUS;
                const float32 localY = ndcY / SPHERE_RADIUS;
                const float32 radiusSquared = localX * localX + localY * localY;
                if (radiusSquared > 1.0F)
                {
                    continue;
                }
                const float32 localZ = std::sqrt(std::max(0.0F, 1.0F - radiusSquared));
                const math::Vector3 normal{localX, localY, localZ};
                const math::Vector3 radiance =
                    ShadeSurfacePoint(input, coat, lights, environment, normal, viewDirection);
                image.setPixel(x, y, ShadeToDisplayPixel(radiance, input.ExposureMultiplier));
                outCoverage[y * extent + x] = true;
            }
        }
        return image;
    }

    if (shape == IsolatedPreviewShape::Plane)
    {
        const float32 cosTilt = std::cos(PLANE_TILT_RADIANS);
        const float32 sinTilt = std::sin(PLANE_TILT_RADIANS);
        const math::Vector3 normal{0.0F, -sinTilt, cosTilt};
        for (int32 y = 0; y < extent; ++y)
        {
            const float32 ndcY = 1.0F - (static_cast<float32>(y) + 0.5F) * 2.0F * inverseExtent;
            for (int32 x = 0; x < extent; ++x)
            {
                const float32 ndcX = (static_cast<float32>(x) + 0.5F) * 2.0F * inverseExtent - 1.0F;
                if (std::abs(ndcX) > PLANE_HALF_EXTENT || std::abs(ndcY) > PLANE_HALF_EXTENT)
                {
                    continue;
                }
                const math::Vector3 pixelView =
                    NormalizeVector({-ndcX * PLANE_VIEW_PERSPECTIVE, -ndcY * PLANE_VIEW_PERSPECTIVE, 1.0F});
                const math::Vector3 radiance = ShadeSurfacePoint(input, coat, lights, environment, normal, pixelView);
                image.setPixel(x, y, ShadeToDisplayPixel(radiance, input.ExposureMultiplier));
                outCoverage[y * extent + x] = true;
            }
        }
        return image;
    }

    // Software z-buffered rasterization of the detached normalized mesh.
    QVector<float32> depthBuffer(static_cast<qsizetype>(pixelCount), std::numeric_limits<float32>::infinity());
    const IsolatedPreviewMesh& mesh = input.SelectedMesh;
    const auto project = [extent](math::Vector3 rotated) {
        const float32 depth = std::max(VISIBILITY_EPSILON, CAMERA_Z - rotated.Z);
        const float32 screenX = (rotated.X / (depth * CAMERA_FOV_TAN) * 0.5F + 0.5F) * static_cast<float32>(extent);
        const float32 screenY = (0.5F - rotated.Y / (depth * CAMERA_FOV_TAN) * 0.5F) * static_cast<float32>(extent);
        return math::Vector3{screenX, screenY, depth};
    };
    for (qsizetype index = 0; index + 2 < mesh.Indices.size(); index += TRIANGLE_CORNER_COUNT)
    {
        const uint32 indexA = mesh.Indices[index];
        const uint32 indexB = mesh.Indices[index + 1];
        const uint32 indexC = mesh.Indices[index + 2];
        if (static_cast<qsizetype>(indexA) >= mesh.Positions.size() ||
            static_cast<qsizetype>(indexB) >= mesh.Positions.size() ||
            static_cast<qsizetype>(indexC) >= mesh.Positions.size())
        {
            continue;
        }
        const math::Vector3 posA = RotatePointForMeshPreview(mesh.Positions[static_cast<qsizetype>(indexA)]);
        const math::Vector3 posB = RotatePointForMeshPreview(mesh.Positions[static_cast<qsizetype>(indexB)]);
        const math::Vector3 posC = RotatePointForMeshPreview(mesh.Positions[static_cast<qsizetype>(indexC)]);
        const math::Vector3 screenA = project(posA);
        const math::Vector3 screenB = project(posB);
        const math::Vector3 screenC = project(posC);
        const float32 area =
            (screenB.X - screenA.X) * (screenC.Y - screenA.Y) - (screenB.Y - screenA.Y) * (screenC.X - screenA.X);
        if (std::abs(area) <= VISIBILITY_EPSILON)
        {
            continue;
        }
        const math::Vector3 normA = RotatePointForMeshPreview(mesh.Normals[static_cast<qsizetype>(indexA)]);
        const math::Vector3 normB = RotatePointForMeshPreview(mesh.Normals[static_cast<qsizetype>(indexB)]);
        const math::Vector3 normC = RotatePointForMeshPreview(mesh.Normals[static_cast<qsizetype>(indexC)]);
        const int32 minX = std::max(0, static_cast<int32>(std::floor(std::min({screenA.X, screenB.X, screenC.X}))));
        const int32 maxX =
            std::min(extent - 1, static_cast<int32>(std::ceil(std::max({screenA.X, screenB.X, screenC.X}))));
        const int32 minY = std::max(0, static_cast<int32>(std::floor(std::min({screenA.Y, screenB.Y, screenC.Y}))));
        const int32 maxY =
            std::min(extent - 1, static_cast<int32>(std::ceil(std::max({screenA.Y, screenB.Y, screenC.Y}))));
        const float32 inverseArea = 1.0F / area;
        for (int32 y = minY; y <= maxY; ++y)
        {
            const float32 sampleY = static_cast<float32>(y) + 0.5F;
            for (int32 x = minX; x <= maxX; ++x)
            {
                const float32 sampleX = static_cast<float32>(x) + 0.5F;
                const float32 weightA =
                    ((screenB.X - sampleX) * (screenC.Y - sampleY) - (screenB.Y - sampleY) * (screenC.X - sampleX)) *
                    inverseArea;
                const float32 weightB =
                    ((screenC.X - sampleX) * (screenA.Y - sampleY) - (screenC.Y - sampleY) * (screenA.X - sampleX)) *
                    inverseArea;
                const float32 weightC = 1.0F - weightA - weightB;
                if (weightA < 0.0F || weightB < 0.0F || weightC < 0.0F)
                {
                    continue;
                }
                const float32 depth = weightA * screenA.Z + weightB * screenB.Z + weightC * screenC.Z;
                const qsizetype bufferIndex = static_cast<qsizetype>(y) * extent + x;
                if (depth >= depthBuffer[bufferIndex])
                {
                    continue;
                }
                depthBuffer[bufferIndex] = depth;
                math::Vector3 normal{
                    weightA * normA.X + weightB * normB.X + weightC * normC.X,
                    weightA * normA.Y + weightB * normB.Y + weightC * normC.Y,
                    weightA * normA.Z + weightB * normB.Z + weightC * normC.Z,
                };
                if (ComputeDot(normal, viewDirection) < 0.0F)
                {
                    normal = {-normal.X, -normal.Y, -normal.Z};
                }
                const math::Vector3 radiance =
                    ShadeSurfacePoint(input, coat, lights, environment, normal, viewDirection);
                image.setPixel(x, y, ShadeToDisplayPixel(radiance, input.ExposureMultiplier));
                outCoverage[bufferIndex] = true;
            }
        }
    }
    return image;
}

[[nodiscard]] QString DescribeWorldLightingSummary(const IsolatedPreviewLightingSummary& summary)
{
    if (summary.HasWorldLights == false && summary.HasWorldEnvironment == false)
    {
        return QStringLiteral("No authored World lights or environment");
    }
    QStringList parts;
    if (summary.DirectionalCount > 0)
    {
        parts.append(QStringLiteral("%1 directional").arg(summary.DirectionalCount));
    }
    if (summary.PointCount > 0)
    {
        parts.append(QStringLiteral("%1 point").arg(summary.PointCount));
    }
    if (summary.SpotCount > 0)
    {
        parts.append(QStringLiteral("%1 spot").arg(summary.SpotCount));
    }
    if (summary.OmittedCount > 0)
    {
        parts.append(QStringLiteral("%1 omitted").arg(summary.OmittedCount));
    }
    if (parts.isEmpty() == true)
    {
        return QStringLiteral("World environment only");
    }
    return QStringLiteral("World lights: %1").arg(parts.join(QStringLiteral(", ")));
}
} // namespace

IsolatedPreviewLightingSummary ExtractIsolatedPreviewLighting(const RenderScene& presentedScene)
{
    IsolatedPreviewLightingSummary summary;
    const graphics::renderer::LightSelection& authored = presentedScene.AuthoredLights;
    for (usize index = 0; index < authored.Count; ++index)
    {
        const graphics::renderer::DirectLight& source = authored.Lights[index];
        if (source.Intensity <= 0.0F || source.RasterIntensityMultiplier <= 0.0F)
        {
            continue;
        }
        if (source.Kind == graphics::renderer::LightKind::AreaOneSided ||
            source.Kind == graphics::renderer::LightKind::AreaTwoSided)
        {
            ++summary.OmittedCount;
            continue;
        }
        if (static_cast<usize>(summary.Lights.size()) >= MAX_ISOLATED_PREVIEW_LIGHTS)
        {
            ++summary.OmittedCount;
            continue;
        }
        IsolatedPreviewLight previewLight;
        const float32 scaledIntensity = source.Intensity * source.RasterIntensityMultiplier;
        previewLight.RadianceRgb = {source.Color.X * scaledIntensity,
                                    source.Color.Y * scaledIntensity,
                                    source.Color.Z * scaledIntensity};
        if (source.Kind == graphics::renderer::LightKind::Directional)
        {
            const math::Vector3 toLight{-source.Direction.X, -source.Direction.Y, -source.Direction.Z};
            if (ComputeDot(toLight, toLight) <= LIGHT_DIRECTION_EPSILON)
            {
                continue;
            }
            previewLight.LightKind = IsolatedPreviewLight::Kind::Directional;
            previewLight.DirectionToLight = NormalizeVector(toLight);
            ++summary.DirectionalCount;
        }
        else
        {
            const math::Vector3 position = source.Position;
            const math::Vector3 toLight = ComputeDot(position, position) > LIGHT_DIRECTION_EPSILON
                                              ? NormalizeVector(position)
                                              : math::Vector3{0.0F, 0.0F, 1.0F};
            previewLight.LightKind = source.Kind == graphics::renderer::LightKind::Spot
                                         ? IsolatedPreviewLight::Kind::Spot
                                         : IsolatedPreviewLight::Kind::Point;
            previewLight.DirectionToLight = toLight;
            previewLight.PositionLocal = position;
            previewLight.Range = source.Range;
            previewLight.InnerCos = source.InnerCos;
            previewLight.OuterCos = source.OuterCos;
            if (previewLight.LightKind == IsolatedPreviewLight::Kind::Spot)
            {
                ++summary.SpotCount;
            }
            else
            {
                ++summary.PointCount;
            }
        }
        summary.Lights.append(previewLight);
    }
    summary.HasWorldLights = summary.Lights.isEmpty() == false;

    if (presentedScene.Definition != nullptr)
    {
        const resources::SceneEnvironment& environment = presentedScene.Definition->Environment;
        if (environment.Pixels.IsEmpty() == false)
        {
            math::Vector3 sum{};
            for (const math::Vector3& pixel : environment.Pixels)
            {
                sum.X += std::max(0.0F, pixel.X);
                sum.Y += std::max(0.0F, pixel.Y);
                sum.Z += std::max(0.0F, pixel.Z);
            }
            const float32 inverseCount = 1.0F / static_cast<float32>(environment.Pixels.GetSize());
            summary.EnvironmentRgb = {sum.X * inverseCount, sum.Y * inverseCount, sum.Z * inverseCount};
        }
        else
        {
            summary.EnvironmentRgb = {
                std::max(0.0F, environment.Rgb.X),
                std::max(0.0F, environment.Rgb.Y),
                std::max(0.0F, environment.Rgb.Z),
            };
        }
        summary.HasWorldEnvironment =
            summary.EnvironmentRgb.X > 0.0F || summary.EnvironmentRgb.Y > 0.0F || summary.EnvironmentRgb.Z > 0.0F;
    }
    summary.Description = DescribeWorldLightingSummary(summary);
    return summary;
}

IsolatedPreviewMesh ExtractIsolatedPreviewMesh(const RenderScene& presentedScene, const QString& entityId)
{
    IsolatedPreviewMesh result;
    const PreviewObject* objectOrNull = nullptr;
    for (const PreviewObject& object : presentedScene.Objects)
    {
        if (object.Id == entityId)
        {
            objectOrNull = &object;
            break;
        }
    }
    if (objectOrNull == nullptr)
    {
        result.UnavailableReason = QStringLiteral("the selected object is not in the presented scene");
        return result;
    }
    result.Name = objectOrNull->Name.isEmpty() == false ? objectOrNull->Name : entityId;
    if (objectOrNull->Mesh < 0 || objectOrNull->Mesh >= presentedScene.Meshes.size())
    {
        result.UnavailableReason = QStringLiteral("the mesh index is unavailable");
        return result;
    }
    const BorrowedView<const math::Vector3> positions = GetRenderSceneMeshPositions(presentedScene, objectOrNull->Mesh);
    const BorrowedView<const uint32> indices = GetRenderSceneMeshIndices(presentedScene, objectOrNull->Mesh);
    if (positions.GetSize() == 0 || indices.GetSize() < static_cast<usize>(TRIANGLE_CORNER_COUNT))
    {
        result.UnavailableReason = QStringLiteral("the mesh has no triangles");
        return result;
    }
    const usize triangleCount = indices.GetSize() / static_cast<usize>(TRIANGLE_CORNER_COUNT);
    if (triangleCount > MAX_ISOLATED_PREVIEW_TRIANGLES)
    {
        result.UnavailableReason = QStringLiteral("mesh has %1 triangles (preview limit is %2)")
                                       .arg(static_cast<qulonglong>(triangleCount))
                                       .arg(static_cast<qulonglong>(MAX_ISOLATED_PREVIEW_TRIANGLES));
        return result;
    }
    math::Vector3 minimum = positions[0];
    math::Vector3 maximum = positions[0];
    for (usize index = 1; index < positions.GetSize(); ++index)
    {
        minimum.X = std::min(minimum.X, positions[index].X);
        minimum.Y = std::min(minimum.Y, positions[index].Y);
        minimum.Z = std::min(minimum.Z, positions[index].Z);
        maximum.X = std::max(maximum.X, positions[index].X);
        maximum.Y = std::max(maximum.Y, positions[index].Y);
        maximum.Z = std::max(maximum.Z, positions[index].Z);
    }
    const math::Vector3 center{
        (minimum.X + maximum.X) * 0.5F,
        (minimum.Y + maximum.Y) * 0.5F,
        (minimum.Z + maximum.Z) * 0.5F,
    };
    const float32 span = std::max({maximum.X - minimum.X, maximum.Y - minimum.Y, maximum.Z - minimum.Z});
    if (std::isfinite(span) == false || span <= VISIBILITY_EPSILON)
    {
        result.UnavailableReason = QStringLiteral("the mesh bounds are degenerate");
        return result;
    }
    const float32 scale = MESH_FIT_EXTENT / span;
    result.Positions.reserve(static_cast<qsizetype>(positions.GetSize()));
    for (usize index = 0; index < positions.GetSize(); ++index)
    {
        result.Positions.append({
            (positions[index].X - center.X) * scale,
            (positions[index].Y - center.Y) * scale,
            (positions[index].Z - center.Z) * scale,
        });
    }
    result.Indices.reserve(static_cast<qsizetype>(triangleCount * static_cast<usize>(TRIANGLE_CORNER_COUNT)));
    for (usize index = 0; index < triangleCount * static_cast<usize>(TRIANGLE_CORNER_COUNT); ++index)
    {
        result.Indices.append(indices[index]);
    }
    result.Normals.fill({}, result.Positions.size());
    for (usize index = 0; index + 2 < triangleCount * static_cast<usize>(TRIANGLE_CORNER_COUNT);
         index += static_cast<usize>(TRIANGLE_CORNER_COUNT))
    {
        const uint32 indexA = result.Indices[static_cast<qsizetype>(index)];
        const uint32 indexB = result.Indices[static_cast<qsizetype>(index + 1)];
        const uint32 indexC = result.Indices[static_cast<qsizetype>(index + 2)];
        if (static_cast<qsizetype>(indexA) >= result.Positions.size() ||
            static_cast<qsizetype>(indexB) >= result.Positions.size() ||
            static_cast<qsizetype>(indexC) >= result.Positions.size())
        {
            continue;
        }
        const math::Vector3 posA = result.Positions[static_cast<qsizetype>(indexA)];
        const math::Vector3 posB = result.Positions[static_cast<qsizetype>(indexB)];
        const math::Vector3 posC = result.Positions[static_cast<qsizetype>(indexC)];
        const math::Vector3 edgeAB{posB.X - posA.X, posB.Y - posA.Y, posB.Z - posA.Z};
        const math::Vector3 edgeAC{posC.X - posA.X, posC.Y - posA.Y, posC.Z - posA.Z};
        const math::Vector3 faceNormal = ComputeCross(edgeAB, edgeAC);
        for (const uint32 corner : {indexA, indexB, indexC})
        {
            math::Vector3& inoutNormal = result.Normals[static_cast<qsizetype>(corner)];
            inoutNormal.X += faceNormal.X;
            inoutNormal.Y += faceNormal.Y;
            inoutNormal.Z += faceNormal.Z;
        }
    }
    for (math::Vector3& inoutNormal : result.Normals)
    {
        inoutNormal = NormalizeVector(inoutNormal);
    }
    result.TriangleCount = triangleCount;
    result.IsValid = true;
    return result;
}

IsolatedPreviewProfile GetDefaultIsolatedPreviewProfile(format::MaterialModel model)
{
    if (model == format::MaterialModel::CoatedConductor)
    {
        return IsolatedPreviewProfile::CoatedConductorRaster;
    }
    return IsolatedPreviewProfile::ClearCoatTrial;
}

QString DescribeIsolatedPreviewProfile(IsolatedPreviewProfile profile)
{
    switch (profile)
    {
        case IsolatedPreviewProfile::ClearCoatTrial:
            return QStringLiteral("Raster: Clear coat (experimental)");
        case IsolatedPreviewProfile::Lit:
            return QStringLiteral("Raster: Lit");
        case IsolatedPreviewProfile::CoatedConductorRaster:
            return QStringLiteral("Raster: Coated conductor approximation");
    }
    return QStringLiteral("Raster: Lit");
}

QString DescribeIsolatedPreviewLimitation(format::MaterialModel model, IsolatedPreviewProfile profile)
{
    if (model == format::MaterialModel::CoatedConductor || profile == IsolatedPreviewProfile::CoatedConductorRaster)
    {
        return QStringLiteral("Raster approximates metallic paint from the conductor layer and omits the coat's "
                              "internal walk. Fixed-dimension reference profiles cannot capture this material.");
    }
    if (profile == IsolatedPreviewProfile::ClearCoatTrial)
    {
        return QStringLiteral("Approximates the dielectric coat with GGX reflection and Beer-Lambert transmission "
                              "on both legs. Omits the internal inter-reflection walk and shadows; use a compatible "
                              "reference capture for ground truth.");
    }
    return QStringLiteral("Raster: Lit uses a roughness-only approximation. Coat IOR and optical thickness are not "
                          "separated here; switch to Raster: Clear coat (experimental) to compare all three values.");
}

bool IsCoatingValidForPreview(format::MaterialModel model, const QJsonObject& coating)
{
    if (coating.isEmpty() == true)
    {
        return false;
    }
    for (const CoatingField& field : GetCoatingFields(model))
    {
        const QJsonValue value = field.Read(coating);
        if (value.isDouble() == false)
        {
            return false;
        }
        const float64 numeric = value.toDouble();
        if (std::isfinite(numeric) == false || numeric < static_cast<float64>(field.Minimum) ||
            numeric > static_cast<float64>(field.Maximum))
        {
            return false;
        }
    }
    return true;
}

void RenderIsolatedMaterialPreview(const IsolatedPreviewInput& input, IsolatedPreviewResult& outResult)
{
    outResult = {};
    const int32 extent = std::clamp(input.Extent, MIN_PREVIEW_EXTENT, MAX_PREVIEW_EXTENT);
    CoatingValues inheritedCoat;
    CoatingValues draftCoat;
    const bool hasInherited = ReadCoatingValues(input.Model, input.InheritedCoating, inheritedCoat);
    outResult.HasValidDraft = ReadCoatingValues(input.Model, input.DraftCoating, draftCoat);
    if (hasInherited == false)
    {
        inheritedCoat = draftCoat;
    }
    if (outResult.HasValidDraft == false)
    {
        draftCoat = inheritedCoat;
    }

    IsolatedPreviewShape shape = input.Shape;
    if (shape == IsolatedPreviewShape::SelectedMesh && input.SelectedMesh.IsValid == false)
    {
        shape = IsolatedPreviewShape::Sphere;
        outResult.HasFallbackShape = true;
        outResult.ShapeLabel =
            QStringLiteral("Sphere (mesh unavailable: %1)")
                .arg(input.SelectedMesh.UnavailableReason.isEmpty() == false ? input.SelectedMesh.UnavailableReason
                                                                             : QStringLiteral("not loaded"));
    }
    else if (shape == IsolatedPreviewShape::SelectedMesh)
    {
        outResult.ShapeLabel = QStringLiteral("Selected mesh: %1 (%2 triangles)")
                                   .arg(input.SelectedMesh.Name)
                                   .arg(static_cast<qulonglong>(input.SelectedMesh.TriangleCount));
    }
    else if (shape == IsolatedPreviewShape::Plane)
    {
        outResult.ShapeLabel = QStringLiteral("Plane (isolated)");
    }
    else
    {
        outResult.ShapeLabel = QStringLiteral("Sphere (isolated)");
    }

    QVector<IsolatedPreviewLight> lights;
    math::Vector3 environment{};
    const bool shouldUseNeutralRig =
        input.Lighting == IsolatedPreviewLighting::NeutralRig ||
        (input.WorldLighting.HasWorldLights == false && input.WorldLighting.HasWorldEnvironment == false);
    if (shouldUseNeutralRig == true)
    {
        lights = MakeNeutralRigLights();
        environment = {NEUTRAL_ENVIRONMENT, NEUTRAL_ENVIRONMENT, NEUTRAL_ENVIRONMENT};
        outResult.IsNeutralRigUsed = true;
        outResult.LightingLabel = input.Lighting == IsolatedPreviewLighting::NeutralRig
                                      ? QStringLiteral("Neutral preview rig (isolated only; World lights unchanged)")
                                      : QStringLiteral("Neutral preview rig (World has no lights; World unchanged)");
        outResult.EnvironmentLabel =
            QStringLiteral("Environment: neutral (%1 linear)")
                .arg(QString::number(static_cast<double>(NEUTRAL_ENVIRONMENT), 'g', ENVIRONMENT_DISPLAY_DIGITS));
    }
    else
    {
        lights = input.WorldLighting.Lights;
        environment = input.WorldLighting.EnvironmentRgb;
        outResult.LightingLabel = input.WorldLighting.Description;
        outResult.EnvironmentLabel =
            QStringLiteral("Environment: (%1, %2, %3) linear")
                .arg(QString::number(static_cast<double>(environment.X), 'g', ENVIRONMENT_DISPLAY_DIGITS),
                     QString::number(static_cast<double>(environment.Y), 'g', ENVIRONMENT_DISPLAY_DIGITS),
                     QString::number(static_cast<double>(environment.Z), 'g', ENVIRONMENT_DISPLAY_DIGITS));
    }

    outResult.ExposureLabel =
        input.ExposureLabel.isEmpty() == false ? input.ExposureLabel : QStringLiteral("Exposure: +0.0 EV (sRGB)");
    outResult.ProfileLabel = DescribeIsolatedPreviewProfile(input.Profile);
    outResult.ProfileLimitation = DescribeIsolatedPreviewLimitation(input.Model, input.Profile);
    if (input.WorldProfileLabel.isEmpty() == false)
    {
        outResult.ProfileLabel += QStringLiteral(" · World viewport: %1").arg(input.WorldProfileLabel);
    }

    QVector<bool> inheritedCoverage;
    QVector<bool> draftCoverage;
    outResult.InheritedImage =
        RenderShapeImage(input, inheritedCoat, lights, environment, shape, extent, inheritedCoverage);
    outResult.DraftImage = RenderShapeImage(input, draftCoat, lights, environment, shape, extent, draftCoverage);

    float64 sumAbsDifference = 0.0;
    float64 maxDifference = 0.0;
    usize coveredSamples = 0;
    const float64 inverseByte = 1.0 / static_cast<float64>(CHANNEL_MAX_BYTE);
    for (int32 y = 0; y < extent; ++y)
    {
        for (int32 x = 0; x < extent; ++x)
        {
            const qsizetype coverageIndex = static_cast<qsizetype>(y) * extent + x;
            if (inheritedCoverage[coverageIndex] == false && draftCoverage[coverageIndex] == false)
            {
                continue;
            }
            const QRgb left = outResult.InheritedImage.pixel(x, y);
            const QRgb right = outResult.DraftImage.pixel(x, y);
            const float64 diffR = std::abs(qRed(left) - qRed(right)) * inverseByte;
            const float64 diffG = std::abs(qGreen(left) - qGreen(right)) * inverseByte;
            const float64 diffB = std::abs(qBlue(left) - qBlue(right)) * inverseByte;
            sumAbsDifference += diffR + diffG + diffB;
            maxDifference = std::max({maxDifference, diffR, diffG, diffB});
            coveredSamples += format::MATERIAL_RGB_CHANNELS;
        }
    }
    if (coveredSamples > 0)
    {
        outResult.MeanAbsoluteDifference = sumAbsDifference / static_cast<float64>(coveredSamples);
        outResult.MaxChannelDifference = maxDifference;
    }
}

} // namespace ludus::editor
