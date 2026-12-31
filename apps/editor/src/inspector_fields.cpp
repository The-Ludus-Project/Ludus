#include "internal/inspector_fields.h"

#include "design_tokens.h"
#include "internal/editor_icons.h"
#include "internal/inspector_section.h"
#include "internal/theme_colour.h"
#include "internal/theme_fonts.h"

#include <ludus/foundation/base/assert.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QAbstractScrollArea>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QColorDialog>
#include <QEvent>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStringList>
#include <QStyle>
#include <QStyleOptionFrame>
#include <QTimer>
#include <QToolButton>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>

namespace ludus::editor
{
using namespace foundation;
namespace
{
constexpr float64 FINE_FACTOR = 0.1;
constexpr float64 COARSE_FACTOR = 10;
/// Round the displayed value to hide floating-point noise without discarding movement from the drag.
constexpr int32 SCRUB_DECIMALS = 6;
/// Room for the longest shortest-float32 text, such as "-1.17549435e-38", with headroom.
constexpr usize FLOAT32_TEXT_CAPACITY = 32;
constexpr float64 DEGREE_STEP = 1;
constexpr float64 DISTANCE_STEP = 0.01;
constexpr float64 UNIT_RANGE_STEP = 0.005;
constexpr float64 SMALL_RANGE_LIMIT = 1.01;
constexpr float64 MINIMUM_STEP = 0.001;
constexpr float64 MAXIMUM_STEP = 1;
constexpr float64 RANGE_DIVISOR = 1000;
/// The shortest value a number field always has room for; it widens beyond this to fit the value it holds.
constexpr QStringView NUMBER_FIELD_SAMPLE = u"-0.000";
/// Pixels QLineEdit keeps between its contents rectangle and its text on each side (QLineEditPrivate's horizontal
/// margin), which no style reports.
constexpr int32 LINE_EDIT_TEXT_MARGIN = 2;
/// Characters an elided label keeps at each end at its narrowest, so a shortened reference still reads.
constexpr int32 ELIDED_KEPT_CHARACTERS = 3;
/// Characters a breadcrumb keeps at each end of its last segment at its narrowest; a name no longer than twice this
/// plus one is never shortened there, so a World's name stays whole beside "… ›".
constexpr int32 BREADCRUMB_KEPT_CHARACTERS = 4;
constexpr int32 AXIS_WIDTH = design::SPACING_MEDIUM;
/// A scrub label that shows its letter: the letter's room and a little air around it.
constexpr int32 LETTER_HANDLE_WIDTH = AXIS_WIDTH + design::SPACING_EXTRA_SMALL;
/// A compact scrub label: a strip beside its field, wide enough to grab, that draws only the axis bar.
constexpr int32 COMPACT_HANDLE_WIDTH = design::SPACING_SMALL;
/// Width of the axis colour bar a tinted scrub label draws.
constexpr int32 AXIS_BAR_WIDTH = 2;
/// Gap between a letter and its field, and between a grid's field columns.
constexpr int32 GRID_CELL_SPACING = design::SPACING_EXTRA_SMALL;
/// Gap between a transform grid's rows, as between inspector form rows.
constexpr int32 GRID_ROW_SPACING = design::SPACING_SMALL;
/// A transform grid has X, Y and Z columns.
constexpr qsizetype GRID_AXIS_COUNT = 3;
/// Significant digits a compact vector row shows from one up, and decimals it shows below one.
constexpr int32 COMPACT_SIGNIFICANT_DIGITS = 4;
constexpr int32 COMPACT_FRACTION_DECIMALS = 3;
const char* const COMPACT_NUMBER_PROPERTY = "isCompactNumber";
constexpr int32 SWATCH_WIDTH = design::SPACING_EXTRA_LARGE + design::SPACING_MEDIUM;
constexpr int32 SWATCH_HEIGHT = design::SPACING_EXTRA_LARGE;
constexpr int32 CHIP_SIZE = design::SPACING_LARGE;
constexpr int32 COPIED_FEEDBACK_MILLISECONDS = 1200;
/// Widest range, in steps, a slider spreads linearly; 1000 positions then move at most ten steps each.
constexpr float64 LINEAR_SLIDER_STEP_LIMIT = 10000;
/// Significant digits a logarithmic slider keeps, so "0.00314" rather than "0.0031415926".
constexpr int32 LOGARITHMIC_SLIDER_DIGITS = 3;
/// Decimals a linear slider never exceeds, whatever its step.
constexpr int32 MAXIMUM_SLIDER_DECIMALS = 6;
constexpr float64 DECIMAL_BASE = 10;
/// Page Up and Page Down move the handle a tenth of its travel.
constexpr int32 SLIDER_PAGE_COUNT = 10;
/// Narrowest a slider gets beside its number: enough travel to aim with a pointer.
constexpr int32 SLIDER_MINIMUM_WIDTH = design::SPACING_PAGE + design::SPACING_LARGE;

/// Nearest integer, halves away from zero.
float64 RoundToInteger(float64 value)
{
    return value < 0 ? -math::Floor(-value + 0.5) : math::Floor(value + 0.5);
}

/// Power of ten of value's leading digit: 2 for 314, -3 for 0.00314.
int32 GetDecimalExponent(float64 magnitude)
{
    int32 exponent = static_cast<int32>(math::Floor(math::Log(magnitude) / math::Log(DECIMAL_BASE)));
    // The quotient of logarithms can land just below an exact power of ten.
    if (math::Pow(DECIMAL_BASE, static_cast<float64>(exponent + 1)) <= magnitude)
    {
        ++exponent;
    }
    else if (math::Pow(DECIMAL_BASE, static_cast<float64>(exponent)) > magnitude)
    {
        --exponent;
    }
    return exponent;
}

/// value rounded to a multiple of 10^-decimals. Only exact powers of ten scale it (dividing by 10^d rather than
/// multiplying by 10^-d), so the result is the double nearest the decimal and prints without residue.
float64 RoundToDecimals(float64 value, int32 decimals)
{
    if (decimals < 0)
    {
        const float64 unit = math::Pow(DECIMAL_BASE, static_cast<float64>(-decimals));
        return RoundToInteger(value / unit) * unit;
    }
    const float64 scale = math::Pow(DECIMAL_BASE, static_cast<float64>(decimals));
    return RoundToInteger(value * scale) / scale;
}

/// Signed logarithmic coordinate of value: linear within step of zero, logarithmic beyond.
float64 ComputeSignedLogarithm(float64 value, float64 step)
{
    const float64 magnitude = math::Log(1 + math::Abs(value) / step);
    return value < 0 ? -magnitude : magnitude;
}

float64 InvertSignedLogarithm(float64 coordinate, float64 step)
{
    const float64 magnitude = step * (math::Exp(math::Abs(coordinate)) - 1);
    return coordinate < 0 ? -magnitude : magnitude;
}

/// Where value lies along the mapping's scale, as a fraction 0 to 1 of the range.
float64 ComputeSliderFraction(float64 value, const SliderMapping& mapping)
{
    const float64 clamped = math::Clamp(value, mapping.Minimum, mapping.Maximum);
    if (mapping.Scale == SliderScale::Linear)
    {
        return (clamped - mapping.Minimum) / (mapping.Maximum - mapping.Minimum);
    }
    const float64 low = ComputeSignedLogarithm(mapping.Minimum, mapping.Step);
    const float64 high = ComputeSignedLogarithm(mapping.Maximum, mapping.Step);
    return (ComputeSignedLogarithm(clamped, mapping.Step) - low) / (high - low);
}
} // namespace

QString FormatInspectorNumber(float64 value)
{
    const float32 narrowed = static_cast<float32>(value);
    if (math::IsFinite(value) == true && static_cast<float64>(narrowed) == value)
    {
        // Most stored numbers are float32 round trips. Their shortest float32 text reads "43.465271" where the
        // shortest double text spells out every binary digit ("43.46527099609375"), and reads back as the same float.
        std::array<char, FLOAT32_TEXT_CAPACITY> text{};
        const std::to_chars_result result = std::to_chars(text.data(), text.data() + text.size(), narrowed);
        if (result.ec == std::errc())
        {
            return QString::fromLatin1(text.data(), static_cast<qsizetype>(result.ptr - text.data()));
        }
    }
    return QString::number(value, 'g', QLocale::FloatingPointShortest);
}

QString FormatStoredNumber(float64 value)
{
    return QString::number(value, 'g', QLocale::FloatingPointShortest);
}

QString FormatCompactInspectorNumber(float64 value)
{
    if (math::IsFinite(value) == false)
    {
        return FormatInspectorNumber(value);
    }
    const float64 magnitude = math::Abs(value);
    int32 decimals = COMPACT_FRACTION_DECIMALS;
    if (magnitude >= 1)
    {
        // Digits before the point: 1 for 1.878, 2 for 18.76, 3 for 100.8.
        int32 wholeDigits = 1;
        for (float64 limit = DECIMAL_BASE; magnitude >= limit && wholeDigits < COMPACT_SIGNIFICANT_DIGITS;
             limit *= DECIMAL_BASE)
        {
            ++wholeDigits;
        }
        decimals = COMPACT_SIGNIFICANT_DIGITS - wholeDigits;
    }
    QString text = QString::number(value, 'f', decimals);
    if (text.contains(QLatin1Char('.')) == true)
    {
        while (text.endsWith(QLatin1Char('0')) == true)
        {
            text.chop(1);
        }
        if (text.endsWith(QLatin1Char('.')) == true)
        {
            text.chop(1);
        }
    }
    if (text == QStringLiteral("-0"))
    {
        text = QStringLiteral("0");
    }
    // A small value that would round to zero keeps its first digits instead of reading as nothing.
    if (text == QStringLiteral("0") && value != 0)
    {
        return QString::number(value, 'g', COMPACT_FRACTION_DECIMALS);
    }
    return text;
}

void MarkCompactNumberField(QLineEdit& inoutField)
{
    inoutField.setProperty(COMPACT_NUMBER_PROPERTY, true);
}

bool IsCompactNumberField(const QLineEdit& field)
{
    return field.property(COMPACT_NUMBER_PROPERTY).toBool();
}

bool HasSliderRange(float64 minimum, float64 maximum)
{
    return math::IsFinite(minimum) == true && math::IsFinite(maximum) == true && maximum > minimum;
}

bool ShouldUseSlider(float64 minimum, float64 maximum, const QString& unit)
{
    // Angles and distances are typed or scrubbed: a slider over ±360° or kilometres moves in jumps nobody can aim.
    return HasSliderRange(minimum, maximum) == true && unit != QStringLiteral("°") && unit != QStringLiteral("m");
}

SliderMapping MakeSliderMapping(float64 minimum, float64 maximum, float64 step, bool isInteger)
{
    const float64 sliderStep = isInteger == true ? math::Max(step, 1.0) : step;
    const bool isNarrow = (maximum - minimum) / sliderStep <= LINEAR_SLIDER_STEP_LIMIT;
    return
    {
        .Minimum = minimum,
        .Maximum = maximum,
        .Step = sliderStep,
        .Scale = isNarrow == true ? SliderScale::Linear : SliderScale::Logarithmic,
        .IsInteger = isInteger,
    };
}

float64 ConvertSliderPositionToValue(int32 position, const SliderMapping& mapping)
{
    if (position <= 0)
    {
        return mapping.Minimum;
    }
    if (position >= SLIDER_POSITION_COUNT)
    {
        return mapping.Maximum;
    }
    const float64 fraction = static_cast<float64>(position) / static_cast<float64>(SLIDER_POSITION_COUNT);
    float64 value = 0;
    if (mapping.Scale == SliderScale::Linear)
    {
        value = mapping.Minimum + fraction * (mapping.Maximum - mapping.Minimum);
        const int32 decimals = math::Clamp(-GetDecimalExponent(mapping.Step), 0, MAXIMUM_SLIDER_DECIMALS);
        value = RoundToDecimals(value, decimals);
    }
    else
    {
        const float64 low = ComputeSignedLogarithm(mapping.Minimum, mapping.Step);
        const float64 high = ComputeSignedLogarithm(mapping.Maximum, mapping.Step);
        value = InvertSignedLogarithm(low + fraction * (high - low), mapping.Step);
        if (value != 0)
        {
            const int32 decimals = LOGARITHMIC_SLIDER_DIGITS - 1 - GetDecimalExponent(math::Abs(value));
            value = RoundToDecimals(value, decimals);
        }
    }
    if (mapping.IsInteger == true)
    {
        value = RoundToInteger(value);
    }
    return math::Clamp(value, mapping.Minimum, mapping.Maximum);
}

int32 ConvertValueToSliderPosition(float64 value, const SliderMapping& mapping)
{
    const float64 position = RoundToInteger(ComputeSliderFraction(value, mapping) * SLIDER_POSITION_COUNT);
    return math::Clamp(static_cast<int32>(position), 0, SLIDER_POSITION_COUNT);
}

BoundedSlider::BoundedSlider(QLineEdit& inoutField, const SliderMapping& mapping, QWidget* parentOrNull)
    : QSlider(Qt::Horizontal, parentOrNull), mField(inoutField), mMapping(mapping)
{
    setObjectName(QStringLiteral("inspectorSlider"));
    setRange(0, SLIDER_POSITION_COUNT);
    setPageStep(SLIDER_POSITION_COUNT / SLIDER_PAGE_COUNT);
    setFocusPolicy(Qt::StrongFocus);
    setAccessibleName(inoutField.accessibleName() + QStringLiteral(" slider"));
    QString tip = QStringLiteral("Drag to choose a value from %1 to %2.")
                      .arg(FormatInspectorNumber(mapping.Minimum), FormatInspectorNumber(mapping.Maximum));
    if (mapping.Scale == SliderScale::Logarithmic)
    {
        tip += QStringLiteral(" The scale is logarithmic: small values get fine steps. Type in the field for an "
                              "exact value.");
    }
    setToolTip(tip);
    setEnabled(inoutField.isEnabled());
    followField();
    connect(&mField, &QLineEdit::textChanged, this, &BoundedSlider::followField);
    connect(this, &QSlider::valueChanged, this, &BoundedSlider::writeField);
    mField.installEventFilter(this);
}

bool BoundedSlider::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == &mField && event->type() == QEvent::EnabledChange)
    {
        setEnabled(mField.isEnabled());
    }
    return QSlider::eventFilter(watched, event);
}

void BoundedSlider::wheelEvent(QWheelEvent* event)
{
    if (hasFocus() == false)
    {
        event->ignore();
        return;
    }
    QSlider::wheelEvent(event);
}

void BoundedSlider::followField()
{
    if (mIsWriting == true)
    {
        return;
    }
    bool isNumber = false;
    const float64 value = mField.text().toDouble(&isNumber);
    if (isNumber == false || math::IsFinite(value) == false)
    {
        return;
    }
    const QSignalBlocker blocker(this);
    setValue(ConvertValueToSliderPosition(value, mMapping));
}

void BoundedSlider::writeField(int32 position)
{
    const QString text = FormatInspectorNumber(ConvertSliderPositionToValue(position, mMapping));
    if (text == mField.text())
    {
        return;
    }
    mIsWriting = true;
    mField.setText(text);
    Q_EMIT mField.textEdited(text);
    mIsWriting = false;
}

QWidget* MakeSliderRow(QLineEdit& inoutField, const SliderMapping& mapping, QWidget* parentOrNull)
{
    QWidget* row = new QWidget(parentOrNull);
    row->setObjectName(QStringLiteral("inspectorSliderRow"));
    QHBoxLayout* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(design::SPACING_SMALL);
    inoutField.setParent(row);
    // The number keeps the width its value needs (never less than a short value such as the range's ends), and the
    // slider fills the rest of the field column rather than shrinking to a stub beside a wide, mostly empty field.
    const QString widestEnd =
        FormatInspectorNumber(mapping.Minimum).size() > FormatInspectorNumber(mapping.Maximum).size()
            ? FormatInspectorNumber(mapping.Minimum)
            : FormatInspectorNumber(mapping.Maximum);
    const auto fit = [&inoutField, widestEnd]() {
        const int32 shortest = std::max(ComputeLineEditWidth(inoutField, NUMBER_FIELD_SAMPLE.toString()),
                                        ComputeLineEditWidth(inoutField, widestEnd));
        inoutField.setFixedWidth(std::max(shortest, ComputeLineEditWidth(inoutField, inoutField.text())));
    };
    fit();
    QObject::connect(&inoutField, &QLineEdit::textChanged, &inoutField, fit);
    inoutField.setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    BoundedSlider* slider = new BoundedSlider(inoutField, mapping, row);
    slider->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    slider->setMinimumWidth(SLIDER_MINIMUM_WIDTH);
    layout->addWidget(slider, 1);
    layout->addWidget(&inoutField, 0);
    return row;
}

float64 ComputeScrubbedValue(float64 previousValue,
                             int32 deltaPixels,
                             const ScrubSettings& settings,
                             Qt::KeyboardModifiers modifiers)
{
    float64 step = settings.Step;
    if (modifiers.testFlag(Qt::ShiftModifier) == true)
    {
        step *= FINE_FACTOR;
    }
    else if (modifiers.testFlag(Qt::ControlModifier) == true)
    {
        step *= COARSE_FACTOR;
    }
    float64 value = previousValue + static_cast<float64>(deltaPixels) * step;
    if (settings.Maximum > settings.Minimum)
    {
        value = math::Clamp(value, settings.Minimum, settings.Maximum);
    }
    return value;
}

float64 GetScrubStep(const QString& unit, float64 minimum, float64 maximum)
{
    const float64 range = maximum - minimum;
    if (unit == QStringLiteral("°"))
    {
        return DEGREE_STEP;
    }
    if (range > 0 && range <= SMALL_RANGE_LIMIT)
    {
        return UNIT_RANGE_STEP;
    }
    if (unit == QStringLiteral("m") || unit == QStringLiteral("×"))
    {
        return DISTANCE_STEP;
    }
    return math::Clamp(range / RANGE_DIVISOR, MINIMUM_STEP, MAXIMUM_STEP);
}

int32 ComputeLineEditWidth(const QLineEdit& field, const QString& text)
{
    QStyleOptionFrame option;
    option.initFrom(&field);
    option.rect = field.contentsRect();
    option.lineWidth =
        field.hasFrame() == true ? field.style()->pixelMetric(QStyle::PM_DefaultFrameWidth, &option, &field) : 0;
    option.midLineWidth = 0;
    option.state |= QStyle::State_Sunken;
    option.features = QStyleOptionFrame::None;
    const QMargins margins = field.textMargins();
    const int32 cursorWidth = field.style()->pixelMetric(QStyle::PM_TextCursorWidth, &option, &field);
    const QFontMetrics metrics = field.fontMetrics();
    const int32 contentsWidth =
        metrics.horizontalAdvance(text) + margins.left() + margins.right() + 2 * LINE_EDIT_TEXT_MARGIN + cursorWidth;
    const QSize contents(contentsWidth, metrics.height() + margins.top() + margins.bottom());
    return field.style()->sizeFromContents(QStyle::CT_LineEdit, &option, contents, &field).width();
}

int32 GetReadableFieldWidth(const QFontMetrics& metrics)
{
    return metrics.horizontalAdvance(NUMBER_FIELD_SAMPLE.toString()) + design::SPACING_PAGE;
}

void SetNumberFieldMinimumWidth(QLineEdit& inoutField)
{
    const auto fit = [&inoutField]() {
        const int32 shortest = ComputeLineEditWidth(inoutField, NUMBER_FIELD_SAMPLE.toString());
        inoutField.setMinimumWidth(std::max(shortest, ComputeLineEditWidth(inoutField, inoutField.text())));
    };
    fit();
    // Connected once: the property marks a field whose width already follows its text.
    if (inoutField.property("isFittedToValue").toBool() == false)
    {
        inoutField.setProperty("isFittedToValue", true);
        QObject::connect(&inoutField, &QLineEdit::textChanged, &inoutField, fit);
    }
}

namespace
{
/// Puts every label of a form above its field while the field column beside the widest label would be too narrow
/// for a number and a colour chip, so a long label such as "Reflectance (linear RGB)" does not squeeze every value
/// into a sliver. Labels above their fields take the caption colour, so the values stand out.
class FormWrapFilter final : public QObject
{
public:
    FormWrapFilter(QFormLayout& inoutForm, QWidget& inoutOwner) : QObject(&inoutOwner), mForm(inoutForm)
    {
        inoutOwner.installEventFilter(this);
    }

    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::Resize || event->type() == QEvent::LayoutRequest)
        {
            update(*static_cast<QWidget*>(watched));
        }
        return QObject::eventFilter(watched, event);
    }

private:
    void update(const QWidget& owner)
    {
        // Inside the Properties dock one shared label column lays out every form instead.
        if (InspectorLabelColumn::FindOrNull(owner) != nullptr)
        {
            return;
        }
        int32 widestLabel = 0;
        for (int32 row = 0; row < mForm.rowCount(); ++row)
        {
            const QLayoutItem* labelOrNull = mForm.itemAt(row, QFormLayout::LabelRole);
            if (labelOrNull != nullptr && labelOrNull->isEmpty() == false)
            {
                widestLabel = std::max(widestLabel, labelOrNull->sizeHint().width());
            }
        }
        const QMargins margins = mForm.contentsMargins();
        const int32 width = owner.contentsRect().width() - margins.left() - margins.right();
        const int32 fieldColumn = width - widestLabel - std::max(mForm.horizontalSpacing(), 0);
        const int32 readableField = GetReadableFieldWidth(owner.fontMetrics());
        const bool shouldWrapAll = widestLabel > 0 && fieldColumn < readableField;
        const QFormLayout::RowWrapPolicy policy =
            shouldWrapAll == true ? QFormLayout::WrapAllRows : QFormLayout::WrapLongRows;
        if (mForm.rowWrapPolicy() == policy)
        {
            return;
        }
        mForm.setRowWrapPolicy(policy);
        for (int32 row = 0; row < mForm.rowCount(); ++row)
        {
            const QLayoutItem* labelOrNull = mForm.itemAt(row, QFormLayout::LabelRole);
            QWidget* labelWidgetOrNull = labelOrNull != nullptr ? labelOrNull->widget() : nullptr;
            if (labelWidgetOrNull != nullptr)
            {
                labelWidgetOrNull->setForegroundRole(shouldWrapAll == true ? QPalette::PlaceholderText
                                                                           : QPalette::WindowText);
            }
        }
    }

    QFormLayout& mForm;
};
} // namespace

void ConfigureInspectorForm(QFormLayout& inoutForm)
{
    inoutForm.setProperty("isInspectorForm", true);
    inoutForm.setRowWrapPolicy(QFormLayout::WrapLongRows);
    inoutForm.setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    QWidget* ownerOrNull = inoutForm.parentWidget();
    if (ownerOrNull != nullptr)
    {
        static_cast<void>(new FormWrapFilter(inoutForm, *ownerOrNull));
    }
}

WrappingRowLayout::WrappingRowLayout(QWidget* parentOrNull, int32 spacingPixels)
    : QLayout(parentOrNull), mSpacingPixels(spacingPixels)
{
    setContentsMargins(0, 0, 0, 0);
}

WrappingRowLayout::~WrappingRowLayout()
{
    for (QLayoutItem* item : mItems)
    {
        delete item;
    }
}

void WrappingRowLayout::AddWidget(QWidget& inoutWidget, int32 stretch)
{
    addChildWidget(&inoutWidget);
    mItems.append(new QWidgetItem(&inoutWidget));
    mStretches.append(stretch);
    invalidate();
}

void WrappingRowLayout::addItem(QLayoutItem* item)
{
    mItems.append(item);
    mStretches.append(0);
    invalidate();
}

int WrappingRowLayout::count() const
{
    return static_cast<int>(mItems.size());
}

QLayoutItem* WrappingRowLayout::itemAt(int index) const
{
    return index >= 0 && index < mItems.size() ? mItems[index] : nullptr;
}

QLayoutItem* WrappingRowLayout::takeAt(int index)
{
    if (index < 0 || index >= mItems.size())
    {
        return nullptr;
    }
    mStretches.removeAt(index);
    QLayoutItem* item = mItems.takeAt(index);
    invalidate();
    return item;
}

QSize WrappingRowLayout::sizeHint() const
{
    int32 width = 0;
    int32 height = 0;
    int32 shown = 0;
    for (const QLayoutItem* item : mItems)
    {
        if (item->isEmpty() == true)
        {
            continue;
        }
        width += item->sizeHint().width();
        height = std::max(height, item->sizeHint().height());
        ++shown;
    }
    const QMargins margins = contentsMargins();
    width += std::max(shown - 1, 0) * mSpacingPixels + margins.left() + margins.right();
    return QSize(width, height + margins.top() + margins.bottom());
}

QSize WrappingRowLayout::minimumSize() const
{
    // Stacked, the layout is as narrow as its widest item.
    int32 width = 0;
    int32 height = 0;
    for (const QLayoutItem* item : mItems)
    {
        if (item->isEmpty() == true)
        {
            continue;
        }
        width = std::max(width, item->minimumSize().width());
        height = std::max(height, item->minimumSize().height());
    }
    const QMargins margins = contentsMargins();
    return QSize(width + margins.left() + margins.right(), height + margins.top() + margins.bottom());
}

Qt::Orientations WrappingRowLayout::expandingDirections() const
{
    return Qt::Horizontal;
}

bool WrappingRowLayout::hasHeightForWidth() const
{
    return true;
}

int WrappingRowLayout::heightForWidth(int width) const
{
    const QMargins margins = contentsMargins();
    const QRect area(0, 0, width - margins.left() - margins.right(), 0);
    return arrange(area, false) + margins.top() + margins.bottom();
}

void WrappingRowLayout::setGeometry(const QRect& rectangle)
{
    QLayout::setGeometry(rectangle);
    const QRect area = rectangle.marginsRemoved(contentsMargins());
    mIsStacked = fitsInOneRow(area.width()) == false;
    static_cast<void>(arrange(area, true));
}

bool WrappingRowLayout::fitsInOneRow(int32 width) const
{
    int32 needed = 0;
    int32 shown = 0;
    for (const QLayoutItem* item : mItems)
    {
        if (item->isEmpty() == false)
        {
            needed += item->minimumSize().width();
            ++shown;
        }
    }
    return needed + std::max(shown - 1, 0) * mSpacingPixels <= width;
}

int32 WrappingRowLayout::arrange(const QRect& area, bool shouldPlace) const
{
    QVector<qsizetype> shown;
    for (qsizetype i = 0; i < mItems.size(); ++i)
    {
        if (mItems[i]->isEmpty() == false)
        {
            shown.append(i);
        }
    }
    if (shown.isEmpty() == true)
    {
        return 0;
    }
    const auto getHeight = [](const QLayoutItem& item, int32 width) {
        return item.hasHeightForWidth() == true ? item.heightForWidth(width) : item.sizeHint().height();
    };
    if (fitsInOneRow(area.width()) == false)
    {
        int32 y = area.top();
        for (const qsizetype index : shown)
        {
            QLayoutItem* item = mItems[index];
            const int32 width = std::min(area.width(), item->maximumSize().width());
            const int32 height = getHeight(*item, width);
            if (shouldPlace == true)
            {
                item->setGeometry(QRect(area.left(), y, width, height));
            }
            y += height + mSpacingPixels;
        }
        return y - mSpacingPixels - area.top();
    }
    // One row: every item starts at its minimum width; items without stretch grow to their size hint, then the rest
    // of the width is shared by stretch.
    QVector<int32> widths;
    int32 spare = area.width() - std::max(static_cast<int32>(shown.size()) - 1, 0) * mSpacingPixels;
    int32 totalStretch = 0;
    for (const qsizetype index : shown)
    {
        widths.append(mItems[index]->minimumSize().width());
        spare -= widths.last();
        totalStretch += mStretches[index];
    }
    for (qsizetype i = 0; i < shown.size(); ++i)
    {
        const QLayoutItem* item = mItems[shown[i]];
        if (mStretches[shown[i]] == 0 && spare > 0)
        {
            const int32 growth = std::min(spare, std::max(item->sizeHint().width() - widths[i], 0));
            widths[i] += growth;
            spare -= growth;
        }
    }
    if (totalStretch > 0 && spare > 0)
    {
        const int32 shared = spare;
        for (qsizetype i = 0; i < shown.size(); ++i)
        {
            const int32 share = shared * mStretches[shown[i]] / totalStretch;
            widths[i] = std::min(widths[i] + share, mItems[shown[i]]->maximumSize().width());
        }
    }
    int32 rowHeight = 0;
    for (qsizetype i = 0; i < shown.size(); ++i)
    {
        rowHeight = std::max(rowHeight, getHeight(*mItems[shown[i]], widths[i]));
    }
    if (shouldPlace == true)
    {
        int32 x = area.left();
        for (qsizetype i = 0; i < shown.size(); ++i)
        {
            QLayoutItem* item = mItems[shown[i]];
            const int32 height = std::min(rowHeight, item->maximumSize().height());
            item->setGeometry(QRect(x, area.top() + (rowHeight - height) / 2, widths[i], height));
            x += widths[i] + mSpacingPixels;
        }
    }
    return rowHeight;
}

namespace
{
/// Sets a scroll area's vertical scroll bar policy from its style, and again whenever the style of the scroll area or
/// of its bar changes (the macOS style tells its scroll bars when the "Show scroll bars" setting changes).
class VerticalScrollBarReservation final : public QObject
{
public:
    explicit VerticalScrollBarReservation(QAbstractScrollArea& inoutScrollArea)
        : QObject(&inoutScrollArea), mScrollArea(inoutScrollArea)
    {
        inoutScrollArea.installEventFilter(this);
        inoutScrollArea.verticalScrollBar()->installEventFilter(this);
        apply();
    }

    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::StyleChange)
        {
            apply();
        }
        return QObject::eventFilter(watched, event);
    }

private:
    void apply()
    {
        const QScrollBar* bar = mScrollArea.verticalScrollBar();
        const bool isTransient = bar->style()->styleHint(QStyle::SH_ScrollBar_Transient, nullptr, bar) != 0;
        const Qt::ScrollBarPolicy policy = isTransient == true ? Qt::ScrollBarAsNeeded : Qt::ScrollBarAlwaysOn;
        if (mScrollArea.verticalScrollBarPolicy() != policy)
        {
            mScrollArea.setVerticalScrollBarPolicy(policy);
        }
    }

    QAbstractScrollArea& mScrollArea;
};
} // namespace

void ReserveVerticalScrollBar(QAbstractScrollArea& inoutScrollArea)
{
    static_cast<void>(new VerticalScrollBarReservation(inoutScrollArea));
}

ElidedLabel::ElidedLabel(const QString& text, QWidget* parentOrNull) : QLabel(text, parentOrNull)
{
    setTextFormat(Qt::PlainText);
    setWordWrap(false);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
}

bool ElidedLabel::IsElided() const
{
    return GetShownText() != text();
}

namespace
{
/// The breadcrumb text shortened to width pixels: whole leading segments give way to "…" first, then the middle of the
/// last segment. pinnedPrefix, when the text starts with it, is always kept.
[[nodiscard]] QString ElideBreadcrumb(const QFontMetrics& metrics,
                                      const QString& text,
                                      const QString& separator,
                                      const QString& pinnedPrefix,
                                      int32 width)
{
    if (metrics.horizontalAdvance(text) <= width)
    {
        return text;
    }
    const QString prefix = text.startsWith(pinnedPrefix) == true ? pinnedPrefix : QString();
    const QStringList segments = text.mid(prefix.size()).split(separator);
    const QString ellipsis = QStringLiteral("…");
    for (qsizetype dropped = 1; dropped < segments.size(); ++dropped)
    {
        const QString candidate = prefix + ellipsis + separator + segments.mid(dropped).join(separator);
        if (metrics.horizontalAdvance(candidate) <= width)
        {
            return candidate;
        }
    }
    // Only the last segment is left: it keeps the "… ›" marker while it still shows enough of itself to read.
    const QString marker = segments.size() > 1 ? prefix + ellipsis + separator : prefix;
    const int32 markerWidth = metrics.horizontalAdvance(marker);
    const QString name = segments.last();
    const QString shortest = name.left(BREADCRUMB_KEPT_CHARACTERS) + ellipsis + name.right(BREADCRUMB_KEPT_CHARACTERS);
    if (metrics.horizontalAdvance(shortest) <= width - markerWidth)
    {
        return marker + metrics.elidedText(name, Qt::ElideMiddle, width - markerWidth);
    }
    const int32 prefixWidth = metrics.horizontalAdvance(prefix);
    return prefix + metrics.elidedText(name, Qt::ElideMiddle, width - prefixWidth);
}
} // namespace

QString ElidedLabel::GetShownText() const
{
    const int32 width = contentsRect().width() - 2 * margin() - indent();
    if (mBreadcrumbSeparator.isEmpty() == false)
    {
        return ElideBreadcrumb(fontMetrics(), text(), mBreadcrumbSeparator, mPinnedPrefix, width);
    }
    return fontMetrics().elidedText(text(), Qt::ElideMiddle, width);
}

void ElidedLabel::SetBreadcrumb(const QString& separator, const QString& pinnedPrefix)
{
    mBreadcrumbSeparator = separator;
    mPinnedPrefix = pinnedPrefix;
    updateGeometry();
    update();
}

void ElidedLabel::SetIsFlexibleWidth(bool isFlexible)
{
    mIsFlexibleWidth = isFlexible;
    updateGeometry();
}

QSize ElidedLabel::sizeHint() const
{
    const QSize natural = QLabel::sizeHint();
    // A flexible label asks for no more than it must, so a long text never pushes its row wider than the panel;
    // the layout then hands it whatever width is left.
    return mIsFlexibleWidth == true ? QSize(minimumSizeHint().width(), natural.height()) : natural;
}

QSize ElidedLabel::minimumSizeHint() const
{
    const QString whole = text();
    const QMargins margins = contentsMargins();
    if (mBreadcrumbSeparator.isEmpty() == false)
    {
        // The narrowest breadcrumb: the unsaved mark, "… ›" for the folders, and the name with its ends kept.
        const QString prefix = whole.startsWith(mPinnedPrefix) == true ? mPinnedPrefix : QString();
        const QStringList segments = whole.mid(prefix.size()).split(mBreadcrumbSeparator);
        const QString name = segments.last();
        const QString shortName =
            name.size() <= 2 * BREADCRUMB_KEPT_CHARACTERS + 1
                ? name
                : name.left(BREADCRUMB_KEPT_CHARACTERS) + QStringLiteral("…") + name.right(BREADCRUMB_KEPT_CHARACTERS);
        const QString narrowest =
            prefix + (segments.size() > 1 ? QStringLiteral("…") + mBreadcrumbSeparator : QString()) + shortName;
        return QSize(fontMetrics().horizontalAdvance(narrowest) + 2 * margin() + margins.left() + margins.right(),
                     QLabel::minimumSizeHint().height());
    }
    if (whole.size() <= 2 * ELIDED_KEPT_CHARACTERS)
    {
        return QLabel::minimumSizeHint();
    }
    const QString shortest =
        whole.left(ELIDED_KEPT_CHARACTERS) + QStringLiteral("…") + whole.right(ELIDED_KEPT_CHARACTERS);
    return QSize(fontMetrics().horizontalAdvance(shortest) + 2 * margin() + margins.left() + margins.right(),
                 QLabel::minimumSizeHint().height());
}

void ElidedLabel::paintEvent(QPaintEvent* event)
{
    if (mBreadcrumbSeparator.isEmpty() == false && IsElided() == false)
    {
        // Whole text: the label's own painting, which keeps the text selectable.
        QLabel::paintEvent(event);
        return;
    }
    QPainter painter(this);
    const QRect area = contentsRect().adjusted(margin(), margin(), -margin(), -margin());
    style()->drawItemText(&painter, area, alignment(), palette(), isEnabled(), GetShownText(), foregroundRole());
}

ScrubLabel::ScrubLabel(const QString& text, QLineEdit& inoutField, const ScrubSettings& settings, QWidget* parentOrNull)
    : QLabel(text, parentOrNull), mField(inoutField), mSettings(settings)
{
    setCursor(Qt::SizeHorCursor);
    setFixedWidth(LETTER_HANDLE_WIDTH);
    setAlignment(Qt::AlignCenter);
    setToolTip(QStringLiteral("Drag left or right to change the value. Shift is fine, Control is coarse."));
    setObjectName(QStringLiteral("inspectorScrub:") + text);
}

void ScrubLabel::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton)
    {
        QLabel::mousePressEvent(event);
        return;
    }
    bool isNumber = false;
    mScrubValue = mField.text().toDouble(&isNumber);
    if (isNumber == false)
    {
        mField.setFocus();
        return;
    }
    mPreviousPointerX = event->globalPosition().toPoint().x();
    mIsScrubbing = true;
    mHasMoved = false;
    event->accept();
}

// Thanks to Baku Hashimoto and Jun Kato, “Tweeq: Parameter-Tuning GUI Widgets by/for Creative Professionals”
// (UIST ’25, §4.2.1, https://doi.org/10.1145/3746059.3747723), for sensitivity changes within a single drag.
// Ludus uses its existing keyboard modifiers to set sensitivity.
void ScrubLabel::mouseMoveEvent(QMouseEvent* event)
{
    if (mIsScrubbing == false)
    {
        QLabel::mouseMoveEvent(event);
        return;
    }
    const int32 pointerX = event->globalPosition().toPoint().x();
    const int32 delta = pointerX - mPreviousPointerX;
    if (delta == 0)
    {
        event->accept();
        return;
    }
    mHasMoved = true;
    mPreviousPointerX = pointerX;
    // Keep the clamped, unrounded value so fine motion accumulates and reversing at a bound responds immediately.
    mScrubValue = ComputeScrubbedValue(mScrubValue, delta, mSettings, event->modifiers());
    const float64 scale = std::pow(10.0, static_cast<float64>(SCRUB_DECIMALS));
    const float64 value = std::round(mScrubValue * scale) / scale;
    // A compact vector row keeps its short numbers while dragging, so the row never jumps to stacked fields.
    const QString text =
        IsCompactNumberField(mField) == true ? FormatCompactInspectorNumber(value) : FormatInspectorNumber(value);
    if (text != mField.text())
    {
        mField.setText(text);
        Q_EMIT mField.textEdited(text);
        Q_EMIT Scrubbed();
    }
    event->accept();
}

void ScrubLabel::mouseReleaseEvent(QMouseEvent* event)
{
    if (mIsScrubbing == false)
    {
        QLabel::mouseReleaseEvent(event);
        return;
    }
    mIsScrubbing = false;
    if (mHasMoved == false)
    {
        mField.setFocus();
        mField.selectAll();
    }
    event->accept();
}

void ScrubLabel::SetAxisTint(const QColor& tint)
{
    mTint = tint;
    update();
}

void ScrubLabel::SetIsCompact(bool isCompact)
{
    if (mIsCompact == isCompact)
    {
        return;
    }
    mIsCompact = isCompact;
    setFixedWidth(isCompact == true ? COMPACT_HANDLE_WIDTH : LETTER_HANDLE_WIDTH);
    update();
}

QSize ScrubLabel::sizeHint() const
{
    const QSize natural = QLabel::sizeHint();
    return mIsCompact == true ? QSize(COMPACT_HANDLE_WIDTH, natural.height()) : natural;
}

QSize ScrubLabel::minimumSizeHint() const
{
    const QSize natural = QLabel::minimumSizeHint();
    return mIsCompact == true ? QSize(COMPACT_HANDLE_WIDTH, natural.height()) : natural;
}

void ScrubLabel::paintEvent(QPaintEvent* event)
{
    if (mTint.isValid() == true)
    {
        // A short bar in the axis colour: centred in a compact strip, at the left of a lettered label.
        QPainter painter(this);
        const QRect area = rect().adjusted(0, design::SPACING_EXTRA_SMALL, 0, -design::SPACING_EXTRA_SMALL);
        const int32 left = mIsCompact == true ? (width() - AXIS_BAR_WIDTH) / 2 : 0;
        painter.fillRect(QRect(left, area.top(), AXIS_BAR_WIDTH, area.height()), mTint);
    }
    if (mIsCompact == false)
    {
        QLabel::paintEvent(event);
    }
}

QWidget* MakeVectorRow(const QVector<VectorComponent>& components,
                       const QString& unit,
                       QWidget* parentOrNull,
                       const std::function<void()>& onScrubbed)
{
    QWidget* row = new QWidget(parentOrNull);
    row->setObjectName(QStringLiteral("inspectorVectorRow"));
    WrappingRowLayout* layout = new WrappingRowLayout(row, design::SPACING_SMALL);
    for (qsizetype i = 0; i < components.size(); ++i)
    {
        const VectorComponent& component = components[i];
        // Each letter stays beside its field, so a stacked row still reads "X 0", "Y 1", "Z 0".
        QWidget* pair = new QWidget(row);
        pair->setObjectName(QStringLiteral("inspectorVectorPair:") + component.Name);
        QHBoxLayout* pairLayout = new QHBoxLayout(pair);
        pairLayout->setContentsMargins(0, 0, 0, 0);
        pairLayout->setSpacing(design::SPACING_EXTRA_SMALL);
        ScrubLabel* label = new ScrubLabel(component.Name, *component.FieldOrNull, component.Settings, pair);
        QObject::connect(label, &ScrubLabel::Scrubbed, row, onScrubbed);
        component.FieldOrNull->setParent(pair);
        component.FieldOrNull->setProperty("density", QStringLiteral("compact"));
        SetNumberFieldMinimumWidth(*component.FieldOrNull);
        component.FieldOrNull->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        pairLayout->addWidget(label);
        pairLayout->addWidget(component.FieldOrNull, 1);
        if (i + 1 == components.size() && unit.isEmpty() == false)
        {
            QLabel* unitLabel = new QLabel(unit, pair);
            unitLabel->setObjectName(QStringLiteral("inspectorUnit"));
            unitLabel->setForegroundRole(QPalette::PlaceholderText);
            pairLayout->addWidget(unitLabel);
        }
        layout->AddWidget(*pair, 1);
    }
    return row;
}

namespace
{
/// The axis colour token for a transform grid column.
design::ThemeColour GetAxisColour(qsizetype axis)
{
    if (axis == 0)
    {
        return design::ThemeColour::AxisX;
    }
    return axis == 1 ? design::ThemeColour::AxisY : design::ThemeColour::AxisZ;
}
} // namespace

TransformGrid::TransformGrid(QWidget* parentOrNull, const std::function<void()>& onEdited)
    : QWidget(parentOrNull), mOnEdited(onEdited)
{
    setObjectName(QStringLiteral("inspectorTransformGrid"));
    QSizePolicy policy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    policy.setHeightForWidth(true);
    setSizePolicy(policy);
}

void TransformGrid::AddRow(const TransformGridRow& row)
{
    LUDUS_ASSERT(row.Components.size() == GRID_AXIS_COUNT);
    if (mHeaders.isEmpty() == true)
    {
        for (const VectorComponent& component : row.Components)
        {
            // The column header names the axis in words a screen shows; the strips below carry only its colour.
            QLabel* header = new QLabel(component.Name, this);
            header->setObjectName(QStringLiteral("inspectorTransformHeader:") + component.Name);
            header->setAlignment(Qt::AlignCenter);
            header->setForegroundRole(QPalette::PlaceholderText);
            header->setFont(MakeTypeFont(font(), TypeRole::Caption));
            mHeaders.append(header);
        }
    }
    Row added;
    added.DefaultTexts = row.DefaultTexts.size() == GRID_AXIS_COUNT ? row.DefaultTexts : QStringList();
    const QString titleText =
        row.Unit.isEmpty() == true ? row.Title : QStringLiteral("%1 (%2)").arg(row.Title, row.Unit);
    InspectorLabel* title = new InspectorLabel(titleText, this);
    title->setObjectName(QStringLiteral("inspectorTransformTitle:") + row.Title);
    title->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    added.Name = row.Title;
    added.TitleOrNull = title;
    const qsizetype rowIndex = mRows.size();
    if (added.DefaultTexts.isEmpty() == false)
    {
        title->setToolTip(QStringLiteral("%1\nRight-click to reset to %2.")
                              .arg(titleText, added.DefaultTexts.join(QStringLiteral(", "))));
        title->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(title, &QWidget::customContextMenuRequested, this, [this, rowIndex](const QPoint& position) {
            showTitleMenu(rowIndex, position);
        });
    }
    QLineEdit* previousOrNull = mRows.isEmpty() == true ? nullptr : mRows.last().Fields.last();
    for (qsizetype axis = 0; axis < row.Components.size(); ++axis)
    {
        const VectorComponent& component = row.Components[axis];
        LUDUS_ASSERT(component.FieldOrNull != nullptr);
        // The letter stays beside its field (shown while stacked), so "inspectorScrub:X" next to a field still scrubs
        // that field.
        QWidget* cell = new QWidget(this);
        cell->setObjectName(QStringLiteral("inspectorVectorPair:") + component.Name);
        QHBoxLayout* cellLayout = new QHBoxLayout(cell);
        cellLayout->setContentsMargins(0, 0, 0, 0);
        // The strip sits a little apart from its number, as a letter does.
        cellLayout->setSpacing(GRID_CELL_SPACING);
        ScrubLabel* handle = new ScrubLabel(component.Name, *component.FieldOrNull, component.Settings, cell);
        handle->SetAxisTint(GetThemeQColour(GetAxisColour(axis)));
        handle->SetIsCompact(true);
        handle->setAccessibleName(QStringLiteral("%1 %2").arg(row.Title, component.Name));
        handle->setToolTip(QStringLiteral("%1 %2: drag left or right to change the value. Shift is fine, Control is "
                                          "coarse.")
                               .arg(row.Title, component.Name));
        connect(handle, &ScrubLabel::Scrubbed, this, [this]() {
            if (mOnEdited != nullptr)
            {
                mOnEdited();
            }
        });
        component.FieldOrNull->setParent(cell);
        component.FieldOrNull->setProperty("density", QStringLiteral("compact"));
        SetNumberFieldMinimumWidth(*component.FieldOrNull);
        component.FieldOrNull->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        cellLayout->addWidget(handle);
        cellLayout->addWidget(component.FieldOrNull, 1);
        if (previousOrNull != nullptr)
        {
            // Tab runs across the row, then on to the next row's X.
            QWidget::setTabOrder(previousOrNull, component.FieldOrNull);
        }
        previousOrNull = component.FieldOrNull;
        added.Cells.append(cell);
        added.Handles.append(handle);
        added.Fields.append(component.FieldOrNull);
    }
    mRows.append(added);
    updateGeometry();
    place();
}

QString TransformGrid::GetRowTitle(qsizetype row) const
{
    return row >= 0 && row < mRows.size() ? mRows[row].Name : QString();
}

bool TransformGrid::CanResetRow(qsizetype row) const
{
    return row >= 0 && row < mRows.size() && mRows[row].DefaultTexts.isEmpty() == false;
}

void TransformGrid::ResetRow(qsizetype row)
{
    if (CanResetRow(row) == false)
    {
        return;
    }
    const Row& target = mRows[row];
    bool hasChanged = false;
    for (qsizetype axis = 0; axis < target.Fields.size(); ++axis)
    {
        QLineEdit* field = target.Fields[axis];
        const QString& text = target.DefaultTexts[axis];
        if (field->text() != text)
        {
            field->setText(text);
            Q_EMIT field->textEdited(text);
            hasChanged = true;
        }
    }
    if (hasChanged == true && mOnEdited != nullptr)
    {
        mOnEdited();
    }
}

void TransformGrid::showTitleMenu(qsizetype row, const QPoint& position)
{
    QMenu* menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("inspectorTransformMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    QAction* reset = menu->addAction(QStringLiteral("Reset %1").arg(GetRowTitle(row)));
    reset->setObjectName(QStringLiteral("inspectorTransformReset"));
    connect(reset, &QAction::triggered, this, [this, row]() { ResetRow(row); });
    menu->popup(mRows[row].TitleOrNull->mapToGlobal(position));
}

int32 TransformGrid::getTitleColumnWidth() const
{
    const InspectorLabelColumn* columnOrNull = InspectorLabelColumn::FindOrNull(*this);
    if (columnOrNull != nullptr)
    {
        // In the Properties dock the titles share every form's label column, or move above their rows with them.
        return columnOrNull->IsStacked() == true ? 0 : columnOrNull->GetLabelWidth();
    }
    int32 widest = 0;
    for (const Row& row : mRows)
    {
        widest = std::max(widest, row.TitleOrNull->sizeHint().width());
    }
    return widest;
}

int32 TransformGrid::getFieldMinimumWidth() const
{
    // Each field already keeps itself as wide as its number, and never narrower than a short one such as "-0.000"
    // (SetNumberFieldMinimumWidth).
    int32 widest = 0;
    for (const Row& row : mRows)
    {
        for (const QLineEdit* field : row.Fields)
        {
            widest = std::max({widest, field->minimumWidth(), field->minimumSizeHint().width()});
        }
    }
    return widest;
}

TransformGridArrangement TransformGrid::ComputeArrangement(int32 width) const
{
    const int32 room = width;
    // A compact cell holds the strip, the gap after it and the field.
    const int32 cell = COMPACT_HANDLE_WIDTH + GRID_CELL_SPACING + getFieldMinimumWidth();
    const int32 fields =
        static_cast<int32>(GRID_AXIS_COUNT) * cell + static_cast<int32>(GRID_AXIS_COUNT - 1) * GRID_CELL_SPACING;
    const int32 titleColumn = getTitleColumnWidth();
    if (titleColumn > 0 && titleColumn + design::SPACING_SMALL + fields <= room)
    {
        return TransformGridArrangement::Columns;
    }
    if (fields <= room)
    {
        return TransformGridArrangement::Rows;
    }
    return TransformGridArrangement::Stacked;
}

int32 TransformGrid::arrange(TransformGridArrangement arrangement, int32 width, bool shouldPlace) const
{
    if (mRows.isEmpty() == true)
    {
        return 0;
    }
    const bool isStacked = arrangement == TransformGridArrangement::Stacked;
    const int32 cellHeight = mRows.first().Cells.first()->sizeHint().height();
    const int32 titleHeight = mRows.first().TitleOrNull->sizeHint().height();
    int32 y = 0;
    int32 fieldsLeft = 0;
    if (arrangement == TransformGridArrangement::Columns)
    {
        fieldsLeft = getTitleColumnWidth() + design::SPACING_SMALL;
    }
    const int32 fieldsWidth = std::max(width - fieldsLeft, 0);
    const int32 columnWidth = std::max((fieldsWidth - static_cast<int32>(GRID_AXIS_COUNT - 1) * GRID_CELL_SPACING) /
                                           static_cast<int32>(GRID_AXIS_COUNT),
                                       0);
    const auto getColumnLeft = [fieldsLeft, columnWidth](qsizetype axis) {
        return fieldsLeft + static_cast<int32>(axis) * (columnWidth + GRID_CELL_SPACING);
    };
    if (isStacked == false)
    {
        const int32 headerHeight = mHeaders.first()->sizeHint().height();
        if (shouldPlace == true)
        {
            for (qsizetype axis = 0; axis < mHeaders.size(); ++axis)
            {
                // The letter sits over the number, past the strip.
                mHeaders[axis]->setGeometry(getColumnLeft(axis) + COMPACT_HANDLE_WIDTH + GRID_CELL_SPACING,
                                            y,
                                            columnWidth - COMPACT_HANDLE_WIDTH - GRID_CELL_SPACING,
                                            headerHeight);
            }
        }
        y += headerHeight + GRID_CELL_SPACING;
    }
    for (const Row& row : mRows)
    {
        if (arrangement == TransformGridArrangement::Columns)
        {
            if (shouldPlace == true)
            {
                row.TitleOrNull->setGeometry(0, y, getTitleColumnWidth(), cellHeight);
                for (qsizetype axis = 0; axis < row.Cells.size(); ++axis)
                {
                    row.Cells[axis]->setGeometry(getColumnLeft(axis), y, columnWidth, cellHeight);
                }
            }
            y += cellHeight + GRID_ROW_SPACING;
            continue;
        }
        if (shouldPlace == true)
        {
            row.TitleOrNull->setGeometry(0, y, width, titleHeight);
        }
        y += titleHeight + GRID_CELL_SPACING;
        for (qsizetype axis = 0; axis < row.Cells.size(); ++axis)
        {
            if (shouldPlace == true)
            {
                const QRect cell = isStacked == true ? QRect(0, y, width, cellHeight)
                                                     : QRect(getColumnLeft(axis), y, columnWidth, cellHeight);
                row.Cells[axis]->setGeometry(cell);
            }
            if (isStacked == true)
            {
                y += cellHeight + GRID_CELL_SPACING;
            }
        }
        y += isStacked == true ? GRID_ROW_SPACING - GRID_CELL_SPACING : cellHeight + GRID_ROW_SPACING;
    }
    return y - GRID_ROW_SPACING;
}

void TransformGrid::place()
{
    if (mIsPlacing == true || mRows.isEmpty() == true)
    {
        return;
    }
    mIsPlacing = true;
    const TransformGridArrangement arrangement = ComputeArrangement(width());
    mArrangement = arrangement;
    const bool isStacked = arrangement == TransformGridArrangement::Stacked;
    const QPalette::ColorRole titleRole =
        arrangement == TransformGridArrangement::Columns ? QPalette::WindowText : QPalette::PlaceholderText;
    for (QLabel* header : mHeaders)
    {
        if (header->isHidden() != isStacked)
        {
            header->setVisible(isStacked == false);
        }
    }
    for (const Row& row : mRows)
    {
        if (row.TitleOrNull->foregroundRole() != titleRole)
        {
            row.TitleOrNull->setForegroundRole(titleRole);
        }
        for (ScrubLabel* handle : row.Handles)
        {
            handle->SetIsCompact(isStacked == false);
        }
    }
    static_cast<void>(arrange(arrangement, width(), true));
    // The form can give the grid the height of its size hint, which is the Columns height, even where the grid is
    // narrower and shows titles above their rows or stacks each field. Holding the height the current width needs as
    // the minimum keeps every row, Scale included, inside the grid.
    const int32 neededHeight = arrange(arrangement, width(), false);
    if (minimumHeight() != neededHeight)
    {
        setMinimumHeight(neededHeight);
    }
    if (InspectorLabelColumn::FindOrNull(*this) != nullptr)
    {
        mFollowedLabelWidth = getTitleColumnWidth();
    }
    mIsPlacing = false;
}

void TransformGrid::FollowLabelColumn()
{
    if (getTitleColumnWidth() == mFollowedLabelWidth)
    {
        return;
    }
    updateGeometry();
    place();
}

QSize TransformGrid::sizeHint() const
{
    const int32 cell = COMPACT_HANDLE_WIDTH + GRID_CELL_SPACING + getFieldMinimumWidth();
    const int32 fields =
        static_cast<int32>(GRID_AXIS_COUNT) * cell + static_cast<int32>(GRID_AXIS_COUNT - 1) * GRID_CELL_SPACING;
    const int32 width = getTitleColumnWidth() + design::SPACING_SMALL + fields;
    return QSize(width, arrange(ComputeArrangement(width), width, false));
}

QSize TransformGrid::minimumSizeHint() const
{
    // Stacked, the grid is as narrow as one lettered field.
    const int32 width = LETTER_HANDLE_WIDTH + GRID_CELL_SPACING + getFieldMinimumWidth();
    return QSize(width, arrange(TransformGridArrangement::Stacked, width, false));
}

bool TransformGrid::hasHeightForWidth() const
{
    return true;
}

int TransformGrid::heightForWidth(int width) const
{
    return arrange(ComputeArrangement(width), width, false);
}

bool TransformGrid::event(QEvent* event)
{
    if (event->type() == QEvent::LayoutRequest)
    {
        // A field grew or shrank with its number: the form measures the grid again and the rows are placed anew.
        updateGeometry();
        place();
    }
    return QWidget::event(event);
}

void TransformGrid::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    place();
}

// The sRGB transfer is FoundationMath's exact IEC 61966-2-1 piecewise curve (DecodeSrgb/EncodeSrgb), so the result
// does not depend on the Qt version. QColorTransform::map(QColor) changed between releases: Qt 6.12 returns
// ExtendedRgb colours, which never compare equal to the plain Rgb colours a picker or painter uses, and evaluates the
// transfer approximately (display (255, 0, 128) decoded green as 2^-24 rather than 0).
QColor ConvertLinearToDisplayColour(float64 red, float64 green, float64 blue)
{
    const auto encode = [](float64 linear) {
        return math::EncodeSrgb(static_cast<float32>(math::Clamp(linear, 0.0, 1.0)));
    };
    return QColor::fromRgbF(encode(red), encode(green), encode(blue));
}

void ConvertDisplayToLinearColour(const QColor& display, float64& outRed, float64& outGreen, float64& outBlue)
{
    const QColor rgb = display.toRgb();
    outRed = static_cast<float64>(math::DecodeSrgb(rgb.redF()));
    outGreen = static_cast<float64>(math::DecodeSrgb(rgb.greenF()));
    outBlue = static_cast<float64>(math::DecodeSrgb(rgb.blueF()));
}

ColourSwatch::ColourSwatch(QLineEdit& inoutRed, QLineEdit& inoutGreen, QLineEdit& inoutBlue, QWidget* parentOrNull)
    : QPushButton(parentOrNull), mRed(inoutRed), mGreen(inoutGreen), mBlue(inoutBlue)
{
    setObjectName(QStringLiteral("inspectorColourSwatch"));
    setAccessibleName(QStringLiteral("Colour"));
    setToolTip(QStringLiteral("Choose a colour. The fields hold linear RGB; the swatch shows it as displayed."));
    setFixedSize(SWATCH_WIDTH, SWATCH_HEIGHT);
    setCursor(Qt::PointingHandCursor);
    for (QLineEdit* field : {&mRed, &mGreen, &mBlue})
    {
        connect(field, &QLineEdit::textChanged, this, qOverload<>(&QWidget::update));
    }
    connect(this, &QPushButton::clicked, this, [this]() { OpenPicker(); });
}

QSize ColourSwatch::sizeHint() const
{
    return QSize(SWATCH_WIDTH, SWATCH_HEIGHT);
}

QSize ColourSwatch::minimumSizeHint() const
{
    return sizeHint();
}

QColor ColourSwatch::GetDisplayColour() const
{
    bool isRed = false;
    bool isGreen = false;
    bool isBlue = false;
    const float64 red = mRed.text().toDouble(&isRed);
    const float64 green = mGreen.text().toDouble(&isGreen);
    const float64 blue = mBlue.text().toDouble(&isBlue);
    if (isRed == false || isGreen == false || isBlue == false)
    {
        return {};
    }
    return ConvertLinearToDisplayColour(red, green, blue);
}

void ColourSwatch::SetDisplayColour(const QColor& display)
{
    float64 red = 0;
    float64 green = 0;
    float64 blue = 0;
    ConvertDisplayToLinearColour(display, red, green, blue);
    writeFieldTexts({FormatInspectorNumber(red), FormatInspectorNumber(green), FormatInspectorNumber(blue)});
}

QStringList ColourSwatch::getFieldTexts() const
{
    return {mRed.text(), mGreen.text(), mBlue.text()};
}

void ColourSwatch::writeFieldTexts(const QStringList& texts)
{
    if (texts == getFieldTexts())
    {
        return;
    }
    const QVector<QLineEdit*> fields{&mRed, &mGreen, &mBlue};
    LUDUS_ASSERT(texts.size() == fields.size());
    for (qsizetype index = 0; index < fields.size(); ++index)
    {
        fields.at(index)->setText(texts.at(index));
        Q_EMIT fields.at(index)->textEdited(texts.at(index));
    }
    Q_EMIT Picked();
}

// Arc's theme picker offers a grey grid and recolours the window around it while the author drags, so the colour is
// judged where it will be used. World Properties keeps the full picker and adopts only the preview in place. Thanks to
// Design Spells, "Colorless color picker in Arc", Spell 018, 0.5 to 4.2 s:
// https://designspells.com/spells/colorless-color-picker-in-arc
// The same colour reads differently beside different neighbours, so the picker's own preview cannot settle it. Thanks
// to Rune Madsen, "A Short History of Color Theory", Programming Design Systems, on Josef Albers' colour studies:
// https://programmingdesignsystems.com/color/a-short-history-of-color-theory/index.html
void ColourSwatch::OpenPicker(const QString& title)
{
    mHasPreviewedPick = false;
    mHasAcceptedPick = false;
    Q_EMIT PickStarted();
    const QColor initial = GetDisplayColour();
    const QStringList original = getFieldTexts();
    QColorDialog* picker = new QColorDialog(initial.isValid() == true ? initial : QColor(Qt::white), this);
    picker->setObjectName(QStringLiteral("inspectorColourPicker"));
    if (title.isEmpty() == false)
    {
        picker->setWindowTitle(title);
    }
    picker->setAttribute(Qt::WA_DeleteOnClose);
    // The picker holds fewer digits than the fields, so its opening colour means the original text, not a rounded copy.
    const auto preview = [this, initial, original](const QColor& display) {
        if (initial.isValid() == true && display.rgb() == initial.rgb())
        {
            writeFieldTexts(original);
        }
        else
        {
            SetDisplayColour(display);
        }
    };
    connect(picker, &QColorDialog::currentColorChanged, this, [this, preview](const QColor& display) {
        mHasPreviewedPick = true;
        preview(display);
    });
    // Accepting the native macOS panel reports the colour, then finishes twice: Rejected while the panel hides, then
    // Accepted. Take the colour from colorSelected and act on the first finished signal only.
    connect(picker, &QColorDialog::colorSelected, this, [this, preview](const QColor& display) {
        mHasAcceptedPick = true;
        preview(display);
    });
    connect(picker, &QDialog::finished, this, [this, picker, original]() {
        disconnect(picker, nullptr, this, nullptr);
        if (mHasAcceptedPick == false)
        {
            writeFieldTexts(original);
        }
        if (mHasPreviewedPick == true && getFieldTexts() == original)
        {
            Q_EMIT PickReverted();
        }
    });
    picker->open();
}

void ColourSwatch::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF frame = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    const QColor colour = GetDisplayColour();
    painter.setPen(QPen(GetThemeQColour(design::ThemeColour::BorderControl), 1));
    painter.setBrush(colour.isValid() == true ? colour : GetThemeQColour(design::ThemeColour::SurfaceRaised));
    painter.drawRoundedRect(frame, design::RADIUS_CONTROL, design::RADIUS_CONTROL);
    if (hasFocus() == true)
    {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(GetThemeQColour(design::ThemeColour::AccentPrimary), 2));
        painter.drawRoundedRect(frame.adjusted(1, 1, -1, -1), design::RADIUS_CONTROL, design::RADIUS_CONTROL);
    }
}

ColourChip::ColourChip(const QColor& displayColour, QWidget* parentOrNull)
    : QWidget(parentOrNull), mColour(displayColour)
{
    setObjectName(QStringLiteral("inspectorColourChip"));
    setFixedSize(sizeHint());
}

QSize ColourChip::sizeHint() const
{
    return QSize(CHIP_SIZE, CHIP_SIZE);
}

void ColourChip::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(GetThemeQColour(design::ThemeColour::BorderControl), 1));
    painter.setBrush(mColour);
    painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5),
                            design::RADIUS_CONTROL,
                            design::RADIUS_CONTROL);
}

IdentifierRow::IdentifierRow(const QString& identifier, QWidget* parentOrNull)
    : QWidget(parentOrNull), mIdentifier(identifier), mText(new ElidedLabel(identifier, this)),
      mCopy(new QToolButton(this))
{
    setObjectName(QStringLiteral("inspectorIdentifier"));
    QHBoxLayout* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(design::SPACING_SMALL);
    mText->setObjectName(QStringLiteral("inspectorIdentifierText"));
    mText->setTextFormat(Qt::PlainText);
    // The whole identifier is the text: the label shows as much of it as the row's width holds and elides the middle
    // of the rest, so the start (which kind of thing it names) and the end (what tells two apart) both stay visible.
    mText->SetIsFlexibleWidth(true);
    mText->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    mText->setToolTip(identifier);
    // Read-only: the secondary text colour, as MarkReadOnlyValue draws values, sets it apart from editable fields.
    mText->setForegroundRole(QPalette::PlaceholderText);
    mCopy->setObjectName(QStringLiteral("inspectorIdentifierCopy"));
    // An icon rather than the word "Copy", so the identifier keeps the row's width; the text stays for accessibility
    // and shows beside the icon as "Copied" for a moment after a copy.
    mCopy->setIcon(GetEditorIcon(EditorIcon::Copy));
    mCopy->setIconSize(QSize(design::SPACING_LARGE, design::SPACING_LARGE));
    mCopy->setToolButtonStyle(Qt::ToolButtonIconOnly);
    mCopy->setText(QStringLiteral("Copy"));
    mCopy->setToolTip(QStringLiteral("Copy full ID"));
    mCopy->setAccessibleName(QStringLiteral("Copy identifier"));
    mCopy->setAutoRaise(true);
    layout->addWidget(mText, 1);
    layout->addWidget(mCopy);
    connect(mCopy, &QToolButton::clicked, this, &IdentifierRow::Copy);
}

void IdentifierRow::Copy()
{
    QApplication::clipboard()->setText(mIdentifier);
    mCopy->setText(QStringLiteral("Copied"));
    mCopy->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    QTimer::singleShot(COPIED_FEEDBACK_MILLISECONDS, this, [this]() {
        mCopy->setText(QStringLiteral("Copy"));
        mCopy->setToolButtonStyle(Qt::ToolButtonIconOnly);
    });
}

void MarkReadOnlyValue(QLabel& inoutValue)
{
    // A value, not a field: secondary text with no edge or hover, still selectable with an I-beam so it can be copied.
    inoutValue.setForegroundRole(QPalette::PlaceholderText);
    inoutValue.setTextInteractionFlags(Qt::TextSelectableByMouse);
    inoutValue.setCursor(Qt::IBeamCursor);
    inoutValue.setProperty("isReadOnlyValue", true);
}
} // namespace ludus::editor
