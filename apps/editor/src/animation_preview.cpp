#include "internal/animation_preview.h"

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QApplication>
#include <QImage>
#include <QPainter>
#include <QResizeEvent>
#if defined(QT_OPENGLWIDGETS_LIB)
#    include <QOpenGLWidget>
#endif

namespace ludus::editor
{
namespace
{
using namespace character_demo;
namespace math = foundation::math;
using math::Vector3;
constexpr usize CORNERS = 3;
constexpr int MINIMUM_WIDTH = 400;
constexpr int MINIMUM_HEIGHT = 450;
constexpr float64 VIEW_HEIGHT = 2.15;
constexpr float64 DETAIL_HEIGHT = 1.15;
constexpr float32 CENTRE_HEIGHT = 0.9F;
constexpr float32 AXIS_LENGTH = 0.18F;
constexpr int GRID_STEP = 32;
constexpr int MARKER = 7;
constexpr int PIN = 6;
constexpr int LABEL_OFFSET = 16;
constexpr int TEXT_HEIGHT = 24;
constexpr int TIME_DIGITS = 3;
constexpr int BASE_SHADE = 95;
constexpr int SHADE_RANGE = 130;
constexpr int WARMTH = 17;
constexpr int HIGHLIGHT = 15;
constexpr Vector3 LIGHT{-0.4F, 0.8F, 0.44F};
constexpr QRgb BACKGROUND_RGB = 0x17212b;
const QColor BACKGROUND(BACKGROUND_RGB);
constexpr QRgb TRACE_RGB = 0x65d9f2;
const QColor TRACE(TRACE_RGB);
constexpr QRgb AXIS_RGB = 0xffbd60;
const QColor AXIS(AXIS_RGB);
constexpr QRgb PLANT_RGB = 0x85e3ac;
const QColor PLANT(PLANT_RGB);

#if defined(QT_OPENGLWIDGETS_LIB)
class AnimationSurface final : public QOpenGLWidget
{
public:
    explicit AnimationSurface(AnimationPreview& inoutOwner) : QOpenGLWidget(&inoutOwner), mOwner(inoutOwner)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        connect(this, &QOpenGLWidget::frameSwapped, &mOwner, &AnimationPreview::RecordPresentation);
    }

protected:
    void paintGL() override
    {
        // Batch the small, differently shaded triangles into one upload per swap.
        const qreal ratio = devicePixelRatioF();
        const QSize pixels = size() * ratio;
        if (mImage.size() != pixels)
        {
            mImage = QImage(pixels, QImage::Format_RGB32);
        }
        mImage.setDevicePixelRatio(ratio);
        QPainter raster(&mImage);
        mOwner.Draw(raster);
        raster.end();
        QPainter painter(this);
        painter.drawImage(QPointF(), mImage);
    }

private:
    AnimationPreview& mOwner;
    QImage mImage;
};
#endif
} // namespace

AnimationPreview::AnimationPreview(QWidget& inoutParent) : QWidget(&inoutParent)
{
    setObjectName(QStringLiteral("animationPreview"));
    setMinimumSize(MINIMUM_WIDTH, MINIMUM_HEIGHT);
#if defined(QT_OPENGLWIDGETS_LIB)
    if (QApplication::platformName() != QStringLiteral("offscreen") &&
        QApplication::platformName() != QStringLiteral("minimal"))
    {
        mSurfaceOrNull = new AnimationSurface(*this);
    }
#endif
}

bool AnimationPreview::Load(const QString& path)
{
    if (TryLoadCharacter(path.toUtf8().constData(), "builds/neutral.json", mAssets) == false ||
        mSampler.TryPrepare(mAssets) == false || TryMakeTool(mTool) == false)
    {
        return false;
    }
    const content::procedural::HumanSkinLevel& level = mAssets.Rig.Levels[0];
    return mPalette.TryResize(level.Binding.GetPaletteSize()) == true &&
           mFaces.TryResize(level.Indices.GetSize() / CORNERS) == true &&
           mCandidate.Positions.TryResize(level.Positions.GetSize()) == true &&
           mFrame.Positions.TryResize(level.Positions.GetSize()) == true;
}

EditResult AnimationPreview::Stage(const AnimationEdit& edit, float64 seconds, bool shouldTrace, uint64& outRevision)
{
    outRevision = ++mRequest;
    mCandidate.Revision = 0;
    const EditResult result = mSampler.Configure(mAssets, edit);
    if (result.ErrorOrNull != nullptr)
    {
        return result;
    }
    mCandidate.Edit = edit;
    mCandidate.Seconds = seconds;
    mCandidate.HasTrail = shouldTrace == true && edit.IsWalking == false &&
                          math::Abs(seconds - edit.PeakSeconds) <= edit.HalfWindowSeconds;
    // Thanks to Zhou, Ledo, Fitzmaurice & Anderson, TimeTunnel: Integrating Spatial and Temporal
    // Motion Editing for Character Animation in Virtual Reality, CHI '24 §§4, 5.2. This desktop
    // overlay covers one selected hand and the authored window, with a separate current marker.
    // https://www.research.autodesk.com/app/uploads/2024/03/chi24-timetunnel.pdf
    if (mCandidate.HasTrail == true)
    {
        for (usize i = 0; i <= TRAIL_INTERVALS; ++i)
        {
            EditSample trail;
            const float64 time =
                edit.PeakSeconds + edit.HalfWindowSeconds * (2 * static_cast<float64>(i) / TRAIL_INTERVALS - 1);
            if (mSampler.TrySample(mAssets, time, trail) == false)
            {
                return {"The reach path failed. Check the time window and right foot contact."};
            }
            mCandidate.Trail[i] = trail.WristWorld;
        }
    }
    const content::procedural::HumanSkinLevel& level = mAssets.Rig.Levels[0];
    if (mSampler.TrySample(mAssets, seconds, mCandidate.Sample) == false ||
        animation::TryComputeSkinningPalette(level.Binding, mSampler.GetPose(), mPalette) !=
            animation::AnimationStatus::Success ||
        content::procedural::TrySkinHumanLevel(level, mPalette, mCandidate.Positions) == false)
    {
        return {"Cannot evaluate this frame. Check the time and restore the A5 neutral rig."};
    }
    for (Vector3& position : mCandidate.Positions)
    {
        position = math::TransformPoint(mCandidate.Sample.MeshToWorld, position);
    }
    mCandidate.Revision = outRevision;
    return result;
}

bool AnimationPreview::Present(uint64 revision)
{
    if (revision == 0 || revision != mRequest || revision != mCandidate.Revision)
    {
        return false;
    }
    AnimationFrame previous = foundation::Move(mFrame);
    mFrame = foundation::Move(mCandidate);
    mCandidate = foundation::Move(previous);
    refresh();
    return true;
}

const AnimationFrame& AnimationPreview::GetFrame() const noexcept
{
    return mFrame;
}

void AnimationPreview::refresh()
{
    if (mSurfaceOrNull != nullptr)
    {
        mSurfaceOrNull->update();
    }
    else
    {
        update();
    }
}

void AnimationPreview::SetView(int degrees, bool shouldFrame)
{
    const float32 angle = math::DegreesToRadians(static_cast<float32>(degrees));
    mAcross = {math::Cos(angle), 0, -math::Sin(angle)};
    mForward = {math::Sin(angle), 0, math::Cos(angle)};
    mShouldFrame = shouldFrame;
    refresh();
}
float64 AnimationPreview::scale() const
{
    return qMin(width(), height()) / (mShouldFrame == true ? DETAIL_HEIGHT : VIEW_HEIGHT);
}
QPointF AnimationPreview::Project(Vector3 pointWorld) const
{
    const Vector3 centre = mShouldFrame == true ? mFrame.Sample.ElbowWorld
                                                : mFrame.Sample.MeshToWorld.Translation + Vector3{0, CENTRE_HEIGHT, 0};
    const Vector3 delta = pointWorld - centre;
    return {width() * 0.5 + scale() * static_cast<float64>(math::Dot(mAcross, delta)),
            height() * 0.5 - scale() * static_cast<float64>(delta.Y)};
}
Vector3 AnimationPreview::UnprojectDelta(QPointF delta) const
{
    return mAcross * static_cast<float32>(delta.x() / scale()) -
           Vector3{0, static_cast<float32>(delta.y() / scale()), 0};
}
void AnimationPreview::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (mSurfaceOrNull != nullptr)
    {
        mSurfaceOrNull->setGeometry(rect());
    }
}

void AnimationPreview::paintEvent(QPaintEvent*)
{
    if (mSurfaceOrNull == nullptr)
    {
        QPainter painter(this);
        Draw(painter);
        painter.end();
        RecordPresentation();
    }
}
void AnimationPreview::RecordPresentation()
{
    setProperty("presentedRevision", QVariant::fromValue(mPainted));
}
void AnimationPreview::Draw(QPainter& inoutPainter)
{
    QPainter& painter = inoutPainter;
    painter.fillRect(rect(), BACKGROUND);
    if (mFrame.Revision == 0)
    {
        return;
    }
    constexpr QRgb GRID_RGB = 0x23313e;
    painter.setPen(QColor(GRID_RGB));
    for (int x = width() / 2 % GRID_STEP; x < width(); x += GRID_STEP)
    {
        painter.drawLine(x, 0, x, height());
    }
    for (int y = height() / 2 % GRID_STEP; y < height(); y += GRID_STEP)
    {
        painter.drawLine(0, y, width(), y);
    }
    const foundation::Array<uint32>& indices = mAssets.Rig.Levels[0].Indices;
    const foundation::Array<Vector3>& points = mFrame.Positions;
    for (usize i = 0; i < mFaces.GetSize(); ++i)
    {
        const usize first = i * CORNERS;
        mFaces[i] = {
            first,
            math::Dot(points[indices[first]] + points[indices[first + 1]] + points[indices[first + 2]], mForward)};
    }
    foundation::Sort(mFaces.GetData(), mFaces.GetSize(), [](const Face& left, const Face& right) {
        return left.Depth < right.Depth;
    });
    for (const Face& face : mFaces)
    {
        const Vector3 a = points[indices[face.First]];
        const Vector3 b = points[indices[face.First + 1]];
        const Vector3 c = points[indices[face.First + 2]];
        Vector3 normal;
        if (math::TryNormalize(math::Cross(b - a, c - a), normal) != math::MathStatus::Success)
        {
            continue;
        }
        const int shade = BASE_SHADE + static_cast<int>(SHADE_RANGE * math::Max(0.0F, math::Dot(normal, LIGHT)));
        const QColor tint(shade - WARMTH, shade, shade + HIGHLIGHT);
        if (math::Dot(normal, mForward) <= 0)
        {
            continue;
        }
        painter.setPen(tint);
        painter.setBrush(tint);
        const foundation::StaticArray<QPointF, CORNERS> triangle{{Project(a), Project(b), Project(c)}};
        painter.drawConvexPolygon(triangle.GetData(), CORNERS);
    }
    painter.setRenderHint(QPainter::Antialiasing);
    if (mFrame.Edit.IsWalking == true && mFrame.Edit.CarryWeight > 0)
    {
        const auto projectTool = [&](usize corner) {
            return Project(math::TransformPoint(mFrame.Sample.ToolToWorld, mTool.Positions[mTool.Indices[corner]]));
        };
        painter.setPen(BACKGROUND);
        painter.setBrush(AXIS);
        for (usize i = 0; i < mTool.Indices.GetSize(); i += CORNERS)
        {
            const foundation::StaticArray<QPointF, CORNERS> triangle{
                {projectTool(i), projectTool(i + 1), projectTool(i + 2)}};
            painter.drawConvexPolygon(triangle.GetData(), CORNERS);
        }
    }
    const EditSample& sample = mFrame.Sample;
    const QPointF hand = Project(sample.WristWorld);
    if (mFrame.HasTrail == true)
    {
        painter.setPen(QPen(TRACE, 2));
        for (usize i = 1; i <= TRAIL_INTERVALS; ++i)
        {
            painter.drawLine(Project(mFrame.Trail[i - 1]), Project(mFrame.Trail[i]));
            painter.drawEllipse(Project(mFrame.Trail[i]), 1, 1);
        }
    }
    if (mFrame.Edit.IsWalking == false)
    {
        painter.setPen(QPen(AXIS, 2));
        const QPointF end = Project(sample.ElbowWorld + sample.AxisWorld * AXIS_LENGTH);
        painter.drawLine(Project(sample.ElbowWorld), end);
        painter.drawEllipse(end, 2, 2);
        painter.drawText(LABEL_OFFSET, TEXT_HEIGHT * 2, QStringLiteral("Elbow · local X"));
        if (mFrame.Edit.ShouldPin == true)
        {
            const QPointF pin = Project(sample.SoleWorld);
            painter.setPen(QPen(PLANT, 2));
            painter.setBrush(BACKGROUND);
            painter.drawRect(QRectF(pin - QPointF(PIN, PIN), QSizeF(PIN * 2, PIN * 2)));
            painter.drawText(LABEL_OFFSET, height() - LABEL_OFFSET, QStringLiteral("Right sole · pinned"));
        }
        painter.setBrush(TRACE);
        painter.setPen(QPen(BACKGROUND, 2));
        painter.drawEllipse(hand, MARKER, MARKER);
    }
    painter.setPen(TRACE);
    painter.drawText(LABEL_OFFSET,
                     TEXT_HEIGHT,
                     QStringLiteral("%1 s   /   %2")
                         .arg(mFrame.Seconds, 0, 'f', TIME_DIGITS)
                         .arg(mFrame.Edit.IsWalking == true ? QStringLiteral("Walk") : QStringLiteral("Left wrist")));
    mPainted = mFrame.Revision;
}
} // namespace ludus::editor
