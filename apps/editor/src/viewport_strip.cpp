#include "internal/viewport_strip.h"
#include "internal/material_inspection.h"
#include "internal/viewport_object_interaction.h"
#include "internal/viewport_object_overlay.h"
#include "internal/world_planar_screen.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::editor
{
using namespace foundation;
using namespace Qt::StringLiterals;
namespace
{
constexpr float64 PICK_PIXELS = 9;
constexpr float64 HANDLE_RADIUS = 6;
constexpr float64 HANDLE_OFFSET = 24;
constexpr float64 ARROW_LENGTH = 17;
constexpr float64 ARROW_SIZE = 5;
constexpr float64 MINIMUM_AXIS_PIXELS = 0.01;

constexpr QRgb ACCENT = design::GetThemeArgb(design::ThemeColour::AccentPrimary, true);
constexpr QRgb WHITE = design::GetThemeArgb(design::ThemeColour::TextHud, true);
constexpr QRgb AMBER = ViewportObjectOverlay::SELECTION_COLOR;
constexpr QRgb BACKGROUND = design::GetThemeArgb(design::ThemeColour::SurfaceViewport, true);
constexpr int32 DISPLAY_DIGITS = 6;

void DrawHandle(ViewportObjectOverlay& inoutOverlay, QPointF point, QRgb colour, bool isCentre)
{
    const auto draw = [&](float64 radius, QRgb fill) {
        const QPointF first = isCentre == true ? QPointF(radius, 0) : QPointF(radius, radius);
        const QPointF second(-first.y(), first.x());
        ViewportHandleFill quad;
        quad.CornerCount = ViewportHandleFill::MAX_CORNERS;
        quad.Color = fill;
        quad.CornersPixel = {point - first, point - second, point + first, point + second};
        inoutOverlay.HandleFills.Add(quad);
    };
    draw(HANDLE_RADIUS + 2, BACKGROUND);
    draw(HANDLE_RADIUS, colour);
}

QString FormatDimension(float64 metres)
{
    return QString::number(metres * MILLIMETRES_PER_METRE, 'g', DISPLAY_DIGITS);
}
} // namespace

void ViewportStrip::Set(const QJsonObject& screen, const StripSelection& selection, const ScreenGuides& guides)
{
    Cancel();
    mScreen = screen;
    mGuides = guides;
    mSelection = selection;
    mScreenToEntity = editor::GetScreenToEntity(screen);
}

void ViewportStrip::Cancel()
{
    mHandle = Handle::None;
    mDeltaLocal = {};
    mDelta = 0;
}

bool ViewportStrip::isCornerVisible(const ViewportObjectInteraction& view, const ContourGuide& guide) const
{
    const math::Affine3 screenToWorld = math::Compose(view.makeTransform(view.mPlacement), mScreenToEntity);
    QPointF pixel;
    return guide.CornerKey.isEmpty() == false &&
           view.project(
               math::TransformPoint(
                   screenToWorld,
                   {static_cast<float32>(guide.SideLocal.x1()), static_cast<float32>(guide.SideLocal.y1()), 0}),
               pixel) == true &&
           view.mFramePixel.contains(pixel) == true;
}

void ViewportStrip::projectRectangle(const ViewportObjectInteraction& view,
                                     const math::Matrix4& screenToClip,
                                     ViewportObjectOverlay* inoutOverlayOrNull,
                                     QList<QLineF>& outLines,
                                     QList<QPair<Handle, QPointF>>& outHandles) const
{
    const auto clip = [&](QPointF point) {
        return screenToClip * math::Vector4{static_cast<float32>(point.x()), static_cast<float32>(point.y()), 0, 1};
    };
    const auto stroke = [&](QLineF line, QRgb colour) {
        if (inoutOverlayOrNull != nullptr &&
            inoutOverlayOrNull->HandleStrokes.GetSize() < ViewportObjectOverlay::MAX_HANDLE_STROKES)
        {
            inoutOverlayOrNull->HandleStrokes.Add({line, colour, 2});
        }
    };
    if (mSelection.Mode == StripMode::Result)
    {
        for (const ContourGuide& guide : mGuides.Sides)
        {
            QLineF line;
            const bool isVisible = view.projectSegment({clip(guide.SideLocal.p1()), clip(guide.SideLocal.p2())}, line);
            outLines.append(isVisible == true ? line : QLineF{});
            if (isVisible == false || inoutOverlayOrNull == nullptr)
            {
                continue;
            }
            const bool isSelected = guide.Key == mSelection.BoundaryKey;
            const QRgb colour = isSelected == true ? ACCENT : WHITE;
            stroke(line, colour);
            if (line.length() > ARROW_LENGTH)
            {
                const QPointF along = line.unitVector().p2() - line.p1();
                const QPointF across(-along.y(), along.x());
                const QPointF tail = line.center() - along * ARROW_SIZE;
                stroke({line.center(), tail + across * ARROW_SIZE}, colour);
                stroke({line.center(), tail - across * ARROW_SIZE}, colour);
            }
            const bool isCorner = isCornerVisible(view, guide);
            const bool isPicked = isCorner == true && guide.CornerKey == mSelection.BoundaryKey;
            if (isCorner == true &&
                inoutOverlayOrNull->HandleFills.GetSize() + 2 <= ViewportObjectOverlay::MAX_HANDLE_FILLS)
            {
                DrawHandle(*inoutOverlayOrNull, line.p1(), isPicked == true ? ACCENT : AMBER, true);
            }
            if (isSelected == true || isPicked == true)
            {
                inoutOverlayOrNull->ReadoutText = mSelection.BoundaryKey;
                inoutOverlayOrNull->ReadoutAnchorPixel =
                    (isSelected == true ? line.center() : line.p1()) + QPointF(0, HANDLE_OFFSET);
            }
        }
        return;
    }
    if (mGuides.Strip != mSelection.Id)
    {
        return;
    }
    const QJsonObject rectangle = GetScreenNode(GetCandidate(), mGuides.Strip);
    const QPointF centre(rectangle.value("centreU"_L1).toDouble(), rectangle.value("centreV"_L1).toDouble());
    const float64 width = rectangle.value("width"_L1).toDouble();
    const float64 height = rectangle.value("height"_L1).toDouble();
    const float64 radians = math::DegreesToRadians(mGuides.AngleDegrees);
    const QPointF u(math::Cos(radians), math::Sin(radians));
    const QPointF v(-u.y(), u.x());
    const QPointF halfWidth = u * (width * 0.5);
    const QPointF halfHeight = v * (height * 0.5);
    const auto handle = [&](Handle kind, QPointF position, QPointF halfSide) {
        QLineF line;
        if (kind != Handle::Centre &&
            view.projectSegment({clip(position - halfSide), clip(position + halfSide)}, line) == true)
        {
            stroke(line, AMBER);
        }
        const math::Affine3 screenToWorld = math::Compose(view.makeTransform(view.mPlacement), mScreenToEntity);
        QPointF pixel;
        if (view.project(
                math::TransformPoint(screenToWorld,
                                     {static_cast<float32>(position.x()), static_cast<float32>(position.y()), 0}),
                pixel) == true &&
            view.mFramePixel.contains(pixel) == true)
        {
            outHandles.append({kind, pixel});
            if (inoutOverlayOrNull != nullptr)
            {
                DrawHandle(*inoutOverlayOrNull, pixel, kind == mHandle ? WHITE : ACCENT, kind == Handle::Centre);
            }
        }
    };
    handle(Handle::Centre, centre, {});
    handle(Handle::Lower, centre - halfWidth, halfHeight);
    handle(Handle::Upper, centre + halfWidth, halfHeight);
    handle(Handle::Bottom, centre - halfHeight, halfWidth);
    handle(Handle::Top, centre + halfHeight, halfWidth);
    if (inoutOverlayOrNull != nullptr && outHandles.isEmpty() == false)
    {
        inoutOverlayOrNull->ReadoutText =
            QStringLiteral("#%1 · %2 × %3 mm").arg(mGuides.Strip).arg(FormatDimension(width), FormatDimension(height));
        inoutOverlayOrNull->ReadoutAnchorPixel = outHandles.first().second + QPointF(0, HANDLE_OFFSET);
    }
}

void ViewportStrip::projectGuides(const ViewportObjectInteraction& view,
                                  ViewportObjectOverlay* inoutOverlayOrNull,
                                  QList<QLineF>& outLines,
                                  QList<QPair<Handle, QPointF>>& outHandles) const
{
    const math::Affine3 screenToWorld = math::Compose(view.makeTransform(view.mPlacement), mScreenToEntity);
    const math::Matrix4 screenToClip = view.mWorldToClip * math::ToMatrix4(screenToWorld);
    if (mGuides.IsContour == true)
    {
        projectRectangle(view, screenToClip, inoutOverlayOrNull, outLines, outHandles);
        return;
    }
    const auto pointAt = [&](float64 u, QPointF& outPoint) {
        return view.project(math::TransformPoint(screenToWorld, {static_cast<float32>(u), 0, 0}), outPoint);
    };
    const auto lineAt = [&](float64 u, QLineF& outLine) {
        const float32 x = static_cast<float32>(u);
        return view.projectSegment({screenToClip * math::Vector4{x, -SCREEN_EDGE_LOCAL, 0, 1},
                                    screenToClip * math::Vector4{x, SCREEN_EDGE_LOCAL, 0, 1}},
                                   outLine);
    };
    const auto stroke = [&](QPointF first, QPointF second, QRgb colour) {
        if (inoutOverlayOrNull != nullptr &&
            inoutOverlayOrNull->HandleStrokes.GetSize() < ViewportObjectOverlay::MAX_HANDLE_STROKES)
        {
            inoutOverlayOrNull->HandleStrokes.Add({QLineF(first, second), colour, 2});
        }
    };
    const auto outline = [&](QLineF line) {
        if (inoutOverlayOrNull != nullptr &&
            inoutOverlayOrNull->OutlineLinesPixel.GetSize() < ViewportObjectOverlay::MAX_OUTLINE_LINES)
        {
            inoutOverlayOrNull->OutlineLinesPixel.Add(line);
        }
    };
    QPointF origin;
    QPointF unit;
    const bool hasAxis = pointAt(mGuides.Centre, origin) == true && pointAt(mGuides.Centre + 1, unit) == true &&
                         QLineF(origin, unit).length() > MINIMUM_AXIS_PIXELS;
    const QPointF axis = hasAxis == true ? QLineF(origin, unit).unitVector().p2() - origin : QPointF(1, 0);
    const QPointF normal(-axis.y(), axis.x());
    if (mSelection.Mode == StripMode::Result)
    {
        for (qsizetype index = 0; index < mGuides.Lines.size(); ++index)
        {
            const ScreenBoundary& boundary = mGuides.Lines.at(index);
            QLineF line;
            const bool isVisible = lineAt(boundary.U, line);
            if (inoutOverlayOrNull == nullptr)
            {
                outLines.append(isVisible == true ? line : QLineF{});
                continue;
            }
            if (isVisible == false)
            {
                continue;
            }
            const bool isSelected = mSelection.BoundaryKey == boundary.Owners;
            const qsizetype partner = index + (boundary.IsPositive == true ? 1 : -1);
            const bool isPaired = partner >= 0 && partner < mGuides.Lines.size() &&
                                  mSelection.BoundaryKey == mGuides.Lines.at(partner).Owners;
            const QRgb colour = isSelected == true || isPaired == true ? ACCENT : WHITE;
            outline(line);
            if (isSelected == true || isPaired == true)
            {
                stroke(line.p1(), line.p2(), colour);
            }
            QPointF middle;
            if (pointAt(boundary.U, middle) == false || view.mFramePixel.contains(middle) == false)
            {
                middle = line.center();
            }
            if (hasAxis == true)
            {
                const QPointF direction = boundary.IsPositive == true ? axis : -axis;
                const QPointF end = middle + direction * ARROW_LENGTH;
                stroke(middle, end, colour);
                stroke(end, end - direction * ARROW_SIZE + normal * ARROW_SIZE, colour);
                stroke(end, end - direction * ARROW_SIZE - normal * ARROW_SIZE, colour);
            }
            if (isSelected == true && inoutOverlayOrNull != nullptr)
            {
                inoutOverlayOrNull->ReadoutText =
                    QStringLiteral("%1 mm · opaque %2U · %3")
                        .arg(FormatDimension(boundary.U),
                             boundary.IsPositive == true ? QStringLiteral("+") : QStringLiteral("−"),
                             boundary.Owners);
                inoutOverlayOrNull->ReadoutAnchorPixel = middle + normal * HANDLE_OFFSET;
            }
        }
        return;
    }
    if (mGuides.Strip == 0)
    {
        return;
    }
    float64 centre = mGuides.Centre;
    float64 width = mGuides.Width;
    float64 pitch = mGuides.Pitch;
    if (IsDragging() == true)
    {
        const QJsonObject candidate = GetCandidate();
        const QJsonObject strip = GetScreenNode(candidate, mGuides.Strip);
        centre = strip.value("centreU"_L1).toDouble();
        width = strip.value("width"_L1).toDouble();
        pitch = GetScreenNode(candidate, mGuides.Array).value("pitch"_L1).toDouble();
    }
    const float64 offset = mGuides.IsCentred == true ? static_cast<float64>(mGuides.Count - 1) * 0.5 : 0;
    for (int32 copy = 0; copy < mGuides.Count; ++copy)
    {
        const float64 u = centre + (static_cast<float64>(copy) - offset) * pitch;
        for (const float64 edge : {u - width * 0.5, u + width * 0.5})
        {
            QLineF line;
            if (lineAt(edge, line) == true)
            {
                outline(line);
            }
        }
    }
    const auto handle = [&](Handle kind, float64 u, float64 shift, QRgb colour) {
        QPointF point;
        if (hasAxis == true && pointAt(u, point) == true)
        {
            const QPointF target = point + normal * shift;
            if (view.mFramePixel.contains(target) == true)
            {
                outHandles.append({kind, target});
                stroke(point, target, colour);
                if (inoutOverlayOrNull != nullptr)
                {
                    DrawHandle(*inoutOverlayOrNull, target, kind == mHandle ? WHITE : colour, kind == Handle::Centre);
                }
            }
        }
    };
    if (mSelection.Mode == StripMode::Draw && mHandle != Handle::Draw)
    {
        if (inoutOverlayOrNull != nullptr)
        {
            inoutOverlayOrNull->ReadoutAnchorPixel = view.mFramePixel.center();
            inoutOverlayOrNull->ReadoutText = QStringLiteral("Drag across the plane to set both edges");
        }
        return;
    }
    handle(Handle::Centre, centre, 0, WHITE);
    const float64 first = centre - offset * pitch;
    handle(Handle::Lower, first - width * 0.5, -HANDLE_OFFSET, AMBER);
    handle(Handle::Upper, first + width * 0.5, HANDLE_OFFSET, AMBER);
    if (mGuides.Count > 1)
    {
        handle(Handle::Pitch,
               centre + (static_cast<float64>(mGuides.Count - 1) - offset) * pitch,
               -HANDLE_OFFSET,
               ACCENT);
    }
    if (inoutOverlayOrNull != nullptr && outHandles.isEmpty() == false)
    {
        QString text = QStringLiteral("Centre %1 · Width %2").arg(FormatDimension(centre), FormatDimension(width));
        if (mGuides.Count > 1)
        {
            text += QStringLiteral(" · Pitch %1").arg(FormatDimension(pitch));
        }
        inoutOverlayOrNull->ReadoutText = text + QStringLiteral(" mm");
        inoutOverlayOrNull->ReadoutAnchorPixel = outHandles.first().second + normal * (HANDLE_OFFSET * 2);
    }
}

bool ViewportStrip::tryMakeUnprojection(const ViewportObjectInteraction& view,
                                        ScreenUnprojection& outUnprojection) const
{
    const math::Affine3 screenToWorld = math::Compose(view.makeTransform(view.mPlacement), mScreenToEntity);
    ScreenUnprojection unprojection;
    if (TryMakeViewUnprojection(view.mWorldToClip, view.mCameraWorld, unprojection.View) == false ||
        math::TryInverse(screenToWorld, unprojection.WorldToScreen) != math::MathStatus::Success)
    {
        return false;
    }
    unprojection.ScreenOriginWorld = screenToWorld.Translation;
    outUnprojection = unprojection;
    return true;
}

void ViewportStrip::Build(const ViewportObjectInteraction& view, ViewportObjectOverlay& outOverlay) const
{
    QList<QLineF> lines;
    QList<QPair<Handle, QPointF>> handles;
    projectGuides(view, &outOverlay, lines, handles);
}

bool ViewportStrip::Press(const ViewportObjectInteraction& view, QPointF positionPixel, QString& outBoundary)
{
    if (mSelection.Mode == StripMode::Draw && mGuides.Strip != 0)
    {
        mFramePixel = view.mFramePixel;
        if (tryMakeUnprojection(view, mUnprojection) == true &&
            TryGetScreenU(mUnprojection, mFramePixel, positionPixel, mStartU) == true)
        {
            mHandle = Handle::Draw;
            mDelta = 0;
        }
        return true;
    }
    QList<QLineF> lines;
    QList<QPair<Handle, QPointF>> handles;
    projectGuides(view, nullptr, lines, handles);
    float64 best = PICK_PIXELS * PICK_PIXELS;
    if (mSelection.Mode == StripMode::Result)
    {
        if (mGuides.IsContour == true)
        {
            for (qsizetype index = 0; index < lines.size(); ++index)
            {
                const QLineF& line = lines.at(index);
                if (line == QLineF{})
                {
                    continue;
                }
                const ContourGuide& guide = mGuides.Sides.at(index);
                if (isCornerVisible(view, guide) == true && QLineF(positionPixel, line.p1()).length() <= PICK_PIXELS)
                {
                    outBoundary = guide.CornerKey;
                    return true;
                }
                const float64 distance = ComputeViewportDistanceSquared(positionPixel, line);
                if (distance < best)
                {
                    best = distance;
                    outBoundary = guide.Key;
                }
            }
            return outBoundary.isEmpty() == false;
        }
        // Cycling in projection order keeps all owners reachable when several lines coincide edge-on.
        qsizetype start = 0;
        for (qsizetype index = 0; index < lines.size(); ++index)
        {
            if (mGuides.Lines.at(index).Owners == mSelection.BoundaryKey)
            {
                start = index + 1;
                break;
            }
        }
        for (qsizetype step = 0; step < lines.size(); ++step)
        {
            const qsizetype index = (start + step) % lines.size();
            const QLineF& line = lines.at(index);
            const float64 distance = ComputeViewportDistanceSquared(positionPixel, line);
            if (line != QLineF{} && distance < best)
            {
                best = distance;
                outBoundary = mGuides.Lines.at(index).Owners;
            }
        }
        if (outBoundary.isEmpty() == false)
        {
            return true;
        }
        ScreenUnprojection unprojection;
        float64 u = 0;
        if (tryMakeUnprojection(view, unprojection) == true &&
            TryGetScreenU(unprojection, view.mFramePixel, positionPixel, u) == true)
        {
            for (qsizetype index = 1; index < mGuides.Lines.size(); ++index)
            {
                const ScreenBoundary& lower = mGuides.Lines.at(index - 1);
                if (lower.IsPositive == true && lower.U < u && u < mGuides.Lines.at(index).U)
                {
                    outBoundary = lower.Owners;
                    return true;
                }
            }
        }
        return false;
    }
    for (const QPair<Handle, QPointF>& handle : handles)
    {
        const QPointF delta = handle.second - positionPixel;
        const float64 distance = QPointF::dotProduct(delta, delta);
        if (distance < best)
        {
            best = distance;
            mHandle = handle.first;
        }
    }
    if (IsDragging() == false)
    {
        return false;
    }
    // Differentiate the perspective divide along U and invert it in Move, keeping the press camera.
    const math::Matrix4 screenToClip =
        view.mWorldToClip * math::ToMatrix4(math::Compose(view.makeTransform(view.mPlacement), mScreenToEntity));
    if (mGuides.IsContour == true)
    {
        mFramePixel = view.mFramePixel;
        if (tryMakeUnprojection(view, mUnprojection) == false ||
            TryGetScreenPoint(mUnprojection, mFramePixel, positionPixel, mStartLocal) == false)
        {
            Cancel();
            return false;
        }
        return true;
    }
    const float64 factor = static_cast<float64>(mGuides.Count - 1) * (mGuides.IsCentred == true ? 0.5 : 1);
    float64 u = mGuides.Centre;
    if (mHandle == Handle::Pitch)
    {
        u += factor * mGuides.Pitch;
    }
    else if (mHandle != Handle::Centre)
    {
        u += (mHandle == Handle::Lower ? -0.5 : 0.5) * mGuides.Width -
             (mGuides.IsCentred == true ? factor * mGuides.Pitch : 0);
    }
    const math::Vector4 start = screenToClip * math::Vector4{static_cast<float32>(u), 0, 0, 1};
    const math::Vector4 direction = screenToClip * math::Vector4{1, 0, 0, 0};
    const float64 depth = static_cast<float64>(start.W);
    mDepthSlope = static_cast<float64>(direction.W) / depth;
    mUnitPixel = QPointF(view.mFramePixel.width() *
                             (static_cast<float64>(direction.X) - static_cast<float64>(start.X) * mDepthSlope),
                         -view.mFramePixel.height() *
                             (static_cast<float64>(direction.Y) - static_cast<float64>(start.Y) * mDepthSlope)) *
                 (0.5 / depth);
    mPressPixel = positionPixel;
    mDelta = 0;
    return true;
}

void ViewportStrip::Move(QPointF positionPixel)
{
    if (mGuides.IsContour == true)
    {
        QPointF local;
        if (TryGetScreenPoint(mUnprojection, mFramePixel, positionPixel, local) == true)
        {
            mDeltaLocal = local - mStartLocal;
        }
        return;
    }
    if (mHandle == Handle::Draw)
    {
        float64 u = 0;
        if (TryGetScreenU(mUnprojection, mFramePixel, positionPixel, u) == true)
        {
            mDelta = u - mStartU;
        }
        return;
    }
    const float64 amount = QPointF::dotProduct(positionPixel - mPressPixel, mUnitPixel);
    const float64 divisor = QPointF::dotProduct(mUnitPixel, mUnitPixel) - amount * mDepthSlope;
    if (divisor > 0 && math::IsFinite(amount / divisor) == true)
    {
        mDelta = amount / divisor;
    }
}

QJsonObject ViewportStrip::GetCandidate() const
{
    QJsonObject screen = mScreen;
    if (mGuides.IsContour == true && mDeltaLocal.isNull() == false)
    {
        QJsonObject rectangle = GetScreenNode(screen, mGuides.Strip);
        QPointF offset = mDeltaLocal;
        if (mHandle != Handle::Centre)
        {
            const float64 angle = math::DegreesToRadians(mGuides.AngleDegrees);
            const bool isWidth = mHandle == Handle::Lower || mHandle == Handle::Upper;
            const QPointF axis = isWidth == true ? QPointF(math::Cos(angle), math::Sin(angle))
                                                 : QPointF(-math::Sin(angle), math::Cos(angle));
            const float64 travel = QPointF::dotProduct(axis, mDeltaLocal);
            const float64 change = mHandle == Handle::Lower || mHandle == Handle::Bottom ? -travel : travel;
            const float64 dimension = isWidth == true ? mGuides.Width : mGuides.Height;
            rectangle.insert(isWidth == true ? "width"_L1 : "height"_L1,
                             dimension + change * (mSelection.IsIndependent == true ? 1 : 2));
            offset = mSelection.IsIndependent == true ? axis * (travel * 0.5) : QPointF{};
        }
        rectangle.insert("centreU"_L1, mGuides.Centre + offset.x());
        rectangle.insert("centreV"_L1, mGuides.CentreV + offset.y());
        ReplaceScreenNode(screen, rectangle);
        return screen;
    }
    if (mDelta == 0)
    {
        return screen;
    }
    if (mHandle == Handle::Pitch)
    {
        QJsonObject modifier = GetScreenNode(screen, mGuides.Array);
        const float64 factor = static_cast<float64>(mGuides.Count - 1) * (mGuides.IsCentred == true ? 0.5 : 1);
        modifier.insert("pitch"_L1, mGuides.Pitch + mDelta / factor);
        ReplaceScreenNode(screen, modifier);
    }
    else
    {
        QJsonObject strip = GetScreenNode(screen, mGuides.Strip);
        if (mHandle == Handle::Draw)
        {
            strip.insert("centreU"_L1, mStartU + mDelta * 0.5);
            strip.insert("width"_L1, math::Abs(mDelta));
        }
        else if (mHandle == Handle::Centre)
        {
            strip.insert("centreU"_L1, mGuides.Centre + mDelta);
        }
        else
        {
            const float64 change = mHandle == Handle::Upper ? mDelta : -mDelta;
            strip.insert("width"_L1, mGuides.Width + change * (mSelection.IsIndependent == true ? 1 : 2));
            if (mSelection.IsIndependent == true)
            {
                strip.insert("centreU"_L1, mGuides.Centre + mDelta * 0.5);
            }
        }
        ReplaceScreenNode(screen, strip);
    }
    return screen;
}

bool ViewportStrip::Nudge(int32 key, QJsonObject& outCandidate, bool shouldResize)
{
    if (IsActive() == false || IsDragging() == true || mSelection.Mode == StripMode::Result || mGuides.Strip == 0 ||
        (key != Qt::Key_Left && key != Qt::Key_Right && key != Qt::Key_Up && key != Qt::Key_Down))
    {
        return false;
    }
    if (mGuides.IsContour == true)
    {
        if (mGuides.Strip != mSelection.Id)
        {
            return false;
        }
        const bool isHorizontal = key == Qt::Key_Left || key == Qt::Key_Right;
        const float64 step = (key == Qt::Key_Left || key == Qt::Key_Down ? -1 : 1) / MILLIMETRES_PER_METRE;
        mHandle = Handle::Centre;
        mDeltaLocal = isHorizontal == true ? QPointF(step, 0) : QPointF(0, step);
        if (shouldResize == true)
        {
            const float64 angle = math::DegreesToRadians(mGuides.AngleDegrees);
            const QPointF axis = isHorizontal == true ? QPointF(math::Cos(angle), math::Sin(angle))
                                                      : QPointF(-math::Sin(angle), math::Cos(angle));
            mHandle = isHorizontal == true ? Handle::Upper : Handle::Top;
            mDeltaLocal = axis * (mSelection.IsIndependent == true ? step : step * 0.5);
        }
        outCandidate = GetCandidate();
        Cancel();
        return true;
    }
    if (shouldResize == true)
    {
        return false;
    }
    mHandle = key == Qt::Key_Left || key == Qt::Key_Right ? Handle::Centre : Handle::Upper;
    mDelta = (key == Qt::Key_Left || key == Qt::Key_Down ? -1 : 1) / MILLIMETRES_PER_METRE;
    outCandidate = GetCandidate();
    Cancel();
    return true;
}
} // namespace ludus::editor
