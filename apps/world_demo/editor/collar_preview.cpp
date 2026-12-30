#include "internal/assembly_preview.h"

#include "assembly/collar_world.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QCheckBox>
#include <QColor>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPen>
#include <QPolygonF>
#include <QPushButton>
#include <QSlider>
#include <QVBoxLayout>
#include <QWidget>

namespace ludus::editor
{
namespace
{
using namespace world_demo::collar;
using foundation::math::Vector3d;
constexpr int MINIMUM_WIDTH = 580;
constexpr int MINIMUM_HEIGHT = 360;
constexpr int MARGIN = 22;
constexpr int LEGEND_HEIGHT = 30;
constexpr float64 SPAN = 0.69;
constexpr float64 CENTRE = 0.43;
constexpr float64 TOP = 0.29;
constexpr float64 DEPTH_SCALE = 0.55;
constexpr float64 TILT = 0.20;
constexpr float64 PROFILE = 0.81;
constexpr float64 PROFILE_SCALE = 4;
constexpr float64 BUTTON_RADIUS = 7;
constexpr int TRIM_WIDTH = 5;
constexpr int SEAM_WIDTH = 3;
constexpr float64 MS_PER_SECOND = 1000;
constexpr int MILLIMETRE_DIGITS = 2;
constexpr uint32 BACKGROUND = 0x101D29;
constexpr uint32 TEXT = 0xD5E3EB;
constexpr uint32 LINING_COLOR = 0xDB7953;
constexpr uint32 SHELL_COLOR = 0x297F89;
constexpr uint32 WIRE = 0x56A8AA;
constexpr uint32 BODY_COLOR = 0x8092A6;
constexpr uint32 TRIM_COLOR = 0xF6CD78;
constexpr float64 PERCENT = 100;
constexpr uint32 OVERLOAD_COLOR = 0xFF5949;
constexpr uint32 SEAM_COLOR = 0xF6F8F9;

class CollarView final : public QWidget
{
public:
    explicit CollarView(QWidget& inoutParent) : QWidget(&inoutParent)
    {
        setMinimumSize(MINIMUM_WIDTH, MINIMUM_HEIGHT);
    }

    bool TryShow(uint32 tick, CollarLevel level, bool hasLocalLoad)
    {
        if (mPlayer.GetFit().Seam == 0)
        {
            GenerationByteWriter bytes;
            if (TryCookCollar(MakeStormCollar(), bytes) != CollarIssue::None ||
                mPlayer.TryLoad(bytes.GetBytes()) == false)
            {
                return false;
            }
        }
        if (TryPreviewReach(tick, level, mPlayer, mMesh, hasLocalLoad) == false)
        {
            return false;
        }
        update();
        return true;
    }

    [[nodiscard]] QString Describe(uint32 tick) const
    {
        const CollarFrame& frame = mPlayer.GetFrame();
        const content::garment_format::CollarHeader& fit = mPlayer.GetFit();
        const float64 opening =
            foundation::math::Distance(mMesh.Shell.GetLast().Position, mMesh.Lining.GetLast().Position);
        return QStringLiteral("Tick %1 / %2   ·   %3 ms\n\nFitted span   %4 mm\nDrop   %5 mm\nYoke seam   %6\n\n"
                              "Body contacts   %7\nFold contacts   %8\nHem gap   %9 mm\n\n"
                              "Yoke stretch  ·  left %10%   right %11%\nMean extension   %12%\n%13")
            .arg(tick)
            .arg(REACH_TICKS)
            .arg(tick * TICK_SECONDS * MS_PER_SECOND, 0, 'f', 1)
            .arg(fit.Width)
            .arg(fit.Drop)
            .arg(fit.Seam)
            .arg(frame.BodyContacts)
            .arg(frame.FoldContacts)
            .arg(opening * content::garment_format::MM_PER_METRE, 0, 'f', MILLIMETRE_DIGITS)
            .arg(mMesh.Fit.Left * PERCENT, 0, 'f', 1)
            .arg(mMesh.Fit.Right * PERCENT, 0, 'f', 1)
            .arg(mMesh.Fit.Mean * PERCENT, 0, 'f', 1)
            .arg(foundation::math::Max(mMesh.Fit.Left, mMesh.Fit.Right) > STRETCH_LIMIT
                     ? QStringLiteral("Over 4% · reduce the test pull")
                     : QStringLiteral("Within 4% yoke limit"));
    }

private:
    CollarPlayback mPlayer;
    CollarMesh mMesh;

    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), QColor(BACKGROUND));
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QColor(TEXT));
        painter.drawText(MARGIN, LEGEND_HEIGHT, QStringLiteral("Shoulder view"));
        painter.drawText(MARGIN,
                         height() - MARGIN,
                         QStringLiteral("White  /  stitched yoke      Gold  /  button and trim"));
        if (mPlayer.GetFit().Seam == 0)
        {
            return;
        }
        const float64 scale = foundation::math::Min(width() / SPAN, height() / 0.5);
        const auto project = [&](Vector3d point) {
            return QPointF(width() * CENTRE + scale * (point.X - point.Z * DEPTH_SCALE),
                           height() * TOP - scale * (point.Y + point.Z * 0.5 + point.X * TILT));
        };
        const auto drawPanel = [&](const RenderPanel& panel, const QColor& fill, const QPen& stroke) {
            painter.setPen(stroke);
            painter.setBrush(fill);
            for (usize row = 1; row < RENDER_SIDE; ++row)
            {
                for (usize column = 1; column < RENDER_SIDE; ++column)
                {
                    const usize i = row * RENDER_SIDE + column;
                    QPolygonF cell;
                    cell << project(panel[i - RENDER_SIDE - 1].Position) << project(panel[i - RENDER_SIDE].Position)
                         << project(panel[i].Position) << project(panel[i - 1].Position);
                    painter.drawPolygon(cell);
                }
            }
        };
        drawPanel(mMesh.Lining, QColor(LINING_COLOR), QPen(QColor(LINING_COLOR), 1));
        drawPanel(mMesh.Shell, QColor(SHELL_COLOR), QPen(QColor(WIRE), 1));
        for (usize i = 1; i < RENDER_SIDE; ++i)
        {
            const float64 stretch = i <= RENDER_SIDE / 2 ? mMesh.Fit.Left : mMesh.Fit.Right;
            painter.setPen(QPen(QColor(stretch > STRETCH_LIMIT ? OVERLOAD_COLOR : SEAM_COLOR), SEAM_WIDTH));
            painter.drawLine(project(mMesh.Shell[i - 1].Position), project(mMesh.Shell[i].Position));
        }
        painter.setPen(QPen(QColor(TRIM_COLOR), TRIM_WIDTH));
        for (usize i = 1; i < RENDER_SIDE; ++i)
        {
            painter.drawLine(project(mMesh.Shell[TRIM + i - 1].Position), project(mMesh.Shell[TRIM + i].Position));
        }
        painter.setBrush(QColor(TRIM_COLOR));
        painter.drawEllipse(project(mMesh.Shell[BUTTON].Position), BUTTON_RADIUS, BUTTON_RADIUS);

        // Exaggerate only the gap in the profile. Remove the body's slope to keep the comparison readable.
        const CollarFrame& frame = mPlayer.GetFrame();
        const float64 origin = width() * PROFILE;
        painter.setPen(QColor(TEXT));
        painter.drawText(QPointF(origin - MARGIN, LEGEND_HEIGHT), QStringLiteral("Section"));
        const auto drawSection = [&](const CollarGrid& grid, uint32 color) {
            QPolygonF line;
            for (usize i = content::garment_format::SIDE / 2; i < grid.GetSize(); i += content::garment_format::SIDE)
            {
                line << QPointF(origin + scale * PROFILE_SCALE * (grid[i].Z - frame.Body[i].Z),
                                height() * TOP - scale * grid[i].Y);
            }
            painter.setPen(QPen(QColor(color), SEAM_WIDTH));
            painter.drawPolyline(line);
        };
        drawSection(frame.Body, BODY_COLOR);
        drawSection(frame.Lining, LINING_COLOR);
        drawSection(frame.Shell, WIRE);
        painter.setPen(QColor(TEXT));
        painter.drawText(QPointF(origin - MARGIN, height() - MARGIN), QStringLiteral("4× depth"));
    }
};
} // namespace

QWidget* CreateCollarPreview(QWidget& inoutParent)
{
    QWidget* page = new QWidget(&inoutParent);
    QHBoxLayout* columns = new QHBoxLayout(page);
    CollarView* view = new CollarView(*page);
    columns->addWidget(view, 2);
    QVBoxLayout* controls = new QVBoxLayout();
    columns->addLayout(controls, 1);
    controls->addWidget(new QLabel(QStringLiteral("<b>Storm collar</b><br>Two-layer shoulder fit"), page));
    QLabel* status = new QLabel(page);
    status->setObjectName(QStringLiteral("collarStatus"));
    status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    status->setWordWrap(true);
    controls->addWidget(status);
    controls->addStretch();
    controls->addWidget(new QLabel(QStringLiteral("Neutral           Reach           Recovery"), page));
    QSlider* time = new QSlider(Qt::Horizontal, page);
    time->setObjectName(QStringLiteral("collarTick"));
    time->setRange(0, REACH_TICKS);
    time->setValue(BENT_TICK);
    controls->addWidget(time);
    QCheckBox* pull = new QCheckBox(QStringLiteral("Test a pull on the left yoke"), page);
    pull->setObjectName(QStringLiteral("collarPull"));
    controls->addWidget(pull);
    QCheckBox* bound = new QCheckBox(QStringLiteral("Distant LOD · bind to shoulder"), page);
    bound->setObjectName(QStringLiteral("collarBound"));
    controls->addWidget(bound);
    QPushButton* reset = new QPushButton(QStringLiteral("Reset to neutral"), page);
    reset->setObjectName(QStringLiteral("collarReset"));
    controls->addWidget(reset);
    const auto refresh = [view, status, time, bound, pull] {
        const uint32 tick = static_cast<uint32>(time->value());
        const CollarLevel level = bound->isChecked() == true ? CollarLevel::Bound : CollarLevel::Dynamic;
        status->setText(
            view->TryShow(tick, level, pull->isChecked()) == true
                ? view->Describe(tick)
                : QStringLiteral("Could not publish tick %1. Reset to neutral and retry the reach.").arg(tick));
    };
    QObject::connect(time, &QSlider::valueChanged, page, refresh);
    QObject::connect(bound, &QCheckBox::toggled, page, refresh);
    QObject::connect(pull, &QCheckBox::toggled, page, refresh);
    QObject::connect(bound, &QCheckBox::toggled, pull, &QWidget::setDisabled);
    QObject::connect(reset, &QPushButton::clicked, page, [time] { time->setValue(0); });
    refresh();
    return page;
}
} // namespace ludus::editor
