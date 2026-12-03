#include "internal/world_light_flicker.h"

#include <ludus/foundation/math/scalar.hpp>

#include <QCheckBox>
#include <QElapsedTimer>
#include <QFormLayout>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

namespace ludus::editor
{
using namespace foundation;
using gameplay::world::LightFlicker;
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

QString GetEnvelopeError()
{
    return QStringLiteral("Shorten the dip or lower the rate so each dip has time to recover.");
}

QJsonObject EncodeFlicker(const LightFlicker& settings)
{
    return {{ENABLED, settings.IsEnabled},
            {MINIMUM, static_cast<int32>(settings.MinimumPercent)},
            {RATE, static_cast<int32>(settings.DipsPerMinute)},
            {FADE_DOWN, static_cast<int32>(settings.FadeDownMilliseconds)},
            {HOLD, static_cast<int32>(settings.HoldMilliseconds)},
            {RECOVERY, static_cast<int32>(settings.RecoveryMilliseconds)},
            {IRREGULARITY, static_cast<int32>(settings.IrregularityPercent)},
            {SEED, static_cast<int32>(settings.Seed)}};
}

QSpinBox* AddFlickerNumber(QFormLayout& inoutRows,
                           const QString& label,
                           QLatin1StringView key,
                           uint32 minimum,
                           uint32 maximum,
                           uint32 value)
{
    QSpinBox* field = new QSpinBox;
    field->setObjectName(QStringLiteral("worldLightFlicker/") + QString(key));
    field->setRange(static_cast<int32>(minimum), static_cast<int32>(maximum));
    field->setValue(static_cast<int32>(value));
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
    const auto readInteger = [&object](QLatin1StringView key, uint32& outNumber) {
        const QJsonValue field = object.value(key);
        constexpr int64 MAXIMUM_UINT32 = ~uint32{0};
        const int64 number = field.toInteger(-1);
        if (number < 0 || number > MAXIMUM_UINT32)
        {
            return false;
        }
        outNumber = static_cast<uint32>(number);
        return true;
    };
    if (object.size() != EncodeFlicker(settings).size() || object.value(ENABLED).isBool() == false ||
        readInteger(MINIMUM, settings.MinimumPercent) == false || readInteger(RATE, settings.DipsPerMinute) == false ||
        readInteger(FADE_DOWN, settings.FadeDownMilliseconds) == false ||
        readInteger(HOLD, settings.HoldMilliseconds) == false ||
        readInteger(RECOVERY, settings.RecoveryMilliseconds) == false ||
        readInteger(IRREGULARITY, settings.IrregularityPercent) == false || readInteger(SEED, settings.Seed) == false)
    {
        outError = QStringLiteral(
            "Flicker needs an enabled flag and whole-number intensity, timing, irregularity and seed values.");
        return false;
    }
    settings.IsEnabled = object.value(ENABLED).toBool();
    if (gameplay::world::IsLightFlickerValid(settings) == false)
    {
        outError = QStringLiteral("Set the Flicker controls within their shown ranges. ") + GetEnvelopeError();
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
        constexpr float64 SECONDS_FOR_THREE_DIPS_AT_ONE_PER_MINUTE = 180;
        constexpr float64 MILLISECONDS_PER_SECOND = 1000;
        constexpr float64 LABEL_WIDTH = 42;
        constexpr float64 LABEL_HEIGHT = 20;
        constexpr float64 TOP_MARGIN = 10;
        constexpr float64 RIGHT_MARGIN = 16;
        constexpr float64 MARKER_RADIUS = 3;
        const float64 seconds =
            math::Max(MINIMUM_PREVIEW_SECONDS, SECONDS_FOR_THREE_DIPS_AT_ONE_PER_MINUTE / mSettings.DipsPerMinute);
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

        const float64 minimum = static_cast<float64>(mSettings.MinimumPercent) / LightFlicker::MAX_PERCENT;
        QPainterPath trace(point(0, 1));
        gameplay::world::LightFlickerDip dip;
        for (uint32 index = 0; gameplay::world::TryGetLightFlickerDip(mSettings, mLightId, index, dip) == true &&
                               dip.StartSeconds < seconds;
             ++index)
        {
            trace.lineTo(point(dip.StartSeconds, 1));
            trace.lineTo(point(dip.HoldStartSeconds, minimum));
            trace.lineTo(point(dip.RecoveryStartSeconds, minimum));
            trace.lineTo(point(dip.EndSeconds, 1));
        }
        trace.lineTo(point(seconds, 1));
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
    : QGroupBox(QStringLiteral("Flicker"), parentOrNull), mHasOriginal(value.isUndefined() == false)
{
    LightFlicker settings;
    QString error;
    static_cast<void>(ReadWorldLightFlicker(value, settings, error));
    QVBoxLayout* layout = new QVBoxLayout(this);
    mEnabled = new QCheckBox(QStringLiteral("Intermittent dips"), this);
    mEnabled->setObjectName(QStringLiteral("worldLightFlicker/enabled"));
    mEnabled->setChecked(settings.IsEnabled);
    layout->addWidget(mEnabled);
    mControls = new QWidget(this);
    QFormLayout* rows = new QFormLayout(mControls);
    rows->setContentsMargins(0, 0, 0, 0);
    mMinimum = AddFlickerNumber(*rows,
                                QStringLiteral("Minimum intensity (%)"),
                                MINIMUM,
                                0,
                                LightFlicker::MAX_PERCENT,
                                settings.MinimumPercent);
    mRate = AddFlickerNumber(*rows,
                             QStringLiteral("Dips per minute"),
                             RATE,
                             1,
                             LightFlicker::MAX_DIPS_PER_MINUTE,
                             settings.DipsPerMinute);
    mFadeDown = AddFlickerNumber(*rows,
                                 QStringLiteral("Fade down (ms)"),
                                 FADE_DOWN,
                                 0,
                                 LightFlicker::MAX_SEGMENT_MILLISECONDS,
                                 settings.FadeDownMilliseconds);
    mHold = AddFlickerNumber(*rows,
                             QStringLiteral("Hold (ms)"),
                             HOLD,
                             0,
                             LightFlicker::MAX_SEGMENT_MILLISECONDS,
                             settings.HoldMilliseconds);
    mRecovery = AddFlickerNumber(*rows,
                                 QStringLiteral("Recovery (ms)"),
                                 RECOVERY,
                                 0,
                                 LightFlicker::MAX_SEGMENT_MILLISECONDS,
                                 settings.RecoveryMilliseconds);
    mIrregularity = AddFlickerNumber(*rows,
                                     QStringLiteral("Irregularity (%)"),
                                     IRREGULARITY,
                                     0,
                                     LightFlicker::MAX_PERCENT,
                                     settings.IrregularityPercent);
    mSeed = AddFlickerNumber(*rows, QStringLiteral("Seed"), SEED, 0, LightFlicker::MAX_SEED, settings.Seed);
    QPushButton* preset = new QPushButton(QStringLiteral("Apply Faulty Fixture Preset"), mControls);
    rows->addRow(preset);
    mCurve = new LightFlickerCurve(lightId, mControls);
    rows->addRow(mCurve);
    QCheckBox* preview = new QCheckBox(QStringLiteral("Play curve preview"), mControls);
    preview->setObjectName(QStringLiteral("worldLightFlicker/preview"));
    rows->addRow(preview);
    mError = new QLabel(mControls);
    mError->setWordWrap(true);
    rows->addRow(mError);
    layout->addWidget(mControls);
    connect(preview, &QCheckBox::toggled, mCurve, &LightFlickerCurve::SetPlaying);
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
        connect(field, &QSpinBox::valueChanged, this, [this]() {
            refreshControls();
            Q_EMIT DraftChanged();
        });
    }
    refreshControls();
}

LightFlicker WorldLightFlickerEditor::readControls() const
{
    return
    {
        .IsEnabled = mEnabled->isChecked(),
        .MinimumPercent = static_cast<uint32>(mMinimum->value()),
        .DipsPerMinute = static_cast<uint32>(mRate->value()),
        .FadeDownMilliseconds = static_cast<uint32>(mFadeDown->value()),
        .HoldMilliseconds = static_cast<uint32>(mHold->value()),
        .RecoveryMilliseconds = static_cast<uint32>(mRecovery->value()),
        .IrregularityPercent = static_cast<uint32>(mIrregularity->value()),
        .Seed = static_cast<uint32>(mSeed->value()),
    };
}

void WorldLightFlickerEditor::refreshControls()
{
    const LightFlicker settings = readControls();
    mControls->setVisible(settings.IsEnabled);
    mCurve->SetSettings(settings);
    const bool hasEnvelopeError = gameplay::world::IsLightFlickerValid(settings) == false;
    mError->setText(hasEnvelopeError == true ? GetEnvelopeError() : QString{});
    mError->setVisible(hasEnvelopeError);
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
