#include "internal/viewport_object_interaction.h"
#include "design_tokens.h"
#include "internal/builtin_world.h"
#include "internal/render_preview.h"
#include "internal/terrain_surface_sampler.h"
#include "internal/viewport_gizmo_readout.h"
#include "internal/viewport_overlay_layer.h"
#include "internal/world_absorbing_medium.h"
#include "internal/world_document.h"
#include "internal/world_probe_volume.h"
#include "internal/world_terrain.h"
#include "internal/world_virtual_detector.h"
#include <ludus/gameplay/traversal/walking_controller.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/profiling/profiling.hpp>
#include <ludus/gameplay/camera/camera.hpp>
#include <ludus/graphics/renderer/renderer.hpp>

#include <QColor>
#include <QJsonArray>
#include <QString>

namespace ludus::editor
{
using namespace foundation;
namespace math = foundation::math;
namespace rr = graphics::renderer;
namespace
{
constexpr float64 LIGHT_PICK_HALF_PIXELS = 8;
constexpr int32 AXIS_COUNT = ViewportObjectInteraction::AXIS_COUNT;
constexpr usize TRIANGLE_VERTICES = ViewportObjectOverlay::TRIANGLE_VERTICES;
/// Corners of a mesh's bounding box, as the combinations of its three axis bits.
constexpr usize X_CORNER_BIT = 1;
constexpr usize Y_CORNER_BIT = X_CORNER_BIT << 1U;
constexpr usize Z_CORNER_BIT = Y_CORNER_BIT << 1U;
constexpr usize BOX_CORNERS = Z_CORNER_BIT << 1U;
constexpr float64 MINIMUM_PROBE_FACE_MOTION_PIXELS = 2;
constexpr float64 PROBE_FACE_HALF_PIXELS = 5;
constexpr int32 PROBE_EXTENT_DECIMALS = 2;
/// Smallest distance between the probe grid's far face and its box's that draws the grid's own outline.
constexpr float32 PROBE_OUTLINE_GAP_METRES = 0.01F;
/// Face drags author whole centimetres, as their readout shows.
constexpr float64 PROBE_SIZE_SNAP_METRES = 0.01;
constexpr math::Affine3 WORLD_AXES{};
constexpr usize MAX_OUTLINE_LINES = ViewportObjectOverlay::MAX_OUTLINE_LINES;
/// A luminaire's outline: the panel square, its two diagonals and the emission direction.
constexpr usize LUMINAIRE_OUTLINE_CORNERS = 4;
constexpr usize LUMINAIRE_OUTLINE_LINES = LUMINAIRE_OUTLINE_CORNERS + 3;
constexpr float32 PROJECTION_EPSILON = 0.000001F;
/// Segments of the terrain brush ring.
constexpr int32 MINIMUM_BRUSH_SEGMENTS = 32;
constexpr int32 MAXIMUM_BRUSH_SEGMENTS = AXIS_COUNT * ViewportObjectOverlay::RING_SEGMENTS;
static_assert(static_cast<usize>(MAXIMUM_BRUSH_SEGMENTS) <= ViewportObjectOverlay::MAX_HANDLE_STROKES);
constexpr float64 HANDLE_PIXELS = 80;
constexpr float64 HANDLE_HIT_PIXELS = 9;
constexpr float64 MINIMUM_AXIS_PIXELS = 8;
/// A subpixel ring segment cannot reliably distinguish the direction of a drag.
constexpr float64 MINIMUM_ROTATE_SEGMENT_PIXELS = 1;
/// Arrowhead length and half width of a move handle, in logical pixels.
constexpr float64 ARROW_LENGTH_PIXELS = 15;
constexpr float64 ARROW_HALF_WIDTH_PIXELS = 6;
/// Half side of a scale handle's cube and of the pivot marker, in logical pixels.
constexpr float64 CUBE_HALF_PIXELS = 5.5;
constexpr float64 PIVOT_HALF_PIXELS = 3.5;
/// Plane handle: a parallelogram this far from the pivot along both screen axes, in logical pixels.
constexpr float64 PLANE_INNER_PIXELS = 22;
constexpr float64 PLANE_OUTER_PIXELS = 38;
/// Dark casing around a plane or centre handle, so it reads over a bright object.
constexpr float64 CASING_GROWTH_PIXELS = 1.5;
/// Slack added around a plane handle when testing the pointer against it.
constexpr float64 PLANE_HIT_MARGIN_PIXELS = 3;
/// Smallest sine of the angle between a plane's two screen axes, and smallest cosine between the plane's normal and
/// the view direction, for which its handle is shown; below either the plane is seen too nearly edge-on to drag in.
constexpr float64 MINIMUM_PLANE_SINE = 0.3;
constexpr float32 MINIMUM_PLANE_FACING = 0.25F;
/// Share, in percent, of the viewport colour mixed into a plane handle at rest, so the axes stay the louder cue.
constexpr int32 PLANE_REST_PERCENT = 20;
/// Half side of the scale tool's centre cube, and half side of the square around the pivot that hits it.
constexpr float64 CENTRE_HALF_PIXELS = 7.5;
constexpr float64 CENTRE_HIT_HALF_PIXELS = 10;
/// A pointer this close to an axis shaft grabs the axis even where a plane handle also lies under it.
constexpr float64 SHAFT_PRIORITY_PIXELS = 4;
/// Unit vector, up and to the right on the screen, along which dragging the centre handle grows the scale.
constexpr float64 UNIFORM_DRAG_COMPONENT = 0.70710678118654752;
constexpr float64 MINIMUM_BASIS_SINE_SQUARED = 0.000000001;
constexpr float64 MOVE_SNAP_METRES = 0.1;
constexpr float64 ROTATE_SNAP_DEGREES = 15;
constexpr float64 SCALE_SNAP = 0.1;
/// Lowest fraction of the original scale previewed by one drag; WorldDocument owns absolute admission limits.
constexpr float64 MINIMUM_SCALE_FACTOR = 0.01;
constexpr float64 DEGREES_PER_TURN = math::RadiansToDegrees(math::kTau);
constexpr float64 PIXELS_PER_DEGREE = HANDLE_PIXELS * math::DegreesToRadians(1.0);
constexpr float64 HANDLE_WIDTH = 3;
/// Width of the handle under the pointer or being dragged.
constexpr float64 EMPHASIZED_HANDLE_WIDTH = 4.5;
/// Share, in percent, of white mixed into the emphasized handle's axis colour.
constexpr int32 EMPHASIS_PERCENT = 45;
/// Share, in percent, of the viewport colour mixed into a handle that recedes: the other axes while one
/// is dragged, and the half of a rotation ring behind the pivot.
constexpr int32 RECEDE_AXES_PERCENT = 65;
constexpr int32 RECEDE_BACK_PERCENT = 45;
constexpr int32 PERCENT_DENOMINATOR = 100;
constexpr float64 LABEL_OFFSET = 12;
constexpr float64 GLYPH_WIDTH_PIXELS = 6;
constexpr float64 GLYPH_HEIGHT_PIXELS = 8;
constexpr usize MAX_HANDLE_STROKES = ViewportObjectOverlay::MAX_HANDLE_STROKES;
constexpr float64 MAXIMUM_GESTURE_PIXELS = 10000000;
/// Mesh-bounds growth per unit of its largest extent, so a hit on a box face survives slab rounding.
constexpr float32 PICK_BOUNDS_PADDING = 0.0001F;
/// Ray parameter bound before any hit; finite because FoundationMath intervals reject NaN bounds.
constexpr float64 UNBOUNDED_PICK_DISTANCE = 1.0e300;
constexpr float32 COLOR_CHANNEL_MAXIMUM = 255;

/// Axis colours from the design tokens ("always with the letter X/Y/Z", hence the glyph at each tip).
constexpr StaticArray<QRgb, AXIS_COUNT> AXIS_COLORS{design::GetThemeArgb(design::ThemeColour::AxisX, true),
                                                    design::GetThemeArgb(design::ThemeColour::AxisY, true),
                                                    design::GetThemeArgb(design::ThemeColour::AxisZ, true)};
/// Colour that receding handles fade towards, so they never turn translucent over the frame.
constexpr QRgb RECEDE_COLOR = design::GetThemeArgb(design::ThemeColour::SurfaceViewport, true);
constexpr QRgb EMPHASIS_COLOR = design::GetThemeArgb(design::ThemeColour::TextHud, true);
constexpr QRgb PIVOT_COLOR = design::GetThemeArgb(design::ThemeColour::TextHud, true);
/// The centre handle rests in the text-over-viewport colour and takes the accent colour under the pointer.
constexpr QRgb CENTRE_COLOR = design::GetThemeArgb(design::ThemeColour::TextHud, true);
constexpr QRgb CENTRE_EMPHASIS_COLOR = design::GetThemeArgb(design::ThemeColour::AccentPrimary, true);
/// The two axes a plane handle spans, indexed by the axis normal to the plane.
struct PlaneAxes final
{
    int32 First = 0;
    int32 Second = 1;
};
constexpr StaticArray<PlaneAxes, AXIS_COUNT> PLANE_AXES{{{1, 2}, {0, 2}, {0, 1}}};
constexpr int32 MixChannel(int32 from, int32 to, int32 percent) noexcept
{
    return from + (to - from) * percent / PERCENT_DENOMINATOR;
}
/// The opaque colour percent of the way from one colour to another.
constexpr QRgb MixColour(QRgb from, QRgb to, int32 percent) noexcept
{
    return qRgb(MixChannel(qRed(from), qRed(to), percent),
                MixChannel(qGreen(from), qGreen(to), percent),
                MixChannel(qBlue(from), qBlue(to), percent));
}
/// The centre of one face of an axis-aligned box: the three maximum faces in axis order, then the minimum faces.
math::Vector3 ComputeProbeFaceWorld(const math::Aabb3& boxWorld, int32 face) noexcept
{
    const math::Vector3 centerWorld = (boxWorld.Min + boxWorld.Max) * 0.5F;
    const int32 axis = face % AXIS_COUNT;
    const float32 halfExtent = math::Dot(boxWorld.Max - boxWorld.Min, WORLD_AXES.Columns[axis]) * 0.5F;
    return centerWorld + WORLD_AXES.Columns[axis] * (face >= AXIS_COUNT ? -halfExtent : halfExtent);
}

/// Whether the probe grid's far faces differ from its box's by more than the drawing tolerance.
bool IsProbeGridApartFromBox(const rr::GiProbeGrid& grid, const math::Aabb3& boxWorld) noexcept
{
    const math::Vector3 gapWorld = boxWorld.Max - ComputeWorldGiProbeBounds(grid).Max;
    return math::Abs(gapWorld.X) > PROBE_OUTLINE_GAP_METRES || math::Abs(gapWorld.Y) > PROBE_OUTLINE_GAP_METRES ||
           math::Abs(gapWorld.Z) > PROBE_OUTLINE_GAP_METRES;
}

float64 ComputeSnap(float64 value, float64 interval) noexcept
{
    const float64 scaled = value / interval;
    return static_cast<float64>(static_cast<int64>(scaled + (scaled < 0 ? -0.5 : 0.5))) * interval;
}
float64 ComputeUniformScaleFactor(QPointF deltaPixel, bool shouldSnap) noexcept
{
    const float64 distancePixel = (deltaPixel.x() - deltaPixel.y()) * UNIFORM_DRAG_COMPONENT;
    const float64 factor = 1 + distancePixel / HANDLE_PIXELS;
    return shouldSnap == true ? ComputeSnap(factor, SCALE_SNAP) : factor;
}

bool IsWithinUniformHandle(QPointF positionPixel, QPointF centerPixel) noexcept
{
    return math::Abs(positionPixel.x() - centerPixel.x()) <= CENTRE_HIT_HALF_PIXELS &&
           math::Abs(positionPixel.y() - centerPixel.y()) <= CENTRE_HIT_HALF_PIXELS;
}

/// Where ray meets the plane through originWorld with normal normalWorld, in front of the ray's origin.
bool TryIntersectPlane(const math::Ray3& ray,
                       math::Vector3 originWorld,
                       math::Vector3 normalWorld,
                       math::Vector3& outHitWorld)
{
    math::Vector3 unitDirection;
    if (math::TryNormalize(ray.Direction, unitDirection) != math::MathStatus::Success)
    {
        return false;
    }
    const float32 alignment = math::Dot(normalWorld, unitDirection);
    if (math::Abs(alignment) < PROJECTION_EPSILON)
    {
        return false;
    }
    const float32 distance = math::Dot(normalWorld, originWorld - ray.Origin) / alignment;
    if (math::IsFinite(distance) == false || distance < 0)
    {
        return false;
    }
    outHitWorld = ray.Origin + unitDirection * distance;
    return true;
}
/// Whether point lies inside the convex quad, whichever way round its corners run.
bool IsInsideQuad(QPointF point, const ViewportHandleFill::Corners& cornersPixel)
{
    bool hasPositive = false;
    bool hasNegative = false;
    for (usize corner = 0; corner < cornersPixel.GetSize(); ++corner)
    {
        const QPointF edge = cornersPixel[(corner + 1) % cornersPixel.GetSize()] - cornersPixel[corner];
        const QPointF toPoint = point - cornersPixel[corner];
        const float64 cross = edge.x() * toPoint.y() - edge.y() * toPoint.x();
        hasPositive = hasPositive == true || cross > 0;
        hasNegative = hasNegative == true || cross < 0;
    }
    return hasPositive == false || hasNegative == false;
}
/// The quad with every corner moved growthPixels further from its centre.
ViewportHandleFill::Corners GrowQuad(const ViewportHandleFill::Corners& cornersPixel, float64 growthPixels)
{
    QPointF centrePixel;
    for (const QPointF& cornerPixel : cornersPixel)
    {
        centrePixel += cornerPixel;
    }
    centrePixel /= static_cast<float64>(cornersPixel.GetSize());
    ViewportHandleFill::Corners grown = cornersPixel;
    for (QPointF& cornerPixel : grown)
    {
        const QPointF outward = cornerPixel - centrePixel;
        const float64 length = math::Sqrt(QPointF::dotProduct(outward, outward));
        if (length > 0)
        {
            cornerPixel += outward * (growthPixels / length);
        }
    }
    return grown;
}
} // namespace
bool TryGetScreenPoint(const ScreenUnprojection& unprojection,
                       const QRectF& framePixel,
                       QPointF positionPixel,
                       QPointF& outPoint)
{
    math::Ray3 rayWorld;
    if (TryMakePixelRay(unprojection.View, framePixel, positionPixel, rayWorld) == false)
    {
        return false;
    }
    // Subtract the screen's position in the World, so both far from the origin still leave a precise local offset.
    const math::Ray3 rayScreen{
        math::TransformVector(unprojection.WorldToScreen, rayWorld.Origin - unprojection.ScreenOriginWorld),
        math::TransformVector(unprojection.WorldToScreen, rayWorld.Direction)};
    math::Vector3 hit;
    if (TryIntersectPlane(rayScreen, {}, {0, 0, 1}, hit) == false)
    {
        return false;
    }
    outPoint = QPointF(static_cast<float64>(hit.X), static_cast<float64>(hit.Y));
    return true;
}
bool TryGetScreenU(const ScreenUnprojection& unprojection,
                   const QRectF& framePixel,
                   QPointF positionPixel,
                   float64& outU)
{
    QPointF local;
    if (TryGetScreenPoint(unprojection, framePixel, positionPixel, local) == false)
    {
        return false;
    }
    outU = local.x();
    return true;
}
float64 ComputeViewportDistanceSquared(QPointF point, const QLineF& line) noexcept
{
    const QPointF direction = line.p2() - line.p1();
    const float64 lengthSquared = QPointF::dotProduct(direction, direction);
    const float64 t = lengthSquared > 0
                          ? math::Clamp(QPointF::dotProduct(point - line.p1(), direction) / lengthSquared, 0.0, 1.0)
                          : 0;
    const QPointF difference = point - line.p1() - direction * t;
    return QPointF::dotProduct(difference, difference);
}
ViewportObjectInteraction::ViewportObjectInteraction(RenderPreview& inoutPreview, QObject* parentOrNull)
    : QObject(parentOrNull), mPreviewOrNull(&inoutPreview)
{
    connect(&inoutPreview, &RenderPreview::NavigationChanged, this, &ViewportObjectInteraction::Changed);
    connect(&inoutPreview, &RenderPreview::Changed, this, &ViewportObjectInteraction::Changed);
    connect(&inoutPreview, &QObject::destroyed, this, [this]() {
        mCanEdit = false;
        SetActive(false);
    });
}
void ViewportObjectInteraction::SetWorld(const WorldDocument& world, const QString& selected, bool canEdit)
{
    Cancel();
    mStrip.Set({}, {}, {});
    mBasePlacement = {};
    if (mPreviewOrNull.isNull() == true)
    {
        mCanEdit = false;
        return;
    }
    mSelected = selected;
    const QJsonObject entity = world.Entity(selected);
    const QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    gameplay::camera::CameraSample spawn;
    float32 speed = 0;
    QString spawnError;
    mHasPlayerSpawn = ReadWorldFirstPersonPlayer(world, selected, spawn, speed, spawnError);
    mPlayerEyeWorld = mHasPlayerSpawn == true ? spawn.Pose.Position : math::Vector3d{};
    mShouldPreviewPlayerMove = false;
    mProbeVolume = {};
    mProbeGrid = {};
    mLuminaireHalfExtentWorld = 0;
    mMediumSizeBox = {};
    mParentToWorld = {};
    QString probeError;
    const bool hasProbeVolume = IsBuiltInWorld(world) == true &&
                                ReadWorldGiProbeVolume(components, mProbeVolume, probeError) == true &&
                                mProbeVolume.Grid.Counts[0] != 0;
    if (hasProbeVolume == false)
    {
        mProbeVolume = {};
    }
    mProbeGrid = mProbeVolume.Grid;
    mIsStandaloneProbeVolume = hasProbeVolume == true && IsStandaloneWorldGiProbeVolume(entity, components) == true;
    if (mIsStandaloneProbeVolume == true)
    {
        // The bake uses the authored position in world space, independent of rotation and mesh parents. The
        // volume layout reads the Transform scale as the box size, so the scale tool resizes the box.
        const QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
        const QJsonArray scale = isProbeVolumeLayout() == true ? QJsonArray{transform.value(QStringLiteral("sx")),
                                                                            transform.value(QStringLiteral("sy")),
                                                                            transform.value(QStringLiteral("sz"))}
                                                               : QJsonArray{1, 1, 1};
        mPlacement = QJsonObject{{QStringLiteral("position"), ReadWorldGiProbeOrigin(components)},
                                 {QStringLiteral("rotation"), QJsonArray{0, 0, 0}},
                                 {QStringLiteral("scale"), scale},
                                 {QStringLiteral("basis"), QJsonArray{1, 0, 0, 0, 1, 0, 0, 0, 1}}};
        mCanEdit = canEdit;
        Q_EMIT Changed();
        return;
    }
    mPlacement = world.GetObjectPlacement(entity);
    const QJsonObject luminaireBinding = mPreviewOrNull->Scene().LuminaireBinding;
    if (luminaireBinding.isEmpty() == false)
    {
        const QJsonValue halfExtent = components.value(luminaireBinding.value(QStringLiteral("component")).toString())
                                          .toObject()
                                          .value(luminaireBinding.value(QStringLiteral("properties"))
                                                     .toObject()
                                                     .value(QStringLiteral("halfExtent"))
                                                     .toString());
        if (halfExtent.isDouble() == true && halfExtent.toDouble() > 0)
        {
            mLuminaireHalfExtentWorld = static_cast<float32>(halfExtent.toDouble());
        }
    }
    const QJsonObject medium =
        world.HasBuiltInSchema() == true ? components.value(GetAbsorbingMediumComponentId()).toObject() : QJsonObject{};
    if (medium.isEmpty() == false)
    {
        mMediumSizeBox = {static_cast<float32>(medium.value(QStringLiteral("width")).toDouble()),
                          static_cast<float32>(medium.value(QStringLiteral("height")).toDouble()),
                          static_cast<float32>(medium.value(QStringLiteral("depth")).toDouble())};
    }
    if (mPlacement.isEmpty() == true)
    {
        const QJsonObject binding = mPreviewOrNull->Scene().TransformBinding;
        const QJsonObject values = components.value(binding.value(QStringLiteral("component")).toString()).toObject();
        if (binding.isEmpty() == false && values.isEmpty() == false)
        {
            // An imported mesh's placement can be edited separately from its player component's Transform.
            mShouldPreviewPlayerMove =
                mHasPlayerSpawn == true && binding.value(QStringLiteral("component")) == QStringLiteral("transform");
            const QString fixtureMesh =
                world.HasBuiltInSchema() == true
                    ? components.value(QStringLiteral("light")).toObject().value(WORLD_LIGHT_FIXTURE_MESH).toString()
                    : QString();
            mPlacement = WorldDocument::MakeBoundPlacement(binding, components);
            mPlacement.insert(QStringLiteral("parent"), fixtureMesh);
        }
    }
    mCanEdit = canEdit == true && mPlacement.isEmpty() == false;
    const QString parentId = mPlacement.value(QStringLiteral("parent")).toString();
    bool hasParent = parentId.isEmpty();
    if (hasParent == false && world.IsTransformHinge(world.Entity(parentId)) == true)
    {
        mParentToWorld = math::ToAffine3(world.GetHingeToWorld(parentId));
        hasParent = true;
    }
    for (const PreviewObject& object : mPreviewOrNull->Scene().Objects)
    {
        if (object.Id == parentId)
        {
            mParentToWorld = object.Transform;
            hasParent = true;
        }
    }
    mCanEdit = mCanEdit == true && hasParent == true;
    mBasePlacement = mPlacement;
    mBaseParentToWorld = mParentToWorld;
    Q_EMIT Changed();
}
const QJsonObject& ViewportObjectInteraction::GetBasePlacement() const noexcept
{
    return mBasePlacement;
}
const QJsonObject& ViewportObjectInteraction::GetCurrentPlacement() const noexcept
{
    return mPlacement;
}
const math::Affine3& ViewportObjectInteraction::GetBaseParentToWorld() const noexcept
{
    return mBaseParentToWorld;
}
void ViewportObjectInteraction::SetSequencePose(const QJsonObject& placement, const math::Affine3& parentToWorld)
{
    if (mBasePlacement.isEmpty() == true || (mPlacement == placement && mParentToWorld == parentToWorld))
    {
        return;
    }
    Cancel();
    mPlacement = placement;
    mParentToWorld = parentToWorld;
    Q_EMIT Changed();
}
void ViewportObjectInteraction::ClearSequencePose()
{
    SetSequencePose(mBasePlacement, mBaseParentToWorld);
}
void ViewportObjectInteraction::SetTerrainFootprint(const QJsonObject& recipe)
{
    const math::Vector2 extent{static_cast<float32>(recipe.value(QStringLiteral("width")).toDouble()),
                               static_cast<float32>(recipe.value(QStringLiteral("depth")).toDouble())};
    const float32 base = static_cast<float32>(recipe.value(QStringLiteral("minimumElevation")).toDouble());
    if (mTerrainExtent == extent && mTerrainBaseElevation == base)
    {
        return;
    }
    Cancel();
    mTerrainExtent = extent;
    mTerrainBaseElevation = base;
    Q_EMIT Changed();
}
void ViewportObjectInteraction::SetTerrainCookedPages(const QString& key,
                                                      const QList<QList<math::Vector3>>& linesMesh,
                                                      const TerrainProbeOverlay& probe)
{
    const QList<QList<math::Vector3>> lines = key.isEmpty() == true ? QList<QList<math::Vector3>>{} : linesMesh;
    const TerrainProbeOverlay visible = key.isEmpty() == true ? TerrainProbeOverlay{} : probe;
    if (mTerrainCookedPagesKey == key && mTerrainCookedPageLinesMesh == lines && mTerrainProbe == visible)
    {
        return;
    }
    mTerrainProbe = visible;
    mTerrainCookedPagesKey = key;
    mTerrainCookedPageLinesMesh = lines;
    Q_EMIT Changed();
}
void ViewportObjectInteraction::SetTerrainWaterLines(const QString& key, const QList<QList<math::Vector3>>& linesMesh)
{
    const QList<QList<math::Vector3>> lines = key.isEmpty() == true ? QList<QList<math::Vector3>>{} : linesMesh;
    if (mTerrainWaterKey == key && mTerrainWaterLinesMesh == lines)
    {
        return;
    }
    mTerrainWaterKey = key;
    mTerrainWaterLinesMesh = lines;
    Q_EMIT Changed();
}
void ViewportObjectInteraction::SetTerrainLandformLines(const QString& key,
                                                        const QList<QList<math::Vector3>>& linesMesh)
{
    const QList<QList<math::Vector3>> lines = key.isEmpty() == true ? QList<QList<math::Vector3>>{} : linesMesh;
    if (mTerrainLandformKey == key && mTerrainLandformLinesMesh == lines)
    {
        return;
    }
    mTerrainLandformKey = key;
    mTerrainLandformLinesMesh = lines;
    Q_EMIT Changed();
}
void ViewportObjectInteraction::SetTerrainRouteLines(const QString& key, const QList<QList<math::Vector3>>& linesMesh)
{
    const QList<QList<math::Vector3>> lines = key.isEmpty() == true ? QList<QList<math::Vector3>>{} : linesMesh;
    if (mTerrainRouteKey == key && mTerrainRouteLinesMesh == lines)
    {
        return;
    }
    mTerrainRouteKey = key;
    mTerrainRouteLinesMesh = lines;
    Q_EMIT Changed();
}
void ViewportObjectInteraction::SetTerrainFoliageLines(const QString& key, const QList<QList<math::Vector3>>& linesMesh)
{
    const QList<QList<math::Vector3>> lines = key.isEmpty() == true ? QList<QList<math::Vector3>>{} : linesMesh;
    if (mTerrainFoliageKey == key && mTerrainFoliageLinesMesh == lines)
    {
        return;
    }
    mTerrainFoliageKey = key;
    mTerrainFoliageLinesMesh = lines;
    Q_EMIT Changed();
}
void ViewportObjectInteraction::SetClimateOverlay(const QJsonValue& climate,
                                                  const QList<QList<math::Vector3>>& windLinesWorld)
{
    QList<ClimateOutline> outlines;
    const auto addBounds = [&outlines](const QJsonObject& bounds, float64 inset) {
        const ClimateOutline outline
        {
            .MinimumX = static_cast<float32>(bounds.value(QStringLiteral("minimumX")).toDouble() + inset),
            .MinimumZ = static_cast<float32>(bounds.value(QStringLiteral("minimumZ")).toDouble() + inset),
            .MaximumX = static_cast<float32>(bounds.value(QStringLiteral("maximumX")).toDouble() - inset),
            .MaximumZ = static_cast<float32>(bounds.value(QStringLiteral("maximumZ")).toDouble() - inset),
        };
        if (outline.MinimumX < outline.MaximumX && outline.MinimumZ < outline.MaximumZ)
        {
            outlines.append(outline);
        }
    };
    if (climate.isObject() == true)
    {
        const QJsonObject object = climate.toObject();
        addBounds(object.value(QStringLiteral("domain")).toObject(), 0);
        for (const QJsonValue region : object.value(QStringLiteral("regions")).toArray())
        {
            const QJsonObject record = region.toObject();
            const QJsonObject bounds = record.value(QStringLiteral("bounds")).toObject();
            addBounds(bounds, 0);
            const float64 feather = record.value(QStringLiteral("feather")).toDouble();
            if (feather > 0)
            {
                addBounds(bounds, feather);
            }
        }
    }
    if (outlines == mClimateOutlines && windLinesWorld == mClimateWindLinesWorld)
    {
        return;
    }
    mClimateOutlines = foundation::Move(outlines);
    mClimateWindLinesWorld = windLinesWorld;
    Q_EMIT Changed();
}
void ViewportObjectInteraction::SetCameraFrustum(const QList<QList<math::Vector3>>& linesWorld)
{
    if (mCameraFrustum != linesWorld)
    {
        mCameraFrustum = linesWorld;
        Q_EMIT Changed();
    }
}
void ViewportObjectInteraction::SetMapAreaOutlines(const QList<QRectF>& boundsPlan)
{
    QList<ClimateOutline> outlines;
    for (const QRectF& bounds : boundsPlan)
    {
        const QRectF normalized = bounds.normalized();
        if (normalized.width() > 0 && normalized.height() > 0)
        {
            outlines.append(
            {
                .MinimumX = static_cast<float32>(normalized.left()),
                .MinimumZ = static_cast<float32>(normalized.top()),
                .MaximumX = static_cast<float32>(normalized.right()),
                .MaximumZ = static_cast<float32>(normalized.bottom()),
            });
        }
    }
    if (outlines == mMapAreaOutlines)
    {
        return;
    }
    mMapAreaOutlines = foundation::Move(outlines);
    Q_EMIT Changed();
}
void ViewportObjectInteraction::SetTerrainBrush(const QString& key,
                                                float32 radius,
                                                bool shouldPickHeight,
                                                bool shouldShowSlope,
                                                bool canSculpt)
{
    const bool hasSlopeChanged = shouldShowSlope != mShouldShowTerrainSlope;
    mShouldShowTerrainSlope = shouldShowSlope;
    if (key == mTerrainBrushKey && radius == mTerrainBrushRadius && shouldPickHeight == mShouldPickTerrainHeight)
    {
        // Pausing sculpting keeps the brush tool and its cursor; only an unfinished stroke is dropped, and the
        // listener restores the surface its live preview reshaped.
        if (canSculpt != mCanSculptTerrain)
        {
            mCanSculptTerrain = canSculpt;
            if (canSculpt == false && mTerrainStroke.isEmpty() == false)
            {
                mTerrainStroke = {};
                Q_EMIT Changed();
                Q_EMIT TerrainStrokeCancelled();
            }
        }
        if (hasSlopeChanged == true)
        {
            mHasTerrainBrushHit = false;
            Q_EMIT Changed();
        }
        return;
    }
    Cancel();
    mTerrainBrushKey = key;
    mTerrainBrushRadius = radius;
    mShouldPickTerrainHeight = shouldPickHeight;
    mCanSculptTerrain = canSculpt;
    Q_EMIT Changed();
}
void ViewportObjectInteraction::SetTerrainPointDragging(bool isDraggingPoint)
{
    if (mIsDraggingTerrainPoint != isDraggingPoint)
    {
        Cancel();
        mIsDraggingTerrainPoint = isDraggingPoint;
    }
}
void ViewportObjectInteraction::SetStrip(const QJsonObject& screen,
                                         const StripSelection& selection,
                                         const ScreenGuides& guides)
{
    Cancel();
    mStrip.Set(screen, selection, guides);
    Q_EMIT Changed();
}
bool ViewportObjectInteraction::NudgeStrip(int32 key, bool shouldResize)
{
    QJsonObject candidate;
    if (mIsActive == false || mCanEdit == false || mStrip.Nudge(key, candidate, shouldResize) == false)
    {
        return false;
    }
    Q_EMIT StripCommitted(mSelected, candidate);
    return true;
}
void ViewportObjectInteraction::SetTool(Tool tool)
{
    Cancel();
    mTool = tool;
    Q_EMIT Changed();
}
void ViewportObjectInteraction::SetActive(bool isActive)
{
    if (mIsActive != isActive)
    {
        Cancel();
        mIsActive = isActive;
        Q_EMIT Changed();
    }
}
void ViewportObjectInteraction::SetImageSize(QSize size)
{
    if (size != mImageSize)
    {
        Cancel();
        mImageSize = size;
        Q_EMIT Changed();
    }
}
void ViewportObjectInteraction::SetPresentedView(const math::Matrix4& worldToClip, math::Vector3 cameraWorld)
{
    if (mHasPresentedView == true && worldToClip == mPresentedWorldToClip && cameraWorld == mPresentedCameraWorld)
    {
        return;
    }
    // A drag keeps the projection it was pressed with; the next build or press picks this one up.
    mPresentedWorldToClip = worldToClip;
    mPresentedCameraWorld = cameraWorld;
    mHasPresentedView = true;
    Q_EMIT Changed();
}
void ViewportObjectInteraction::ClearPresentedView()
{
    if (mHasPresentedView == true)
    {
        mHasPresentedView = false;
        Q_EMIT Changed();
    }
}
QRectF ViewportObjectInteraction::resolveFrame(const QRectF& framePixel) const
{
    if (mImageSize.isEmpty() == true)
    {
        return framePixel;
    }
    const QSizeF size = QSizeF(mImageSize).scaled(framePixel.size(), Qt::KeepAspectRatio);
    return {framePixel.center() - QPointF(size.width() * 0.5, size.height() * 0.5), size};
}
bool ViewportObjectInteraction::describe(const QRectF& framePixel,
                                         math::Matrix4& outWorldToClip,
                                         math::Vector3& outCameraWorld) const
{
    if (mPreviewOrNull.isNull() == true || mIsActive == false || framePixel.width() < 1 || framePixel.height() < 1)
    {
        return false;
    }
    const RenderScene& scene = mPreviewOrNull->Scene();
    if (scene.Definition != nullptr && scene.Definition->Meshes.GetSize() != static_cast<usize>(scene.Meshes.size()))
    {
        return false;
    }
    graphics::renderer::ViewDescription view;
    QString error;
    if (mPreviewOrNull->DescribeView(static_cast<uint32>(framePixel.width()),
                                     static_cast<uint32>(framePixel.height()),
                                     view,
                                     error) == false)
    {
        return false;
    }
    // The live camera can be ahead of an asynchronously rendered image; draw over what is shown.
    outWorldToClip = mHasPresentedView == true ? mPresentedWorldToClip : view.WorldToClip;
    outCameraWorld = mHasPresentedView == true ? mPresentedCameraWorld : view.CameraPosition;
    return true;
}
QPointF ViewportObjectInteraction::convertClipToPixel(const math::Vector4& clip) const
{
    return {mFramePixel.left() + (static_cast<float64>(clip.X / clip.W) + 1) * mFramePixel.width() * 0.5,
            mFramePixel.top() + (1 - static_cast<float64>(clip.Y / clip.W)) * mFramePixel.height() * 0.5};
}
bool ViewportObjectInteraction::project(math::Vector3 positionWorld, QPointF& outPositionPixel) const
{
    const math::Vector4 clip = mWorldToClip * math::Vector4{positionWorld.X, positionWorld.Y, positionWorld.Z, 1};
    if (math::IsFinite(clip) == false || clip.W <= PROJECTION_EPSILON || clip.Z < 0 || clip.Z > clip.W)
    {
        return false;
    }
    outPositionPixel = convertClipToPixel(clip);
    return true;
}
bool ViewportObjectInteraction::projectSegment(const SilhouetteSegment& segment, QLineF& outLinePixel) const
{
    const math::Vector4& firstClip = segment.FirstClip;
    const math::Vector4& secondClip = segment.SecondClip;
    if (math::IsFinite(firstClip) == false || math::IsFinite(secondClip) == false)
    {
        return false;
    }

    // Thanks to Blinn and Newell, "Clipping Using Homogeneous Coordinates", SIGGRAPH '78, pp. 245–251,
    // https://doi.org/10.1145/800248.807398. Intersect the edge with the viewport's six half-spaces before
    // dividing by W. Ludus uses zero-to-one reverse depth, so the near boundary is W - Z = 0.
    float64 enter = 0;
    float64 leave = 1;
    const auto clipToPlane = [&](float64 firstDistance, float64 secondDistance) noexcept {
        if (firstDistance < 0 && secondDistance < 0)
        {
            return false;
        }
        if ((firstDistance < 0) != (secondDistance < 0))
        {
            const float64 fraction = firstDistance / (firstDistance - secondDistance);
            if (firstDistance < 0)
            {
                enter = math::Max(enter, fraction);
            }
            else
            {
                leave = math::Min(leave, fraction);
            }
        }
        return enter <= leave;
    };
    const float64 firstW = static_cast<float64>(firstClip.W);
    const float64 secondW = static_cast<float64>(secondClip.W);
    const math::Vector3d first{static_cast<float64>(firstClip.X),
                               static_cast<float64>(firstClip.Y),
                               static_cast<float64>(firstClip.Z)};
    const math::Vector3d second{static_cast<float64>(secondClip.X),
                                static_cast<float64>(secondClip.Y),
                                static_cast<float64>(secondClip.Z)};
    if (clipToPlane(firstW - first.Z, secondW - second.Z) == false || clipToPlane(first.Z, second.Z) == false ||
        clipToPlane(firstW + first.X, secondW + second.X) == false ||
        clipToPlane(firstW - first.X, secondW - second.X) == false ||
        clipToPlane(firstW + first.Y, secondW + second.Y) == false ||
        clipToPlane(firstW - first.Y, secondW - second.Y) == false)
    {
        return false;
    }
    const auto interpolateClip = [&](float64 fraction) noexcept -> math::Vector4 {
        const math::Vector3d point = first * (1 - fraction) + second * fraction;
        return {static_cast<float32>(point.X),
                static_cast<float32>(point.Y),
                static_cast<float32>(point.Z),
                static_cast<float32>((1 - fraction) * firstW + fraction * secondW)};
    };
    const math::Vector4 clippedFirst = enter == 0 ? firstClip : interpolateClip(enter);
    const math::Vector4 clippedSecond = leave == 1 ? secondClip : interpolateClip(leave);
    if (clippedFirst.W <= 0 || clippedSecond.W <= 0)
    {
        return false;
    }
    outLinePixel = QLineF(convertClipToPixel(clippedFirst), convertClipToPixel(clippedSecond));
    return true;
}
bool ViewportObjectInteraction::refreshSilhouette(int32 meshIndex)
{
    const RenderScene& scene = mPreviewOrNull->Scene();
    if (scene.Identity == mSilhouetteIdentity && meshIndex == mSilhouetteMesh)
    {
        return mHasSilhouette;
    }
    mSilhouetteIdentity = scene.Identity;
    mSilhouetteMesh = meshIndex;
    mHasSilhouette =
        mSilhouette.Build(GetRenderSceneMeshPositions(scene, meshIndex), GetRenderSceneMeshIndices(scene, meshIndex));
    return mHasSilhouette;
}
void ViewportObjectInteraction::appendObjectOutline(const PreviewObject& object,
                                                    const math::Affine3& meshToWorld,
                                                    ViewportObjectOverlay& inoutOverlay)
{
    const RenderScene& scene = mPreviewOrNull->Scene();
    const math::Matrix4 meshToClip = mWorldToClip * math::ToMatrix4(meshToWorld);
    mOutlineSegments.Clear();
    const bool hasSilhouette = refreshSilhouette(object.Mesh) == true &&
                               mSilhouette.Extract(GetRenderSceneMeshPositions(scene, object.Mesh),
                                                   meshToClip,
                                                   MAX_OUTLINE_LINES - inoutOverlay.OutlineLinesPixel.GetSize(),
                                                   static_cast<uint32>(mFramePixel.width()),
                                                   static_cast<uint32>(mFramePixel.height()),
                                                   mOutlineSegments) == true;
    if (hasSilhouette == false)
    {
        // A mesh too large for adjacency, or without a usable triangle, is marked by its bounding box.
        mOutlineSegments.Clear();
        if (refreshMeshBounds() == false || math::IsEmpty(mMeshBoundsMesh[static_cast<usize>(object.Mesh)]) == true)
        {
            return;
        }
        appendBoxOutline(mMeshBoundsMesh[static_cast<usize>(object.Mesh)], meshToClip, inoutOverlay);
        return;
    }
    for (const SilhouetteSegment& segment : mOutlineSegments)
    {
        QLineF linePixel;
        if (inoutOverlay.OutlineLinesPixel.GetSize() < MAX_OUTLINE_LINES && projectSegment(segment, linePixel) == true)
        {
            // Admission above reserves every possible segment; Add cannot allocate here.
            inoutOverlay.OutlineLinesPixel.Add(linePixel);
        }
    }
}
void ViewportObjectInteraction::appendBoxOutline(const math::Aabb3& bounds,
                                                 const math::Matrix4& boundsToClip,
                                                 ViewportObjectOverlay& inoutOverlay) const
{
    StaticArray<math::Vector4, BOX_CORNERS> cornersClip{};
    for (usize corner = 0; corner < BOX_CORNERS; ++corner)
    {
        cornersClip[corner] = boundsToClip * math::Vector4{(corner & X_CORNER_BIT) != 0 ? bounds.Max.X : bounds.Min.X,
                                                           (corner & Y_CORNER_BIT) != 0 ? bounds.Max.Y : bounds.Min.Y,
                                                           (corner & Z_CORNER_BIT) != 0 ? bounds.Max.Z : bounds.Min.Z,
                                                           1};
    }
    // Each pair of corners that differ in exactly one axis bit is a box edge.
    for (usize first = 0; first < BOX_CORNERS; ++first)
    {
        for (usize bit = X_CORNER_BIT; bit <= Z_CORNER_BIT; bit <<= 1U)
        {
            QLineF linePixel;
            if ((first & bit) == 0 && inoutOverlay.OutlineLinesPixel.GetSize() < MAX_OUTLINE_LINES &&
                projectSegment({cornersClip[first], cornersClip[first | bit]}, linePixel) == true)
            {
                inoutOverlay.OutlineLinesPixel.Add(linePixel);
            }
        }
    }
}

void ViewportObjectInteraction::appendPlayerOutline(ViewportObjectOverlay& inoutOverlay) const
{
    if (mHasPlayerSpawn == false)
    {
        return;
    }
    math::Vector3d eyeWorld = mPlayerEyeWorld;
    // The player uses the authored Transform position as its eye. Its body stays upright and at a fixed size.
    if (mShouldPreviewPlayerMove == true && mTool == Tool::Move && mDragTarget.IsValid() == true)
    {
        const QJsonArray position = mCandidate.value(QStringLiteral("position")).toArray();
        if (position.size() == AXIS_COUNT)
        {
            eyeWorld = {position[0].toDouble(), position[1].toDouble(), position[2].toDouble()};
        }
    }
    appendBoxOutline(gameplay::traversal::WalkingController::ComputeBodyBounds(eyeWorld), mWorldToClip, inoutOverlay);
}

bool ViewportObjectInteraction::refreshMeshBounds()
{
    const RenderScene& scene = mPreviewOrNull->Scene();
    if (scene.Identity == mMeshBoundsIdentity && mMeshBoundsMesh.GetSize() == static_cast<usize>(scene.Meshes.size()))
    {
        return true;
    }
    mMeshBoundsIdentity.clear();
    mMeshBoundsMesh.Clear();
    if (mMeshBoundsMesh.TryResize(static_cast<usize>(scene.Meshes.size())) == false)
    {
        return false;
    }
    for (int32 meshIndex = 0; meshIndex < scene.Meshes.size(); ++meshIndex)
    {
        const BorrowedView<const math::Vector3> positionsMesh = GetRenderSceneMeshPositions(scene, meshIndex);
        math::Aabb3 boundsMesh = math::EmptyAabb3();
        for (usize i = 0; i < positionsMesh.GetSize(); ++i)
        {
            const math::Vector3 positionMesh = positionsMesh[i];
            boundsMesh.Min = {math::Min(boundsMesh.Min.X, positionMesh.X),
                              math::Min(boundsMesh.Min.Y, positionMesh.Y),
                              math::Min(boundsMesh.Min.Z, positionMesh.Z)};
            boundsMesh.Max = {math::Max(boundsMesh.Max.X, positionMesh.X),
                              math::Max(boundsMesh.Max.Y, positionMesh.Y),
                              math::Max(boundsMesh.Max.Z, positionMesh.Z)};
        }
        if (math::IsEmpty(boundsMesh) == false)
        {
            const math::Vector3 extentMesh = boundsMesh.Max - boundsMesh.Min;
            const float32 padding =
                math::Max(math::Max(extentMesh.X, extentMesh.Y), extentMesh.Z) * PICK_BOUNDS_PADDING;
            boundsMesh.Min = boundsMesh.Min - math::Vector3{padding, padding, padding};
            boundsMesh.Max = boundsMesh.Max + math::Vector3{padding, padding, padding};
        }
        mMeshBoundsMesh[static_cast<usize>(meshIndex)] = boundsMesh;
    }
    mMeshBoundsIdentity = scene.Identity;
    return true;
}
void ViewportObjectInteraction::SetVoxelsShown(bool areShown)
{
    if (mAreVoxelsShown != areShown)
    {
        mAreVoxelsShown = areShown;
        mAnalyticSurfacePick = {};
        Q_EMIT Changed();
    }
}
void ViewportObjectInteraction::SetFieldsShown(bool areShown)
{
    if (mAreFieldsShown != areShown)
    {
        mAreFieldsShown = areShown;
        mAnalyticSurfacePick = {};
        Q_EMIT Changed();
    }
}
void ViewportObjectInteraction::SetAnalyticSurfacesShown(bool areShown)
{
    if (mAreAnalyticSurfacesShown != areShown)
    {
        mAreAnalyticSurfacesShown = areShown;
        mAnalyticSurfacePick = {};
        Q_EMIT Changed();
    }
}
QString ViewportObjectInteraction::pickOpticalGuide(QPointF positionPixel)
{
    constexpr float64 PICK_RADIUS_PIXEL = 5;
    float64 bestSquared = PICK_RADIUS_PIXEL * PICK_RADIUS_PIXEL;
    QString selected;
    const auto consider = [&](const QString& id, const SilhouetteSegment& segment) {
        QLineF linePixel;
        if (projectSegment(segment, linePixel) == true)
        {
            const float64 squared = ComputeViewportDistanceSquared(positionPixel, linePixel);
            if (squared < bestSquared)
            {
                bestSquared = squared;
                selected = id;
            }
        }
    };
    const RenderScene& scene = mPreviewOrNull->Scene();
    for (const PreviewAnalyticSurface& surface : scene.AnalyticSurfaces)
    {
        if (mAreAnalyticSurfacesShown == true && surface.Kind == rr::AnalyticSurfaceKind::PlanarMask)
        {
            const content::scene_format::PlanarMaskBoundaries boundaries =
                content::scene_format::GetPlanarMaskBoundaries(surface.Mask);
            const math::Matrix4 screenToClip = mWorldToClip * math::ToMatrix4(surface.ShapeToWorld);
            for (uint32 index = 0; index < surface.Mask.SegmentCount; ++index)
            {
                const content::scene_format::PlanarMaskSegment& edge = surface.Mask.Segments[index];
                consider(surface.Id,
                         {screenToClip * math::Vector4{edge.BeginU, edge.BeginV, 0, 1},
                          screenToClip * math::Vector4{edge.EndU, edge.EndV, 0, 1}});
            }
            for (uint32 index = 0; index < boundaries.Count; ++index)
            {
                const float32 u = boundaries.ValuesLocal[index];
                consider(surface.Id,
                         {screenToClip * math::Vector4{u, -SCREEN_EDGE_LOCAL, 0, 1},
                          screenToClip * math::Vector4{u, SCREEN_EDGE_LOCAL, 0, 1}});
            }
        }
        if (mAreAnalyticSurfacesShown == true && surface.Kind == graphics::renderer::AnalyticSurfaceKind::HalfPlane)
        {
            mOutlineSegments.Clear();
            if (AppendAnalyticSurfaceOutline(surface.Kind, surface.ShapeToWorld, mWorldToClip, mOutlineSegments) ==
                true)
            {
                consider(surface.Id, mOutlineSegments[0]);
            }
        }
    }
    if (scene.Detector.IsPresent() == true)
    {
        const graphics::renderer::VirtualDetector& window = scene.Detector.Detector;
        math::Affine3 frame;
        frame.Translation = window.CenterWorld;
        frame.Columns[0] = window.AxisXWorld;
        frame.Columns[1] = window.AxisYWorld;
        frame.Columns[2] = math::Cross(window.AxisXWorld, window.AxisYWorld);
        mOutlineSegments.Clear();
        if (AppendVirtualDetectorOutline(window.WidthWorld,
                                         window.HeightWorld,
                                         frame,
                                         mWorldToClip,
                                         mOutlineSegments) == true)
        {
            for (const SilhouetteSegment& segment : mOutlineSegments)
            {
                consider(scene.Detector.Id, segment);
            }
        }
    }
    return selected;
}
QString ViewportObjectInteraction::Pick(QPointF positionPixel, const QRectF& outerFramePixel)
{
    mAnalyticSurfacePick = {};
    const QRectF framePixel = resolveFrame(outerFramePixel);
    math::Vector3 hitMesh;
    float64 distance = UNBOUNDED_PICK_DISTANCE;
    QString meshId = pick(positionPixel, framePixel, hitMesh, nullptr, nullptr, &distance);
    math::Matrix4 worldToClip;
    math::Vector3 cameraWorld;
    ViewUnprojection unprojection;
    math::Ray3 rayWorld;
    if (framePixel.contains(positionPixel) == false || describe(framePixel, worldToClip, cameraWorld) == false)
    {
        return meshId;
    }
    mFramePixel = framePixel;
    mWorldToClip = worldToClip;
    mCameraWorld = cameraWorld;
    if ((mAreAnalyticSurfacesShown == false && mAreVoxelsShown == false && mAreFieldsShown == false) ||
        TryMakeViewUnprojection(worldToClip, cameraWorld, unprojection) == false ||
        TryMakePixelRay(unprojection, framePixel, positionPixel, rayWorld) == false ||
        TryPickAnalyticSurface(mPreviewOrNull->Scene(),
                               rayWorld,
                               distance,
                               unprojection,
                               mAnalyticSurfacePick,
                               mAreAnalyticSurfacesShown,
                               mAreVoxelsShown,
                               mAreFieldsShown) == false)
    {
        return meshId.isEmpty() == true ? pickOpticalGuide(positionPixel) : meshId;
    }
    // A nearly parallel ray can meet an infinite half-plane far beyond the displayed clip volume.
    // Keep a visible hit's readout, but let an edge-on guide win over a clipped intersection.
    const math::Vector3d hitWorld = mAnalyticSurfacePick.PositionWorld;
    QPointF hitPixel;
    if (project({static_cast<float32>(hitWorld.X), static_cast<float32>(hitWorld.Y), static_cast<float32>(hitWorld.Z)},
                hitPixel) == false)
    {
        mAnalyticSurfacePick = {};
        return meshId.isEmpty() == true ? pickOpticalGuide(positionPixel) : meshId;
    }
    mAnalyticSurfacePickIdentity = mPreviewOrNull->Scene().Identity;
    return mAnalyticSurfacePick.Id;
}
QString ViewportObjectInteraction::PickMesh(QPointF positionPixel, const QRectF& outerFramePixel)
{
    math::Vector3 hitMesh;
    return pick(positionPixel, resolveFrame(outerFramePixel), hitMesh, nullptr, nullptr);
}
bool ViewportObjectInteraction::TryPickSurfacePoint(QPointF positionPixel,
                                                    const QRectF& outerFramePixel,
                                                    math::Vector3d& outPositionWorld)
{
    const QRectF framePixel = resolveFrame(outerFramePixel);
    math::Vector3 hitMesh;
    float64 distance = UNBOUNDED_PICK_DISTANCE;
    const bool hasMesh = pick(positionPixel, framePixel, hitMesh, nullptr, nullptr, &distance).isEmpty() == false;
    math::Matrix4 worldToClip;
    math::Vector3 cameraWorld;
    ViewUnprojection unprojection;
    math::Ray3 rayWorld;
    if (framePixel.contains(positionPixel) == false || describe(framePixel, worldToClip, cameraWorld) == false ||
        TryMakeViewUnprojection(worldToClip, cameraWorld, unprojection) == false ||
        TryMakePixelRay(unprojection, framePixel, positionPixel, rayWorld) == false)
    {
        return false;
    }
    AnalyticSurfacePick analytic;
    if (TryPickAnalyticSurface(mPreviewOrNull->Scene(),
                               rayWorld,
                               distance,
                               unprojection,
                               analytic,
                               mAreAnalyticSurfacesShown,
                               mAreVoxelsShown,
                               mAreFieldsShown) == true &&
        // A field whose march failed is selectable but has no surface point.
        analytic.NormalWorld != math::Vector3d{})
    {
        outPositionWorld = analytic.PositionWorld;
        return true;
    }
    if (hasMesh == false)
    {
        return false;
    }
    outPositionWorld = {
        static_cast<float64>(rayWorld.Origin.X) + static_cast<float64>(rayWorld.Direction.X) * distance,
        static_cast<float64>(rayWorld.Origin.Y) + static_cast<float64>(rayWorld.Direction.Y) * distance,
        static_cast<float64>(rayWorld.Origin.Z) + static_cast<float64>(rayWorld.Direction.Z) * distance,
    };
    return true;
}
ViewportObjectInteraction::ReceiverHit ViewportObjectInteraction::PickReceiver(QPointF positionPixel,
                                                                               const QRectF& outerFramePixel,
                                                                               QString& outObjectId,
                                                                               float32& outZWorld)
{
    math::Vector3 hitMesh;
    ReceiverPlaneHit receiver;
    const QString objectId = pick(positionPixel, resolveFrame(outerFramePixel), hitMesh, nullptr, &receiver);
    if (objectId.isEmpty() == true)
    {
        return ReceiverHit::Miss;
    }
    if (receiver.IsAligned == false)
    {
        return ReceiverHit::Tilted;
    }
    outObjectId = objectId;
    outZWorld = receiver.ZWorld;
    return ReceiverHit::Hit;
}
QString ViewportObjectInteraction::pick(QPointF positionPixel,
                                        const QRectF& framePixel,
                                        math::Vector3& outHitMesh,
                                        float32* outSlopeDegreesOrNull,
                                        ReceiverPlaneHit* outReceiverOrNull,
                                        float64* outDistanceOrNull)
{
    math::Matrix4 worldToClip;
    math::Vector3 cameraWorld;
    ViewUnprojection unprojection;
    if (framePixel.contains(positionPixel) == false || describe(framePixel, worldToClip, cameraWorld) == false ||
        TryMakeViewUnprojection(worldToClip, cameraWorld, unprojection) == false)
    {
        return {};
    }
    math::Ray3 rayWorld;
    if (TryMakePixelRay(unprojection, framePixel, positionPixel, rayWorld) == false)
    {
        return {};
    }
    float64 nearest = 0;
    bool hasHit = false;
    QString result;
    const RenderScene& scene = mPreviewOrNull->Scene();
    const bool hasMeshBounds = refreshMeshBounds();
    for (const PreviewObject& object : scene.Objects)
    {
        const math::Affine3 meshToWorld = mPreviewOrNull->GetObjectPreviewTransform(object);
        math::Affine3 worldToMesh;
        // Generated terrain water is not an entity, so a click passes through it to the terrain.
        if (object.Mesh < 0 || object.Mesh >= scene.Meshes.size() || IsTerrainWaterObjectId(object.Id) == true ||
            (mAreVoxelsShown == false && object.IsVoxelChunkMesh == true) ||
            mPreviewOrNull->IsHiddenBySequence(object.Id) == true ||
            math::TryInverse(meshToWorld, worldToMesh) != math::MathStatus::Success)
        {
            continue;
        }
        // Subtract the mesh position first: far from the origin, both positions are much larger than their difference.
        const math::Ray3 rayMesh{math::TransformVector(worldToMesh, rayWorld.Origin - meshToWorld.Translation),
                                 math::TransformVector(worldToMesh, rayWorld.Direction)};
        // An affine map preserves the ray parameter, so mesh-space box entry compares with the world hit.
        math::RayHit boundsHit;
        if (hasMeshBounds == true &&
            math::TryRayAabb(rayMesh,
                             mMeshBoundsMesh[static_cast<usize>(object.Mesh)],
                             {0, hasHit == true ? nearest : UNBOUNDED_PICK_DISTANCE},
                             boundsHit) == math::MathStatus::Success &&
            boundsHit.Result == math::HitResult::Miss)
        {
            continue;
        }
        const BorrowedView<const math::Vector3> positionsMesh = GetRenderSceneMeshPositions(scene, object.Mesh);
        const BorrowedView<const uint32> indices = GetRenderSceneMeshIndices(scene, object.Mesh);
        for (usize index = 0; index + TRIANGLE_VERTICES <= indices.GetSize(); index += TRIANGLE_VERTICES)
        {
            const uint32 a = indices[index];
            const uint32 b = indices[index + 1];
            const uint32 c = indices[index + 2];
            float64 distance = 0;
            if (a >= positionsMesh.GetSize() || b >= positionsMesh.GetSize() || c >= positionsMesh.GetSize() ||
                IntersectRenderSceneTriangle(rayMesh, positionsMesh[a], positionsMesh[b], positionsMesh[c], distance) ==
                    false ||
                (hasHit == true && distance >= nearest))
            {
                continue;
            }
            const math::Vector3 hitWorld = rayWorld.Origin + rayWorld.Direction * static_cast<float32>(distance);
            const math::Vector4 clip = worldToClip * math::Vector4{hitWorld.X, hitWorld.Y, hitWorld.Z, 1};
            if (math::IsFinite(clip) == true && clip.W > 0 && clip.Z >= 0 && clip.Z <= clip.W)
            {
                nearest = distance;
                outHitMesh = rayMesh.Origin + rayMesh.Direction * static_cast<float32>(distance);
                const bool shouldComputeTerrainSlope =
                    outSlopeDegreesOrNull != nullptr && object.Id == mTerrainBrushKey;
                if (shouldComputeTerrainSlope == true || outReceiverOrNull != nullptr)
                {
                    const math::Vector3 firstWorld =
                        math::TransformVector(meshToWorld, positionsMesh[b] - positionsMesh[a]);
                    const math::Vector3 secondWorld =
                        math::TransformVector(meshToWorld, positionsMesh[c] - positionsMesh[a]);
                    const math::Vector3 normalWorld = math::Cross(firstWorld, secondWorld);
                    if (shouldComputeTerrainSlope == true)
                    {
                        const float32 horizontal = math::Length(math::Vector2{normalWorld.X, normalWorld.Z});
                        *outSlopeDegreesOrNull =
                            math::RadiansToDegrees(math::Atan2(horizontal, math::Abs(normalWorld.Y)));
                    }
                    if (outReceiverOrNull != nullptr)
                    {
                        // Allow rounding from an authored axis-aligned rotation, while rejecting sloped faces.
                        constexpr float32 RECEIVER_ALIGNMENT_TOLERANCE = 1e-5F;
                        math::Vector3 unitNormalWorld;
                        outReceiverOrNull->IsAligned =
                            math::TryNormalize(normalWorld, unitNormalWorld) == math::MathStatus::Success &&
                            math::Abs(unitNormalWorld.X) <= RECEIVER_ALIGNMENT_TOLERANCE &&
                            math::Abs(unitNormalWorld.Y) <= RECEIVER_ALIGNMENT_TOLERANCE;
                        outReceiverOrNull->ZWorld = math::TransformPoint(meshToWorld, positionsMesh[a]).Z;
                    }
                }
                result = object.Id;
                hasHit = true;
            }
        }
    }
    if (hasHit == true && outDistanceOrNull != nullptr)
    {
        *outDistanceOrNull = nearest;
    }
    return result;
}
void ViewportObjectInteraction::appendOutlineSegments(ViewportObjectOverlay& inoutOverlay)
{
    for (const SilhouetteSegment& segment : mOutlineSegments)
    {
        QLineF linePixel;
        if (inoutOverlay.OutlineLinesPixel.GetSize() < MAX_OUTLINE_LINES && projectSegment(segment, linePixel) == true)
        {
            inoutOverlay.OutlineLinesPixel.Add(linePixel);
        }
    }
}
void ViewportObjectInteraction::appendAnalyticSurfaceOutline(ViewportObjectOverlay& inoutOverlay)
{
    const RenderScene& scene = mPreviewOrNull->Scene();
    const math::Affine3 placementToWorld = makeTransform(mDragTarget.IsValid() == true ? mCandidate : mPlacement);
    for (const PreviewAnalyticSurface& surface : scene.AnalyticSurfaces)
    {
        if (surface.Id != mSelected || mPlacement.isEmpty() == true)
        {
            continue;
        }
        mOutlineSegments.Clear();
        // Only a half-plane has a covered side to flip.
        math::Affine3 shapeToWorld = math::Compose(placementToWorld, mStrip.GetScreenToEntity());
        if (surface.IsCoveredSideFlipped == true)
        {
            shapeToWorld.Columns[0] = shapeToWorld.Columns[0] * -1.0F;
        }
        const bool isAppended =
            surface.Kind == graphics::renderer::AnalyticSurfaceKind::PlanarMask
                ? AppendPlanarMaskOutline(surface.Mask, shapeToWorld, mWorldToClip, mOutlineSegments)
                : AppendAnalyticSurfaceOutline(surface.Kind, shapeToWorld, mWorldToClip, mOutlineSegments);
        if (isAppended == false)
        {
            return;
        }
        appendOutlineSegments(inoutOverlay);
    }
    for (const PreviewField& field : scene.DistanceFields)
    {
        if (field.Id != mSelected || mPlacement.isEmpty() == true)
        {
            continue;
        }
        mOutlineSegments.Clear();
        if (AppendFieldOutline(field.Instance, placementToWorld, mWorldToClip, mOutlineSegments) == false)
        {
            return;
        }
        appendOutlineSegments(inoutOverlay);
    }
    if (scene.Detector.IsPresent() == true && scene.Detector.Id == mSelected && mPlacement.isEmpty() == false)
    {
        mOutlineSegments.Clear();
        if (AppendVirtualDetectorOutline(scene.Detector.WindowWidth,
                                         scene.Detector.WindowHeight,
                                         placementToWorld,
                                         mWorldToClip,
                                         mOutlineSegments) == false)
        {
            return;
        }
        appendOutlineSegments(inoutOverlay);
    }
    if (IsDragging() == true || mAnalyticSurfacePick.Id.isEmpty() == true || mAnalyticSurfacePick.Id != mSelected ||
        mAnalyticSurfacePickIdentity != scene.Identity)
    {
        return;
    }
    const math::Vector3d& positionWorld = mAnalyticSurfacePick.PositionWorld;
    QPointF anchorPixel;
    if (project({static_cast<float32>(positionWorld.X),
                 static_cast<float32>(positionWorld.Y),
                 static_cast<float32>(positionWorld.Z)},
                anchorPixel) == true)
    {
        inoutOverlay.ReadoutText = FormatAnalyticSurfaceReadout(mAnalyticSurfacePick);
        inoutOverlay.ReadoutAnchorPixel = anchorPixel;
    }
}
bool ViewportObjectInteraction::updateTerrainBrush(QPointF positionPixel, const QRectF& outerFramePixel)
{
    math::Vector3 hitMesh;
    float32 slopeDegrees = 0;
    const bool hasHit = mIsActive == true && mCanEdit == true &&
                        pick(positionPixel,
                             resolveFrame(outerFramePixel),
                             hitMesh,
                             mShouldShowTerrainSlope == true ? &slopeDegrees : nullptr,
                             nullptr) == mTerrainBrushKey;
    if (hasHit != mHasTerrainBrushHit ||
        (hasHit == true && (hitMesh != mTerrainBrushHitMesh || slopeDegrees != mTerrainSlopeDegrees)))
    {
        mHasTerrainBrushHit = hasHit;
        mTerrainBrushHitMesh = hitMesh;
        mTerrainSlopeDegrees = slopeDegrees;
        Q_EMIT Changed();
    }
    return hasHit;
}
bool ViewportObjectInteraction::appendTerrainStrokePoint()
{
    const QJsonArray point{static_cast<float64>(mTerrainBrushHitMesh.X), static_cast<float64>(mTerrainBrushHitMesh.Z)};
    if (mIsDraggingTerrainPoint == true && mTerrainStroke.isEmpty() == false)
    {
        if (mTerrainStroke.last().toArray() == point)
        {
            return false;
        }
        mTerrainStroke = {mTerrainStroke.first(), point};
        return true;
    }
    if (mTerrainStroke.isEmpty() == false)
    {
        const QJsonArray previous = mTerrainStroke.last().toArray();
        const math::Vector2 differenceMesh{mTerrainBrushHitMesh.X - static_cast<float32>(previous[0].toDouble()),
                                           mTerrainBrushHitMesh.Z - static_cast<float32>(previous[1].toDouble())};
        constexpr float32 MINIMUM_POINT_SPACING_FRACTION = 0.25F;
        const float32 spacing = mTerrainBrushRadius * MINIMUM_POINT_SPACING_FRACTION;
        if (math::LengthSquared(differenceMesh) < spacing * spacing)
        {
            return false;
        }
    }
    if (mTerrainStroke.size() == MAX_TERRAIN_STROKE_POINTS)
    {
        mHasTerrainStrokeOverflowed = true;
        return false;
    }
    mTerrainStroke.append(point);
    return true;
}
math::Affine3 ViewportObjectInteraction::makeTransform(const QJsonObject& placement) const
{
    // The World's own placement composition, so a released object stays where the cook puts it.
    return math::Compose(mParentToWorld, WorldDocument::MakeSceneMeshToParent(placement));
}
void ViewportObjectInteraction::buildHandles()
{
    mHandles.Clear();
    mPlaneHandles.Clear();
    mHasUniformHandle = false;
    // A probe volume never rotates; its counts layout scales spacing through its own centre handle instead.
    const bool isProbeToolHidden = mIsStandaloneProbeVolume == true &&
                                   (mTool == Tool::Rotate || (mTool == Tool::Scale && isProbeVolumeLayout() == false));
    if (mStrip.IsActive() == true || mCanEdit == false || mTool == Tool::Select ||
        mTerrainBrushKey.isEmpty() == false || isProbeToolHidden == true)
    {
        return;
    }
    const math::Affine3 meshToWorld = makeTransform(IsDragging() == true ? mCandidate : mPlacement);
    if (project(meshToWorld.Translation, mPivotPixel) == false)
    {
        return;
    }
    const math::Vector3 rightWorld = math::Rotate(mPreviewOrNull->GetVisibleCameraSample().Pose.Orientation, {1, 0, 0});
    QPointF rightPixel;
    if (project(meshToWorld.Translation + rightWorld, rightPixel) == false)
    {
        return;
    }
    const QPointF pixelPerMetre = rightPixel - mPivotPixel;
    const float64 pixelsPerMetre = math::Sqrt(QPointF::dotProduct(pixelPerMetre, pixelPerMetre));
    if (pixelsPerMetre < static_cast<float64>(PROJECTION_EPSILON))
    {
        return;
    }
    const float32 radiusWorld = static_cast<float32>(HANDLE_PIXELS / pixelsPerMetre);
    const math::Vector3 forwardWorld =
        math::Rotate(mPreviewOrNull->GetVisibleCameraSample().Pose.Orientation, {0, 0, -1});
    StaticArray<QPointF, AXIS_COUNT> axisUnitsPixel{};
    StaticArray<bool, AXIS_COUNT> hasAxisUnits{};
    for (int32 axis = 0; axis < AXIS_COUNT; ++axis)
    {
        math::Affine3 axisFrameToWorld = meshToWorld;
        if (mTool == Tool::Rotate)
        {
            QJsonObject axisPlacement = IsDragging() == true ? mCandidate : mPlacement;
            QJsonArray rotation = axisPlacement.value(QStringLiteral("rotation")).toArray();
            // Euler XYZ adjustments compose Rz * Ry * Rx. Each handle follows the
            // derivative axis of its stored angle, including a rotated imported basis/parent.
            for (int32 preceding = 0; preceding < axis; ++preceding)
            {
                rotation[preceding] = 0;
            }
            axisPlacement.insert(QStringLiteral("rotation"), rotation);
            axisFrameToWorld = makeTransform(axisPlacement);
        }
        math::Vector3 directionWorld =
            mTool == Tool::Move ? mParentToWorld.Columns[axis] : axisFrameToWorld.Columns[axis];
        math::Vector3 unitWorld;
        if (math::TryNormalize(directionWorld, unitWorld) != math::MathStatus::Success)
        {
            continue;
        }
        QPointF endPixel;
        if (project(meshToWorld.Translation + unitWorld * radiusWorld, endPixel) == false)
        {
            continue;
        }
        const QPointF directionPixel = endPixel - mPivotPixel;
        const float64 length = math::Sqrt(QPointF::dotProduct(directionPixel, directionPixel));
        if (mTool != Tool::Rotate)
        {
            if (length >= MINIMUM_AXIS_PIXELS)
            {
                axisUnitsPixel[static_cast<usize>(axis)] = directionPixel / length;
                hasAxisUnits[static_cast<usize>(axis)] = true;
                if (mHandles.TryAdd(
                        {QLineF(mPivotPixel, mPivotPixel + directionPixel * (HANDLE_PIXELS / length)), axis, false}) ==
                    false)
                {
                    mHandles.Clear();
                    return;
                }
            }
        }
        else
        {
            const math::Vector3 firstWorld = axisFrameToWorld.Columns[(axis + 1) % AXIS_COUNT];
            math::Vector3 ringXWorld;
            math::Vector3 ringYWorld;
            if (math::TryNormalize(firstWorld, ringXWorld) != math::MathStatus::Success ||
                math::TryNormalize(math::Cross(unitWorld, ringXWorld), ringYWorld) != math::MathStatus::Success)
            {
                continue;
            }
            for (int32 segment = 0; segment < RING_SEGMENTS; ++segment)
            {
                const float32 angle1 = static_cast<float32>(segment) * 2 * math::kPiF / RING_SEGMENTS;
                const float32 angle2 = static_cast<float32>(segment + 1) * 2 * math::kPiF / RING_SEGMENTS;
                QPointF firstPixel;
                QPointF secondPixel;
                const math::Vector3 firstOffsetWorld =
                    (ringXWorld * math::Cos(angle1) + ringYWorld * math::Sin(angle1)) * radiusWorld;
                const math::Vector3 secondOffsetWorld =
                    (ringXWorld * math::Cos(angle2) + ringYWorld * math::Sin(angle2)) * radiusWorld;
                if (project(meshToWorld.Translation + firstOffsetWorld, firstPixel) == true &&
                    project(meshToWorld.Translation + secondOffsetWorld, secondPixel) == true)
                {
                    // The half of the ring farther along the view direction than the pivot is behind the object.
                    const bool isBack = math::Dot(firstOffsetWorld + secondOffsetWorld, forwardWorld) > 0;
                    if (mHandles.TryAdd({QLineF(firstPixel, secondPixel), axis, isBack}) == false)
                    {
                        mHandles.Clear();
                        return;
                    }
                }
            }
        }
    }
    if (mTool == Tool::Move)
    {
        buildPlaneHandles(axisUnitsPixel, hasAxisUnits, forwardWorld);
    }
    mHasUniformHandle = mTool == Tool::Scale;
}
void ViewportObjectInteraction::buildPlaneHandles(const StaticArray<QPointF, AXIS_COUNT>& axisUnitsPixel,
                                                  const StaticArray<bool, AXIS_COUNT>& hasAxisUnits,
                                                  math::Vector3 forwardWorld)
{
    for (int32 normalAxis = 0; normalAxis < AXIS_COUNT; ++normalAxis)
    {
        const PlaneAxes axes = PLANE_AXES[static_cast<usize>(normalAxis)];
        const usize first = static_cast<usize>(axes.First);
        const usize second = static_cast<usize>(axes.Second);
        math::Vector3 normalWorld;
        if (hasAxisUnits[first] == false || hasAxisUnits[second] == false ||
            math::TryNormalize(math::Cross(mParentToWorld.Columns[axes.First], mParentToWorld.Columns[axes.Second]),
                               normalWorld) != math::MathStatus::Success)
        {
            continue;
        }
        // A plane seen edge-on cannot be dragged in, and two axes lying along each other leave no square to show.
        const QPointF firstPixel = axisUnitsPixel[first];
        const QPointF secondPixel = axisUnitsPixel[second];
        const float64 sine = math::Abs(firstPixel.x() * secondPixel.y() - firstPixel.y() * secondPixel.x());
        if (math::Abs(math::Dot(normalWorld, forwardWorld)) < MINIMUM_PLANE_FACING || sine < MINIMUM_PLANE_SINE)
        {
            continue;
        }
        PlaneHandle plane;
        plane.NormalAxis = normalAxis;
        plane.CornersPixel = {mPivotPixel + firstPixel * PLANE_INNER_PIXELS + secondPixel * PLANE_INNER_PIXELS,
                              mPivotPixel + firstPixel * PLANE_OUTER_PIXELS + secondPixel * PLANE_INNER_PIXELS,
                              mPivotPixel + firstPixel * PLANE_OUTER_PIXELS + secondPixel * PLANE_OUTER_PIXELS,
                              mPivotPixel + firstPixel * PLANE_INNER_PIXELS + secondPixel * PLANE_OUTER_PIXELS};
        // Admission is bounded by the three planes of the tool; TryAdd cannot fail.
        static_cast<void>(mPlaneHandles.TryAdd(plane));
    }
}
math::Vector3 ViewportObjectInteraction::getTerrainHandleMesh(int32 axis) const noexcept
{
    const float32 extent = mDragTarget.Kind == HandleKind::TerrainExtent && mDragTarget.Index == axis
                               ? mTerrainDragExtent
                           : axis == 0 ? mTerrainExtent.X
                                       : mTerrainExtent.Y;
    return axis == 0 ? math::Vector3{extent * 0.5F, mTerrainBaseElevation, 0}
                     : math::Vector3{0, mTerrainBaseElevation, extent * 0.5F};
}

ViewportObjectInteraction::HandleTarget ViewportObjectInteraction::pickTerrainHandle(QPointF positionPixel) const
{
    if (mCanEdit == false || mTerrainExtent.X <= 0)
    {
        return {};
    }
    const math::Affine3 meshToWorld = makeTransform(mPlacement);
    for (const int32 axis : {0, 2})
    {
        QPointF handlePixel;
        if (project(math::TransformPoint(meshToWorld, getTerrainHandleMesh(axis)), handlePixel) == true)
        {
            const QPointF deltaPixel = positionPixel - handlePixel;
            if (QPointF::dotProduct(deltaPixel, deltaPixel) <= HANDLE_HIT_PIXELS * HANDLE_HIT_PIXELS)
            {
                return {HandleKind::TerrainExtent, axis};
            }
        }
    }
    return {};
}

bool ViewportObjectInteraction::beginTerrainDrag(QPointF positionPixel)
{
    const math::Affine3 meshToWorld = makeTransform(mPlacement);
    mTerrainDragExtent = mDragTarget.Index == 0 ? mTerrainExtent.X : mTerrainExtent.Y;
    mDragPlaneOriginWorld = math::TransformPoint(meshToWorld, {0, mTerrainBaseElevation, 0});
    math::Ray3 pressRay;
    return math::TryNormalize(math::Cross(meshToWorld.Columns[0], meshToWorld.Columns[2]), mDragPlaneNormalWorld) ==
               math::MathStatus::Success &&
           TryMakeViewUnprojection(mWorldToClip, mCameraWorld, mDragUnprojection) == true &&
           TryMakePixelRay(mDragUnprojection, mFramePixel, positionPixel, pressRay) == true &&
           TryIntersectPlane(pressRay, mDragPlaneOriginWorld, mDragPlaneNormalWorld, mDragPlaneStartWorld) == true;
}

void ViewportObjectInteraction::dragTerrainExtent(QPointF positionPixel)
{
    math::Ray3 rayWorld;
    math::Vector3 hitWorld;
    if (TryMakePixelRay(mDragUnprojection, mFramePixel, positionPixel, rayWorld) == false ||
        TryIntersectPlane(rayWorld, mDragPlaneOriginWorld, mDragPlaneNormalWorld, hitWorld) == false)
    {
        return;
    }
    const math::Vector3 axisWorld = makeTransform(mPlacement).Columns[mDragTarget.Index];
    const float32 delta = math::Dot(hitWorld - mDragPlaneStartWorld, axisWorld) / math::Dot(axisWorld, axisWorld);
    const float32 initial = mDragTarget.Index == 0 ? mTerrainExtent.X : mTerrainExtent.Y;
    const float32 extent = initial + 2 * delta;
    if (math::IsFinite(extent) == true && extent > 0)
    {
        mTerrainDragExtent = extent;
        Q_EMIT Changed();
    }
}

void ViewportObjectInteraction::appendTerrainFootprint(ViewportObjectOverlay& inoutOverlay) const
{
    if (mTerrainExtent.X <= 0)
    {
        return;
    }
    const math::Affine3 meshToWorld = makeTransform(IsDragging() == true ? mCandidate : mPlacement);
    const float32 halfWidth = getTerrainHandleMesh(0).X;
    const float32 halfDepth = getTerrainHandleMesh(2).Z;
    const float32 elevation = mTerrainBaseElevation;
    constexpr usize CORNER_COUNT = 4;
    constexpr int32 DASH_COUNT = 10;
    const StaticArray<math::Vector3, CORNER_COUNT> cornersMesh{{{-halfWidth, elevation, -halfDepth},
                                                                {halfWidth, elevation, -halfDepth},
                                                                {halfWidth, elevation, halfDepth},
                                                                {-halfWidth, elevation, halfDepth}}};
    for (usize corner = 0; corner < CORNER_COUNT; ++corner)
    {
        QLineF linePixel;
        const math::Vector3 firstWorld = math::TransformPoint(meshToWorld, cornersMesh[corner]);
        const math::Vector3 secondWorld = math::TransformPoint(meshToWorld, cornersMesh[(corner + 1) % CORNER_COUNT]);
        const SilhouetteSegment segment
        {
            .FirstClip = mWorldToClip * math::Vector4{firstWorld.X, firstWorld.Y, firstWorld.Z, 1},
            .SecondClip = mWorldToClip * math::Vector4{secondWorld.X, secondWorld.Y, secondWorld.Z, 1},
        };
        if (projectSegment(segment, linePixel) == false)
        {
            continue;
        }
        for (int32 dash = 0; dash < DASH_COUNT; ++dash)
        {
            const float64 start = static_cast<float64>(dash) / DASH_COUNT;
            const float64 end = (static_cast<float64>(dash) + 0.5) / DASH_COUNT;
            inoutOverlay.OutlineLinesPixel.Add(QLineF(linePixel.pointAt(start), linePixel.pointAt(end)));
        }
    }
    for (const int32 axis : {0, 2})
    {
        QPointF positionPixel;
        if (project(math::TransformPoint(meshToWorld, getTerrainHandleMesh(axis)), positionPixel) == false)
        {
            continue;
        }
        const HandleTarget target{HandleKind::TerrainExtent, axis};
        const QPointF offset(HANDLE_HIT_PIXELS * 0.5, HANDLE_HIT_PIXELS * 0.5);
        const QPointF topRight(offset.x(), -offset.y());
        ViewportHandleFill fill;
        fill.CornerCount = ViewportHandleFill::MAX_CORNERS;
        fill.CornersPixel = {positionPixel - offset,
                             positionPixel + topRight,
                             positionPixel + offset,
                             positionPixel - topRight};
        fill.Color = getHandleColour(target, axis, false);
        static_cast<void>(inoutOverlay.HandleFills.TryAdd(fill));
    }
}

void ViewportObjectInteraction::appendClimateOutlines(ViewportObjectOverlay& inoutOverlay) const
{
    constexpr usize CORNER_COUNT = 4;
    constexpr int32 DASH_COUNT = 24;
    appendLines(mClimateWindLinesWorld, math::Affine3::Identity(), inoutOverlay);
    QList<ClimateOutline> outlines = mClimateOutlines;
    outlines.append(mMapAreaOutlines);
    for (const ClimateOutline& outline : outlines)
    {
        const StaticArray<math::Vector3, CORNER_COUNT> cornersWorld{{{outline.MinimumX, 0, outline.MinimumZ},
                                                                     {outline.MaximumX, 0, outline.MinimumZ},
                                                                     {outline.MaximumX, 0, outline.MaximumZ},
                                                                     {outline.MinimumX, 0, outline.MaximumZ}}};
        for (usize corner = 0; corner < CORNER_COUNT; ++corner)
        {
            if (inoutOverlay.OutlineLinesPixel.GetSize() + DASH_COUNT > ViewportObjectOverlay::MAX_OUTLINE_LINES)
            {
                return;
            }
            const math::Vector3& firstWorld = cornersWorld[corner];
            const math::Vector3& secondWorld = cornersWorld[(corner + 1) % CORNER_COUNT];
            const SilhouetteSegment segment
            {
                .FirstClip = mWorldToClip * math::Vector4{firstWorld.X, firstWorld.Y, firstWorld.Z, 1},
                .SecondClip = mWorldToClip * math::Vector4{secondWorld.X, secondWorld.Y, secondWorld.Z, 1},
            };
            QLineF linePixel;
            if (projectSegment(segment, linePixel) == false)
            {
                continue;
            }
            for (int32 dash = 0; dash < DASH_COUNT; ++dash)
            {
                const float64 start = static_cast<float64>(dash) / DASH_COUNT;
                const float64 end = (static_cast<float64>(dash) + 0.5) / DASH_COUNT;
                inoutOverlay.OutlineLinesPixel.Add(QLineF(linePixel.pointAt(start), linePixel.pointAt(end)));
            }
        }
    }
}

bool ViewportObjectInteraction::isProbeVolumeLayout() const noexcept
{
    return mProbeVolume.Layout == GiProbeLayout::Volume;
}

void ViewportObjectInteraction::getShownProbeVolume(math::Aabb3& outBoxWorld, rr::GiProbeGrid& outGrid) const
{
    outBoxWorld = ComputeWorldGiProbeVolumeBounds(mProbeVolume);
    outGrid = mProbeGrid;
    if (mDragTarget.Kind == HandleKind::ProbeFace || mDragTarget.Kind == HandleKind::ProbeSpacing)
    {
        outGrid = mProbeDragGrid;
        const bool isBoxResize =
            mDragTarget.Kind == HandleKind::ProbeFace && (isProbeVolumeLayout() == true || mProbeDragSizeMetres > 0);
        outBoxWorld = isBoxResize == true ? mProbeDragBoxWorld : ComputeWorldGiProbeBounds(outGrid);
        return;
    }
    if (mDragTarget.IsValid() == false || (mTool != Tool::Move && mTool != Tool::Scale))
    {
        return;
    }
    const math::Vector3 originWorld = WorldDocument::MakeSceneMeshToParent(mCandidate).Translation;
    if (isProbeVolumeLayout() == false)
    {
        outGrid.OriginWorld = originWorld;
        outBoxWorld = ComputeWorldGiProbeBounds(outGrid);
        return;
    }
    const QJsonArray scale = mCandidate.value(QStringLiteral("scale")).toArray();
    const math::Vector3 sizeWorld{static_cast<float32>(scale[0].toDouble()),
                                  static_cast<float32>(scale[1].toDouble()),
                                  static_cast<float32>(scale[2].toDouble())};
    GiProbeCounts requiredCounts{};
    outGrid = ComputeGiProbeGridForVolume(originWorld, sizeWorld, mProbeGrid.Spacing, requiredCounts);
    outBoxWorld = {originWorld, originWorld + sizeWorld};
}

bool ViewportObjectInteraction::projectProbeFace(const math::Aabb3& boxWorld,
                                                 float32 spacing,
                                                 int32 face,
                                                 QPointF& outPositionPixel) const
{
    const math::Vector3 centerWorld = ComputeProbeFaceWorld(boxWorld, face);
    const int32 axis = face % AXIS_COUNT;
    const float32 towardCenter = face >= AXIS_COUNT ? spacing : -spacing;
    QPointF centerPixel;
    QPointF inwardPixel;
    if (project(centerWorld, centerPixel) == false || mFramePixel.contains(centerPixel) == false ||
        project(centerWorld + WORLD_AXES.Columns[axis] * towardCenter, inwardPixel) == false ||
        QLineF(centerPixel, inwardPixel).length() < MINIMUM_PROBE_FACE_MOTION_PIXELS)
    {
        return false;
    }
    outPositionPixel = centerPixel;
    return true;
}

bool ViewportObjectInteraction::canEditProbeVolume() const noexcept
{
    return mCanEdit == true && mProbeGrid.Counts[0] != 0 && (mTool == Tool::Move || mTool == Tool::Scale);
}

bool ViewportObjectInteraction::projectProbeScaleHandle(const math::Aabb3& boxWorld, QPointF& outPositionPixel) const
{
    return project((boxWorld.Min + boxWorld.Max) * 0.5F, outPositionPixel) == true &&
           mFramePixel.contains(outPositionPixel) == true;
}

ViewportObjectInteraction::HandleTarget ViewportObjectInteraction::pickProbeHandle(QPointF positionPixel) const
{
    HandleTarget target;
    if (canEditProbeVolume() == false)
    {
        return target;
    }
    const math::Aabb3 boxWorld = ComputeWorldGiProbeVolumeBounds(mProbeVolume);
    QPointF scaleHandlePixel;
    if (mTool == Tool::Scale && isProbeVolumeLayout() == false &&
        projectProbeScaleHandle(boxWorld, scaleHandlePixel) == true &&
        IsWithinUniformHandle(positionPixel, scaleHandlePixel) == true)
    {
        return {HandleKind::ProbeSpacing, 0};
    }
    float64 nearest = HANDLE_HIT_PIXELS * HANDLE_HIT_PIXELS;
    for (int32 face = 0; face < ViewportObjectOverlay::PROBE_FACE_HANDLES; ++face)
    {
        QPointF handlePixel;
        if (projectProbeFace(boxWorld, mProbeGrid.Spacing, face, handlePixel) == true)
        {
            const QPointF deltaPixel = positionPixel - handlePixel;
            const float64 distance = QPointF::dotProduct(deltaPixel, deltaPixel);
            if (distance < nearest)
            {
                target = {HandleKind::ProbeFace, face};
                nearest = distance;
            }
        }
    }
    return target;
}

bool ViewportObjectInteraction::beginProbeFaceDrag(QPointF positionPixel)
{
    mProbeDragGrid = mProbeGrid;
    mProbeDragBoxWorld = ComputeWorldGiProbeVolumeBounds(mProbeVolume);
    mProbeDragSizeMetres = 0;
    mProbeDragFramePixel = mFramePixel;
    mDragPlaneOriginWorld = ComputeProbeFaceWorld(mProbeDragBoxWorld, mDragTarget.Index);
    const math::Vector3 axisWorld = WORLD_AXES.Columns[mDragTarget.Index % AXIS_COUNT];
    math::Ray3 pressRay;
    if (TryMakeViewUnprojection(mWorldToClip, mCameraWorld, mDragUnprojection) == false ||
        TryMakePixelRay(mDragUnprojection, mFramePixel, positionPixel, pressRay) == false)
    {
        return false;
    }
    // Keep the axis in the drag plane and face the press ray as directly as possible.
    const math::Vector3 normalWorld = pressRay.Direction - axisWorld * math::Dot(pressRay.Direction, axisWorld);
    return math::TryNormalize(normalWorld, mDragPlaneNormalWorld) == math::MathStatus::Success &&
           TryIntersectPlane(pressRay, mDragPlaneOriginWorld, mDragPlaneNormalWorld, mDragPlaneStartWorld) == true;
}

void ViewportObjectInteraction::dragProbeFace(QPointF positionPixel)
{
    math::Ray3 rayWorld;
    math::Vector3 hitWorld;
    if (TryMakePixelRay(mDragUnprojection, mProbeDragFramePixel, positionPixel, rayWorld) == false ||
        TryIntersectPlane(rayWorld, mDragPlaneOriginWorld, mDragPlaneNormalWorld, hitWorld) == false)
    {
        return;
    }
    const int32 axis = mDragTarget.Index % AXIS_COUNT;
    const bool isMinimumFace = mDragTarget.Index >= AXIS_COUNT;
    const math::Vector3 axisWorld = WORLD_AXES.Columns[axis];
    const float32 deltaMetres = math::Dot(hitWorld - mDragPlaneStartWorld, axisWorld);
    const float32 growthMetres = isMinimumFace == true ? -deltaMetres : deltaMetres;
    const float32 originalSize = math::Dot(mProbeVolume.SizeWorld, axisWorld);
    const float64 desiredSize = static_cast<float64>(originalSize) + static_cast<float64>(growthMetres);
    if (math::IsFinite(desiredSize) == false)
    {
        return;
    }
    const float32 originalCount = static_cast<float32>(mProbeGrid.Counts[axis]);
    const float32 desiredCount = originalCount + growthMetres / mProbeGrid.Spacing;
    const float32 maximumCount = static_cast<float32>(rr::MAX_GI_PROBE_AXIS_COUNT);
    const bool isBeyondCountLimit = desiredCount >= maximumCount + 0.5F;
    const float32 maximumSizeMetres = static_cast<float32>(MAX_GI_PROBE_VOLUME_SIZE_METRES);
    const bool shouldOfferVolumeLayout =
        isProbeVolumeLayout() == false && isBeyondCountLimit == true && mIsStandaloneProbeVolume == true &&
        mProbeVolume.SizeWorld.X <= maximumSizeMetres && mProbeVolume.SizeWorld.Y <= maximumSizeMetres &&
        mProbeVolume.SizeWorld.Z <= maximumSizeMetres && originalSize < maximumSizeMetres;
    if (isProbeVolumeLayout() == true || shouldOfferVolumeLayout == true)
    {
        const float64 sizeMetres = math::Clamp(ComputeSnap(desiredSize, PROBE_SIZE_SNAP_METRES),
                                               MIN_GI_PROBE_VOLUME_SIZE_METRES,
                                               MAX_GI_PROBE_VOLUME_SIZE_METRES);
        const math::Vector3 changeWorld = axisWorld * (static_cast<float32>(sizeMetres) - originalSize);
        const math::Vector3 sizeWorld = mProbeVolume.SizeWorld + changeWorld;
        const math::Vector3 originWorld =
            isMinimumFace == true ? mProbeGrid.OriginWorld - changeWorld : mProbeGrid.OriginWorld;
        GiProbeCounts requiredCounts{};
        const rr::GiProbeGrid candidate =
            ComputeGiProbeGridForVolume(originWorld, sizeWorld, mProbeGrid.Spacing, requiredCounts);
        if (rr::IsGiProbeGridValid(candidate) == false)
        {
            return;
        }
        mProbeDragBoxWorld = {originWorld, originWorld + sizeWorld};
        mProbeDragSizeMetres = sizeMetres;
        mProbeDragGrid = candidate;
        mReadoutAnchorPixel = positionPixel;
        mReadoutText =
            QStringLiteral("%1 · %2 m · %3 probes%4")
                .arg(QChar('X' + axis))
                .arg(sizeMetres, 0, 'f', PROBE_EXTENT_DECIMALS)
                .arg(candidate.Counts[axis])
                .arg(requiredCounts[axis] > candidate.Counts[axis] ? QStringLiteral(" (probe limit)") : QString());
        if (shouldOfferVolumeLayout == true)
        {
            mReadoutText += QStringLiteral(" · Release to switch layout");
        }
        Q_EMIT Changed();
        return;
    }
    // The clamped count is positive, so adding one half and flooring rounds it to the nearest whole count.
    const uint32 count =
        static_cast<uint32>(math::Floor(static_cast<float64>(math::Clamp(desiredCount, 2.F, maximumCount)) + 0.5));
    rr::GiProbeGrid candidate = mProbeGrid;
    candidate.Counts[axis] = count;
    if (isMinimumFace == true)
    {
        const float32 originOffsetMetres = (originalCount - static_cast<float32>(count)) * candidate.Spacing;
        candidate.OriginWorld = candidate.OriginWorld + axisWorld * originOffsetMetres;
    }
    if (rr::IsGiProbeGridValid(candidate) == false)
    {
        return;
    }
    mProbeDragSizeMetres = 0;
    mProbeDragGrid = candidate;
    mReadoutAnchorPixel = positionPixel;
    mReadoutText = QStringLiteral("%1 · %2 probes · %3 m")
                       .arg(QChar('X' + axis))
                       .arg(count)
                       .arg(static_cast<float64>(static_cast<float32>(count - 1) * candidate.Spacing),
                            0,
                            'f',
                            PROBE_EXTENT_DECIMALS);
    if (isBeyondCountLimit == true)
    {
        mReadoutText += candidate.Spacing < static_cast<float32>(rr::MAX_GI_PROBE_SPACING_METRES)
                            ? QStringLiteral(" · Increase Probe spacing")
                            : QStringLiteral(" · Probe limit at maximum spacing");
    }
    Q_EMIT Changed();
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the pointer position, then its motion since the press.
void ViewportObjectInteraction::dragProbeSpacing(QPointF positionPixel, QPointF deltaPixel, bool shouldSnap)
{
    const float64 originalSpacing = static_cast<float64>(mProbeGrid.Spacing);
    const float64 spacingMetres = math::Clamp(originalSpacing * ComputeUniformScaleFactor(deltaPixel, shouldSnap),
                                              rr::MIN_GI_PROBE_SPACING_METRES,
                                              rr::MAX_GI_PROBE_SPACING_METRES);
    rr::GiProbeGrid candidate = mProbeGrid;
    candidate.Spacing = static_cast<float32>(spacingMetres);
    if (rr::IsGiProbeGridValid(candidate) == false)
    {
        return;
    }
    mProbeDragGrid = candidate;
    mReadoutAnchorPixel = positionPixel;
    mReadoutText = FormatScaleReadout(GIZMO_READOUT_NO_AXIS, spacingMetres / originalSpacing) +
                   QStringLiteral(" · %1 m spacing").arg(spacingMetres, 0, 'f', PROBE_EXTENT_DECIMALS);
    Q_EMIT Changed();
}

void ViewportObjectInteraction::appendProbeVolume(ViewportObjectOverlay& inoutOverlay) const
{
    if (mProbeGrid.Counts[0] == 0)
    {
        return;
    }
    math::Aabb3 boxWorld;
    rr::GiProbeGrid grid;
    getShownProbeVolume(boxWorld, grid);
    appendBoxOutline(boxWorld, mWorldToClip, inoutOverlay);
    const bool isBoxResize = mDragTarget.Kind == HandleKind::ProbeFace && mProbeDragSizeMetres > 0;
    if ((isProbeVolumeLayout() == true || isBoxResize == true) && IsProbeGridApartFromBox(grid, boxWorld) == true)
    {
        // Show where the probes stop when the box is not a whole number of spacings or the limit is reached.
        appendBoxOutline(ComputeWorldGiProbeBounds(grid), mWorldToClip, inoutOverlay);
    }
    if (canEditProbeVolume() == false)
    {
        return;
    }
    for (int32 face = 0; face < ViewportObjectOverlay::PROBE_FACE_HANDLES; ++face)
    {
        QPointF handlePixel;
        if (projectProbeFace(boxWorld, grid.Spacing, face, handlePixel) == false)
        {
            continue;
        }
        const QPointF offset(PROBE_FACE_HALF_PIXELS, PROBE_FACE_HALF_PIXELS);
        const QPointF diagonal(offset.x(), -offset.y());
        const ViewportHandleFill::Corners corners{handlePixel - offset,
                                                  handlePixel + diagonal,
                                                  handlePixel + offset,
                                                  handlePixel - diagonal};
        const HandleTarget target{HandleKind::ProbeFace, face};
        inoutOverlay.HandleFills.Add(
            {GrowQuad(corners, CASING_GROWTH_PIXELS), ViewportHandleFill::MAX_CORNERS, RECEDE_COLOR});
        inoutOverlay.HandleFills.Add(
            {corners, ViewportHandleFill::MAX_CORNERS, getHandleColour(target, face % AXIS_COUNT, false)});
    }
    QPointF scaleHandlePixel;
    if (mTool == Tool::Scale && isProbeVolumeLayout() == false &&
        projectProbeScaleHandle(boxWorld, scaleHandlePixel) == true)
    {
        appendUniformGeometry({HandleKind::ProbeSpacing, 0}, scaleHandlePixel, inoutOverlay);
    }
}

ViewportObjectInteraction::HandleTarget ViewportObjectInteraction::pickHandle(QPointF positionPixel)
{
    const HandleTarget probeHandle = pickProbeHandle(positionPixel);
    if (probeHandle.IsValid() == true)
    {
        return probeHandle;
    }
    const HandleTarget terrain = pickTerrainHandle(positionPixel);
    if (terrain.IsValid() == true)
    {
        return terrain;
    }
    if (mHasUniformHandle == true && IsWithinUniformHandle(positionPixel, mPivotPixel) == true)
    {
        return {HandleKind::Uniform, 0};
    }
    float64 nearest = HANDLE_HIT_PIXELS * HANDLE_HIT_PIXELS;
    HandleTarget axisTarget;
    QPointF axisDirectionPixel;
    for (const HandleLine& handle : mHandles)
    {
        const float64 distance = ComputeViewportDistanceSquared(positionPixel, handle.Line);
        if (distance < nearest)
        {
            nearest = distance;
            axisTarget = {HandleKind::Axis, handle.Axis};
            axisDirectionPixel = handle.Line.p2() - handle.Line.p1();
        }
    }
    // The thin shaft keeps its own pixels, so a plane handle never hides the line it sits beside.
    const bool isOnShaft = axisTarget.IsValid() == true && nearest <= SHAFT_PRIORITY_PIXELS * SHAFT_PRIORITY_PIXELS;
    if (isOnShaft == false)
    {
        float64 nearestCentre = HANDLE_HIT_PIXELS * HANDLE_HIT_PIXELS * AXIS_COUNT;
        HandleTarget planeTarget;
        for (const PlaneHandle& plane : mPlaneHandles)
        {
            if (IsInsideQuad(positionPixel, GrowQuad(plane.CornersPixel, PLANE_HIT_MARGIN_PIXELS)) == true)
            {
                const QPointF centrePixel =
                    (plane.CornersPixel[0] + plane.CornersPixel[1] + plane.CornersPixel[2] + plane.CornersPixel[3]) *
                    0.25;
                const float64 distance = QPointF::dotProduct(positionPixel - centrePixel, positionPixel - centrePixel);
                if (distance < nearestCentre)
                {
                    nearestCentre = distance;
                    planeTarget = {HandleKind::Plane, plane.NormalAxis};
                }
            }
        }
        if (planeTarget.IsValid() == true)
        {
            return planeTarget;
        }
    }
    if (axisTarget.IsValid() == true)
    {
        mAxisPixel = axisDirectionPixel;
    }
    return axisTarget;
}
bool ViewportObjectInteraction::Hover(QPointF positionPixel, const QRectF& outerFramePixel)
{
    if (mTerrainBrushKey.isEmpty() == false)
    {
        return updateTerrainBrush(positionPixel, outerFramePixel);
    }
    HandleTarget target;
    const QRectF framePixel = resolveFrame(outerFramePixel);
    if (IsDragging() == false && mIsActive == true && framePixel.contains(positionPixel) == true)
    {
        mFramePixel = framePixel;
        if (describe(framePixel, mWorldToClip, mCameraWorld) == true)
        {
            buildHandles();
            target = pickHandle(positionPixel);
        }
    }
    if (IsDragging() == true || target == mHoverTarget)
    {
        return mHoverTarget.IsValid();
    }
    mHoverTarget = target;
    Q_EMIT Changed();
    return target.IsValid();
}
void ViewportObjectInteraction::ClearHover()
{
    if (mHoverTarget.IsValid() == true || mHasTerrainBrushHit == true)
    {
        mHoverTarget = {};
        mHasTerrainBrushHit = false;
        Q_EMIT Changed();
    }
}
bool ViewportObjectInteraction::beginPlaneDrag(QPointF positionPixel)
{
    const PlaneAxes axes = PLANE_AXES[static_cast<usize>(mDragTarget.Index)];
    mDragPlaneFirstAxis = axes.First;
    mDragPlaneSecondAxis = axes.Second;
    mDragPlaneOriginWorld = makeTransform(mPlacement).Translation;
    math::Ray3 pressRay;
    // The drag keeps the projection it was pressed with, as the axis drags keep their pixel scale.
    return math::TryNormalize(math::Cross(mParentToWorld.Columns[axes.First], mParentToWorld.Columns[axes.Second]),
                              mDragPlaneNormalWorld) == math::MathStatus::Success &&
           TryMakeViewUnprojection(mWorldToClip, mCameraWorld, mDragUnprojection) == true &&
           TryMakePixelRay(mDragUnprojection, mFramePixel, positionPixel, pressRay) == true &&
           TryIntersectPlane(pressRay, mDragPlaneOriginWorld, mDragPlaneNormalWorld, mDragPlaneStartWorld) == true;
}
void ViewportObjectInteraction::SetLightPickTargets(const QHash<uint64, QString>& targets)
{
    if (mLightPickTargets != targets)
    {
        mLightPickTargets = targets;
        Q_EMIT Changed();
    }
}

bool ViewportObjectInteraction::projectLightPickTarget(const rr::DirectLight& light, QPointF& outPositionPixel) const
{
    return mLightPickTargets.contains(light.SourceId) == true && project(light.Position, outPositionPixel) == true &&
           mFramePixel.contains(outPositionPixel) == true;
}

QString ViewportObjectInteraction::pickLightTarget(QPointF positionPixel) const
{
    const rr::LightSelection& lights = mPreviewOrNull->Scene().AuthoredLights;
    float64 nearestSquared = LIGHT_PICK_HALF_PIXELS * LIGHT_PICK_HALF_PIXELS;
    QString selected;
    for (usize index = 0; index < lights.Count; ++index)
    {
        const rr::DirectLight& light = lights.Lights[index];
        QPointF centerPixel;
        if (projectLightPickTarget(light, centerPixel) == true)
        {
            const QPointF offsetPixel = centerPixel - positionPixel;
            const float64 distanceSquared = QPointF::dotProduct(offsetPixel, offsetPixel);
            if (distanceSquared < nearestSquared)
            {
                nearestSquared = distanceSquared;
                selected = mLightPickTargets.value(light.SourceId);
            }
        }
    }
    return selected;
}

void ViewportObjectInteraction::appendLightPickMarkers(ViewportObjectOverlay& inoutOverlay) const
{
    const rr::LightSelection& lights = mPreviewOrNull->Scene().AuthoredLights;
    for (usize index = 0; index < lights.Count; ++index)
    {
        QPointF centerPixel;
        if (projectLightPickTarget(lights.Lights[index], centerPixel) == true)
        {
            const QPointF horizontal(LIGHT_PICK_HALF_PIXELS, 0);
            const QPointF vertical(0, LIGHT_PICK_HALF_PIXELS);
            inoutOverlay.OutlineLinesPixel.Add(QLineF(centerPixel - horizontal, centerPixel + horizontal));
            inoutOverlay.OutlineLinesPixel.Add(QLineF(centerPixel - vertical, centerPixel + vertical));
        }
    }
}

bool ViewportObjectInteraction::Press(QPointF positionPixel, const QRectF& outerFramePixel)
{
    const QRectF framePixel = resolveFrame(outerFramePixel);
    if (mIsActive == false || framePixel.contains(positionPixel) == false)
    {
        return false;
    }
    mHasRayProblem = false;
    if (mLightPickTargets.isEmpty() == false)
    {
        mFramePixel = framePixel;
        if (describe(framePixel, mWorldToClip, mCameraWorld) == true)
        {
            Q_EMIT SelectionRequested(pickLightTarget(positionPixel));
        }
        return true;
    }
    if (mTerrainBrushKey.isEmpty() == false)
    {
        // The brush owns the press even while sculpting is paused, so a click never falls through to selection.
        if (updateTerrainBrush(positionPixel, outerFramePixel) == false)
        {
            static_cast<void>(reportUnavailableRay(positionPixel, framePixel));
            return true;
        }
        if (mCanSculptTerrain == false)
        {
            Q_EMIT TerrainSculptRefused();
        }
        else if (mShouldPickTerrainHeight == true)
        {
            Q_EMIT TerrainPointPicked(mTerrainBrushHitMesh);
        }
        else
        {
            mTerrainStrokeFramePixel = outerFramePixel;
            mHasTerrainStrokeGap = false;
            mHasTerrainStrokeOverflowed = false;
            static_cast<void>(appendTerrainStrokePoint());
            Q_EMIT Changed();
            Q_EMIT TerrainStrokeChanged(mTerrainStroke);
        }
        return true;
    }
    mFramePixel = framePixel;
    if (describe(framePixel, mWorldToClip, mCameraWorld) == false)
    {
        return false;
    }
    QString boundary;
    if (mCanEdit == true && mStrip.IsActive() == true && mStrip.Press(*this, positionPixel, boundary) == true)
    {
        if (boundary.isEmpty() == false)
        {
            Q_EMIT BoundarySelected(boundary);
        }
        else if (mStrip.IsDragging() == false)
        {
            static_cast<void>(reportUnavailableRay(positionPixel, framePixel));
        }
        Q_EMIT Changed();
        return true;
    }
    buildHandles();
    const HandleTarget target = pickHandle(positionPixel);
    if (target.IsValid() == true)
    {
        if (mTool == Tool::Rotate && target.Kind == HandleKind::Axis &&
            QPointF::dotProduct(mAxisPixel, mAxisPixel) < MINIMUM_ROTATE_SEGMENT_PIXELS * MINIMUM_ROTATE_SEGMENT_PIXELS)
        {
            // Keep the selection when a picked arc collapses at the tip of an edge-on ring.
            return true;
        }
        mDragTarget = target;
        mHoverTarget = {};
        mCandidate = mPlacement;
        mPressPixel = positionPixel;
        mReadoutText.clear();
        mReadoutAnchorPixel = positionPixel;
        mPixelsPerUnit = 0;
        QPointF unitPixel;
        const math::Affine3 meshToWorld = makeTransform(mPlacement);
        mRotationDirection =
            math::Dot(math::Cross(meshToWorld.Columns[0], meshToWorld.Columns[1]), meshToWorld.Columns[2]) < 0 ? -1 : 1;
        if (target.Kind == HandleKind::ProbeSpacing)
        {
            mProbeDragGrid = mProbeGrid;
        }
        else if (target.Kind == HandleKind::ProbeFace)
        {
            if (beginProbeFaceDrag(positionPixel) == false)
            {
                Cancel();
                static_cast<void>(reportUnavailableRay(positionPixel, framePixel));
                return true;
            }
        }
        else if (target.Kind == HandleKind::TerrainExtent)
        {
            if (beginTerrainDrag(positionPixel) == false)
            {
                Cancel();
                static_cast<void>(reportUnavailableRay(positionPixel, framePixel));
                return true;
            }
        }
        else if (target.Kind == HandleKind::Plane && mTool == Tool::Move)
        {
            if (beginPlaneDrag(positionPixel) == false)
            {
                Cancel();
                static_cast<void>(reportUnavailableRay(positionPixel, framePixel));
                return true;
            }
        }
        else if (target.Kind == HandleKind::Axis && mTool == Tool::Move &&
                 project(meshToWorld.Translation + mParentToWorld.Columns[target.Index], unitPixel) == true)
        {
            mPixelsPerUnit = math::Sqrt(QPointF::dotProduct(unitPixel - mPivotPixel, unitPixel - mPivotPixel));
        }
        if (target.Kind == HandleKind::Axis && mTool == Tool::Move &&
            mPixelsPerUnit < static_cast<float64>(PROJECTION_EPSILON))
        {
            Cancel();
            return true;
        }
        Q_EMIT Changed();
        return true;
    }
    const QString picked = Pick(positionPixel, framePixel);
    // Without a ray nothing was tested, so the click must not clear the selection as empty space would.
    if (picked.isEmpty() == false || reportUnavailableRay(positionPixel, framePixel) == false)
    {
        Q_EMIT SelectionRequested(picked);
    }
    return true;
}
bool ViewportObjectInteraction::canMakePixelRay(QPointF positionPixel, const QRectF& framePixel) const
{
    math::Matrix4 worldToClip;
    math::Vector3 cameraWorld;
    ViewUnprojection unprojection;
    math::Ray3 rayWorld;
    // A view that cannot be described shows its own problem.
    return describe(framePixel, worldToClip, cameraWorld) == false ||
           (TryMakeViewUnprojection(worldToClip, cameraWorld, unprojection) == true &&
            TryMakePixelRay(unprojection, framePixel, positionPixel, rayWorld) == true);
}
bool ViewportObjectInteraction::reportUnavailableRay(QPointF positionPixel, const QRectF& framePixel)
{
    if (canMakePixelRay(positionPixel, framePixel) == true)
    {
        return false;
    }
    mHasRayProblem = true;
    mRayProblemPixel = positionPixel;
    Q_EMIT Changed();
    return true;
}
void ViewportObjectInteraction::RequestClearSelection()
{
    Q_EMIT SelectionRequested({});
}
void ViewportObjectInteraction::RequestFrameAt(QPointF positionPixel, const QRectF& framePixel)
{
    if (mTerrainBrushKey.isEmpty() == false || IsDragging() == true)
    {
        return;
    }
    const QString id = Pick(positionPixel, framePixel);
    if (id.isEmpty() == false)
    {
        Q_EMIT FrameRequested(id);
        return;
    }
    static_cast<void>(reportUnavailableRay(positionPixel, resolveFrame(framePixel)));
}
bool ViewportObjectInteraction::TryRequestFramePlayer()
{
    if (mHasPlayerSpawn == false)
    {
        return false;
    }
    Q_EMIT FrameRequested(mSelected);
    return true;
}
bool ViewportObjectInteraction::FrameProbeVolume() noexcept
{
    return mPreviewOrNull.isNull() == false && mProbeGrid.Counts[0] != 0 &&
           mPreviewOrNull->FrameBounds(ComputeWorldGiProbeVolumeBounds(mProbeVolume)) == true;
}

bool ViewportObjectInteraction::dragAxis(QPointF deltaPixel, bool shouldSnap, QJsonArray& inoutValues)
{
    const int32 axis = mDragTarget.Index;
    const float64 axisLength = math::Sqrt(QPointF::dotProduct(mAxisPixel, mAxisPixel));
    const float64 distancePixel = QPointF::dotProduct(deltaPixel, mAxisPixel) / axisLength;
    const float64 original = inoutValues[axis].toDouble();
    float64 value = original;
    if (mTool == Tool::Move)
    {
        float64 delta = distancePixel / mPixelsPerUnit;
        if (shouldSnap == true)
        {
            delta = ComputeSnap(delta, MOVE_SNAP_METRES);
        }
        value += delta;
        mReadoutText = FormatMoveReadout({axis, delta}, {});
    }
    else if (mTool == Tool::Rotate)
    {
        float64 delta = distancePixel / PIXELS_PER_DEGREE * mRotationDirection;
        if (shouldSnap == true)
        {
            delta = ComputeSnap(delta, ROTATE_SNAP_DEGREES);
        }
        value += delta;
        value -= static_cast<float64>(static_cast<int64>(value / DEGREES_PER_TURN)) * DEGREES_PER_TURN;
        mReadoutText = FormatRotateReadout(axis, delta);
    }
    else
    {
        float64 factor = 1 + distancePixel / HANDLE_PIXELS;
        if (shouldSnap == true)
        {
            factor = ComputeSnap(factor, SCALE_SNAP);
        }
        factor = math::Max(factor, MINIMUM_SCALE_FACTOR);
        value = original * factor;
        mReadoutText = FormatScaleReadout(axis, factor);
    }
    if (math::IsFinite(value) == false)
    {
        return false;
    }
    inoutValues[axis] = value;
    return true;
}
bool ViewportObjectInteraction::dragPlane(QPointF positionPixel, bool shouldSnap, QJsonArray& inoutValues)
{
    math::Ray3 ray;
    math::Vector3 hitWorld;
    if (TryMakePixelRay(mDragUnprojection, mFramePixel, positionPixel, ray) == false ||
        TryIntersectPlane(ray, mDragPlaneOriginWorld, mDragPlaneNormalWorld, hitWorld) == false)
    {
        return false;
    }
    // The pointer's travel in the plane, expressed in the parent-local axes the position is stored in.
    const math::Vector3 travelWorld = hitWorld - mDragPlaneStartWorld;
    const auto widen = [](math::Vector3 value) noexcept -> math::Vector3d {
        return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
    };
    const math::Vector3d firstWorld = widen(mParentToWorld.Columns[mDragPlaneFirstAxis]);
    const math::Vector3d secondWorld = widen(mParentToWorld.Columns[mDragPlaneSecondAxis]);
    const float64 firstFirst = math::Dot(firstWorld, firstWorld);
    const float64 firstSecond = math::Dot(firstWorld, secondWorld);
    const float64 secondSecond = math::Dot(secondWorld, secondWorld);
    const float64 firstTravel = math::Dot(firstWorld, widen(travelWorld));
    const float64 secondTravel = math::Dot(secondWorld, widen(travelWorld));
    // The Gram determinant scales with both squared lengths. Test the squared sine of the angle between
    // axes so a small orthogonal parent remains draggable. Zero-length axes also fail this comparison.
    const float64 lengthProductSquared = firstFirst * secondSecond;
    const float64 determinant = lengthProductSquared - firstSecond * firstSecond;
    if (determinant <= MINIMUM_BASIS_SINE_SQUARED * lengthProductSquared)
    {
        return false;
    }
    float64 firstDelta = (firstTravel * secondSecond - secondTravel * firstSecond) / determinant;
    float64 secondDelta = (secondTravel * firstFirst - firstTravel * firstSecond) / determinant;
    if (shouldSnap == true)
    {
        firstDelta = ComputeSnap(firstDelta, MOVE_SNAP_METRES);
        secondDelta = ComputeSnap(secondDelta, MOVE_SNAP_METRES);
    }
    const float64 firstValue = inoutValues[mDragPlaneFirstAxis].toDouble() + firstDelta;
    const float64 secondValue = inoutValues[mDragPlaneSecondAxis].toDouble() + secondDelta;
    if (math::IsFinite(firstValue) == false || math::IsFinite(secondValue) == false)
    {
        return false;
    }
    inoutValues[mDragPlaneFirstAxis] = firstValue;
    inoutValues[mDragPlaneSecondAxis] = secondValue;
    mReadoutText = FormatMoveReadout({mDragPlaneFirstAxis, firstDelta}, {mDragPlaneSecondAxis, secondDelta});
    return true;
}
bool ViewportObjectInteraction::dragUniform(QPointF deltaPixel, bool shouldSnap, QJsonArray& inoutValues)
{
    const float64 factor = math::Max(ComputeUniformScaleFactor(deltaPixel, shouldSnap), MINIMUM_SCALE_FACTOR);
    QJsonArray scaled = inoutValues;
    for (int32 axis = 0; axis < AXIS_COUNT; ++axis)
    {
        const float64 value = inoutValues[axis].toDouble() * factor;
        if (math::IsFinite(value) == false)
        {
            return false;
        }
        scaled[axis] = value;
    }
    inoutValues = foundation::Move(scaled);
    mReadoutText = FormatScaleReadout(GIZMO_READOUT_NO_AXIS, factor);
    return true;
}
bool ViewportObjectInteraction::Move(QPointF positionPixel, bool shouldSnap)
{
    if (mStrip.IsDragging() == true)
    {
        mStrip.Move(positionPixel);
        Q_EMIT Changed();
        return true;
    }
    if (mTerrainStroke.isEmpty() == false)
    {
        const bool hasHit = updateTerrainBrush(positionPixel, mTerrainStrokeFramePixel);
        if (hasHit == false)
        {
            // A dragged point waits at its last place on the terrain; a stroke cannot skip ground.
            mHasTerrainStrokeGap = mIsDraggingTerrainPoint == false;
        }
        else if (mHasTerrainStrokeGap == false && mHasTerrainStrokeOverflowed == false &&
                 appendTerrainStrokePoint() == true)
        {
            Q_EMIT TerrainStrokeChanged(mTerrainStroke);
        }
        return true;
    }
    if (IsDragging() == false)
    {
        return false;
    }
    const QPointF deltaPixel = positionPixel - mPressPixel;
    if (math::IsFinite(deltaPixel.x()) == false || math::IsFinite(deltaPixel.y()) == false ||
        math::Abs(deltaPixel.x()) > MAXIMUM_GESTURE_PIXELS || math::Abs(deltaPixel.y()) > MAXIMUM_GESTURE_PIXELS)
    {
        return true;
    }
    const QString key = mTool == Tool::Move     ? QStringLiteral("position")
                        : mTool == Tool::Rotate ? QStringLiteral("rotation")
                                                : QStringLiteral("scale");
    QJsonArray values = mPlacement.value(key).toArray();
    bool isValueUsable = false;
    switch (mDragTarget.Kind)
    {
        case HandleKind::ProbeSpacing:
            dragProbeSpacing(positionPixel, deltaPixel, shouldSnap);
            return true;
        case HandleKind::ProbeFace:
            dragProbeFace(positionPixel);
            return true;
        case HandleKind::TerrainExtent:
            dragTerrainExtent(positionPixel);
            return true;
        case HandleKind::Plane:
            isValueUsable = dragPlane(positionPixel, shouldSnap, values);
            break;
        case HandleKind::Uniform:
            isValueUsable = dragUniform(deltaPixel, shouldSnap, values);
            break;
        case HandleKind::Axis:
            isValueUsable = dragAxis(deltaPixel, shouldSnap, values);
            break;
    }
    if (isValueUsable == false)
    {
        return true;
    }
    mReadoutAnchorPixel = positionPixel;
    mCandidate = mPlacement;
    mCandidate.insert(key, values);
    Q_EMIT PlacementGestureChanged(mSelected, mCandidate);
    Q_EMIT Changed();
    return true;
}
bool ViewportObjectInteraction::Release()
{
    if (mStrip.IsDragging() == true)
    {
        const QJsonObject screen = mStrip.GetCandidate();
        mStrip.Cancel();
        Q_EMIT StripCommitted(mSelected, screen);
        Q_EMIT Changed();
        return true;
    }
    if (mTerrainStroke.isEmpty() == false)
    {
        const QJsonArray points = foundation::Move(mTerrainStroke);
        mTerrainStroke = {};
        if (mHasTerrainStrokeOverflowed == true)
        {
            Q_EMIT TerrainStrokeRejected(QStringLiteral("This stroke is too long. Split it into shorter strokes."));
        }
        else
        {
            Q_EMIT TerrainStrokeFinished(points);
        }
        Q_EMIT Changed();
        return true;
    }
    if (IsDragging() == false)
    {
        return false;
    }
    const HandleTarget target = mDragTarget;
    const QJsonObject candidate = mCandidate;
    mDragTarget = {};
    mReadoutText.clear();
    if (target.Kind == HandleKind::ProbeSpacing)
    {
        if (mProbeDragGrid.Spacing != mProbeGrid.Spacing)
        {
            Q_EMIT ProbeSpacingCommitted(mSelected, static_cast<float64>(mProbeDragGrid.Spacing));
        }
    }
    else if (target.Kind == HandleKind::ProbeFace)
    {
        const int32 axis = target.Index % AXIS_COUNT;
        const bool isMinimumFace = target.Index >= AXIS_COUNT;
        if (mProbeDragSizeMetres > 0)
        {
            const float32 originalSize = math::Dot(mProbeVolume.SizeWorld, WORLD_AXES.Columns[axis]);
            if (static_cast<float32>(mProbeDragSizeMetres) != originalSize)
            {
                Q_EMIT ProbeSizeCommitted(mSelected, axis, mProbeDragSizeMetres, isMinimumFace);
            }
        }
        else if (mProbeDragGrid.Counts[axis] != mProbeGrid.Counts[axis])
        {
            Q_EMIT ProbeFaceCommitted(mSelected, axis, mProbeDragGrid.Counts[axis], isMinimumFace);
        }
    }
    else if (target.Kind == HandleKind::TerrainExtent)
    {
        const float32 initial = target.Index == 0 ? mTerrainExtent.X : mTerrainExtent.Y;
        if (mTerrainDragExtent != initial)
        {
            Q_EMIT TerrainExtentCommitted(target.Index == 0 ? QStringLiteral("width") : QStringLiteral("depth"),
                                          static_cast<float64>(mTerrainDragExtent));
        }
    }
    else if (candidate != mPlacement)
    {
        Q_EMIT PlacementCommitted(mSelected, candidate);
    }
    Q_EMIT PlacementGestureChanged(mSelected, {});
    Q_EMIT Changed();
    return true;
}
void ViewportObjectInteraction::Cancel()
{
    if (mStrip.IsDragging() == true)
    {
        mStrip.Cancel();
        Q_EMIT Changed();
    }
    ClearHover();
    if (IsDragging() == true)
    {
        const bool hasTerrainStroke = mTerrainStroke.isEmpty() == false;
        mDragTarget = {};
        mTerrainStroke = {};
        mCandidate = {};
        mReadoutText.clear();
        Q_EMIT PlacementGestureChanged(mSelected, {});
        Q_EMIT Changed();
        if (hasTerrainStroke == true)
        {
            Q_EMIT TerrainStrokeCancelled();
        }
    }
}
void ViewportObjectInteraction::appendRayProblem(const QRectF& framePixel, ViewportObjectOverlay& inoutOverlay)
{
    // A later camera that can pick answers the message.
    if (mHasRayProblem == false || canMakePixelRay(mRayProblemPixel, framePixel) == true)
    {
        mHasRayProblem = false;
        return;
    }
    inoutOverlay.FramePixel = framePixel;
    inoutOverlay.ReadoutText = QStringLiteral("Cannot pick from this camera position. Press Home to frame all.");
    inoutOverlay.ReadoutAnchorPixel = mRayProblemPixel;
}
void ViewportObjectInteraction::BuildOverlay(const QRectF& outerFramePixel, ViewportObjectOverlay& outOverlay)
{
    mGpuOutline = {};
    buildOverlayGeometry(outerFramePixel, outOverlay);
    appendRayProblem(resolveFrame(outerFramePixel), outOverlay);
    if (mIsGpuOutlineEnabled == true && (mHasReportedGpuOutline == false || mGpuOutline != mGpuOutlineReported))
    {
        mHasReportedGpuOutline = true;
        mGpuOutlineReported = mGpuOutline;
        Q_EMIT GpuOutlineChanged();
    }
}
void ViewportObjectInteraction::SetGpuOutlineEnabled(bool isEnabled)
{
    if (isEnabled == mIsGpuOutlineEnabled)
    {
        return;
    }
    mIsGpuOutlineEnabled = isEnabled;
    // Report afresh on the next build, and redraw with or without the CPU silhouette.
    mHasReportedGpuOutline = false;
    Q_EMIT Changed();
}
bool ViewportObjectInteraction::TryGetGpuOutlineRequest(SelectionOutlineRequest& outRequest) const
{
    if (mIsGpuOutlineEnabled == false || mGpuOutline.Mesh < 0 || mPreviewOrNull.isNull() == true)
    {
        return false;
    }
    const RenderScene& scene = mPreviewOrNull->Scene();
    if (scene.Identity != mGpuOutline.SceneIdentity || mGpuOutline.Mesh >= scene.Meshes.size())
    {
        return false;
    }
    outRequest.SceneIdentity = mGpuOutline.SceneIdentity;
    outRequest.Mesh = mGpuOutline.Mesh;
    outRequest.PositionsMesh = GetRenderSceneMeshPositions(scene, mGpuOutline.Mesh);
    outRequest.Indices = GetRenderSceneMeshIndices(scene, mGpuOutline.Mesh);
    outRequest.MeshToWorld = mGpuOutline.MeshToWorld;
    outRequest.StrokeScale = mGpuOutline.StrokeScale;
    const auto toVector = [](QRgb color, float32 alpha) {
        return math::Vector4{static_cast<float32>(qRed(color)) / COLOR_CHANNEL_MAXIMUM,
                             static_cast<float32>(qGreen(color)) / COLOR_CHANNEL_MAXIMUM,
                             static_cast<float32>(qBlue(color)) / COLOR_CHANNEL_MAXIMUM,
                             alpha};
    };
    outRequest.OutlineColor = toVector(ViewportObjectOverlay::SELECTION_COLOR, 1);
    outRequest.CasingColor =
        toVector(ViewportObjectOverlay::CASING_COLOR,
                 static_cast<float32>(qAlpha(ViewportObjectOverlay::CASING_COLOR)) / COLOR_CHANNEL_MAXIMUM);
    outRequest.OutlineWidth = ViewportObjectOverlay::OUTLINE_WIDTH_PIXELS;
    outRequest.CasingWidth = ViewportObjectOverlay::CASING_WIDTH_PIXELS;
    return true;
}
void ViewportObjectInteraction::buildOverlayGeometry(const QRectF& outerFramePixel, ViewportObjectOverlay& outOverlay)
{
    LUDUS_PROFILE_SCOPE(EditorObjectOverlayBuild);
    outOverlay.OutlineLinesPixel.Clear();
    outOverlay.HandleStrokes.Clear();
    outOverlay.HandleFills.Clear();
    outOverlay.ReadoutText.clear();
    outOverlay.FramePixel = {};
    const QRectF framePixel = resolveFrame(outerFramePixel);
    if (mSelected.isEmpty() == true &&
        (mCameraFrustum.isEmpty() == false || mClimateOutlines.isEmpty() == false ||
         mMapAreaOutlines.isEmpty() == false) &&
        describe(framePixel, mWorldToClip, mCameraWorld) == true &&
        outOverlay.OutlineLinesPixel.TryEnsureCapacity(MAX_OUTLINE_LINES) == true)
    {
        // World overlays remain visible without a selection.
        mFramePixel = framePixel;
        outOverlay.FramePixel = framePixel;
        appendLines(mCameraFrustum, math::Affine3::Identity(), outOverlay);
        appendClimateOutlines(outOverlay);
        return;
    }
    if (describe(framePixel, mWorldToClip, mCameraWorld) == false || mSelected.isEmpty() == true ||
        outOverlay.OutlineLinesPixel.TryEnsureCapacity(MAX_OUTLINE_LINES) == false ||
        outOverlay.HandleStrokes.TryEnsureCapacity(MAX_HANDLE_STROKES) == false ||
        outOverlay.HandleFills.TryEnsureCapacity(ViewportObjectOverlay::MAX_HANDLE_FILLS) == false)
    {
        return;
    }
    mFramePixel = framePixel;
    outOverlay.FramePixel = framePixel;
    if (mLightPickTargets.isEmpty() == false)
    {
        appendLightPickMarkers(outOverlay);
        return;
    }
    if (mStrip.IsActive() == true && mPlacement.isEmpty() == false)
    {
        mStrip.Build(*this, outOverlay);
        return;
    }
    if (IsDragging() == true)
    {
        outOverlay.ReadoutText = mReadoutText;
        outOverlay.ReadoutAnchorPixel = mReadoutAnchorPixel;
    }
    appendPlayerOutline(outOverlay);
    const RenderScene& scene = mPreviewOrNull->Scene();
    bool hasHumanOutline = false;
    for (const PreviewObject& object : scene.Objects)
    {
        if (mTerrainExtent.X > 0 || object.Id != mSelected || object.Mesh < 0 || object.Mesh >= scene.Meshes.size())
        {
            continue;
        }
        if (object.IsHumanPart == true && hasHumanOutline == true)
        {
            // The skin comes first and spans the body, so it marks the human without tracing every strand of hair.
            continue;
        }
        hasHumanOutline = object.IsHumanPart;
        const math::Affine3 meshToWorld = mDragTarget.IsValid() == true
                                              ? makeTransform(mCandidate)
                                              : mPreviewOrNull->GetObjectPreviewTransform(object);
        if (mIsGpuOutlineEnabled == true)
        {
            mGpuOutline.SceneIdentity = scene.Identity;
            mGpuOutline.Mesh = object.Mesh;
            mGpuOutline.MeshToWorld = meshToWorld;
            mGpuOutline.StrokeScale = mImageSize.isEmpty() == false && framePixel.width() > 0
                                          ? static_cast<float32>(mImageSize.width() / framePixel.width())
                                          : 1;
            continue;
        }
        appendObjectOutline(object, meshToWorld, outOverlay);
    }
    appendAnalyticSurfaceOutline(outOverlay);
    if (mLuminaireHalfExtentWorld > 0 && mPlacement.isEmpty() == false &&
        outOverlay.OutlineLinesPixel.GetSize() + LUMINAIRE_OUTLINE_LINES <= MAX_OUTLINE_LINES)
    {
        // The panel square in the transform's XY plane and its emission along -Z, one half extent long.
        const math::Affine3 panelToWorld = makeTransform(mDragTarget.IsValid() == true ? mCandidate : mPlacement);
        const float32 halfExtent = mLuminaireHalfExtentWorld;
        const StaticArray<math::Vector3, LUMINAIRE_OUTLINE_CORNERS> cornersPanel{{{-halfExtent, -halfExtent, 0},
                                                                                  {halfExtent, -halfExtent, 0},
                                                                                  {halfExtent, halfExtent, 0},
                                                                                  {-halfExtent, halfExtent, 0}}};
        StaticArray<QPointF, LUMINAIRE_OUTLINE_CORNERS> cornersPixel{};
        bool isProjected = true;
        for (usize corner = 0; corner < LUMINAIRE_OUTLINE_CORNERS; ++corner)
        {
            isProjected = isProjected == true && project(math::TransformPoint(panelToWorld, cornersPanel[corner]),
                                                         cornersPixel[corner]) == true;
        }
        QPointF centerPixel;
        QPointF emissionPixel;
        if (isProjected == true && project(math::TransformPoint(panelToWorld, {0, 0, 0}), centerPixel) == true &&
            project(math::TransformPoint(panelToWorld, {0, 0, -halfExtent}), emissionPixel) == true)
        {
            for (usize corner = 0; corner < LUMINAIRE_OUTLINE_CORNERS; ++corner)
            {
                outOverlay.OutlineLinesPixel.Add(
                    QLineF(cornersPixel[corner], cornersPixel[(corner + 1) % LUMINAIRE_OUTLINE_CORNERS]));
            }
            // The two diagonals join opposite corners.
            for (usize corner = 0; corner < LUMINAIRE_OUTLINE_CORNERS / 2; ++corner)
            {
                outOverlay.OutlineLinesPixel.Add(
                    QLineF(cornersPixel[corner], cornersPixel[corner + LUMINAIRE_OUTLINE_CORNERS / 2]));
            }
            outOverlay.OutlineLinesPixel.Add(QLineF(centerPixel, emissionPixel));
        }
    }
    if (mMediumSizeBox.X > 0 && mPlacement.isEmpty() == false)
    {
        // The invisible medium box, turned and scaled by its Transform, follows a drag in progress.
        const math::Vector3 half = mMediumSizeBox * 0.5F;
        const math::Matrix4 boxToClip =
            mWorldToClip * math::ToMatrix4(makeTransform(mDragTarget.IsValid() == true ? mCandidate : mPlacement));
        appendBoxOutline({{-half.X, -half.Y, -half.Z}, half}, boxToClip, outOverlay);
    }
    buildHandles();
    for (const HandleLine& handle : mHandles)
    {
        appendHandleGeometry(handle, outOverlay);
    }
    for (const PlaneHandle& plane : mPlaneHandles)
    {
        appendPlaneGeometry(plane, outOverlay);
    }
    appendLines(mCameraFrustum, math::Affine3::Identity(), outOverlay);
    appendTerrainFootprint(outOverlay);
    appendClimateOutlines(outOverlay);
    appendTerrainProbe(outOverlay);
    appendTerrainLines(mTerrainCookedPagesKey, mTerrainCookedPageLinesMesh, outOverlay);
    appendTerrainLines(mTerrainWaterKey, mTerrainWaterLinesMesh, outOverlay);
    appendTerrainLines(mTerrainLandformKey, mTerrainLandformLinesMesh, outOverlay);
    appendTerrainLines(mTerrainRouteKey, mTerrainRouteLinesMesh, outOverlay);
    appendTerrainLines(mTerrainFoliageKey, mTerrainFoliageLinesMesh, outOverlay);
    appendTerrainBrush(outOverlay);
    appendProbeVolume(outOverlay);
    if (mHasUniformHandle == true)
    {
        // The centre handle takes the pivot's place, so the scale tool has one marker at its origin.
        appendUniformGeometry({HandleKind::Uniform, 0}, mPivotPixel, outOverlay);
    }
    else if (mHandles.IsEmpty() == false)
    {
        // The pivot marker shows where the transform acts; it stays above every shaft.
        ViewportHandleFill pivot;
        pivot.CornerCount = ViewportHandleFill::MAX_CORNERS;
        pivot.Color = PIVOT_COLOR;
        pivot.CornersPixel = {mPivotPixel + QPointF(-PIVOT_HALF_PIXELS, -PIVOT_HALF_PIXELS),
                              mPivotPixel + QPointF(PIVOT_HALF_PIXELS, -PIVOT_HALF_PIXELS),
                              mPivotPixel + QPointF(PIVOT_HALF_PIXELS, PIVOT_HALF_PIXELS),
                              mPivotPixel + QPointF(-PIVOT_HALF_PIXELS, PIVOT_HALF_PIXELS)};
        outOverlay.HandleFills.Add(pivot);
    }
}
void ViewportObjectInteraction::appendTerrainBrush(ViewportObjectOverlay& inoutOverlay) const
{
    if (mHasTerrainBrushHit == false)
    {
        return;
    }
    for (const PreviewObject& object : mPreviewOrNull->Scene().Objects)
    {
        if (object.Id != mTerrainBrushKey)
        {
            continue;
        }
        if (mShouldShowTerrainSlope == true && project(math::TransformPoint(object.Transform, mTerrainBrushHitMesh),
                                                       inoutOverlay.ReadoutAnchorPixel) == true)
        {
            inoutOverlay.ReadoutText =
                QStringLiteral("Slope %1°").arg(static_cast<float64>(mTerrainSlopeDegrees), 0, 'f', 1);
        }
        // Strokes weigh samples by horizontal distance, so the ring lies on the ground that far from the cursor.
        const math::Vector2 centreMesh{mTerrainBrushHitMesh.X, mTerrainBrushHitMesh.Z};
        const float32 radius = mTerrainBrushRadius;
        const RenderScene& scene = mPreviewOrNull->Scene();
        const TerrainSurfaceSampler sampler(object.Mesh >= 0 && object.Mesh < scene.Meshes.size()
                                                ? GetRenderSceneMeshPositions(scene, object.Mesh)
                                                : BorrowedView<const math::Vector3>{});
        const bool hasSurface = sampler.IsValid();
        const auto findRingPoint = [&](int32 segment, int32 segmentCount) -> math::Vector3 {
            const float32 angle = math::kTauF * static_cast<float32>(segment) / static_cast<float32>(segmentCount);
            const math::Vector2 pointMesh = centreMesh + math::Vector2{math::Cos(angle), math::Sin(angle)} * radius;
            return hasSurface == true ? sampler.Drape(pointMesh)
                                      : math::Vector3{pointMesh.X, mTerrainBrushHitMesh.Y, pointMesh.Y};
        };
        // One segment per terrain cell follows the relief; the bounds keep small rings round and large ones cheap.
        int32 segmentCount = MINIMUM_BRUSH_SEGMENTS;
        if (hasSurface == true)
        {
            const float64 cells = math::Ceil(static_cast<float64>(math::kTauF * radius / sampler.GetSpacing()));
            segmentCount = static_cast<int32>(math::Clamp(cells,
                                                          static_cast<float64>(MINIMUM_BRUSH_SEGMENTS),
                                                          static_cast<float64>(MAXIMUM_BRUSH_SEGMENTS)));
        }
        math::Vector3 previousMesh = findRingPoint(0, segmentCount);
        for (int32 segment = 1; segment <= segmentCount; ++segment)
        {
            const math::Vector3 nextMesh = findRingPoint(segment, segmentCount);
            QLineF linePixel;
            const math::Vector3 previousWorld = math::TransformPoint(object.Transform, previousMesh);
            const math::Vector3 nextWorld = math::TransformPoint(object.Transform, nextMesh);
            if (projectSegment({mWorldToClip * math::Vector4{previousWorld.X, previousWorld.Y, previousWorld.Z, 1},
                                mWorldToClip * math::Vector4{nextWorld.X, nextWorld.Y, nextWorld.Z, 1}},
                               linePixel) == true)
            {
                inoutOverlay.HandleStrokes.Add(
                    {linePixel, ViewportObjectOverlay::SELECTION_COLOR, ViewportObjectOverlay::OUTLINE_WIDTH_PIXELS});
            }
            previousMesh = nextMesh;
        }
        return;
    }
}
void ViewportObjectInteraction::appendTerrainProbe(ViewportObjectOverlay& inoutOverlay) const
{
    if (mTerrainProbe.Readout.isEmpty() == true)
    {
        return;
    }
    for (const PreviewObject& object : mPreviewOrNull->Scene().Objects)
    {
        if (object.Id != mTerrainCookedPagesKey)
        {
            continue;
        }
        QPointF anchor;
        if (project(math::TransformPoint(object.Transform, mTerrainProbe.AnchorMesh), anchor) == true)
        {
            if (inoutOverlay.ReadoutText.isEmpty() == true)
            {
                inoutOverlay.ReadoutAnchorPixel = anchor;
                inoutOverlay.ReadoutText = mTerrainProbe.Readout;
            }
            if (mTerrainProbe.HasNormal == true &&
                inoutOverlay.OutlineLinesPixel.GetSize() + PROBE_MARKER_LINES <= MAX_OUTLINE_LINES)
            {
                QPointF tip;
                if (project(math::TransformPoint(object.Transform, mTerrainProbe.NormalTipMesh), tip) == false)
                {
                    tip = anchor;
                }
                for (const QLineF& line : MakeProbeMarker(anchor, tip))
                {
                    inoutOverlay.OutlineLinesPixel.Add(line);
                }
            }
        }
        appendLines(mTerrainProbe.LinesMesh, object.Transform, inoutOverlay);
        return;
    }
}
void ViewportObjectInteraction::appendTerrainLines(const QString& key,
                                                   const QList<QList<math::Vector3>>& linesMesh,
                                                   ViewportObjectOverlay& inoutOverlay) const
{
    if (key.isEmpty() == true)
    {
        return;
    }
    for (const PreviewObject& object : mPreviewOrNull->Scene().Objects)
    {
        if (object.Id != key)
        {
            continue;
        }
        appendLines(linesMesh, object.Transform, inoutOverlay);
        return;
    }
}
void ViewportObjectInteraction::appendLines(const QList<QList<math::Vector3>>& lines,
                                            const math::Affine3& linesToWorld,
                                            ViewportObjectOverlay& inoutOverlay) const
{
    for (const QList<math::Vector3>& line : lines)
    {
        for (qsizetype point = 1; point < line.size(); ++point)
        {
            if (inoutOverlay.OutlineLinesPixel.GetSize() >= ViewportObjectOverlay::MAX_OUTLINE_LINES)
            {
                return;
            }
            const math::Vector3 firstWorld = math::TransformPoint(linesToWorld, line[point - 1]);
            const math::Vector3 secondWorld = math::TransformPoint(linesToWorld, line[point]);
            QLineF linePixel;
            if (projectSegment({mWorldToClip * math::Vector4{firstWorld.X, firstWorld.Y, firstWorld.Z, 1},
                                mWorldToClip * math::Vector4{secondWorld.X, secondWorld.Y, secondWorld.Z, 1}},
                               linePixel) == true)
            {
                inoutOverlay.OutlineLinesPixel.Add(linePixel);
            }
        }
    }
}
QRgb ViewportObjectInteraction::getHandleColour(HandleTarget target, int32 colourAxis, bool isBack) const
{
    const bool isEmphasized = target == (IsDragging() == true ? mDragTarget : mHoverTarget);
    const bool isReceding = IsDragging() == true && isEmphasized == false;
    QRgb color = AXIS_COLORS[static_cast<usize>(colourAxis)];
    if (isEmphasized == true)
    {
        color = MixColour(color, EMPHASIS_COLOR, EMPHASIS_PERCENT);
    }
    else if (isReceding == true)
    {
        color = MixColour(color, RECEDE_COLOR, RECEDE_AXES_PERCENT);
    }
    else if (isBack == true)
    {
        color = MixColour(color, RECEDE_COLOR, RECEDE_BACK_PERCENT);
    }
    else if (target.Kind == HandleKind::Plane)
    {
        // At rest a plane square is quieter than the axis it sits between.
        color = MixColour(color, RECEDE_COLOR, PLANE_REST_PERCENT);
    }
    return color;
}
void ViewportObjectInteraction::appendPlaneGeometry(const PlaneHandle& plane, ViewportObjectOverlay& inoutOverlay) const
{
    ViewportHandleFill casing;
    casing.CornerCount = ViewportHandleFill::MAX_CORNERS;
    casing.Color = RECEDE_COLOR;
    casing.CornersPixel = GrowQuad(plane.CornersPixel, CASING_GROWTH_PIXELS);
    ViewportHandleFill square;
    square.CornerCount = ViewportHandleFill::MAX_CORNERS;
    square.Color = getHandleColour({HandleKind::Plane, plane.NormalAxis}, plane.NormalAxis, false);
    square.CornersPixel = plane.CornersPixel;
    inoutOverlay.HandleFills.Add(casing);
    inoutOverlay.HandleFills.Add(square);
}
void ViewportObjectInteraction::appendUniformGeometry(HandleTarget target,
                                                      QPointF centerPixel,
                                                      ViewportObjectOverlay& inoutOverlay) const
{
    const bool isEmphasized = target == (IsDragging() == true ? mDragTarget : mHoverTarget);
    const QPointF halfPixel(CENTRE_HALF_PIXELS, CENTRE_HALF_PIXELS);
    ViewportHandleFill cube;
    cube.CornerCount = ViewportHandleFill::MAX_CORNERS;
    cube.Color = isEmphasized == true ? CENTRE_EMPHASIS_COLOR : CENTRE_COLOR;
    cube.CornersPixel = {centerPixel + QPointF(-halfPixel.x(), -halfPixel.y()),
                         centerPixel + QPointF(halfPixel.x(), -halfPixel.y()),
                         centerPixel + halfPixel,
                         centerPixel + QPointF(-halfPixel.x(), halfPixel.y())};
    ViewportHandleFill casing = cube;
    casing.Color = RECEDE_COLOR;
    casing.CornersPixel = GrowQuad(cube.CornersPixel, CASING_GROWTH_PIXELS);
    inoutOverlay.HandleFills.Add(casing);
    inoutOverlay.HandleFills.Add(cube);
}
void ViewportObjectInteraction::appendHandleGeometry(const HandleLine& handle,
                                                     ViewportObjectOverlay& inoutOverlay) const
{
    const HandleTarget target{HandleKind::Axis, handle.Axis};
    const bool isEmphasized = target == (IsDragging() == true ? mDragTarget : mHoverTarget);
    const QRgb color = getHandleColour(target, handle.Axis, handle.IsBack);
    const float32 widthPixels = static_cast<float32>(isEmphasized == true ? EMPHASIZED_HANDLE_WIDTH : HANDLE_WIDTH);
    inoutOverlay.HandleStrokes.Add({handle.Line, color, widthPixels});
    if (mTool == Tool::Rotate)
    {
        return;
    }
    const auto appendStroke = [&inoutOverlay, color](QPointF firstPixel, QPointF secondPixel) {
        inoutOverlay.HandleStrokes.Add({QLineF(firstPixel, secondPixel), color, 1});
    };
    // A move handle ends in an arrowhead and a scale handle in a cube, both solid so they read at 80 px.
    const QPointF tipPixel = handle.Line.p2();
    const QPointF directionPixel = tipPixel - handle.Line.p1();
    const float64 lengthPixels = math::Sqrt(QPointF::dotProduct(directionPixel, directionPixel));
    if (lengthPixels > 0)
    {
        const QPointF unitPixel = directionPixel / lengthPixels;
        const QPointF normalPixel(-unitPixel.y(), unitPixel.x());
        ViewportHandleFill head;
        head.Color = color;
        if (mTool == Tool::Move)
        {
            const QPointF basePixel = tipPixel - unitPixel * ARROW_LENGTH_PIXELS;
            head.CornerCount = ViewportHandleFill::TRIANGLE_CORNERS;
            head.CornersPixel = {tipPixel,
                                 basePixel + normalPixel * ARROW_HALF_WIDTH_PIXELS,
                                 basePixel - normalPixel * ARROW_HALF_WIDTH_PIXELS,
                                 tipPixel};
        }
        else
        {
            const QPointF alongPixel = unitPixel * CUBE_HALF_PIXELS;
            const QPointF acrossPixel = normalPixel * CUBE_HALF_PIXELS;
            head.CornerCount = ViewportHandleFill::MAX_CORNERS;
            head.CornersPixel = {tipPixel - alongPixel - acrossPixel,
                                 tipPixel + alongPixel - acrossPixel,
                                 tipPixel + alongPixel + acrossPixel,
                                 tipPixel - alongPixel + acrossPixel};
        }
        inoutOverlay.HandleFills.Add(head);
    }
    // Small stroke glyphs stay geometry in the native overlay, avoiding a full-frame text texture.
    const QPointF topLeftPixel = tipPixel + QPointF(LABEL_OFFSET, -GLYPH_HEIGHT_PIXELS);
    const QPointF topRightPixel = topLeftPixel + QPointF(GLYPH_WIDTH_PIXELS, 0);
    const QPointF bottomLeftPixel = topLeftPixel + QPointF(0, GLYPH_HEIGHT_PIXELS);
    const QPointF bottomRightPixel = topLeftPixel + QPointF(GLYPH_WIDTH_PIXELS, GLYPH_HEIGHT_PIXELS);
    if (handle.Axis == 0)
    {
        appendStroke(topLeftPixel, bottomRightPixel);
        appendStroke(topRightPixel, bottomLeftPixel);
    }
    else if (handle.Axis == 1)
    {
        const QPointF middlePixel = (topLeftPixel + bottomRightPixel) * 0.5;
        appendStroke(topLeftPixel, middlePixel);
        appendStroke(topRightPixel, middlePixel);
        appendStroke(middlePixel, (bottomLeftPixel + bottomRightPixel) * 0.5);
    }
    else
    {
        appendStroke(topLeftPixel, topRightPixel);
        appendStroke(topRightPixel, bottomLeftPixel);
        appendStroke(bottomLeftPixel, bottomRightPixel);
    }
}
void ViewportObjectInteraction::Paint(QPainter& inoutPainter, const QRectF& outerFramePixel)
{
    LUDUS_PROFILE_SCOPE(EditorObjectOverlayPaint);
    BuildOverlay(outerFramePixel, mPaintOverlay);
    PaintViewportObjectOverlay(inoutPainter, mPaintOverlay);
}
} // namespace ludus::editor
