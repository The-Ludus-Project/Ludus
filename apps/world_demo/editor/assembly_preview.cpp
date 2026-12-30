#include "internal/assembly_preview.h"

#include "assembly/assembly_world.h"

#include <ludus/foundation/base/core.h>

#include <QColor>
#include <QComboBox>
#include <QDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPushButton>
#include <QSlider>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace world_demo::assembly;

constexpr int DIALOG_MIN_WIDTH = 1040;
constexpr int DIALOG_MIN_HEIGHT = 640;
constexpr int CANVAS_MIN_WIDTH = 340;
constexpr int CANVAS_MIN_HEIGHT = 300;
constexpr int MAX_SWIM_SLIDER = 23;
constexpr double BYTES_PER_KIB = 1024.0;
constexpr uint32 COLOR_SLATE = 0x4A6B82U;
constexpr uint32 COLOR_AMBER = 0xD89A3CU;
constexpr uint32 COLOR_KELP = 0x4C8C57U;
constexpr uint32 COLOR_FALLBACK = 0x6E7881U;
constexpr uint32 HEAVY_TORSO_VERT_THRESHOLD = 500U;
// ludus-style: magic-number QPainter schematic layout and palette constants
constexpr int CANVAS_MARGIN = 12;
constexpr int CAPTION_X = 14;
constexpr int CAPTION_Y = 24;
constexpr int FOOTER_OFFSET_Y = 14;
constexpr int SLOT_COL_SLOT = 0;
constexpr int SLOT_COL_PART = 1;
constexpr int SLOT_COL_SOCKET = 2;
constexpr int SLOT_COL_MESH = 3;
constexpr int SLOT_COL_MATERIAL = 4;
constexpr int SLOT_COL_SOURCE = 5;
constexpr int SLOT_COL_REUSE = 6;
constexpr int SLOT_COL_COUNT = 7;
constexpr int LAYOUT_STRETCH_LEFT = 3;
constexpr int LAYOUT_STRETCH_RIGHT = 2;
constexpr double CANVAS_BASE_SCALE = 320.0;
constexpr double AQUATIC_PIXELS_PER_METRE = 0.72;
constexpr double CHASSIS_VIEW_SPAN_METRES = 3.4;
constexpr double WHEEL_SWEEP_RADIUS_M = 0.36;
constexpr double WHEEL_HALF_WIDTH_M = 0.14;
constexpr double WHEEL_HALF_LENGTH_M = 0.32;
constexpr double COM_CROSSHAIR_PX = 10.0;
constexpr double BEACON_RADIUS_M = 0.14;
constexpr double FRAME_HALF_WIDTH_M = 0.58;
constexpr double FRAME_HALF_LENGTH_M = 1.25;
constexpr double CHASSIS_WHEEL_HALF_TRACK_M = 0.8;
constexpr double CHASSIS_WHEEL_HALF_BASE_M = 1.1;
constexpr uint32 PALETTE_WARDROBE_BG = 0x181E26U;
constexpr uint32 PALETTE_WARDROBE_GRID = 0x2E3846U;
constexpr uint32 PALETTE_OUTLINE_LIGHT = 0xD7E0EAU;
constexpr uint32 PALETTE_HARNESS_OVERRIDE_PEN = 0xFFE8A8U;
constexpr uint32 PALETTE_HARNESS_DEFAULT_PEN = 0xD2E4F0U;
constexpr uint32 PALETTE_SOCKET_DOT = 0xF5F8FCU;
constexpr uint32 PALETTE_TEXT_LIGHT = 0xDCE6F0U;
constexpr uint32 PALETTE_AQUATIC_BG = 0x101E2CU;
constexpr uint32 PALETTE_AQUATIC_LINE = 0x345672U;
constexpr uint32 PALETTE_AQUATIC_BODY = 0xDC3A80A8U;
constexpr uint32 PALETTE_AQUATIC_BODY_PEN = 0xBAE2F8U;
constexpr uint32 PALETTE_AQUATIC_FIN = 0xDC56B4C8U;
constexpr uint32 PALETTE_AQUATIC_TAIL = 0xE1E0984AU;
constexpr uint32 PALETTE_LANDMARK_DOT = 0xFFF0B2U;
constexpr uint32 PALETTE_CHASSIS_BG = 0x1C1E22U;
constexpr uint32 PALETTE_CHASSIS_FRAME = 0x444E5CU;
constexpr uint32 PALETTE_SWEEP_FILL = 0x2DB4C878U;
constexpr uint32 PALETTE_SWEEP_PEN = 0xA0C67CU;
constexpr uint32 PALETTE_WHEEL_FILL = 0x262A2EU;
constexpr uint32 PALETTE_WHEEL_PEN = 0xE1E4E8U;
constexpr uint32 PALETTE_BEACON_ALT = 0xE09840U;
constexpr uint32 PALETTE_BEACON_BASE = 0x58A8E0U;
constexpr uint32 PALETTE_COM_CROSSHAIR = 0xF6625CU;
constexpr double WARDROBE_CENTER_Y_RATIO = 0.54;
constexpr double WARDROBE_GRID_STEP_PX = 36.0;
constexpr int WARDROBE_GRID_HALF_COUNT = 3;
constexpr double TORSO_HEAVY_WIDTH_PX = 136.0;
constexpr double TORSO_LIGHT_WIDTH_PX = 108.0;
constexpr double TORSO_HEAVY_HEIGHT_PX = 116.0;
constexpr double TORSO_LIGHT_HEIGHT_PX = 88.0;
constexpr double TORSO_CORNER_RADIUS_PX = 34.0;
constexpr double CREST_LEFT_X_PX = 36.0;
constexpr double CREST_TOP_Y_RATIO = 0.45;
constexpr double CREST_PEAK_OFFSET_X_PX = 8.0;
constexpr double CREST_PEAK_HEIGHT_PX = 64.0;
constexpr double CREST_RIGHT_X_PX = 44.0;
constexpr double HARNESS_HALF_WIDTH_PX = 28.0;
constexpr double HARNESS_WIDTH_PX = 56.0;
constexpr double HARNESS_HEIGHT_RATIO = 1.12;
constexpr double HARNESS_TOP_RATIO = 0.56;
constexpr double HARNESS_RADIUS_PX = 10.0;
constexpr double HARNESS_PEN_WIDTH = 2.5;
constexpr double SOCKET_DOT_RADIUS_PX = 5.0;
constexpr double SOCKET_PEN_WIDTH = 1.5;
constexpr double SOCKET_MID_RATIO = 0.28;
constexpr double SOCKET_TOP_RATIO = 0.48;
constexpr double AQUATIC_CENTER_RATIO = 0.52;
constexpr double DORSAL_BASE_FRONT_PX = 26.0;
constexpr double DORSAL_BASE_BACK_PX = 30.0;
constexpr double TAIL_OFFSET_SCALE = 0.35;
constexpr double TAIL_TIP_SCALE = 0.25;
constexpr double LANDMARK_DOT_RADIUS_PX = 4.0;
constexpr int WHEEL_CORNER_RADIUS_PX = 4;
constexpr int CHASSIS_WHEEL_COUNT = 4;

[[nodiscard]] QColor MakeMaterialColor(uint32 materialId)
{
    switch (materialId)
    {
        case MATERIAL_SLATE_SHARED:
            return QColor::fromRgb(COLOR_SLATE);
        case MATERIAL_AMBER_OVERRIDE:
            return QColor::fromRgb(COLOR_AMBER);
        case MATERIAL_KELP_OVERRIDE:
            return QColor::fromRgb(COLOR_KELP);
        default:
            return QColor::fromRgb(COLOR_FALLBACK);
    }
}

[[nodiscard]] QString MakeDigestSnippet(const GenerationDigest& digest)
{
    QString text;
    constexpr usize SHOWN_BYTES = 6;
    constexpr int HEX_BASE = 16;
    for (usize i = 0; i < SHOWN_BYTES; ++i)
    {
        text += QStringLiteral("%1").arg(digest.Data[i], 2, HEX_BASE, QLatin1Char('0'));
    }
    return text;
}

class WardrobeCanvas final : public QWidget
{
public:
    explicit WardrobeCanvas(QWidget* parentOrNull = nullptr) : QWidget(parentOrNull)
    {
        setMinimumSize(CANVAS_MIN_WIDTH, CANVAS_MIN_HEIGHT);
    }

    void SetWardrobe(const ResolvedWardrobe& resolved)
    {
        mTorsoColor = MakeMaterialColor(MATERIAL_SLATE_SHARED);
        mHarnessColor = MakeMaterialColor(MATERIAL_SLATE_SHARED);
        mCrestColor = MakeMaterialColor(MATERIAL_SLATE_SHARED);
        mHasCrest = false;
        mHasHeavyTorso = false;
        mHasHarnessOverride = false;
        for (usize i = 0; i < resolved.Bindings.GetSize(); ++i)
        {
            const ResolvedSlotBinding& binding = resolved.Bindings[i];
            if (binding.SlotId == SLOT_TORSO)
            {
                mTorsoColor = MakeMaterialColor(binding.MaterialId);
                mHasHeavyTorso = binding.VertexCount > HEAVY_TORSO_VERT_THRESHOLD;
            }
            else if (binding.SlotId == SLOT_HARNESS)
            {
                mHarnessColor = MakeMaterialColor(binding.MaterialId);
                mHasHarnessOverride = binding.MaterialSource == MaterialSourceKind::ExplicitOverride;
            }
            else if (binding.SlotId == SLOT_CREST)
            {
                mCrestColor = MakeMaterialColor(binding.MaterialId);
                mHasCrest = true;
            }
        }
        mChoiceId = resolved.ChoiceId;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.fillRect(rect(), QColor::fromRgb(PALETTE_WARDROBE_BG));

        const double centerX = width() * 0.5;
        const double centerY = height() * WARDROBE_CENTER_Y_RATIO;
        const int minDim = width() < height() ? width() : height();
        const double scale = static_cast<double>(minDim) / CANVAS_BASE_SCALE;

        // Subtle horizon grid.
        painter.setPen(QPen(QColor::fromRgb(PALETTE_WARDROBE_GRID), 1));
        for (int step = -WARDROBE_GRID_HALF_COUNT; step <= WARDROBE_GRID_HALF_COUNT; ++step)
        {
            const int y = static_cast<int>(centerY + step * WARDROBE_GRID_STEP_PX * scale);
            painter.drawLine(CANVAS_MARGIN, y, width() - CANVAS_MARGIN, y);
        }

        // Draw torso hull silhouette.
        painter.setPen(QPen(QColor::fromRgb(PALETTE_OUTLINE_LIGHT), 2));
        painter.setBrush(mTorsoColor);
        const double torsoWidth = (mHasHeavyTorso ? TORSO_HEAVY_WIDTH_PX : TORSO_LIGHT_WIDTH_PX) * scale;
        const double torsoHeight = (mHasHeavyTorso ? TORSO_HEAVY_HEIGHT_PX : TORSO_LIGHT_HEIGHT_PX) * scale;
        painter.drawRoundedRect(
            QRectF(centerX - torsoWidth * 0.5, centerY - torsoHeight * 0.5, torsoWidth, torsoHeight),
            TORSO_CORNER_RADIUS_PX * scale,
            TORSO_CORNER_RADIUS_PX * scale);

        // Draw optional dorsal crest slot.
        if (mHasCrest == true)
        {
            QPainterPath crest;
            crest.moveTo(centerX - CREST_LEFT_X_PX * scale, centerY - torsoHeight * CREST_TOP_Y_RATIO);
            crest.lineTo(centerX - CREST_PEAK_OFFSET_X_PX * scale,
                         centerY - torsoHeight * CREST_TOP_Y_RATIO - CREST_PEAK_HEIGHT_PX * scale);
            crest.lineTo(centerX + CREST_RIGHT_X_PX * scale, centerY - torsoHeight * CREST_TOP_Y_RATIO);
            crest.closeSubpath();
            painter.setBrush(mCrestColor);
            painter.drawPath(crest);
        }

        // Draw shared harness part across both outfits.
        painter.setBrush(mHarnessColor);
        painter.setPen(
            QPen(QColor::fromRgb(mHasHarnessOverride ? PALETTE_HARNESS_OVERRIDE_PEN : PALETTE_HARNESS_DEFAULT_PEN),
                 HARNESS_PEN_WIDTH));
        painter.drawRoundedRect(QRectF(centerX - HARNESS_HALF_WIDTH_PX * scale,
                                       centerY - torsoHeight * HARNESS_TOP_RATIO,
                                       HARNESS_WIDTH_PX * scale,
                                       torsoHeight * HARNESS_HEIGHT_RATIO),
                                HARNESS_RADIUS_PX * scale,
                                HARNESS_RADIUS_PX * scale);

        // Socket anchor markers.
        painter.setBrush(QColor::fromRgb(PALETTE_SOCKET_DOT));
        painter.setPen(QPen(QColor::fromRgb(PALETTE_WARDROBE_BG), SOCKET_PEN_WIDTH));
        painter.drawEllipse(QPointF(centerX, centerY), SOCKET_DOT_RADIUS_PX * scale, SOCKET_DOT_RADIUS_PX * scale);
        painter.drawEllipse(QPointF(centerX, centerY - torsoHeight * SOCKET_MID_RATIO),
                            SOCKET_DOT_RADIUS_PX * scale,
                            SOCKET_DOT_RADIUS_PX * scale);
        if (mHasCrest == true)
        {
            painter.drawEllipse(QPointF(centerX, centerY - torsoHeight * SOCKET_TOP_RATIO),
                                SOCKET_DOT_RADIUS_PX * scale,
                                SOCKET_DOT_RADIUS_PX * scale);
        }

        painter.setPen(QColor::fromRgb(PALETTE_TEXT_LIGHT));
        const QString caption = mChoiceId == OUTFIT_DEEP_SEA_GUARD
                                    ? QStringLiteral("Accepted: Deep-Sea Guard (3 slots, shared harness)")
                                    : QStringLiteral("Accepted: Coastal Scout (2 slots, shared harness)");
        painter.drawText(CAPTION_X, CAPTION_Y, caption);
        painter.drawText(CAPTION_X,
                         height() - FOOTER_OFFSET_Y,
                         mHasHarnessOverride ? QStringLiteral("Harness material: Override")
                                             : QStringLiteral("Harness material: Inherited (shared)"));
    }

private:
    QColor mTorsoColor = MakeMaterialColor(MATERIAL_SLATE_SHARED);
    QColor mHarnessColor = MakeMaterialColor(MATERIAL_SLATE_SHARED);
    QColor mCrestColor = MakeMaterialColor(MATERIAL_SLATE_SHARED);
    bool mHasCrest = false;
    bool mHasHeavyTorso = false;
    bool mHasHarnessOverride = false;
    uint32 mChoiceId = OUTFIT_COASTAL_SCOUT;
};

class AquaticCanvas final : public QWidget
{
public:
    explicit AquaticCanvas(QWidget* parentOrNull = nullptr) : QWidget(parentOrNull)
    {
        setMinimumSize(CANVAS_MIN_WIDTH, CANVAS_MIN_HEIGHT);
    }

    void SetData(const AquaticVariantCook& variant, const AquaticSwimEvaluation& evaluation, int frameIndex)
    {
        mParameters = variant.Parameters;
        mLandmarks = variant.Landmarks;
        mName = QString::fromUtf8(variant.Name.Data, static_cast<int>(variant.Name.Length));
        mTailSweepX.Clear();
        for (usize i = 0; i < evaluation.Samples.GetSize(); ++i)
        {
            (void)mTailSweepX.TryAdd(evaluation.Samples[i].TailUpperTip.X);
        }
        mFrameIndex = frameIndex;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.fillRect(rect(), QColor::fromRgb(PALETTE_AQUATIC_BG));

        const double centerX = width() * AQUATIC_CENTER_RATIO;
        const double centerY = height() * AQUATIC_CENTER_RATIO;
        const int minDim = width() < height() ? width() : height();
        const double pixelsPerMetre = static_cast<double>(minDim) * AQUATIC_PIXELS_PER_METRE;

        const auto mapSide = [centerX, centerY, pixelsPerMetre](const foundation::math::Vector3& point) {
            return QPointF(centerX + static_cast<double>(point.Z) * pixelsPerMetre,
                           centerY - static_cast<double>(point.Y) * pixelsPerMetre);
        };

        // Swim centerline.
        painter.setPen(QPen(QColor::fromRgb(PALETTE_AQUATIC_LINE), 1, Qt::DashLine));
        painter.drawLine(CAPTION_X, static_cast<int>(centerY), width() - CAPTION_X, static_cast<int>(centerY));

        // Body ellipse derived from authored parameters.
        const double bodyWidthPx = mParameters.BodyLengthMetres * pixelsPerMetre;
        const double bodyHeightPx = mParameters.BodyDepthMetres * pixelsPerMetre;
        painter.setBrush(QColor::fromRgba(PALETTE_AQUATIC_BODY));
        painter.setPen(QPen(QColor::fromRgb(PALETTE_AQUATIC_BODY_PEN), 2));
        painter.drawEllipse(QPointF(centerX, centerY), bodyWidthPx * 0.5, bodyHeightPx * 0.5);

        // Dorsal fin.
        QPainterPath dorsal;
        dorsal.moveTo(mapSide(mLandmarks[1].PositionBind) + QPointF(DORSAL_BASE_FRONT_PX, 0.0));
        dorsal.lineTo(mapSide(mLandmarks[2].PositionBind));
        dorsal.lineTo(mapSide(mLandmarks[1].PositionBind) - QPointF(DORSAL_BASE_BACK_PX, 0.0));
        dorsal.closeSubpath();
        painter.setBrush(QColor::fromRgba(PALETTE_AQUATIC_FIN));
        painter.drawPath(dorsal);

        // Caudal tail animated hint from matched clip frame.
        const double tailOffset =
            (mFrameIndex >= 0 && static_cast<usize>(mFrameIndex) < mTailSweepX.GetSize())
                ? static_cast<double>(mTailSweepX[static_cast<usize>(mFrameIndex)]) * pixelsPerMetre * TAIL_OFFSET_SCALE
                : 0.0;
        constexpr usize TAIL_BASE_INDEX = 7;
        constexpr usize TAIL_UPPER_INDEX = 8;
        constexpr usize TAIL_LOWER_INDEX = 9;
        QPainterPath tail;
        tail.moveTo(mapSide(mLandmarks[TAIL_BASE_INDEX].PositionBind));
        tail.lineTo(mapSide(mLandmarks[TAIL_UPPER_INDEX].PositionBind) + QPointF(0.0, tailOffset * TAIL_TIP_SCALE));
        tail.lineTo(mapSide(mLandmarks[TAIL_LOWER_INDEX].PositionBind) + QPointF(0.0, tailOffset * TAIL_TIP_SCALE));
        tail.closeSubpath();
        painter.setBrush(QColor::fromRgba(PALETTE_AQUATIC_TAIL));
        painter.drawPath(tail);

        // Landmark markers.
        painter.setBrush(QColor::fromRgb(PALETTE_LANDMARK_DOT));
        painter.setPen(QPen(QColor::fromRgb(PALETTE_AQUATIC_BG), SOCKET_PEN_WIDTH));
        for (usize i = 0; i < AQUATIC_LANDMARK_COUNT; ++i)
        {
            painter.drawEllipse(mapSide(mLandmarks[i].PositionBind), LANDMARK_DOT_RADIUS_PX, LANDMARK_DOT_RADIUS_PX);
        }

        painter.setPen(QColor::fromRgb(PALETTE_TEXT_LIGHT));
        painter.drawText(CAPTION_X,
                         CAPTION_Y,
                         QStringLiteral("Accepted variant: %1 (frame %2)").arg(mName).arg(mFrameIndex));
        painter.drawText(CAPTION_X,
                         height() - FOOTER_OFFSET_Y,
                         QStringLiteral("Depth %1 m · Dorsal %2 m · Tail %3 m")
                             .arg(mParameters.BodyDepthMetres, 0, 'f', 2)
                             .arg(mParameters.DorsalFinHeightMetres, 0, 'f', 2)
                             .arg(mParameters.TailFinHeightMetres, 0, 'f', 2));
    }

private:
    AquaticShapeParameters mParameters;
    foundation::StaticArray<AquaticLandmark, AQUATIC_LANDMARK_COUNT> mLandmarks{};
    foundation::Array<foundation::float32> mTailSweepX;
    QString mName;
    int mFrameIndex = 0;
};

class ChassisCanvas final : public QWidget
{
public:
    explicit ChassisCanvas(QWidget* parentOrNull = nullptr) : QWidget(parentOrNull)
    {
        setMinimumSize(CANVAS_MIN_WIDTH, CANVAS_MIN_HEIGHT);
    }

    void SetChassis(const CookedChassisAssembly& assembly, bool hasDecorativeTint)
    {
        mWheelbase = assembly.WheelbaseMetres;
        mCenterOfMass = assembly.Physics.CenterOfMassChassis;
        mHasDecorativeTint = hasDecorativeTint;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.fillRect(rect(), QColor::fromRgb(PALETTE_CHASSIS_BG));

        const double centerX = width() * 0.5;
        const double centerY = height() * AQUATIC_CENTER_RATIO;
        const int minDim = width() < height() ? width() : height();
        const double scale = static_cast<double>(minDim) / CHASSIS_VIEW_SPAN_METRES;

        // Frame rectangle (top-down X-Z).
        painter.setBrush(QColor::fromRgb(PALETTE_CHASSIS_FRAME));
        painter.setPen(QPen(QColor::fromRgb(PALETTE_OUTLINE_LIGHT), 2));
        painter.drawRoundedRect(QRectF(centerX - FRAME_HALF_WIDTH_M * scale,
                                       centerY - FRAME_HALF_LENGTH_M * scale,
                                       2.0 * FRAME_HALF_WIDTH_M * scale,
                                       2.0 * FRAME_HALF_LENGTH_M * scale),
                                CANVAS_MARGIN,
                                CANVAS_MARGIN);

        // Wheels and steering sweep circles.
        const double wheelPositions[CHASSIS_WHEEL_COUNT][2]{
            {-CHASSIS_WHEEL_HALF_TRACK_M, CHASSIS_WHEEL_HALF_BASE_M},
            {CHASSIS_WHEEL_HALF_TRACK_M, CHASSIS_WHEEL_HALF_BASE_M},
            {-CHASSIS_WHEEL_HALF_TRACK_M, -CHASSIS_WHEEL_HALF_BASE_M},
            {CHASSIS_WHEEL_HALF_TRACK_M, -CHASSIS_WHEEL_HALF_BASE_M},
        };
        for (int i = 0; i < CHASSIS_WHEEL_COUNT; ++i)
        {
            const double px = centerX + wheelPositions[i][0] * scale;
            const double py = centerY - wheelPositions[i][1] * scale;
            painter.setBrush(QColor::fromRgba(PALETTE_SWEEP_FILL));
            painter.setPen(QPen(QColor::fromRgb(PALETTE_SWEEP_PEN), 1, Qt::DashLine));
            painter.drawEllipse(QPointF(px, py), WHEEL_SWEEP_RADIUS_M * scale, WHEEL_SWEEP_RADIUS_M * scale);
            painter.setBrush(QColor::fromRgb(PALETTE_WHEEL_FILL));
            painter.setPen(QPen(QColor::fromRgb(PALETTE_WHEEL_PEN), SOCKET_PEN_WIDTH));
            painter.drawRoundedRect(QRectF(px - WHEEL_HALF_WIDTH_M * scale,
                                           py - WHEEL_HALF_LENGTH_M * scale,
                                           2.0 * WHEEL_HALF_WIDTH_M * scale,
                                           2.0 * WHEEL_HALF_LENGTH_M * scale),
                                    WHEEL_CORNER_RADIUS_PX,
                                    WHEEL_CORNER_RADIUS_PX);
        }

        // Decorative roof beacon.
        painter.setBrush(QColor::fromRgb(mHasDecorativeTint ? PALETTE_BEACON_ALT : PALETTE_BEACON_BASE));
        painter.setPen(QPen(QColor::fromRgb(PALETTE_SOCKET_DOT), SOCKET_PEN_WIDTH));
        painter.drawEllipse(QPointF(centerX, centerY), BEACON_RADIUS_M * scale, BEACON_RADIUS_M * scale);

        // Center of mass crosshair.
        const double comX = centerX + mCenterOfMass.X * scale;
        const double comY = centerY - mCenterOfMass.Z * scale;
        painter.setPen(QPen(QColor::fromRgb(PALETTE_COM_CROSSHAIR), 2));
        painter.drawLine(static_cast<int>(comX - COM_CROSSHAIR_PX),
                         static_cast<int>(comY),
                         static_cast<int>(comX + COM_CROSSHAIR_PX),
                         static_cast<int>(comY));
        painter.drawLine(static_cast<int>(comX),
                         static_cast<int>(comY - COM_CROSSHAIR_PX),
                         static_cast<int>(comX),
                         static_cast<int>(comY + COM_CROSSHAIR_PX));

        painter.setPen(QColor::fromRgb(PALETTE_TEXT_LIGHT));
        painter.drawText(
            CAPTION_X,
            CAPTION_Y,
            QStringLiteral("Top-down chassis sockets & wheel sweep (wheelbase %1 m)").arg(mWheelbase, 0, 'f', 2));
        painter.drawText(CAPTION_X,
                         height() - FOOTER_OFFSET_Y,
                         QStringLiteral("Red crosshair: aggregated Center of Mass"));
    }

private:
    static constexpr double DEFAULT_WHEELBASE_M = 2.2;
    double mWheelbase = DEFAULT_WHEELBASE_M;
    foundation::math::Vector3d mCenterOfMass;
    bool mHasDecorativeTint = false;
};

class AssemblyPreview final : public QDialog
{
public:
    explicit AssemblyPreview(QWidget& inoutParent) : QDialog(&inoutParent)
    {
        setWindowTitle(QStringLiteral("Character, Wardrobe & Chassis Assembly"));
        setMinimumSize(DIALOG_MIN_WIDTH, DIALOG_MIN_HEIGHT);
        (void)mSession.Initialize();

        QVBoxLayout* root = new QVBoxLayout(this);
        QTabWidget* tabs = new QTabWidget(this);
        tabs->setObjectName(QStringLiteral("assemblyTabs"));
        root->addWidget(tabs);

        tabs->addTab(buildWardrobeTab(), QStringLiteral("Wardrobe && Outfits"));
        tabs->addTab(buildAquaticTab(), QStringLiteral("Aquatic Rig && Swim"));
        tabs->addTab(buildChassisTab(), QStringLiteral("Chassis && Physics"));
        tabs->addTab(CreateCollarPreview(*this), QStringLiteral("Storm Collar"));

        refreshWardrobe();
        refreshAquatic();
        refreshChassis(false);
    }

private:
    QWidget* buildWardrobeTab()
    {
        QWidget* page = new QWidget(this);
        QHBoxLayout* columns = new QHBoxLayout(page);

        QVBoxLayout* left = new QVBoxLayout();
        QHBoxLayout* controls = new QHBoxLayout();
        mOutfitComboOrNull = new QComboBox(page);
        mOutfitComboOrNull->setObjectName(QStringLiteral("assemblyOutfit"));
        mOutfitComboOrNull->addItem(QStringLiteral("Coastal Scout (2 slots)"), OUTFIT_COASTAL_SCOUT);
        mOutfitComboOrNull->addItem(QStringLiteral("Deep-Sea Guard (3 slots)"), OUTFIT_DEEP_SEA_GUARD);
        controls->addWidget(new QLabel(QStringLiteral("Outfit:"), page));
        controls->addWidget(mOutfitComboOrNull);

        QPushButton* reorder = new QPushButton(QStringLiteral("Reorder && Recook"), page);
        reorder->setObjectName(QStringLiteral("assemblyReorder"));
        QPushButton* breakBinding = new QPushButton(QStringLiteral("Break Binding"), page);
        breakBinding->setObjectName(QStringLiteral("assemblyBreakBinding"));
        QPushButton* undoButton = new QPushButton(QStringLiteral("Undo"), page);
        undoButton->setObjectName(QStringLiteral("assemblyUndo"));
        QPushButton* redoButton = new QPushButton(QStringLiteral("Redo"), page);
        redoButton->setObjectName(QStringLiteral("assemblyRedo"));
        controls->addWidget(reorder);
        controls->addWidget(breakBinding);
        controls->addWidget(undoButton);
        controls->addWidget(redoButton);
        left->addLayout(controls);

        QHBoxLayout* ioRow = new QHBoxLayout();
        QPushButton* saveButton = new QPushButton(QStringLiteral("Save"), page);
        saveButton->setObjectName(QStringLiteral("assemblySave"));
        QPushButton* reopenButton = new QPushButton(QStringLiteral("Reopen"), page);
        reopenButton->setObjectName(QStringLiteral("assemblyReopen"));
        QPushButton* missingFallback = new QPushButton(QStringLiteral("Test Missing (Fallback)"), page);
        missingFallback->setObjectName(QStringLiteral("assemblyMissingFallback"));
        QPushButton* missingError = new QPushButton(QStringLiteral("Test Missing (Error)"), page);
        missingError->setObjectName(QStringLiteral("assemblyMissingError"));
        ioRow->addWidget(saveButton);
        ioRow->addWidget(reopenButton);
        ioRow->addWidget(missingFallback);
        ioRow->addWidget(missingError);
        left->addLayout(ioRow);

        mRepairRowOrNull = new QWidget(page);
        mRepairRowOrNull->setObjectName(QStringLiteral("assemblyRepairRow"));
        QHBoxLayout* repairLayout = new QHBoxLayout(mRepairRowOrNull);
        repairLayout->setContentsMargins(0, 0, 0, 0);
        mRepairComboOrNull = new QComboBox(mRepairRowOrNull);
        mRepairComboOrNull->setObjectName(QStringLiteral("assemblyRepairMaterial"));
        QPushButton* repairButton = new QPushButton(QStringLiteral("Repair && Apply"), mRepairRowOrNull);
        repairButton->setObjectName(QStringLiteral("assemblyRepairApply"));
        QPushButton* discardButton = new QPushButton(QStringLiteral("Keep Accepted"), mRepairRowOrNull);
        discardButton->setObjectName(QStringLiteral("assemblyDiscard"));
        repairLayout->addWidget(new QLabel(QStringLiteral("Repair material:"), mRepairRowOrNull));
        repairLayout->addWidget(mRepairComboOrNull);
        repairLayout->addWidget(repairButton);
        repairLayout->addWidget(discardButton);
        mRepairRowOrNull->hide();
        left->addWidget(mRepairRowOrNull);

        mWardrobeStatusOrNull = new QLabel(page);
        mWardrobeStatusOrNull->setObjectName(QStringLiteral("assemblyWardrobeStatus"));
        mWardrobeStatusOrNull->setWordWrap(true);
        left->addWidget(mWardrobeStatusOrNull);

        mSlotTableOrNull = new QTableWidget(0, SLOT_COL_COUNT, page);
        mSlotTableOrNull->setObjectName(QStringLiteral("assemblySlotTable"));
        mSlotTableOrNull->setHorizontalHeaderLabels({QStringLiteral("Slot"),
                                                     QStringLiteral("Part"),
                                                     QStringLiteral("Socket"),
                                                     QStringLiteral("Mesh"),
                                                     QStringLiteral("Material"),
                                                     QStringLiteral("Source"),
                                                     QStringLiteral("Reuse")});
        mSlotTableOrNull->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        mSlotTableOrNull->horizontalHeader()->setStretchLastSection(false);
        mSlotTableOrNull->horizontalHeader()->setSectionResizeMode(SLOT_COL_MATERIAL, QHeaderView::Stretch);
        mSlotTableOrNull->horizontalHeader()->setSectionResizeMode(SLOT_COL_SOURCE, QHeaderView::Stretch);
        mSlotTableOrNull->verticalHeader()->hide();
        mSlotTableOrNull->setEditTriggers(QAbstractItemView::NoEditTriggers);
        left->addWidget(mSlotTableOrNull, 1);

        mCostSummaryOrNull = new QLabel(page);
        mCostSummaryOrNull->setObjectName(QStringLiteral("assemblyCostSummary"));
        mCostSummaryOrNull->setWordWrap(true);
        left->addWidget(mCostSummaryOrNull);

        columns->addLayout(left, LAYOUT_STRETCH_LEFT);
        mWardrobeCanvasOrNull = new WardrobeCanvas(page);
        columns->addWidget(mWardrobeCanvasOrNull, LAYOUT_STRETCH_RIGHT);

        connect(mOutfitComboOrNull, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
            const uint32 choiceId = mOutfitComboOrNull->itemData(index).toUInt();
            if (mSession.StageWardrobe(choiceId, 0, false, true) == GenerationStatus::Success &&
                mSession.AcceptWardrobeCandidate() == GenerationStatus::Success)
            {
                mWardrobeMessage = QStringLiteral("Switched outfit. Geometry executed: %1, Bindings executed: %2.")
                                       .arg(mSession.GetLastWardrobeStats().DidExecuteGeometry ? QStringLiteral("yes")
                                                                                               : QStringLiteral("no"))
                                       .arg(mSession.GetLastWardrobeStats().DidExecuteBindings ? QStringLiteral("yes")
                                                                                               : QStringLiteral("no"));
            }
            refreshWardrobe();
        });
        connect(reorder, &QPushButton::clicked, this, [this] {
            const SavedOutfitState state = mSession.GetAcceptedOutfitState();
            const GenerationDigest before = mSession.GetAcceptedWardrobe().ManifestDigest;
            if (mSession.StageWardrobe(state.ChoiceId, state.HarnessOverrideMaterialId, true, false) ==
                    GenerationStatus::Success &&
                mSession.AcceptWardrobeCandidate() == GenerationStatus::Success)
            {
                const bool isSame = before == mSession.GetAcceptedWardrobe().ManifestDigest;
                mWardrobeMessage =
                    QStringLiteral("Reordered source parts and recooked: bindings identical=%1, geometry cache hit=%2.")
                        .arg(isSame ? QStringLiteral("yes") : QStringLiteral("no"))
                        .arg(mSession.GetLastWardrobeStats().DidExecuteGeometry == false ? QStringLiteral("yes")
                                                                                         : QStringLiteral("no"));
            }
            refreshWardrobe();
        });
        connect(breakBinding, &QPushButton::clicked, this, [this] {
            const SavedOutfitState state = mSession.GetAcceptedOutfitState();
            (void)mSession.StageWardrobe(state.ChoiceId, MATERIAL_MISSING, false, true);
            refreshWardrobe();
        });
        connect(repairButton, &QPushButton::clicked, this, [this] {
            const uint32 repairMaterial = mRepairComboOrNull->currentData().toUInt();
            if (mSession.RepairAndAcceptHarnessMaterial(repairMaterial) == GenerationStatus::Success)
            {
                mWardrobeMessage =
                    QStringLiteral("Repaired harness binding with material %1 (geometry reused: %2).")
                        .arg(repairMaterial)
                        .arg(mSession.GetLastWardrobeStats().DidExecuteGeometry == false ? QStringLiteral("yes")
                                                                                         : QStringLiteral("no"));
            }
            refreshWardrobe();
        });
        connect(discardButton, &QPushButton::clicked, this, [this] {
            mSession.DiscardWardrobeCandidate();
            mWardrobeMessage = QStringLiteral("Kept last accepted outfit view.");
            refreshWardrobe();
        });
        connect(undoButton, &QPushButton::clicked, this, [this] {
            if (mSession.TryUndoWardrobe() == true)
            {
                mWardrobeMessage = QStringLiteral("Undid wardrobe edit.");
            }
            refreshWardrobe();
        });
        connect(redoButton, &QPushButton::clicked, this, [this] {
            if (mSession.TryRedoWardrobe() == true)
            {
                mWardrobeMessage = QStringLiteral("Redid wardrobe edit.");
            }
            refreshWardrobe();
        });
        connect(saveButton, &QPushButton::clicked, this, [this] {
            const bool isSaved = mSaveDir.isValid() && mSession.TrySave(mSaveDir.path().toStdString());
            mWardrobeMessage = isSaved ? QStringLiteral("Saved outfit, aquatic rig and chassis snapshot.")
                                       : QStringLiteral("Failed to save snapshot.");
            refreshWardrobe();
        });
        connect(reopenButton, &QPushButton::clicked, this, [this] {
            const bool isLoaded = mSaveDir.isValid() && mSession.TryLoad(mSaveDir.path().toStdString());
            mWardrobeMessage = isLoaded ? QStringLiteral("Reopened saved snapshot and matched manifest digest.")
                                        : QStringLiteral("No saved snapshot found yet.");
            refreshWardrobe();
            refreshAquatic();
            refreshChassis(false);
        });
        connect(missingFallback, &QPushButton::clicked, this, [this] {
            ResolvedWardrobe probe;
            WardrobeDiagnostic diagnostic;
            const GenerationStatus status = mSession.ProbeMissingChoice(true, probe, diagnostic);
            mWardrobeMessage = status == GenerationStatus::Success && probe.HasUsedFallback
                                   ? QStringLiteral("Missing choice %1 resolved to authored fallback choice %2.")
                                         .arg(probe.RequestedChoiceId)
                                         .arg(probe.ChoiceId)
                                   : QStringLiteral("Fallback probe failed.");
            refreshWardrobe();
        });
        connect(missingError, &QPushButton::clicked, this, [this] {
            ResolvedWardrobe probe;
            WardrobeDiagnostic diagnostic;
            (void)mSession.ProbeMissingChoice(false, probe, diagnostic);
            mWardrobeMessage =
                QStringLiteral("Missing choice %1 rejected explicitly: %2")
                    .arg(OUTFIT_MISSING_CHOICE)
                    .arg(QString::fromUtf8(diagnostic.Message.Data, static_cast<int>(diagnostic.Message.Length)));
            refreshWardrobe();
        });
        return page;
    }

    QWidget* buildAquaticTab()
    {
        QWidget* page = new QWidget(this);
        QHBoxLayout* columns = new QHBoxLayout(page);

        QVBoxLayout* left = new QVBoxLayout();
        mAquaticComboOrNull = new QComboBox(page);
        mAquaticComboOrNull->setObjectName(QStringLiteral("assemblyAquaticPreset"));
        mAquaticComboOrNull->addItem(QStringLiteral("Reef Runner (accepted)"),
                                     static_cast<int>(AquaticPreset::ReefRunner));
        mAquaticComboOrNull->addItem(QStringLiteral("Deep Keel (accepted)"), static_cast<int>(AquaticPreset::DeepKeel));
        mAquaticComboOrNull->addItem(QStringLiteral("Oversized Depth (reject)"),
                                     static_cast<int>(AquaticPreset::OversizedDepth));
        left->addWidget(mAquaticComboOrNull);

        QHBoxLayout* frameRow = new QHBoxLayout();
        frameRow->addWidget(new QLabel(QStringLiteral("Swim loop frame:"), page));
        mSwimSliderOrNull = new QSlider(Qt::Horizontal, page);
        mSwimSliderOrNull->setObjectName(QStringLiteral("assemblySwimSlider"));
        mSwimSliderOrNull->setRange(0, MAX_SWIM_SLIDER);
        frameRow->addWidget(mSwimSliderOrNull);
        left->addLayout(frameRow);

        mAquaticStatusOrNull = new QLabel(page);
        mAquaticStatusOrNull->setObjectName(QStringLiteral("assemblyAquaticStatus"));
        mAquaticStatusOrNull->setWordWrap(true);
        left->addWidget(mAquaticStatusOrNull);
        left->addStretch(1);

        columns->addLayout(left, LAYOUT_STRETCH_RIGHT);
        mAquaticCanvasOrNull = new AquaticCanvas(page);
        columns->addWidget(mAquaticCanvasOrNull, LAYOUT_STRETCH_LEFT);

        connect(mAquaticComboOrNull, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
            const AquaticPreset preset = static_cast<AquaticPreset>(mAquaticComboOrNull->itemData(index).toInt());
            (void)mSession.StageAquaticVariant(preset);
            refreshAquatic();
        });
        connect(mSwimSliderOrNull, &QSlider::valueChanged, this, [this](int) { refreshAquatic(); });
        return page;
    }

    QWidget* buildChassisTab()
    {
        QWidget* page = new QWidget(this);
        QHBoxLayout* columns = new QHBoxLayout(page);

        QVBoxLayout* left = new QVBoxLayout();
        QPushButton* baseline = new QPushButton(QStringLiteral("Default Chassis"), page);
        QPushButton* decorative = new QPushButton(QStringLiteral("Apply Decorative Swap"), page);
        decorative->setObjectName(QStringLiteral("assemblyChassisDecorative"));
        QPushButton* lowClearance = new QPushButton(QStringLiteral("Test Low Clearance (Reject)"), page);
        lowClearance->setObjectName(QStringLiteral("assemblyChassisReject"));
        left->addWidget(baseline);
        left->addWidget(decorative);
        left->addWidget(lowClearance);

        mChassisStatusOrNull = new QLabel(page);
        mChassisStatusOrNull->setObjectName(QStringLiteral("assemblyChassisStatus"));
        mChassisStatusOrNull->setWordWrap(true);
        left->addWidget(mChassisStatusOrNull);
        left->addStretch(1);

        columns->addLayout(left, LAYOUT_STRETCH_RIGHT);
        mChassisCanvasOrNull = new ChassisCanvas(page);
        columns->addWidget(mChassisCanvasOrNull, LAYOUT_STRETCH_LEFT);

        connect(baseline, &QPushButton::clicked, this, [this] {
            (void)mSession.StageChassis(false, false);
            refreshChassis(false);
        });
        connect(decorative, &QPushButton::clicked, this, [this] {
            (void)mSession.StageChassis(true, false);
            refreshChassis(true);
        });
        connect(lowClearance, &QPushButton::clicked, this, [this] {
            (void)mSession.StageChassis(false, true);
            refreshChassis(false);
        });
        return page;
    }

    void refreshWardrobe()
    {
        const ResolvedWardrobe& resolved = mSession.GetAcceptedWardrobe();
        const int targetIndex = mOutfitComboOrNull->findData(resolved.ChoiceId);
        if (targetIndex >= 0 && mOutfitComboOrNull->currentIndex() != targetIndex)
        {
            const bool wasBlocked = mOutfitComboOrNull->blockSignals(true);
            mOutfitComboOrNull->setCurrentIndex(targetIndex);
            mOutfitComboOrNull->blockSignals(wasBlocked);
        }

        if (mSession.HasWardrobeError() == true)
        {
            const WardrobeDiagnostic& diagnostic = mSession.GetWardrobeDiagnostic();
            mWardrobeStatusOrNull->setText(
                QStringLiteral("Rejected (kept last accepted view): %1")
                    .arg(QString::fromUtf8(diagnostic.Message.Data, static_cast<int>(diagnostic.Message.Length))));
            mRepairComboOrNull->clear();
            for (uint32 i = 0; i < diagnostic.CompatibleMaterialCount; ++i)
            {
                const uint32 materialId = diagnostic.CompatibleMaterials[i];
                const std::string_view label = GetMaterialDisplayName(materialId);
                mRepairComboOrNull->addItem(QString::fromUtf8(label.data(), static_cast<int>(label.size())),
                                            materialId);
            }
            mRepairRowOrNull->show();
        }
        else
        {
            mRepairRowOrNull->hide();
            mWardrobeStatusOrNull->setText(mWardrobeMessage.isEmpty()
                                               ? QStringLiteral("Accepted choice %1 · Manifest %2")
                                                     .arg(resolved.ChoiceId)
                                                     .arg(MakeDigestSnippet(resolved.ManifestDigest))
                                               : QStringLiteral("%1 · Manifest %2")
                                                     .arg(mWardrobeMessage)
                                                     .arg(MakeDigestSnippet(resolved.ManifestDigest)));
        }

        mSlotTableOrNull->setRowCount(static_cast<int>(resolved.Bindings.GetSize()));
        for (usize i = 0; i < resolved.Bindings.GetSize(); ++i)
        {
            const ResolvedSlotBinding& binding = resolved.Bindings[i];
            const int row = static_cast<int>(i);
            const std::string_view slotLabel = GetSlotDisplayName(binding.SlotId);
            const std::string_view partLabel = GetPartDisplayName(binding.PartId);
            const std::string_view materialLabel = GetMaterialDisplayName(binding.MaterialId);
            const QString sourceText =
                binding.MaterialSource == MaterialSourceKind::InheritedShared
                    ? QStringLiteral("Inherited (shared)")
                    : (binding.MaterialSource == MaterialSourceKind::ExplicitOverride ? QStringLiteral("Override")
                                                                                      : QStringLiteral("Default"));
            mSlotTableOrNull->setItem(
                row,
                SLOT_COL_SLOT,
                new QTableWidgetItem(QString::fromUtf8(slotLabel.data(), static_cast<int>(slotLabel.size()))));
            mSlotTableOrNull->setItem(
                row,
                SLOT_COL_PART,
                new QTableWidgetItem(QString::fromUtf8(partLabel.data(), static_cast<int>(partLabel.size()))));
            mSlotTableOrNull->setItem(row, SLOT_COL_SOCKET, new QTableWidgetItem(QString::number(binding.SocketId)));
            mSlotTableOrNull->setItem(row, SLOT_COL_MESH, new QTableWidgetItem(QString::number(binding.MeshId)));
            mSlotTableOrNull->setItem(
                row,
                SLOT_COL_MATERIAL,
                new QTableWidgetItem(QString::fromUtf8(materialLabel.data(), static_cast<int>(materialLabel.size()))));
            mSlotTableOrNull->setItem(row, SLOT_COL_SOURCE, new QTableWidgetItem(sourceText));
            mSlotTableOrNull->setItem(
                row,
                SLOT_COL_REUSE,
                new QTableWidgetItem(binding.IsSharedPart ? QStringLiteral("Shared") : QStringLiteral("Unique")));
        }

        const WardrobeCostSummary& cost = resolved.Cost;
        mCostSummaryOrNull->setText(
            QStringLiteral("Current cost: %1 unique meshes, %2 unique textures, %3 verts, %4 KiB geometry + %5 KiB "
                           "textures = %6 KiB total · Worst-case outfit ID: %7")
                .arg(cost.UniqueMeshCount)
                .arg(cost.UniqueTextureCount)
                .arg(cost.UniqueVertexCount)
                .arg(static_cast<double>(cost.UniqueGeometryBytes) / BYTES_PER_KIB, 0, 'f', 1)
                .arg(static_cast<double>(cost.UniqueTextureBytes) / BYTES_PER_KIB, 0, 'f', 1)
                .arg(static_cast<double>(cost.TotalUniqueBytes) / BYTES_PER_KIB, 0, 'f', 1)
                .arg(mSession.GetWorstOutfitChoiceId()));
        mWardrobeCanvasOrNull->SetWardrobe(resolved);
    }

    void refreshAquatic()
    {
        const AquaticVariantCook& variant = mSession.GetAcceptedAquatic();
        const AquaticSwimEvaluation& swim = mSession.GetAcceptedSwim();
        constexpr int MILLIMETRE_DIGITS = 3;
        QString text =
            QStringLiteral("Accepted: %1 (digest %2)\nShared bones: %3 · Shared sockets: %4\nMax twist delta: %5 rad "
                           "(limit %6) · Min fin clearance: %7 m (limit %8)\nTail sweep: %9 m · Pectoral sweep: %10 m")
                .arg(QString::fromUtf8(variant.Name.Data, static_cast<int>(variant.Name.Length)))
                .arg(MakeDigestSnippet(variant.Digest))
                .arg(AQUATIC_BONE_COUNT)
                .arg(AQUATIC_SOCKET_COUNT)
                .arg(swim.MaxTwistDeltaRadians, 0, 'f', MILLIMETRE_DIGITS)
                .arg(AQUATIC_MAX_TWIST_STEP_RADIANS, 0, 'f', 2)
                .arg(swim.MinBodyToFinClearanceMetres, 0, 'f', MILLIMETRE_DIGITS)
                .arg(AQUATIC_MIN_FIN_CLEARANCE_METRES, 0, 'f', 2)
                .arg(swim.TailSweepMetres, 0, 'f', MILLIMETRE_DIGITS)
                .arg(swim.FinSweepMetres, 0, 'f', MILLIMETRE_DIGITS);
        if (mSession.HasAquaticError() == true)
        {
            const AquaticDiagnostic& diagnostic = mSession.GetAquaticDiagnostic();
            text += QStringLiteral("\n\nRejected candidate (preserved accepted variant): %1 (value %2 m, max %3 m)")
                        .arg(QString::fromUtf8(diagnostic.Message.Data, static_cast<int>(diagnostic.Message.Length)))
                        .arg(diagnostic.Value, 0, 'f', 2)
                        .arg(diagnostic.MaximumLimit, 0, 'f', 2);
        }
        mAquaticStatusOrNull->setText(text);
        mAquaticCanvasOrNull->SetData(variant, swim, mSwimSliderOrNull->value());
    }

    void refreshChassis(bool isDecorative)
    {
        const CookedChassisAssembly& chassis = mSession.GetAcceptedChassis();
        constexpr int MILLIMETRE_DIGITS = 3;
        constexpr usize INERTIA_IYY_INDEX = 4;
        constexpr usize INERTIA_IZZ_INDEX = 8;
        QString text =
            QStringLiteral("Accepted chassis family %1 · Physics digest: %2\nWheelbase: %3 m · Min ground clearance: "
                           "%4 m\nTotal mass: %5 kg · CoM: (%6, %7, %8) m\nInertia diag: (%9, %10, %11) kg·m²")
                .arg(chassis.FamilyId)
                .arg(MakeDigestSnippet(chassis.PhysicsDigest))
                .arg(chassis.WheelbaseMetres, 0, 'f', 2)
                .arg(chassis.MinGroundClearanceMetres, 0, 'f', 2)
                .arg(chassis.Physics.TotalMassKg, 0, 'f', 1)
                .arg(chassis.Physics.CenterOfMassChassis.X, 0, 'f', MILLIMETRE_DIGITS)
                .arg(chassis.Physics.CenterOfMassChassis.Y, 0, 'f', MILLIMETRE_DIGITS)
                .arg(chassis.Physics.CenterOfMassChassis.Z, 0, 'f', MILLIMETRE_DIGITS)
                .arg(chassis.Physics.InertiaTensorChassis[0], 0, 'f', 1)
                .arg(chassis.Physics.InertiaTensorChassis[INERTIA_IYY_INDEX], 0, 'f', 1)
                .arg(chassis.Physics.InertiaTensorChassis[INERTIA_IZZ_INDEX], 0, 'f', 1);
        if (mSession.HasChassisError() == true)
        {
            const ChassisDiagnostic& diagnostic = mSession.GetChassisDiagnostic();
            text += QStringLiteral("\n\nRejected candidate (preserved accepted chassis): %1 (value %2 m, limit %3 m)")
                        .arg(QString::fromUtf8(diagnostic.Message.Data, static_cast<int>(diagnostic.Message.Length)))
                        .arg(diagnostic.Value, 0, 'f', 2)
                        .arg(diagnostic.Limit, 0, 'f', 2);
        }
        mChassisStatusOrNull->setText(text);
        mChassisCanvasOrNull->SetChassis(chassis, isDecorative);
    }

    AssemblySession mSession;
    QTemporaryDir mSaveDir;
    QComboBox* mOutfitComboOrNull = nullptr;
    QWidget* mRepairRowOrNull = nullptr;
    QComboBox* mRepairComboOrNull = nullptr;
    QLabel* mWardrobeStatusOrNull = nullptr;
    QTableWidget* mSlotTableOrNull = nullptr;
    QLabel* mCostSummaryOrNull = nullptr;
    WardrobeCanvas* mWardrobeCanvasOrNull = nullptr;
    QString mWardrobeMessage;

    QComboBox* mAquaticComboOrNull = nullptr;
    QSlider* mSwimSliderOrNull = nullptr;
    QLabel* mAquaticStatusOrNull = nullptr;
    AquaticCanvas* mAquaticCanvasOrNull = nullptr;

    QLabel* mChassisStatusOrNull = nullptr;
    ChassisCanvas* mChassisCanvasOrNull = nullptr;
};
} // namespace

QDialog* CreateAssemblyPreview(QWidget& inoutParent)
{
    return new AssemblyPreview(inoutParent);
}
} // namespace ludus::editor
