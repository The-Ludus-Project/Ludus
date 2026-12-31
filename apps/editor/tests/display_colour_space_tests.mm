#include "internal/display_colour_space.h"

#include <ludus/foundation/base/types.h>

#include <QApplication>
#include <QGuiApplication>
#include <QSurface>
#include <QSurfaceFormat>
#include <QTest>
#include <QWidget>
#include <QWindow>

#import <AppKit/AppKit.h>
#import <QuartzCore/CAMetalLayer.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
constexpr int32 WINDOW_SIZE = 64;
/// Rounding in a profile's curves and matrices, in display units of 0 to 1.
constexpr float64 COMPONENT_TOLERANCE = 0.01;
constexpr usize COMPONENT_COUNT = 4;
/// Opaque green, which differs clearly between sRGB and a P3 display.
constexpr CGFloat GREEN[COMPONENT_COUNT]{0, 1, 0, 1};

NSView* GetNativeView(WId identity)
{
    // Qt's Cocoa WId stores the NSView identity in an integer.
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    return reinterpret_cast<NSView*>(identity);
}

CAMetalLayer* FindMetalLayer(CALayer* layer)
{
    if ([layer isKindOfClass:CAMetalLayer.class] == YES)
    {
        return static_cast<CAMetalLayer*>(layer);
    }
    for (CALayer* child in layer.sublayers)
    {
        CAMetalLayer* foundOrNull = FindMetalLayer(child);
        if (foundOrNull != nil)
        {
            return foundOrNull;
        }
    }
    return nil;
}

/// A green value stored in space must name the same colour as that value in sRGB.
void CheckIsSrgb(CGColorSpaceRef space)
{
    REQUIRE(space != nullptr);
    CGColorRef stored = CGColorCreate(space, GREEN);
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceExtendedSRGB);
    CGColorRef shown =
        CGColorCreateCopyByMatchingToColorSpace(srgb, kCGRenderingIntentRelativeColorimetric, stored, nullptr);
    REQUIRE(shown != nullptr);
    const CGFloat* components = CGColorGetComponents(shown);
    for (usize index = 0; index < COMPONENT_COUNT; ++index)
    {
        CAPTURE(index);
        CHECK(components[index] == Catch::Approx(GREEN[index]).margin(COMPONENT_TOLERANCE));
    }
    CGColorRelease(shown);
    CGColorSpaceRelease(srgb);
    CGColorRelease(stored);
}
} // namespace

TEST_CASE("Editor windows and Metal viewports declare sRGB so macOS converts them for the display",
          "[editor][viewport][native]")
{
    if (QGuiApplication::platformName() != QStringLiteral("cocoa"))
    {
        SKIP("Native Cocoa windows are required");
    }
    const QSurfaceFormat original = QSurfaceFormat::defaultFormat();
    ludus::editor::DeclareWindowColourSpace();
    @autoreleasepool
    {
        QWidget widget;
        widget.setAttribute(Qt::WA_ShowWithoutActivating);
        widget.resize(WINDOW_SIZE, WINDOW_SIZE);
        widget.show();
        // The World viewport is a Metal window embedded in the Editor's widgets.
        QWindow viewport;
        viewport.setFlag(Qt::WindowDoesNotAcceptFocus);
        viewport.setSurfaceType(QSurface::MetalSurface);
        viewport.resize(WINDOW_SIZE, WINDOW_SIZE);
        viewport.show();
        REQUIRE(QTest::qWaitForWindowExposed(&widget) == true);
        REQUIRE(QTest::qWaitForWindowExposed(&viewport) == true);

        NSView* widgetView = GetNativeView(widget.winId());
        CheckIsSrgb(widgetView.window.colorSpace.CGColorSpace);
        NSView* viewportView = GetNativeView(viewport.winId());
        CAMetalLayer* layerOrNull = FindMetalLayer(viewportView.layer);
        REQUIRE(layerOrNull != nil);
        CheckIsSrgb(layerOrNull.colorspace);
    }
    QSurfaceFormat::setDefaultFormat(original);
}
