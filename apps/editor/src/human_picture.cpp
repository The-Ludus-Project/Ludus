#include "internal/human_picture.h"
#include "internal/render_scene.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/procedural/character/human_appearance.h>

#include <climits>
#include <string_view>

namespace ludus::editor
{
using namespace foundation;
namespace math = foundation::math;
using content::procedural::GetHumanSlotName;
using content::procedural::HUMAN_HAIR_REGION_COUNT;
using content::procedural::HumanHairRegion;
using content::procedural::HumanSlot;

namespace
{
/// Samples per pixel side. Hair cards end in strands narrower than a pixel.
constexpr int32 SAMPLES = 3;
constexpr usize CORNERS = 3;
/// Metres from the eyes to the camera: far enough that a face keeps its proportions.
constexpr float32 CAMERA_DISTANCE = 1;
/// Triangles nearer than this many metres are left out instead of clipped; nothing of a person at rest is.
constexpr float32 NEAR_DISTANCE = 0.1F;
constexpr int32 MAXIMUM_CODE = 255;
constexpr int32 CODE_COUNT = 256;
constexpr usize RGBA_CHANNELS = 4;
/// Skylight on surfaces that face up and down, and the key light, all relative to white.
constexpr float32 SKY_LIGHT = 0.55F;
constexpr float32 GROUND_LIGHT = 0.22F;
constexpr float32 KEY_LIGHT = 0.85F;
/// Strength and exponent of the highlight that keeps black hair readable.
constexpr float32 HIGHLIGHT = 0.05F;
constexpr float64 HIGHLIGHT_EXPONENT = 12;
/// Key light in camera axes: from the upper left, in front of the person.
constexpr math::Vector3 KEY_DIRECTION{-0.45F, 0.6F, 0.66F};

/// View of a region, in units of the distance between the eyes.
struct RegionView final
{
    float32 CentreHeight = 0; ///< Above the eyes.
    float32 HalfExtent = 1;
    float32 YawDegrees = 0; ///< Turns the camera toward the person's left.
};
/// In HumanHairRegion order: the whole head, the brows, the lashes and the lower face.
constexpr StaticArray<RegionView, HUMAN_HAIR_REGION_COUNT> REGION_VIEWS{
    {{0.1F, 2.5F, 28}, {0.2F, 1.15F, 12}, {0.05F, 0.9F, 12}, {-0.75F, 1.9F, 28}}};

/// sRGB codes as linear values.
struct LinearTable final
{
    LinearTable()
    {
        for (int32 code = 0; code < CODE_COUNT; ++code)
        {
            Values[static_cast<usize>(code)] = math::DecodeSrgb(static_cast<float32>(code) / MAXIMUM_CODE);
        }
    }
    StaticArray<float32, CODE_COUNT> Values{};
};

/// A vertex in pixels, with what perspective-correct interpolation needs.
struct ScreenVertex final
{
    float32 X = 0;
    float32 Y = 0;
    float32 InverseDepth = 0;
    math::Vector3 Normal;
    math::Vector2 Uv;
};

struct Camera final
{
    math::Vector3 Right;
    math::Vector3 Up;
    math::Vector3 Back; ///< From the target toward the camera.
    math::Vector3 Target;
    float32 PixelsPerSlope = 0;
    float32 CentrePixel = 0;

    [[nodiscard]] math::Vector3 ToCamera(const math::Vector3& direction) const
    {
        return {math::Dot(direction, Right), math::Dot(direction, Up), math::Dot(direction, Back)};
    }
    [[nodiscard]] bool TryProject(const math::Vector3& position, ScreenVertex& outVertex) const
    {
        const math::Vector3 view = ToCamera(position - Target);
        const float32 depth = CAMERA_DISTANCE - view.Z;
        if (depth < NEAR_DISTANCE)
        {
            return false;
        }
        outVertex.InverseDepth = 1 / depth;
        outVertex.X = CentrePixel + (view.X * outVertex.InverseDepth * PixelsPerSlope);
        outVertex.Y = CentrePixel - (view.Y * outVertex.InverseDepth * PixelsPerSlope);
        return true;
    }
};

bool TryFindSlotCentre(const RenderScene& human, HumanSlot slot, math::Vector3& outCentre)
{
    const std::string_view name = GetHumanSlotName(slot);
    const QString suffix = u':' + QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size()));
    for (const PreviewMesh& mesh : human.Meshes)
    {
        if (mesh.Id.endsWith(suffix) == true && mesh.Positions.isEmpty() == false)
        {
            math::Vector3 low = mesh.Positions.first();
            math::Vector3 high = low;
            for (const math::Vector3& position : mesh.Positions)
            {
                low = {math::Min(low.X, position.X), math::Min(low.Y, position.Y), math::Min(low.Z, position.Z)};
                high = {math::Max(high.X, position.X), math::Max(high.Y, position.Y), math::Max(high.Z, position.Z)};
            }
            outCentre = (low + high) * 0.5F;
            return true;
        }
    }
    return false;
}

/// A direction of unit length; a zero one faces the camera.
math::Vector3 ToUnit(const math::Vector3& direction)
{
    math::Vector3 unit{0, 0, 1};
    static_cast<void>(math::TryNormalize(direction, unit));
    return unit;
}

/// Nearest texel of a repeated RGBA8 image.
const uint8* FindTexel(const QImage& image, const math::Vector2& uv)
{
    const float32 u = uv.X - static_cast<float32>(math::Floor(static_cast<float64>(uv.X)));
    const float32 v = uv.Y - static_cast<float32>(math::Floor(static_cast<float64>(uv.Y)));
    const int32 x = math::Min(static_cast<int32>(u * static_cast<float32>(image.width())), image.width() - 1);
    const int32 y = math::Min(static_cast<int32>(v * static_cast<float32>(image.height())), image.height() - 1);
    return image.constScanLine(y) + (static_cast<qsizetype>(x) * image.depth() / CHAR_BIT);
}

/// Linear light and coverage of every sample.
struct Canvas final
{
    int32 Side = 0;
    QVector<math::Vector3> Light;
    QVector<float32> InverseDepths; ///< Zero where nothing is drawn.
};

// The highlight follows James F. Blinn, "Models of Light Reflection for Computer Synthesized Pictures", SIGGRAPH '77,
// Computer Graphics 11(2), pages 192-198 (https://doi.org/10.1145/965141.563893), whose half-vector form is enough to
// tell strands apart. With thanks; it is not the renderer's hair model.
math::Vector3 Shade(const math::Vector3& baseColor, const math::Vector3& cameraNormal)
{
    const math::Vector3 key = ToUnit(KEY_DIRECTION);
    const math::Vector3 half = ToUnit(key + math::Vector3{0, 0, 1});
    const float32 sky = math::Lerp(GROUND_LIGHT, SKY_LIGHT, (cameraNormal.Y * 0.5F) + 0.5F);
    const float32 diffuse = sky + (KEY_LIGHT * math::Max(math::Dot(cameraNormal, key), 0.0F));
    const float64 halfCosine = static_cast<float64>(math::Max(math::Dot(cameraNormal, half), 0.0F));
    const float32 highlight = HIGHLIGHT * static_cast<float32>(math::Pow(halfCosine, HIGHLIGHT_EXPONENT));
    return (baseColor * diffuse) + math::Vector3{highlight, highlight, highlight};
}

void DrawTriangle(const StaticArray<ScreenVertex, CORNERS>& corners,
                  const PreviewSurface& surface,
                  const QImage& texture,
                  const LinearTable& linear,
                  Canvas& inoutCanvas)
{
    const ScreenVertex& a = corners[0];
    const ScreenVertex& b = corners[1];
    const ScreenVertex& c = corners[2];
    const float32 area = ((b.X - a.X) * (c.Y - a.Y)) - ((b.Y - a.Y) * (c.X - a.X));
    if (area == 0)
    {
        return;
    }
    const float32 limit = static_cast<float32>(inoutCanvas.Side);
    const int32 firstX = static_cast<int32>(math::Clamp(math::Min(a.X, math::Min(b.X, c.X)), 0.0F, limit));
    const int32 endX = static_cast<int32>(math::Clamp(math::Max(a.X, math::Max(b.X, c.X)) + 1, 0.0F, limit));
    const int32 firstY = static_cast<int32>(math::Clamp(math::Min(a.Y, math::Min(b.Y, c.Y)), 0.0F, limit));
    const int32 endY = static_cast<int32>(math::Clamp(math::Max(a.Y, math::Max(b.Y, c.Y)) + 1, 0.0F, limit));
    for (int32 y = firstY; y < endY; ++y)
    {
        for (int32 x = firstX; x < endX; ++x)
        {
            const float32 sampleX = static_cast<float32>(x) + 0.5F;
            const float32 sampleY = static_cast<float32>(y) + 0.5F;
            const float32 weightA = (((b.X - sampleX) * (c.Y - sampleY)) - ((b.Y - sampleY) * (c.X - sampleX))) / area;
            const float32 weightB = (((c.X - sampleX) * (a.Y - sampleY)) - ((c.Y - sampleY) * (a.X - sampleX))) / area;
            const float32 weightC = 1 - weightA - weightB;
            if (weightA < 0 || weightB < 0 || weightC < 0)
            {
                continue;
            }
            // One over depth is linear on screen; the attributes follow after dividing by it.
            const float32 inverseDepth =
                (weightA * a.InverseDepth) + (weightB * b.InverseDepth) + (weightC * c.InverseDepth);
            const qsizetype index = (static_cast<qsizetype>(y) * inoutCanvas.Side) + x;
            if (inverseDepth <= inoutCanvas.InverseDepths[index])
            {
                continue;
            }
            const float32 shareA = weightA * a.InverseDepth / inverseDepth;
            const float32 shareB = weightB * b.InverseDepth / inverseDepth;
            const float32 shareC = weightC * c.InverseDepth / inverseDepth;
            math::Vector3 color{surface.Tint.X, surface.Tint.Y, surface.Tint.Z};
            if (texture.isNull() == false)
            {
                constexpr usize ALPHA_CHANNEL = 3;
                const uint8* texel = FindTexel(texture, (a.Uv * shareA) + (b.Uv * shareB) + (c.Uv * shareC));
                if (surface.IsAlphaMasked == true &&
                    static_cast<float32>(texel[ALPHA_CHANNEL]) < surface.AlphaCutoff * MAXIMUM_CODE)
                {
                    continue;
                }
                color = {color.X * linear.Values[texel[0]],
                         color.Y * linear.Values[texel[1]],
                         color.Z * linear.Values[texel[2]]};
            }
            math::Vector3 normal = (a.Normal * shareA) + (b.Normal * shareB) + (c.Normal * shareC);
            // Hair cards are seen from both sides.
            normal = ToUnit(normal.Z < 0 ? normal * -1.0F : normal);
            inoutCanvas.InverseDepths[index] = inverseDepth;
            inoutCanvas.Light[index] = Shade(color, normal);
        }
    }
}

/// The nearest 8-bit code of a value from zero to one.
uint8 ToCode(float32 value)
{
    return static_cast<uint8>((math::Clamp(value, 0.0F, 1.0F) * MAXIMUM_CODE) + 0.5F);
}

/// Average the samples of each pixel in linear light.
QImage Resolve(const Canvas& canvas, int32 side)
{
    QImage image(side, side, QImage::Format_RGBA8888);
    for (int32 y = 0; y < image.height(); ++y)
    {
        uint8* texel = image.scanLine(y);
        for (int32 x = 0; x < side; ++x)
        {
            math::Vector3 light;
            int32 covered = 0;
            for (int32 sample = 0; sample < SAMPLES * SAMPLES; ++sample)
            {
                const qsizetype row = (static_cast<qsizetype>(y) * SAMPLES) + (sample / SAMPLES);
                const qsizetype index =
                    (row * canvas.Side) + (static_cast<qsizetype>(x) * SAMPLES) + (sample % SAMPLES);
                if (canvas.InverseDepths[index] > 0)
                {
                    light = light + canvas.Light[index];
                    ++covered;
                }
            }
            // Colour is the mean of the covered samples, and their share is the alpha.
            const float32 share = covered == 0 ? 0 : 1 / static_cast<float32>(covered);
            const StaticArray<float32, RGBA_CHANNELS> color{math::EncodeSrgb(math::Clamp(light.X * share, 0.0F, 1.0F)),
                                                            math::EncodeSrgb(math::Clamp(light.Y * share, 0.0F, 1.0F)),
                                                            math::EncodeSrgb(math::Clamp(light.Z * share, 0.0F, 1.0F)),
                                                            static_cast<float32>(covered) / (SAMPLES * SAMPLES)};
            for (const float32 channel : color)
            {
                *texel++ = ToCode(channel);
            }
        }
    }
    return image;
}
} // namespace

QImage DrawHumanPicture(const RenderScene& human, HumanHairRegion region, int32 side)
{
    static const LinearTable LINEAR;
    math::Vector3 left;
    math::Vector3 right;
    if (side <= 0 || TryFindSlotCentre(human, HumanSlot::LeftEye, left) == false ||
        TryFindSlotCentre(human, HumanSlot::RightEye, right) == false)
    {
        return {};
    }
    const float32 eyeDistance = math::Length(left - right);
    if (eyeDistance <= 0)
    {
        return {};
    }
    const RegionView& view = REGION_VIEWS[static_cast<usize>(region)];
    const float32 yaw = math::DegreesToRadians(view.YawDegrees);
    Canvas canvas;
    canvas.Side = side * SAMPLES;
    Camera camera;
    // The person stands on the origin and faces +Z.
    camera.Right = {math::Cos(yaw), 0, -math::Sin(yaw)};
    camera.Up = {0, 1, 0};
    camera.Back = {math::Sin(yaw), 0, math::Cos(yaw)};
    camera.Target = ((left + right) * 0.5F) + math::Vector3{0, view.CentreHeight * eyeDistance, 0};
    camera.CentrePixel = static_cast<float32>(canvas.Side) * 0.5F;
    camera.PixelsPerSlope = camera.CentrePixel * CAMERA_DISTANCE / (view.HalfExtent * eyeDistance);
    const qsizetype samples = static_cast<qsizetype>(canvas.Side) * canvas.Side;
    canvas.Light.resize(samples);
    canvas.InverseDepths.resize(samples); // Zero: nothing drawn.
    for (const PreviewObject& object : human.Objects)
    {
        const PreviewMesh& mesh = human.Meshes[object.Mesh];
        const PreviewSurface& surface = human.Surfaces[object.Surface];
        const QImage texture = surface.Texture < 0 ? QImage() : human.Textures[surface.Texture].Pixels;
        for (qsizetype first = 0; first + static_cast<qsizetype>(CORNERS) <= mesh.Indices.size();
             first += static_cast<qsizetype>(CORNERS))
        {
            StaticArray<ScreenVertex, CORNERS> corners;
            bool isVisible = true;
            for (usize corner = 0; corner < CORNERS; ++corner)
            {
                const qsizetype vertex = mesh.Indices[first + static_cast<qsizetype>(corner)];
                isVisible = isVisible == true && camera.TryProject(mesh.Positions[vertex], corners[corner]) == true;
                corners[corner].Normal = camera.ToCamera(mesh.Normals[vertex]);
                corners[corner].Uv = mesh.Uvs[vertex];
            }
            if (isVisible == true)
            {
                DrawTriangle(corners, surface, texture, LINEAR, canvas);
            }
        }
    }
    return Resolve(canvas, side);
}
} // namespace ludus::editor
