#include "internal/world_light_flicker.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QCheckBox>
#include <QElapsedTimer>
#include <QFormLayout>
#include <QGridLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

namespace ludus::editor
{
using namespace foundation;
using gameplay::world::LightFlicker;
using gameplay::world::LightFlickerIntensityOutcome;
using gameplay::world::LightFlickerVariant;
namespace
{
constexpr QLatin1StringView ENABLED{"enabled"};
constexpr QLatin1StringView MINIMUM{"minimumPercent"};
constexpr QLatin1StringView RATE{"dipsPerMinute"};
constexpr QLatin1StringView FADE_DOWN{"fadeDownMilliseconds"};
constexpr QLatin1StringView HOLD{"holdMilliseconds"};
constexpr QLatin1StringView RECOVERY{"recoveryMilliseconds"};
constexpr QLatin1StringView IRREGULARITY{"irregularityPercent"};
constexpr QLatin1StringView SEED{"seed"};

constexpr QLatin1StringView WEIGHT{"weight"};
constexpr QLatin1StringView INTENSITY_PERCENT{"intensityPercent"};
constexpr QLatin1StringView CHANCE_PERCENT{"chancePercent"};
constexpr uint32 DEFAULT_CUTOUT_CHANCE_PERCENT = 5;
constexpr uint32 HALF_INTENSITY_PERCENT = 50;
constexpr uint32 THREE_QUARTERS_INTENSITY_PERCENT = 75;
constexpr uint32 SECONDS_PER_MINUTE = 60;
constexpr uint32 MILLISECONDS_PER_SECOND = 1000;
constexpr uint32 SUBTLE_WEIGHT = 70;
constexpr uint32 DEEP_WEIGHT = 25;
constexpr uint32 CUTOUT_WEIGHT = 5;
constexpr uint32 SUBTLE_MINIMUM_PERCENT = 75;
constexpr uint32 DEEP_MINIMUM_PERCENT = 30;

uint64 GetTotalWeight(const LightFlicker& settings)
{
    uint64 total = 0;
    for (const LightFlickerVariant& variant : settings.Variants)
    {
        total += variant.Weight;
    }
    return total;
}

uint64 GetTotalIntensityChance(const LightFlicker& settings)
{
    uint64 total = 0;
    for (const LightFlickerIntensityOutcome& outcome : settings.IntensityOutcomes)
    {
        total += outcome.ChancePercent;
    }
    return total;
}

// The size and luminance of the lit area on screen are unknown here, so the light's own brightness stands in for them.
// More than three flashes in any second can trigger seizures. A flash is a pair of opposing changes of at least a tenth
// of full luminance. Thanks to the W3C, "Web Content Accessibility Guidelines (WCAG) 2.2", success criterion 2.3.1:
// https://www.w3.org/TR/WCAG22/#three-flashes-or-below-threshold
constexpr uint32 MAX_SAFE_FLASHES_PER_SECOND = 3;

/// Most flashes in any one-second span of the pattern's first minute. Only random intensity can pass the safe rate: dip
/// modes start at most one dip in each one-second window.
uint32 CountMostFlashesPerSecond(const LightFlicker& settings, uint64 lightId)
{
    constexpr int32 FLASH_CHANGE_PERCENT = 10;
    constexpr uint32 CHANGES_PER_FLASH = 2;
    constexpr uint32 SAMPLE_RATE = LightFlicker::INTENSITY_SAMPLES_PER_SECOND;
    constexpr uint32 SAMPLE_COUNT = SAMPLE_RATE * SECONDS_PER_MINUTE;
    if (settings.HasIntensityDistribution == false)
    {
        return 0;
    }
    const auto sample = [&settings, lightId](uint32 index) {
        const float32 intensity = gameplay::world::EvaluateLightFlicker(settings, lightId, (index + 0.5) / SAMPLE_RATE);
        return static_cast<int32>(intensity * LightFlicker::MAX_PERCENT + 0.5F);
    };
    core::StaticArray<bool, SAMPLE_COUNT> isOpposingChange{};
    int32 lowest = sample(0);
    int32 highest = lowest;
    bool canRise = true;
    bool canFall = true;
    uint32 changes = 0;
    uint32 mostChanges = 0;
    for (uint32 index = 1; index < SAMPLE_COUNT; ++index)
    {
        const int32 percent = sample(index);
        lowest = math::Min(lowest, percent);
        highest = math::Max(highest, percent);
        const bool hasRisen = canRise == true && percent - lowest >= FLASH_CHANGE_PERCENT;
        const bool hasFallen = canFall == true && highest - percent >= FLASH_CHANGE_PERCENT;
        if (hasRisen == true || hasFallen == true)
        {
            // The next change counts only in the opposite direction, measured from this side's extreme.
            canRise = hasFallen;
            canFall = hasRisen;
            lowest = percent;
            highest = percent;
            isOpposingChange[index] = true;
            ++changes;
        }
        if (index >= SAMPLE_RATE && isOpposingChange[index - SAMPLE_RATE] == true)
        {
            --changes;
        }
        mostChanges = math::Max(mostChanges, changes);
    }
    return mostChanges / CHANGES_PER_FLASH;
}

QString GetFlickerError(const LightFlicker& settings)
{
    if (gameplay::world::IsLightFlickerValid(settings) == true)
    {
        return {};
    }
    if (settings.Seed > LightFlicker::MAX_SEED)
    {
        return QStringLiteral("Set the seed from 0 to %1.").arg(LightFlicker::MAX_SEED);
    }
    if (settings.HasIntensityDistribution == true)
    {
        if (settings.HasWeightedDips == true)
        {
            return QStringLiteral("Choose one flicker mode for this light.");
        }
        const uint64 totalChance = GetTotalIntensityChance(settings);
        if (totalChance > LightFlicker::MAX_PERCENT)
        {
            return QStringLiteral("Chances add to %1%. Lower the total to 100% or less.").arg(totalChance);
        }
        return QStringLiteral("Use brightness and chances from 0% to 100%.");
    }
    if (settings.HasWeightedDips == true && GetTotalWeight(settings) == 0)
    {
        return QStringLiteral("Set a positive weight for at least one dip.");
    }
    return QStringLiteral("Use the shown ranges, shorten the selectable dips or lower the rate so each dip "
                          "has time to recover.");
}

bool ReadFlickerInteger(const QJsonObject& object, QLatin1StringView key, uint32& outNumber)
{
    const QJsonValue field = object.value(key);
    constexpr int64 MAXIMUM_UINT32 = ~uint32{0};
    const int64 number = field.toInteger(-1);
    if (number < 0 || number > MAXIMUM_UINT32)
    {
        return false;
    }
    outNumber = static_cast<uint32>(number);
    return true;
}

bool ReadFlickerVariants(const QJsonValue& value, LightFlicker& inoutSettings)
{
    const QJsonArray variants = value.toArray();
    if (variants.size() != static_cast<qsizetype>(inoutSettings.Variants.GetSize()))
    {
        return false;
    }
    constexpr qsizetype VARIANT_FIELD_COUNT = 5;
    for (usize index = 0; index < inoutSettings.Variants.GetSize(); ++index)
    {
        const QJsonObject object = variants.at(static_cast<qsizetype>(index)).toObject();
        LightFlickerVariant& variant = inoutSettings.Variants[index];
        if (object.size() != VARIANT_FIELD_COUNT || ReadFlickerInteger(object, WEIGHT, variant.Weight) == false ||
            ReadFlickerInteger(object, MINIMUM, variant.MinimumPercent) == false ||
            ReadFlickerInteger(object, FADE_DOWN, variant.FadeDownMilliseconds) == false ||
            ReadFlickerInteger(object, HOLD, variant.HoldMilliseconds) == false ||
            ReadFlickerInteger(object, RECOVERY, variant.RecoveryMilliseconds) == false)
        {
            return false;
        }
    }
    inoutSettings.HasWeightedDips = true;
    return true;
}

bool ReadFlickerIntensityDistribution(const QJsonValue& value, LightFlicker& inoutSettings)
{
    const QJsonArray outcomes = value.toArray();
    if (outcomes.size() != static_cast<qsizetype>(inoutSettings.IntensityOutcomes.GetSize()))
    {
        return false;
    }
    for (usize index = 0; index < inoutSettings.IntensityOutcomes.GetSize(); ++index)
    {
        const QJsonObject object = outcomes.at(static_cast<qsizetype>(index)).toObject();
        LightFlickerIntensityOutcome& outcome = inoutSettings.IntensityOutcomes[index];
        if (object.size() != 2 || ReadFlickerInteger(object, INTENSITY_PERCENT, outcome.IntensityPercent) == false ||
            ReadFlickerInteger(object, CHANCE_PERCENT, outcome.ChancePercent) == false)
        {
            return false;
        }
    }
    inoutSettings.HasIntensityDistribution = true;
    return true;
}

QJsonObject EncodeFlicker(const LightFlicker& settings)
{
    if (settings.HasIntensityDistribution == true)
    {
        QJsonArray outcomes;
        for (const LightFlickerIntensityOutcome& outcome : settings.IntensityOutcomes)
        {
            outcomes.append(QJsonObject{{INTENSITY_PERCENT, static_cast<int32>(outcome.IntensityPercent)},
                                        {CHANCE_PERCENT, static_cast<int32>(outcome.ChancePercent)}});
        }
        return {{ENABLED, settings.IsEnabled},
                {SEED, static_cast<int32>(settings.Seed)},
                {WORLD_LIGHT_FLICKER_INTENSITY_DISTRIBUTION, outcomes}};
    }
    QJsonObject object{{ENABLED, settings.IsEnabled},
                       {MINIMUM, static_cast<int32>(settings.MinimumPercent)},
                       {RATE, static_cast<int32>(settings.DipsPerMinute)},
                       {FADE_DOWN, static_cast<int32>(settings.FadeDownMilliseconds)},
                       {HOLD, static_cast<int32>(settings.HoldMilliseconds)},
                       {RECOVERY, static_cast<int32>(settings.RecoveryMilliseconds)},
                       {IRREGULARITY, static_cast<int32>(settings.IrregularityPercent)},
                       {SEED, static_cast<int32>(settings.Seed)}};
    if (settings.HasWeightedDips == true)
    {
        QJsonArray variants;
        for (const LightFlickerVariant& variant : settings.Variants)
        {
            variants.append(QJsonObject{{WEIGHT, static_cast<int32>(variant.Weight)},
                                        {MINIMUM, static_cast<int32>(variant.MinimumPercent)},
                                        {FADE_DOWN, static_cast<int32>(variant.FadeDownMilliseconds)},
                                        {HOLD, static_cast<int32>(variant.HoldMilliseconds)},
                                        {RECOVERY, static_cast<int32>(variant.RecoveryMilliseconds)}});
        }
        object.insert(WORLD_LIGHT_FLICKER_VARIANTS, variants);
    }
    return object;
}

QSpinBox* MakeFlickerNumber(const QString& name, uint32 minimum, uint32 maximum, uint32 value)
{
    QSpinBox* field = new QSpinBox;
    field->setObjectName(QStringLiteral("worldLightFlicker/") + name);
    field->setRange(static_cast<int32>(minimum), static_cast<int32>(maximum));
    field->setValue(static_cast<int32>(value));
    return field;
}

QSpinBox* AddFlickerNumber(QFormLayout& inoutRows,
                           const QString& label,
                           QLatin1StringView key,
                           uint32 minimum,
                           uint32 maximum,
                           uint32 value,
                           const QString& variantPrefix = {})
{
    QSpinBox* field = MakeFlickerNumber(variantPrefix + QString(key), minimum, maximum, value);
    inoutRows.addRow(label, field);
    return field;
}
} // namespace

bool ReadWorldLightFlicker(const QJsonValue& value, LightFlicker& outSettings, QString& outError)
{
    LightFlicker settings;
    if (value.isUndefined() == true)
    {
        outSettings = settings;
        return true;
    }
    const QJsonObject object = value.toObject();
    if (object.value(ENABLED).isBool() == false || ReadFlickerInteger(object, SEED, settings.Seed) == false)
    {
        outError = QStringLiteral("Flicker needs an enabled flag and a whole-number seed.");
        return false;
    }
    settings.IsEnabled = object.value(ENABLED).toBool();
    const QJsonValue distribution = object.value(WORLD_LIGHT_FLICKER_INTENSITY_DISTRIBUTION);
    if (distribution.isUndefined() == false)
    {
        constexpr qsizetype DISTRIBUTION_FIELD_COUNT = 3;
        if (object.size() != DISTRIBUTION_FIELD_COUNT ||
            ReadFlickerIntensityDistribution(distribution, settings) == false)
        {
            outError = QStringLiteral("Use enabled, seed and %1 brightness levels with whole-number percentages.")
                           .arg(LightFlicker::INTENSITY_OUTCOME_COUNT);
            return false;
        }
    }
    else
    {
        const QJsonValue variants = object.value(WORLD_LIGHT_FLICKER_VARIANTS);
        const qsizetype fieldCount = EncodeFlicker(settings).size() + (variants.isUndefined() == false ? 1 : 0);
        if (object.size() != fieldCount || ReadFlickerInteger(object, MINIMUM, settings.MinimumPercent) == false ||
            ReadFlickerInteger(object, RATE, settings.DipsPerMinute) == false ||
            ReadFlickerInteger(object, FADE_DOWN, settings.FadeDownMilliseconds) == false ||
            ReadFlickerInteger(object, HOLD, settings.HoldMilliseconds) == false ||
            ReadFlickerInteger(object, RECOVERY, settings.RecoveryMilliseconds) == false ||
            ReadFlickerInteger(object, IRREGULARITY, settings.IrregularityPercent) == false)
        {
            outError = QStringLiteral("Provide whole-number dip intensity, timings and irregularity.");
            return false;
        }
        if (variants.isUndefined() == false && ReadFlickerVariants(variants, settings) == false)
        {
            outError = QStringLiteral("Provide %1 dip variants with whole-number weight, intensity and timings.")
                           .arg(LightFlicker::VARIANT_COUNT);
            return false;
        }
    }
    const QString error = GetFlickerError(settings);
    if (error.isEmpty() == false)
    {
        outError = error;
        return false;
    }
    outSettings = settings;
    return true;
}

class LightFlickerCurve final : public QWidget
{
public:
    LightFlickerCurve(uint64 lightId, QWidget* parentOrNull) : QWidget(parentOrNull), mLightId(lightId)
    {
        constexpr int32 PREVIEW_HEIGHT = 100;
        constexpr int32 PREVIEW_FRAME_MILLISECONDS = 16;
        setMinimumHeight(PREVIEW_HEIGHT);
        setAccessibleName(QStringLiteral("Relative light intensity over time"));
        mTimer.setInterval(PREVIEW_FRAME_MILLISECONDS);
        connect(&mTimer, &QTimer::timeout, this, [this]() { update(); });
    }

    void SetSettings(const LightFlicker& settings)
    {
        mSettings = settings;
        update();
    }

    void SetPlaying(bool isPlaying)
    {
        if (isPlaying == true)
        {
            mTime.start();
            mTimer.start();
        }
        else
        {
            mTimer.stop();
        }
        update();
    }

private:
    void paintEvent(QPaintEvent*) override
    {
        constexpr float64 MINIMUM_PREVIEW_SECONDS = 24;
        constexpr uint32 PREVIEW_MINIMUM_WINDOWS = 3;
        constexpr float64 INTENSITY_PREVIEW_SECONDS = 6;
        constexpr float64 LABEL_WIDTH = 42;
        constexpr float64 LABEL_HEIGHT = 20;
        constexpr float64 TOP_MARGIN = 10;
        constexpr float64 RIGHT_MARGIN = 16;
        constexpr float64 MARKER_RADIUS = 3;
        const float64 windowSeconds = static_cast<float64>(SECONDS_PER_MINUTE) / mSettings.DipsPerMinute;
        const float64 seconds = mSettings.HasIntensityDistribution == true
                                    ? INTENSITY_PREVIEW_SECONDS
                                    : math::Max(MINIMUM_PREVIEW_SECONDS, PREVIEW_MINIMUM_WINDOWS * windowSeconds);
        const QRectF plot(LABEL_WIDTH,
                          TOP_MARGIN,
                          width() - LABEL_WIDTH - RIGHT_MARGIN,
                          height() - LABEL_HEIGHT - TOP_MARGIN);
        if (plot.isEmpty() == true)
        {
            return;
        }
        const auto point = [&plot, seconds](float64 time, float64 multiplier) {
            return QPointF(plot.left() + time / seconds * plot.width(), plot.bottom() - multiplier * plot.height());
        };
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(palette().color(QPalette::Mid));
        painter.drawLine(plot.topLeft(), plot.topRight());
        painter.drawLine(plot.bottomLeft(), plot.bottomRight());
        painter.setPen(palette().color(QPalette::WindowText));
        painter.drawText(QRectF(0, 0, LABEL_WIDTH, LABEL_HEIGHT), Qt::AlignVCenter, QStringLiteral("100%"));
        painter.drawText(QRectF(0, plot.bottom() - TOP_MARGIN, LABEL_WIDTH, LABEL_HEIGHT),
                         Qt::AlignVCenter,
                         QStringLiteral("0%"));
        painter.drawText(QRectF(plot.left(), plot.bottom(), plot.width(), LABEL_HEIGHT),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         QStringLiteral("0 s"));
        painter.drawText(QRectF(plot.left(), plot.bottom(), plot.width(), LABEL_HEIGHT),
                         Qt::AlignRight | Qt::AlignVCenter,
                         QStringLiteral("%1 s").arg(seconds));

        QPainterPath trace(point(0, 1));
        if (mSettings.HasIntensityDistribution == true)
        {
            constexpr uint32 SAMPLE_RATE = LightFlicker::INTENSITY_SAMPLES_PER_SECOND;
            const uint32 sampleCount = static_cast<uint32>(seconds * SAMPLE_RATE);
            for (uint32 index = 0; index < sampleCount; ++index)
            {
                const float64 intensity = static_cast<float64>(
                    gameplay::world::EvaluateLightFlicker(mSettings, mLightId, (index + 0.5) / SAMPLE_RATE));
                trace.lineTo(point(static_cast<float64>(index) / SAMPLE_RATE, intensity));
                trace.lineTo(point(static_cast<float64>(index + 1) / SAMPLE_RATE, intensity));
            }
        }
        else
        {
            const uint32 windowCount = static_cast<uint32>(math::Ceil(seconds / windowSeconds));
            for (uint32 index = 0; index < windowCount; ++index)
            {
                gameplay::world::LightFlickerDip dip;
                if (gameplay::world::TryGetLightFlickerDip(mSettings, mLightId, index, dip) == false)
                {
                    continue;
                }
                const float64 minimum = static_cast<float64>(dip.MinimumPercent) / LightFlicker::MAX_PERCENT;
                trace.lineTo(point(dip.StartSeconds, 1));
                trace.lineTo(point(dip.HoldStartSeconds, minimum));
                trace.lineTo(point(dip.RecoveryStartSeconds, minimum));
                trace.lineTo(point(dip.EndSeconds, 1));
            }
            if (trace.currentPosition().x() < plot.right())
            {
                trace.lineTo(point(seconds, 1));
            }
        }
        painter.setClipRect(plot.adjusted(0, -MARKER_RADIUS, 0, MARKER_RADIUS));
        painter.setPen(palette().color(QPalette::Highlight));
        painter.drawPath(trace);
        if (mTimer.isActive() == true)
        {
            const float64 elapsed = static_cast<float64>(mTime.elapsed()) / MILLISECONDS_PER_SECOND;
            const float64 playhead = elapsed - math::Floor(elapsed / seconds) * seconds;
            const float32 intensity = gameplay::world::EvaluateLightFlicker(mSettings, mLightId, playhead);
            const QPointF marker = point(playhead, static_cast<float64>(intensity));
            painter.drawLine(point(playhead, 0), point(playhead, 1));
            painter.setBrush(palette().color(QPalette::Highlight));
            painter.drawEllipse(marker, MARKER_RADIUS, MARKER_RADIUS);
        }
    }

    uint64 mLightId;
    LightFlicker mSettings;
    QElapsedTimer mTime;
    QTimer mTimer;
};

WorldLightFlickerEditor::WorldLightFlickerEditor(const QJsonValue& value,
                                                 uint64 lightId,
                                                 QCheckBox& inoutBake,
                                                 QWidget* parentOrNull)
    : QGroupBox(QStringLiteral("Flicker"), parentOrNull), mLightId(lightId), mHasOriginal(value.isUndefined() == false)
{
    LightFlicker settings;
    QString error;
    static_cast<void>(ReadWorldLightFlicker(value, settings, error));
    QVBoxLayout* layout = new QVBoxLayout(this);
    mEnabled = new QCheckBox(QStringLiteral("Enable flicker"), this);
    mEnabled->setObjectName(QStringLiteral("worldLightFlicker/enabled"));
    mEnabled->setChecked(settings.IsEnabled);
    layout->addWidget(mEnabled);
    mControls = new QWidget(this);
    QFormLayout* rows = new QFormLayout(mControls);
    rows->setContentsMargins(0, 0, 0, 0);
    mRandomIntensity = new QCheckBox(QStringLiteral("Random intensity"), mControls);
    mRandomIntensity->setObjectName(QStringLiteral("worldLightFlicker/randomIntensity"));
    mRandomIntensity->setChecked(settings.HasIntensityDistribution);
    rows->addRow(mRandomIntensity);
    mEnvelopeControls = new QWidget(mControls);
    mEnvelopeControls->setObjectName(QStringLiteral("worldLightFlicker/envelopes"));
    QFormLayout* envelopeRows = new QFormLayout(mEnvelopeControls);
    envelopeRows->setContentsMargins(0, 0, 0, 0);
    rows->addRow(mEnvelopeControls);
    mWeighted = new QCheckBox(QStringLiteral("Weighted dips"), mEnvelopeControls);
    mWeighted->setObjectName(QStringLiteral("worldLightFlicker/weighted"));
    mWeighted->setChecked(settings.HasWeightedDips);
    envelopeRows->addRow(mWeighted);
    mSingleDipControls = new QWidget(mEnvelopeControls);
    QFormLayout* singleDipRows = new QFormLayout(mSingleDipControls);
    singleDipRows->setContentsMargins(0, 0, 0, 0);
    mMinimum = AddFlickerNumber(*singleDipRows,
                                QStringLiteral("Minimum intensity (%)"),
                                MINIMUM,
                                0,
                                LightFlicker::MAX_PERCENT,
                                settings.MinimumPercent);
    mRate = AddFlickerNumber(*envelopeRows,
                             QStringLiteral("Dips per minute"),
                             RATE,
                             1,
                             LightFlicker::MAX_DIPS_PER_MINUTE,
                             settings.DipsPerMinute);
    mFadeDown = AddFlickerNumber(*singleDipRows,
                                 QStringLiteral("Fade down (ms)"),
                                 FADE_DOWN,
                                 0,
                                 LightFlicker::MAX_SEGMENT_MILLISECONDS,
                                 settings.FadeDownMilliseconds);
    mHold = AddFlickerNumber(*singleDipRows,
                             QStringLiteral("Hold (ms)"),
                             HOLD,
                             0,
                             LightFlicker::MAX_SEGMENT_MILLISECONDS,
                             settings.HoldMilliseconds);
    mRecovery = AddFlickerNumber(*singleDipRows,
                                 QStringLiteral("Recovery (ms)"),
                                 RECOVERY,
                                 0,
                                 LightFlicker::MAX_SEGMENT_MILLISECONDS,
                                 settings.RecoveryMilliseconds);
    mIrregularity = AddFlickerNumber(*envelopeRows,
                                     QStringLiteral("Irregularity (%)"),
                                     IRREGULARITY,
                                     0,
                                     LightFlicker::MAX_PERCENT,
                                     settings.IrregularityPercent);
    mSeed = AddFlickerNumber(*rows, QStringLiteral("Seed"), SEED, 0, LightFlicker::MAX_SEED, settings.Seed);
    QPushButton* preset = new QPushButton(QStringLiteral("Apply Faulty Fixture Preset"), mSingleDipControls);
    singleDipRows->addRow(preset);
    envelopeRows->addRow(mSingleDipControls);
    mVariantTabs = new QTabWidget(mEnvelopeControls);
    mVariantTabs->setAccessibleName(QStringLiteral("Weighted dip variants"));
    mVariantTabs->setObjectName(QStringLiteral("worldLightFlicker/variants"));
    if (settings.HasWeightedDips == false)
    {
        constexpr LightFlicker DEFAULTS;
        settings.Variants[0] = {SUBTLE_WEIGHT,
                                SUBTLE_MINIMUM_PERCENT,
                                DEFAULTS.FadeDownMilliseconds,
                                DEFAULTS.HoldMilliseconds,
                                DEFAULTS.RecoveryMilliseconds};
        settings.Variants[1] = {DEEP_WEIGHT,
                                DEEP_MINIMUM_PERCENT,
                                DEFAULTS.FadeDownMilliseconds,
                                DEFAULTS.HoldMilliseconds,
                                DEFAULTS.RecoveryMilliseconds};
        settings.Variants[2] = {CUTOUT_WEIGHT,
                                0,
                                DEFAULTS.FadeDownMilliseconds,
                                DEFAULTS.HoldMilliseconds,
                                DEFAULTS.RecoveryMilliseconds};
    }
    const auto refreshDraft = [this]() {
        refreshControls();
        Q_EMIT DraftChanged();
    };
    for (usize index = 0; index < mVariants.GetSize(); ++index)
    {
        const LightFlickerVariant& variant = settings.Variants[index];
        QWidget* page = new QWidget(mVariantTabs);
        QFormLayout* variantRows = new QFormLayout(page);
        const QString prefix = QStringLiteral("variant/%1/").arg(index + 1);
        VariantFields& fields = mVariants[index];
        fields.Weight = AddFlickerNumber(*variantRows,
                                         QStringLiteral("Relative weight"),
                                         WEIGHT,
                                         0,
                                         LightFlicker::MAX_VARIANT_WEIGHT,
                                         variant.Weight,
                                         prefix);
        fields.Weight->setToolTip(QStringLiteral("A weight of zero excludes this dip."));
        fields.Minimum = AddFlickerNumber(*variantRows,
                                          QStringLiteral("Minimum intensity (%)"),
                                          MINIMUM,
                                          0,
                                          LightFlicker::MAX_PERCENT,
                                          variant.MinimumPercent,
                                          prefix);
        fields.FadeDown = AddFlickerNumber(*variantRows,
                                           QStringLiteral("Fade down (ms)"),
                                           FADE_DOWN,
                                           0,
                                           LightFlicker::MAX_SEGMENT_MILLISECONDS,
                                           variant.FadeDownMilliseconds,
                                           prefix);
        fields.Hold = AddFlickerNumber(*variantRows,
                                       QStringLiteral("Hold (ms)"),
                                       HOLD,
                                       0,
                                       LightFlicker::MAX_SEGMENT_MILLISECONDS,
                                       variant.HoldMilliseconds,
                                       prefix);
        fields.Recovery = AddFlickerNumber(*variantRows,
                                           QStringLiteral("Recovery (ms)"),
                                           RECOVERY,
                                           0,
                                           LightFlicker::MAX_SEGMENT_MILLISECONDS,
                                           variant.RecoveryMilliseconds,
                                           prefix);
        mVariantTabs->addTab(page, QStringLiteral("Dip %1").arg(index + 1));
        for (QSpinBox* field : {fields.Weight, fields.Minimum, fields.FadeDown, fields.Hold, fields.Recovery})
        {
            connect(field, &QSpinBox::valueChanged, this, refreshDraft);
        }
    }
    envelopeRows->addRow(mVariantTabs);
    mIntensityControls = new QWidget(mControls);
    mIntensityControls->setObjectName(QStringLiteral("worldLightFlicker/intensityDistribution"));
    QGridLayout* distribution = new QGridLayout(mIntensityControls);
    distribution->setContentsMargins(0, 0, 0, 0);
    distribution->addWidget(new QLabel(QStringLiteral("Brightness (%)"), mIntensityControls), 0, 0);
    distribution->addWidget(new QLabel(QStringLiteral("Chance (%)"), mIntensityControls), 0, 1);
    if (settings.HasIntensityDistribution == false)
    {
        settings.IntensityOutcomes[0] = { .IntensityPercent = 0, .ChancePercent = DEFAULT_CUTOUT_CHANCE_PERCENT };
        settings.IntensityOutcomes[1].IntensityPercent = HALF_INTENSITY_PERCENT;
        settings.IntensityOutcomes[2].IntensityPercent = THREE_QUARTERS_INTENSITY_PERCENT;
    }
    for (usize index = 0; index < mIntensityRows.GetSize(); ++index)
    {
        const LightFlickerIntensityOutcome& outcome = settings.IntensityOutcomes[index];
        IntensityFields& fields = mIntensityRows[index];
        const QString prefix = QStringLiteral("intensity/%1/").arg(index + 1);
        fields.Intensity = MakeFlickerNumber(prefix + QString(INTENSITY_PERCENT),
                                             0,
                                             LightFlicker::MAX_PERCENT,
                                             outcome.IntensityPercent);
        fields.Chance =
            MakeFlickerNumber(prefix + QString(CHANCE_PERCENT), 0, LightFlicker::MAX_PERCENT, outcome.ChancePercent);
        fields.Intensity->setAccessibleName(QStringLiteral("Brightness %1 (%)").arg(index + 1));
        fields.Chance->setAccessibleName(QStringLiteral("Chance of brightness %1 (%)").arg(index + 1));
        const int32 row = static_cast<int32>(index) + 1;
        distribution->addWidget(fields.Intensity, row, 0);
        distribution->addWidget(fields.Chance, row, 1);
        connect(fields.Intensity, &QSpinBox::valueChanged, this, refreshDraft);
        connect(fields.Chance, &QSpinBox::valueChanged, this, refreshDraft);
    }
    mRemainingChance = new QLabel(mIntensityControls);
    mRemainingChance->setObjectName(QStringLiteral("worldLightFlicker/remainingChance"));
    mRemainingChance->setWordWrap(true);
    distribution->addWidget(mRemainingChance, distribution->rowCount(), 0, 1, 2);
    QLabel* sampleInterval = new QLabel(QStringLiteral("A brightness is drawn every %1 ms.")
                                            .arg(MILLISECONDS_PER_SECOND / LightFlicker::INTENSITY_SAMPLES_PER_SECOND),
                                        mIntensityControls);
    sampleInterval->setWordWrap(true);
    distribution->addWidget(sampleInterval, distribution->rowCount(), 0, 1, 2);
    mFlashCaution = new QLabel(mIntensityControls);
    mFlashCaution->setObjectName(QStringLiteral("worldLightFlicker/flashCaution"));
    mFlashCaution->setWordWrap(true);
    distribution->addWidget(mFlashCaution, distribution->rowCount(), 0, 1, 2);
    rows->addRow(mIntensityControls);
    mCurve = new LightFlickerCurve(lightId, mControls);
    rows->addRow(mCurve);
    QCheckBox* preview = new QCheckBox(QStringLiteral("Play preview"), mControls);
    preview->setObjectName(QStringLiteral("worldLightFlicker/preview"));
    rows->addRow(preview);
    mError = new QLabel(mControls);
    mError->setObjectName(QStringLiteral("worldLightFlicker/error"));
    mError->setWordWrap(true);
    rows->addRow(mError);
    layout->addWidget(mControls);
    connect(preview, &QCheckBox::toggled, mCurve, &LightFlickerCurve::SetPlaying);
    connect(mWeighted, &QCheckBox::toggled, this, refreshDraft);
    connect(mRandomIntensity, &QCheckBox::toggled, this, refreshDraft);
    connect(mEnabled, &QCheckBox::toggled, this, [this, &inoutBake, preview](bool isEnabled) {
        if (isEnabled == true && inoutBake.isChecked() == true)
        {
            QMessageBox confirmation(QMessageBox::Question,
                                     QStringLiteral("Convert to realtime lighting"),
                                     QStringLiteral("Clear Bake always-on lighting and enable Flicker for this light? "
                                                    "The light will contribute realtime lighting."),
                                     QMessageBox::Cancel,
                                     this);
            QPushButton* convert =
                confirmation.addButton(QStringLiteral("Convert and enable"), QMessageBox::AcceptRole);
            confirmation.setDefaultButton(QMessageBox::Cancel);
            confirmation.exec();
            if (confirmation.clickedButton() != convert)
            {
                const QSignalBlocker blocker(mEnabled);
                mEnabled->setChecked(false);
                return;
            }
            inoutBake.setChecked(false);
        }
        if (isEnabled == false)
        {
            preview->setChecked(false);
        }
        refreshControls();
        Q_EMIT DraftChanged();
    });
    connect(preset, &QPushButton::clicked, this, [this]() {
        const LightFlicker defaults;
        mMinimum->setValue(static_cast<int32>(defaults.MinimumPercent));
        mRate->setValue(static_cast<int32>(defaults.DipsPerMinute));
        mFadeDown->setValue(static_cast<int32>(defaults.FadeDownMilliseconds));
        mHold->setValue(static_cast<int32>(defaults.HoldMilliseconds));
        mRecovery->setValue(static_cast<int32>(defaults.RecoveryMilliseconds));
        mIrregularity->setValue(static_cast<int32>(defaults.IrregularityPercent));
        mSeed->setValue(static_cast<int32>(defaults.Seed));
    });
    for (QSpinBox* field : {mMinimum, mRate, mFadeDown, mHold, mRecovery, mIrregularity, mSeed})
    {
        connect(field, &QSpinBox::valueChanged, this, refreshDraft);
    }
    refreshControls();
}

LightFlicker WorldLightFlickerEditor::readControls() const
{
    LightFlicker settings
    {
        .IsEnabled = mEnabled->isChecked(),
        .MinimumPercent = static_cast<uint32>(mMinimum->value()),
        .DipsPerMinute = static_cast<uint32>(mRate->value()),
        .FadeDownMilliseconds = static_cast<uint32>(mFadeDown->value()),
        .HoldMilliseconds = static_cast<uint32>(mHold->value()),
        .RecoveryMilliseconds = static_cast<uint32>(mRecovery->value()),
        .IrregularityPercent = static_cast<uint32>(mIrregularity->value()),
        .Seed = static_cast<uint32>(mSeed->value()),
        .HasWeightedDips = mRandomIntensity->isChecked() == false && mWeighted->isChecked() == true,
        .HasIntensityDistribution = mRandomIntensity->isChecked(),
    };
    for (usize index = 0; index < mVariants.GetSize(); ++index)
    {
        const VariantFields& fields = mVariants[index];
        settings.Variants[index] =
        {
            .Weight = static_cast<uint32>(fields.Weight->value()),
            .MinimumPercent = static_cast<uint32>(fields.Minimum->value()),
            .FadeDownMilliseconds = static_cast<uint32>(fields.FadeDown->value()),
            .HoldMilliseconds = static_cast<uint32>(fields.Hold->value()),
            .RecoveryMilliseconds = static_cast<uint32>(fields.Recovery->value()),
        };
    }
    for (usize index = 0; index < mIntensityRows.GetSize(); ++index)
    {
        const IntensityFields& fields = mIntensityRows[index];
        settings.IntensityOutcomes[index] =
        {
            .IntensityPercent = static_cast<uint32>(fields.Intensity->value()),
            .ChancePercent = static_cast<uint32>(fields.Chance->value()),
        };
    }
    return settings;
}

void WorldLightFlickerEditor::refreshControls()
{
    const LightFlicker settings = readControls();
    const QString error = GetFlickerError(settings);
    mControls->setVisible(settings.IsEnabled == true || error.isEmpty() == false);
    mEnvelopeControls->setVisible(settings.HasIntensityDistribution == false);
    mIntensityControls->setVisible(settings.HasIntensityDistribution);
    mSingleDipControls->setVisible(settings.HasWeightedDips == false);
    mVariantTabs->setVisible(settings.HasWeightedDips);
    const uint64 totalChance = GetTotalIntensityChance(settings);
    mRemainingChance->setText(
        totalChance <= LightFlicker::MAX_PERCENT
            ? QStringLiteral("%1% remaining at full brightness").arg(LightFlicker::MAX_PERCENT - totalChance)
            : QString{});
    const uint32 flashes = error.isEmpty() == true ? CountMostFlashesPerSecond(settings, mLightId) : 0;
    mFlashCaution->setVisible(flashes > MAX_SAFE_FLASHES_PER_SECOND);
    mFlashCaution->setText(QStringLiteral("This pattern flashes up to %1 times in a second. More than %2 can trigger "
                                          "seizures in some players. Lower the chances or raise the lower brightness "
                                          "levels.")
                               .arg(flashes)
                               .arg(MAX_SAFE_FLASHES_PER_SECOND));
    const uint64 totalWeight = GetTotalWeight(settings);
    for (usize index = 0; index < mVariants.GetSize(); ++index)
    {
        constexpr int32 CHANCE_SIGNIFICANT_DIGITS = 3;
        const float64 chance = totalWeight != 0 ? static_cast<float64>(settings.Variants[index].Weight) *
                                                      LightFlicker::MAX_PERCENT / static_cast<float64>(totalWeight)
                                                : 0;
        mVariantTabs->setTabText(
            static_cast<int32>(index),
            QStringLiteral("Dip %1 (%2%)").arg(index + 1).arg(QString::number(chance, 'g', CHANCE_SIGNIFICANT_DIGITS)));
    }
    mCurve->SetSettings(settings);
    mError->setText(error);
    mError->setVisible(error.isEmpty() == false);
}

QJsonValue WorldLightFlickerEditor::Encode() const
{
    const QJsonObject encoded = EncodeFlicker(readControls());
    if (mHasOriginal == false && encoded == EncodeFlicker({}))
    {
        return QJsonValue(QJsonValue::Undefined);
    }
    return encoded;
}

} // namespace ludus::editor
