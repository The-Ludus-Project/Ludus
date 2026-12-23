#include "device_camera.h"

#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus;
using namespace ludus::device_player;
using namespace ludus::foundation;
namespace
{
constexpr float32 TOLERANCE = 1.0e-3F;
const FitRectangle FULL{ .Width = 1000, .Height = 500 };

PackageCamera MakeCaptured()
{
    PackageCamera camera;
    camera.EyeWorld = {0, 0, 10};
    camera.TargetWorld = {0, 0, 0};
    camera.UpWorld = {0, 1, 0};
    camera.VerticalFov = static_cast<float32>(math::kPi) / 2;
    camera.Width = 1000;
    camera.Height = 500;
    return camera;
}

graphics::renderer::ViewDescription GetView(const DeviceCamera& camera)
{
    graphics::renderer::ViewDescription view;
    REQUIRE(camera.BuildView(FULL.Width, FULL.Height, view));
    return view;
}

input::TouchState MakeContact(input::TouchId id, float32 x, float32 y, float32 startX, float32 startY)
{
    input::TouchState contact{};
    contact.Id = id;
    contact.IsDown = true;
    contact.StartPixel = {startX, startY};
    contact.PositionPixel = {x, y};
    return contact;
}

bool DragOne(DeviceCamera& inoutCamera, float32 deltaX, float32 deltaY)
{
    const input::TouchState begin = MakeContact(1, 500, 250, 500, 250);
    const input::TouchState moved = MakeContact(1, 500 + deltaX, 250 + deltaY, 500, 250);
    static_cast<void>(inoutCamera.Navigate({}, FULL));
    REQUIRE_FALSE(inoutCamera.Navigate({&begin, 1}, FULL));
    return inoutCamera.Navigate({&moved, 1}, FULL);
}

bool IsNear(math::Vector3 left, math::Vector3 right)
{
    return math::Length(left - right) < TOLERANCE;
}
} // namespace

TEST_CASE("The captured aspect fits inside every drawable, centered", "[device-player][camera]")
{
    PackageCamera camera = MakeCaptured();
    const FitRectangle portrait = FitCapturedAspect(camera, 1668, 2388);
    CHECK(portrait.X == 0);
    CHECK(portrait.Width == 1668);
    CHECK(portrait.Height == 834);
    CHECK(portrait.Y == (2388 - 834) / 2);
    const FitRectangle wide = FitCapturedAspect(camera, 4000, 500);
    CHECK(wide.Width == 1000);
    CHECK(wide.Height == 500);
    CHECK(wide.X == 1500);
    const FitRectangle equal = FitCapturedAspect(camera, 2000, 1000);
    CHECK((equal.X == 0 && equal.Y == 0 && equal.Width == 2000 && equal.Height == 1000));
    // An extreme aspect still leaves one row to draw.
    camera.Width = 16384;
    camera.Height = 1;
    CHECK(FitCapturedAspect(camera, 100, 100).Height == 1);
    CHECK(FitCapturedAspect(camera, 0, 100).Width == 0);
}

TEST_CASE("The demo opens at the captured view and returns to it exactly", "[device-player][camera]")
{
    DeviceCamera camera;
    camera.Start(MakeCaptured(), {{-1, -1, -1}, {1, 1, 1}});
    CHECK(camera.IsAtCapturedView());
    const graphics::renderer::ViewDescription captured = GetView(camera);
    CHECK(IsNear(captured.CameraPosition, {0, 0, 10}));
    CHECK(IsNear(captured.CameraForward, {0, 0, -1}));
    CHECK(captured.LodWidth == FULL.Width);
    REQUIRE(DragOne(camera, 120, -40));
    CHECK_FALSE(camera.IsAtCapturedView());
    CHECK_FALSE(IsNear(GetView(camera).CameraPosition, captured.CameraPosition));
    camera.Reset();
    CHECK(camera.IsAtCapturedView());
    const graphics::renderer::ViewDescription reset = GetView(camera);
    for (usize column = 0; column < 4; ++column)
    {
        for (usize row = 0; row < 4; ++row)
        {
            CHECK(reset.WorldToClip.At(row, column) == captured.WorldToClip.At(row, column));
        }
    }
}

TEST_CASE("One finger orbits the captured target at a fixed distance", "[device-player][camera]")
{
    DeviceCamera camera;
    camera.Start(MakeCaptured(), {});
    // Half the image height turns the view by a quarter turn. Dragging right moves the eye to the left.
    REQUIRE(DragOne(camera, 250, 0));
    CHECK(IsNear(GetView(camera).CameraPosition, {-10, 0, 0}));
    camera.Reset();
    // Dragging down raises the eye, and the pole limit keeps a defined heading.
    REQUIRE(DragOne(camera, 0, 5000));
    const math::Vector3 raised = GetView(camera).CameraPosition;
    CHECK(raised.Y > 9.9F);
    CHECK(raised.Z > 0);
    CHECK(math::Abs(math::Length(raised) - 10) < TOLERANCE);
}

TEST_CASE("Two fingers move the view and pinch toward the target", "[device-player][camera]")
{
    DeviceCamera camera;
    camera.Start(MakeCaptured(), {});
    StaticArray<input::TouchState, 2> contacts{
        {MakeContact(1, 400, 250, 400, 250), MakeContact(2, 600, 250, 600, 250)}};
    REQUIRE_FALSE(camera.Navigate({contacts.GetData(), 2}, FULL));
    contacts[0].PositionPixel.X = 425;
    contacts[1].PositionPixel.X = 625;
    REQUIRE(camera.Navigate({contacts.GetData(), 2}, FULL));
    // The World follows the fingers: 25 of 500 pixels of a view 20 units high.
    CHECK(IsNear(GetView(camera).CameraPosition, {-1, 0, 10}));
    contacts[0].PositionPixel.X = 325;
    contacts[1].PositionPixel.X = 725;
    REQUIRE(camera.Navigate({contacts.GetData(), 2}, FULL));
    CHECK(IsNear(GetView(camera).CameraPosition, {-1, 0, 5}));
    // Coincident fingers define no scale, so they never move the eye into the target.
    contacts[0].PositionPixel = contacts[1].PositionPixel;
    static_cast<void>(camera.Navigate({contacts.GetData(), 2}, FULL));
    CHECK(math::Abs(GetView(camera).CameraPosition.Z - 5) < TOLERANCE);
}

TEST_CASE("A changed contact set restarts the gesture and bars take no gestures", "[device-player][camera]")
{
    DeviceCamera camera;
    camera.Start(MakeCaptured(), {});
    StaticArray<input::TouchState, 2> contacts{
        {MakeContact(1, 100, 100, 100, 100), MakeContact(2, 900, 400, 900, 400)}};
    CHECK_FALSE(camera.Navigate({contacts.GetData(), 1}, FULL));
    CHECK_FALSE(camera.Navigate({contacts.GetData(), 2}, FULL));
    // The first finger lifts: the second one continues without a jump.
    CHECK_FALSE(camera.Navigate({contacts.GetData() + 1, 1}, FULL));
    contacts[1].IsDown = false;
    CHECK_FALSE(camera.Navigate({contacts.GetData() + 1, 1}, FULL));
    CHECK(camera.IsAtCapturedView());
    const FitRectangle barred{ .X = 200, .Y = 0, .Width = 600, .Height = 300 };
    CHECK_FALSE(camera.Navigate({contacts.GetData(), 1}, barred));
    contacts[0].PositionPixel = {500, 200};
    CHECK_FALSE(camera.Navigate({contacts.GetData(), 1}, barred));
    CHECK(camera.IsAtCapturedView());
}
