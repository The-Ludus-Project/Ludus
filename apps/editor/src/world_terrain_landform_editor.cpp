#include "internal/world_terrain_landform_editor.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QListWidget>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>

#include <limits>

namespace ludus::editor
{
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::usize;

/// Heights along a section: the source ground, the ground with the guides, and the final surface.
class TerrainSectionView final : public QWidget
{
public:
    explicit TerrainSectionView(QWidget* parent) : QWidget(parent)
    {
        constexpr int32 VIEW_LINES = 9;
        setMinimumHeight(fontMetrics().lineSpacing() * VIEW_LINES);
    }

    void SetSection(const TerrainLandformSection& section)
    {
        mSection = section;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        if (mSection.DistancesMetres.size() < 2)
        {
            return;
        }
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const int32 lineHeight = fontMetrics().lineSpacing();
        // One line of text above the plot for the legend and one below for the distances.
        const QRectF plotPixel = QRectF(rect()).adjusted(1, lineHeight, -1, -lineHeight);
        float32 lowest = mSection.SourceMetres.first();
        float32 highest = lowest;
        for (const QList<float32>* heights : {&mSection.SourceMetres, &mSection.GuidedMetres, &mSection.FinalMetres})
        {
            for (const float32 height : *heights)
            {
                lowest = foundation::math::Min(lowest, height);
                highest = foundation::math::Max(highest, height);
            }
        }
        // A flat section still needs a height range to divide by.
        constexpr float32 SMALLEST_RANGE_METRES = 0.01F;
        const float32 range = foundation::math::Max(highest - lowest, SMALLEST_RANGE_METRES);
        const float32 length = foundation::math::Max(mSection.DistancesMetres.last(), SMALLEST_RANGE_METRES);
        const auto getX = [&plotPixel, length](float32 distance) -> float64 {
            return plotPixel.left() + (static_cast<float64>(distance / length) * plotPixel.width());
        };
        painter.fillRect(plotPixel, palette().base());
        painter.setPen(palette().color(QPalette::Mid));
        painter.drawRect(plotPixel);
        const float64 pickedX = getX(mSection.PickedMetres);
        painter.drawLine(QPointF(pickedX, plotPixel.top()), QPointF(pickedX, plotPixel.bottom()));

        constexpr float64 FINAL_WIDTH_PIXELS = 2;
        const QPen sourcePen(palette().color(QPalette::PlaceholderText), 1, Qt::DashLine);
        const QPen guidedPen(palette().color(QPalette::Link), 1, Qt::DotLine);
        const QPen finalPen(palette().color(QPalette::Text), FINAL_WIDTH_PIXELS);
        const auto drawHeights = [&](const QList<float32>& heights, const QPen& pen) -> void {
            QPainterPath path;
            for (qsizetype index = 0; index < heights.size(); ++index)
            {
                const QPointF point(getX(mSection.DistancesMetres[index]),
                                    plotPixel.bottom() -
                                        (static_cast<float64>((heights[index] - lowest) / range) * plotPixel.height()));
                if (index == 0)
                {
                    path.moveTo(point);
                }
                else
                {
                    path.lineTo(point);
                }
            }
            painter.setPen(pen);
            painter.drawPath(path);
        };
        drawHeights(mSection.SourceMetres, sourcePen);
        drawHeights(mSection.FinalMetres, finalPen);
        drawHeights(mSection.GuidedMetres, guidedPen);

        painter.setPen(palette().color(QPalette::Text));
        const QRectF legendPixel(plotPixel.left(), 0, plotPixel.width(), lineHeight);
        painter.drawText(legendPixel, Qt::AlignLeft, QStringLiteral("– source  ·· guides  — final"));
        painter.drawText(QRectF(plotPixel.left(), plotPixel.bottom(), plotPixel.width(), lineHeight),
                         Qt::AlignLeft,
                         QStringLiteral("%1 m across").arg(static_cast<float64>(length), 0, 'f', 1));
        painter.drawText(QRectF(plotPixel.left(), plotPixel.bottom(), plotPixel.width(), lineHeight),
                         Qt::AlignRight,
                         QStringLiteral("%1 to %2 m high")
                             .arg(static_cast<float64>(lowest), 0, 'f', 1)
                             .arg(static_cast<float64>(highest), 0, 'f', 1));
    }

private:
    TerrainLandformSection mSection;
};

namespace
{
namespace math = foundation::math;
namespace terrain = content::terrain;

constexpr int32 LANDFORM_DECIMAL_PLACES = 3;
constexpr float64 LANDFORM_STEP_METRES = 0.25;
constexpr float64 VARIATION_STEP = 0.05;
constexpr float64 MINIMUM_POSITIVE_METRES = 0.001;
/// Half of the largest terrain extent.
constexpr float64 MAX_POSITION_METRES = 128;
constexpr int32 VISIBLE_GUIDE_ROWS = 4;
constexpr int32 VISIBLE_ENTRY_ROWS = 4;
/// Shares of the terrain's shorter side that size a new guide.
constexpr float32 NEW_WIDTH_SHARE = 0.05F;
constexpr float32 NEW_RELIEF_SHARE = 0.08F;
constexpr float32 NEW_FALLOFF_SHARE = 0.12F;
constexpr float32 NEW_VARIATION = 0.2F;
/// New sizes are multiples of this, so the fields start at readable numbers.
constexpr float32 NEW_SIZE_STEP_METRES = 0.25F;
/// A click reaches a control this far away, as a share of the terrain's shorter side, and at least this many cells.
constexpr float32 CLICK_REACH_SHARE = 0.025F;
constexpr float32 CLICK_REACH_CELLS = 1.25F;
/// Half size of a control's marker, as a share of the click reach.
constexpr float32 CONTROL_RADIUS_SHARE = 0.5F;
/// Fewest cells in the radius of a new lock.
constexpr float32 NEW_LOCK_CELLS = 2;

QDoubleSpinBox* MakeSpin(QWidget* parent, const QString& name, float64 minimum, float64 maximum)
{
    QDoubleSpinBox* spin = new QDoubleSpinBox(parent);
    spin->setObjectName(name);
    spin->setDecimals(LANDFORM_DECIMAL_PLACES);
    spin->setRange(minimum, maximum);
    spin->setSingleStep(LANDFORM_STEP_METRES);
    spin->setKeyboardTracking(false);
    return spin;
}

void ShowValue(QDoubleSpinBox* spin, float32 value)
{
    const QSignalBlocker blocker(spin);
    spin->setValue(static_cast<float64>(value));
}

/// Keep the stored number when the field still shows it, so opening a draft never rounds it.
void ReadValue(const QDoubleSpinBox* spin, float32& inoutValue)
{
    if (spin->text() != spin->textFromValue(static_cast<float64>(inoutValue)))
    {
        inoutValue = static_cast<float32>(spin->value());
    }
}

QString FormatMetres(float32 value)
{
    constexpr int32 LIST_DECIMALS = 2;
    return QString::number(static_cast<float64>(value), 'f', LIST_DECIMALS);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the size, then the limit it is clamped to.
float32 RoundNewSize(float32 metres, float32 maximum)
{
    const float64 steps = math::Floor(static_cast<float64>(metres / NEW_SIZE_STEP_METRES) + 0.5);
    return math::Clamp(static_cast<float32>(steps) * NEW_SIZE_STEP_METRES, NEW_SIZE_STEP_METRES, maximum);
}

usize GetFewestControls(terrain::TerrainLandformKind kind)
{
    return terrain::IsTerrainLandformOutline(kind) == true ? terrain::MIN_TERRAIN_LANDFORM_OUTLINE_POINTS
                                                           : terrain::MIN_TERRAIN_LANDFORM_PATH_POINTS;
}
} // namespace

WorldTerrainLandformEditor::WorldTerrainLandformEditor(QWidget* parent)
    : QWidget(parent), mForm(new QFormLayout(this)), mTool(new QComboBox(this)),
      mFinish(new QPushButton(QStringLiteral("Finish guide"), this)),
      mDiscard(new QPushButton(QStringLiteral("Discard guide"), this)), mGuides(new QListWidget(this)),
      mEntries(new QListWidget(this)),
      mWidth(MakeSpin(this,
                      QStringLiteral("worldTerrainLandformWidth"),
                      0,
                      static_cast<float64>(terrain::MAX_TERRAIN_LANDFORM_REACH_METRES))),
      mRelief(MakeSpin(this,
                       QStringLiteral("worldTerrainLandformRelief"),
                       MINIMUM_POSITIVE_METRES,
                       static_cast<float64>(terrain::MAX_TERRAIN_LANDFORM_RELIEF_METRES))),
      mFalloff(MakeSpin(this,
                        QStringLiteral("worldTerrainLandformFalloff"),
                        0,
                        static_cast<float64>(terrain::MAX_TERRAIN_LANDFORM_REACH_METRES))),
      mVariation(MakeSpin(this, QStringLiteral("worldTerrainLandformVariation"), 0, 1)), mSeed(new QSpinBox(this)),
      mPositionX(MakeSpin(this, QStringLiteral("worldTerrainLandformX"), -MAX_POSITION_METRES, MAX_POSITION_METRES)),
      mPositionZ(MakeSpin(this, QStringLiteral("worldTerrainLandformZ"), -MAX_POSITION_METRES, MAX_POSITION_METRES)),
      mLockRadius(MakeSpin(this,
                           QStringLiteral("worldTerrainLandformLockRadius"),
                           MINIMUM_POSITIVE_METRES,
                           static_cast<float64>(terrain::MAX_TERRAIN_LANDFORM_REACH_METRES))),
      mLockRelief(MakeSpin(this,
                           QStringLiteral("worldTerrainLandformLockRelief"),
                           -static_cast<float64>(terrain::MAX_TERRAIN_LANDFORM_RELIEF_METRES),
                           static_cast<float64>(terrain::MAX_TERRAIN_LANDFORM_RELIEF_METRES))),
      mRemoveEntry(new QPushButton(this)), mRemoveGuide(new QPushButton(this)),
      mSectionView(new TerrainSectionView(this)), mSectionInfo(new QLabel(this))
{
    // The panel column is narrow, so long rows wrap instead of scrolling sideways.
    mForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    mForm->setContentsMargins(0, 0, 0, 0);
    mTool->setObjectName(QStringLiteral("worldTerrainLandformTool"));
    mTool->setToolTip(QStringLiteral("Lay ridges, valleys, basins and plateaus on the source heights. The source and "
                                     "your sculpt strokes stay as they are."));
    const auto addTool = [this](const QString& name, TerrainLandformTool tool) -> void {
        mTool->addItem(name, static_cast<int32>(tool));
    };
    addTool(QStringLiteral("Off"), TerrainLandformTool::Off);
    addTool(QStringLiteral("Draw ridge"), TerrainLandformTool::DrawRidge);
    addTool(QStringLiteral("Draw valley"), TerrainLandformTool::DrawValley);
    addTool(QStringLiteral("Draw basin"), TerrainLandformTool::DrawBasin);
    addTool(QStringLiteral("Draw plateau"), TerrainLandformTool::DrawPlateau);
    addTool(QStringLiteral("Drag controls"), TerrainLandformTool::MoveControl);
    addTool(QStringLiteral("Insert control"), TerrainLandformTool::InsertControl);
    addTool(QStringLiteral("Lock height"), TerrainLandformTool::LockHeight);
    addTool(QStringLiteral("Inspect section"), TerrainLandformTool::Inspect);
    mForm->addRow(QStringLiteral("Landform tool"), mTool);
    mFinish->setObjectName(QStringLiteral("worldTerrainLandformFinish"));
    mDiscard->setObjectName(QStringLiteral("worldTerrainLandformDiscard"));
    mForm->addRow(mFinish);
    mForm->addRow(mDiscard);
    mGuides->setObjectName(QStringLiteral("worldTerrainLandformGuides"));
    mGuides->setAccessibleName(QStringLiteral("Landform guides"));
    mGuides->setFixedHeight(fontMetrics().lineSpacing() * (VISIBLE_GUIDE_ROWS + 1));
    mForm->addRow(mGuides);
    mWidth->setToolTip(QStringLiteral("Width at full relief: across a path, or half of it around an outline."));
    mRelief->setToolTip(QStringLiteral("Height added by a ridge or plateau, or removed by a valley or basin."));
    mFalloff->setToolTip(QStringLiteral("Distance beyond the width over which the relief fades to the source."));
    mVariation->setToolTip(QStringLiteral("Largest share of the relief that the seeded variation takes away."));
    mVariation->setSingleStep(VARIATION_STEP);
    mForm->addRow(QStringLiteral("Guide width (m)"), mWidth);
    mForm->addRow(QStringLiteral("Guide relief (m)"), mRelief);
    mForm->addRow(QStringLiteral("Falloff (m)"), mFalloff);
    mForm->addRow(QStringLiteral("Variation"), mVariation);
    mSeed->setObjectName(QStringLiteral("worldTerrainLandformSeed"));
    mSeed->setRange(0, std::numeric_limits<int32>::max());
    mSeed->setKeyboardTracking(false);
    mForm->addRow(QStringLiteral("Variation seed"), mSeed);
    mEntries->setObjectName(QStringLiteral("worldTerrainLandformEntries"));
    mEntries->setAccessibleName(QStringLiteral("Controls and locks of the guide"));
    mEntries->setFixedHeight(fontMetrics().lineSpacing() * (VISIBLE_ENTRY_ROWS + 1));
    mForm->addRow(mEntries);
    mForm->addRow(QStringLiteral("X (m)"), mPositionX);
    mForm->addRow(QStringLiteral("Z (m)"), mPositionZ);
    mLockRadius->setToolTip(QStringLiteral("Ground this close to the lock keeps its relief exactly."));
    mLockRelief->setToolTip(QStringLiteral("Relief the lock holds above the source ground, negative below it."));
    mForm->addRow(QStringLiteral("Lock radius (m)"), mLockRadius);
    mForm->addRow(QStringLiteral("Locked relief (m)"), mLockRelief);
    mRemoveEntry->setObjectName(QStringLiteral("worldTerrainLandformRemoveEntry"));
    mRemoveGuide->setObjectName(QStringLiteral("worldTerrainLandformRemoveGuide"));
    mForm->addRow(mRemoveEntry);
    mForm->addRow(mRemoveGuide);
    mSectionView->setObjectName(QStringLiteral("worldTerrainLandformSection"));
    mSectionInfo->setObjectName(QStringLiteral("worldTerrainLandformSectionInfo"));
    mSectionInfo->setWordWrap(true);
    mSectionInfo->setTextFormat(Qt::PlainText);
    mSectionInfo->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    mForm->addRow(mSectionView);
    mForm->addRow(mSectionInfo);

    connect(mTool, &QComboBox::currentIndexChanged, this, &WorldTerrainLandformEditor::changeTool);
    connect(mFinish, &QPushButton::clicked, this, &WorldTerrainLandformEditor::finishDrawing);
    connect(mDiscard, &QPushButton::clicked, this, &WorldTerrainLandformEditor::discardDrawing);
    connect(mGuides, &QListWidget::currentRowChanged, this, [this]() {
        rebuildEntries(0);
        Q_EMIT OutlinesChanged();
    });
    connect(mEntries, &QListWidget::currentRowChanged, this, &WorldTerrainLandformEditor::updateFields);
    connect(mRemoveEntry, &QPushButton::clicked, this, &WorldTerrainLandformEditor::removeEntry);
    connect(mRemoveGuide, &QPushButton::clicked, this, &WorldTerrainLandformEditor::removeGuide);
    for (QDoubleSpinBox* spin :
         {mWidth, mRelief, mFalloff, mVariation, mPositionX, mPositionZ, mLockRadius, mLockRelief})
    {
        connect(spin, &QDoubleSpinBox::valueChanged, this, &WorldTerrainLandformEditor::applyFields);
    }
    connect(mSeed, &QSpinBox::valueChanged, this, &WorldTerrainLandformEditor::applyFields);
    ClearSection();
    updateFields();
}

void WorldTerrainLandformEditor::SetRecipe(const QJsonObject& recipe)
{
    TerrainLandformSettings settings;
    QString error;
    // A payload this editor cannot read stays in the recipe untouched, and the preview reports why.
    static_cast<void>(ReadTerrainLandforms(recipe, settings, error));
    mSettings = foundation::Move(settings);
    mSavedRecipe = recipe;
    mIsEdited = false;
    mDrawn = {};
    mDragged = {};
    StopTool();
    ClearSection();
    rebuildGuides(0, 0);
}

void WorldTerrainLandformEditor::ApplyRecipe(const QJsonObject& recipe)
{
    TerrainLandformSettings settings;
    QString error;
    if (ReadTerrainLandforms(recipe, settings, error) == true)
    {
        mSettings = foundation::Move(settings);
        mDragged = {};
        markEdited(mGuides->currentRow(), mEntries->currentRow());
    }
}

void WorldTerrainLandformEditor::WriteRecipe(QJsonObject& inoutRecipe) const
{
    if (mIsEdited == true)
    {
        WriteTerrainLandforms(mSettings, inoutRecipe);
    }
    else if (mSavedRecipe.contains(TERRAIN_LANDFORMS_FIELD) == true)
    {
        inoutRecipe.insert(TERRAIN_LANDFORMS_FIELD, mSavedRecipe.value(TERRAIN_LANDFORMS_FIELD));
    }
    else
    {
        inoutRecipe.remove(TERRAIN_LANDFORMS_FIELD);
    }
}

void WorldTerrainLandformEditor::SetGround(math::Vector2 extentMetres, float32 spacingMetres)
{
    mExtentMetres = extentMetres;
    mSpacingMetres = spacingMetres;
}

TerrainLandformTool WorldTerrainLandformEditor::GetTool() const
{
    return static_cast<TerrainLandformTool>(mTool->currentData().toInt());
}

void WorldTerrainLandformEditor::StopTool()
{
    // The selection change finishes or drops what the tool was doing.
    mTool->setCurrentIndex(0);
}

QString WorldTerrainLandformEditor::DescribeTool() const
{
    const qsizetype guide = mGuides->currentRow();
    const QString name =
        guide >= 0 && guide < mSettings.Guides.size() ? GetTerrainLandformName(mSettings.Guides[guide]) : QString{};
    const qsizetype controls = mDrawn.PointsMesh.size();
    switch (GetTool())
    {
        case TerrainLandformTool::Off:
            return {};
        case TerrainLandformTool::DrawRidge:
        case TerrainLandformTool::DrawValley:
            return controls < static_cast<qsizetype>(terrain::MIN_TERRAIN_LANDFORM_PATH_POINTS)
                       ? QStringLiteral("Click the terrain to place the controls of the path. A click on another "
                                        "guide's control branches from it.")
                       : QStringLiteral("%1 controls placed. Click the last one again, or choose Finish guide, to "
                                        "keep the path.")
                             .arg(controls);
        case TerrainLandformTool::DrawBasin:
        case TerrainLandformTool::DrawPlateau:
            return controls < static_cast<qsizetype>(terrain::MIN_TERRAIN_LANDFORM_OUTLINE_POINTS)
                       ? QStringLiteral("Click the terrain to place the controls around the area.")
                       : QStringLiteral("%1 controls placed. Click the first one again, or choose Finish guide, to "
                                        "close the outline.")
                             .arg(controls);
        case TerrainLandformTool::MoveControl:
            return QStringLiteral("Drag a control to move it. Controls of other guides at the same place move with "
                                  "it, so branches stay joined.");
        case TerrainLandformTool::InsertControl:
            return name.isEmpty() == true
                       ? QStringLiteral("Draw a guide first, then insert controls into it.")
                       : QStringLiteral("Click beside %1 to insert a control, or past the end of a path to extend it.")
                             .arg(name);
        case TerrainLandformTool::LockHeight:
            return name.isEmpty() == true
                       ? QStringLiteral("Draw a guide first, then lock its height at a place.")
                       : QStringLiteral("Click beside %1 to hold its relief there, for example at a saddle.").arg(name);
        case TerrainLandformTool::Inspect:
            return QStringLiteral("Click the terrain to see which guide shapes it and a section across that guide.");
    }
    return {};
}

bool WorldTerrainLandformEditor::IsDrawing() const
{
    return mDrawn.PointsMesh.isEmpty() == false;
}

bool WorldTerrainLandformEditor::getDrawnKind(terrain::TerrainLandformKind& outKind) const
{
    switch (GetTool())
    {
        case TerrainLandformTool::DrawRidge:
            outKind = terrain::TerrainLandformKind::Ridge;
            return true;
        case TerrainLandformTool::DrawValley:
            outKind = terrain::TerrainLandformKind::Valley;
            return true;
        case TerrainLandformTool::DrawBasin:
            outKind = terrain::TerrainLandformKind::Basin;
            return true;
        case TerrainLandformTool::DrawPlateau:
            outKind = terrain::TerrainLandformKind::Plateau;
            return true;
        case TerrainLandformTool::Off:
        case TerrainLandformTool::MoveControl:
        case TerrainLandformTool::InsertControl:
        case TerrainLandformTool::LockHeight:
        case TerrainLandformTool::Inspect:
            break;
    }
    return false;
}

TerrainLandform WorldTerrainLandformEditor::makeGuide(terrain::TerrainLandformKind kind) const
{
    const float32 side = math::Min(mExtentMetres.X, mExtentMetres.Y);
    TerrainLandform guide;
    guide.Kind = kind;
    guide.WidthMetres = RoundNewSize(side * NEW_WIDTH_SHARE, terrain::MAX_TERRAIN_LANDFORM_REACH_METRES);
    guide.ReliefMetres = RoundNewSize(side * NEW_RELIEF_SHARE, terrain::MAX_TERRAIN_LANDFORM_RELIEF_METRES);
    guide.FalloffMetres = RoundNewSize(side * NEW_FALLOFF_SHARE, terrain::MAX_TERRAIN_LANDFORM_REACH_METRES);
    guide.Variation = NEW_VARIATION;
    return guide;
}

math::Vector2 WorldTerrainLandformEditor::joinControl(math::Vector2 positionMesh, qsizetype ownGuide) const
{
    const float32 reach = GetControlRadius() / CONTROL_RADIUS_SHARE;
    math::Vector2 joinedMesh = positionMesh;
    float32 nearest = reach;
    for (qsizetype guide = 0; guide < mSettings.Guides.size(); ++guide)
    {
        if (guide == ownGuide || terrain::IsTerrainLandformOutline(mSettings.Guides[guide].Kind) == true)
        {
            continue;
        }
        for (const math::Vector2 pointMesh : mSettings.Guides[guide].PointsMesh)
        {
            const float32 distance = math::Distance(pointMesh, positionMesh);
            if (distance <= nearest)
            {
                nearest = distance;
                joinedMesh = pointMesh;
            }
        }
    }
    return joinedMesh;
}

void WorldTerrainLandformEditor::PlaceAt(math::Vector2 positionMesh, QString& outMessage)
{
    const float32 reach = GetControlRadius() / CONTROL_RADIUS_SHARE;
    terrain::TerrainLandformKind kind = terrain::TerrainLandformKind::Ridge;
    if (getDrawnKind(kind) == true)
    {
        const bool isOutline = terrain::IsTerrainLandformOutline(kind);
        if (IsDrawing() == false)
        {
            if (static_cast<usize>(mSettings.Guides.size()) >= terrain::MAX_TERRAIN_LANDFORM_GUIDES)
            {
                outMessage = QStringLiteral("This terrain has %1 guides, the most it can hold. Remove one first.")
                                 .arg(terrain::MAX_TERRAIN_LANDFORM_GUIDES);
                return;
            }
            mDrawn = makeGuide(kind);
        }
        else
        {
            const math::Vector2 endMesh = isOutline == true ? mDrawn.PointsMesh.first() : mDrawn.PointsMesh.last();
            if (math::Distance(endMesh, positionMesh) <= reach)
            {
                if (static_cast<usize>(mDrawn.PointsMesh.size()) >= GetFewestControls(kind))
                {
                    finishDrawing();
                }
                else
                {
                    outMessage = QStringLiteral("Place the next control farther away.");
                }
                return;
            }
        }
        if (static_cast<usize>(mDrawn.PointsMesh.size()) >= terrain::MAX_TERRAIN_LANDFORM_POINTS)
        {
            outMessage = QStringLiteral("A guide holds at most %1 controls. Finish this one and draw another from its "
                                        "end.")
                             .arg(terrain::MAX_TERRAIN_LANDFORM_POINTS);
            return;
        }
        const math::Vector2 joinedMesh = isOutline == true ? positionMesh : joinControl(positionMesh, -1);
        if (IsDrawing() == false || mDrawn.PointsMesh.last() != joinedMesh)
        {
            mDrawn.PointsMesh.append(joinedMesh);
        }
        updateFields();
        Q_EMIT OutlinesChanged();
        return;
    }
    const qsizetype row = mGuides->currentRow();
    if (row < 0 || row >= mSettings.Guides.size())
    {
        outMessage = DescribeTool();
        return;
    }
    TerrainLandform& guide = mSettings.Guides[row];
    if (terrain::AreTerrainLandformGuidesValid(TerrainLandformViews(mSettings).Get()) == false)
    {
        outMessage = QStringLiteral("Correct the guide that the last message names, then click again.");
        return;
    }
    if (GetTool() == TerrainLandformTool::InsertControl)
    {
        if (static_cast<usize>(guide.PointsMesh.size()) >= terrain::MAX_TERRAIN_LANDFORM_POINTS)
        {
            outMessage = QStringLiteral("%1 has %2 controls, the most it can hold. Remove one first.")
                             .arg(GetTerrainLandformName(guide))
                             .arg(terrain::MAX_TERRAIN_LANDFORM_POINTS);
            return;
        }
        for (const math::Vector2 pointMesh : guide.PointsMesh)
        {
            if (pointMesh == positionMesh)
            {
                outMessage = QStringLiteral("%1 already has a control there.").arg(GetTerrainLandformName(guide));
                return;
            }
        }
        const qsizetype control = InsertTerrainLandformControl(guide, positionMesh);
        markEdited(row, control);
        return;
    }
    if (GetTool() == TerrainLandformTool::LockHeight)
    {
        if (static_cast<usize>(guide.LocksMesh.size()) >= terrain::MAX_TERRAIN_LANDFORM_LOCKS)
        {
            outMessage = QStringLiteral("%1 has %2 locks, the most it can hold. Remove one first.")
                             .arg(GetTerrainLandformName(guide))
                             .arg(terrain::MAX_TERRAIN_LANDFORM_LOCKS);
            return;
        }
        // The lock sits on the guide itself and starts at the relief the author sees there.
        const TerrainLandformViews views(mSettings);
        const math::Vector2 lockedMesh =
            terrain::FindNearestTerrainLandformPoint(views.Get()[static_cast<usize>(row)], positionMesh).PointMetres;
        const terrain::TerrainLandformLock lock
        {
            .PositionMetres = lockedMesh,
            .RadiusMetres = math::Min(math::Max(guide.WidthMetres * 0.5F, mSpacingMetres * NEW_LOCK_CELLS),
                                      terrain::MAX_TERRAIN_LANDFORM_REACH_METRES),
            .ReliefMetres = terrain::EvaluateTerrainLandforms(views.Get(), lockedMesh).ReliefMetres,
        };
        guide.LocksMesh.append(lock);
        markEdited(row, guide.PointsMesh.size() + guide.LocksMesh.size() - 1);
    }
}

bool WorldTerrainLandformEditor::BeginDrag(math::Vector2 positionMesh)
{
    CancelDrag();
    mDragged = FindTerrainLandformControl(mSettings,
                                          GetControlRadius() / CONTROL_RADIUS_SHARE,
                                          positionMesh,
                                          mGuides->currentRow());
    if (mDragged.IsValid() == false)
    {
        return false;
    }
    mDragSettings = mSettings;
    rebuildGuides(mDragged.Guide, mDragged.Point);
    return true;
}

void WorldTerrainLandformEditor::DragTo(math::Vector2 positionMesh)
{
    if (mDragged.IsValid() == false)
    {
        return;
    }
    mDragSettings = mSettings;
    MoveTerrainLandformControl(mDragSettings, mDragged, positionMesh);
    Q_EMIT OutlinesChanged();
}

void WorldTerrainLandformEditor::FinishDrag()
{
    if (mDragged.IsValid() == false)
    {
        return;
    }
    const TerrainLandformControl control = mDragged;
    mDragged = {};
    const math::Vector2 startMesh = mSettings.Guides[control.Guide].PointsMesh[control.Point];
    const math::Vector2 droppedMesh = mDragSettings.Guides[control.Guide].PointsMesh[control.Point];
    if (droppedMesh == startMesh)
    {
        Q_EMIT OutlinesChanged();
        return;
    }
    // A short drag away from a shared control must not snap straight back to it, so joining reads the moved draft.
    math::Vector2 joinedMesh = droppedMesh;
    if (terrain::IsTerrainLandformOutline(mSettings.Guides[control.Guide].Kind) == false)
    {
        joinedMesh = joinControl(droppedMesh, control.Guide);
        joinedMesh = joinedMesh == startMesh ? droppedMesh : joinedMesh;
    }
    MoveTerrainLandformControl(mSettings, control, joinedMesh);
    markEdited(control.Guide, control.Point);
}

void WorldTerrainLandformEditor::CancelDrag()
{
    if (mDragged.IsValid() == true)
    {
        mDragged = {};
        Q_EMIT OutlinesChanged();
    }
}

TerrainLandformSettings WorldTerrainLandformEditor::GetShownGuides() const
{
    TerrainLandformSettings shown = mDragged.IsValid() == true ? mDragSettings : mSettings;
    if (IsDrawing() == true)
    {
        shown.Guides.append(mDrawn);
    }
    return shown;
}

float32 WorldTerrainLandformEditor::GetControlRadius() const
{
    return CONTROL_RADIUS_SHARE * math::Max(math::Min(mExtentMetres.X, mExtentMetres.Y) * CLICK_REACH_SHARE,
                                            mSpacingMetres * CLICK_REACH_CELLS);
}

void WorldTerrainLandformEditor::SelectGuide(qsizetype guide)
{
    if (guide >= 0 && guide < mSettings.Guides.size())
    {
        mGuides->setCurrentRow(static_cast<int32>(guide));
    }
}

bool WorldTerrainLandformEditor::HasInspection() const
{
    return mHasInspection;
}

math::Vector2 WorldTerrainLandformEditor::GetInspectedPoint() const
{
    return mInspectedMesh;
}

const TerrainLandformSection& WorldTerrainLandformEditor::GetSection() const
{
    return mSection;
}

void WorldTerrainLandformEditor::ShowSection(math::Vector2 positionMesh, const TerrainLandformSection& section)
{
    mHasInspection = true;
    mInspectedMesh = positionMesh;
    mSection = section;
    mSectionView->SetSection(section);
    mSectionInfo->setText(section.Description);
    mForm->setRowVisible(mSectionView, true);
    mForm->setRowVisible(mSectionInfo, true);
}

void WorldTerrainLandformEditor::ClearSection()
{
    mHasInspection = false;
    mSection = {};
    mSectionInfo->clear();
    mForm->setRowVisible(mSectionView, false);
    mForm->setRowVisible(mSectionInfo, false);
}

void WorldTerrainLandformEditor::changeTool()
{
    CancelDrag();
    if (IsDrawing() == true)
    {
        if (static_cast<usize>(mDrawn.PointsMesh.size()) >= GetFewestControls(mDrawn.Kind))
        {
            finishDrawing();
        }
        else
        {
            mDrawn = {};
        }
    }
    updateFields();
    Q_EMIT ToolChanged();
}

void WorldTerrainLandformEditor::finishDrawing()
{
    if (static_cast<usize>(mDrawn.PointsMesh.size()) < GetFewestControls(mDrawn.Kind))
    {
        return;
    }
    mDrawn.Id = mSettings.NextId;
    // Neighbouring guides vary independently, and the seed stays editable.
    mDrawn.Seed = mSettings.NextId;
    ++mSettings.NextId;
    mSettings.Guides.append(mDrawn);
    mDrawn = {};
    markEdited(mSettings.Guides.size() - 1, 0);
}

void WorldTerrainLandformEditor::discardDrawing()
{
    mDrawn = {};
    updateFields();
    Q_EMIT OutlinesChanged();
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the guide row, then the entry row inside it.
void WorldTerrainLandformEditor::rebuildGuides(qsizetype guide, qsizetype entry)
{
    {
        const QSignalBlocker blocker(mGuides);
        mGuides->clear();
        for (const TerrainLandform& entryGuide : mSettings.Guides)
        {
            mGuides->addItem(QStringLiteral("%1 · %2 m")
                                 .arg(GetTerrainLandformName(entryGuide), FormatMetres(entryGuide.ReliefMetres)));
        }
        mGuides->setCurrentRow(static_cast<int32>(
            qBound(static_cast<qsizetype>(-1), guide, static_cast<qsizetype>(mGuides->count()) - 1)));
        if (mGuides->currentRow() < 0 && mGuides->count() != 0)
        {
            mGuides->setCurrentRow(0);
        }
    }
    rebuildEntries(entry);
}

void WorldTerrainLandformEditor::rebuildEntries(qsizetype entry)
{
    {
        const QSignalBlocker blocker(mEntries);
        mEntries->clear();
        const qsizetype row = mGuides->currentRow();
        if (row >= 0)
        {
            const TerrainLandform& guide = mSettings.Guides[row];
            for (qsizetype index = 0; index < guide.PointsMesh.size(); ++index)
            {
                mEntries->addItem(QStringLiteral("Control %1").arg(index + 1));
            }
            for (qsizetype index = 0; index < guide.LocksMesh.size(); ++index)
            {
                mEntries->addItem(QStringLiteral("Lock %1 · %2 m")
                                      .arg(index + 1)
                                      .arg(FormatMetres(guide.LocksMesh[index].ReliefMetres)));
            }
            mEntries->setCurrentRow(static_cast<int32>(
                qBound(static_cast<qsizetype>(0), entry, static_cast<qsizetype>(mEntries->count()) - 1)));
        }
    }
    updateFields();
}

void WorldTerrainLandformEditor::updateFields()
{
    terrain::TerrainLandformKind drawnKind = terrain::TerrainLandformKind::Ridge;
    const bool isDrawing = IsDrawing();
    mForm->setRowVisible(mFinish, getDrawnKind(drawnKind) == true && isDrawing == true);
    mForm->setRowVisible(mDiscard, isDrawing);
    mFinish->setEnabled(isDrawing == true &&
                        static_cast<usize>(mDrawn.PointsMesh.size()) >= GetFewestControls(mDrawn.Kind));
    const qsizetype row = mGuides->currentRow();
    const bool hasGuide = row >= 0 && row < mSettings.Guides.size();
    const qsizetype entry = mEntries->currentRow();
    const bool hasEntry = hasGuide == true && entry >= 0;
    const bool isLock = hasEntry == true && entry >= mSettings.Guides[row].PointsMesh.size();
    mForm->setRowVisible(mGuides, hasGuide);
    mForm->setRowVisible(mEntries, hasGuide);
    for (QWidget* field : {static_cast<QWidget*>(mWidth),
                           static_cast<QWidget*>(mRelief),
                           static_cast<QWidget*>(mFalloff),
                           static_cast<QWidget*>(mVariation),
                           static_cast<QWidget*>(mSeed),
                           static_cast<QWidget*>(mRemoveGuide)})
    {
        mForm->setRowVisible(field, hasGuide);
    }
    mForm->setRowVisible(mPositionX, hasEntry);
    mForm->setRowVisible(mPositionZ, hasEntry);
    mForm->setRowVisible(mRemoveEntry, hasEntry);
    mForm->setRowVisible(mLockRadius, isLock);
    mForm->setRowVisible(mLockRelief, isLock);
    if (hasGuide == false)
    {
        return;
    }
    const TerrainLandform& guide = mSettings.Guides[row];
    const QString name = GetTerrainLandformName(guide);
    ShowValue(mWidth, guide.WidthMetres);
    ShowValue(mRelief, guide.ReliefMetres);
    ShowValue(mFalloff, guide.FalloffMetres);
    ShowValue(mVariation, guide.Variation);
    {
        const QSignalBlocker blocker(mSeed);
        mSeed->setValue(guide.Seed);
    }
    mRemoveGuide->setText(QStringLiteral("Remove %1").arg(name));
    if (hasEntry == false)
    {
        return;
    }
    const qsizetype lock = entry - guide.PointsMesh.size();
    const math::Vector2 positionMesh = isLock == true ? guide.LocksMesh[lock].PositionMetres : guide.PointsMesh[entry];
    ShowValue(mPositionX, positionMesh.X);
    ShowValue(mPositionZ, positionMesh.Y);
    if (isLock == true)
    {
        ShowValue(mLockRadius, guide.LocksMesh[lock].RadiusMetres);
        ShowValue(mLockRelief, guide.LocksMesh[lock].ReliefMetres);
        mRemoveEntry->setText(QStringLiteral("Remove lock %1").arg(lock + 1));
        mRemoveEntry->setEnabled(true);
        return;
    }
    mRemoveEntry->setText(QStringLiteral("Remove control %1").arg(entry + 1));
    mRemoveEntry->setEnabled(static_cast<usize>(guide.PointsMesh.size()) > GetFewestControls(guide.Kind));
    mRemoveEntry->setToolTip(mRemoveEntry->isEnabled() == true
                                 ? QString{}
                                 : QStringLiteral("%1 needs its last %2 controls. Remove the guide instead.")
                                       .arg(name)
                                       .arg(GetFewestControls(guide.Kind)));
}

void WorldTerrainLandformEditor::applyFields()
{
    const qsizetype row = mGuides->currentRow();
    const qsizetype entry = mEntries->currentRow();
    if (row < 0 || row >= mSettings.Guides.size())
    {
        return;
    }
    TerrainLandform& guide = mSettings.Guides[row];
    ReadValue(mWidth, guide.WidthMetres);
    ReadValue(mRelief, guide.ReliefMetres);
    ReadValue(mFalloff, guide.FalloffMetres);
    ReadValue(mVariation, guide.Variation);
    guide.Seed = mSeed->value();
    if (entry >= guide.PointsMesh.size())
    {
        terrain::TerrainLandformLock& lock = guide.LocksMesh[entry - guide.PointsMesh.size()];
        ReadValue(mPositionX, lock.PositionMetres.X);
        ReadValue(mPositionZ, lock.PositionMetres.Y);
        ReadValue(mLockRadius, lock.RadiusMetres);
        ReadValue(mLockRelief, lock.ReliefMetres);
    }
    else if (entry >= 0)
    {
        math::Vector2 positionMesh = guide.PointsMesh[entry];
        ReadValue(mPositionX, positionMesh.X);
        ReadValue(mPositionZ, positionMesh.Y);
        MoveTerrainLandformControl(mSettings, {row, entry}, positionMesh);
    }
    markEdited(row, entry);
}

void WorldTerrainLandformEditor::removeGuide()
{
    const qsizetype row = mGuides->currentRow();
    if (row >= 0 && row < mSettings.Guides.size())
    {
        CancelDrag();
        mSettings.Guides.removeAt(row);
        markEdited(row, 0);
    }
}

void WorldTerrainLandformEditor::removeEntry()
{
    const qsizetype row = mGuides->currentRow();
    const qsizetype entry = mEntries->currentRow();
    if (row < 0 || row >= mSettings.Guides.size() || entry < 0)
    {
        return;
    }
    CancelDrag();
    TerrainLandform& guide = mSettings.Guides[row];
    if (entry >= guide.PointsMesh.size())
    {
        guide.LocksMesh.removeAt(entry - guide.PointsMesh.size());
    }
    else if (static_cast<usize>(guide.PointsMesh.size()) > GetFewestControls(guide.Kind))
    {
        guide.PointsMesh.removeAt(entry);
    }
    markEdited(row, entry);
}

void WorldTerrainLandformEditor::markEdited(qsizetype guide, qsizetype entry)
{
    mIsEdited = true;
    rebuildGuides(guide, entry);
    Q_EMIT Edited();
}
} // namespace ludus::editor
