#include "internal/world_foliage_species.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>

#include <QColor>
#include <QImage>
#include <QPainter>
#include <QPolygonF>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;
using foundation::core::StaticArray;

/// Texels per side of a plant texture.
constexpr int32 TEXTURE_PIXELS = 64;
constexpr float32 LEAF_ALPHA_CUTOFF = 0.5F;
constexpr float32 BARK_ROUGHNESS = 0.9F;
constexpr float32 LEAF_ROUGHNESS = 0.75F;
/// Engine-owned random domain of plant leaf placement ('FOLM').
constexpr uint32 FOLIAGE_MESH_RANDOM_DOMAIN = 0x464f4c4dU;
/// Projected diameters in pixels where the coarse meshes take over.
constexpr float32 TREE_LOD_PIXELS = 160;
constexpr float32 SHRUB_LOD_PIXELS = 80;
constexpr float32 GRASS_LOD_PIXELS = 48;

/// Indices of the shared materials.
enum class PlantMaterial : foundation::uint8
{
    Bark,
    Leaves,
    Needles,
    Blades,
    Stone,
};

/// Card and trunk builder. Every card is written once per side, so it shows from both. The two sides share normals
/// that spread from a point inside the plant: a crown then shades as one volume, instead of an upright card turning
/// black under a high sun.
class PlantMesh final
{
public:
    explicit PlantMesh(const QString& id)
    {
        mMesh.Id = id;
    }
    /// Append a tapered open tube along +Y.
    void AppendTrunk(float32 height, float32 bottomRadius, float32 topRadius, uint32 sides)
    {
        const uint32 first = static_cast<uint32>(mMesh.Positions.size());
        for (uint32 side = 0; side <= sides; ++side)
        {
            const float32 u = static_cast<float32>(side) / static_cast<float32>(sides);
            const float32 angle = u * 2 * math::kPiF;
            const math::Vector3 outward{math::Cos(angle), 0, math::Sin(angle)};
            append({outward.X * bottomRadius, 0, outward.Z * bottomRadius}, outward, {u, 1});
            append({outward.X * topRadius, height, outward.Z * topRadius}, outward, {u, 0});
        }
        for (uint32 side = 0; side < sides; ++side)
        {
            const uint32 corner = first + (side * 2);
            appendTriangle(corner, corner + 1, corner + 2);
            appendTriangle(corner + 2, corner + 1, corner + 1 + 2);
        }
    }
    /// Append a two-sided quad. The texture's bottom edge lies along -up. Normals point away from normalOrigin.
    void AppendCard(const math::Vector3& centre,
                    const math::Vector3& right,
                    const math::Vector3& up,
                    const math::Vector3& normalOrigin)
    {
        appendCardSide(centre, right, up, normalOrigin);
        appendCardSide(centre, right * -1.0F, up, normalOrigin);
    }
    /// An asymmetric ring with two caps. The lower cap sinks into the support triangle.
    void AppendStone(float32 radius, uint32 sides)
    {
        constexpr float32 HEIGHT = 0.72F;
        constexpr float32 DEPTH = 0.42F;
        constexpr float32 FLATTEN = 0.76F;
        constexpr float32 OFFSET = 0.18F;
        const float32 peakX = OFFSET * radius;
        const math::Vector3 peak{peakX, HEIGHT * radius, 0};
        append(peak, {0, 1, 0}, {0.5F, 0.5F});
        append({0, -DEPTH * radius, 0}, {0, -1, 0}, {0.5F, 0.5F});
        for (uint32 side = 0; side < sides; ++side)
        {
            const float32 angle = 2 * math::kPiF * static_cast<float32>(side) / static_cast<float32>(sides);
            const math::Vector3 direction{math::Cos(angle), 0, math::Sin(angle)};
            const float32 width = (side % 2 == 0 ? 1.0F : 1.0F - OFFSET) * radius;
            append({direction.X * width, 0, direction.Z * width * FLATTEN},
                   direction,
                   {0.5F + direction.X * 0.5F, 0.5F + direction.Z * 0.5F});
            const uint32 next = (side + 1) % sides + 2;
            appendTriangle(0, next, side + 2);
            appendTriangle(1, side + 2, next);
        }
    }
    [[nodiscard]] PreviewMesh Take()
    {
        return foundation::Move(mMesh);
    }

private:
    void append(const math::Vector3& position, const math::Vector3& normal, const math::Vector2& uv)
    {
        mMesh.Positions.append(position);
        mMesh.Normals.append(normal);
        mMesh.Uvs.append(uv);
    }
    void appendTriangle(uint32 a, uint32 b, uint32 c)
    {
        mMesh.Indices.append(a);
        mMesh.Indices.append(b);
        mMesh.Indices.append(c);
    }
    void appendCardCorner(const math::Vector3& position, const math::Vector3& normalOrigin, const math::Vector2& uv)
    {
        math::Vector3 normal{0, 1, 0};
        static_cast<void>(math::TryNormalize(position - normalOrigin, normal));
        append(position, normal, uv);
    }
    void appendCardSide(const math::Vector3& centre,
                        const math::Vector3& right,
                        const math::Vector3& up,
                        const math::Vector3& normalOrigin)
    {
        const uint32 first = static_cast<uint32>(mMesh.Positions.size());
        appendCardCorner(centre - right - up, normalOrigin, {0, 1});
        appendCardCorner(centre + right - up, normalOrigin, {1, 1});
        appendCardCorner(centre + right + up, normalOrigin, {1, 0});
        appendCardCorner(centre - right + up, normalOrigin, {0, 0});
        appendTriangle(first, first + 1, first + 2);
        appendTriangle(first, first + 2, first + 1 + 2);
    }
    PreviewMesh mMesh;
};

/// Deterministic numbers in [0, 1) for one plant.
class PlantRandom final
{
public:
    explicit PlantRandom(uint64 speciesKey)
    {
        static_cast<void>(math::TryMakeRandomKey(speciesKey, FOLIAGE_MESH_RANDOM_DOMAIN, mKey));
    }
    [[nodiscard]] float32 Draw(uint32 event, foundation::uint16 dimension) const
    {
        math::RandomAddress address;
        address.Event = event;
        address.Dimension = dimension;
        return math::SampleFloat01(mKey, address);
    }

private:
    math::RandomKey mKey;
};

struct CrownShape final
{
    uint32 CardCount = 0;
    float32 BottomMetres = 0;
    float32 TopMetres = 0;
    float32 RadiusMetres = 0;
    float32 CardHalfMetres = 0;
    /// Whether the crown narrows to a point, as a conifer's, rather than bulging as an ellipsoid.
    bool IsConical = false;
};

/// Cards spread through a crown on the golden angle, tilted outward.
[[nodiscard]] PreviewMesh MakeCrown(const QString& id, uint64 speciesKey, const CrownShape& shape)
{
    /// Golden angle in radians: consecutive cards never line up.
    constexpr float32 GOLDEN_ANGLE = 2.3999632F;
    constexpr float32 MINIMUM_REACH = 0.35F;
    constexpr float32 LEAN = 0.6F;
    constexpr float32 CONE_TIP = 0.1F;
    PlantMesh plant(id);
    const PlantRandom random(speciesKey);
    for (uint32 card = 0; card < shape.CardCount; ++card)
    {
        const float32 along = (static_cast<float32>(card) + 0.5F) / static_cast<float32>(shape.CardCount);
        const float32 centred = (2 * along) - 1;
        const float32 profile = shape.IsConical == true ? math::Max(1 - along, CONE_TIP)
                                                        : math::Sqrt(math::Max(1 - (centred * centred), 0.0F));
        const float32 reach = math::Lerp(MINIMUM_REACH, 1.0F, random.Draw(card, 0)) * profile * shape.RadiusMetres;
        const float32 angle = static_cast<float32>(card) * GOLDEN_ANGLE;
        const math::Vector3 outward{math::Cos(angle), 0, math::Sin(angle)};
        const math::Vector3 right =
            math::Vector3{-outward.Z, 0, outward.X} *
            (shape.CardHalfMetres * (shape.IsConical == true ? math::Max(profile, MINIMUM_REACH) : 1.0F));
        math::Vector3 up{0, 1, 0};
        static_cast<void>(math::TryNormalize(math::Vector3{outward.X * LEAN, 1, outward.Z * LEAN}, up));
        const math::Vector3 centre{outward.X * reach,
                                   math::Lerp(shape.BottomMetres, shape.TopMetres, along),
                                   outward.Z * reach};
        plant.AppendCard(centre, right, up * shape.CardHalfMetres, {0, shape.BottomMetres, 0});
    }
    return plant.Take();
}

/// Upright cards crossing at the root.
[[nodiscard]] PreviewMesh MakeCrossedCards(const QString& id, uint32 cardCount, float32 halfWidth, float32 height)
{
    /// Far enough below the root for the blades to take the light of the ground they stand on.
    constexpr float32 NORMAL_ORIGIN_METRES = -1;
    PlantMesh plant(id);
    for (uint32 card = 0; card < cardCount; ++card)
    {
        const float32 angle = static_cast<float32>(card) * math::kPiF / static_cast<float32>(cardCount);
        plant.AppendCard({0, height * 0.5F, 0},
                         {math::Cos(angle) * halfWidth, 0, math::Sin(angle) * halfWidth},
                         {0, height * 0.5F, 0},
                         {0, NORMAL_ORIGIN_METRES, 0});
    }
    return plant.Take();
}

[[nodiscard]] QImage MakeTransparentImage(const QColor& color)
{
    // The covered colour also fills the transparent texels, so filtering at a leaf's edge adds no dark fringe.
    QImage image(TEXTURE_PIXELS, TEXTURE_PIXELS, QImage::Format_RGBA8888);
    QColor transparent = color;
    transparent.setAlpha(0);
    image.fill(transparent);
    return image;
}

[[nodiscard]] QImage MakeBark()
{
    constexpr int32 STRIPE_PIXELS = 5;
    constexpr QRgb LIGHT = qRgb(112, 84, 60);
    constexpr QRgb DARK = qRgb(82, 60, 43);
    QImage image(TEXTURE_PIXELS, TEXTURE_PIXELS, QImage::Format_RGBA8888);
    for (int32 y = 0; y < TEXTURE_PIXELS; ++y)
    {
        for (int32 x = 0; x < TEXTURE_PIXELS; ++x)
        {
            image.setPixel(x, y, ((x + (y / STRIPE_PIXELS)) / STRIPE_PIXELS) % 2 == 0 ? LIGHT : DARK);
        }
    }
    return image;
}

/// Blobs of leaves over most of the card.
[[nodiscard]] QImage MakeLeaves()
{
    constexpr uint32 LEAF_COUNT = 44;
    constexpr float64 LEAF_WIDTH = 13;
    constexpr float64 LEAF_HEIGHT = 8;
    constexpr float64 SPREAD = 0.42;
    constexpr QRgb DARK_LEAF = qRgb(62, 104, 40);
    constexpr QRgb MIDDLE_LEAF = qRgb(78, 122, 48);
    constexpr QRgb LIGHT_LEAF = qRgb(94, 138, 58);
    constexpr usize SHADE_COUNT = 3;
    const StaticArray<QColor, SHADE_COUNT> shades{{QColor(DARK_LEAF), QColor(MIDDLE_LEAF), QColor(LIGHT_LEAF)}};
    QImage image = MakeTransparentImage(shades[1]);
    QPainter painter(&image);
    painter.setPen(Qt::NoPen);
    const PlantRandom random(foliage_species::BROADLEAF);
    for (uint32 leaf = 0; leaf < LEAF_COUNT; ++leaf)
    {
        const float64 angle = static_cast<float64>(random.Draw(leaf, 1)) * 2 * math::kPi;
        const float64 distance = math::Sqrt(static_cast<float64>(random.Draw(leaf, 2))) * SPREAD * TEXTURE_PIXELS;
        painter.setBrush(shades[leaf % SHADE_COUNT]);
        painter.save();
        painter.translate((TEXTURE_PIXELS * 0.5) + (math::Cos(angle) * distance),
                          (TEXTURE_PIXELS * 0.5) + (math::Sin(angle) * distance));
        painter.rotate(static_cast<float64>(leaf) * LEAF_COUNT);
        painter.drawEllipse(QPointF(0, 0), LEAF_WIDTH * 0.5, LEAF_HEIGHT * 0.5);
        painter.restore();
    }
    return image;
}

/// A branch with needles on both sides.
[[nodiscard]] QImage MakeNeedles()
{
    constexpr int32 NEEDLE_COUNT = 13;
    constexpr float64 NEEDLE_WIDTH = 4;
    constexpr float64 NEEDLE_DROP = 12;
    constexpr float64 TIP_SHARE = 0.25;
    constexpr QRgb NEEDLE = qRgb(38, 74, 46);
    const QColor color(NEEDLE);
    QImage image = MakeTransparentImage(color);
    QPainter painter(&image);
    painter.setPen(QPen(color, NEEDLE_WIDTH, Qt::SolidLine, Qt::RoundCap));
    constexpr float64 CENTRE = TEXTURE_PIXELS * 0.5;
    painter.drawLine(QPointF(CENTRE, 2), QPointF(CENTRE, TEXTURE_PIXELS));
    for (int32 needle = 0; needle < NEEDLE_COUNT; ++needle)
    {
        const float64 along = static_cast<float64>(needle) / NEEDLE_COUNT;
        const float64 reach = CENTRE * (TIP_SHARE + ((1 - TIP_SHARE) * along));
        const float64 y = along * TEXTURE_PIXELS;
        painter.drawLine(QPointF(CENTRE, y), QPointF(CENTRE - reach, y + NEEDLE_DROP));
        painter.drawLine(QPointF(CENTRE, y), QPointF(CENTRE + reach, y + NEEDLE_DROP));
    }
    return image;
}

/// Tapered blades rising from the bottom edge.
[[nodiscard]] QImage MakeBlades()
{
    constexpr int32 BLADE_COUNT = 9;
    constexpr float64 BLADE_HALF_WIDTH = 3;
    constexpr float64 BEND = 9;
    constexpr float64 SHORTEST = 0.55;
    constexpr QRgb BLADE = qRgb(98, 132, 54);
    const QColor color(BLADE);
    QImage image = MakeTransparentImage(color);
    QPainter painter(&image);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    const PlantRandom random(foliage_species::GRASS);
    for (int32 blade = 0; blade < BLADE_COUNT; ++blade)
    {
        const uint32 event = static_cast<uint32>(blade);
        const float64 x = (static_cast<float64>(blade) + 0.5) * TEXTURE_PIXELS / BLADE_COUNT;
        const float64 height =
            math::Lerp(SHORTEST, 1.0, static_cast<float64>(random.Draw(event, 1))) * (TEXTURE_PIXELS - 2);
        const float64 tip = x + ((static_cast<float64>(random.Draw(event, 2)) * 2) - 1) * BEND;
        painter.drawPolygon(QPolygonF({QPointF(x - BLADE_HALF_WIDTH, TEXTURE_PIXELS),
                                       QPointF(tip, TEXTURE_PIXELS - height),
                                       QPointF(x + BLADE_HALF_WIDTH, TEXTURE_PIXELS)}));
    }
    return image;
}

[[nodiscard]] WorldFoliagePart MakeTrunk(uint64 speciesKey, const QString& id, float32 height, float32 radius)
{
    constexpr uint32 SIDES = 7;
    constexpr uint32 LOD_SIDES = 3;
    constexpr float32 TAPER = 0.45F;
    PlantMesh fine(id);
    fine.AppendTrunk(height, radius, radius * TAPER, SIDES);
    PlantMesh coarse(id + QStringLiteral("-lod"));
    coarse.AppendTrunk(height, radius, radius * TAPER, LOD_SIDES);
    // Collidable trunks remain anchored under all wind speeds and gusts.
    const graphics::renderer::FoliageWindProfile trunkWind
    {
        .IsAnchored = true,
        .ReferenceHeightMetres = height,
    };
    return
    {
        .SpeciesKey = speciesKey,
        .Material = static_cast<int32>(PlantMaterial::Bark),
        .Mesh = fine.Take(),
        .LodMesh = coarse.Take(),
        .LodPixels = TREE_LOD_PIXELS,
        .Wind = trunkWind,
    };
}

[[nodiscard]] WorldFoliageAssets MakeAssets()
{
    WorldFoliageAssets assets;
    assets.Materials = {{QStringLiteral("foliage-bark"), MakeBark(), false, 0, BARK_ROUGHNESS},
                        {QStringLiteral("foliage-leaves"), MakeLeaves(), true, LEAF_ALPHA_CUTOFF, LEAF_ROUGHNESS},
                        {QStringLiteral("foliage-needles"), MakeNeedles(), true, LEAF_ALPHA_CUTOFF, LEAF_ROUGHNESS},
                        {QStringLiteral("foliage-blades"), MakeBlades(), true, LEAF_ALPHA_CUTOFF, LEAF_ROUGHNESS}};
    const auto appendCrown = [&](uint64 key,
                                 PlantMaterial material,
                                 const QString& id,
                                 const CrownShape& fine,
                                 const CrownShape& coarse,
                                 float32 lodPixels,
                                 const graphics::renderer::FoliageWindProfile& wind) {
        assets.Parts.append(
        {
            .SpeciesKey = key,
            .Material = static_cast<int32>(material),
            .Mesh = MakeCrown(id, key, fine),
            .LodMesh = MakeCrown(id + QStringLiteral("-lod"), key, coarse),
            .LodPixels = lodPixels,
            .Wind = wind,
        });
    };
    constexpr float32 BROADLEAF_TRUNK_METRES = 2.6F;
    constexpr float32 BROADLEAF_TRUNK_RADIUS_METRES = 0.16F;
    constexpr CrownShape BROADLEAF_CROWN{36, 1.8F, 4.6F, 1.35F, 0.65F, false};
    constexpr CrownShape BROADLEAF_COARSE{10, 2.0F, 4.4F, 0.9F, 1.1F, false};
    constexpr graphics::renderer::FoliageWindProfile BROADLEAF_CROWN_WIND
    {
        .ReferenceHeightMetres = 5.25F,
        .MainBendMetresPerMetrePerSecond = 0.025F,
        .MaximumMainBendMetres = 0.35F,
        .DetailBendAmplitudeMetres = 0.04F,
        .DetailBendFrequencyHz = 1.4F,
        .MaximumDetailBendMetres = 0.08F,
        .DetailFadeStartMetres = 16.0F,
        .DetailFadeEndMetres = 48.0F,
    };
    assets.Parts.append(MakeTrunk(foliage_species::BROADLEAF,
                                  QStringLiteral("foliage-broadleaf-trunk"),
                                  BROADLEAF_TRUNK_METRES,
                                  BROADLEAF_TRUNK_RADIUS_METRES));
    appendCrown(foliage_species::BROADLEAF,
                PlantMaterial::Leaves,
                QStringLiteral("foliage-broadleaf-crown"),
                BROADLEAF_CROWN,
                BROADLEAF_COARSE,
                TREE_LOD_PIXELS,
                BROADLEAF_CROWN_WIND);
    constexpr float32 CONIFER_TRUNK_METRES = 5.2F;
    constexpr float32 CONIFER_TRUNK_RADIUS_METRES = 0.14F;
    constexpr CrownShape CONIFER_CROWN{40, 0.9F, 5.5F, 1.15F, 0.6F, true};
    constexpr CrownShape CONIFER_COARSE{12, 1.2F, 5.3F, 0.8F, 1.0F, true};
    constexpr graphics::renderer::FoliageWindProfile CONIFER_CROWN_WIND
    {
        .ReferenceHeightMetres = 6.1F,
        .MainBendMetresPerMetrePerSecond = 0.02F,
        .MaximumMainBendMetres = 0.28F,
        .DetailBendAmplitudeMetres = 0.03F,
        .DetailBendFrequencyHz = 1.2F,
        .MaximumDetailBendMetres = 0.06F,
        .DetailFadeStartMetres = 16.0F,
        .DetailFadeEndMetres = 48.0F,
    };
    assets.Parts.append(MakeTrunk(foliage_species::CONIFER,
                                  QStringLiteral("foliage-conifer-trunk"),
                                  CONIFER_TRUNK_METRES,
                                  CONIFER_TRUNK_RADIUS_METRES));
    appendCrown(foliage_species::CONIFER,
                PlantMaterial::Needles,
                QStringLiteral("foliage-conifer-crown"),
                CONIFER_CROWN,
                CONIFER_COARSE,
                TREE_LOD_PIXELS,
                CONIFER_CROWN_WIND);
    constexpr CrownShape SHRUB_CROWN{14, 0.25F, 0.85F, 0.45F, 0.35F, false};
    constexpr CrownShape SHRUB_COARSE{5, 0.3F, 0.75F, 0.3F, 0.5F, false};
    constexpr graphics::renderer::FoliageWindProfile SHRUB_WIND
    {
        .ReferenceHeightMetres = 1.2F,
        .MainBendMetresPerMetrePerSecond = 0.018F,
        .MaximumMainBendMetres = 0.16F,
        .DetailBendAmplitudeMetres = 0.025F,
        .DetailBendFrequencyHz = 1.8F,
        .MaximumDetailBendMetres = 0.05F,
        .DetailFadeStartMetres = 10.0F,
        .DetailFadeEndMetres = 32.0F,
    };
    appendCrown(foliage_species::SHRUB,
                PlantMaterial::Leaves,
                QStringLiteral("foliage-shrub"),
                SHRUB_CROWN,
                SHRUB_COARSE,
                SHRUB_LOD_PIXELS,
                SHRUB_WIND);
    constexpr float32 GRASS_HALF_WIDTH_METRES = 0.28F;
    constexpr float32 GRASS_HEIGHT_METRES = 0.42F;
    constexpr uint32 GRASS_CARDS = 3;
    constexpr graphics::renderer::FoliageWindProfile GRASS_WIND
    {
        .ReferenceHeightMetres = GRASS_HEIGHT_METRES,
        .MainBendMetresPerMetrePerSecond = 0.022F,
        .MaximumMainBendMetres = 0.14F,
        .DetailBendAmplitudeMetres = 0.02F,
        .DetailBendFrequencyHz = 2.4F,
        .MaximumDetailBendMetres = 0.04F,
        .DetailFadeStartMetres = 8.0F,
        .DetailFadeEndMetres = 24.0F,
    };
    assets.Parts.append(
    {
        .SpeciesKey = foliage_species::GRASS,
        .Material = static_cast<int32>(PlantMaterial::Blades),
        .Mesh = MakeCrossedCards(QStringLiteral("foliage-grass"),
                                 GRASS_CARDS,
                                 GRASS_HALF_WIDTH_METRES,
                                 GRASS_HEIGHT_METRES),
        .LodMesh =
            MakeCrossedCards(QStringLiteral("foliage-grass-lod"), 1, GRASS_HALF_WIDTH_METRES, GRASS_HEIGHT_METRES),
        .LodPixels = GRASS_LOD_PIXELS,
        .Wind = GRASS_WIND,
    });
    constexpr int32 STONE_GREY = 132;
    constexpr float32 STONE_ROUGHNESS = 0.88F;
    QImage stone(1, 1, QImage::Format_RGBA8888);
    stone.fill(QColor(STONE_GREY, STONE_GREY, STONE_GREY));
    assets.Materials.append({QStringLiteral("foliage-stone"), stone, false, 0, STONE_ROUGHNESS});
    const auto appendStone = [&](uint64 key, const QString& id, float32 radius) {
        constexpr uint32 SIDES = 9;
        constexpr uint32 COARSE_SIDES = 4;
        PlantMesh fine(id);
        PlantMesh coarse(id + QStringLiteral("-lod"));
        fine.AppendStone(radius, SIDES);
        coarse.AppendStone(radius, COARSE_SIDES);
        const graphics::renderer::FoliageWindProfile stoneWind
        {
            .IsAnchored = true,
            .ReferenceHeightMetres = radius,
        };
        assets.Parts.append(
        {
            .SpeciesKey = key,
            .Material = static_cast<int32>(PlantMaterial::Stone),
            .Mesh = fine.Take(),
            .LodMesh = coarse.Take(),
            .LodPixels = SHRUB_LOD_PIXELS,
            .Wind = stoneWind,
        });
    };
    constexpr float32 ROCK_RADIUS_METRES = 0.65F;
    constexpr float32 SCREE_RADIUS_METRES = 0.16F;
    appendStone(foliage_species::ROCK, QStringLiteral("foliage-rock"), ROCK_RADIUS_METRES);
    appendStone(foliage_species::SCREE, QStringLiteral("foliage-scree"), SCREE_RADIUS_METRES);
    return assets;
}
} // namespace

const QList<WorldFoliageSpecies>& GetWorldFoliageSpecies()
{
    constexpr uint32 TREE_CLASS = 0;
    constexpr uint32 SHRUB_CLASS = 1;
    constexpr uint32 GRASS_CLASS = 2;
    static const QList<WorldFoliageSpecies> SPECIES{
        {
            .Key = foliage_species::BROADLEAF,
            .Name = QStringLiteral("Broadleaf tree"),
            .Stratum = 0,
            .ExclusionClass = TREE_CLASS,
            .ExclusionRadiusMetres = 1.1F,
            .BoundsRadiusMetres = 5.6F,
            .MinimumScale = 0.8F,
            .MaximumScale = 1.25F,
            .CellMetres = 4,
            .SlotsPerCell = 4,
            .DefaultDensity = 0.12F,
            .DefaultMaximumRise = 0.7F,
        },
        {
            .Key = foliage_species::CONIFER,
            .Name = QStringLiteral("Conifer"),
            .Stratum = 0,
            .ExclusionClass = TREE_CLASS,
            .ExclusionRadiusMetres = 0.9F,
            .BoundsRadiusMetres = 6.4F,
            .MinimumScale = 0.75F,
            .MaximumScale = 1.35F,
            .CellMetres = 4,
            .SlotsPerCell = 4,
            .DefaultDensity = 0.15F,
            .DefaultMaximumRise = 1,
        },
        {
            .Key = foliage_species::SHRUB,
            .Name = QStringLiteral("Shrub"),
            .Stratum = 1,
            .ExclusionClass = SHRUB_CLASS,
            .ExclusionRadiusMetres = 0.35F,
            .BoundsRadiusMetres = 1.5F,
            .MinimumScale = 0.7F,
            .MaximumScale = 1.3F,
            .CellMetres = 2,
            .SlotsPerCell = 4,
            .DefaultDensity = 0.4F,
            .DefaultMaximumRise = 1,
        },
        {
            .Key = foliage_species::GRASS,
            .Name = QStringLiteral("Grass"),
            .Stratum = 2,
            .ExclusionClass = GRASS_CLASS,
            .ExclusionRadiusMetres = 0.08F,
            .BoundsRadiusMetres = 0.55F,
            .MinimumScale = 0.7F,
            .MaximumScale = 1.4F,
            .IsAlignedToTerrain = true,
            .IsCosmetic = true,
            .CellMetres = 1,
            .SlotsPerCell = 16,
            .DefaultDensity = 6,
            .DefaultMaximumRise = 0.8F,
        },
        {
            .Key = foliage_species::ROCK,
            .Name = QStringLiteral("Outcrop rock"),
            .ExclusionClass = TREE_CLASS,
            .ExclusionRadiusMetres = 0.65F,
            .BoundsRadiusMetres = 0.7F,
            .MinimumScale = 0.7F,
            .MaximumScale = 1.4F,
            .IsAlignedToTerrain = true,
            .CellMetres = 2,
            .SlotsPerCell = 2,
            .DefaultDensity = 0.18F,
            .DefaultMaximumRise = 4,
        },
        {
            .Key = foliage_species::SCREE,
            .Name = QStringLiteral("Scree"),
            .Stratum = 2,
            .ExclusionClass = TREE_CLASS,
            .ExclusionRadiusMetres = 0.16F,
            .BoundsRadiusMetres = 0.2F,
            .MinimumScale = 0.5F,
            .MaximumScale = 1.4F,
            .IsAlignedToTerrain = true,
            .IsCosmetic = true,
            .CellMetres = 1,
            .SlotsPerCell = 4,
            .DefaultDensity = 2,
            .DefaultMaximumRise = 2,
        },
    };
    return SPECIES;
}

const WorldFoliageSpecies* FindWorldFoliageSpeciesOrNull(uint64 key)
{
    for (const WorldFoliageSpecies& species : GetWorldFoliageSpecies())
    {
        if (species.Key == key)
        {
            return &species;
        }
    }
    return nullptr;
}

const WorldFoliageAssets& GetWorldFoliageAssets()
{
    static const WorldFoliageAssets ASSETS = MakeAssets();
    return ASSETS;
}
} // namespace ludus::editor
