// Orbit/fly qualification journey for the World viewport (issue 1662).
//
// Thanks to Colin Ware and Steven Osborne, "Exploration and Virtual Camera Control in Virtual Three
// Dimensional Environments", I3D '90, pp. 175-183 (https://scholars.unh.edu/ccom/915/). Their task
// comparison motivates replaying object inspection (frame, orbit to a hidden mark) and interior travel
// (fly through a doorway) as distinct tasks. Ludus replays them with its existing mouse, keyboard and
// trackpad controls rather than their six-degree-of-freedom controller. Fixture, observations and the
// human-trial protocol: docs/development/editor-workspace.md#orbit-and-fly-journey-qualification.

#include "internal/preview_viewport.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/viewport_object_interaction.h"
#include "internal/world_document.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/camera.hpp>
#include <ludus/graphics/renderer/renderer.hpp>

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFocusEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLayout>
#include <QMetaObject>
#include <QMouseEvent>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <QTreeWidget>
#include <QVector>
#include <QWheelEvent>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
namespace camera = gameplay::camera;
namespace rr = graphics::renderer;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::StaticArray;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

/// The fixture World, shipped with the live-edit sample so authors can open it for the human trials.
constexpr QLatin1StringView ROOM_WORLD_FILE{"navigation-room.world.json"};
/// Authoring files the fixture needs from the live-edit sample, besides the World itself.
constexpr usize ROOM_ASSET_COUNT = 4;
constexpr StaticArray<QLatin1StringView, ROOM_ASSET_COUNT> ROOM_ASSETS{
    QLatin1StringView{"world.schema.json"},
    QLatin1StringView{"render.preview.json"},
    QLatin1StringView{"cube.mesh.json"},
    QLatin1StringView{"ludus.png"},
};
constexpr QLatin1StringView CRATE_ID{"navigation.crate"};
constexpr QLatin1StringView CRATE_MARK_ID{"navigation.crate-mark"};
constexpr QLatin1StringView PLINTH_ID{"navigation.plinth"};
constexpr QLatin1StringView PLINTH_MARK_ID{"navigation.plinth-mark"};
constexpr QLatin1StringView DIVIDER_WEST_ID{"navigation.divider-west"};
constexpr QLatin1StringView DIVIDER_EAST_ID{"navigation.divider-east"};
constexpr QLatin1StringView LINTEL_ID{"navigation.lintel"};
constexpr QLatin1StringView FLOOR_ID{"navigation.floor"};
constexpr QLatin1StringView AUTHORED_CAMERA_ID{"navigation.camera"};
/// Objects the fixture extracts: floor, four walls, two divider halves, lintel, two props and their marks.
constexpr qsizetype ROOM_OBJECT_COUNT = 12;
/// Workspace size: a compact desktop window with the hierarchy beside the viewport.
constexpr int32 WORKSPACE_WIDTH = 1100;
constexpr int32 WORKSPACE_HEIGHT = 720;
/// The World loads and extracts its objects well within this.
constexpr int32 LOAD_TIMEOUT_MILLISECONDS = 30000;
/// A boosted flight through the doorway takes about two seconds; the deadline allows a loaded host.
constexpr int32 FLY_TIMEOUT_MILLISECONDS = 20000;
/// Pointer travel of one orbit drag event, in logical pixels (10 degrees at the default Look of 1x).
constexpr float32 ORBIT_STEP_PIXELS = 40;
/// Orbit events before giving up on finding a mark: one full turn at ORBIT_STEP_PIXELS.
constexpr int32 MAXIMUM_ORBIT_STEPS = 36;
/// Largest pointer travel of one aiming event, in logical pixels.
constexpr float32 LOOK_STEP_PIXELS = 40;
/// Aiming events before giving up on centring the doorway.
constexpr int32 MAXIMUM_LOOK_STEPS = 60;
/// Aim is complete when yaw and elevation are both within this of the doorway centre, in degrees.
constexpr float32 AIM_TOLERANCE_DEGREES = 1;
/// Mirrors EditorCameraController's LOOK_RADIANS_PER_PIXEL: 0.25 degrees per pixel at Look 1x.
constexpr float32 LOOK_DEGREES_PER_PIXEL = 0.25F;
/// Flight stops this far past the doorway plane, in metres.
constexpr float32 PAST_DOORWAY_METRES = 1.5F;
/// The first gesture from the authored camera: a short orbit drag, in logical pixels.
constexpr float32 FIRST_GESTURE_PIXELS = 4;
/// Qt's angle delta for one wheel notch, in eighths of a degree.
constexpr int32 WHEEL_NOTCH_ANGLE = 120;
/// Trackpad pixel delta PreviewViewport treats as one notch.
constexpr int32 TRACKPAD_NOTCH_PIXELS = 80;
/// Fly multiplier change of one forward wheel notch while flying (RenderPreview::FLY_SPEED_NOTCH_FACTOR).
constexpr float32 FLY_NOTCH_FACTOR = RenderPreview::FLY_SPEED_NOTCH_FACTOR;
/// Pivots agree within this after framing, orbit and dolly, in metres.
constexpr float32 PIVOT_TOLERANCE_METRES = 1e-3F;
/// Roll is retained within this through framing, orbit and flight, in degrees.
constexpr float32 ROLL_TOLERANCE_DEGREES = 0.05F;
/// The fixture's authored camera rolls well beyond this, in degrees.
constexpr float32 MINIMUM_AUTHORED_ROLL_DEGREES = 10;
/// Waiting after a cancellation shows that flight no longer advances, in milliseconds.
constexpr int32 CANCELLATION_SETTLE_MILLISECONDS = 120;
/// Ray-box direction components below this are parallel to a slab.
constexpr float32 PARALLEL_DIRECTION_EPSILON = 1e-9F;
/// Number of Cartesian axes and of corners of a box.
constexpr usize AXIS_COUNT = 3;
constexpr uint32 BOX_CORNER_COUNT = 8;

enum class InputDevice : uint8
{
    /// Wheel notches and the right button.
    Mouse,
    /// Two-finger pixel scrolling and Option-drag; a secondary (Control-) click arrives as the right button.
    Trackpad,
};

QString GetDeviceName(InputDevice device)
{
    return device == InputDevice::Mouse ? QStringLiteral("mouse") : QStringLiteral("trackpad");
}

QByteArray ReadFile(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void WriteFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

/// Copies the fixture World and its sample assets into root/authoring and returns the World path.
QString WriteRoomProject(const QString& root)
{
    const QDir authoring(QDir(root).filePath(QStringLiteral("authoring")));
    REQUIRE(QDir().mkpath(authoring.path()) == true);
    const QString source = QStringLiteral(":/samples/live-edit-game/authoring/");
    for (const QLatin1StringView name : ROOM_ASSETS)
    {
        WriteFile(authoring.filePath(name), ReadFile(source + name));
    }
    const QString world = authoring.filePath(ROOM_WORLD_FILE);
    WriteFile(world, ReadFile(source + ROOM_WORLD_FILE));
    return world;
}

math::Vector3 GetCenter(const math::Aabb3& boundsWorld)
{
    return (boundsWorld.Min + boundsWorld.Max) * 0.5F;
}

math::Vector3 ToVector3(math::Vector3d valueWorld)
{
    return {static_cast<float32>(valueWorld.X), static_cast<float32>(valueWorld.Y), static_cast<float32>(valueWorld.Z)};
}

StaticArray<float32, AXIS_COUNT> ToComponents(math::Vector3 value)
{
    return {value.X, value.Y, value.Z};
}

QJsonValue ToJson(float32 value)
{
    return static_cast<float64>(value);
}

QJsonArray ToJson(math::Vector3 value)
{
    return {ToJson(value.X), ToJson(value.Y), ToJson(value.Z)};
}

bool Contains(const math::Aabb3& boundsWorld, math::Vector3 pointWorld)
{
    const StaticArray<float32, AXIS_COUNT> point = ToComponents(pointWorld);
    const StaticArray<float32, AXIS_COUNT> minimum = ToComponents(boundsWorld.Min);
    const StaticArray<float32, AXIS_COUNT> maximum = ToComponents(boundsWorld.Max);
    for (usize axis = 0; axis < AXIS_COUNT; ++axis)
    {
        if (point[axis] <= minimum[axis] || point[axis] >= maximum[axis])
        {
            return false;
        }
    }
    return true;
}

/// Slab test: whether the segment from startWorld to endWorld passes through the box's interior.
bool IsSegmentBlocked(math::Vector3 startWorld, math::Vector3 endWorld, const math::Aabb3& boundsWorld)
{
    const StaticArray<float32, AXIS_COUNT> origin = ToComponents(startWorld);
    const StaticArray<float32, AXIS_COUNT> direction = ToComponents(endWorld - startWorld);
    const StaticArray<float32, AXIS_COUNT> minimum = ToComponents(boundsWorld.Min);
    const StaticArray<float32, AXIS_COUNT> maximum = ToComponents(boundsWorld.Max);
    float32 enter = 0;
    float32 leave = 1;
    for (usize axis = 0; axis < AXIS_COUNT; ++axis)
    {
        if (math::Abs(direction[axis]) < PARALLEL_DIRECTION_EPSILON)
        {
            if (origin[axis] <= minimum[axis] || origin[axis] >= maximum[axis])
            {
                return false;
            }
            continue;
        }
        const float32 first = (minimum[axis] - origin[axis]) / direction[axis];
        const float32 second = (maximum[axis] - origin[axis]) / direction[axis];
        enter = math::Max(enter, math::Min(first, second));
        leave = math::Min(leave, math::Max(first, second));
        if (enter >= leave)
        {
            return false;
        }
    }
    return true;
}

/// Bank of a camera: the elevation of its right axis above the horizontal plane, in degrees. Zero for a
/// level horizon; yaw about world up and pitch about the camera's right axis leave it unchanged.
float32 GetRollDegrees(const math::Quaternion& orientation)
{
    const math::Vector3 rightWorld = math::Rotate(orientation, {1, 0, 0});
    return math::RadiansToDegrees(
        math::Atan2(rightWorld.Y, math::Sqrt(rightWorld.X * rightWorld.X + rightWorld.Z * rightWorld.Z)));
}

float32 GetYawRadians(math::Vector3 directionWorld)
{
    return math::Atan2(-directionWorld.X, -directionWorld.Z);
}

float32 GetElevationRadians(math::Vector3 directionWorld)
{
    return math::Atan2(directionWorld.Y,
                       math::Sqrt(directionWorld.X * directionWorld.X + directionWorld.Z * directionWorld.Z));
}

/// Wraps an angle difference into [-pi, pi].
float32 WrapRadians(float32 angle)
{
    while (angle > math::kPiF)
    {
        angle -= 2 * math::kPiF;
    }
    while (angle < -math::kPiF)
    {
        angle += 2 * math::kPiF;
    }
    return angle;
}

/// The room's parts the journey aims at, inspects and must not fly through.
struct RoomGeometry final
{
    math::Aabb3 Crate;
    math::Aabb3 CrateMark;
    math::Aabb3 Plinth;
    math::Aabb3 PlinthMark;
    /// The open doorway: between the divider halves, from the floor to the lintel, across the divider.
    math::Aabb3 Doorway;
    /// Every extracted object, for line-of-sight tests.
    QVector<QPair<QString, math::Aabb3>> Objects;
    /// Divider halves and lintel: flying through one of these misses the doorway.
    QVector<math::Aabb3> Walls;
};

RoomGeometry ReadRoom(const RenderScene& scene)
{
    RoomGeometry room;
    for (const PreviewObject& object : scene.Objects)
    {
        math::Aabb3 boundsWorld;
        REQUIRE(scene.TryGetBounds(object.Id, boundsWorld) == true);
        room.Objects.append({object.Id, boundsWorld});
    }
    const auto getBounds = [&scene](QLatin1StringView id) {
        math::Aabb3 boundsWorld;
        REQUIRE(scene.TryGetBounds(id, boundsWorld) == true);
        return boundsWorld;
    };
    room.Crate = getBounds(CRATE_ID);
    room.CrateMark = getBounds(CRATE_MARK_ID);
    room.Plinth = getBounds(PLINTH_ID);
    room.PlinthMark = getBounds(PLINTH_MARK_ID);
    const math::Aabb3 west = getBounds(DIVIDER_WEST_ID);
    const math::Aabb3 east = getBounds(DIVIDER_EAST_ID);
    const math::Aabb3 lintel = getBounds(LINTEL_ID);
    const math::Aabb3 floor = getBounds(FLOOR_ID);
    room.Doorway.Min = {west.Max.X, floor.Max.Y, west.Min.Z};
    room.Doorway.Max = {east.Min.X, lintel.Min.Y, west.Max.Z};
    room.Walls = {west, east, lintel};
    return room;
}

/// Counts reversals of a signed input sequence, such as a drag that overshoots and comes back.
struct TurnaroundCounter final
{
    float32 Last = 0;
    int32 Count = 0;

    void Add(float32 value)
    {
        if (value == 0)
        {
            return;
        }
        if (Last != 0 && (value > 0) != (Last > 0))
        {
            ++Count;
        }
        Last = value;
    }
};

/// The workspace under test and the measurements of one device's journey.
struct Journey final
{
    WorldWorkspace& Workspace;
    PreviewViewport& Viewport;
    QTreeWidget& Entities;
    RenderPreview& Preview;
    const RoomGeometry& Room;
    InputDevice Device = InputDevice::Mouse;
    /// Input events sent in the current leg.
    int32 InputEvents = 0;
    /// Selection the author intends; a different one is an unintended mode switch.
    QString ExpectedSelection;
    /// Object tool when the journey started; a change is an unintended mode switch.
    ViewportObjectInteraction::Tool Tool = ViewportObjectInteraction::Tool::Select;
    /// Eye positions published while a flight runs.
    QVector<math::Vector3> FlightEyes;
    QJsonArray Legs;
};

/// A pointer displacement in logical pixels.
QPointF MakeOffset(float32 x, float32 y)
{
    return {static_cast<float64>(x), static_cast<float64>(y)};
}

QRectF GetFrame(PreviewViewport& inoutViewport)
{
    QLayout* layoutOrNull = inoutViewport.layout();
    REQUIRE(layoutOrNull != nullptr);
    REQUIRE(layoutOrNull->count() >= 2);
    return QRectF(layoutOrNull->itemAt(layoutOrNull->count() - 1)->geometry());
}

/// Whether pointWorld lies in front of the visible camera and inside the image frame.
bool IsInFrame(const Journey& journey, const QRectF& framePixel, math::Vector3 pointWorld)
{
    rr::ViewDescription view;
    QString error;
    REQUIRE(journey.Preview.DescribeView(static_cast<uint32>(framePixel.width()),
                                         static_cast<uint32>(framePixel.height()),
                                         view,
                                         error) == true);
    const math::Vector4 clip = view.WorldToClip * math::Vector4{pointWorld.X, pointWorld.Y, pointWorld.Z, 1};
    return clip.W > 0 && math::Abs(clip.X) < clip.W && math::Abs(clip.Y) < clip.W;
}

math::Vector3 GetEye(const Journey& journey)
{
    return ToVector3(journey.Preview.GetVisibleCameraSample().Pose.Position);
}

math::Vector3 GetPivot(const Journey& journey)
{
    PreviewStartView view;
    REQUIRE(journey.Preview.TryDescribeStartView(view) == true);
    return ToVector3(view.TargetWorld);
}

/// The selected object is framed: the orbit pivot is its centre and every corner of it is in the frame.
bool IsFramed(const Journey& journey, const QRectF& framePixel, const math::Aabb3& boundsWorld)
{
    if (math::Length(GetPivot(journey) - GetCenter(boundsWorld)) > PIVOT_TOLERANCE_METRES)
    {
        return false;
    }
    for (uint32 corner = 0; corner < BOX_CORNER_COUNT; ++corner)
    {
        const math::Vector3 cornerWorld{(corner & 1U) == 0 ? boundsWorld.Min.X : boundsWorld.Max.X,
                                        (corner & 2U) == 0 ? boundsWorld.Min.Y : boundsWorld.Max.Y,
                                        (corner & 4U) == 0 ? boundsWorld.Min.Z : boundsWorld.Max.Z};
        if (IsInFrame(journey, framePixel, cornerWorld) == false)
        {
            return false;
        }
    }
    return true;
}

/// A mark on the far side of its parent is identified: the eye is on the mark's side of the parent,
/// the mark is in the frame, and no other object blocks the line of sight to it.
bool IsMarkVisible(const Journey& journey,
                   const QRectF& framePixel,
                   QLatin1StringView markId,
                   const math::Aabb3& markWorld,
                   QLatin1StringView parentId,
                   const math::Aabb3& parentWorld)
{
    const math::Vector3 eyeWorld = GetEye(journey);
    const math::Vector3 markCenterWorld = GetCenter(markWorld);
    if (math::Dot(eyeWorld - markCenterWorld, markCenterWorld - GetCenter(parentWorld)) <= 0 ||
        IsInFrame(journey, framePixel, markCenterWorld) == false)
    {
        return false;
    }
    for (const QPair<QString, math::Aabb3>& object : journey.Room.Objects)
    {
        if (object.first != markId && object.first != parentId &&
            IsSegmentBlocked(eyeWorld, markCenterWorld, object.second) == true)
        {
            return false;
        }
    }
    return true;
}

void SendMouse(Journey& inoutJourney,
               QEvent::Type type,
               QPointF positionLocal,
               Qt::MouseButton button,
               Qt::MouseButtons buttons,
               Qt::KeyboardModifiers modifiers)
{
    QMouseEvent event(type,
                      positionLocal,
                      inoutJourney.Viewport.mapToGlobal(positionLocal),
                      button,
                      buttons,
                      modifiers);
    QApplication::sendEvent(&inoutJourney.Viewport, &event);
    ++inoutJourney.InputEvents;
}

/// One wheel notch on a mouse, or the equivalent two-finger pixel scroll on a trackpad.
void Scroll(Journey& inoutJourney, QPointF positionLocal, int32 notches, Qt::MouseButtons buttons)
{
    const QPoint pixels =
        inoutJourney.Device == InputDevice::Trackpad ? QPoint(0, notches * TRACKPAD_NOTCH_PIXELS) : QPoint();
    QWheelEvent event(positionLocal,
                      inoutJourney.Viewport.mapToGlobal(positionLocal),
                      pixels,
                      QPoint(0, notches * WHEEL_NOTCH_ANGLE),
                      buttons,
                      Qt::NoModifier,
                      Qt::NoScrollPhase,
                      false);
    QApplication::sendEvent(&inoutJourney.Viewport, &event);
    ++inoutJourney.InputEvents;
}

void PressKey(Journey& inoutJourney, Qt::Key key)
{
    QTest::keyPress(&inoutJourney.Viewport, key);
    ++inoutJourney.InputEvents;
}

void ReleaseKey(Journey& inoutJourney, Qt::Key key)
{
    QTest::keyRelease(&inoutJourney.Viewport, key);
    ++inoutJourney.InputEvents;
}

QString GetSelection(const Journey& journey)
{
    const QList<QTreeWidgetItem*> selected = journey.Entities.selectedItems();
    return selected.size() == 1 ? selected.first()->data(0, Qt::UserRole).toString() : QString();
}

/// Selection changes the author did not ask for, an object drag, an object tool change or a reattached
/// authored camera.
int32 CountUnintendedModeSwitches(const Journey& journey)
{
    ViewportObjectInteraction& interaction = journey.Viewport.GetObjectInteraction();
    int32 count = GetSelection(journey) != journey.ExpectedSelection ? 1 : 0;
    count += interaction.IsDragging() == true ? 1 : 0;
    count += interaction.GetTool() != journey.Tool ? 1 : 0;
    count += journey.Preview.Navigation().value(QStringLiteral("camera")).toString().isEmpty() == false ? 1 : 0;
    return count;
}

/// Corrective actions counted over one leg.
struct LegCorrections
{
    /// Explicit framing actions (F or a hierarchy double-click).
    int32 Reframes = 0;
    /// Reversals of the look direction while aiming.
    int32 Turnarounds = 0;
    /// Gestures repeated after a cancellation.
    int32 Recoveries = 0;
};

/// Appends the leg's measurements and resets the per-leg input count.
void RecordLeg(Journey& inoutJourney,
               const QString& name,
               bool isComplete,
               const LegCorrections& corrections,
               QJsonObject details = {})
{
    const camera::CameraSample& sample = inoutJourney.Preview.GetVisibleCameraSample();
    details.insert(QStringLiteral("leg"), name);
    details.insert(QStringLiteral("isComplete"), isComplete);
    details.insert(QStringLiteral("inputEvents"), inoutJourney.InputEvents);
    details.insert(QStringLiteral("reframes"), corrections.Reframes);
    details.insert(QStringLiteral("turnarounds"), corrections.Turnarounds);
    details.insert(QStringLiteral("recoveryGestures"), corrections.Recoveries);
    details.insert(QStringLiteral("unintendedModeSwitches"), CountUnintendedModeSwitches(inoutJourney));
    details.insert(QStringLiteral("eyeWorld"), ToJson(GetEye(inoutJourney)));
    details.insert(QStringLiteral("rollDegrees"), ToJson(GetRollDegrees(sample.Pose.Orientation)));
    details.insert(QStringLiteral("focusDistance"), ToJson(inoutJourney.Preview.GetFocusDistance()));
    inoutJourney.Legs.append(details);
    inoutJourney.InputEvents = 0;
}

QTreeWidgetItem* FindRow(QTreeWidget& inoutEntities, QLatin1StringView id)
{
    for (int32 row = 0; row < inoutEntities.topLevelItemCount(); ++row)
    {
        QTreeWidgetItem* itemOrNull = inoutEntities.topLevelItem(row);
        if (itemOrNull->data(0, Qt::UserRole).toString() == id)
        {
            return itemOrNull;
        }
    }
    FAIL("The fixture World lists every entity in its hierarchy.");
    return nullptr;
}

/// Selects an object by clicking its hierarchy row, then frames it with F (keyboard focus still in the
/// hierarchy) or by double-clicking the row.
void SelectAndFrame(Journey& inoutJourney, QLatin1StringView id, bool shouldDoubleClick)
{
    QTreeWidgetItem* rowOrNull = FindRow(inoutJourney.Entities, id);
    inoutJourney.Entities.scrollToItem(rowOrNull);
    const QPoint rowPixel = inoutJourney.Entities.visualItemRect(rowOrNull).center();
    QTest::mouseClick(inoutJourney.Entities.viewport(), Qt::LeftButton, Qt::NoModifier, rowPixel);
    ++inoutJourney.InputEvents;
    inoutJourney.ExpectedSelection = id;
    REQUIRE(GetSelection(inoutJourney) == id);
    if (shouldDoubleClick == true)
    {
        QTest::mouseDClick(inoutJourney.Entities.viewport(), Qt::LeftButton, Qt::NoModifier, rowPixel);
        QTest::mouseRelease(inoutJourney.Entities.viewport(), Qt::LeftButton, Qt::NoModifier, rowPixel);
    }
    else
    {
        QTest::keyClick(&inoutJourney.Entities, Qt::Key_F);
    }
    ++inoutJourney.InputEvents;
}

/// Option/Alt-drags horizontally around the framed object until its far-side mark is identified.
/// Returns the number of drag events, or -1 when a full turn does not reveal the mark.
int32 OrbitUntilMarkVisible(Journey& inoutJourney,
                            QLatin1StringView markId,
                            const math::Aabb3& markWorld,
                            QLatin1StringView parentId,
                            const math::Aabb3& parentWorld)
{
    const QRectF framePixel = GetFrame(inoutJourney.Viewport);
    QPointF pointer = framePixel.center();
    SendMouse(inoutJourney, QEvent::MouseButtonPress, pointer, Qt::LeftButton, Qt::LeftButton, Qt::AltModifier);
    int32 steps = -1;
    for (int32 step = 1; step <= MAXIMUM_ORBIT_STEPS; ++step)
    {
        pointer += MakeOffset(ORBIT_STEP_PIXELS, 0);
        SendMouse(inoutJourney, QEvent::MouseMove, pointer, Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
        if (IsMarkVisible(inoutJourney, framePixel, markId, markWorld, parentId, parentWorld) == true)
        {
            steps = step;
            break;
        }
    }
    SendMouse(inoutJourney, QEvent::MouseButtonRelease, pointer, Qt::LeftButton, Qt::NoButton, Qt::AltModifier);
    return steps;
}

/// Right-drags to centre the doorway, as an author aims before flying. Returns the number of drag
/// events, or -1 when the aim does not settle; outTurnarounds counts horizontal and vertical reversals.
int32 AimAtDoorway(Journey& inoutJourney, QPointF& inoutPointer, int32& outTurnarounds)
{
    const math::Vector3 targetWorld = GetCenter(inoutJourney.Room.Doorway);
    TurnaroundCounter horizontal;
    TurnaroundCounter vertical;
    int32 steps = -1;
    for (int32 step = 0; step <= MAXIMUM_LOOK_STEPS; ++step)
    {
        const math::Vector3 forwardWorld =
            math::Rotate(inoutJourney.Preview.GetVisibleCameraSample().Pose.Orientation, {0, 0, -1});
        const math::Vector3 desiredWorld = targetWorld - GetEye(inoutJourney);
        const float32 yawError =
            math::RadiansToDegrees(WrapRadians(GetYawRadians(desiredWorld) - GetYawRadians(forwardWorld)));
        const float32 elevationError =
            math::RadiansToDegrees(GetElevationRadians(desiredWorld) - GetElevationRadians(forwardWorld));
        if (math::Abs(yawError) < AIM_TOLERANCE_DEGREES && math::Abs(elevationError) < AIM_TOLERANCE_DEGREES)
        {
            steps = step;
            break;
        }
        // Horizontal motion yaws left for negative pixels; upward (negative) motion raises the view.
        const float32 deltaX = math::Clamp(-yawError / LOOK_DEGREES_PER_PIXEL, -LOOK_STEP_PIXELS, LOOK_STEP_PIXELS);
        const float32 deltaY =
            math::Clamp(-elevationError / LOOK_DEGREES_PER_PIXEL, -LOOK_STEP_PIXELS, LOOK_STEP_PIXELS);
        horizontal.Add(deltaX);
        vertical.Add(deltaY);
        inoutPointer += MakeOffset(deltaX, deltaY);
        SendMouse(inoutJourney, QEvent::MouseMove, inoutPointer, Qt::NoButton, Qt::RightButton, Qt::NoModifier);
    }
    outTurnarounds = horizontal.Count + vertical.Count;
    return steps;
}

/// Where the recorded flight crossed the doorway plane, and how often an eye sample was inside a wall.
struct DoorwayPassage final
{
    bool HasCrossed = false;
    bool IsThroughDoorway = false;
    int32 WallPenetrations = 0;
    math::Vector3 CrossingWorld;
};

DoorwayPassage DescribePassage(const Journey& journey)
{
    DoorwayPassage passage;
    const math::Aabb3& doorway = journey.Room.Doorway;
    const float32 planeZ = GetCenter(doorway).Z;
    for (qsizetype i = 0; i < journey.FlightEyes.size(); ++i)
    {
        const math::Vector3 eyeWorld = journey.FlightEyes[i];
        for (const math::Aabb3& wall : journey.Room.Walls)
        {
            passage.WallPenetrations += Contains(wall, eyeWorld) == true ? 1 : 0;
        }
        if (i == 0 || passage.HasCrossed == true)
        {
            continue;
        }
        const math::Vector3 previousWorld = journey.FlightEyes[i - 1];
        if ((previousWorld.Z - planeZ) * (eyeWorld.Z - planeZ) <= 0 && previousWorld.Z != eyeWorld.Z)
        {
            const float32 t = (planeZ - previousWorld.Z) / (eyeWorld.Z - previousWorld.Z);
            passage.HasCrossed = true;
            passage.CrossingWorld = previousWorld + (eyeWorld - previousWorld) * t;
            passage.IsThroughDoorway =
                passage.CrossingWorld.X > doorway.Min.X && passage.CrossingWorld.X < doorway.Max.X &&
                passage.CrossingWorld.Y > doorway.Min.Y && passage.CrossingWorld.Y < doorway.Max.Y;
        }
    }
    return passage;
}

/// Holds the right button, aims at the doorway, raises the fly speed one notch with the wheel, then
/// flies with Shift+W until the eye is past the doorway. shouldInterrupt loses focus during the aim and
/// recovers by pressing the right button again; shouldStopWithEscape ends the flight with Escape
/// instead of releasing the button.
void FlyThroughDoorway(Journey& inoutJourney, float32 directionZ, bool shouldInterrupt, bool shouldStopWithEscape)
{
    const QRectF framePixel = GetFrame(inoutJourney.Viewport);
    QPointF pointer = framePixel.center();
    int32 recoveries = 0;
    SendMouse(inoutJourney, QEvent::MouseButtonPress, pointer, Qt::RightButton, Qt::RightButton, Qt::NoModifier);
    if (shouldInterrupt == true)
    {
        // A look that starts the flight, then focus loss (a dialog, another window) cancels it.
        pointer += MakeOffset(LOOK_STEP_PIXELS, 0);
        SendMouse(inoutJourney, QEvent::MouseMove, pointer, Qt::NoButton, Qt::RightButton, Qt::NoModifier);
        QFocusEvent lostFocus(QEvent::FocusOut, Qt::ActiveWindowFocusReason);
        QApplication::sendEvent(&inoutJourney.Viewport, &lostFocus);
        const QJsonObject cancelled = inoutJourney.Preview.Navigation();
        pointer += MakeOffset(LOOK_STEP_PIXELS, 0);
        SendMouse(inoutJourney, QEvent::MouseMove, pointer, Qt::NoButton, Qt::RightButton, Qt::NoModifier);
        QTest::qWait(CANCELLATION_SETTLE_MILLISECONDS);
        // The held button no longer looks until the author presses it again.
        CHECK(inoutJourney.Preview.Navigation() == cancelled);
        SendMouse(inoutJourney, QEvent::MouseButtonRelease, pointer, Qt::RightButton, Qt::NoButton, Qt::NoModifier);
        SendMouse(inoutJourney, QEvent::MouseButtonPress, pointer, Qt::RightButton, Qt::RightButton, Qt::NoModifier);
        ++recoveries;
        CHECK(QApplication::focusWidget() == &inoutJourney.Viewport);
    }
    int32 turnarounds = 0;
    const int32 aimSteps = AimAtDoorway(inoutJourney, pointer, turnarounds);
    CHECK(aimSteps >= 0);
    // The wheel sets flight speed while the button is held; it does not dolly.
    const float32 flySpeed = inoutJourney.Preview.GetFlySpeed();
    const float32 focusDistance = inoutJourney.Preview.GetFocusDistance();
    const int32 notches = directionZ < 0 ? 1 : -1;
    Scroll(inoutJourney, pointer, notches, Qt::RightButton);
    CHECK(inoutJourney.Preview.GetFlySpeed() ==
          Catch::Approx(notches > 0 ? flySpeed * FLY_NOTCH_FACTOR : flySpeed / FLY_NOTCH_FACTOR));
    CHECK(inoutJourney.Preview.GetFocusDistance() == focusDistance);

    inoutJourney.FlightEyes = {GetEye(inoutJourney)};
    const QMetaObject::Connection sampling =
        QObject::connect(&inoutJourney.Preview, &RenderPreview::NavigationChanged, [&inoutJourney]() {
            inoutJourney.FlightEyes.append(GetEye(inoutJourney));
        });
    const float32 stopZ = GetCenter(inoutJourney.Room.Doorway).Z + directionZ * PAST_DOORWAY_METRES;
    PressKey(inoutJourney, Qt::Key_W);
    PressKey(inoutJourney, Qt::Key_Shift);
    const bool isPast = QTest::qWaitFor(
        [&inoutJourney, stopZ, directionZ]() { return (GetEye(inoutJourney).Z - stopZ) * directionZ > 0; },
        FLY_TIMEOUT_MILLISECONDS);
    if (shouldStopWithEscape == true)
    {
        PressKey(inoutJourney, Qt::Key_Escape);
        const math::Vector3 stoppedWorld = GetEye(inoutJourney);
        QTest::qWait(CANCELLATION_SETTLE_MILLISECONDS);
        // Escape stops flight while W is still held, and keeps the selection.
        CHECK(math::Length(GetEye(inoutJourney) - stoppedWorld) == 0);
        CHECK(GetSelection(inoutJourney) == inoutJourney.ExpectedSelection);
    }
    ReleaseKey(inoutJourney, Qt::Key_Shift);
    ReleaseKey(inoutJourney, Qt::Key_W);
    SendMouse(inoutJourney, QEvent::MouseButtonRelease, pointer, Qt::RightButton, Qt::NoButton, Qt::NoModifier);
    QObject::disconnect(sampling);
    CHECK(isPast == true);

    const DoorwayPassage passage = DescribePassage(inoutJourney);
    CHECK(passage.HasCrossed == true);
    CHECK(passage.IsThroughDoorway == true);
    CHECK(passage.WallPenetrations == 0);
    RecordLeg(inoutJourney,
              directionZ < 0 ? QStringLiteral("fly into the inner room") : QStringLiteral("fly back to the crate"),
              isPast == true && passage.IsThroughDoorway == true && passage.WallPenetrations == 0,
              LegCorrections{ .Reframes = 0, .Turnarounds = turnarounds, .Recoveries = recoveries },
              QJsonObject{
                  {QStringLiteral("aimSteps"), aimSteps},
                  {QStringLiteral("flightSamples"), inoutJourney.FlightEyes.size()},
                  {QStringLiteral("doorwayCrossingWorld"), ToJson(passage.CrossingWorld)},
                  {QStringLiteral("wallPenetrations"), passage.WallPenetrations},
                  {QStringLiteral("stoppedWith"),
                   shouldStopWithEscape == true ? QStringLiteral("Escape") : QStringLiteral("button release")},
              });
}

/// Frames an object and orbits to its far-side mark; shouldDolly scrolls in once before orbiting.
void InspectObject(Journey& inoutJourney,
                   QLatin1StringView id,
                   const math::Aabb3& objectWorld,
                   QLatin1StringView markId,
                   const math::Aabb3& markWorld,
                   bool shouldDoubleClick,
                   bool shouldDolly,
                   float32 authoredRoll)
{
    const QRectF framePixel = GetFrame(inoutJourney.Viewport);
    SelectAndFrame(inoutJourney, id, shouldDoubleClick);
    const bool isFramed = IsFramed(inoutJourney, framePixel, objectWorld);
    CHECK(isFramed == true);
    // Framing keeps the orientation, so the authored roll stays.
    CHECK(GetRollDegrees(inoutJourney.Preview.GetVisibleCameraSample().Pose.Orientation) ==
          Catch::Approx(authoredRoll).margin(ROLL_TOLERANCE_DEGREES));
    if (shouldDolly == true)
    {
        const float32 distance = inoutJourney.Preview.GetFocusDistance();
        Scroll(inoutJourney, framePixel.center(), 1, Qt::NoButton);
        CHECK(inoutJourney.Preview.GetFocusDistance() < distance);
    }
    const math::Vector3 pivotWorld = GetPivot(inoutJourney);
    const float32 distance = inoutJourney.Preview.GetFocusDistance();
    const int32 orbitSteps = OrbitUntilMarkVisible(inoutJourney, markId, markWorld, id, objectWorld);
    CHECK(orbitSteps > 0);
    // Orbit keeps the framed pivot and distance.
    CHECK(math::Length(GetPivot(inoutJourney) - pivotWorld) < PIVOT_TOLERANCE_METRES);
    CHECK(inoutJourney.Preview.GetFocusDistance() == Catch::Approx(distance));
    CHECK(GetRollDegrees(inoutJourney.Preview.GetVisibleCameraSample().Pose.Orientation) ==
          Catch::Approx(authoredRoll).margin(ROLL_TOLERANCE_DEGREES));
    RecordLeg(inoutJourney,
              QStringLiteral("inspect ") + id,
              isFramed == true && orbitSteps > 0,
              LegCorrections{ .Reframes = 1, .Turnarounds = 0, .Recoveries = 0 },
              QJsonObject{
                  {QStringLiteral("framedWith"),
                   shouldDoubleClick == true ? QStringLiteral("hierarchy double-click")
                                             : QStringLiteral("F with the hierarchy focused")},
                  {QStringLiteral("orbitSteps"), orbitSteps},
                  {QStringLiteral("orbitDegrees"),
                   ToJson(static_cast<float32>(orbitSteps) * ORBIT_STEP_PIXELS * LOOK_DEGREES_PER_PIXEL)},
              });
}

bool AreSamplesEqual(const camera::CameraSample& first, const camera::CameraSample& second)
{
    return first.Pose.Position == second.Pose.Position && first.Pose.Orientation == second.Pose.Orientation &&
           first.Lens.Projection == second.Lens.Projection && first.Lens.VerticalFov == second.Lens.VerticalFov &&
           first.Lens.NearPlane == second.Lens.NearPlane && first.Lens.FarPlane == second.Lens.FarPlane;
}

void SelectViewThrough(WorldWorkspace& inoutWorkspace, QLatin1StringView cameraId)
{
    QComboBox* camerasOrNull = inoutWorkspace.findChild<QComboBox*>(QStringLiteral("worldPreviewCamera"));
    REQUIRE(camerasOrNull != nullptr);
    const int32 index = camerasOrNull->findData(QString(cameraId));
    REQUIRE(index >= 0);
    camerasOrNull->setCurrentIndex(index);
}
} // namespace

TEST_CASE("Orbit and fly journey inspects two marked objects through a doorway without editing the World",
          "[editor][navigation][journey]")
{
    // Look and fly capture the pointer on a shown viewport and, on Windows and X11, warp the native cursor back to
    // its centre after every step (PreviewViewport::beginFlyNavigation). The resulting native moves would mix with
    // this journey's injected events, as viewport_navigation_tests.cpp's hidden look fixture explains; batch
    // 47720748770's Windows Editor job saw both look and the later orbit go astray. Run the journey where the
    // viewport does not warp the pointer.
    const QString platformName = QApplication::platformName();
    if (platformName == QStringLiteral("windows") || platformName == QStringLiteral("xcb"))
    {
        SKIP("The viewport warps the native pointer on this platform; injected journey input would mix with it");
    }
    const InputDevice device = GENERATE(InputDevice::Mouse, InputDevice::Trackpad);
    CAPTURE(GetDeviceName(device).toStdString());
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString worldPath = WriteRoomProject(root);
    const QByteArray savedBytes = ReadFile(worldPath);

    WorldWorkspace workspace;
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Open(worldPath) == true);
    workspace.resize(WORKSPACE_WIDTH, WORKSPACE_HEIGHT);
    workspace.show();
    // Navigation is exercised with Properties hidden: nothing below may need the inspector.
    QWidget* propertiesOrNull = workspace.findChild<QWidget*>(QStringLiteral("worldProperties"));
    REQUIRE(propertiesOrNull != nullptr);
    propertiesOrNull->hide();
    workspace.activateWindow();
    QApplication::processEvents();
    RenderPreview& preview = workspace.GetRenderPreview();
    REQUIRE(QTest::qWaitFor(
                [&preview]() {
                    return preview.Scene().Objects.size() == ROOM_OBJECT_COUNT && preview.Scene().Cameras.size() == 1;
                },
                LOAD_TIMEOUT_MILLISECONDS) == true);
    PreviewViewport* viewportOrNull = workspace.findChild<PreviewViewport*>(QStringLiteral("worldViewport"));
    QTreeWidget* entitiesOrNull = workspace.findChild<QTreeWidget*>(QStringLiteral("worldEntities"));
    REQUIRE(viewportOrNull != nullptr);
    REQUIRE(entitiesOrNull != nullptr);
    // Admit object input without a GPU frame, so selection and tools own their gestures as in the editor.
    viewportOrNull->GetObjectInteraction().SetActive(true);
    const RoomGeometry room = ReadRoom(preview.Scene());
    REQUIRE(preview.Scene().Cameras[0].Id == AUTHORED_CAMERA_ID);
    const camera::CameraSample authored = preview.Scene().Cameras[0].Sample;
    const float32 authoredRoll = GetRollDegrees(authored.Pose.Orientation);
    REQUIRE(math::Abs(authoredRoll) > MINIMUM_AUTHORED_ROLL_DEGREES);

    const QJsonObject draft = workspace.Document().Draft();
    const WorldDocument::History& history = workspace.Document().GetHistory();
    const usize historyCount = history.GetCount();
    const usize historyCursor = history.GetCursor();
    const uint64 historyRevision = history.Revision();

    Journey journey
    {
        .Workspace = workspace,
        .Viewport = *viewportOrNull,
        .Entities = *entitiesOrNull,
        .Preview = preview,
        .Room = room,
        .Device = device,
        .InputEvents = 0,
        .ExpectedSelection = {},
        .Tool = viewportOrNull->GetObjectInteraction().GetTool(),
        .FlightEyes = {},
        .Legs = {},
    };

    // The standard hint names every control the journey uses; record what it leaves out.
    QToolButton* hintOrNull = viewportOrNull->findChild<QToolButton*>(QStringLiteral("viewportNavigationHint"));
    REQUIRE(hintOrNull != nullptr);
    REQUIRE(hintOrNull->defaultAction() != nullptr);
    const QString hint = hintOrNull->defaultAction()->toolTip();
    for (const QString& control : {QStringLiteral("-drag: orbit"),
                                   QStringLiteral("Scroll"),
                                   QStringLiteral("right mouse"),
                                   QStringLiteral("WASD"),
                                   QStringLiteral("F frames the selection")})
    {
        CAPTURE(control.toStdString(), hint.toStdString());
        CHECK(hint.contains(control) == true);
    }

    // View through the rolled authored camera; neither a zero-motion press nor a selection detaches it.
    SelectViewThrough(workspace, AUTHORED_CAMERA_ID);
    REQUIRE(preview.Navigation().value(QStringLiteral("camera")).toString() == AUTHORED_CAMERA_ID);
    CHECK(AreSamplesEqual(preview.GetVisibleCameraSample(), authored) == true);
    const QRectF framePixel = GetFrame(*viewportOrNull);
    const QJsonObject attached = preview.Navigation();
    SendMouse(journey, QEvent::MouseButtonPress, framePixel.center(), Qt::LeftButton, Qt::LeftButton, Qt::AltModifier);
    SendMouse(journey, QEvent::MouseButtonRelease, framePixel.center(), Qt::LeftButton, Qt::NoButton, Qt::AltModifier);
    CHECK(preview.Navigation() == attached);
    CHECK(QApplication::focusWidget() == viewportOrNull);

    // The first nonzero gesture orbits about the authored camera's own focus, without a jump.
    const float32 attachedDistance = preview.GetFocusDistance();
    SendMouse(journey, QEvent::MouseButtonPress, framePixel.center(), Qt::LeftButton, Qt::LeftButton, Qt::AltModifier);
    SendMouse(journey,
              QEvent::MouseMove,
              framePixel.center() + MakeOffset(FIRST_GESTURE_PIXELS, 0),
              Qt::NoButton,
              Qt::LeftButton,
              Qt::AltModifier);
    SendMouse(journey,
              QEvent::MouseButtonRelease,
              framePixel.center() + MakeOffset(FIRST_GESTURE_PIXELS, 0),
              Qt::LeftButton,
              Qt::NoButton,
              Qt::AltModifier);
    CHECK(preview.Navigation().value(QStringLiteral("camera")).toString().isEmpty() == true);
    const float32 firstGestureRadians = math::DegreesToRadians(FIRST_GESTURE_PIXELS * LOOK_DEGREES_PER_PIXEL);
    const float32 eyeShift = math::Length(GetEye(journey) - ToVector3(authored.Pose.Position));
    CHECK(eyeShift > 0);
    CHECK(eyeShift <= attachedDistance * firstGestureRadians * (1 + PIVOT_TOLERANCE_METRES));
    CHECK(GetRollDegrees(preview.GetVisibleCameraSample().Pose.Orientation) ==
          Catch::Approx(authoredRoll).margin(ROLL_TOLERANCE_DEGREES));
    RecordLeg(journey,
              QStringLiteral("first gesture from the authored camera"),
              true,
              LegCorrections{},
              QJsonObject{{QStringLiteral("eyeShiftMetres"), ToJson(eyeShift)},
                          {QStringLiteral("authoredRollDegrees"), ToJson(authoredRoll)}});

    // Forward: inspect the crate, fly through the doorway (recovering from focus loss), inspect the plinth.
    InspectObject(journey, CRATE_ID, room.Crate, CRATE_MARK_ID, room.CrateMark, false, true, authoredRoll);
    FlyThroughDoorway(journey, -1, true, false);
    InspectObject(journey, PLINTH_ID, room.Plinth, PLINTH_MARK_ID, room.PlinthMark, false, false, authoredRoll);
    // Reverse: fly back, stopping with Escape, and inspect the crate again from a double-clicked row.
    FlyThroughDoorway(journey, 1, false, true);
    InspectObject(journey, CRATE_ID, room.Crate, CRATE_MARK_ID, room.CrateMark, true, false, authoredRoll);

    int32 unintendedModeSwitches = 0;
    for (const QJsonValue leg : journey.Legs)
    {
        unintendedModeSwitches += leg.toObject().value(QStringLiteral("unintendedModeSwitches")).toInt();
        CHECK(leg.toObject().value(QStringLiteral("isComplete")).toBool() == true);
    }
    const QJsonObject record{
        {QStringLiteral("fixture"), QStringLiteral("examples/live-edit-game/authoring/navigation-room.world.json")},
        {QStringLiteral("device"), GetDeviceName(device)},
        {QStringLiteral("input"), QStringLiteral("synthesized Qt events, Properties hidden")},
        {QStringLiteral("hint"), hint},
        {QStringLiteral("hintNamesEscape"), hint.contains(QStringLiteral("Esc"))},
        {QStringLiteral("hintNamesAuthoredCameraDetach"), hint.contains(QStringLiteral("camera"))},
        {QStringLiteral("legs"), journey.Legs},
    };
    const QString recordText = QString::fromUtf8(QJsonDocument(record).toJson(QJsonDocument::Indented));
    INFO(recordText.toStdString());
    CHECK(unintendedModeSwitches == 0);
    const QString recordDirectory = qEnvironmentVariable("LUDUS_EDITOR_NAVIGATION_RECORD");
    if (recordDirectory.isEmpty() == false)
    {
        WriteFile(QDir(recordDirectory).filePath(QStringLiteral("orbit-fly-%1.json").arg(GetDeviceName(device))),
                  recordText.toUtf8());
    }

    // The editor camera navigated without touching the World, its history, its file or its camera.
    CHECK(workspace.Document().Draft() == draft);
    CHECK(workspace.Document().Dirty() == false);
    CHECK(history.GetCount() == historyCount);
    CHECK(history.GetCursor() == historyCursor);
    CHECK(history.Revision() == historyRevision);
    CHECK(ReadFile(worldPath) == savedBytes);
    REQUIRE(preview.Scene().Cameras.size() == 1);
    CHECK(AreSamplesEqual(preview.Scene().Cameras[0].Sample, authored) == true);
    SelectViewThrough(workspace, AUTHORED_CAMERA_ID);
    CHECK(AreSamplesEqual(preview.GetVisibleCameraSample(), authored) == true);
    // Loading the saved file again, as a native editor session would, yields the same camera.
    WorldDocument reloaded;
    QString error;
    REQUIRE(reloaded.LoadSchema(ReadFile(QDir(root).filePath(QStringLiteral("authoring/world.schema.json"))), error) ==
            true);
    REQUIRE(reloaded.Load(ReadFile(worldPath), error) == true);
    RenderScene scene;
    const bool isLoaded = RenderScene::Load(root, reloaded, scene, error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    REQUIRE(scene.Cameras.size() == 1);
    CHECK(AreSamplesEqual(scene.Cameras[0].Sample, authored) == true);
}
} // namespace ludus::editor
