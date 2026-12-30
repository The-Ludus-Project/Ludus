#pragma once
#include "view_unprojection.h"
#include "world_strip.h"
#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/math/transform.hpp>

#include <ludus/foundation/math/matrix.hpp>

#include <QLineF>
#include <QPointF>
#include <QRectF>

namespace ludus::editor
{
class ViewportObjectInteraction;
[[nodiscard]] foundation::float64 ComputeViewportDistanceSquared(QPointF point, const QLineF& line) noexcept;
/// Maps viewport pixels to the plane of a placed screen, whose local z is zero.
struct ScreenUnprojection final
{
    ViewUnprojection View;
    foundation::math::Affine3 WorldToScreen{};
    /// Position of the screen's local origin, in World metres.
    foundation::math::Vector3 ScreenOriginWorld{};
};
[[nodiscard]] bool TryGetScreenPoint(const ScreenUnprojection& unprojection,
                                     const QRectF& framePixel,
                                     QPointF positionPixel,
                                     QPointF& outPoint);
[[nodiscard]] bool TryGetScreenU(const ScreenUnprojection& unprojection,
                                 const QRectF& framePixel,
                                 QPointF positionPixel,
                                 foundation::float64& outU);
struct ViewportObjectOverlay;

/// One local operand gesture. The World owns acceptance, history and scene refresh.
class ViewportStrip final
{
public:
    void Set(const QJsonObject& screen, const StripSelection& selection, const ScreenGuides& guides);
    [[nodiscard]] LUDUS_INLINE bool IsActive() const noexcept
    {
        return mScreen.isEmpty() == false && mSelection.Mode != StripMode::Transform;
    }
    [[nodiscard]] LUDUS_INLINE bool IsDragging() const noexcept
    {
        return mHandle != Handle::None;
    }
    [[nodiscard]] LUDUS_INLINE const foundation::math::Affine3& GetScreenToEntity() const noexcept
    {
        return mScreenToEntity;
    }
    void Build(const ViewportObjectInteraction& view, ViewportObjectOverlay& outOverlay) const;
    [[nodiscard]] bool Press(const ViewportObjectInteraction& view, QPointF positionPixel, QString& outBoundary);
    void Move(QPointF positionPixel);
    void Cancel();
    [[nodiscard]] QJsonObject GetCandidate() const;
    [[nodiscard]] bool Nudge(foundation::int32 key, QJsonObject& outCandidate, bool shouldResize);

private:
    enum class Handle : foundation::uint8
    {
        None,
        Centre,
        Lower,
        Upper,
        Bottom,
        Top,
        Pitch,
        Draw
    };
    [[nodiscard]] bool isCornerVisible(const ViewportObjectInteraction& view, const ContourGuide& guide) const;
    /// Unprojection of the shown view onto this screen. False for a degenerate camera or placement; outUnprojection is
    /// then unchanged.
    [[nodiscard]] bool tryMakeUnprojection(const ViewportObjectInteraction& view,
                                           ScreenUnprojection& outUnprojection) const;
    void projectRectangle(const ViewportObjectInteraction& view,
                          const foundation::math::Matrix4& screenToClip,
                          ViewportObjectOverlay* inoutOverlayOrNull,
                          QList<QLineF>& outLines,
                          QList<QPair<Handle, QPointF>>& outHandles) const;
    void projectGuides(const ViewportObjectInteraction& view,
                       ViewportObjectOverlay* inoutOverlayOrNull,
                       QList<QLineF>& outLines,
                       QList<QPair<Handle, QPointF>>& outHandles) const;
    QJsonObject mScreen;
    StripSelection mSelection;
    ScreenGuides mGuides;
    foundation::math::Affine3 mScreenToEntity{};
    Handle mHandle = Handle::None;
    ScreenUnprojection mUnprojection;
    QRectF mFramePixel;
    foundation::float64 mStartU = 0;
    QPointF mStartLocal;
    QPointF mDeltaLocal;
    QPointF mPressPixel;
    QPointF mUnitPixel;
    foundation::float64 mDelta = 0;
    foundation::float64 mDepthSlope = 0;
};
} // namespace ludus::editor
